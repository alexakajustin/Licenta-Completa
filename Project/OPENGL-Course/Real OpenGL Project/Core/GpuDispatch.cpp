#include "Core/GpuDispatch.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>

namespace
{
	struct Job
	{
		std::function<void()> work;
		std::exception_ptr error;
		bool done = false;
	};

	std::thread::id g_MainThread;
	bool g_MainThreadSet = false;
	std::mutex g_Mutex;
	std::condition_variable g_Done, g_Work;
	std::deque<std::shared_ptr<Job>> g_Queue;
}

namespace GpuDispatch
{
	void SetMainThread()
	{
		g_MainThread = std::this_thread::get_id();
		g_MainThreadSet = true;
	}

	bool OnMainThread()
	{
		// Before SetMainThread (tools, early init) everything counts as the main thread
		return !g_MainThreadSet || std::this_thread::get_id() == g_MainThread;
	}

	void Run(const std::function<void()>& work)
	{
		if (OnMainThread()) { work(); return; }

		auto job = std::make_shared<Job>();
		job->work = work;
		std::unique_lock<std::mutex> lock(g_Mutex);
		g_Queue.push_back(job);
		g_Work.notify_all();
		g_Done.wait(lock, [&] { return job->done; });
		if (job->error) std::rethrow_exception(job->error);
	}

	void WaitForWork(int maxMilliseconds)
	{
		std::unique_lock<std::mutex> lock(g_Mutex);
		g_Work.wait_for(lock, std::chrono::milliseconds(maxMilliseconds), [] { return !g_Queue.empty(); });
	}

	int Drain()
	{
		int ran = 0;
		while (true)
		{
			std::shared_ptr<Job> job;
			{
				std::lock_guard<std::mutex> lock(g_Mutex);
				if (g_Queue.empty()) break;
				job = g_Queue.front();
				g_Queue.pop_front();
			}
			try { job->work(); }
			catch (...) { job->error = std::current_exception(); }
			{
				std::lock_guard<std::mutex> lock(g_Mutex);
				job->done = true;
			}
			g_Done.notify_all();
			ran++;
		}
		return ran;
	}
}
