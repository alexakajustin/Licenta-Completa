#define NOMINMAX
#include <Windows.h>
#include <DbgHelp.h>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include "Core/CrashReport.h"

#pragma comment(lib, "Dbghelp.lib")

namespace
{
	LONG WINAPI Write(EXCEPTION_POINTERS* exception)
	{
		static LONG once = 0;
		if (InterlockedExchange(&once, 1)) return EXCEPTION_EXECUTE_HANDLER;

		CreateDirectoryA("Crashes", nullptr);
		SYSTEMTIME t;
		GetLocalTime(&t);
		char path[MAX_PATH];
		sprintf_s(path, "Crashes\\%04d-%02d-%02d_%02d-%02d-%02d.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
		HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		bool written = false;
		if (file != INVALID_HANDLE_VALUE) {
			MINIDUMP_EXCEPTION_INFORMATION info = { GetCurrentThreadId(), exception, FALSE };
			written = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
				(MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo), exception ? &info : nullptr, nullptr, nullptr) != FALSE;
			CloseHandle(file);
		}
		Sleep(150);	// The log's last lines reach the disk (EditorLog writes on its own thread)
		char full[MAX_PATH] = "", message[MAX_PATH + 300];
		GetFullPathNameA(path, MAX_PATH, full, nullptr);
		sprintf_s(message, "The engine has crashed and has to close.\n\n%s\n%s\n\nThe scene's last save is untouched. An automatic copy may be in the Autosave folder.",
			written ? "What it was doing was written to:" : "The crash report could not be written:", full);
		MessageBoxA(nullptr, message, "RAMY Engine", MB_OK | MB_ICONERROR | MB_TASKMODAL);
		return EXCEPTION_EXECUTE_HANDLER;
	}
}

void CrashReport::Install()
{
	SetUnhandledExceptionFilter(Write);
	std::set_terminate([] {
		if (auto current = std::current_exception()) {
			try { std::rethrow_exception(current); }
			catch (const std::exception& e) { printf("ERROR: unhandled exception: %s\n", e.what()); }
			catch (...) { printf("ERROR: unhandled exception\n"); }
		}
		Write(nullptr);
		_exit(3);
	});
}
