// DepWalk's tests: a console program that returns the number of failed checks.
//
// Most tests use the fixtures that Tests\Fixtures\build.cmd makes before this project builds (in Fixtures\ next
// to this program), small binaries whose imports and exports are known: see the comments in their sources. The
// rest use the system's own files, checking only what holds on any Windows 10 or later. The report tests run
// DepWalk itself (DepWalk64.exe or DepWalk.exe, built into the same folder) with /report.
//
// What needs a window (the tree, the lists, Compare, profiling) isn't covered, except through /report.

#include "pch.h"
#include "PEFile.h"
#include "ModuleResolver.h"
#include "ApiSets.h"
#include "FileDetails.h"
#include "RecentFilesManager.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <functional>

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
		WIN32_FIND_DATA fd;
		if (auto hFind = ::FindFirstFile((m_Path + L"\\*").c_str(), &fd); hFind != INVALID_HANDLE_VALUE) {
			do {
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
					::DeleteFile((m_Path + L"\\" + fd.cFileName).c_str());
			} while (::FindNextFile(hFind, &fd));
			::FindClose(hFind);
		}
		::RemoveDirectory(m_Path.c_str());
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
	CHECK(pe.GetExports().size() == 7);
	for (auto name : { "Add", "Multiply" }) {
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
	for (auto name : { "Add", "Multiply", "FwdByName", "FwdByOrdinal", "FwdMissing" })
		CHECK(ImportsName(lib, name));
	CHECK(ImportsOrdinal(lib, 3));		// Hidden
	CHECK(ImportsOrdinal(lib, 7));		// FwdNoName
	CHECK(lib && lib->Functions.size() == 7);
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
	CHECK_CONTAINS(text, L"kernel32.dll doesn't export 1 function imported through:\r\n    FixtureApp.exe > FixtureLib.dll > kernel32.dll\r\n        NoSuchFunctionInKernel32\r\n");
	// the tree
	CHECK_CONTAINS(text, L"\r\nFixtureApp.exe\r\n    FixtureLib.dll\r\n        kernel32.dll  [forwarded]  [1 missing function]\r\n");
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
