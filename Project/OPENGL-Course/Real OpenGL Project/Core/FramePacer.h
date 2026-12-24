#pragma once

// Holds the frame rate at a limit without keeping a processor busy: it sleeps on a high-resolution
// timer (Sleep(1) lasts up to 15 ms) and waits out the last fraction.
class FramePacer
{
public:
	~FramePacer();
	void Wait(int framesPerSecond);	// At the end of a frame; 0: no limit
	static bool ProgramInFront();	// One of this program's windows has the focus

private:
	void* timer = nullptr;
	long long next = 0;	// Performance counter
};
