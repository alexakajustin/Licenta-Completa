#include "Core/ParallelLoad.h"
#include "Core/GpuDispatch.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
	thread_local bool t_IsWorker = false;

	// One set of threads for the whole engine: ten models loading together must not start ten
	// times as many threads as there are cores, each holding a decoded image
	class Workers
	{
	public:
		Workers()
		{
			const unsigned count = ParallelLoad::WorkerCount();
			for (unsigned i = 0; i < count; i++) threads.emplace_back([this] { Loop(); });
		}
		~Workers()
		{
			{
				std::lock_guard<std::mutex> lock(mutex);
				stop = true;
			}
			wake.notify_all();
			for (std::thread& t : threads) t.join();
		}
		void Add(std::function<void()> task)
		{
			{
				std::lock_guard<std::mutex> lock(mutex);
				tasks.push_back(std::move(task));
			}
			wake.notify_one();
		}

	private:
		void Loop()
		{
			t_IsWorker = true;
			while (true)
			{
				std::function<void()> task;
				{
					std::unique_lock<std::mutex> lock(mutex);
					wake.wait(lock, [this] { return stop || !tasks.empty(); });
					if (stop) return;
					task = std::move(tasks.front());
					tasks.pop_front();
				}
				task();
			}
		}

		std::vector<std::thread> threads;
		std::deque<std::function<void()>> tasks;
		std::mutex mutex;
		std::condition_variable wake;
		bool stop = false;
	};

	struct Batch
	{
		std::function<size_t(size_t)> load;
		size_t count = 0, limit = 0;

		std::mutex mutex;
		std::condition_variable ready, room;
		size_t next = 0;			// First asset no worker took yet
		size_t running = 0;			// Workers inside 'load'
		size_t waitingBytes = 0;	// Loaded, not finished yet
		std::vector<std::pair<size_t, size_t>> loaded;	// Asset, bytes

		void WorkerLoop()
		{
			std::unique_lock<std::mutex> lock(mutex);
			while (true)
			{
				room.wait(lock, [this] { return next >= count || waitingBytes < limit; });
				if (next >= count) return;
				const size_t i = next++;
				running++;
				lock.unlock();
				const size_t bytes = LoadOne(load, i);
				lock.lock();
				running--;
				waitingBytes += bytes;
				loaded.push_back({ i, bytes });
				ready.notify_one();
			}
		}

		static size_t LoadOne(const std::function<size_t(size_t)>& load, size_t i)
		{
			try { return load(i); }
			catch (const std::exception& e) { printf("[ParallelLoad] Asset %zu failed: %s\n", i, e.what()); }
			catch (...) { printf("[ParallelLoad] Asset %zu failed\n", i); }
			return 0;
		}
	};
}

unsigned ParallelLoad::WorkerCount()
{
	// The calling thread is busy too (uploads)
	const unsigned hw = std::thread::hardware_concurrency();
	return std::clamp(hw > 1 ? hw - 1 : 1u, 1u, 32u);
}

void ParallelLoad::Run(size_t count, const Work& work)
{
	if (count == 0) return;

	// A worker that waited for other workers could wait forever: it does the work itself
	if (t_IsWorker || count == 1)
	{
		for (size_t i = 0; i < count; i++)
		{
			Batch::LoadOne(work.load, i);
			if (work.finish) work.finish(i);
			if (work.meanwhile) work.meanwhile(i + 1);
		}
		return;
	}

	static Workers workers;
	auto batch = std::make_shared<Batch>();
	batch->load = work.load;
	batch->count = count;
	batch->limit = work.maxWaitingBytes;
	const size_t helpers = std::min<size_t>(count, WorkerCount());
	for (size_t i = 0; i < helpers; i++) workers.Add([batch] { batch->WorkerLoop(); });

	std::exception_ptr error;
	size_t done = 0;
	try
	{
		std::vector<std::pair<size_t, size_t>> loaded;
		while (done < count)
		{
			loaded.clear();
			{
				std::unique_lock<std::mutex> lock(batch->mutex);
				batch->ready.wait_for(lock, std::chrono::milliseconds(2), [&] { return !batch->loaded.empty(); });
				loaded.swap(batch->loaded);
			}
			for (const auto& [i, bytes] : loaded)
			{
				if (work.finish) work.finish(i);
				done++;
				{
					std::lock_guard<std::mutex> lock(batch->mutex);
					batch->waitingBytes -= bytes;
				}
				batch->room.notify_all();
			}
			if (GpuDispatch::OnMainThread()) GpuDispatch::Drain();	// Workers elsewhere may wait for GL
			if (work.meanwhile) work.meanwhile(done);
		}
	}
	catch (...) { error = std::current_exception(); }

	if (error)
	{
		// 'load' uses the caller's variables: no worker may still be inside it when they go away
		std::unique_lock<std::mutex> lock(batch->mutex);
		batch->next = count;
		batch->room.notify_all();
		while (batch->running > 0) batch->ready.wait_for(lock, std::chrono::milliseconds(2));
		std::rethrow_exception(error);
	}
}
