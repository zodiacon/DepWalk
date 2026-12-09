#include "pch.h"
#include "Profiler.h"
#include <DbgHelp.h>

#pragma comment(lib, "dbghelp")

#ifndef STATUS_WX86_BREAKPOINT
#define STATUS_WX86_BREAKPOINT 0x4000001F
#endif
#ifndef SYMOPT_DISABLE_SYMSRV_AUTODETECTION
#define SYMOPT_DISABLE_SYMSRV_AUTODETECTION 0x02000000
#endif

std::mutex& DbgHelpMutex() {
	static std::mutex mutex;
	return mutex;
}

namespace {
	// the machine and the size of the image from its headers (machine 0: not an image)
	std::pair<WORD, DWORD> ReadImageHeader(HANDLE hFile) {
		BYTE buffer[1024];
		OVERLAPPED ov{};	// from the start, whatever the handle's position
		DWORD read = 0;
		if (!hFile || !::ReadFile(hFile, buffer, sizeof(buffer), &read, &ov))
			return {};
		auto dos = (IMAGE_DOS_HEADER const*)buffer;
		if (read < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
			DWORD(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS32) > read)
			return {};
		auto nt = (IMAGE_NT_HEADERS32 const*)(buffer + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE)
			return {};
		// SizeOfImage is at the same offset in both formats
		return { nt->FileHeader.Machine, nt->OptionalHeader.SizeOfImage };
	}

	std::wstring PathFromHandle(HANDLE hFile) {
		// the name it was opened by: a hard-linked file (System32's are) has others, and a normalized name can be any
		// of them (ntdll.dll is ntdllmp.dll too)
		WCHAR path[MAX_PATH * 2];
		if (!hFile || !::GetFinalPathNameByHandle(hFile, path, _countof(path), FILE_NAME_OPENED | VOLUME_NAME_DOS))
			return {};
		std::wstring text(path);
		if (text.starts_with(L"\\\\?\\UNC\\"))
			return L"\\\\" + text.substr(8);
		if (text.starts_with(L"\\\\?\\"))
			return text.substr(4);
		return text;
	}

	PCWSTR ExceptionName(DWORD code) {
		switch (code) {
			case EXCEPTION_ACCESS_VIOLATION: return L"access violation";
			case EXCEPTION_BREAKPOINT: case STATUS_WX86_BREAKPOINT: return L"breakpoint";
			case EXCEPTION_STACK_OVERFLOW: return L"stack overflow";
			case EXCEPTION_ILLEGAL_INSTRUCTION: return L"illegal instruction";
			case EXCEPTION_INT_DIVIDE_BY_ZERO: return L"integer division by zero";
			case EXCEPTION_IN_PAGE_ERROR: return L"in-page error";
			case EXCEPTION_PRIV_INSTRUCTION: return L"privileged instruction";
			case STATUS_HEAP_CORRUPTION: return L"heap corruption";
			case STATUS_STACK_BUFFER_OVERRUN: return L"stack buffer overrun (fail fast)";
			case STATUS_INVALID_HANDLE: return L"invalid handle";
			case 0xE06D7363: return L"C++ exception";
			case 0xE0434352: return L".NET exception";
			case 0xC06D007E: return L"delay-load module not found";
			case 0xC06D007F: return L"delay-load function not found";
			case RPC_S_SERVER_UNAVAILABLE: return L"RPC server unavailable";
		}
		return nullptr;
	}
}

PCWSTR Profiler::LoadedModule::Name() const {
	auto slash = Path.rfind(L'\\');
	return Path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1);
}

Profiler::~Profiler() {
	Stop();
	if (m_Thread.joinable())
		m_Thread.join();
}

bool Profiler::Start(std::wstring const& exe, std::wstring const& args, std::wstring const& folder, WORD machine,
	HWND notify, UINT msg, std::wstring& error) {
	if (m_Thread.joinable())
		return false;
	m_Notify = notify;
	m_Message = msg;
	m_Machine = machine;
#ifdef _WIN64
	m_Wow64 = machine == IMAGE_FILE_MACHINE_I386;
#else
	// a 32-bit debugger can't debug a 64-bit process
	BOOL wow64 = FALSE;
	if (machine != IMAGE_FILE_MACHINE_I386 && ::IsWow64Process(::GetCurrentProcess(), &wow64)) {
		error = L"A 64-bit program can only be profiled by the 64-bit DepWalk (DepWalk64.exe).";
		return false;
	}
#endif
	m_Stop = false;
	m_Running = true;
	std::promise<DWORD> started;
	auto result = started.get_future();
	// the process must be created by the thread that waits for its debug events
	m_Thread = std::thread([=, this, &started] { Run(exe, args, folder, started); });
	if (auto code = result.get(); code != ERROR_SUCCESS) {
		m_Thread.join();
		m_Running = false;
		PWSTR text = nullptr;
		::FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, (PWSTR)&text, 0, nullptr);
		CString message = text ? text : std::format(L"error {}", code).c_str();
		::LocalFree(text);
		error = std::format(L"The program can't be started: {}", (PCWSTR)message.Trim());
		return false;
	}
	return true;
}

