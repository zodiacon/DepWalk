#include "pch.h"
#include "PEFile.h"
#include <mutex>
#include <unordered_map>
#pragma warning(push)
#pragma warning(disable: 4244 4267)	// LIEF's headers narrow sizes
#include <LIEF/PE.hpp>
#include <LIEF/logging.hpp>
#pragma warning(pop)

#pragma comment(lib, "bcrypt")	// mbedtls, which LIEF links, gets random numbers from it

namespace {
	bool ReadWholeFile(std::wstring const& path, std::vector<uint8_t>& data) {
		auto hFile = ::CreateFile(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;
		LARGE_INTEGER size;
		bool ok = ::GetFileSizeEx(hFile, &size) && size.QuadPart > 0 && size.QuadPart < (1LL << 31);
		if (ok) {
			data.resize((size_t)size.QuadPart);
			DWORD read;
			ok = ::ReadFile(hFile, data.data(), (DWORD)data.size(), &read, nullptr) && read == data.size();
		}
		::CloseHandle(hFile);
		return ok;
	}

	// the NUL-terminated string at an RVA, as far as its section has data
	std::string_view StringAt(LIEF::PE::Binary const& pe, uint32_t rva) {
		auto section = pe.section_from_rva(rva);
		if (!section)
			return {};
		auto content = section->content();
		auto offset = size_t(rva - section->virtual_address());
		if (offset >= content.size())
			return {};
		auto text = (char const*)content.data() + offset;
		return std::string_view(text, strnlen(text, content.size() - offset));
	}

	// LIEF doesn't keep where the export names are: the name pointer table has it
	std::unordered_map<std::string_view, DWORD> ExportNameRvas(LIEF::PE::Binary const& pe, LIEF::PE::Export const& exports) {
		std::unordered_map<std::string_view, DWORD> rvas;
		auto count = exports.names_addr_table_cnt();
		auto table = pe.get_content_from_virtual_address(exports.names_addr_table_rva(), count * sizeof(DWORD), LIEF::Binary::VA_TYPES::RVA);
		for (size_t i = 0; i + sizeof(DWORD) <= table.size(); i += sizeof(DWORD)) {
			DWORD rva;
			memcpy(&rva, table.data() + i, sizeof(rva));
			if (auto name = StringAt(pe, rva); !name.empty())
				rvas.emplace(name, rva);
		}
		return rvas;
	}

	std::wstring FromUtf16(std::u16string const& text) {
		return std::wstring(text.begin(), text.end());
	}

	template<typename Entry>
	PEImportFunction ImportFunction(Entry const& entry) {
		PEImportFunction func;
		if (entry.is_ordinal())
			func.Ordinal = entry.ordinal();
		else {
			func.FuncName = entry.name();
			func.Hint = entry.hint();
		}
		return func;
	}
}

bool PEFile::Open(std::wstring_view path) {
	Close();

	static std::once_flag quiet;
	std::call_once(quiet, [] { LIEF::logging::disable(); });	// it writes warnings about odd files to stderr

	std::wstring fullPath(path);
	std::vector<uint8_t> data;
	if (!ReadWholeFile(fullPath, data))
		return false;
	auto fileSize = data.size();

	// relocations, exceptions and the signature are big and DepWalk doesn't show them
	LIEF::PE::ParserConfig config;
	config.parse_signature = false;
	config.parse_reloc = false;
	config.parse_exceptions = false;
	config.parse_arm64x_binary = false;

	std::unique_ptr<LIEF::PE::Binary> pe;
	try {
		pe = LIEF::PE::Parser::parse(std::move(data), config);
	}
	catch (...) {
	}
	if (!pe)
		return false;

	//
	// headers
	//
	auto& file = pe->header();
	auto& opt = pe->optional_header();
	auto& h = m_Headers;
	h.Is64 = opt.magic() == LIEF::PE::PE_TYPE::PE32_PLUS;
	h.File.Machine = (WORD)file.machine();
	h.File.NumberOfSections = file.numberof_sections();
	h.File.TimeDateStamp = file.time_date_stamp();
	h.File.PointerToSymbolTable = file.pointerto_symbol_table();
	h.File.NumberOfSymbols = file.numberof_symbols();
	h.File.SizeOfOptionalHeader = file.sizeof_optional_header();
	h.File.Characteristics = (WORD)file.characteristics();
	h.Magic = (WORD)opt.magic();
	h.LinkerMajor = opt.major_linker_version();
	h.LinkerMinor = opt.minor_linker_version();
	h.SizeOfCode = opt.sizeof_code();
	h.EntryPoint = opt.addressof_entrypoint();
	h.ImageBase = opt.imagebase();
	h.SectionAlignment = opt.section_alignment();
	h.FileAlignment = opt.file_alignment();
	h.OsMajor = opt.major_operating_system_version();
	h.OsMinor = opt.minor_operating_system_version();
	h.ImageMajor = opt.major_image_version();
	h.ImageMinor = opt.minor_image_version();
	h.SubsystemMajor = opt.major_subsystem_version();
	h.SubsystemMinor = opt.minor_subsystem_version();
	h.SizeOfImage = opt.sizeof_image();
	h.SizeOfHeaders = opt.sizeof_headers();
	h.CheckSum = opt.checksum();
	h.Subsystem = (WORD)opt.subsystem();
	h.DllCharacteristics = (WORD)opt.dll_characteristics();

	//
	// imports and exports
	//
	for (auto& lib : pe->imports()) {
		PEImportModule module{ lib.name() };
		for (auto& entry : lib.entries())
			module.Functions.push_back(ImportFunction(entry));
		m_Imports.push_back(std::move(module));
	}
	for (auto& lib : pe->delay_imports()) {
		PEImportModule module{ lib.name() };
		for (auto& entry : lib.entries())
			module.Functions.push_back(ImportFunction(entry));
		m_DelayImports.push_back(std::move(module));
	}
	if (auto exports = pe->get_export()) {
		//
		// LIEF names an export that is forwarded by ordinal only after its forwarder ("ieframe.#141") and doesn't
		// mark it forwarded, so names come from the name pointer table, and forwarders from the address table:
		// an address inside the export directory is a forwarder string
		//
		auto nameRvas = ExportNameRvas(*pe, *exports);
		auto addresses = pe->get_content_from_virtual_address(exports->export_addr_table_rva(),
			exports->export_addr_table_cnt() * sizeof(DWORD), LIEF::Binary::VA_TYPES::RVA);
		auto dir = pe->data_directory(LIEF::PE::DataDirectory::TYPES::EXPORT_TABLE);
		for (auto& entry : exports->entries()) {
			PEExportFunction func;
			func.Ordinal = entry.ordinal();
			if (auto it = nameRvas.find(entry.name()); it != nameRvas.end()) {
				func.FuncName = entry.name();
				func.NameRVA = it->second;
			}
			auto index = size_t(func.Ordinal - exports->ordinal_base()) * sizeof(DWORD);
			if (index + sizeof(DWORD) <= addresses.size()) {
				memcpy(&func.FuncRVA, addresses.data() + index, sizeof(DWORD));
				if (dir && func.FuncRVA >= dir->RVA() && func.FuncRVA < dir->RVA() + dir->size())
					func.ForwarderName = StringAt(*pe, func.FuncRVA);
			}
			m_Exports.push_back(std::move(func));
		}
	}

	//
	// sections, data directories, debug entries, load configuration, the CLR header and the resources' types
	//
	for (auto& section : pe->sections())
		m_Sections.push_back({ section.name(), (DWORD)section.virtual_address(), section.virtual_size(), section.characteristics() });

	for (auto& dir : pe->data_directories()) {
		if (dir.type() == LIEF::PE::DataDirectory::TYPES::RESERVED || dir.type() == LIEF::PE::DataDirectory::TYPES::UNKNOWN)
			break;
		// the certificates' address is a file offset, which LIEF looks up as an RVA: they aren't in a section
		bool inSection = dir.has_section() && dir.type() != LIEF::PE::DataDirectory::TYPES::CERTIFICATE_TABLE;
		m_DataDirectories.push_back({ dir.RVA(), dir.size(), inSection ? dir.section()->name() : std::string() });
	}

	for (auto& debug : pe->debug()) {
		PEDebugEntry entry;
		entry.Type = (DWORD)debug.type();
		if (auto pdb = debug.as<LIEF::PE::CodeViewPDB>()) {
			entry.PdbPath = pdb->filename();
			GUID guid;
			auto& signature = pdb->signature();
			static_assert(sizeof(guid) == sizeof(signature));
			memcpy(&guid, signature.data(), sizeof(guid));
			entry.PdbGuid = guid;
			entry.PdbAge = pdb->age();
		}
		else if (auto ex = debug.as<LIEF::PE::ExDllCharacteristics>()) {
			entry.ExDllCharacteristics = (DWORD)ex->characteristics();
		}
		m_DebugEntries.push_back(std::move(entry));
	}

	if (auto lc = pe->load_configuration()) {
		PELoadConfig config;
		if (auto flags = lc->guard_flags())
			config.GuardFlags = *flags;
		if (auto table = lc->se_handler_table())
			config.SEHandlerTable = *table;
		if (auto count = lc->se_handler_count())
			config.SEHandlerCount = *count;
		config.Size = lc->size();
		config.TimeDateStamp = lc->timedatestamp();
		config.SecurityCookie = lc->security_cookie();
		config.GuardCFFunctionCount = lc->guard_cf_function_count().value_or(0);
		config.GuardIatEntryCount = lc->guard_address_taken_iat_entry_count().value_or(0);
		config.GuardLongJumpTargetCount = lc->guard_long_jump_target_count().value_or(0);
		config.GuardEHContinuationCount = lc->guard_eh_continuation_count().value_or(0);
		config.HybridMetadata = lc->chpe_metadata_pointer().value_or(0) != 0;
		config.DynamicRelocations = lc->dynamic_value_reloc_table().value_or(0) != 0 || lc->dynamic_value_reloctable_offset().value_or(0) != 0;
		config.VolatileMetadata = lc->volatile_metadata_pointer().value_or(0) != 0;
		config.Enclave = lc->enclave_configuration_ptr().value_or(0) != 0;
		config.DependentLoadFlags = lc->dependent_load_flags();
		config.GlobalFlagsSet = lc->global_flags_set();
		config.GlobalFlagsClear = lc->global_flags_clear();
		config.ProcessHeapFlags = lc->process_heap_flags();
		m_LoadConfig = config;
	}

	if (auto tls = pe->tls()) {
		PETls info;
		// the callbacks are VAs, relocated with the image
		for (auto va : tls->callbacks())
			if (va >= h.ImageBase && va - h.ImageBase < h.SizeOfImage)
				info.Callbacks.push_back(DWORD(va - h.ImageBase));
		auto& [start, end] = tls->addressof_raw_data();
		info.TemplateSize = end > start ? end - start : 0;
		info.ZeroFill = tls->sizeof_zero_fill();
		m_Tls = std::move(info);
	}

	if (auto clr = pe->data_directory(LIEF::PE::DataDirectory::TYPES::CLR_RUNTIME_HEADER); clr && clr->RVA() && clr->size()) {
		PEClrHeader header;
		auto content = clr->content();
		if (content.size() >= offsetof(IMAGE_COR20_HEADER, Flags) + sizeof(DWORD)) {
			IMAGE_COR20_HEADER cor{};
			memcpy(&cor, content.data(), (std::min)(content.size(), sizeof(cor)));
			header.MajorRuntimeVersion = cor.MajorRuntimeVersion;
			header.MinorRuntimeVersion = cor.MinorRuntimeVersion;
			header.Flags = cor.Flags;
		}
		m_ClrHeader = header;
	}

	if (auto root = pe->resources()) {
		for (auto& type : root->childs()) {
			PEResourceType resType;
			if (type.has_name())
				resType.Name = FromUtf16(type.name());
			else
				resType.Id = (WORD)type.id();
			resType.Count = type.is_directory() ? (int)type.childs().size() : 1;
			m_ResourceTypes.push_back(std::move(resType));
		}
	}

	m_FileSize = fileSize;
	m_Path = std::move(fullPath);
	return true;
}

void PEFile::Close() {
	*this = PEFile();
}

bool PEFile::IsLoaded() const {
	return !m_Path.empty();
}

PEFile::operator bool() const {
	return IsLoaded();
}

std::wstring const& PEFile::GetPath() const {
	return m_Path;
}

ULONGLONG PEFile::GetFileSize() const {
	return m_FileSize;
}

PEHeaders const& PEFile::GetHeaders() const {
	return m_Headers;
}

bool PEFile::Is64() const {
	return m_Headers.Is64;
}

std::vector<PEImportModule> const& PEFile::GetImports() const {
	return m_Imports;
}

std::vector<PEImportModule> const& PEFile::GetDelayImports() const {
	return m_DelayImports;
}

std::vector<PEExportFunction> const& PEFile::GetExports() const {
	return m_Exports;
}

std::vector<PESection> const& PEFile::GetSections() const {
	return m_Sections;
}

std::vector<PEDataDirectory> const& PEFile::GetDataDirectories() const {
	return m_DataDirectories;
}

std::vector<PEDebugEntry> const& PEFile::GetDebugEntries() const {
	return m_DebugEntries;
}

std::optional<PELoadConfig> const& PEFile::GetLoadConfig() const {
	return m_LoadConfig;
}

std::optional<PETls> const& PEFile::GetTls() const {
	return m_Tls;
}

std::optional<PEClrHeader> const& PEFile::GetClrHeader() const {
	return m_ClrHeader;
}

std::vector<PEResourceType> const& PEFile::GetResourceTypes() const {
	return m_ResourceTypes;
}
