#include "pch.h"
#include "Profiler.h"
#include <PEFile.h>
#include <DbgHelp.h>

#pragma comment(lib, "dbghelp")

#ifndef STATUS_WX86_BREAKPOINT
#define STATUS_WX86_BREAKPOINT 0x4000001F
#endif
#ifndef STATUS_WX86_SINGLE_STEP
#define STATUS_WX86_SINGLE_STEP 0x4000001E
#endif
#ifndef SYMOPT_DISABLE_SYMSRV_AUTODETECTION
#define SYMOPT_DISABLE_SYMSRV_AUTODETECTION 0x02000000
#endif

std::mutex& DbgHelpMutex() {
	static std::mutex mutex;
	return mutex;
}

namespace {
	constexpr DWORD TrapFlag = 0x100;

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

	bool ReadAt(HANDLE hFile, ULONGLONG offset, void* buffer, DWORD size) {
		OVERLAPPED ov{};	// at the offset, whatever the handle's position
		ov.Offset = DWORD(offset);
		ov.OffsetHigh = DWORD(offset >> 32);
		DWORD read = 0;
		return ::ReadFile(hFile, buffer, size, &read, &ov) && read == size;
	}

	// the name a DLL gives itself in its export directory ("" if it has none)
	std::wstring ExportedName(HANDLE hFile) {
		BYTE headers[4096];
		OVERLAPPED ov{};
		DWORD read = 0;
		if (!::ReadFile(hFile, headers, sizeof(headers), &read, &ov))
			return {};
		auto dos = (IMAGE_DOS_HEADER const*)headers;
		if (read < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
			DWORD(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > read)
			return {};
		auto nt = (IMAGE_NT_HEADERS32 const*)(headers + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE)
			return {};
		IMAGE_DATA_DIRECTORY dir;
		if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
			auto& opt = ((IMAGE_NT_HEADERS64 const*)nt)->OptionalHeader;
			if (opt.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
				return {};
			dir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
		}
		else {
			if (nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
				return {};
			dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
		}
		if (dir.VirtualAddress == 0 || dir.Size < sizeof(IMAGE_EXPORT_DIRECTORY))
			return {};
		auto sections = IMAGE_FIRST_SECTION(nt);
		auto count = nt->FileHeader.NumberOfSections;
		if ((BYTE const*)(sections + count) > headers + read)
			return {};
		// an RVA's place in the file
		auto offsetOf = [&](DWORD rva) -> ULONGLONG {
			for (WORD i = 0; i < count; i++) {
				auto& s = sections[i];
				if (rva >= s.VirtualAddress && rva < s.VirtualAddress + (std::max)(s.Misc.VirtualSize, s.SizeOfRawData))
					return ULONGLONG(rva - s.VirtualAddress) + s.PointerToRawData;
			}
			return 0;
		};
		IMAGE_EXPORT_DIRECTORY exports;
		auto offset = offsetOf(dir.VirtualAddress);
		if (!offset || !ReadAt(hFile, offset, &exports, sizeof(exports)) || !exports.Name)
			return {};
		char name[MAX_PATH]{};
		offset = offsetOf(exports.Name);
		if (!offset)
			return {};
		for (DWORD i = 0; i < sizeof(name) - 1 && ReadAt(hFile, offset + i, name + i, 1) && name[i]; i++)
			;
		name[sizeof(name) - 1] = 0;
		return std::wstring(name, name + strlen(name));
	}

	bool SameFile(HANDLE hFile, std::wstring const& path) {
		CHandle other(::CreateFile(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, 0, nullptr));
		if (other == INVALID_HANDLE_VALUE) {
			other.Detach();
			return false;
		}
		FILE_ID_INFO a, b;
		return ::GetFileInformationByHandleEx(hFile, FileIdInfo, &a, sizeof(a)) &&
			::GetFileInformationByHandleEx(other, FileIdInfo, &b, sizeof(b)) &&
			a.VolumeSerialNumber == b.VolumeSerialNumber && memcmp(&a.FileId, &b.FileId, sizeof(a.FileId)) == 0;
	}

	std::wstring PathFromHandle(HANDLE hFile) {
		// the name it was opened by: a hard-linked file (System32's are) has others, and a normalized name can be any
		// of them
		WCHAR path[MAX_PATH * 2];
		if (!hFile || !::GetFinalPathNameByHandle(hFile, path, _countof(path), FILE_NAME_OPENED | VOLUME_NAME_DOS))
			return {};
		std::wstring text(path);
		if (text.starts_with(L"\\\\?\\UNC\\"))
			text = L"\\\\" + text.substr(8);
		else if (text.starts_with(L"\\\\?\\"))
			text = text.substr(4);

		// the opened name may not be the module's own either: the kernel opens ntdll.dll as ntdllmp.dll. A DLL with
		// other names, one of which (in the same folder) is the name it exports by, goes by that one
		BY_HANDLE_FILE_INFORMATION info;
		if (!::GetFileInformationByHandle(hFile, &info) || info.nNumberOfLinks < 2)
			return text;
		auto name = ExportedName(hFile);
		auto slash = text.rfind(L'\\');
		if (name.empty() || name.find_first_of(L"\\/:") != std::wstring::npos || slash == std::wstring::npos ||
			_wcsicmp(text.c_str() + slash + 1, name.c_str()) == 0)
			return text;
		auto other = text.substr(0, slash + 1) + name;
		if (!SameFile(hFile, other))
			return text;
		// with the case the folder has
		WIN32_FIND_DATA fd;
		auto find = ::FindFirstFile(other.c_str(), &fd);
		if (find == INVALID_HANDLE_VALUE)
			return other;
		::FindClose(find);
		return text.substr(0, slash + 1) + fd.cFileName;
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

	// a thread's registers, whichever the process's architecture
	class ThreadContext {
	public:
		bool Get(HANDLE hThread, bool wow64) {
			m_Wow64 = wow64;
#ifdef _WIN64
			if (wow64) {
				m_Wow.ContextFlags = WOW64_CONTEXT_FULL;
				return ::Wow64GetThreadContext(hThread, &m_Wow);
			}
#endif
			m_Native.ContextFlags = CONTEXT_FULL;
			return ::GetThreadContext(hThread, &m_Native);
		}
		bool Set(HANDLE hThread) {
#ifdef _WIN64
			if (m_Wow64)
				return ::Wow64SetThreadContext(hThread, &m_Wow);
#endif
			return ::SetThreadContext(hThread, &m_Native);
		}
		ULONG64 Pc() const {
#ifdef _WIN64
			return m_Wow64 ? m_Wow.Eip : m_Native.Rip;
#else
			return m_Native.Eip;
#endif
		}
		ULONG64 Sp() const {
#ifdef _WIN64
			return m_Wow64 ? m_Wow.Esp : m_Native.Rsp;
#else
			return m_Native.Esp;
#endif
		}
		ULONG64 Fp() const {
#ifdef _WIN64
			return m_Wow64 ? m_Wow.Ebp : m_Native.Rbp;
#else
			return m_Native.Ebp;
#endif
		}
		void SetPc(ULONG64 pc) {
#ifdef _WIN64
			if (m_Wow64)
				m_Wow.Eip = (DWORD)pc;
			else
				m_Native.Rip = pc;
#else
			m_Native.Eip = (DWORD)pc;
#endif
		}
		void SetTrapFlag() {
#ifdef _WIN64
			if (m_Wow64)
				m_Wow.EFlags |= TrapFlag;
			else
				m_Native.EFlags |= TrapFlag;
#else
			m_Native.EFlags |= TrapFlag;
#endif
		}
		// the first two arguments of a function the thread is at the first instruction of (stdcall for x86)
		std::pair<ULONG64, ULONG64> Arguments(HANDLE hProcess) const {
#ifdef _WIN64
			if (!m_Wow64)
				return { m_Native.Rcx, m_Native.Rdx };
#endif
			DWORD args[2]{};
			::ReadProcessMemory(hProcess, (PVOID)(ULONG_PTR)(Sp() + 4), args, sizeof(args), nullptr);
			return { args[0], args[1] };
		}
		DWORD Machine() const {
#ifdef _WIN64
			return m_Wow64 ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64;
#else
			return IMAGE_FILE_MACHINE_I386;
#endif
		}
		PVOID Raw() {
#ifdef _WIN64
			if (m_Wow64)
				return &m_Wow;
#endif
			return &m_Native;
		}

	private:
		CONTEXT m_Native{};
#ifdef _WIN64
		WOW64_CONTEXT m_Wow{};
#endif
		bool m_Wow64{};
	};
}

std::wstring UndecorateName(std::string const& name) {
	// MSVC's decorated names start with '?' (C++); C names (and those of other compilers) are left alone
	if (!name.starts_with('?'))
		return {};
	CHAR result[2048];
	std::lock_guard lock(DbgHelpMutex());
	if (::UnDecorateSymbolName(name.c_str(), result, _countof(result), UNDNAME_COMPLETE) == 0 || name == result)
		return {};
	return (PCWSTR)CString(result);
}

PCWSTR ProfileEvent::Name() const {
	switch (Type) {
		case Kind::ProcessStarted: return Child ? L"Child process started" : L"Process started";
		case Kind::StaticImportsLoaded: return L"Static imports loaded";
		case Kind::ModuleLoaded: return Caller.empty() ? L"Module loaded" : L"Module loaded at run time";
		case Kind::ModuleUnloaded: return L"Module unloaded";
		case Kind::GetProcAddress: return L"GetProcAddress";
		case Kind::ThreadStarted: return L"Thread started";
		case Kind::ThreadExited: return L"Thread exited";
		case Kind::DebugOutput: return L"Debug output";
		case Kind::Exception:
			if (Code == EXCEPTION_BREAKPOINT || Code == STATUS_WX86_BREAKPOINT)
				return L"Breakpoint";
			return FirstChance ? L"First-chance exception" : L"Second-chance exception";
		case Kind::ProcessExited: return Child ? L"Child process exited" : L"Process exited";
		case Kind::Error: return L"Error";
	}
	return L"";
}

std::wstring ProfileEvent::Details() const {
	auto name = [](std::wstring const& path) { return path.substr(path.rfind(L'\\') + 1); };
	// ", by app.exe!LoadPlugins+0x3A": the code that did it, where it's known
	auto by = [&] {
		return CallerText.empty() ? Caller.empty() ? L"" : L", by " + name(Caller) : L", by " + CallerText;
	};
	auto note = [&] { return Text.empty() ? L"" : L" (" + Text + L")"; };
	switch (Type) {
		case Kind::ProcessStarted:
			return std::format(L"{} at 0x{:X}", Path, Address);
		case Kind::StaticImportsLoaded:
			return L"The loader has mapped the program's static imports, and is about to initialize them";
		case Kind::ModuleLoaded:
			return std::format(L"{} at 0x{:X}", Path.empty() ? L"(no name)" : Path, Address) + by() + note();
		case Kind::ModuleUnloaded:
			return std::format(L"{} at 0x{:X}", Path, Address) + by() + note();
		case Kind::GetProcAddress: {
			auto module = Path.empty() ? std::format(L"0x{:X}", Address) : name(Path);
			std::wstring function;
			if (Function.empty())
				function = std::format(L"#{}", Ordinal);
			else {
				function = (PCWSTR)CString(Function.c_str());
				if (auto undecorated = UndecorateName(Function); !undecorated.empty())
					function += L" (" + undecorated + L")";
			}
			return module + L"!" + function + by() + note();
		}
		case Kind::ThreadStarted:
			return L"at " + Text;
		case Kind::ThreadExited:
		case Kind::ProcessExited:
			return std::format(L"exit code {} (0x{:X})", (int)Code, Code);
		case Kind::Exception:
			return std::format(L"0x{:08X}, {}", Code, Text);
		case Kind::DebugOutput:
		case Kind::Error:
			return Text;
	}
	return {};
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

bool Profiler::CanFollowChildProcesses() {
#ifdef _WIN64
	return true;
#else
	// a 32-bit debugger can't debug the 64-bit programs a child may be
	BOOL wow64 = FALSE;
	return ::IsWow64Process(::GetCurrentProcess(), &wow64) && !wow64;
#endif
}

bool Profiler::Start(std::wstring const& exe, std::wstring const& args, std::wstring const& folder, WORD machine,
	ProfileOptions const& options, HWND notify, UINT msg, std::wstring& error) {
	if (m_Thread.joinable())
		return false;
	m_Notify = notify;
	m_Message = msg;
	m_Machine = machine;
	m_Options = options;
	m_Options.ChildProcesses = options.ChildProcesses && CanFollowChildProcesses();
#ifndef _WIN64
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

void Profiler::Add(Process const& process, ProfileEvent ev) {
	ev.Time = DWORD(::GetTickCount64() - m_StartTime);
	ev.ProcessId = process.Id;
	ev.Child = process.Child;
	bool notify;
	{
		std::lock_guard lock(m_Lock);
		notify = m_Events.empty();
		m_Events.push_back(std::move(ev));
	}
	if (notify)
		::PostMessage(m_Notify, m_Message, 0, 0);
}

Profiler::LoadedModule const* Profiler::ModuleAt(Process const& process, ULONG64 address) {
	for (auto& m : process.Modules)
		if (address >= m.Base && address < m.Base + m.Size)
			return &m;
	return nullptr;
}

//
// "module!function+0x12": the function from the module's symbols, which are its exports unless a PDB is next to the
// program or where the image says it was built (dbghelp undecorates the names); "module+0x1234" without one
//
std::wstring Profiler::AddressText(Process& process, ULONG64 address) const {
	auto m = ModuleAt(process, address);
	if (m && process.SymbolsReady) {
		BYTE buffer[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(WCHAR)]{};
		auto symbol = (PSYMBOL_INFOW)buffer;
		symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
		symbol->MaxNameLen = MAX_SYM_NAME;
		DWORD64 displacement = 0;
		std::lock_guard lock(DbgHelpMutex());
		if (::SymFromAddrW(process.Handle, address, &displacement, symbol) && symbol->NameLen > 0) {
			std::wstring name(symbol->Name, symbol->NameLen);
			return displacement ? std::format(L"{}!{}+0x{:X}", m->Name(), name, displacement) : std::format(L"{}!{}", m->Name(), name);
		}
	}
	if (m)
		return std::format(L"{}+0x{:X}", m->Name(), address - m->Base);
	return std::format(L"0x{:X}", address);
}

void Profiler::Run(std::wstring exe, std::wstring args, std::wstring folder, std::promise<DWORD>& started) {
	auto cmdline = L"\"" + exe + L"\"" + (args.empty() ? L"" : L" " + args);
	STARTUPINFO si{ sizeof(si) };
	PROCESS_INFORMATION pi;
	DWORD flags = m_Options.ChildProcesses ? DEBUG_PROCESS : DEBUG_ONLY_THIS_PROCESS;
	if (!::CreateProcess(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, flags, nullptr,
		folder.empty() ? nullptr : folder.c_str(), &si, &pi)) {
		started.set_value(::GetLastError());
		return;
	}
	m_StartTime = ::GetTickCount64();
	m_RootId = pi.dwProcessId;
	started.set_value(ERROR_SUCCESS);	// 'started' is gone once Start sees this
	{
		std::lock_guard lock(DbgHelpMutex());
		// only the images' unwind data and exports are wanted (and a program's own PDB, if it's next to it), with
		// names undecorated
		::SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS |
			SYMOPT_DISABLE_SYMSRV_AUTODETECTION);
	}

	bool terminated = false;
	for (bool done = false; !done; ) {
		if (m_Stop && !terminated) {
			for (auto& [id, process] : m_Processes) {
				if (::TerminateProcess(process.Handle, 1))
					continue;
				if (auto hProcess = ::OpenProcess(PROCESS_TERMINATE, FALSE, id)) {
					::TerminateProcess(hProcess, 1);
					::CloseHandle(hProcess);
				}
			}
			if (m_Processes.empty())
				::TerminateProcess(pi.hProcess, 1);
			terminated = true;
		}
		DEBUG_EVENT ev;
		if (!::WaitForDebugEventEx(&ev, 200))
			continue;

		if (ev.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT) {
			ProcessCreated(ev);
			if (terminated)
				::TerminateProcess(ev.u.CreateProcessInfo.hProcess, 1);	// one that was being started as Stop came
			::ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, DBG_CONTINUE);
			continue;
		}
		auto it = m_Processes.find(ev.dwProcessId);
		if (it == m_Processes.end()) {
			::ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, DBG_CONTINUE);
			continue;
		}
		auto& process = it->second;

		DWORD status = DBG_CONTINUE;
		switch (ev.dwDebugEventCode) {
			case LOAD_DLL_DEBUG_EVENT: {
				auto& info = ev.u.LoadDll;
				ModuleLoaded(process, info.hFile, (ULONG64)info.lpBaseOfDll, info.lpImageName, info.fUnicode, ev.dwThreadId, false);
				if (info.hFile)
					::CloseHandle(info.hFile);
				break;
			}

			case UNLOAD_DLL_DEBUG_EVENT: {
				auto base = (ULONG64)ev.u.UnloadDll.lpBaseOfDll;
				auto module = std::ranges::find_if(process.Modules, [&](auto& m) { return m.Base == base; });
				if (module == process.Modules.end())
					break;	// the 64-bit layer's, in a 32-bit process
				// the thread is in the loader, freeing it for the code that called FreeLibrary
				auto [caller, where] = FindCaller(process, ev.dwThreadId);
				Add(process, { .Type = ProfileEvent::Kind::ModuleUnloaded, .ThreadId = ev.dwThreadId, .Path = module->Path,
					.Caller = std::move(caller), .CallerText = std::move(where), .Address = base });
				if (process.SymbolsReady) {
					std::lock_guard lock(DbgHelpMutex());
					::SymUnloadModule64(process.Handle, base);
				}
				std::erase_if(process.GetProcAddressBreakpoints, [&](auto& bp) { return bp.first >= module->Base && bp.first < module->Base + module->Size; });
				process.Modules.erase(module);
				break;
			}

			case CREATE_THREAD_DEBUG_EVENT:
				process.Threads[ev.dwThreadId] = ev.u.CreateThread.hThread;
				Add(process, { .Type = ProfileEvent::Kind::ThreadStarted, .ThreadId = ev.dwThreadId,
					.Text = AddressText(process, (ULONG64)ev.u.CreateThread.lpStartAddress) });
				break;

			case EXIT_THREAD_DEBUG_EVENT:
				process.Threads.erase(ev.dwThreadId);
				process.Stepping.erase(ev.dwThreadId);
				Add(process, { .Type = ProfileEvent::Kind::ThreadExited, .ThreadId = ev.dwThreadId, .Code = ev.u.ExitThread.dwExitCode });
				break;

			case EXCEPTION_DEBUG_EVENT: {
				auto& record = ev.u.Exception.ExceptionRecord;
				auto code = record.ExceptionCode;
				auto address = (ULONG64)record.ExceptionAddress;
				if ((code == EXCEPTION_BREAKPOINT || code == STATUS_WX86_BREAKPOINT) && OnGetProcAddressBreakpoint(process, ev.dwThreadId, address))
					break;
				if ((code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) && OnSingleStep(process, ev.dwThreadId))
					break;
				if (code == EXCEPTION_BREAKPOINT || code == STATUS_WX86_BREAKPOINT) {
					// the loader's breakpoint once the static imports are in (a 32-bit process has the 64-bit layer's first)
					bool loader = !process.LoaderBreakpoint && (code == (process.Wow64 ? STATUS_WX86_BREAKPOINT : EXCEPTION_BREAKPOINT));
					if (loader) {
						process.LoaderBreakpoint = true;
						Add(process, { .Type = ProfileEvent::Kind::StaticImportsLoaded, .ThreadId = ev.dwThreadId });
					}
					else if (!(process.Wow64 && code == EXCEPTION_BREAKPOINT && !process.LoaderBreakpoint)) {
						Add(process, { .Type = ProfileEvent::Kind::Exception, .ThreadId = ev.dwThreadId, .Text = AddressText(process, address),
							.Address = address, .Code = code, .FirstChance = ev.u.Exception.dwFirstChance != 0 });
					}
					break;	// continued: nothing else would handle it
				}
				status = DBG_EXCEPTION_NOT_HANDLED;
				// a thread's name (SetThreadDescription's old way), and debug output that comes as OUTPUT_DEBUG_STRING_EVENT too
				if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == DBG_PRINTEXCEPTION_WIDE_C)
					break;
				auto where = AddressText(process, address);
				if (auto name = ExceptionName(code))
					where = std::format(L"{} at {}", name, where);
				else
					where = L"at " + where;
				Add(process, { .Type = ProfileEvent::Kind::Exception, .ThreadId = ev.dwThreadId, .Text = std::move(where),
					.Address = address, .Code = code, .FirstChance = ev.u.Exception.dwFirstChance != 0 });
				break;
			}

			case OUTPUT_DEBUG_STRING_EVENT: {
				auto& info = ev.u.DebugString;
				std::wstring text;
				SIZE_T read = 0;
				if (info.fUnicode) {
					text.resize(info.nDebugStringLength);
					::ReadProcessMemory(process.Handle, info.lpDebugStringData, text.data(), text.size() * sizeof(WCHAR), &read);
					text.resize(read / sizeof(WCHAR));
					// the length may be in bytes: what follows the null isn't the string's
					text.resize(wcsnlen(text.c_str(), text.size()));
				}
				else {
					std::string ansi(info.nDebugStringLength, '\0');
					::ReadProcessMemory(process.Handle, info.lpDebugStringData, ansi.data(), ansi.size(), &read);
					ansi.resize(read);
					text = (PCWSTR)CString(ansi.c_str());
				}
				while (!text.empty() && (text.back() == L'\0' || text.back() == L'\n' || text.back() == L'\r'))
					text.pop_back();
				Add(process, { .Type = ProfileEvent::Kind::DebugOutput, .ThreadId = ev.dwThreadId, .Text = std::move(text) });
				break;
			}

			case RIP_EVENT:
				Add(process, { .Type = ProfileEvent::Kind::Error, .ThreadId = ev.dwThreadId,
					.Text = std::format(L"The process ended in a way the debugger couldn't follow (error {})", ev.u.RipInfo.dwError) });
				break;

			case EXIT_PROCESS_DEBUG_EVENT:
				Add(process, { .Type = ProfileEvent::Kind::ProcessExited, .ThreadId = ev.dwThreadId, .Code = ev.u.ExitProcess.dwExitCode });
				if (process.SymbolsReady) {
					std::lock_guard lock(DbgHelpMutex());
					::SymCleanup(process.Handle);
				}
				// the system closes the handles of the process and its threads it gave the debugger
				m_Processes.erase(it);
				// done when the program and the processes it started that are debugged have all ended
				done = m_Processes.empty();
				break;
		}
		::ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, status);
	}

