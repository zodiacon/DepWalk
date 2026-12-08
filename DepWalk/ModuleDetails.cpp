#include "pch.h"
#include "resource.h"
#include "ModuleDetails.h"
#include "View.h"
#include <AclAPI.h>

#ifndef IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS
#define IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS 20
#endif
#ifndef IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT
#define IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT 0x01
#endif

namespace {
	// the optional header's fields that are the same in both formats, and the ones that differ in size
	struct OptionalHeader {
		bool Is64;
		WORD Magic;
		BYTE LinkerMajor, LinkerMinor;
		DWORD SizeOfCode;
		DWORD EntryPoint;
		ULONGLONG ImageBase;
		DWORD SectionAlignment, FileAlignment;
		WORD OsMajor, OsMinor, ImageMajor, ImageMinor, SubsystemMajor, SubsystemMinor;
		DWORD SizeOfImage, SizeOfHeaders, CheckSum;
		WORD Subsystem, DllCharacteristics;
		IMAGE_FILE_HEADER File;
	};

	std::optional<OptionalHeader> ReadHeaders(PEFile const& pe) {
		if (!pe || !pe->IsLoaded())
			return {};
		auto nt = pe->GetNTHeader();
		if (!nt)
			return {};
		OptionalHeader h{};
		h.Is64 = pe->GetFileInfo()->IsPE64;
		h.File = nt->NTHdr32.FileHeader;	// the same in both
		auto copy = [&](auto const& oh) {
			h.Magic = oh.Magic;
			h.LinkerMajor = oh.MajorLinkerVersion;
			h.LinkerMinor = oh.MinorLinkerVersion;
			h.SizeOfCode = oh.SizeOfCode;
			h.EntryPoint = oh.AddressOfEntryPoint;
			h.ImageBase = oh.ImageBase;
			h.SectionAlignment = oh.SectionAlignment;
			h.FileAlignment = oh.FileAlignment;
			h.OsMajor = oh.MajorOperatingSystemVersion;
			h.OsMinor = oh.MinorOperatingSystemVersion;
			h.ImageMajor = oh.MajorImageVersion;
			h.ImageMinor = oh.MinorImageVersion;
			h.SubsystemMajor = oh.MajorSubsystemVersion;
			h.SubsystemMinor = oh.MinorSubsystemVersion;
			h.SizeOfImage = oh.SizeOfImage;
			h.SizeOfHeaders = oh.SizeOfHeaders;
			h.CheckSum = oh.CheckSum;
			h.Subsystem = oh.Subsystem;
			h.DllCharacteristics = oh.DllCharacteristics;
		};
		if (h.Is64)
			copy(nt->NTHdr64.OptionalHeader);
		else
			copy(nt->NTHdr32.OptionalHeader);
		return h;
	}

	std::wstring Hex(ULONGLONG value) {
		return std::format(L"0x{:X}", value);
	}

