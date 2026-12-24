#pragma once

#include <cstddef>
#include <functional>

/**
 * @brief Loads many assets at once.
 *
 * The heavy half of each one (reading its file, decoding it) runs on worker threads shared by the
 * whole engine; the other half (its upload to the GPU) runs on the calling thread as soon as the
 * asset is ready, in the order they become ready. The calling thread waits only when there is
 * nothing to upload.
 */
namespace ParallelLoad
{
	struct Work
	{
		// Worker thread: loads asset i and returns how many bytes it holds until it is finished
		std::function<size_t(size_t i)> load;
		// Calling thread, once per asset (also when 'load' threw). Optional
		std::function<void(size_t i)> finish;
		// Calling thread, again and again until everything is done: progress, other queues. Optional
		std::function<void(size_t done)> meanwhile;
		// Workers pause while loaded assets of this size wait for their upload
		size_t maxWaitingBytes = 512ull << 20;
	};

	// Returns when all 'count' assets are loaded and finished
	void Run(size_t count, const Work& work);

	unsigned WorkerCount();
}
