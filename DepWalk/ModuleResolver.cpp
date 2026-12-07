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
}

WORD ModuleResolver::Machine() const {
	return m_Machine;
}

std::wstring const& ModuleResolver::SystemDirectory() const {
	return m_SystemDir;
}

std::optional<ModuleResolver::Result> ModuleResolver::Resolve(std::wstring_view name) const {
	std::wstring key(name);
	if (auto it = m_Cache.find(key); it != m_Cache.end())
		return it->second;

	auto result = Search(name);
	m_Cache.insert({ std::move(key), result });
	return result;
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
		if (dir->empty())
			continue;
		auto path = *dir + L"\\" + std::wstring(name);
		if (!FileExists(path))
			continue;
		auto machine = ReadMachine(path.c_str());
		if (machine && IsCompatibleMachine(m_Machine, *machine))
			return Result{ path };
		if (!mismatch)
			mismatch = Result{ path, true };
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
