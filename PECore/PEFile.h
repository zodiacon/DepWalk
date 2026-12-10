#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <optional>

//
// What DepWalk needs of a PE image. Open parses the file with LIEF, copies these out and lets LIEF's
// objects go: nothing keeps the file open or mapped, and LIEF's headers stay out of this one (they clash
// with WinTrust.h's macros)
//

struct PEImportFunction {
	std::string FuncName;			// empty when imported by ordinal
	std::optional<WORD> Ordinal;	// set when imported by ordinal
	WORD Hint{};
};

struct PEImportModule {
	std::string ModuleName;
	std::vector<PEImportFunction> Functions;
};

struct PEExportFunction {
	std::string FuncName;			// empty when exported by ordinal only
	std::string ForwarderName;		// "MODULE.Function" or "MODULE.#ordinal" when forwarded
	DWORD Ordinal{};				// as importers use it: the directory's base is included
	DWORD FuncRVA{};
	DWORD NameRVA{};				// 0 when it has no name
};

// the file header, and the optional header's fields, whichever its format
struct PEHeaders {
	bool Is64{};
	IMAGE_FILE_HEADER File{};
	WORD Magic{};
	BYTE LinkerMajor{}, LinkerMinor{};
	DWORD SizeOfCode{};
	DWORD EntryPoint{};
	ULONGLONG ImageBase{};
	DWORD SectionAlignment{}, FileAlignment{};
	WORD OsMajor{}, OsMinor{}, ImageMajor{}, ImageMinor{}, SubsystemMajor{}, SubsystemMinor{};
	DWORD SizeOfImage{}, SizeOfHeaders{}, CheckSum{};
	WORD Subsystem{}, DllCharacteristics{};
};

struct PESection {
	std::string Name;
	DWORD VirtualAddress{}, VirtualSize{}, Characteristics{};
};

struct PEDataDirectory {
	DWORD VirtualAddress{}, Size{};	// the certificates' address is a file offset
	std::string Section;			// the section it's in, if any
};

struct PEDebugEntry {
	DWORD Type{};
	// IMAGE_DEBUG_TYPE_CODEVIEW with a PDB 7.0 ("RSDS") record
	std::string PdbPath;
	std::optional<GUID> PdbGuid;
	DWORD PdbAge{};
	// IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS
	DWORD ExDllCharacteristics{};
};

struct PELoadConfig {
	DWORD Size{};						// the structure's, which grows with each Windows version
	DWORD TimeDateStamp{};
	DWORD GuardFlags{};
	ULONGLONG SEHandlerTable{}, SEHandlerCount{};	// x86 only
	ULONGLONG SecurityCookie{};			// a VA (0: none, so no /GS cookie of its own)
	ULONGLONG GuardCFFunctionCount{}, GuardIatEntryCount{}, GuardLongJumpTargetCount{}, GuardEHContinuationCount{};
	bool HybridMetadata{};				// CHPE (ARM64EC/ARM64X, or x86 on ARM64)
	bool DynamicRelocations{};
	bool VolatileMetadata{};
	bool Enclave{};
	WORD DependentLoadFlags{};			// LOAD_LIBRARY_SEARCH_* for the image's own imports (0: the default)
	DWORD GlobalFlagsSet{}, GlobalFlagsClear{};
	DWORD ProcessHeapFlags{};
};

struct PETls {
	std::vector<DWORD> Callbacks;		// RVAs, in the order the loader calls them
	ULONGLONG TemplateSize{};			// the data copied to each thread
	DWORD ZeroFill{};					// zeros after it
};

struct PEClrHeader {
	WORD MajorRuntimeVersion{}, MinorRuntimeVersion{};
	DWORD Flags{};
};

struct PEResourceType {
	std::wstring Name;		// empty for a type with an ID
	WORD Id{};
	int Count{};			// the resources of this type
};

class PEFile {
public:
	PEFile() = default;
	PEFile(PEFile&&) = default;
	PEFile& operator=(PEFile&&) = default;

	PEFile(PEFile const&) = delete;
	PEFile& operator=(PEFile const&) = delete;

	bool Open(std::wstring_view path);
	void Close();

	bool IsLoaded() const;
	explicit operator bool() const;

	std::wstring const& GetPath() const;
	ULONGLONG GetFileSize() const;

	PEHeaders const& GetHeaders() const;
	bool Is64() const;

	std::vector<PEImportModule> const& GetImports() const;
	std::vector<PEImportModule> const& GetDelayImports() const;
	std::vector<PEExportFunction> const& GetExports() const;
	std::vector<PESection> const& GetSections() const;
	std::vector<PEDataDirectory> const& GetDataDirectories() const;
	std::vector<PEDebugEntry> const& GetDebugEntries() const;
	std::optional<PELoadConfig> const& GetLoadConfig() const;
	std::optional<PETls> const& GetTls() const;
	std::optional<PEClrHeader> const& GetClrHeader() const;
	std::vector<PEResourceType> const& GetResourceTypes() const;

private:
	std::wstring m_Path;
	ULONGLONG m_FileSize{};
	PEHeaders m_Headers;
	std::vector<PEImportModule> m_Imports, m_DelayImports;
	std::vector<PEExportFunction> m_Exports;
	std::vector<PESection> m_Sections;
	std::vector<PEDataDirectory> m_DataDirectories;
	std::vector<PEDebugEntry> m_DebugEntries;
	std::optional<PELoadConfig> m_LoadConfig;
	std::optional<PETls> m_Tls;
	std::optional<PEClrHeader> m_ClrHeader;
	std::vector<PEResourceType> m_ResourceTypes;
};