	::CloseHandle(pi.hThread);
	::CloseHandle(pi.hProcess);
	m_Processes.clear();
	m_Running = false;
	::PostMessage(m_Notify, m_Message, 0, 0);
}

void Profiler::ProcessCreated(DEBUG_EVENT const& ev) {
	auto& info = ev.u.CreateProcessInfo;
	auto& process = m_Processes[ev.dwProcessId];
	process.Id = ev.dwProcessId;
	process.Handle = info.hProcess;
	process.Child = ev.dwProcessId != m_RootId;
	process.Threads[ev.dwThreadId] = info.hThread;
	auto [machine, size] = ReadImageHeader(info.hFile);
	process.Machine = machine ? machine : m_Machine;
#ifdef _WIN64
	process.Wow64 = process.Machine == IMAGE_FILE_MACHINE_I386;
#endif
	{
		std::lock_guard lock(DbgHelpMutex());
		// no symbol server: a PDB next to the program, or where the image says it was built
		auto path = PathFromHandle(info.hFile);
		auto search = path.substr(0, path.rfind(L'\\'));
		process.SymbolsReady = ::SymInitializeW(process.Handle, search.empty() ? nullptr : search.c_str(), FALSE);
	}
	ModuleLoaded(process, info.hFile, (ULONG64)info.lpBaseOfImage, info.lpImageName, info.fUnicode, ev.dwThreadId, true);
	if (info.hFile)
		::CloseHandle(info.hFile);
}

