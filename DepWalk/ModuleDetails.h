#pragma once

class PEFile;
struct ModuleInfo;

//
// what an image asks the loader and the CPU for against exploits, from its headers
//
struct ImageSecurity {
	bool Valid{ false };			// an image was read
	bool Is64{ false };				// PE32+
	bool Managed{ false };			// has a CLR header (.NET)
	bool ResourceOnly{ false };		// no code and no entry point: nothing to protect
	bool Aslr{ false };				// relocatable at a random base (dynamic base, relocations kept)
	bool RelocsStripped{ false };	// dynamic base asked for, but there's nothing to relocate it with
	bool HighEntropyVa{ false };
	bool Dep{ false };				// NX compatible (64-bit images always are)
	bool Cfg{ false };				// Control Flow Guard: asked for and instrumented
	bool Cet{ false };				// CET shadow stack compatible
	bool ForceIntegrity{ false };	// the loader checks its signature
	std::optional<bool> SafeSeh;	// 32-bit x86 only: no handlers, or a table of them
};

ImageSecurity ReadImageSecurity(PEFile const& pe);

// whether users that aren't administrators can add files to the folder (a DLL planted there would load);
// read from the folder's DACL: Everyone, Authenticated Users, Users or Interactive allowed to add files. Cached per folder
bool IsFolderWritableByUsers(std::wstring const& folder);

// "No ASLR, No CFG, Unsigned": what DepWalk warns about in a module (reads its signature); "" for none
std::wstring SecurityWarnings(ModuleInfo const& mi);

//
// the details pane: rows in groups, for one module
//
enum class DetailGroup { File, Image, Security, LoadConfig, Tls, Debug, Sections, Directories, Resources, Count };
PCWSTR DetailGroupName(DetailGroup group);

struct DetailItem {
	DetailGroup Group;
	std::wstring Name;
	std::wstring Value;
};

std::vector<DetailItem> ModuleDetails(ModuleInfo const& mi);
