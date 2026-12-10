// DepWalk's tests: a console program that returns the number of failed checks.
//
// Most tests use the fixtures that Tests\Fixtures\build.cmd makes before this project builds (in Fixtures\ next
// to this program), small binaries whose imports and exports are known: see the comments in their sources. The
// rest use the system's own files, checking only what holds on any Windows 10 or later. The report tests run
// DepWalk itself (DepWalk64.exe or DepWalk.exe, built into the same folder) with /report.
//
// The profiler is run on FixtureRun.exe. What needs a window (the tree, the lists, Compare, what the view does with
// the profiler's events) isn't covered, except through /report.

#include "pch.h"
#include "PEFile.h"
#include "ModuleResolver.h"
#include "ApiSets.h"
#include "FileDetails.h"
#include "RecentFilesManager.h"
#include "Profiler.h"
#include "Json.h"
#include "QuietTreeEvents.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <functional>
#include <filesystem>

CAppModule _Module;		// DepWalk's pch.h declares it

// ---- Tiny harness ------------------------------------------------------------

static int g_checks = 0;
static int g_failures = 0;
static const wchar_t* g_currentTest = L"";

static void Check(bool ok, const char* expr, int line) {
	g_checks++;
	if (!ok) {
		g_failures++;
		wprintf(L"  FAIL  %s:%d  %S\n", g_currentTest, line, expr);
	}
}

static void CheckStr(std::wstring const& actual, std::wstring const& expected, const char* expr, int line) {
	g_checks++;
	if (_wcsicmp(actual.c_str(), expected.c_str()) != 0) {
		g_failures++;
		wprintf(L"  FAIL  %s:%d  %S\n        got:  \"%s\"\n        want: \"%s\"\n", g_currentTest, line, expr, actual.c_str(), expected.c_str());
	}
}

static void CheckContains(std::wstring const& text, std::wstring const& part, const char* expr, int line) {
	g_checks++;
	if (text.find(part) == std::wstring::npos) {
		g_failures++;
		wprintf(L"  FAIL  %s:%d  %S\n        missing: \"%s\"\n", g_currentTest, line, expr, part.c_str());
	}
}

#define CHECK(expr)				Check((expr), #expr, __LINE__)
#define CHECK_STR(a, b)			CheckStr((a), (b), #a " == " #b, __LINE__)	// in any case, as paths and module names are
#define CHECK_CONTAINS(t, p)	CheckContains((t), (p), #t " contains " #p, __LINE__)

static std::vector<std::pair<const wchar_t*, void(*)()>>& Tests() {
	static std::vector<std::pair<const wchar_t*, void(*)()>> tests;
	return tests;
}

struct Registrar {
	Registrar(const wchar_t* name, void(*test)()) {
		Tests().emplace_back(name, test);
	}
};

#define TEST(name)										\
	static void name();									\
	static Registrar s_##name(L## #name, name);			\
	static void name()

// ---- Helpers --------------------------------------------------------------------

#ifdef _WIN64
constexpr WORD Machine = IMAGE_FILE_MACHINE_AMD64;
constexpr WORD OtherMachine = IMAGE_FILE_MACHINE_I386;
constexpr PCWSTR DepWalkExe = L"DepWalk64.exe";
#else
constexpr WORD Machine = IMAGE_FILE_MACHINE_I386;
constexpr WORD OtherMachine = IMAGE_FILE_MACHINE_AMD64;
constexpr PCWSTR DepWalkExe = L"DepWalk.exe";
#endif

static std::wstring const& ExeDir() {
	static std::wstring dir = [] {
		WCHAR path[MAX_PATH];
		::GetModuleFileName(nullptr, path, _countof(path));
		*wcsrchr(path, L'\\') = 0;
		return std::wstring(path);
	}();
	return dir;
}

static std::wstring Fixture(PCWSTR name) {
	return ExeDir() + L"\\Fixtures\\" + name;
}

static std::wstring SystemFile(PCWSTR name) {
	WCHAR dir[MAX_PATH];
	::GetSystemDirectory(dir, _countof(dir));
	return std::wstring(dir) + L"\\" + name;
}

// the system folder of the other architecture, as this process sees it ("" if there's none)
static std::wstring OtherSystemDir() {
	WCHAR dir[MAX_PATH];
#ifdef _WIN64
	if (!::GetSystemWow64Directory(dir, _countof(dir)))
		return {};
	return dir;
#else
	BOOL wow = FALSE;
	if (!::IsWow64Process(::GetCurrentProcess(), &wow) || !wow)
		return {};
	::GetWindowsDirectory(dir, _countof(dir));
	return std::wstring(dir) + L"\\Sysnative";
#endif
}