void Profiler::ModuleLoaded(Process& process, HANDLE hFile, ULONG64 base, PVOID imageName, bool unicode, DWORD tid, bool first) {
	auto path = PathFromHandle(hFile);
	if (path.empty() && imageName) {
		// a pointer, in the process, to the name (it may be missing, too)
		ULONG64 address = 0;
		::ReadProcessMemory(process.Handle, imageName, &address, process.Wow64 ? 4 : sizeof(PVOID), nullptr);
		if (address) {
			WCHAR name[MAX_PATH]{};
			if (unicode)
				::ReadProcessMemory(process.Handle, (PVOID)address, name, sizeof(name) - sizeof(WCHAR), nullptr);
			else {
				char ansi[MAX_PATH]{};
				::ReadProcessMemory(process.Handle, (PVOID)address, ansi, sizeof(ansi) - 1, nullptr);
				::MultiByteToWideChar(CP_ACP, 0, ansi, -1, name, _countof(name));
			}
			path = name;
		}
	}
	auto [machine, size] = ReadImageHeader(hFile);
	// a 32-bit process has the 64-bit layer that runs it (its ntdll, wow64*.dll) too: not the program's
	if (machine && machine != process.Machine)
		return;

	auto& module = process.Modules.emplace_back(path, base, size);
	if (!first && !process.Ntdll)
		process.Ntdll = base;	// the loader is always the first
	if (process.SymbolsReady) {
		std::lock_guard lock(DbgHelpMutex());
		::SymLoadModuleExW(process.Handle, nullptr, path.c_str(), nullptr, base, size, nullptr, 0);
	}
	if (m_Options.GetProcAddress && _wcsicmp(module.Name(), L"kernelbase.dll") == 0)
		SetGetProcAddressBreakpoints(process, module);
	if (first)
		Add(process, { .Type = ProfileEvent::Kind::ProcessStarted, .ThreadId = tid, .Path = std::move(path), .Address = base });
	else {
		auto [caller, where] = FindCaller(process, tid);
		Add(process, { .Type = ProfileEvent::Kind::ModuleLoaded, .ThreadId = tid, .Path = std::move(path),
			.Caller = std::move(caller), .CallerText = std::move(where), .Address = base });
	}
}