void Profiler::Stop() {
	m_Stop = true;
}

bool Profiler::IsRunning() const {
	return m_Running;
}

std::vector<ProfileEvent> Profiler::TakeEvents() {
	std::lock_guard lock(m_Lock);
	return std::move(m_Events);
}

void Profiler::Add(ProfileEvent ev) {
	ev.Time = DWORD(::GetTickCount64() - m_StartTime);
	bool notify;
	{
		std::lock_guard lock(m_Lock);
		notify = m_Events.empty();
		m_Events.push_back(std::move(ev));
	}
	if (notify)
		::PostMessage(m_Notify, m_Message, 0, 0);
}

Profiler::LoadedModule const* Profiler::ModuleAt(ULONG64 address) const {
	for (auto& m : m_Modules)
		if (address >= m.Base && address < m.Base + m.Size)
			return &m;
	return nullptr;
}

std::wstring Profiler::AddressText(ULONG64 address) const {
	if (auto m = ModuleAt(address))
		return std::format(L"{}+0x{:X}", m->Name(), address - m->Base);
	return std::format(L"0x{:X}", address);
}

void Profiler::Run(std::wstring exe, std::wstring args, std::wstring folder, std::promise<DWORD>& started) {
	auto cmdline = L"\"" + exe + L"\"" + (args.empty() ? L"" : L" " + args);
	STARTUPINFO si{ sizeof(si) };
	PROCESS_INFORMATION pi;
	if (!::CreateProcess(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, DEBUG_ONLY_THIS_PROCESS, nullptr,
		folder.empty() ? nullptr : folder.c_str(), &si, &pi)) {
		started.set_value(::GetLastError());
		return;
	}
	m_StartTime = ::GetTickCount64();
	started.set_value(ERROR_SUCCESS);	// 'started' is gone once Start sees this

	bool terminated = false;
	for (bool done = false; !done; ) {
		if (m_Stop && !terminated) {
			::TerminateProcess(pi.hProcess, 1);
			terminated = true;
		}
		DEBUG_EVENT ev;
		if (!::WaitForDebugEventEx(&ev, 200))
			continue;

		DWORD status = DBG_CONTINUE;
		switch (ev.dwDebugEventCode) {
			case CREATE_PROCESS_DEBUG_EVENT: {
				auto& info = ev.u.CreateProcessInfo;
				m_hProcess = info.hProcess;
				m_Threads[ev.dwThreadId] = info.hThread;
				{
					std::lock_guard lock(DbgHelpMutex());
					::SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS | SYMOPT_DISABLE_SYMSRV_AUTODETECTION);
					// no symbol files are wanted (only the images' unwind data), so nothing to search but the program's folder
					auto search = exe.substr(0, exe.rfind(L'\\'));
					m_SymbolsReady = ::SymInitializeW(m_hProcess, search.c_str(), FALSE);
				}
				ModuleLoaded(info.hFile, (ULONG64)info.lpBaseOfImage, info.lpImageName, info.fUnicode, ev.dwThreadId, true);
				if (info.hFile)
					::CloseHandle(info.hFile);
				break;
			}

			case LOAD_DLL_DEBUG_EVENT: {
				auto& info = ev.u.LoadDll;
				ModuleLoaded(info.hFile, (ULONG64)info.lpBaseOfDll, info.lpImageName, info.fUnicode, ev.dwThreadId, false);
				if (info.hFile)
					::CloseHandle(info.hFile);
				break;
			}

			case UNLOAD_DLL_DEBUG_EVENT: {
				auto base = (ULONG64)ev.u.UnloadDll.lpBaseOfDll;
				auto it = std::ranges::find_if(m_Modules, [&](auto& m) { return m.Base == base; });
				if (it == m_Modules.end())
					break;	// the 64-bit layer's, in a 32-bit process
				Add({ .Type = ProfileEvent::Kind::ModuleUnloaded, .ThreadId = ev.dwThreadId, .Path = it->Path, .Address = base });
				if (m_SymbolsReady) {
					std::lock_guard lock(DbgHelpMutex());
					::SymUnloadModule64(m_hProcess, base);
				}
				m_Modules.erase(it);
				break;
			}

			case CREATE_THREAD_DEBUG_EVENT:
				m_Threads[ev.dwThreadId] = ev.u.CreateThread.hThread;
				Add({ .Type = ProfileEvent::Kind::ThreadStarted, .ThreadId = ev.dwThreadId,
					.Text = AddressText((ULONG64)ev.u.CreateThread.lpStartAddress) });
				break;

			case EXIT_THREAD_DEBUG_EVENT:
				m_Threads.erase(ev.dwThreadId);
				Add({ .Type = ProfileEvent::Kind::ThreadExited, .ThreadId = ev.dwThreadId, .Code = ev.u.ExitThread.dwExitCode });
				break;

			case EXCEPTION_DEBUG_EVENT: {
				auto& record = ev.u.Exception.ExceptionRecord;
				auto code = record.ExceptionCode;
				auto address = (ULONG64)record.ExceptionAddress;
				if (code == EXCEPTION_BREAKPOINT || code == STATUS_WX86_BREAKPOINT) {
					// the loader's breakpoint once the static imports are in (a 32-bit process has the 64-bit layer's first)
					bool loader = !m_LoaderBreakpoint && (code == (m_Wow64 ? STATUS_WX86_BREAKPOINT : EXCEPTION_BREAKPOINT));
					if (loader) {
						m_LoaderBreakpoint = true;
						Add({ .Type = ProfileEvent::Kind::StaticImportsLoaded, .ThreadId = ev.dwThreadId });
					}
					else if (!(m_Wow64 && code == EXCEPTION_BREAKPOINT && !m_LoaderBreakpoint)) {
						Add({ .Type = ProfileEvent::Kind::Exception, .ThreadId = ev.dwThreadId, .Text = AddressText(address),
							.Address = address, .Code = code, .FirstChance = ev.u.Exception.dwFirstChance != 0 });
					}
					break;	// continued: nothing else would handle it
				}
				status = DBG_EXCEPTION_NOT_HANDLED;
				// a thread's name (SetThreadDescription's old way), and debug output that comes as OUTPUT_DEBUG_STRING_EVENT too
				if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == DBG_PRINTEXCEPTION_WIDE_C)
					break;
				auto where = AddressText(address);
				if (auto name = ExceptionName(code))
					where = std::format(L"{} at {}", name, where);
				else
					where = L"at " + where;
				Add({ .Type = ProfileEvent::Kind::Exception, .ThreadId = ev.dwThreadId, .Text = std::move(where),
					.Address = address, .Code = code, .FirstChance = ev.u.Exception.dwFirstChance != 0 });
				break;
			}

			case OUTPUT_DEBUG_STRING_EVENT: {
				auto& info = ev.u.DebugString;
				std::wstring text;
				SIZE_T read = 0;
				if (info.fUnicode) {
					text.resize(info.nDebugStringLength);
					::ReadProcessMemory(m_hProcess, info.lpDebugStringData, text.data(), text.size() * sizeof(WCHAR), &read);
					text.resize(read / sizeof(WCHAR));
				}
				else {
					std::string ansi(info.nDebugStringLength, '\0');
					::ReadProcessMemory(m_hProcess, info.lpDebugStringData, ansi.data(), ansi.size(), &read);
					ansi.resize(read);
					text = (PCWSTR)CString(ansi.c_str());
				}
				while (!text.empty() && (text.back() == L'\0' || text.back() == L'\n' || text.back() == L'\r'))
					text.pop_back();
				Add({ .Type = ProfileEvent::Kind::DebugOutput, .ThreadId = ev.dwThreadId, .Text = std::move(text) });
				break;
			}

			case RIP_EVENT:
				Add({ .Type = ProfileEvent::Kind::Error, .ThreadId = ev.dwThreadId,
					.Text = std::format(L"The process ended in a way the debugger couldn't follow (error {})", ev.u.RipInfo.dwError) });
				break;

			case EXIT_PROCESS_DEBUG_EVENT:
				Add({ .Type = ProfileEvent::Kind::ProcessExited, .ThreadId = ev.dwThreadId, .Code = ev.u.ExitProcess.dwExitCode });
				done = true;
				break;
		}
		::ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, status);
	}

	if (m_SymbolsReady) {
		std::lock_guard lock(DbgHelpMutex());
		::SymCleanup(m_hProcess);
	}
	::CloseHandle(pi.hThread);
	::CloseHandle(pi.hProcess);
	m_Threads.clear();
	m_Running = false;
	::PostMessage(m_Notify, m_Message, 0, 0);
}

