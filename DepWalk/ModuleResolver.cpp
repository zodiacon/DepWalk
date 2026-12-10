#include "pch.h"
#include "ModuleResolver.h"
#include <winternl.h>

namespace {
	struct OBJECT_DIRECTORY_INFORMATION {
		UNICODE_STRING Name;
		UNICODE_STRING TypeName;
	};

	using NtOpenDirectoryObjectFn = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
	using NtQueryDirectoryObjectFn = NTSTATUS(NTAPI*)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);

	constexpr ACCESS_MASK DIRECTORY_QUERY = 1;
#ifndef NT_SUCCESS
	constexpr bool NT_SUCCESS(NTSTATUS status) { return status >= 0; }
#endif

	std::wstring_view FileName(std::wstring_view path) {
		auto pos = path.find_last_of(L"\\/");
		return pos == std::wstring_view::npos ? path : path.substr(pos + 1);
	}

	std::wstring WindowsDirectory() {
		WCHAR path[MAX_PATH];
		// not GetWindowsDirectory: on a terminal server that one can be a per-user directory
		return ::GetSystemWindowsDirectory(path, _countof(path)) ? path : L"C:\\Windows";
	}

	bool Is64BitOS() {
#ifdef _WIN64
		return true;
#else
		BOOL wow = FALSE;
		return ::IsWow64Process(::GetCurrentProcess(), &wow) && wow;
#endif
	}

	bool FileExists(std::wstring const& path) {
		auto attr = ::GetFileAttributes(path.c_str());
		return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
	}

	bool DirectoryExists(std::wstring const& path) {
		auto attr = ::GetFileAttributes(path.c_str());
		return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}

	// the image's file header's characteristics (0 if it can't be read)
	WORD ReadCharacteristics(std::wstring const& path) {
		HANDLE hFile = ::CreateFile(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return 0;
		WORD characteristics = 0;
		IMAGE_DOS_HEADER dos;
		DWORD bytes;
		if (::ReadFile(hFile, &dos, sizeof(dos), &bytes, nullptr) && bytes == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
			::SetFilePointer(hFile, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
			struct {
				DWORD Signature;
				IMAGE_FILE_HEADER FileHeader;
			} nt;
			if (::ReadFile(hFile, &nt, sizeof(nt), &bytes, nullptr) && bytes == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE)
				characteristics = nt.FileHeader.Characteristics;
		}
		::CloseHandle(hFile);
		return characteristics;
	}

	bool HasManifest(std::wstring const& exe) {
		if (FileExists(exe + L".manifest"))
			return true;
		auto hModule = ::LoadLibraryEx(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
		if (!hModule)
			return false;
		bool found = ::FindResource(hModule, MAKEINTRESOURCE(1), RT_MANIFEST) != nullptr;
		::FreeLibrary(hModule);
		return found;
	}

	// DevOverrideEnable: .local is honored even for programs with a manifest
	bool DevOverrideEnabled() {
		CRegKey key;
		DWORD value = 0;
		return key.Open(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options", KEY_READ) == ERROR_SUCCESS &&
			key.QueryDWORDValue(L"DevOverrideEnable", value) == ERROR_SUCCESS && value != 0;
	}

	std::wstring TrimSlash(std::wstring dir) {
		while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/'))
			dir.pop_back();
		return dir;
	}

	//
	// The names in the loader's \KnownDlls (or \KnownDlls32) object directory: the registry list plus
	// whatever the session manager added while mapping them.
	//
	bool ReadKnownDllsDirectory(PCWSTR dirName, std::vector<std::wstring>& names) {
		auto ntdll = ::GetModuleHandle(L"ntdll");
		auto NtOpenDirectoryObject = (NtOpenDirectoryObjectFn)::GetProcAddress(ntdll, "NtOpenDirectoryObject");
		auto NtQueryDirectoryObject = (NtQueryDirectoryObjectFn)::GetProcAddress(ntdll, "NtQueryDirectoryObject");
		if (!NtOpenDirectoryObject || !NtQueryDirectoryObject)
			return false;

		UNICODE_STRING name;
		name.Buffer = const_cast<PWSTR>(dirName);
		name.Length = (USHORT)(wcslen(dirName) * sizeof(WCHAR));
		name.MaximumLength = name.Length + sizeof(WCHAR);
		OBJECT_ATTRIBUTES attr;
		InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
		HANDLE hDir;
		if (!NT_SUCCESS(NtOpenDirectoryObject(&hDir, DIRECTORY_QUERY, &attr)))
			return false;

		BYTE buffer[1024];
		ULONG context = 0;
		bool first = true;
		for (;;) {
			auto status = NtQueryDirectoryObject(hDir, buffer, sizeof(buffer), TRUE, first, &context, nullptr);
			first = false;
			if (!NT_SUCCESS(status))
				break;
			auto info = (OBJECT_DIRECTORY_INFORMATION*)buffer;
			std::wstring_view type(info->TypeName.Buffer, info->TypeName.Length / sizeof(WCHAR));
			if (type == L"Section")
				names.emplace_back(info->Name.Buffer, info->Name.Length / sizeof(WCHAR));
		}
		::CloseHandle(hDir);
		return !names.empty();
	}

	void ReadKnownDllsRegistry(std::vector<std::wstring>& names) {
		CRegKey key;
		if (key.Open(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\KnownDLLs", KEY_READ) != ERROR_SUCCESS)
			return;

		WCHAR valueName[256], data[MAX_PATH];
		for (DWORD i = 0; ; i++) {
			DWORD nameLen = _countof(valueName), dataSize = sizeof(data) - sizeof(WCHAR), type;
			if (::RegEnumValue(key, i, valueName, &nameLen, nullptr, &type, (BYTE*)data, &dataSize) != ERROR_SUCCESS)
				break;
			if (type != REG_SZ || _wcsnicmp(valueName, L"DllDirectory", 12) == 0)
				continue;
			data[dataSize / sizeof(WCHAR)] = 0;
			names.emplace_back(data);
		}
	}
}

ModuleResolver::ModuleResolver(std::wstring_view imagePath, WORD machine, bool kernelMode) : m_Machine(machine), m_KernelMode(kernelMode) {
	auto pos = imagePath.find_last_of(L"\\/");
	if (pos != std::wstring_view::npos)
		m_AppDir = imagePath.substr(0, pos);

	m_WindowsDir = WindowsDirectory();
	m_System16Dir = m_WindowsDir + L"\\System";

	//
	// The system directory the target's loader uses. A 32-bit DepWalk on a 64-bit OS sees System32
	// redirected to SysWOW64, so it reaches the real one through Sysnative.
	//
	auto os64 = Is64BitOS();
	if (os64 && machine == IMAGE_FILE_MACHINE_I386) {
		m_Wow = true;
		WCHAR path[MAX_PATH];
		m_SystemDir = ::GetSystemWow64Directory(path, _countof(path)) ? path : m_WindowsDir + L"\\SysWOW64";
	}
	else if (os64 && machine == IMAGE_FILE_MACHINE_ARMNT) {
		m_SystemDir = m_WindowsDir + L"\\SysArm32";
	}
	else if (sizeof(void*) == 4 && os64) {
		m_SystemDir = m_WindowsDir + L"\\Sysnative";
	}
	else {
		WCHAR path[MAX_PATH];
		m_SystemDir = ::GetSystemDirectory(path, _countof(path)) ? path : m_WindowsDir + L"\\System32";
	}
	m_DriversDir = m_SystemDir + L"\\drivers";

	//
	// PATH, with System32 entries mapped to the target's system directory (see above)
	//
	auto system32 = m_WindowsDir + L"\\System32";
	if (auto len = ::GetEnvironmentVariable(L"PATH", nullptr, 0); len) {
		std::wstring path(len, 0);
		path.resize(::GetEnvironmentVariable(L"PATH", path.data(), len));
		for (auto part : path | std::views::split(L';')) {
			auto dir = TrimSlash(std::wstring(part.begin(), part.end()));
			if (dir.size() > 1 && dir.front() == L'"' && dir.back() == L'"')
				dir = dir.substr(1, dir.size() - 2);
			if (dir.empty())
				continue;
			if (_wcsicmp(dir.c_str(), system32.c_str()) == 0)
				dir = m_SystemDir;
			m_PathDirs.push_back(std::move(dir));
		}
	}

	//
	// the process's activation context: the image's embedded manifest (an EXE's resource 1; a DLL has none
	// there) wins over an external one, as since Windows Server 2003
	//
	if (!kernelMode) {
		m_ImagePath = imagePath;
		WCHAR self[MAX_PATH];
		auto selfMachine = ::GetModuleFileName(nullptr, self, _countof(self)) ? ReadMachine(self) : std::nullopt;
		m_NativeContexts = selfMachine == machine;
		m_ProcessContext = CreateContext(m_ImagePath, 1);
		if (m_ProcessContext.IsEmpty())
			m_ProcessContext = CreateContext(m_ImagePath + L".manifest", 0);

		//
		// .local: only for a program (a DLL opened by itself has no process), and ignored if it has a manifest
		// (unless DevOverrideEnable is set). A folder is searched first; a file puts the program's folder first
		//
		auto dotLocal = m_ImagePath + L".local";
		bool exists = DirectoryExists(dotLocal) || FileExists(dotLocal);
		if (exists && !(ReadCharacteristics(m_ImagePath) & IMAGE_FILE_DLL) && (!HasManifest(m_ImagePath) || DevOverrideEnabled()))
			m_DotLocalDir = DirectoryExists(dotLocal) ? dotLocal : m_AppDir;
	}
}

ModuleResolver::~ModuleResolver() {
	if (m_ProcessContext.Handle != INVALID_HANDLE_VALUE)
		::ReleaseActCtx(m_ProcessContext.Handle);
	for (auto& [path, context] : m_DllContexts)
		if (context.Handle != INVALID_HANDLE_VALUE)
			::ReleaseActCtx(context.Handle);
}

//
// an activation context from a manifest: a resource of a PE file (resourceId), or a manifest file (0).
// Private assemblies are probed for in the file's directory
//
ModuleResolver::SxsContext ModuleResolver::CreateContext(std::wstring const& path, UINT resourceId) const {
	SxsContext context;
	if (!resourceId && !FileExists(path))
		return context;

	if (!m_NativeContexts) {
		for (auto& ref : ParseDependencies(ReadManifest(path, resourceId)))
			if (auto dir = FindAssembly(ref))
				context.AssemblyDirs.push_back(std::move(*dir));
		return context;
	}

	auto dir = path.substr(0, path.find_last_of(L"\\/"));
	ACTCTX ctx{ sizeof(ctx) };
	ctx.dwFlags = ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID;
	ctx.lpSource = path.c_str();
	ctx.lpAssemblyDirectory = dir.c_str();
	if (resourceId) {
		ctx.dwFlags |= ACTCTX_FLAG_RESOURCE_NAME_VALID;
		ctx.lpResourceName = MAKEINTRESOURCE(resourceId);
	}
	context.Handle = ::CreateActCtx(&ctx);
	return context;
}

ModuleResolver::SxsContext const& ModuleResolver::DllContext(std::wstring const& dllPath) const {
	if (auto it = m_DllContexts.find(dllPath); it != m_DllContexts.end())
		return it->second;
	// resource 2 (ISOLATIONAWARE_MANIFEST_RESOURCE_ID) is the one the loader uses for a DLL's static imports
	return m_DllContexts.insert({ dllPath, CreateContext(dllPath, 2) }).first->second;
}

//
// the file a context redirects name to. In a context made by Windows the lookup goes through the context
// activated on this thread, then DepWalk's own process context: only a hit in the context asked about counts
//
std::optional<std::wstring> ModuleResolver::FindRedirection(SxsContext const& context, std::wstring const& name) const {
	if (context.Handle == INVALID_HANDLE_VALUE) {
		for (auto& dir : context.AssemblyDirs)
			if (auto path = dir + L"\\" + name; FileExists(path))
				return path;
		return std::nullopt;
	}

	auto hContext = context.Handle;
	std::pair key{ hContext, name };
	std::transform(key.second.begin(), key.second.end(), key.second.begin(), ::towlower);
	if (auto it = m_Redirections.find(key); it != m_Redirections.end())
		return it->second;

	std::optional<std::wstring> path;
	ULONG_PTR cookie;
	if (::ActivateActCtx(hContext, &cookie)) {
		ACTCTX_SECTION_KEYED_DATA data{ sizeof(data) };
		auto found = ::FindActCtxSectionString(FIND_ACTCTX_SECTION_KEY_RETURN_HACTCTX, nullptr,
			ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION, name.c_str(), &data);
		::DeactivateActCtx(0, cookie);
		if (found) {
			if (data.hActCtx == hContext) {
				// the assembly's folder: under WinSxS for a shared assembly, the manifest's for a private one
				DWORD index = data.ulAssemblyRosterIndex;
				SIZE_T size = 0;
				::QueryActCtxW(0, hContext, &index, AssemblyDetailedInformationInActivationContext, nullptr, 0, &size);
				std::vector<BYTE> buffer(size);
				auto info = reinterpret_cast<ACTIVATION_CONTEXT_ASSEMBLY_DETAILED_INFORMATION*>(buffer.data());
				if (size && ::QueryActCtxW(0, hContext, &index, AssemblyDetailedInformationInActivationContext, info, size, nullptr)) {
					std::wstring candidate;
					if (info->lpAssemblyDirectoryName && *info->lpAssemblyDirectoryName)
						candidate = m_WindowsDir + L"\\WinSxS\\" + info->lpAssemblyDirectoryName + L"\\" + name;
					if ((candidate.empty() || !FileExists(candidate)) && info->lpAssemblyManifestPath) {
						std::wstring manifest(info->lpAssemblyManifestPath);
						candidate = manifest.substr(0, manifest.find_last_of(L"\\/")) + L"\\" + name;
					}
					if (FileExists(candidate))
						path = candidate;
				}
			}
			::ReleaseActCtx(data.hActCtx);
		}
	}
	m_Redirections.insert({ std::move(key), path });
	return path;
}

// the manifest's text: a resource of a PE file (resourceId), or a manifest file (0); empty if there's none
std::string ModuleResolver::ReadManifest(std::wstring const& path, UINT resourceId) {
	std::string text;
	if (resourceId) {
		auto hModule = ::LoadLibraryEx(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
		if (!hModule)
			return text;
		if (auto hRes = ::FindResource(hModule, MAKEINTRESOURCE(resourceId), RT_MANIFEST))
			if (auto hData = ::LoadResource(hModule, hRes))
				text.assign((char const*)::LockResource(hData), ::SizeofResource(hModule, hRes));
		::FreeLibrary(hModule);
	}
	else {
		auto hFile = ::CreateFile(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return text;
		LARGE_INTEGER size;
		if (::GetFileSizeEx(hFile, &size) && size.QuadPart < (1 << 20)) {
			text.resize((size_t)size.QuadPart);
			DWORD bytes;
			if (!::ReadFile(hFile, text.data(), (DWORD)text.size(), &bytes, nullptr))
				bytes = 0;
			text.resize(bytes);
		}
		::CloseHandle(hFile);
	}
	// a UTF-16 manifest: the markup is ASCII, so dropping the high bytes keeps what's parsed
	if (text.size() >= 2 && (BYTE)text[0] == 0xFF && (BYTE)text[1] == 0xFE) {
		std::string narrow;
		for (size_t i = 2; i + 1 < text.size(); i += 2)
			narrow += text[i];
		text = std::move(narrow);
	}
	return text;
}

//
// the identities of a manifest's <dependentAssembly> elements (with or without a namespace prefix)
//
std::vector<ModuleResolver::AssemblyRef> ModuleResolver::ParseDependencies(std::string const& manifest) {
	auto attribute = [](std::string const& element, char const* name) {
		std::string key = std::string(name) + "=";
		for (size_t pos = 0; (pos = element.find(key, pos)) != std::string::npos; pos += key.size()) {
			if (pos == 0 || !isspace((unsigned char)element[pos - 1]) || pos + key.size() >= element.size())
				continue;
			char quote = element[pos + key.size()];
			auto start = pos + key.size() + 1;
			auto end = element.find(quote, start);
			if ((quote == '"' || quote == '\'') && end != std::string::npos)
				return element.substr(start, end - start);
		}
		return std::string();
	};

	std::vector<AssemblyRef> refs;
	for (size_t pos = 0; (pos = manifest.find("dependentAssembly", pos)) != std::string::npos; pos++) {
		// an opening tag, not </dependentAssembly>
		auto lt = manifest.rfind('<', pos);
		if (lt == std::string::npos || manifest[lt + 1] == '/')
			continue;
		auto id = manifest.find("assemblyIdentity", pos);
		auto end = id == std::string::npos ? id : manifest.find('>', id);
		if (end == std::string::npos)
			break;
		auto element = manifest.substr(id, end - id);
		AssemblyRef ref{ attribute(element, "name"), attribute(element, "version"),
			attribute(element, "publicKeyToken"), attribute(element, "processorArchitecture") };
		if (!ref.Name.empty() && !ref.PublicKeyToken.empty())
			refs.push_back(std::move(ref));
		pos = end;
	}
	return refs;
}

//
// a shared assembly's folder in WinSxS: <arch>_<name>_<token>_<version>_<culture>_<hash>
//
std::optional<std::wstring> ModuleResolver::FindAssembly(AssemblyRef const& ref) const {
	auto lower = [](std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](char c) { return (char)tolower((unsigned char)c); });
		return std::wstring(s.begin(), s.end());
	};
	auto parseVersion = [](std::wstring const& text) {
		std::array<int, 4> v{};
		swscanf_s(text.c_str(), L"%d.%d.%d.%d", &v[0], &v[1], &v[2], &v[3]);
		return v;
	};

	std::wstring arch = lower(ref.Architecture);
	if (arch.empty() || arch == L"*") {
		switch (m_Machine) {
			case IMAGE_FILE_MACHINE_I386: arch = L"x86"; break;
			case IMAGE_FILE_MACHINE_AMD64: arch = L"amd64"; break;
			case IMAGE_FILE_MACHINE_ARM64: arch = L"arm64"; break;
			case IMAGE_FILE_MACHINE_ARMNT: arch = L"arm"; break;
			default: return std::nullopt;
		}
	}
	auto prefix = arch + L"_" + lower(ref.Name) + L"_" + lower(ref.PublicKeyToken) + L"_";
	auto requested = parseVersion(std::wstring(ref.Version.begin(), ref.Version.end()));

	auto sxs = m_WindowsDir + L"\\WinSxS\\";
	WIN32_FIND_DATA fd;
	auto hFind = ::FindFirstFileEx((sxs + prefix + L"*").c_str(), FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, 0);
	if (hFind == INVALID_HANDLE_VALUE)
		return std::nullopt;

	std::optional<std::wstring> best;
	std::array<int, 4> bestVersion{};
	do {
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			continue;
		std::wstring dir(fd.cFileName);
		auto version = parseVersion(dir.substr(prefix.size(), dir.find(L'_', prefix.size()) - prefix.size()));
		if (version[0] != requested[0] || version[1] != requested[1])
			continue;
		if (!best || version > bestVersion) {
			best = sxs + dir;
			bestVersion = version;
		}
	} while (::FindNextFile(hFind, &fd));
	::FindClose(hFind);
	return best;
}

WORD ModuleResolver::Machine() const {
	return m_Machine;
}

std::wstring const& ModuleResolver::SystemDirectory() const {
	return m_SystemDir;
}

std::wstring const& ModuleResolver::DotLocalDirectory() const {
	return m_DotLocalDir;
}

std::optional<ModuleResolver::Result> ModuleResolver::Resolve(std::wstring_view name, std::wstring const& importer, WORD loadFlags) const {
	// .local redirection comes before side-by-side, for every module but the known DLLs
	if (!m_KernelMode && !m_DotLocalDir.empty() && !IsKnownDll(name))
		if (auto result = Probe(m_DotLocalDir, name); result && !result->MachineMismatch) {
			result->DotLocal = true;
			return result;
		}

	//
	// side-by-side next: the importer's own manifest (a DLL's), then the process's. The search below doesn't
	// depend on the importer (unless it has dependent load flags), so it's cached by name alone
	//
	if (!m_KernelMode) {
		std::wstring file(name);
		bool fromImage = importer.empty() || _wcsicmp(importer.c_str(), m_ImagePath.c_str()) == 0;
		// a DLL opened by itself has no process manifest: its own is the one its imports use
		auto const& dllContext = fromImage ? (m_ProcessContext.IsEmpty() ? DllContext(m_ImagePath) : m_ProcessContext) : DllContext(importer);
		if (auto path = FindRedirection(dllContext, file))
			return Result{ *path, false, true };
		if (&dllContext != &m_ProcessContext)
			if (auto path = FindRedirection(m_ProcessContext, file))
				return Result{ *path, false, true };
	}

	if (!m_KernelMode && (loadFlags & SearchFlags)) {
		auto importerDir = importer.empty() ? m_AppDir : importer.substr(0, importer.find_last_of(L"\\/"));
		auto key = std::format(L"{:X}|{}|{}", loadFlags & SearchFlags, (loadFlags & LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR) ? importerDir : L"", name);
		if (auto it = m_RestrictedCache.find(key); it != m_RestrictedCache.end())
			return it->second;
		auto result = SearchRestricted(name, importerDir, loadFlags);
		m_RestrictedCache.insert({ std::move(key), result });
		return result;
	}

	std::wstring key(name);
	if (auto it = m_Cache.find(key); it != m_Cache.end())
		return it->second;

	auto result = Search(name);
	m_Cache.insert({ std::move(key), result });
	return result;
}

std::optional<ModuleResolver::Result> ModuleResolver::Probe(std::wstring const& dir, std::wstring_view name) const {
	if (dir.empty())
		return std::nullopt;
	auto path = dir + L"\\" + std::wstring(name);
	if (!FileExists(path))
		return std::nullopt;
	auto machine = ReadMachine(path.c_str());
	return Result{ path, !(machine && IsCompatibleMachine(m_Machine, *machine)) };
}

//
// with the importer's LOAD_LIBRARY_SEARCH_* flags: the known DLLs as always, then only the folders the flags name,
// in LoadLibraryEx's order (USER_DIRS adds nothing: a program adds those folders at run time)
//
std::optional<ModuleResolver::Result> ModuleResolver::SearchRestricted(std::wstring_view name, std::wstring const& importerDir, WORD loadFlags) const {
	std::vector<std::wstring const*> dirs;
	if (IsKnownDll(name))
		dirs.push_back(&m_SystemDir);
	if (loadFlags & LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR)
		dirs.push_back(&importerDir);
	if (loadFlags & (LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS))
		dirs.push_back(&m_AppDir);
	if (loadFlags & (LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | 0x4000))	// 0x4000: SYSTEM32_NO_FORWARDER
		dirs.push_back(&m_SystemDir);

	std::optional<Result> mismatch;
	for (auto dir : dirs) {
		auto result = Probe(*dir, name);
		if (!result)
			continue;
		result->Restricted = true;
		if (!result->MachineMismatch)
			return result;
		if (!mismatch)
			mismatch = result;
	}
	return mismatch;
}

std::optional<ModuleResolver::Result> ModuleResolver::Search(std::wstring_view name) const {
	std::vector<std::wstring const*> dirs;
	if (m_KernelMode) {
		dirs = { &m_SystemDir, &m_DriversDir, &m_AppDir };
	}
	else {
		// a known DLL is always mapped from the system directory, wherever the image is
		if (IsKnownDll(name))
			dirs.push_back(&m_SystemDir);
		dirs.insert(dirs.end(), { &m_AppDir, &m_SystemDir, &m_System16Dir, &m_WindowsDir });
		for (auto& dir : m_PathDirs)
			dirs.push_back(&dir);
		// user-mode images don't import drivers, but keep finding .sys files where they live
		auto ext = name.rfind(L'.');
		if (ext != std::wstring_view::npos && _wcsicmp(std::wstring(name.substr(ext)).c_str(), L".sys") == 0)
			dirs.push_back(&m_DriversDir);
	}

	//
	// The loader passes over an image built for another architecture and keeps searching,
	// so a mismatch is only the answer when nothing else is found.
	//
	std::optional<Result> mismatch;
	for (auto dir : dirs) {
		auto result = Probe(*dir, name);
		if (!result)
			continue;
		if (!result->MachineMismatch)
			return result;
		if (!mismatch)
			mismatch = result;
	}
	return mismatch;
}

bool ModuleResolver::IsKnownDll(std::wstring_view name) const {
	// \KnownDlls32 holds the x86 list; there is no list for ARM32 images
	if (m_Machine == IMAGE_FILE_MACHINE_ARMNT)
		return false;
	return KnownDlls(m_Wow).contains(std::wstring(FileName(name)));
}

ModuleResolver::NameSet const& ModuleResolver::KnownDlls(bool wow) {
	static NameSet s_Known[2];
	static bool s_Loaded[2];

	auto& known = s_Known[wow ? 1 : 0];
	if (!s_Loaded[wow ? 1 : 0]) {
		s_Loaded[wow ? 1 : 0] = true;
		std::vector<std::wstring> names;
		if (!ReadKnownDllsDirectory(wow ? L"\\KnownDlls32" : L"\\KnownDlls", names))
			ReadKnownDllsRegistry(names);
		known.insert(names.begin(), names.end());
	}
	return known;
}

std::optional<WORD> ModuleResolver::ReadMachine(PCWSTR path) {
	auto hFile = ::CreateFile(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
		return std::nullopt;

	std::optional<WORD> machine;
	IMAGE_DOS_HEADER dos;
	DWORD bytes;
	if (::ReadFile(hFile, &dos, sizeof(dos), &bytes, nullptr) && bytes == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
		::SetFilePointer(hFile, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
		struct {
			DWORD Signature;
			IMAGE_FILE_HEADER FileHeader;
		} nt;
		if (::ReadFile(hFile, &nt, sizeof(nt), &bytes, nullptr) && bytes == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE)
			machine = nt.FileHeader.Machine;
	}
	::CloseHandle(hFile);
	return machine;
}

bool ModuleResolver::IsCompatibleMachine(WORD target, WORD module) {
	if (target == module)
		return true;
	// on ARM64, x64 (and ARM64EC) processes load the ARM64X system DLLs, whose header says ARM64
	auto isX64OrArm64 = [](WORD m) { return m == IMAGE_FILE_MACHINE_AMD64 || m == IMAGE_FILE_MACHINE_ARM64; };
	return isX64OrArm64(target) && isX64OrArm64(module);
}
