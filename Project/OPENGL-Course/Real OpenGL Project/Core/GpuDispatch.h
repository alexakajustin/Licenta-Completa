#pragma once

#include <functional>

/**
 * @brief Runs OpenGL work on the main (GL context) thread for code that may execute elsewhere.
 *
 * Engine code that touches GL (Mesh uploads, instanced group buffers, texture loads) calls
 * GpuDispatch::Run. On the main thread the work runs immediately; on a worker thread (procedural
 * graphs generating world chunks in the background) it is queued and the worker waits until the
 * main thread ran it, at the next Drain. To the caller it behaves like a direct call, so object
 * lifetimes stay exactly as in single-threaded code.
 */
namespace GpuDispatch
{
	// Called once by the thread that owns the GL context
	void SetMainThread();
	bool OnMainThread();

	// Runs 'work' on the main thread and returns when it is done
	void Run(const std::function<void()>& work);

	// Main thread: runs everything workers are waiting for (once per frame, and while waiting
	// for workers). Returns how many jobs ran.
	int Drain();

	// Main thread, waiting for workers: returns as soon as one of them needs it, or after this long.
	// (Not a sleep in a loop: Windows makes 15 ms of the shortest one, for every piece of work.)
	void WaitForWork(int maxMilliseconds);
}