void Profiler::ModuleLoaded(HANDLE hFile, ULONG64 base, PVOID imageName, bool unicode, DWORD tid, bool process) {
	auto path = PathFromHandle(hFile);
	if (path.empty() && imageName) {
		// a pointer, in the process, to the name (it may be missing, too)
		ULONG64 address = 0;
		::ReadProcessMemory(m_hProcess, imageName, &address, m_Wow64 ? 4 : sizeof(PVOID), nullptr);
		if (address) {
			WCHAR name[MAX_PATH]{};
			if (unicode)
				::ReadProcessMemory(m_hProcess, (PVOID)address, name, sizeof(name) - sizeof(WCHAR), nullptr);
			else {
				char ansi[MAX_PATH]{};
				::ReadProcessMemory(m_hProcess, (PVOID)address, ansi, sizeof(ansi) - 1, nullptr);
				::MultiByteToWideChar(CP_ACP, 0, ansi, -1, name, _countof(name));
			}
			path = name;
		}
	}
	auto [machine, size] = ReadImageHeader(hFile);
	// a 32-bit process has the 64-bit layer that runs it (its ntdll, wow64*.dll) too: not the program's
	if (machine && machine != m_Machine)
		return;

	m_Modules.push_back({ path, base, size });
	if (!process && !m_Ntdll)
		m_Ntdll = base;	// the loader is always the first
	if (m_SymbolsReady) {
		std::lock_guard lock(DbgHelpMutex());
		::SymLoadModuleExW(m_hProcess, nullptr, path.c_str(), nullptr, base, size, nullptr, 0);
	}
	if (process)
		Add({ .Type = ProfileEvent::Kind::ProcessStarted, .ThreadId = tid, .Path = std::move(path), .Address = base });
	else
		Add({ .Type = ProfileEvent::Kind::ModuleLoaded, .ThreadId = tid, .Path = std::move(path), .Caller = FindCaller(tid), .Address = base });
}

