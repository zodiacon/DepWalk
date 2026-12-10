// FixtureRun.exe: what the profiler tests run (built with a PDB, so its functions have names). It loads FixtureLib.dll at
// run time, asks GetProcAddress for a function by name, one by ordinal, a C++ one (decorated) and one FixtureLib
// doesn't have, frees it and writes debug output. Then it runs itself with "child", which loads FixtureDelay.dll,
// and waits for it. The exit code is 0 if all went as expected.

#include <Windows.h>

int wmain(int argc, wchar_t* argv[]) {
	if (argc > 1 && wcscmp(argv[1], L"child") == 0) {
		auto delay = ::LoadLibraryW(L"FixtureDelay.dll");
		::OutputDebugStringW(L"FixtureRun child");
		return delay ? 0 : 2;
	}

	auto lib = ::LoadLibraryW(L"FixtureLib.dll");
	if (!lib)
		return 1;
	auto add = ::GetProcAddress(lib, "Add");
	auto hidden = ::GetProcAddress(lib, MAKEINTRESOURCEA(3));
	auto decorated = ::GetProcAddress(lib, "?Decorated@@YAHH@Z");
	auto missing = ::GetProcAddress(lib, "NoSuchExport");
	::FreeLibrary(lib);
	::OutputDebugStringW(L"FixtureRun done");
	if (!add || !hidden || !decorated || missing)
		return 3;

	WCHAR path[MAX_PATH], cmdline[MAX_PATH + 16];
	::GetModuleFileNameW(nullptr, path, MAX_PATH);
	wcscpy_s(cmdline, L"\"");
	wcscat_s(cmdline, path);
	wcscat_s(cmdline, L"\" child");
	STARTUPINFOW si{ sizeof(si) };
	PROCESS_INFORMATION pi;
	if (!::CreateProcessW(path, cmdline, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
		return 4;
	DWORD code = 5;
	if (::WaitForSingleObject(pi.hProcess, 30000) == WAIT_OBJECT_0)
		::GetExitCodeProcess(pi.hProcess, &code);
	::CloseHandle(pi.hProcess);
	::CloseHandle(pi.hThread);
	return code == 0 ? 0 : 5;
}
