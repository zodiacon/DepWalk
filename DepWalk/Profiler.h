#pragma once

#include <thread>
#include <mutex>
#include <atomic>
#include <future>
#include <map>
#include <unordered_set>

// dbghelp isn't thread-safe: every call into it holds this (the profiler's thread walks stacks with it)
std::mutex& DbgHelpMutex();

struct ProfileEvent {
	enum class Kind {
		ProcessStarted,		// Path: the image, Address: its base; Child: one the program (or its children) started
		StaticImportsLoaded,	// the loader's first breakpoint: the static imports are in
		ModuleLoaded,		// Path, Address: the base; Caller
		ModuleUnloaded,		// Path, Address; Caller: the code that freed it
		GetProcAddress,		// Path: the module (empty if the handle isn't one), Address: the handle; Function or Ordinal; Caller
		ThreadStarted,		// Text: where it starts
		ThreadExited,		// Code
		DebugOutput,		// Text
		Exception,			// Code, Address, FirstChance, Text: where
		ProcessExited,		// Code
		Error,				// Text
	};
	Kind Type;
	DWORD Time{};		// ms since the program was started
	DWORD ProcessId{};
	DWORD ThreadId{};
	bool Child{};		// in a process the program started, not the program itself
	std::wstring Path;
	std::wstring Text;
	// the module whose code did it (asked for a module through LoadLibrary and the like, freed it, called
	// GetProcAddress): empty if it was the loader itself (the static imports, and what they bring in) or if the
	// stack couldn't be walked
	std::wstring Caller;
	std::wstring CallerText;	// where in Caller: "module!function+0x12", or "module+0x1234" with no symbol
	std::string Function;		// GetProcAddress: the name asked for (empty: by ordinal)
	WORD Ordinal{};				// GetProcAddress by ordinal
	ULONG64 Address{};
	DWORD Code{};
	bool FirstChance{};

	PCWSTR Name() const;			// what the log's Event column says
	std::wstring Details() const;	// and its Details column (C++ function names with their undecorated form)
};

// a C++ name undecorated ("int __cdecl Decorated(int)"); "" if it isn't decorated
std::wstring UndecorateName(std::string const& name);

struct ProfileOptions {
	bool ChildProcesses{ true };	// debug the processes it starts too (not in the 32-bit DepWalk on a 64-bit Windows)
	bool GetProcAddress{ true };	// log the calls to GetProcAddress (a breakpoint in kernelbase.dll)
};

//
// Runs a program under the debug API, on a thread of its own, and queues what happens in it, and in the processes it
// starts if asked to. When they have all ended, so does the thread
//
class Profiler {
public:
	~Profiler();

	// machine: the image's; posts msg to notify when the queue gets events (once until TakeEvents empties it)
	bool Start(std::wstring const& exe, std::wstring const& args, std::wstring const& folder, WORD machine,
		ProfileOptions const& options, HWND notify, UINT msg, std::wstring& error);
	// ends the program, and the processes it started that are debugged; their last events still come
	void Stop();
	bool IsRunning() const;
	std::vector<ProfileEvent> TakeEvents();

	// whether this DepWalk can follow child processes (a 32-bit one on a 64-bit Windows can't debug 64-bit ones)
	static bool CanFollowChildProcesses();

private:
	struct LoadedModule {
		std::wstring Path;
		ULONG64 Base;
		DWORD Size;
		PCWSTR Name() const;
	};

	// what the debugger keeps for each process it debugs
	struct Process {
		DWORD Id{};
		HANDLE Handle{};
		bool Child{};
		bool Wow64{};		// a 32-bit process under a 64-bit DepWalk
		WORD Machine{};
		std::unordered_map<DWORD, HANDLE> Threads;
		std::vector<LoadedModule> Modules;
		bool SymbolsReady{};
		bool LoaderBreakpoint{};
		ULONG64 Ntdll{};	// the process's own (in a 32-bit process, the 32-bit one)
		// the breakpoints at kernelbase's GetProcAddress and GetProcAddressForCaller, with the bytes they replaced,
		// and the threads stepping over one (the breakpoint to put back)
		std::map<ULONG64, BYTE> GetProcAddressBreakpoints;
		std::unordered_map<DWORD, ULONG64> Stepping;
	};

	void Run(std::wstring exe, std::wstring args, std::wstring folder, std::promise<DWORD>& started);
	void Add(Process const& process, ProfileEvent ev);
	void ProcessCreated(DEBUG_EVENT const& ev);
	void ModuleLoaded(Process& process, HANDLE hFile, ULONG64 base, PVOID imageName, bool unicode, DWORD tid, bool first);
	void SetGetProcAddressBreakpoints(Process& process, LoadedModule const& kernelbase);
	bool WriteByte(Process& process, ULONG64 address, BYTE value);
	// handles a breakpoint or single step that's the GetProcAddress breakpoint's; false if it isn't
	bool OnGetProcAddressBreakpoint(Process& process, DWORD tid, ULONG64 address);
	bool OnSingleStep(Process& process, DWORD tid);
	// the code that called into the loader or kernel32/kernelbase on the thread: its module's path and where in it
	std::pair<std::wstring, std::wstring> FindCaller(Process& process, DWORD tid);
	std::wstring AddressText(Process& process, ULONG64 address) const;
	static LoadedModule const* ModuleAt(Process const& process, ULONG64 address);

	std::thread m_Thread;
	std::atomic<bool> m_Running{ false }, m_Stop{ false };
	HWND m_Notify{};
	UINT m_Message{};
	WORD m_Machine{};
	ProfileOptions m_Options;
	std::mutex m_Lock;
	std::vector<ProfileEvent> m_Events;

	// the debugger thread's own
	ULONGLONG m_StartTime{};
	std::map<DWORD, Process> m_Processes;
	DWORD m_RootId{};
};
