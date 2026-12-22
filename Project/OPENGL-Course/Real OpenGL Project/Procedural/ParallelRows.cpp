#include "Procedural/ParallelRows.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
	class RowPool
	{
	public:
		RowPool()
		{
			const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
			const unsigned extra = std::min(15u, hw - 1);
			for (unsigned i = 0; i < extra; i++) m_Threads.emplace_back([this] { Work(); });
		}
		~RowPool()
		{
			{ std::lock_guard<std::mutex> lock(m_Mutex); m_Stop = true; }
			m_Wake.notify_all();
			for (auto& t : m_Threads) t.join();
		}
		void Run(int count, int chunk, const std::function<void(int, int)>& fn)
		{
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				m_Fn = &fn; m_Count = count; m_Chunk = chunk;
				m_Next = 0;
				m_Busy = (int)m_Threads.size();
				m_Job++;
			}
			m_Wake.notify_all();
			Take(fn, count, chunk);
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_Done.wait(lock, [this] { return m_Busy == 0; });
		}
		std::mutex owner;            // Held by the caller using the threads
		int Threads() const { return (int)m_Threads.size() + 1; }

	private:
		void Take(const std::function<void(int, int)>& fn, int count, int chunk)
		{
			for (;;) {
				int first = m_Next.fetch_add(chunk);
				if (first >= count) return;
				fn(first, std::min(first + chunk, count));
			}
		}
		void Work()
		{
			unsigned long long seen = 0;
			for (;;) {
				const std::function<void(int, int)>* fn; int count, chunk;
				{
					std::unique_lock<std::mutex> lock(m_Mutex);
					m_Wake.wait(lock, [&] { return m_Stop || m_Job != seen; });
					if (m_Stop) return;
					seen = m_Job; fn = m_Fn; count = m_Count; chunk = m_Chunk;
				}
				Take(*fn, count, chunk);
				std::lock_guard<std::mutex> lock(m_Mutex);
				if (--m_Busy == 0) m_Done.notify_one();
			}
		}
		std::vector<std::thread> m_Threads;
		std::mutex m_Mutex;
		std::condition_variable m_Wake, m_Done;
		const std::function<void(int, int)>* m_Fn = nullptr;
		int m_Count = 0, m_Chunk = 1, m_Busy = 0;
		std::atomic<int> m_Next{ 0 };
		unsigned long long m_Job = 0;
		bool m_Stop = false;
	};
}

void ParallelRows(int count, const std::function<void(int, int)>& fn, int minPerThread)
{
	if (count <= 0) return;
	static RowPool pool;
	std::unique_lock<std::mutex> mine(pool.owner, std::try_to_lock);
	if (!mine.owns_lock() || pool.Threads() <= 1 || count <= minPerThread) { fn(0, count); return; }
	pool.Run(count, std::max(minPerThread, count / (pool.Threads() * 4)), fn);
}