	// "6,945,272", as the user's locale groups digits
	std::wstring Grouped(ULONGLONG value) {
		auto digits = std::to_wstring(value);
		WCHAR sep[8]{};
		if (!::GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, sep, _countof(sep)))
			return digits;
		std::wstring text;
		for (size_t i = 0; i < digits.size(); i++) {
			if (i > 0 && (digits.size() - i) % 3 == 0)
				text += sep;
			text += digits[i];
		}
		return text;
	}

	PCWSTR YesNo(bool value) {
		return value ? L"Yes" : L"No";
	}

	std::wstring Widen(std::string_view text) {
		// section names keep their NUL padding (8 characters)
		text = text.substr(0, text.find('\0'));
		return std::wstring(text.begin(), text.end());	// section names, PDB paths: ASCII (or close enough)
	}

	std::wstring Flags(DWORD value, std::initializer_list<std::pair<DWORD, PCWSTR>> names) {
		std::wstring text;
		for (auto& [flag, name] : names) {
			if ((value & flag) == 0)
				continue;
			if (!text.empty())
				text += L", ";
			text += name;
		}
		return text.empty() ? L"(none)" : text;
	}

	PCWSTR const s_DirectoryNames[] = {
		L"Export", L"Import", L"Resource", L"Exception", L"Certificates", L"Base relocations", L"Debug", L"Architecture",
		L"Global pointer", L"TLS", L"Load configuration", L"Bound import", L"Import address table", L"Delay import", L"CLR runtime",
	};

	std::wstring ResourceTypeName(WORD id) {
		static std::unordered_map<WORD, PCWSTR> const names{
			{ 1, L"Cursor" }, { 2, L"Bitmap" }, { 3, L"Icon" }, { 4, L"Menu" }, { 5, L"Dialog" }, { 6, L"String table" },
			{ 7, L"Font directory" }, { 8, L"Font" }, { 9, L"Accelerators" }, { 10, L"Raw data" }, { 11, L"Message table" },
			{ 12, L"Cursor group" }, { 14, L"Icon group" }, { 16, L"Version" }, { 17, L"Dialog include" }, { 19, L"Plug and Play" },
			{ 20, L"VxD" }, { 21, L"Animated cursor" }, { 22, L"Animated icon" }, { 23, L"HTML" }, { 24, L"Manifest" },
		};
		auto it = names.find(id);
		return it == names.end() ? std::format(L"#{}", id) : it->second;
	}

	//
	// the resource directory's types and how many resources each has
	// (libpe parsed them when it loaded the file: it doesn't keep the file mapped)
	//
	std::vector<std::pair<std::wstring, int>> ResourceTypes(PEFile const& pe) {
		std::vector<std::pair<std::wstring, int>> types;
		auto root = pe->GetResources();
		if (!root)
			return types;
		for (auto& type : root->ResData) {
			auto& entry = type.ResDirEntry;
			auto name = entry.NameIsString ? type.ResName : ResourceTypeName(entry.Id);
			types.emplace_back(std::move(name), entry.DataIsDirectory ? (int)type.ResLvL2.ResData.size() : 1);
		}
		return types;
	}

	struct LessNoCase {
		bool operator()(std::wstring const& s1, std::wstring const& s2) const {
			return _wcsicmp(s1.c_str(), s2.c_str()) < 0;
		}
	};
}

ImageSecurity ReadImageSecurity(PEFile const& pe) {
	ImageSecurity security;
	auto h = ReadHeaders(pe);
	if (!h)
		return security;
	security.Valid = true;
	security.Is64 = h->Is64;
	auto dll = h->DllCharacteristics;
	security.RelocsStripped = (h->File.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) != 0;
	security.Aslr = (dll & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) && !security.RelocsStripped;
	security.HighEntropyVa = h->Is64 && (dll & IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA) && security.Aslr;
	// a 64-bit process can't execute its data, whatever the image says
	security.Dep = h->Is64 || (dll & IMAGE_DLLCHARACTERISTICS_NX_COMPAT);
	security.ForceIntegrity = (dll & IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY) != 0;
	security.ResourceOnly = h->EntryPoint == 0 && h->SizeOfCode == 0;
	security.Managed = pe->GetCOMDescriptor() != nullptr;

	auto config = pe->GetLoadConfig();
	DWORD guardFlags = 0;
	if (config)
		guardFlags = h->Is64 ? config->LCD64.GuardFlags : config->LCD32.GuardFlags;
	security.Cfg = (dll & IMAGE_DLLCHARACTERISTICS_GUARD_CF) && (guardFlags & IMAGE_GUARD_CF_INSTRUMENTED);

	if (auto debug = pe->GetDebug()) {
		for (auto& entry : *debug)
			if (entry.DebugDir.Type == IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS && entry.DebugDir.SizeOfData >= sizeof(DWORD))
				security.Cet = (entry.DebugHdrInfo.Header[0] & IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT) != 0;
	}

	if (h->File.Machine == IMAGE_FILE_MACHINE_I386)
		security.SafeSeh = (dll & IMAGE_DLLCHARACTERISTICS_NO_SEH) || (config && config->LCD32.SEHandlerTable && config->LCD32.SEHandlerCount);
	return security;
}