bool Profiler::WriteByte(Process& process, ULONG64 address, BYTE value) {
	auto p = (PVOID)address;
	DWORD protect = 0;
	if (!::VirtualProtectEx(process.Handle, p, 1, PAGE_EXECUTE_READWRITE, &protect))
		return false;
	bool ok = ::WriteProcessMemory(process.Handle, p, &value, 1, nullptr);
	::VirtualProtectEx(process.Handle, p, 1, protect, &protect);
	::FlushInstructionCache(process.Handle, p, 1);
	return ok;
}

//
// kernel32's GetProcAddress calls kernelbase's GetProcAddressForCaller, and Windows' own DLLs call kernelbase's
// GetProcAddress, which doesn't: both get a breakpoint at their first instruction (their first two arguments are the
// same). When a thread hits one, its arguments are read, the instruction is put back and the thread runs it alone
// (the trap flag); the single step that follows puts the breakpoint back. A call another thread makes in that
// instruction's time isn't seen
//
void Profiler::SetGetProcAddressBreakpoints(Process& process, LoadedModule const& kernelbase) {
	PEFile pe;
	if (!pe.Open(kernelbase.Path))
		return;
	for (auto& e : pe.GetExports()) {
		if ((e.FuncName != "GetProcAddress" && e.FuncName != "GetProcAddressForCaller") || !e.ForwarderName.empty() || e.FuncRVA == 0)
			continue;
		auto address = kernelbase.Base + e.FuncRVA;
		BYTE original = 0;
		if (::ReadProcessMemory(process.Handle, (PVOID)address, &original, 1, nullptr) && WriteByte(process, address, 0xCC))
			process.GetProcAddressBreakpoints[address] = original;
	}
}

