#pragma once

#include <thread>
#include <mutex>
#include <atomic>
#include <future>

// dbghelp isn't thread-safe: every call into it holds this (the profiler's thread walks stacks with it)
std::mutex& DbgHelpMutex();

struct ProfileEvent {
	enum class Kind {
		ProcessStarted,		// Path: the image
		StaticImportsLoaded,	// the loader's first breakpoint: the static imports are in
		ModuleLoaded,		// Path, Address: the base; Caller
		ModuleUnloaded,		// Path, Address
		ThreadStarted,		// Text: where it starts
		ThreadExited,		// Code
		DebugOutput,		// Text
		Exception,			// Code, Address, FirstChance, Text: where
		ProcessExited,		// Code
		Error,				// Text
	};
	Kind Type;
	DWORD Time{};		// ms since the process was created
	DWORD ThreadId{};
	std::wstring Path;
	std::wstring Text;
	// the module whose code asked for a module (through LoadLibrary and the like): empty if it was the loader itself
	// (the static imports, and what they bring in) or if the stack couldn't be walked
	std::wstring Caller;
	ULONG64 Address{};
	DWORD Code{};
	bool FirstChance{};
};

//
// Runs a program under the debug API, on a thread of its own, and queues what happens in it. Only that process
// is debugged (not the ones it starts). When the program ends, so does the thread
//
class Profiler {
public:
	~Profiler();

	// machine: the image's; posts msg to notify when the queue gets events (once until TakeEvents empties it)
	bool Start(std::wstring const& exe, std::wstring const& args, std::wstring const& folder, WORD machine,
		HWND notify, UINT msg, std::wstring& error);
	// ends the program; its last events still come
	void Stop();
	bool IsRunning() const;
	std::vector<ProfileEvent> TakeEvents();

private:
	struct LoadedModule {
		std::wstring Path;
		ULONG64 Base;
		DWORD Size;
		PCWSTR Name() const;
	};

	void Run(std::wstring exe, std::wstring args, std::wstring folder, std::promise<DWORD>& started);
	void Add(ProfileEvent ev);
	void ModuleLoaded(HANDLE hFile, ULONG64 base, PVOID imageName, bool unicode, DWORD tid, bool process);
	std::wstring FindCaller(DWORD tid);
	std::wstring AddressText(ULONG64 address) const;
	LoadedModule const* ModuleAt(ULONG64 address) const;

	std::thread m_Thread;
	std::atomic<bool> m_Running{ false }, m_Stop{ false };
	HWND m_Notify{};
	UINT m_Message{};
	WORD m_Machine{};
	bool m_Wow64{};		// a 32-bit program under a 64-bit DepWalk
	std::mutex m_Lock;
	std::vector<ProfileEvent> m_Events;

	// the debugger thread's own
	HANDLE m_hProcess{};
	ULONGLONG m_StartTime{};
	std::unordered_map<DWORD, HANDLE> m_Threads;
	std::vector<LoadedModule> m_Modules;
	bool m_SymbolsReady{};
	bool m_LoaderBreakpoint{};
	ULONG64 m_Ntdll{};	// the program's (in a 32-bit process, the 32-bit one)
};