bool IsFolderWritableByUsers(std::wstring const& folder) {
	static std::map<std::wstring, bool, LessNoCase> cache;
	if (auto it = cache.find(folder); it != cache.end())
		return it->second;

	bool writable = false;
	PACL dacl = nullptr;
	PSECURITY_DESCRIPTOR sd = nullptr;
	if (::GetNamedSecurityInfo(folder.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) == ERROR_SUCCESS) {
		if (!dacl) {
			writable = true;	// a NULL DACL: anyone can do anything
		}
		else {
			BYTE sids[4][SECURITY_MAX_SID_SIZE];
			WELL_KNOWN_SID_TYPE const types[] = { WinWorldSid, WinAuthenticatedUserSid, WinBuiltinUsersSid, WinInteractiveSid };
			for (int i = 0; i < 4; i++) {
				DWORD size = SECURITY_MAX_SID_SIZE;
				::CreateWellKnownSid(types[i], nullptr, sids[i], &size);
			}
			// allowing ACEs that apply to the folder itself; a deny ACE for the same group isn't weighed
			for (DWORD i = 0; i < dacl->AceCount && !writable; i++) {
				ACE_HEADER* header;
				if (!::GetAce(dacl, i, (void**)&header) || header->AceType != ACCESS_ALLOWED_ACE_TYPE || (header->AceFlags & INHERIT_ONLY_ACE))
					continue;
				auto ace = reinterpret_cast<ACCESS_ALLOWED_ACE*>(header);
				if ((ace->Mask & (FILE_ADD_FILE | GENERIC_WRITE | GENERIC_ALL)) == 0)
					continue;
				for (auto& sid : sids)
					if (::EqualSid(&ace->SidStart, sid))
						writable = true;
			}
		}
		::LocalFree(sd);
	}
	cache[folder] = writable;
	return writable;
}

std::wstring SecurityWarnings(ModuleInfo const& mi) {
	if (mi.IsApiSet || mi.FullPath.empty() || !mi.PE || !mi.PE->IsLoaded())
		return {};
	auto& security = mi.GetImageSecurity();
	if (!security.Valid)
		return {};
	std::wstring text;
	auto add = [&](PCWSTR warning) {
		if (!text.empty())
			text += L", ";
		text += warning;
	};
	if (!security.ResourceOnly) {
		if (!security.Aslr)
			add(L"No ASLR");
		if (!security.Dep)
			add(L"No DEP");
		// CFG instruments native code; an IL-only assembly has none
		if (!security.Cfg && !security.Managed)
			add(L"No CFG");
		if (security.SafeSeh && !*security.SafeSeh && !security.Managed)
			add(L"No SafeSEH");
	}
	switch (mi.GetSignature().Status) {
		case SignatureDetails::State::NotSigned: add(L"Unsigned"); break;
		case SignatureDetails::State::NotTrusted: add(L"Untrusted signature"); break;
	}
	if (auto slash = mi.FullPath.rfind(L'\\'); slash != std::wstring::npos && IsFolderWritableByUsers(mi.FullPath.substr(0, slash)))
		add(L"Folder writable by users");
	return text;
}

PCWSTR DetailGroupName(DetailGroup group) {
	static PCWSTR const names[] = { L"File", L"Image", L"Security", L"Debug", L"Sections", L"Data Directories", L"Resources" };
	static_assert(_countof(names) == (size_t)DetailGroup::Count);
	return names[(int)group];
}