bool Profiler::OnGetProcAddressBreakpoint(Process& process, DWORD tid, ULONG64 address) {
	auto bp = process.GetProcAddressBreakpoints.find(address);
	if (bp == process.GetProcAddressBreakpoints.end())
		return false;
	auto thread = process.Threads.find(tid);
	ThreadContext context;
	if (thread == process.Threads.end() || !context.Get(thread->second, process.Wow64))
		return false;
	auto [hModule, procName] = context.Arguments(process.Handle);
	// back to the instruction the breakpoint replaced, which runs once it's back in place, alone
	context.SetPc(address);
	context.SetTrapFlag();
	if (!context.Set(thread->second))
		return false;
	WriteByte(process, address, bp->second);
	process.Stepping[tid] = address;

	ProfileEvent ev{ .Type = ProfileEvent::Kind::GetProcAddress, .ThreadId = tid, .Address = hModule };
	if (procName <= 0xFFFF)
		ev.Ordinal = (WORD)procName;
	else {
		char name[512]{};
		SIZE_T read = 0;
		::ReadProcessMemory(process.Handle, (PVOID)procName, name, sizeof(name) - 1, &read);
		if (read == 0) {
			// the name may end before a page that isn't readable
			for (SIZE_T i = 0; i < sizeof(name) - 1 && ::ReadProcessMemory(process.Handle, (PVOID)(procName + i), name + i, 1, nullptr) && name[i]; i++)
				;
		}
		ev.Function = name;
	}
	// a null handle is the program's module; a handle with its low bits set is a file mapped as data
	if (hModule == 0 && !process.Modules.empty())
		ev.Path = process.Modules.front().Path;
	else if (auto m = ModuleAt(process, hModule); m && m->Base == hModule)
		ev.Path = m->Path;
	std::tie(ev.Caller, ev.CallerText) = FindCaller(process, tid);
	Add(process, std::move(ev));
	return true;
}

