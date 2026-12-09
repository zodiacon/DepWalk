#pragma once

class CView;
struct ModuleInfo;

// one way in which a newer view's modules differ from an older one's
struct Difference {
	enum class Kind {
		ModuleAdded, ModuleRemoved,
		ModuleChanged,		// found or missing, location, version, architecture, API set host, or the file was rebuilt
		ExportAdded, ExportRemoved,
		ImportAdded, ImportRemoved,	// Details: "module!function"
	};
	Kind Type;
	std::wstring Module;			// the module's name ("old.exe -> new.exe" for roots with different names)
	std::wstring Details;
	ModuleInfo const* Old{};		// the module in the older view (nullptr: added)
	ModuleInfo const* New{};		// and in the newer one (nullptr: removed)

	static PCWSTR KindText(Kind kind);
};

//
// Modules are matched by name (the roots with each other, whatever their names), and a program's own modules are
// compared by their place relative to its folder, so two builds in different folders compare by what changed in them.
// Functions are compared only for modules whose files differ
//
std::vector<Difference> CompareViews(CView const& older, CView const& newer);