std::vector<DetailItem> ModuleDetails(ModuleInfo const& mi) {
	std::vector<DetailItem> items;
	auto add = [&](DetailGroup group, std::wstring name, std::wstring value) {
		items.push_back({ group, std::move(name), std::move(value) });
	};
	using enum DetailGroup;

	add(File, L"Name", mi.Name);
	if (mi.IsApiSet) {
		add(File, L"Kind", L"API set (a contract the loader maps to a host DLL)");
		add(File, L"Host", mi.ApiSetHost);
		return items;
	}
	if (mi.FullPath.empty() || !mi.PE || !mi.PE->IsLoaded()) {
		add(File, L"Status", mi.MachineMismatch ? L"Found only for another architecture" : L"Not found");
		if (!mi.FullPath.empty())
			add(File, L"Path", mi.FullPath);
		return items;
	}
	auto& pe = mi.PE;

	// the file
	add(File, L"Path", mi.FullPath);
	add(File, L"Size", Grouped(pe.GetFileSize()) + L" bytes");
	add(File, L"File time", (PCWSTR)mi.GetFileTime());
	auto& version = mi.GetVersion();
	if (version.FileVersion)
		add(File, L"File version", VersionDetails::VersionText(version.FileVersion));
	if (version.ProductVersion)
		add(File, L"Product version", VersionDetails::VersionText(version.ProductVersion));
	if (!version.Company.empty())
		add(File, L"Company", version.Company);
	if (!version.Description.empty())
		add(File, L"Description", version.Description);

	// the headers
	auto h = ReadHeaders(pe);
	if (!h)
		return items;
	add(Image, L"Kind", (h->File.Characteristics & IMAGE_FILE_DLL) ? L"DLL" : L"Executable");
	add(Image, L"Machine", CView::MachineTypeToString(h->File.Machine));
	add(Image, L"Format", h->Is64 ? L"PE32+" : L"PE32");
	add(Image, L"Subsystem", std::format(L"{} {}.{}", (PCWSTR)CView::SubsystemToString(h->Subsystem), h->SubsystemMajor, h->SubsystemMinor));
	add(Image, L"OS version", std::format(L"{}.{}", h->OsMajor, h->OsMinor));
	add(Image, L"Image version", std::format(L"{}.{}", h->ImageMajor, h->ImageMinor));
	add(Image, L"Linker version", std::format(L"{}.{}", h->LinkerMajor, h->LinkerMinor));
	add(Image, L"Link time stamp", (PCWSTR)mi.GetLinkTimeText());
	add(Image, L"Image base", Hex(h->ImageBase));
	add(Image, L"Entry point", h->EntryPoint ? Hex(h->EntryPoint) : L"(none)");
	add(Image, L"Size of image", std::format(L"{} ({} bytes)", Hex(h->SizeOfImage), Grouped(h->SizeOfImage)));
	add(Image, L"Section alignment", Hex(h->SectionAlignment));
	add(Image, L"File alignment", Hex(h->FileAlignment));
	add(Image, L"Checksum", h->CheckSum ? Hex(h->CheckSum) : L"(none)");
	add(Image, L"Characteristics", std::format(L"{} ({})", Hex(h->File.Characteristics), Flags(h->File.Characteristics, {
		{ IMAGE_FILE_EXECUTABLE_IMAGE, L"Executable" }, { IMAGE_FILE_DLL, L"DLL" }, { IMAGE_FILE_RELOCS_STRIPPED, L"Relocations stripped" },
		{ IMAGE_FILE_LARGE_ADDRESS_AWARE, L"Large address aware" }, { IMAGE_FILE_32BIT_MACHINE, L"32-bit" },
		{ IMAGE_FILE_DEBUG_STRIPPED, L"Debug info stripped" }, { IMAGE_FILE_SYSTEM, L"System file" },
		{ IMAGE_FILE_REMOVABLE_RUN_FROM_SWAP, L"Run from swap (removable)" }, { IMAGE_FILE_NET_RUN_FROM_SWAP, L"Run from swap (network)" },
		{ IMAGE_FILE_UP_SYSTEM_ONLY, L"Uniprocessor only" } })));
	add(Image, L"DLL characteristics", std::format(L"{} ({})", Hex(h->DllCharacteristics), Flags(h->DllCharacteristics, {
		{ IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA, L"High entropy VA" }, { IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE, L"Dynamic base" },
		{ IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY, L"Force integrity" }, { IMAGE_DLLCHARACTERISTICS_NX_COMPAT, L"NX compatible" },
		{ IMAGE_DLLCHARACTERISTICS_NO_ISOLATION, L"No isolation" }, { IMAGE_DLLCHARACTERISTICS_NO_SEH, L"No SEH" },
		{ IMAGE_DLLCHARACTERISTICS_NO_BIND, L"No bind" }, { IMAGE_DLLCHARACTERISTICS_APPCONTAINER, L"AppContainer" },
		{ IMAGE_DLLCHARACTERISTICS_WDM_DRIVER, L"WDM driver" }, { IMAGE_DLLCHARACTERISTICS_GUARD_CF, L"Guard CF" },
		{ IMAGE_DLLCHARACTERISTICS_TERMINAL_SERVER_AWARE, L"Terminal server aware" } })));
	if (auto clr = pe->GetCOMDescriptor())
		add(Image, L".NET", std::format(L"Yes (runtime {}.{}{})", clr->CorHdr.MajorRuntimeVersion, clr->CorHdr.MinorRuntimeVersion,
			(clr->CorHdr.Flags & COMIMAGE_FLAGS_ILONLY) ? L", IL only" : L""));

	// security
	auto& security = mi.GetImageSecurity();
	add(Security, L"ASLR", security.RelocsStripped && !security.Aslr ? L"No (dynamic base, but the relocations are stripped)" : YesNo(security.Aslr));
	if (security.Is64)
		add(Security, L"High entropy ASLR", YesNo(security.HighEntropyVa));
	add(Security, L"DEP", security.Is64 ? L"Yes (always, for 64-bit code)" : YesNo(security.Dep));
	add(Security, L"Control Flow Guard", YesNo(security.Cfg));
	add(Security, L"CET shadow stack", YesNo(security.Cet));
	if (security.SafeSeh)
		add(Security, L"SafeSEH", YesNo(*security.SafeSeh));
	add(Security, L"Force integrity", YesNo(security.ForceIntegrity));
	auto& signature = mi.GetSignature();
	add(Security, L"Signature", signature.Text() + (signature.Status != SignatureDetails::State::NotSigned ? (signature.Catalog ? L" (catalog)" : L" (embedded)") : L""));
	auto folder = mi.FullPath.substr(0, mi.FullPath.rfind(L'\\'));
	add(Security, L"Folder writable by users", YesNo(IsFolderWritableByUsers(folder)));
	auto warnings = SecurityWarnings(mi);
	add(Security, L"Warnings", warnings.empty() ? L"(none)" : warnings);

	// debug information
	if (auto debug = pe->GetDebug()) {
		for (auto& entry : *debug) {
			auto& header = entry.DebugHdrInfo.Header;
			if (entry.DebugDir.Type == IMAGE_DEBUG_TYPE_CODEVIEW && header[0] == 0x53445352) {	// "RSDS": PDB 7.0
				add(Debug, L"PDB", Widen(entry.DebugHdrInfo.PDBName));
				auto& guid = *reinterpret_cast<GUID const*>(&header[1]);
				WCHAR text[64];
				::StringFromGUID2(guid, text, _countof(text));
				add(Debug, L"PDB GUID and age", std::format(L"{} {}", text, header[5]));
			}
			else if (entry.DebugDir.Type == IMAGE_DEBUG_TYPE_REPRO) {
				add(Debug, L"Reproducible build", L"Yes");
			}
		}
	}

	// sections
	if (auto sections = pe->GetSecHeaders()) {
		for (auto& section : *sections) {
			auto& s = section.SecHdr;
			std::wstring access;
			access += (s.Characteristics & IMAGE_SCN_MEM_READ) ? L'R' : L'-';
			access += (s.Characteristics & IMAGE_SCN_MEM_WRITE) ? L'W' : L'-';
			access += (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) ? L'X' : L'-';
			PCWSTR content = (s.Characteristics & IMAGE_SCN_CNT_CODE) ? L"code" :
				(s.Characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA) ? L"uninitialized data" :
				(s.Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA) ? L"data" : L"";
			auto name = Widen(section.SectionName.empty() ? std::string((char const*)s.Name, strnlen((char const*)s.Name, 8)) : section.SectionName);
			add(Sections, name, std::format(L"RVA {}, size {}, {}{}{}", Hex(s.VirtualAddress), Hex(s.Misc.VirtualSize), access,
				*content ? L", " : L"", content));
		}
	}

	// data directories that are there
	if (auto dirs = pe->GetDataDirs()) {
		for (size_t i = 0; i < dirs->size() && i < _countof(s_DirectoryNames); i++) {
			auto& dir = (*dirs)[i];
			if (dir.DataDir.VirtualAddress == 0 && dir.DataDir.Size == 0)
				continue;
			// the certificates' address is a file offset: they aren't mapped
			auto value = std::format(L"{} {}, size {}", i == IMAGE_DIRECTORY_ENTRY_SECURITY ? L"Offset" : L"RVA",
				Hex(dir.DataDir.VirtualAddress), Hex(dir.DataDir.Size));
			if (!dir.Section.empty())
				value += L" (" + Widen(dir.Section) + L")";
			add(Directories, s_DirectoryNames[i], value);
		}
	}

	for (auto& [type, count] : ResourceTypes(pe))
		add(Resources, type, std::to_wstring(count));

	return items;
}