static bool FileExists(std::wstring const& path) {
	return ::GetFileAttributes(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// a new, empty folder under %TEMP%, deleted with what's in it at the end of the scope
class TempDir {
public:
	TempDir() {
		WCHAR temp[MAX_PATH];
		::GetTempPath(_countof(temp), temp);
		m_Path = std::format(L"{}DepWalkTests-{}-{}", temp, ::GetCurrentProcessId(), s_Count++);
		::CreateDirectory(m_Path.c_str(), nullptr);
	}
	~TempDir() {
		std::error_code error;
		std::filesystem::remove_all(m_Path, error);
	}
	std::wstring File(PCWSTR name) const {
		return m_Path + L"\\" + name;
	}
	std::wstring Copy(std::wstring const& from, PCWSTR name) const {
		auto to = File(name);
		::CopyFile(from.c_str(), to.c_str(), FALSE);
		return to;
	}
	std::wstring const& Path() const {
		return m_Path;
	}

private:
	std::wstring m_Path;
	static inline int s_Count = 0;
};

static PEFile OpenPE(std::wstring const& path) {
	PEFile pe;
	if (!pe.Open(path))
		wprintf(L"        (can't open %s)\n", path.c_str());
	return pe;
}

static PEExportFunction const* FindExport(PEFile const& pe, std::string_view name) {
	for (auto& e : pe.GetExports())
		if (e.FuncName == name)
			return &e;
	return nullptr;
}

static PEExportFunction const* FindExport(PEFile const& pe, DWORD ordinal) {
	for (auto& e : pe.GetExports())
		if (e.Ordinal == ordinal)
			return &e;
	return nullptr;
}

static PEImportModule const* FindImport(std::vector<PEImportModule> const& imports, std::string_view name) {
	for (auto& m : imports)
		if (_stricmp(m.ModuleName.c_str(), std::string(name).c_str()) == 0)
			return &m;
	return nullptr;
}

static bool ImportsName(PEImportModule const* module, std::string_view name) {
	return module && std::ranges::any_of(module->Functions, [&](auto& f) { return f.FuncName == name; });
}

static bool ImportsOrdinal(PEImportModule const* module, WORD ordinal) {
	return module && std::ranges::any_of(module->Functions, [&](auto& f) { return f.FuncName.empty() && f.Ordinal == ordinal; });
}

static std::wstring Lower(std::wstring s) {
	std::ranges::transform(s, s.begin(), ::towlower);
	return s;
}

// runs DepWalk /report <output> <image> and returns its exit code (-1 if it couldn't run or didn't end)
static int RunReport(std::wstring const& output, std::wstring const& image) {
	auto exe = ExeDir() + L"\\" + DepWalkExe;
	auto cmdline = std::format(L"\"{}\" /report \"{}\" \"{}\"", exe, output, image);
	STARTUPINFO si{ sizeof(si) };
	PROCESS_INFORMATION pi;
	if (!::CreateProcess(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
		wprintf(L"        (can't run %s: error %u)\n", exe.c_str(), ::GetLastError());
		return -1;
	}
	DWORD code = (DWORD)-1;
	if (::WaitForSingleObject(pi.hProcess, 120000) == WAIT_OBJECT_0)
		::GetExitCodeProcess(pi.hProcess, &code);
	else
		::TerminateProcess(pi.hProcess, 99);
	::CloseHandle(pi.hProcess);
	::CloseHandle(pi.hThread);
	return (int)code;
}

static std::string ReadBytes(std::wstring const& path) {
	std::ifstream in(path, std::ios::binary);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

// a UTF-8 file without its BOM
static std::wstring ReadUtf8(std::wstring const& path) {
	auto bytes = ReadBytes(path);
	if (bytes.starts_with("\xEF\xBB\xBF"))
		bytes.erase(0, 3);
	std::wstring text(bytes.size(), 0);
	text.resize(::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), text.data(), (int)text.size()));
	return text;
}

static bool EndsWith(std::wstring const& text, std::wstring const& end) {
	return text.size() >= end.size() && _wcsicmp(text.c_str() + text.size() - end.size(), end.c_str()) == 0;
}

// the brackets nest, outside of strings
static bool IsBalancedJson(std::wstring const& text) {
	std::wstring open;
	bool inString = false;
	for (size_t i = 0; i < text.size(); i++) {
		auto ch = text[i];
		if (inString) {
			if (ch == L'\\')
				i++;
			else if (ch == L'"')
				inString = false;
			continue;
		}
		if (ch == L'"')
			inString = true;
		else if (ch == L'{' || ch == L'[')
			open += ch;
		else if (ch == L'}' || ch == L']') {
			if (open.empty() || open.back() != (ch == L'}' ? L'{' : L'['))
				return false;
			open.pop_back();
		}
	}
	return open.empty() && !inString;
}

// runs the program under the profiler to its end (a minute at most) and returns what happened
static std::vector<ProfileEvent> Profile(std::wstring const& exe, ProfileOptions const& options) {
	Profiler profiler;
	std::wstring error;
	if (!profiler.Start(exe, L"", L"", Machine, options, nullptr, 0, error)) {
		wprintf(L"        (can't profile: %s)\n", error.c_str());
		return {};
	}
	std::vector<ProfileEvent> events;
	auto start = ::GetTickCount64();
	while (profiler.IsRunning()) {
		if (::GetTickCount64() - start > 60000) {
			wprintf(L"        (still running after a minute: stopped)\n");
			profiler.Stop();
			start = ::GetTickCount64();
		}
		std::ranges::move(profiler.TakeEvents(), std::back_inserter(events));
		::Sleep(50);
	}
	std::ranges::move(profiler.TakeEvents(), std::back_inserter(events));
	// DEPWALK_TESTS_EVENTS=1 prints them, as the log would show them
	if (::GetEnvironmentVariable(L"DEPWALK_TESTS_EVENTS", nullptr, 0))
		for (auto& e : events)
			wprintf(L"        %6u %5u %5u  %-25s %s\n", e.Time, e.ProcessId, e.ThreadId, e.Name(), e.Details().c_str());
	return events;
}

// ---- PEFile ---------------------------------------------------------------------

TEST(PE_OpenFailsForMissingFile) {
	PEFile pe;
	CHECK(!pe.Open(Fixture(L"NoSuchFile.dll")));
	CHECK(!pe.IsLoaded());
}

TEST(PE_OpenFailsForNonImage) {
	TempDir dir;
	auto path = dir.File(L"text.dll");
	std::ofstream(path) << "This is not a PE image, just some text that's long enough to look like a header.";
	PEFile pe;
	CHECK(!pe.Open(path));
}

TEST(PE_Headers) {
	auto lib = OpenPE(Fixture(L"FixtureLib.dll"));
	CHECK(lib.IsLoaded());
	CHECK(lib.Is64() == (sizeof(void*) == 8));
	CHECK(lib.GetHeaders().File.Machine == Machine);
	CHECK((lib.GetHeaders().File.Characteristics & IMAGE_FILE_DLL) != 0);
	CHECK(lib.GetHeaders().EntryPoint == 0);	// /noentry
	CHECK(lib.GetFileSize() > 0);
	CHECK_STR(lib.GetPath(), Fixture(L"FixtureLib.dll"));

	auto app = OpenPE(Fixture(L"FixtureApp.exe"));
	CHECK((app.GetHeaders().File.Characteristics & IMAGE_FILE_DLL) == 0);
	CHECK(app.GetHeaders().Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI);
	CHECK(app.GetHeaders().EntryPoint != 0);
}

TEST(PE_ExportsByName) {
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	CHECK(pe.GetExports().size() == 10);
	for (auto name : { "Add", "Multiply", "?Decorated@@YAHH@Z", "TlsCallback" }) {
		auto e = FindExport(pe, name);
		CHECK(e && e->FuncRVA != 0 && e->NameRVA != 0 && e->ForwarderName.empty());
	}
	// ordinals are unique, and include the directory's base (3: the lowest ordinal the .def gives)
	std::set<DWORD> ordinals;
	for (auto& e : pe.GetExports())
		ordinals.insert(e.Ordinal);
	CHECK(ordinals.size() == pe.GetExports().size());
	CHECK(*ordinals.begin() == 3);
}

TEST(PE_ExportByOrdinalOnly) {
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	auto e = FindExport(pe, 3);	// Hidden, NONAME
	CHECK(e != nullptr);
	if (e) {
		CHECK(e->FuncName.empty());
		CHECK(e->NameRVA == 0);
		CHECK(e->FuncRVA != 0);
		CHECK(e->ForwarderName.empty());
	}
	CHECK(FindExport(pe, "Hidden") == nullptr);
}

TEST(PE_Forwarders) {
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	auto byName = FindExport(pe, "FwdByName");
	CHECK(byName && byName->ForwarderName == "kernel32.GetTickCount");
	auto byOrdinal = FindExport(pe, "FwdByOrdinal");
	CHECK(byOrdinal && byOrdinal->ForwarderName == "FixtureGone.#1");
	auto missing = FindExport(pe, "FwdMissing");
	CHECK(missing && missing->ForwarderName == "kernel32.NoSuchFunctionInKernel32");
	auto decorated = FindExport(pe, "FwdDecorated");
	CHECK(decorated && decorated->ForwarderName == "kernel32.?NoSuchCpp@@YAHXZ");
	// forwarded and exported by ordinal only: LIEF names it after its forwarder, and doesn't mark it forwarded
	auto noName = FindExport(pe, 7);
	CHECK(noName != nullptr);
	if (noName) {
		CHECK(noName->FuncName.empty());
		CHECK(noName->ForwarderName == "FixtureGone.#1");
	}
}

TEST(PE_ImportsByNameAndOrdinal) {
	auto pe = OpenPE(Fixture(L"FixtureApp.exe"));
	auto lib = FindImport(pe.GetImports(), "FixtureLib.dll");
	CHECK(lib != nullptr);
	for (auto name : { "Add", "Multiply", "FwdByName", "FwdByOrdinal", "FwdMissing", "FwdDecorated" })
		CHECK(ImportsName(lib, name));
	CHECK(ImportsOrdinal(lib, 3));		// Hidden
	CHECK(ImportsOrdinal(lib, 7));		// FwdNoName
	CHECK(lib && lib->Functions.size() == 8);
	CHECK(ImportsName(FindImport(pe.GetImports(), "FixtureGone.dll"), "GoneFunc"));
	CHECK(FindImport(pe.GetImports(), "kernel32.dll") != nullptr);	// the C runtime's
	CHECK(FindImport(pe.GetImports(), "FixtureDelay.dll") == nullptr);
}

TEST(PE_DelayImports) {
	auto pe = OpenPE(Fixture(L"FixtureApp.exe"));
	CHECK(pe.GetDelayImports().size() == 1);
	CHECK(ImportsName(FindImport(pe.GetDelayImports(), "FixtureDelay.dll"), "DelayFunc"));

	auto clean = OpenPE(Fixture(L"FixtureClean.exe"));
	CHECK(clean.GetDelayImports().empty());
}

TEST(PE_NoImports) {
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	CHECK(pe.GetImports().empty());
	CHECK(pe.GetDelayImports().empty());

	auto clean = OpenPE(Fixture(L"FixtureClean.exe"));
	CHECK(clean.GetImports().size() == 1);
	CHECK(ImportsName(FindImport(clean.GetImports(), "FixtureLib.dll"), "Add"));
}

TEST(PE_SectionsAndDirectories) {
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	CHECK(std::ranges::any_of(pe.GetSections(), [](auto& s) { return s.Name == ".text"; }));
	auto& dirs = pe.GetDataDirectories();
	CHECK(dirs.size() > IMAGE_DIRECTORY_ENTRY_IMPORT);
	if (dirs.size() > IMAGE_DIRECTORY_ENTRY_IMPORT) {
		CHECK(dirs[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress != 0);
		CHECK(!dirs[IMAGE_DIRECTORY_ENTRY_EXPORT].Section.empty());
		CHECK(dirs[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress == 0);
	}
	CHECK(!pe.GetClrHeader());
}

TEST(PE_SystemDll) {
	auto pe = OpenPE(SystemFile(L"kernel32.dll"));
	CHECK(pe.IsLoaded());
	CHECK(pe.GetHeaders().File.Machine == Machine);
	CHECK(pe.GetExports().size() > 1000);
	// kernel32's HeapAlloc has been forwarded to ntdll's RtlAllocateHeap since Windows 7
	auto heapAlloc = FindExport(pe, "HeapAlloc");
	CHECK(heapAlloc && _stricmp(heapAlloc->ForwarderName.c_str(), "NTDLL.RtlAllocateHeap") == 0);
	CHECK(FindImport(pe.GetImports(), "ntdll.dll") != nullptr);
	CHECK(std::ranges::any_of(pe.GetResourceTypes(), [](auto& t) { return t.Name.empty() && t.Id == 16 && t.Count > 0; }));	// RT_VERSION
	CHECK(std::ranges::any_of(pe.GetDebugEntries(), [](auto& d) { return d.Type == IMAGE_DEBUG_TYPE_CODEVIEW && d.PdbPath.ends_with(".pdb") && d.PdbGuid; }));
	CHECK(pe.GetLoadConfig().has_value());
}

TEST(PE_Tls) {
	// FixtureLib's own TLS directory: one callback, which it exports too, and no data
	auto pe = OpenPE(Fixture(L"FixtureLib.dll"));
	auto& tls = pe.GetTls();
	CHECK(tls.has_value());
	auto callback = FindExport(pe, "TlsCallback");
	CHECK(callback != nullptr);
	if (tls && callback) {
		CHECK(tls->Callbacks.size() == 1);
		CHECK(tls->Callbacks.size() == 1 && tls->Callbacks[0] == callback->FuncRVA);
		CHECK(tls->TemplateSize == 0);
		CHECK(tls->ZeroFill == 0);
	}
	// no C runtime, no TLS
	CHECK(!OpenPE(Fixture(L"FixtureClean.exe")).GetTls());
}

TEST(PE_LoadConfig) {
	// Windows' own DLLs have a /GS cookie and Control Flow Guard
	auto pe = OpenPE(SystemFile(L"kernel32.dll"));
	auto& config = pe.GetLoadConfig();
	CHECK(config.has_value());
	if (config) {
		CHECK(config->Size >= (Machine == IMAGE_FILE_MACHINE_I386 ? 0x40u : 0x70u));
		CHECK(config->SecurityCookie != 0);
		CHECK(config->GuardFlags & IMAGE_GUARD_CF_INSTRUMENTED);
		CHECK(config->GuardCFFunctionCount > 0);
		if (Machine == IMAGE_FILE_MACHINE_I386)
			CHECK(config->SEHandlerTable != 0);
	}
	// no C runtime, no load configuration
	CHECK(!OpenPE(Fixture(L"FixtureClean.exe")).GetLoadConfig());
}

TEST(PE_Reopen) {
	PEFile pe;
	CHECK(pe.Open(Fixture(L"FixtureLib.dll")));
	CHECK(pe.Open(Fixture(L"FixtureApp.exe")));	// replaces what the first one read
	CHECK(pe.GetExports().empty());
	CHECK(!pe.GetImports().empty());
	pe.Close();
	CHECK(!pe.IsLoaded());
}

// ---- ModuleResolver -------------------------------------------------------------

TEST(Resolver_ImageFolder) {
	ModuleResolver resolver(Fixture(L"FixtureApp.exe"), Machine, false);
	auto lib = resolver.Resolve(L"FixtureLib.dll");
	CHECK(lib && !lib->MachineMismatch && !lib->SideBySide);
	if (lib)
		CHECK_STR(lib->Path, Fixture(L"FixtureLib.dll"));
	auto upper = resolver.Resolve(L"FIXTURELIB.DLL");
	CHECK(upper && _wcsicmp(upper->Path.c_str(), Fixture(L"FixtureLib.dll").c_str()) == 0);
}

TEST(Resolver_Missing) {
	ModuleResolver resolver(Fixture(L"FixtureApp.exe"), Machine, false);
	CHECK(!resolver.Resolve(L"FixtureGone.dll"));	// in Fixtures\Gone, where the loader doesn't look
	CHECK(!resolver.Resolve(L"NoSuchModule-1234.dll"));
}

TEST(Resolver_KnownDllBeforeImageFolder) {
	TempDir dir;
	auto exe = dir.Copy(Fixture(L"FixtureClean.exe"), L"App.exe");
	dir.Copy(SystemFile(L"kernel32.dll"), L"kernel32.dll");
	ModuleResolver resolver(exe, Machine, false);
	CHECK(ModuleResolver::KnownDlls(Machine != IMAGE_FILE_MACHINE_AMD64 && !OtherSystemDir().empty()).contains(L"KERNEL32.dll"));
	auto r = resolver.Resolve(L"kernel32.dll");
	CHECK(r.has_value());
	if (r)
		CHECK_STR(r->Path, resolver.SystemDirectory() + L"\\kernel32.dll");
}

// a system DLL that isn't a KnownDLL, which the image's folder can therefore override
static PCWSTR NonKnownSystemDll() {
	bool wow = Machine != IMAGE_FILE_MACHINE_AMD64 && !OtherSystemDir().empty();
	for (auto name : { L"xmllite.dll", L"version.dll", L"dbghelp.dll", L"winhttp.dll", L"dwmapi.dll" })
		if (!ModuleResolver::KnownDlls(wow).contains(name) && FileExists(SystemFile(name)))
			return name;
	return nullptr;
}

TEST(Resolver_ImageFolderBeforeSystem) {
	auto name = NonKnownSystemDll();
	CHECK(name != nullptr);
	if (!name)
		return;
	TempDir dir;
	auto exe = dir.Copy(Fixture(L"FixtureClean.exe"), L"App.exe");
	auto local = dir.Copy(SystemFile(name), name);
	ModuleResolver resolver(exe, Machine, false);
	auto r = resolver.Resolve(name);
	CHECK(r.has_value());
	if (r)
		CHECK_STR(r->Path, local);
}

TEST(Resolver_SkipsOtherArchitecture) {
	auto name = NonKnownSystemDll();
	auto other = OtherSystemDir();
	if (!name || other.empty() || !FileExists(other + L"\\" + name)) {
		wprintf(L"        (skipped: no other architecture's %s)\n", name ? name : L"DLL");
		return;
	}
	TempDir dir;
	auto exe = dir.Copy(Fixture(L"FixtureClean.exe"), L"App.exe");
	dir.Copy(other + L"\\" + name, name);
	CHECK(ModuleResolver::ReadMachine(dir.File(name).c_str()) == OtherMachine);
	// the image folder's copy is for the other architecture: the loader goes on to the system's
	ModuleResolver resolver(exe, Machine, false);
	auto r = resolver.Resolve(name);
	CHECK(r && !r->MachineMismatch);
	if (r)
		CHECK_STR(r->Path, resolver.SystemDirectory() + L"\\" + name);

	// when the other architecture's file is the only one, it's returned as a mismatch
	dir.Copy(other + L"\\" + name, L"OtherOnly.dll");
	auto mismatch = resolver.Resolve(L"OtherOnly.dll");
	CHECK(mismatch && mismatch->MachineMismatch);
	if (mismatch)
		CHECK_STR(mismatch->Path, dir.File(L"OtherOnly.dll"));
}

// runs the program to its end (10 seconds at most) and returns its exit code: STATUS_DLL_NOT_FOUND if the loader
// didn't find an import. The error mode is inherited, so the loader shows no message box for that
static std::optional<DWORD> RunProgram(std::wstring const& exe) {
	auto mode = ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
	STARTUPINFO si{ sizeof(si) };
	PROCESS_INFORMATION pi;
	auto cmd = L"\"" + exe + L"\"";
	bool started = ::CreateProcess(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
	::SetErrorMode(mode);
	if (!started)
		return std::nullopt;
	std::optional<DWORD> code;
	if (::WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0) {
		DWORD exit;
		if (::GetExitCodeProcess(pi.hProcess, &exit))
			code = exit;
	}
	else
		::TerminateProcess(pi.hProcess, 1);
	::CloseHandle(pi.hThread);
	::CloseHandle(pi.hProcess);
	return code;
}

constexpr DWORD DllNotFound = 0xC0000135;	// STATUS_DLL_NOT_FOUND

TEST(Resolver_DependentLoadFlags) {
	// System32 only: FixtureLib, beside the program, isn't found, and the program doesn't start
	auto exe = Fixture(L"FixtureFlags.exe");
	auto pe = OpenPE(exe);
	auto& config = pe.GetLoadConfig();
	CHECK(config && config->DependentLoadFlags == LOAD_LIBRARY_SEARCH_SYSTEM32);
	ModuleResolver resolver(exe, Machine, false);
	CHECK(!resolver.Resolve(L"FixtureLib.dll", exe, LOAD_LIBRARY_SEARCH_SYSTEM32));
	auto kernel32 = resolver.Resolve(L"kernel32.dll", exe, LOAD_LIBRARY_SEARCH_SYSTEM32);
	CHECK(kernel32 && _wcsicmp(kernel32->Path.c_str(), (resolver.SystemDirectory() + L"\\kernel32.dll").c_str()) == 0);
	// without the flags, the standard search finds it beside the program
	auto standard = resolver.Resolve(L"FixtureLib.dll", exe);
	CHECK(standard && !standard->Restricted);
	CHECK(RunProgram(exe) == DllNotFound);

	// the application's folder too: found, and it runs
	auto app = Fixture(L"FixtureFlagsApp.exe");
	CHECK(OpenPE(app).GetLoadConfig()->DependentLoadFlags == (LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
	ModuleResolver appResolver(app, Machine, false);
	auto lib = appResolver.Resolve(L"FixtureLib.dll", app, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	CHECK(lib && lib->Restricted);
	if (lib)
		CHECK_STR(lib->Path, Fixture(L"FixtureLib.dll"));
	CHECK(RunProgram(app) == 0);

	// the DLL's folder: the importer's, not the program's
	TempDir dir;
	::CreateDirectory(dir.File(L"sub").c_str(), nullptr);
	auto importer = dir.Copy(Fixture(L"FixtureLib.dll"), L"sub\\Importer.dll");
	dir.Copy(Fixture(L"FixtureLib.dll"), L"sub\\Neighbor.dll");
	ModuleResolver dllResolver(Fixture(L"FixtureApp.exe"), Machine, false);
	auto neighbor = dllResolver.Resolve(L"Neighbor.dll", importer, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
	CHECK(neighbor && neighbor->Restricted);
	if (neighbor)
		CHECK_STR(neighbor->Path, dir.File(L"sub\\Neighbor.dll"));
	CHECK(!dllResolver.Resolve(L"Neighbor.dll", importer, LOAD_LIBRARY_SEARCH_SYSTEM32));
}

// whether the program has a manifest, embedded or beside it, which turns .local off (without DevOverrideEnable)
static bool DotLocalHonored(std::wstring const& exe) {
	CRegKey key;
	DWORD value = 0;
	if (key.Open(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options", KEY_READ) == ERROR_SUCCESS &&
		key.QueryDWORDValue(L"DevOverrideEnable", value) == ERROR_SUCCESS && value)
		return true;
	if (FileExists(exe + L".manifest"))
		return false;
	auto hModule = ::LoadLibraryEx(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
	bool manifest = hModule && ::FindResource(hModule, MAKEINTRESOURCE(1), RT_MANIFEST);
	if (hModule)
		::FreeLibrary(hModule);
	return !manifest;
}

TEST(Resolver_DotLocal) {
	// FixtureLib only in App.exe.local: found there, if .local is honored, and the program agrees
	TempDir dir;
	auto exe = dir.Copy(Fixture(L"FixtureClean.exe"), L"App.exe");
	::CreateDirectory(dir.File(L"App.exe.local").c_str(), nullptr);
	auto redirected = dir.Copy(Fixture(L"FixtureLib.dll"), L"App.exe.local\\FixtureLib.dll");
	dir.Copy(SystemFile(L"kernel32.dll"), L"App.exe.local\\kernel32.dll");
	ModuleResolver resolver(exe, Machine, false);
	auto lib = resolver.Resolve(L"FixtureLib.dll", exe);
	auto honored = DotLocalHonored(exe);
	if (honored) {
		CHECK_STR(resolver.DotLocalDirectory(), dir.File(L"App.exe.local"));
		CHECK(lib && lib->DotLocal);
		if (lib)
			CHECK_STR(lib->Path, redirected);
		CHECK(RunProgram(exe) == 3);	// Add(1, 2)
	}
	else {
		wprintf(L"        (the program has a manifest: .local is ignored)\n");
		CHECK(resolver.DotLocalDirectory().empty());
		CHECK(!lib);
		CHECK(RunProgram(exe) == DllNotFound);
	}
	// a known DLL isn't redirected
	auto kernel32 = resolver.Resolve(L"kernel32.dll", exe);
	CHECK(kernel32 && !kernel32->DotLocal);

	// no .local: nothing's redirected
	TempDir plain;
	auto plainExe = plain.Copy(Fixture(L"FixtureClean.exe"), L"App.exe");
	CHECK(ModuleResolver(plainExe, Machine, false).DotLocalDirectory().empty());
}

TEST(Resolver_ReadMachine) {
	CHECK(ModuleResolver::ReadMachine(Fixture(L"FixtureLib.dll").c_str()) == Machine);
	CHECK(ModuleResolver::ReadMachine(SystemFile(L"kernel32.dll").c_str()) == Machine);
	CHECK(!ModuleResolver::ReadMachine(Fixture(L"NoSuchFile.dll").c_str()));
	CHECK(ModuleResolver::IsCompatibleMachine(Machine, Machine));
	CHECK(!ModuleResolver::IsCompatibleMachine(IMAGE_FILE_MACHINE_AMD64, IMAGE_FILE_MACHINE_I386));
	CHECK(!ModuleResolver::IsCompatibleMachine(IMAGE_FILE_MACHINE_I386, IMAGE_FILE_MACHINE_AMD64));
}

TEST(Resolver_KernelMode) {
#ifdef _WIN64
	// a driver's imports: the system folder, then System32\drivers
	auto ntfs = SystemFile(L"drivers\\ntfs.sys");
	auto machine = ModuleResolver::ReadMachine(ntfs.c_str());
	CHECK(machine.has_value());
	if (!machine)
		return;
	ModuleResolver resolver(ntfs, *machine, true);
	auto kernel = resolver.Resolve(L"ntoskrnl.exe");
	CHECK(kernel.has_value());
	if (kernel)
		CHECK_STR(kernel->Path, SystemFile(L"ntoskrnl.exe"));
	auto fltmgr = resolver.Resolve(L"FLTMGR.SYS");
	CHECK(fltmgr.has_value());
	if (fltmgr)
		CHECK_STR(fltmgr->Path, SystemFile(L"drivers\\FLTMGR.SYS"));
#else
	wprintf(L"        (skipped in the 32-bit build)\n");
#endif
}

// ---- API sets ---------------------------------------------------------------------

TEST(ApiSets_Schema) {
	CHECK(IsApiSetSchemaSupported());
	CHECK(ApiSetSchemaVersion() == 6);
	CHECK(ApiSetContractCount() > 100);
}

TEST(ApiSets_DefaultHost) {
	auto host = ResolveApiSetHost(L"api-ms-win-core-file-l1-1-0.dll");
	CHECK(host.has_value());
	if (host)
		CHECK_STR(*host, L"kernelbase.dll");
	// in any case, with or without the extension, and with any version of the contract
	for (auto name : { L"API-MS-WIN-CORE-FILE-L1-1-0.DLL", L"api-ms-win-core-file-l1-1-0", L"api-ms-win-core-file-l1-2-0.dll" }) {
		auto other = ResolveApiSetHost(name);
		CHECK(other && _wcsicmp(other->c_str(), L"kernelbase.dll") == 0);
	}
	auto heap = ResolveApiSetHost(L"api-ms-win-core-rtlsupport-l1-1-0.dll");
	CHECK(heap && _wcsicmp(heap->c_str(), L"ntdll.dll") == 0);
}

TEST(ApiSets_UnknownContract) {
	CHECK(!ResolveApiSetHost(L"api-ms-win-no-such-contract-l1-1-0.dll"));
	CHECK(!ResolveApiSetHost(L"ext-ms-win-no-such-contract-l1-1-0.dll"));
}

TEST(ApiSets_Importer) {
	// an importer the schema has no exception for gets the default host
	auto host = ResolveApiSetHost(L"api-ms-win-core-file-l1-1-0.dll", L"FixtureApp.exe");
	CHECK(host && _wcsicmp(host->c_str(), L"kernelbase.dll") == 0);
}

// ---- File details -------------------------------------------------------------------

TEST(Version_Text) {
	CHECK_STR(VersionDetails::VersionText(0), L"");
	CHECK_STR(VersionDetails::VersionText((10ULL << 48) | (0ULL << 32) | (26100ULL << 16) | 1), L"10.0.26100.1");
	CHECK_STR(VersionDetails::VersionText(1ULL << 48), L"1.0.0.0");
}

TEST(Version_SystemFile) {
	auto version = ReadVersionDetails(SystemFile(L"kernel32.dll"));
	CHECK((version.FileVersion >> 48) == 10);	// needs the manifest's supportedOS, or Windows reports 6.2
	CHECK(version.ProductVersion != 0);
	CHECK_CONTAINS(version.Company, L"Microsoft");
	CHECK(!version.Description.empty());
}

TEST(Version_None) {
	auto version = ReadVersionDetails(Fixture(L"FixtureLib.dll"));
	CHECK(version.FileVersion == 0);
	CHECK(version.Company.empty());
	CHECK(ReadVersionDetails(Fixture(L"NoSuchFile.dll")).FileVersion == 0);
}

TEST(Signature_SystemFile) {
	auto sig = ReadSignature(SystemFile(L"kernel32.dll"));
	CHECK(sig.Status == SignatureDetails::State::Signed);
	CHECK_CONTAINS(sig.Signer, L"Microsoft");
	CHECK_CONTAINS(sig.Text(), L"Microsoft");
}

TEST(Signature_NotSigned) {
	auto sig = ReadSignature(Fixture(L"FixtureLib.dll"));
	CHECK(sig.Status == SignatureDetails::State::NotSigned);
	CHECK_STR(sig.Text(), L"(not signed)");
}

// ---- Recent files ---------------------------------------------------------------------

TEST(Recent_MostRecentFirst) {
	RecentFilesManager mru;
	CHECK(mru.IsEmpty());
	mru.AddFile(L"C:\\a.exe");
	mru.AddFile(L"C:\\b.exe");
	mru.AddFile(L"C:\\a.exe");
	CHECK(mru.Files() == std::vector<std::wstring>({ L"C:\\a.exe", L"C:\\b.exe" }));
}

TEST(Recent_IgnoresCase) {
	RecentFilesManager mru;
	mru.AddFile(L"C:\\Folder\\App.exe");
	mru.AddFile(L"c:\\folder\\app.EXE");
	CHECK(mru.Files().size() == 1);
	CHECK(mru.Files().size() == 1 && mru.Files()[0] == L"c:\\folder\\app.EXE");	// the latest spelling
	CHECK(mru.RemoveFile(L"C:\\FOLDER\\APP.EXE"));
	CHECK(mru.IsEmpty());
}

TEST(Recent_Limit) {
	RecentFilesManager mru;
	for (int i = 0; i < 20; i++)
		mru.AddFile(std::format(L"C:\\{}.exe", i));
	CHECK(mru.Files().size() == 15);
	CHECK(mru.Files().front() == L"C:\\19.exe");
	CHECK(mru.Files().back() == L"C:\\5.exe");

	// a longer list from the registry is cut to the limit too
	std::vector<std::wstring> files;
	for (int i = 0; i < 30; i++)
		files.push_back(std::format(L"C:\\{}.dll", i));
	mru.Set(files);
	CHECK(mru.Files().size() == 15);
	mru.AddFile(L"C:\\new.exe");
	CHECK(mru.Files().size() == 15);
	CHECK(mru.Files().front() == L"C:\\new.exe");
	CHECK(!mru.RemoveFile(L"C:\\nothing.exe"));
}

// ---- /report ----------------------------------------------------------------------------

TEST(Report_Problems) {
	TempDir dir;
	auto output = dir.File(L"report.txt");
	CHECK(RunReport(output, Fixture(L"FixtureApp.exe")) == 1);
	auto bytes = ReadBytes(output);
	CHECK(bytes.starts_with("\xEF\xBB\xBF"));
	auto text = ReadUtf8(output);
	CHECK(text.starts_with(L"DepWalk report\r\n"));
	CHECK_CONTAINS(text, L"File:                  " + Fixture(L"FixtureApp.exe") + L"\r\n");
	// the missing module, found through the forwarders first, and the function kernel32 doesn't have
	CHECK_CONTAINS(text, L"FixtureGone.dll  [not found]  [forwarded]\r\n    FixtureApp.exe > FixtureLib.dll > FixtureGone.dll\r\n");
	CHECK_CONTAINS(text, L"kernel32.dll doesn't export 2 functions imported through:\r\n    FixtureApp.exe > FixtureLib.dll > kernel32.dll\r\n");
	CHECK_CONTAINS(text, L"\r\n        NoSuchFunctionInKernel32\r\n");
	CHECK_CONTAINS(text, L"\r\n        ?NoSuchCpp@@YAHXZ  (int __cdecl NoSuchCpp(void))\r\n");	// with its undecorated name
	// the tree
	CHECK_CONTAINS(text, L"\r\nFixtureApp.exe\r\n    FixtureLib.dll\r\n        kernel32.dll  [forwarded]  [2 missing functions]\r\n");
	CHECK_CONTAINS(text, L"\r\n        FixtureGone.dll  [not found]  [forwarded]\r\n    FixtureGone.dll  [not found]\r\n");
	CHECK_CONTAINS(text, L"\r\n    kernel32.dll  [repeated]\r\n");	// the C runtime's imports, under FixtureLib's forwarded node first
	CHECK_CONTAINS(text, L"\r\n    FixtureDelay.dll  [delay-load]\r\n\r\nModules\r\n");	// delay-loads come last
	CHECK_CONTAINS(text, L"FixtureLib.dll: No CFG, Unsigned");
}

TEST(Report_Clean) {
	TempDir dir;
	auto output = dir.File(L"report.txt");
	CHECK(RunReport(output, Fixture(L"FixtureClean.exe")) == 0);
	auto text = ReadUtf8(output);
	CHECK_CONTAINS(text, L"Modules:               2\r\nAPI sets:              0\r\nMissing modules:       0\r\nUnresolved functions:  0\r\n");
	CHECK_CONTAINS(text, L"\r\nProblems\r\n--------\r\nNone\r\n");
	CHECK_CONTAINS(text, L"\r\nDependency tree\r\n---------------\r\nFixtureClean.exe\r\n    FixtureLib.dll\r\n\r\n");
}

TEST(Report_Csv) {
	TempDir dir;
	auto output = dir.File(L"modules.csv");
	CHECK(RunReport(output, Fixture(L"FixtureClean.exe")) == 0);
	auto text = ReadUtf8(output);
	CHECK(text.starts_with(L"Module Name,Full Path,"));
	CHECK(std::ranges::count(text, L'\n') == 3);		// the header and two modules
	CHECK_CONTAINS(text, L"\r\nFixtureLib.dll," + Fixture(L"FixtureLib.dll") + L",");
}

TEST(Report_Failure) {
	TempDir dir;
	auto output = dir.File(L"report.txt");
	CHECK(RunReport(output, Fixture(L"NoSuchFile.exe")) == 2);
	CHECK(!FileExists(output));
}

TEST(Report_Json) {
	TempDir dir;
	auto output = dir.File(L"report.json");
	CHECK(RunReport(output, Fixture(L"FixtureApp.exe")) == 1);
	CHECK(!ReadBytes(output).starts_with("\xEF\xBB\xBF"));	// JSON has no BOM
	auto text = ReadUtf8(output);
	CHECK(text.starts_with(L"{\r\n\t\"file\": " + JsonWriter::Quote(Fixture(L"FixtureApp.exe")) + L",\r\n"));
	CHECK(text.ends_with(L"}\r\n"));
	CHECK(IsBalancedJson(text));
	CHECK_CONTAINS(text, L"\t\"summary\": {\r\n\t\t\"modules\": ");
	// the problems, with the path to each
	CHECK_CONTAINS(text, L"\"kind\": \"missingModule\",\r\n\t\t\t\"module\": \"FixtureGone.dll\",\r\n\t\t\t\"reason\": \"notFound\",\r\n"
		L"\t\t\t\"path\": [\r\n\t\t\t\t\"FixtureApp.exe\",\r\n\t\t\t\t\"FixtureLib.dll\",\r\n\t\t\t\t\"FixtureGone.dll\"\r\n\t\t\t]\r\n");
	CHECK_CONTAINS(text, L"\"kind\": \"missingFunctions\",\r\n\t\t\t\"module\": \"kernel32.dll\",\r\n");
	CHECK_CONTAINS(text, L"\"name\": \"NoSuchFunctionInKernel32\"\r\n");
	CHECK_CONTAINS(text, L"\"name\": \"?NoSuchCpp@@YAHXZ\",\r\n\t\t\t\t\t\"undecorated\": \"int __cdecl NoSuchCpp(void)\"\r\n");
	// the tree, with each node's flags
	CHECK_CONTAINS(text, L"\t\"tree\": {\r\n\t\t\"name\": \"FixtureApp.exe\",\r\n\t\t\"children\": [\r\n\t\t\t{\r\n\t\t\t\t\"name\": \"FixtureLib.dll\",\r\n");
	CHECK_CONTAINS(text, L"\"name\": \"FixtureDelay.dll\",\r\n\t\t\t\t\"delayLoad\": true\r\n");
	CHECK_CONTAINS(text, L"\"name\": \"FixtureGone.dll\",\r\n\t\t\t\t\t\t\"missing\": \"notFound\",\r\n\t\t\t\t\t\t\"forwarded\": true\r\n");
	CHECK_CONTAINS(text, L"\"name\": \"kernel32.dll\",\r\n\t\t\t\t\"repeated\": true");
	// the modules
	CHECK_CONTAINS(text, L"\t\t\t\"name\": \"FixtureLib.dll\",\r\n\t\t\t\"path\": " + JsonWriter::Quote(Fixture(L"FixtureLib.dll")) + L",\r\n");
	CHECK_CONTAINS(text, L"\t\t\t\"signature\": \"notSigned\",\r\n");
	CHECK_CONTAINS(text, L"\t\t\t\"name\": \"FixtureGone.dll\",\r\n\t\t\t\"missing\": \"notFound\"\r\n");
}

TEST(Report_DependentLoadFlags) {
	// FixtureLib, beside the program, isn't searched for: the program's dependent load flags allow System32 only
	TempDir dir;
	auto output = dir.File(L"report.txt");
	CHECK(RunReport(output, Fixture(L"FixtureFlags.exe")) == 1);
	CHECK_CONTAINS(ReadUtf8(output), L"\r\nFixtureLib.dll  [not found]\r\n    FixtureFlags.exe > FixtureLib.dll\r\n"
		L"    Searched for only where FixtureFlags.exe's dependent load flags (0x800) allow\r\n");
	auto json = dir.File(L"report.json");
	CHECK(RunReport(json, Fixture(L"FixtureFlags.exe")) == 1);
	CHECK_CONTAINS(ReadUtf8(json), L"\"module\": \"FixtureLib.dll\",\r\n\t\t\t\"reason\": \"notFound\",\r\n"
		L"\t\t\t\"search\": \"Searched for only where FixtureFlags.exe's dependent load flags (0x800) allow\",\r\n");
}

TEST(Report_JsonClean) {
	TempDir dir;
	auto output = dir.File(L"report.json");
	CHECK(RunReport(output, Fixture(L"FixtureClean.exe")) == 0);
	auto text = ReadUtf8(output);
	CHECK(IsBalancedJson(text));
	CHECK_CONTAINS(text, L"\t\"summary\": {\r\n\t\t\"modules\": 2,\r\n\t\t\"apiSets\": 0,\r\n\t\t\"missingModules\": 0,\r\n\t\t\"unresolvedFunctions\": 0\r\n\t},\r\n");
	CHECK_CONTAINS(text, L"\t\"problems\": [],\r\n");
	CHECK_CONTAINS(text, L"\t\"tree\": {\r\n\t\t\"name\": \"FixtureClean.exe\",\r\n\t\t\"children\": [\r\n\t\t\t{\r\n\t\t\t\t\"name\": \"FixtureLib.dll\"\r\n\t\t\t}\r\n\t\t]\r\n\t},\r\n");
	CHECK(text.find(L"\"log\"") == std::wstring::npos);	// no profiling
}

// ---- JSON ----------------------------------------------------------------------------------

TEST(Json_Quote) {
	CHECK_STR(JsonWriter::Quote(L"plain"), L"\"plain\"");
	CHECK(JsonWriter::Quote(L"a\"b\\c\r\n\t\x01") == L"\"a\\\"b\\\\c\\r\\n\\t\\u0001\"");
	CHECK(JsonWriter::Quote(L"C:\\Windows\\\x00e9t\x00e9") == L"\"C:\\\\Windows\\\\\x00e9t\x00e9\"");	// not ASCII: as is (the file is UTF-8)
}

TEST(Json_Nesting) {
	JsonWriter json;
	json.BeginObject().Number(L"a", -1).BeginArray(L"b").Bool({}, true).Null({}).String({}, L"x").EndArray()
		.BeginObject(L"c").EndObject().BeginArray(L"d").EndArray().EndObject();
	CHECK(json.Text() == L"{\r\n\t\"a\": -1,\r\n\t\"b\": [\r\n\t\ttrue,\r\n\t\tnull,\r\n\t\t\"x\"\r\n\t],\r\n\t\"c\": {},\r\n\t\"d\": []\r\n}\r\n");
	CHECK(IsBalancedJson(json.Text()));
}

// ---- Undecorated names -----------------------------------------------------------------------

// ---- QuietTreeEvents --------------------------------------------------------------------------

namespace {
	HWND g_EventsWindow;
	int g_ItemEvents, g_ReorderEvents;

	void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND hWnd, LONG, LONG idChild, DWORD, DWORD) {
		if (hWnd != g_EventsWindow)
			return;
		if (idChild != CHILDID_SELF)
			g_ItemEvents++;
		else if (event == EVENT_OBJECT_REORDER)
			g_ReorderEvents++;
	}

	// adds 200 items under a root and deletes them all, with or without QuietTreeEvents, and counts the events
	std::pair<int, int> TreeEvents(bool quiet) {
		CTreeViewCtrl tree;
		RECT rc{ 0, 0, 200, 200 };
		tree.Create(::GetDesktopWindow(), &rc, nullptr, WS_POPUP | TVS_HASBUTTONS);
		g_EventsWindow = tree;
		g_ItemEvents = g_ReorderEvents = 0;
		// this process's events, delivered through its message queue
		auto hook = ::SetWinEventHook(EVENT_MIN, EVENT_MAX, nullptr, OnWinEvent, ::GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
		{
			std::optional<QuietTreeEvents> q;
			if (quiet)
				q.emplace(tree);
			auto hRoot = tree.InsertItem(L"root", TVI_ROOT, TVI_LAST);
			for (int i = 0; i < 200; i++)
				tree.InsertItem(L"item", hRoot, TVI_LAST);
			tree.Expand(hRoot, TVE_EXPAND);
			tree.DeleteAllItems();
		}
		MSG msg;
		for (int i = 0; i < 20; i++) {
			while (::PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
				::DispatchMessage(&msg);
			::Sleep(10);
		}
		::UnhookWinEvent(hook);
		tree.DestroyWindow();
		return { g_ItemEvents, g_ReorderEvents };
	}
}

TEST(QuietTreeEvents) {
	// the tree announces each item it adds and deletes
	auto [items, reorders] = TreeEvents(false);
	CHECK(items >= 400);
	// quiet, it doesn't, and says once that it changed
	auto [quietItems, quietReorders] = TreeEvents(true);
	CHECK(quietItems == 0);
	CHECK(quietReorders == reorders + 1);	// the tree's own still go out
	// and it isn't quiet afterwards
	auto [after, afterReorders] = TreeEvents(false);
	CHECK(after == items);
}

TEST(Undecorate) {
	CHECK_STR(UndecorateName("?Decorated@@YAHH@Z"), L"int __cdecl Decorated(int)");
	CHECK_STR(UndecorateName("?NoSuchCpp@@YAHXZ"), L"int __cdecl NoSuchCpp(void)");
	CHECK(UndecorateName("CreateFileW").empty());	// a C name: nothing to undecorate
	CHECK(UndecorateName("").empty());
}

// ---- Profiler ---------------------------------------------------------------------------------

TEST(ProfileEvent_Text) {
	ProfileEvent gpa{ .Type = ProfileEvent::Kind::GetProcAddress, .Path = L"C:\\x\\FixtureLib.dll", .Caller = L"C:\\x\\App.exe",
		.CallerText = L"App.exe!wmain+0x4F", .Function = "?Decorated@@YAHH@Z" };
	CHECK_STR(gpa.Name(), L"GetProcAddress");
	CHECK_STR(gpa.Details(), L"FixtureLib.dll!?Decorated@@YAHH@Z (int __cdecl Decorated(int)), by App.exe!wmain+0x4F");
	gpa.Function.clear();
	gpa.Ordinal = 3;
	gpa.Text = L"not exported: the call fails";
	CHECK_STR(gpa.Details(), L"FixtureLib.dll!#3, by App.exe!wmain+0x4F (not exported: the call fails)");
	gpa.Path.clear();
	gpa.Address = 0x1234;
	gpa.CallerText.clear();
	CHECK_STR(gpa.Details(), L"0x1234!#3, by App.exe (not exported: the call fails)");

	ProfileEvent unload{ .Type = ProfileEvent::Kind::ModuleUnloaded, .Path = L"C:\\x\\FixtureLib.dll", .CallerText = L"App.exe!wmain+0x60", .Address = 0x10000 };
	CHECK_STR(unload.Details(), L"C:\\x\\FixtureLib.dll at 0x10000, by App.exe!wmain+0x60");
	ProfileEvent child{ .Type = ProfileEvent::Kind::ProcessStarted, .Child = true };
	CHECK_STR(child.Name(), L"Child process started");
	child.Type = ProfileEvent::Kind::ProcessExited;
	CHECK_STR(child.Name(), L"Child process exited");
}

TEST(Profiler_Run) {
	ProfileOptions options;
	auto events = Profile(Fixture(L"FixtureRun.exe"), options);
	auto root = std::ranges::find_if(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ProcessStarted && !e.Child; });
	CHECK(root != events.end());
	if (root == events.end())
		return;
	auto pid = root->ProcessId;
	CHECK(EndsWith(root->Path, L"\\FixtureRun.exe"));
	auto ofRoot = [&](auto& e) { return e.ProcessId == pid && !e.Child; };
	CHECK(std::ranges::any_of(events, [&](auto& e) { return ofRoot(e) && e.Type == ProfileEvent::Kind::StaticImportsLoaded; }));

	// loaded by wmain, named from FixtureRun.pdb
	auto load = std::ranges::find_if(events, [&](auto& e) { return ofRoot(e) && e.Type == ProfileEvent::Kind::ModuleLoaded && EndsWith(e.Path, L"\\FixtureLib.dll"); });
	CHECK(load != events.end());
	if (load != events.end()) {
		CHECK(EndsWith(load->Caller, L"\\FixtureRun.exe"));
		CHECK(load->CallerText.starts_with(L"FixtureRun.exe!wmain+0x"));
		CHECK_STR(load->Name(), L"Module loaded at run time");
	}

	// GetProcAddress, for FixtureLib's functions: by name, by ordinal, a C++ one and one it doesn't have
	std::vector<ProfileEvent const*> calls;
	for (auto& e : events)
		if (ofRoot(e) && e.Type == ProfileEvent::Kind::GetProcAddress && EndsWith(e.Path, L"\\FixtureLib.dll"))
			calls.push_back(&e);
	CHECK(calls.size() == 4);
	if (calls.size() == 4) {
		CHECK(calls[0]->Function == "Add");
		CHECK(calls[1]->Function.empty() && calls[1]->Ordinal == 3);
		CHECK(calls[2]->Function == "?Decorated@@YAHH@Z");
		CHECK_CONTAINS(calls[2]->Details(), L"FixtureLib.dll!?Decorated@@YAHH@Z (int __cdecl Decorated(int)), by FixtureRun.exe!wmain+0x");
		CHECK(calls[3]->Function == "NoSuchExport");
		for (auto call : calls) {
			CHECK(EndsWith(call->Caller, L"\\FixtureRun.exe"));
			CHECK(call->CallerText.starts_with(L"FixtureRun.exe!wmain+0x"));
			CHECK(load == events.end() || call->Address == load->Address);	// the module's handle is its base
		}
	}

	// modules go by their own names, not the hard link they were opened by (the kernel opens ntdll.dll as ntdllmp.dll)
	CHECK(std::ranges::none_of(events, [](auto& e) { return EndsWith(e.Path, L"\\ntdllmp.dll"); }));
	CHECK(std::ranges::any_of(events, [](auto& e) { return e.Type == ProfileEvent::Kind::GetProcAddress && EndsWith(e.Path, L"\\ntdll.dll"); }));

	// freed by wmain
	auto unload = std::ranges::find_if(events, [&](auto& e) { return ofRoot(e) && e.Type == ProfileEvent::Kind::ModuleUnloaded && EndsWith(e.Path, L"\\FixtureLib.dll"); });
	CHECK(unload != events.end());
	if (unload != events.end())
		CHECK(unload->CallerText.starts_with(L"FixtureRun.exe!wmain+0x"));

	CHECK(std::ranges::any_of(events, [&](auto& e) { return ofRoot(e) && e.Type == ProfileEvent::Kind::DebugOutput && e.Text == L"FixtureRun done"; }));
	auto exit = std::ranges::find_if(events, [&](auto& e) { return ofRoot(e) && e.Type == ProfileEvent::Kind::ProcessExited; });
	CHECK(exit != events.end() && exit->Code == 0);	// FixtureRun checks what GetProcAddress returned, and its child

	// the child: FixtureRun run again, which loads FixtureDelay.dll
	if (!Profiler::CanFollowChildProcesses()) {
		wprintf(L"        (child processes skipped: the 32-bit build on a 64-bit Windows)\n");
		CHECK(std::ranges::none_of(events, [](auto& e) { return e.Child; }));
		return;
	}
	auto child = std::ranges::find_if(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ProcessStarted && e.Child; });
	CHECK(child != events.end());
	if (child == events.end())
		return;
	CHECK(child->ProcessId != pid);
	CHECK(EndsWith(child->Path, L"\\FixtureRun.exe"));
	CHECK_STR(child->Name(), L"Child process started");
	auto ofChild = [&](auto& e) { return e.ProcessId == child->ProcessId && e.Child; };
	auto delay = std::ranges::find_if(events, [&](auto& e) { return ofChild(e) && e.Type == ProfileEvent::Kind::ModuleLoaded && EndsWith(e.Path, L"\\FixtureDelay.dll"); });
	CHECK(delay != events.end() && delay->CallerText.starts_with(L"FixtureRun.exe!wmain+0x"));
	CHECK(std::ranges::any_of(events, [&](auto& e) { return ofChild(e) && e.Type == ProfileEvent::Kind::DebugOutput && e.Text == L"FixtureRun child"; }));
	auto childExit = std::ranges::find_if(events, [&](auto& e) { return ofChild(e) && e.Type == ProfileEvent::Kind::ProcessExited; });
	CHECK(childExit != events.end() && childExit->Code == 0);
	CHECK(childExit < exit);	// the program waits for it
	// the program's own modules aren't the child's
	CHECK(std::ranges::none_of(events, [&](auto& e) { return ofRoot(e) && EndsWith(e.Path, L"\\FixtureDelay.dll"); }));
}

TEST(Profiler_Options) {
	// neither GetProcAddress nor the child: the program runs as before, and its child undebugged
	ProfileOptions options{ .ChildProcesses = false, .GetProcAddress = false };
	auto events = Profile(Fixture(L"FixtureRun.exe"), options);
	CHECK(std::ranges::none_of(events, [](auto& e) { return e.Type == ProfileEvent::Kind::GetProcAddress; }));
	CHECK(std::ranges::none_of(events, [](auto& e) { return e.Child; }));
	CHECK(std::ranges::any_of(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ModuleUnloaded && EndsWith(e.Path, L"\\FixtureLib.dll"); }));
	auto exit = std::ranges::find_if(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ProcessExited; });
	CHECK(exit != events.end() && exit->Code == 0);
}

TEST(Profiler_Stop) {
	// a program that would wait for a minute: Stop ends it, and the thread
	Profiler profiler;
	std::wstring error;
	auto cmd = SystemFile(L"cmd.exe");
	CHECK(profiler.Start(cmd, L"/c ping -n 60 127.0.0.1 >nul", L"", Machine, {}, nullptr, 0, error));
	::Sleep(2000);
	profiler.Stop();
	auto start = ::GetTickCount64();
	while (profiler.IsRunning() && ::GetTickCount64() - start < 10000)
		::Sleep(50);
	CHECK(!profiler.IsRunning());
	auto events = profiler.TakeEvents();
	// ping is cmd's child: every process that started ends
	auto starts = std::ranges::count_if(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ProcessStarted; });
	auto exits = std::ranges::count_if(events, [](auto& e) { return e.Type == ProfileEvent::Kind::ProcessExited; });
	CHECK(starts == (Profiler::CanFollowChildProcesses() ? 2 : 1));
	CHECK(exits == starts);
}

// ---- Main -------------------------------------------------------------------------------

int wmain(int argc, wchar_t* argv[]) {
	// a test's name (or part of it) runs only the tests that have it in their names
	PCWSTR filter = argc > 1 ? argv[1] : nullptr;
	if (!FileExists(Fixture(L"FixtureLib.dll"))) {
		wprintf(L"The fixtures aren't in %s\\Fixtures: build the DepWalkTests project.\n", ExeDir().c_str());
		return 1;
	}
	int run = 0;
	for (auto& [name, test] : Tests()) {
		if (filter && !wcsstr(Lower(name).c_str(), Lower(filter).c_str()))
			continue;
		g_currentTest = name;
		int before = g_failures;
		test();
		run++;
		wprintf(L"%s %s\n", before == g_failures ? L"  ok  " : L"  --  ", name);
	}
	wprintf(L"\n%d tests, %d checks, %d failed\n", run, g_checks, g_failures);
	return g_failures;
}
