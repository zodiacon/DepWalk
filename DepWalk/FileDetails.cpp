#include "pch.h"
#include "FileDetails.h"
#include <SoftPub.h>
#include <mscat.h>
#include <format>

#pragma comment(lib, "version")
#pragma comment(lib, "wintrust")
#pragma comment(lib, "crypt32")

std::wstring VersionDetails::VersionText(ULONG64 version) {
	if (version == 0)
		return {};
	return std::format(L"{}.{}.{}.{}", version >> 48, (version >> 32) & 0xFFFF, (version >> 16) & 0xFFFF, version & 0xFFFF);
}

VersionDetails ReadVersionDetails(std::wstring const& path) {
	VersionDetails details;
	DWORD handle = 0;
	auto size = ::GetFileVersionInfoSize(path.c_str(), &handle);
	if (size == 0)
		return details;
	auto buffer = std::make_unique<BYTE[]>(size);
	if (!::GetFileVersionInfo(path.c_str(), 0, size, buffer.get()))
		return details;

	VS_FIXEDFILEINFO* fixed = nullptr;
	UINT len = 0;
	if (::VerQueryValue(buffer.get(), L"\\", (void**)&fixed, &len) && fixed && len >= sizeof(*fixed)) {
		details.FileVersion = ((ULONG64)fixed->dwFileVersionMS << 32) | fixed->dwFileVersionLS;
		details.ProductVersion = ((ULONG64)fixed->dwProductVersionMS << 32) | fixed->dwProductVersionLS;
	}

	// the strings of the first language the file lists, else the usual US English ones
	std::vector<std::wstring> tables;
	struct Translation { WORD Language, CodePage; } *translations = nullptr;
	if (::VerQueryValue(buffer.get(), L"\\VarFileInfo\\Translation", (void**)&translations, &len) && translations)
		for (UINT i = 0; i < len / sizeof(Translation); i++)
			tables.push_back(std::format(L"{:04x}{:04x}", translations[i].Language, translations[i].CodePage));
	tables.push_back(L"040904b0");
	tables.push_back(L"040904e4");

	auto query = [&](PCWSTR name) -> std::wstring {
		for (auto& table : tables) {
			PCWSTR value = nullptr;
			auto key = std::format(L"\\StringFileInfo\\{}\\{}", table, name);
			if (::VerQueryValue(buffer.get(), key.c_str(), (void**)&value, &len) && value && len > 0)
				return value;
		}
		return {};
	};
	details.Company = query(L"CompanyName");
	details.Description = query(L"FileDescription");
	return details;
}

std::wstring SignatureDetails::Text() const {
	switch (Status) {
		case State::NotSigned: return L"(not signed)";
		case State::NotTrusted: return Signer.empty() ? L"(not trusted)" : Signer + L" (not trusted)";
	}
	return Signer.empty() ? L"(signed)" : Signer;
}

namespace {
	std::wstring SignerFromState(HANDLE state) {
		auto provider = ::WTHelperProvDataFromStateData(state);
		if (!provider)
			return {};
		auto signer = ::WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0);
		if (!signer || signer->csCertChain == 0 || !signer->pasCertChain || !signer->pasCertChain[0].pCert)
			return {};
		WCHAR name[256];
		if (::CertGetNameString(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, _countof(name)) <= 1)
			return {};
		return name;
	}

	// data's union is set; returns WinVerifyTrust's result and the signer
	LONG Verify(WINTRUST_DATA& data, std::wstring& signer) {
		GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
		data.cbStruct = sizeof(data);
		data.dwUIChoice = WTD_UI_NONE;
		data.fdwRevocationChecks = WTD_REVOKE_NONE;
		data.dwStateAction = WTD_STATEACTION_VERIFY;
		// nothing from the network: the list shows this for every module
		data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
		auto status = ::WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
		if (data.hWVTStateData)
			signer = SignerFromState(data.hWVTStateData);
		data.dwStateAction = WTD_STATEACTION_CLOSE;
		::WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
		return status;
	}

	bool IsNoSignature(LONG status) {
		return status == TRUST_E_NOSIGNATURE || status == TRUST_E_SUBJECT_FORM_UNKNOWN || status == TRUST_E_PROVIDER_UNKNOWN;
	}

	// the file's signature through the catalogs that list its hash (most Windows files are signed this way)
	std::optional<SignatureDetails> ReadCatalogSignature(HANDLE hFile, std::wstring const& path) {
		// newer catalogs hash with SHA-256, older ones with SHA-1 (the default)
		for (PCWSTR algorithm : { BCRYPT_SHA256_ALGORITHM, (PCWSTR)nullptr }) {
			HCATADMIN admin = nullptr;
			if (!::CryptCATAdminAcquireContext2(&admin, nullptr, algorithm, nullptr, 0))
				continue;
			std::optional<SignatureDetails> result;
			DWORD size = 0;
			::CryptCATAdminCalcHashFromFileHandle2(admin, hFile, &size, nullptr, 0);
			std::vector<BYTE> hash(size);
			if (size && ::CryptCATAdminCalcHashFromFileHandle2(admin, hFile, &size, hash.data(), 0)) {
				if (auto catalog = ::CryptCATAdminEnumCatalogFromHash(admin, hash.data(), size, 0, nullptr)) {
					CATALOG_INFO info{ sizeof(info) };
					if (::CryptCATCatalogInfoFromContext(catalog, &info, 0)) {
						std::wstring tag;
						for (auto b : hash)
							tag += std::format(L"{:02X}", b);
						WINTRUST_CATALOG_INFO member{ sizeof(member) };
						member.pcwszCatalogFilePath = info.wszCatalogFile;
						member.pcwszMemberFilePath = path.c_str();
						member.pcwszMemberTag = tag.c_str();
						member.hMemberFile = hFile;
						member.pbCalculatedFileHash = hash.data();
						member.cbCalculatedFileHash = size;
						member.hCatAdmin = admin;
						WINTRUST_DATA data{};
						data.dwUnionChoice = WTD_CHOICE_CATALOG;
						data.pCatalog = &member;
						SignatureDetails details;
						details.Catalog = true;
						auto status = Verify(data, details.Signer);
						details.Status = status == ERROR_SUCCESS ? SignatureDetails::State::Signed : SignatureDetails::State::NotTrusted;
						result = details;
					}
					::CryptCATAdminReleaseCatalogContext(admin, catalog, 0);
				}
			}
			::CryptCATAdminReleaseContext(admin, 0);
			if (result)
				return result;
		}
		return {};
	}
}

SignatureDetails ReadSignature(std::wstring const& path) {
	SignatureDetails details;
	WINTRUST_FILE_INFO file{ sizeof(file) };
	file.pcwszFilePath = path.c_str();
	WINTRUST_DATA data{};
	data.dwUnionChoice = WTD_CHOICE_FILE;
	data.pFile = &file;
	auto status = Verify(data, details.Signer);
	if (status == ERROR_SUCCESS) {
		details.Status = SignatureDetails::State::Signed;
		return details;
	}
	if (!IsNoSignature(status)) {
		details.Status = SignatureDetails::State::NotTrusted;
		return details;
	}
	auto hFile = ::CreateFile(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
		return {};
	auto catalog = ReadCatalogSignature(hFile, path);
	::CloseHandle(hFile);
	return catalog ? *catalog : SignatureDetails{};
}