bool Profiler::OnSingleStep(Process& process, DWORD tid) {
	auto step = process.Stepping.find(tid);
	if (step == process.Stepping.end())
		return false;
	if (process.GetProcAddressBreakpoints.contains(step->second))
		WriteByte(process, step->second, 0xCC);
	process.Stepping.erase(step);
	return true;
}

//
// The thread is stopped in the loader (mapping or freeing a module) or in GetProcAddress: the first frame up its
// stack that isn't the loader's, kernelbase's or kernel32's is the code that asked. Only the loader's frames: the
// loader itself, for the static imports and what they bring in
//
std::pair<std::wstring, std::wstring> Profiler::FindCaller(Process& process, DWORD tid) {
	auto it = process.Threads.find(tid);
	ThreadContext context;
	if (it == process.Threads.end() || !process.SymbolsReady || !context.Get(it->second, process.Wow64))
		return {};
	auto hThread = it->second;

	STACKFRAME64 frame{};
	frame.AddrPC.Mode = frame.AddrStack.Mode = frame.AddrFrame.Mode = AddrModeFlat;
	frame.AddrPC.Offset = context.Pc();
	frame.AddrStack.Offset = context.Sp();
	frame.AddrFrame.Offset = context.Fp();

	LoadedModule const* caller = nullptr;
	ULONG64 pc = 0;
	{
		std::lock_guard lock(DbgHelpMutex());
		for (int i = 0; i < 64; i++) {
			if (!::StackWalk64(context.Machine(), process.Handle, hThread, &frame, context.Raw(), nullptr,
				::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr))
				break;
			if (frame.AddrPC.Offset == 0)
				break;
			auto m = ModuleAt(process, frame.AddrPC.Offset);
			if (!m)
				continue;
			auto name = m->Name();
			if (m->Base == process.Ntdll || _wcsicmp(name, L"kernelbase.dll") == 0 || _wcsicmp(name, L"kernel32.dll") == 0)
				continue;
			caller = m;
			pc = frame.AddrPC.Offset;
			break;
		}
	}
	if (!caller)
		return {};
	// the return address, as a debugger's call stack shows it
	return { caller->Path, AddressText(process, pc) };
}
