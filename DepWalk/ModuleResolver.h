#pragma once

#include <array>
#include <map>
#include <optional>
#include <set>

//
// Finds the file the Windows loader would map for an imported module name, for a given target image.
// The search runs for the target's architecture and directory, not DepWalk's own, and nothing is loaded
// into DepWalk's process.
//
// User mode (SafeDllSearchMode, the default): .local redirection, side-by-side (SxS) redirection, KnownDLLs, the
// image's directory, the system directory, the 16-bit system directory, the Windows directory, then PATH. Not
// modeled: the system default activation context, the target's current directory, and what the target does at run
// time (AddDllDirectory/SetDllDirectory, activating contexts of its own before LoadLibrary).
//
// .local: an EXE with app.exe.local beside it (honored only without a manifest, unless DevOverrideEnable is set
// under Image File Execution Options): a folder of that name is searched first, and a file of that name makes the
// EXE's own folder come first. KnownDLLs aren't redirected.
//
// Dependent load flags (the importer's load configuration, /DEPENDENTLOADFLAG): with LOAD_LIBRARY_SEARCH_* flags,
// a module's imports are searched for, after redirection and KnownDLLs, only in the importer's folder
// (DLL_LOAD_DIR), the application's folder (APPLICATION_DIR) and the system directory (SYSTEM32), in that order.
//
// SxS: the target's activation context is made by Windows (CreateActCtx) from the image's manifest: an EXE's
// RT_MANIFEST resource 1 (or an external app.exe.manifest), for the target's architecture, which every module's
// imports use. A DLL with a manifest of its own (resource 2) uses it for its own imports first.
//
// Kernel mode (drivers): the system directory, System32\drivers, then the image's directory.
//
class ModuleResolver {
public:
	struct Result {
		std::wstring Path;
		bool MachineMismatch{ false };	// the only file found is for another architecture
		bool SideBySide{ false };		// redirected by an activation context
		bool DotLocal{ false };			// redirected by app.exe.local
		bool Restricted{ false };		// searched for with the importer's dependent load flags
	};

	ModuleResolver(std::wstring_view imagePath, WORD machine, bool kernelMode);
	~ModuleResolver();
	ModuleResolver(ModuleResolver const&) = delete;
	ModuleResolver& operator=(ModuleResolver const&) = delete;

	// importer: the full path of the module whose import this is (empty: the image's own);
	// loadFlags: its load configuration's DependentLoadFlags
	std::optional<Result> Resolve(std::wstring_view name, std::wstring const& importer = {}, WORD loadFlags = 0) const;

	// whether a module's dependent load flags replace the standard search order for its imports
	static bool IsSearchRestricted(WORD loadFlags) {
		return (loadFlags & SearchFlags) != 0;
	}

	// the .local redirection in effect: the folder searched first, or the EXE's own folder (a file); empty for none
	std::wstring const& DotLocalDirectory() const;

	WORD Machine() const;
	std::wstring const& SystemDirectory() const;

	static std::optional<WORD> ReadMachine(PCWSTR path);
	static bool IsCompatibleMachine(WORD target, WORD module);

	struct LessNoCase {
		bool operator()(std::wstring const& s1, std::wstring const& s2) const {
			return _wcsicmp(s1.c_str(), s2.c_str()) < 0;
		}
	};
	using NameSet = std::set<std::wstring, LessNoCase>;

	// the KnownDLLs of 64-bit (or native) processes, or of 32-bit ones on a 64-bit system (wow)
	static NameSet const& KnownDlls(bool wow);

private:
	// the LOAD_LIBRARY_SEARCH_* flags that replace the standard search order
	// (0x4000 is LOAD_LIBRARY_SEARCH_SYSTEM32_NO_FORWARDER, newer than the SDK's 0x0A00 headers)
	static constexpr WORD SearchFlags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
		LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | 0x4000;

	std::optional<Result> Search(std::wstring_view name) const;
	std::optional<Result> SearchRestricted(std::wstring_view name, std::wstring const& importerDir, WORD loadFlags) const;
	// the file in the folder, if it's there (MachineMismatch: only for another architecture)
	std::optional<Result> Probe(std::wstring const& dir, std::wstring_view name) const;
	bool IsKnownDll(std::wstring_view name) const;
	//
	// Windows makes activation contexts only for the calling process's architecture. For a target of another one
	// the context is the folders of the manifest's dependencies, found in WinSxS here (the highest installed
	// version with the version asked for's major and minor, which is what Microsoft's publisher policies redirect to)
	//
	struct SxsContext {
		HANDLE Handle{ INVALID_HANDLE_VALUE };		// made by Windows
		std::vector<std::wstring> AssemblyDirs;		// found here
		bool IsEmpty() const {
			return Handle == INVALID_HANDLE_VALUE && AssemblyDirs.empty();
		}
	};
	struct AssemblyRef {
		std::string Name, Version, PublicKeyToken, Architecture;
	};

	SxsContext CreateContext(std::wstring const& path, UINT resourceId) const;
	SxsContext const& DllContext(std::wstring const& dllPath) const;
	std::optional<std::wstring> FindRedirection(SxsContext const& context, std::wstring const& name) const;
	static std::string ReadManifest(std::wstring const& path, UINT resourceId);
	static std::vector<AssemblyRef> ParseDependencies(std::string const& manifest);
	std::optional<std::wstring> FindAssembly(AssemblyRef const& ref) const;

	WORD m_Machine;
	bool m_KernelMode;
	bool m_Wow{ false };	// 32-bit target on a 64-bit OS
	std::wstring m_AppDir, m_SystemDir, m_System16Dir, m_WindowsDir, m_DriversDir;
	std::vector<std::wstring> m_PathDirs;
	std::wstring m_DotLocalDir;
	mutable std::map<std::wstring, std::optional<Result>, LessNoCase> m_Cache, m_RestrictedCache;
	std::wstring m_ImagePath;
	bool m_NativeContexts{ false };		// the target is DepWalk's architecture: Windows makes the contexts
	SxsContext m_ProcessContext;		// from the image's manifest, if it has one
	// the contexts of DLLs' own manifests, and the lookups in Windows' contexts by name
	mutable std::map<std::wstring, SxsContext, LessNoCase> m_DllContexts;
	mutable std::map<std::pair<HANDLE, std::wstring>, std::optional<std::wstring>> m_Redirections;
};