//
// The thread that loads a module is stopped in the loader (mapping it): the first frame up its stack that isn't
// the loader's or LoadLibrary's is the code that asked for the module. Only the loader's frames: the loader itself,
// for the static imports and what they bring in
//
std::wstring Profiler::FindCaller(DWORD tid) {
	auto it = m_Threads.find(tid);
	if (it == m_Threads.end() || !m_SymbolsReady)
		return {};
	auto hThread = it->second;

	STACKFRAME64 frame{};
	frame.AddrPC.Mode = frame.AddrStack.Mode = frame.AddrFrame.Mode = AddrModeFlat;
	DWORD machine;
	PVOID context;
#if defined(_M_X64)
	CONTEXT ctx{};
	WOW64_CONTEXT wctx{};
	if (m_Wow64) {
		wctx.ContextFlags = WOW64_CONTEXT_FULL;
		if (!::Wow64GetThreadContext(hThread, &wctx))
			return {};
		machine = IMAGE_FILE_MACHINE_I386;
		frame.AddrPC.Offset = wctx.Eip;
		frame.AddrStack.Offset = wctx.Esp;
		frame.AddrFrame.Offset = wctx.Ebp;
		context = &wctx;
	}
	else {
		ctx.ContextFlags = CONTEXT_FULL;
		if (!::GetThreadContext(hThread, &ctx))
			return {};
		machine = IMAGE_FILE_MACHINE_AMD64;
		frame.AddrPC.Offset = ctx.Rip;
		frame.AddrStack.Offset = ctx.Rsp;
		frame.AddrFrame.Offset = ctx.Rbp;
		context = &ctx;
	}
#elif defined(_M_IX86)
	CONTEXT ctx{};
	ctx.ContextFlags = CONTEXT_FULL;
	if (!::GetThreadContext(hThread, &ctx))
		return {};
	machine = IMAGE_FILE_MACHINE_I386;
	frame.AddrPC.Offset = ctx.Eip;
	frame.AddrStack.Offset = ctx.Esp;
	frame.AddrFrame.Offset = ctx.Ebp;
	context = &ctx;
#else
	return {};
#endif

	std::lock_guard lock(DbgHelpMutex());
	for (int i = 0; i < 64; i++) {
		if (!::StackWalk64(machine, m_hProcess, hThread, &frame, context, nullptr, ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr))
			break;
		if (frame.AddrPC.Offset == 0)
			break;
		auto m = ModuleAt(frame.AddrPC.Offset);
		if (!m)
			continue;
		auto name = m->Name();
		if (m->Base == m_Ntdll || _wcsicmp(name, L"kernelbase.dll") == 0 || _wcsicmp(name, L"kernel32.dll") == 0)
			continue;
		return m->Path;
	}
	return {};
}
