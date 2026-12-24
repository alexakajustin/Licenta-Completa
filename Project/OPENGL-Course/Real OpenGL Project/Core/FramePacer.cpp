#define NOMINMAX
#include <Windows.h>
#include "Core/FramePacer.h"

FramePacer::~FramePacer() { if (timer) CloseHandle(timer); }

bool FramePacer::ProgramInFront()
{
	DWORD process = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &process);
	return process == GetCurrentProcessId();
}

void FramePacer::Wait(int framesPerSecond)
{
	if (framesPerSecond <= 0) { next = 0; return; }
	LARGE_INTEGER frequency, now;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&now);
	const long long frame = frequency.QuadPart / framesPerSecond;
	next += frame;
	// The frame took longer than its time (or the limit is new): counted from here
	if (next < now.QuadPart || next > now.QuadPart + frame) { next = now.QuadPart + (next < now.QuadPart ? 0 : frame); if (next == now.QuadPart) return; }

	if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
	const long long left = (next - now.QuadPart) * 10000000 / frequency.QuadPart - 5000;	// 100 ns units; half a millisecond early
	if (timer && left > 0) {
		LARGE_INTEGER due;
		due.QuadPart = -left;
		if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 1000);
	}
	do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart < next);
}
