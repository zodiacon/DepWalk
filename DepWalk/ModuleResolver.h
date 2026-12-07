#pragma once

#include <map>
#include <optional>
#include <set>

//
// Finds the file the Windows loader would map for an imported module name, for a given target image.
// The search runs for the target's architecture and directory, not DepWalk's own, and nothing is loaded
// into DepWalk's process.
//
// User mode (SafeDllSearchMode, the default): KnownDLLs, the image's directory, the system directory,
// the 16-bit system directory, the Windows directory, then PATH. Not modeled: SxS manifests, .local
// redirection, the target's current directory and AddDllDirectory/SetDllDirectory calls made at run time.
//
// Kernel mode (drivers): the system directory, System32\drivers, then the image's directory.
//
class ModuleResolver {
public:
	struct Result {
		std::wstring Path;
		bool MachineMismatch{ false };	// the only file found is for another architecture
	};

	ModuleResolver(std::wstring_view imagePath, WORD machine, bool kernelMode);

	std::optional<Result> Resolve(std::wstring_view name) const;

	WORD Machine() const;
	std::wstring const& SystemDirectory() const;

	static std::optional<WORD> ReadMachine(PCWSTR path);
	static bool IsCompatibleMachine(WORD target, WORD module);

private:
	struct LessNoCase {
		bool operator()(std::wstring const& s1, std::wstring const& s2) const {
			return _wcsicmp(s1.c_str(), s2.c_str()) < 0;
		}
	};
	using NameSet = std::set<std::wstring, LessNoCase>;

	static NameSet const& KnownDlls(bool wow);

	std::optional<Result> Search(std::wstring_view name) const;
	bool IsKnownDll(std::wstring_view name) const;

	WORD m_Machine;
	bool m_KernelMode;
	bool m_Wow{ false };	// 32-bit target on a 64-bit OS
	std::wstring m_AppDir, m_SystemDir, m_System16Dir, m_WindowsDir, m_DriversDir;
	std::vector<std::wstring> m_PathDirs;
	mutable std::map<std::wstring, std::optional<Result>, LessNoCase> m_Cache;
};
