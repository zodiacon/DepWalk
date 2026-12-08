#pragma once

// a file's version resource: the fixed version numbers and a few of its strings
struct VersionDetails {
	ULONG64 FileVersion{ 0 };		// major.minor.build.revision, 16 bits each (0: no version resource)
	ULONG64 ProductVersion{ 0 };
	std::wstring Company;
	std::wstring Description;

	static std::wstring VersionText(ULONG64 version);	// "10.0.26100.1"; "" for 0
};

VersionDetails ReadVersionDetails(std::wstring const& path);

// a file's Authenticode signature, embedded or in a system catalog; checked offline (no revocation or URL retrieval)
struct SignatureDetails {
	enum class State { NotSigned, Signed, NotTrusted };
	State Status{ State::NotSigned };
	std::wstring Signer;	// the signing certificate's subject, if known
	bool Catalog{ false };	// signed through a catalog, not an embedded signature

	std::wstring Text() const;	// "Microsoft Windows", "(not signed)", "Contoso (not trusted)"
};

SignatureDetails ReadSignature(std::wstring const& path);
