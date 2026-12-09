#include "pch.h"
#include "resource.h"
#include "Compare.h"
#include "View.h"

PCWSTR Difference::KindText(Kind kind) {
	switch (kind) {
		case Kind::ModuleAdded: return L"Module added";
		case Kind::ModuleRemoved: return L"Module removed";
		case Kind::ModuleChanged: return L"Module changed";
		case Kind::ExportAdded: return L"Export added";
		case Kind::ExportRemoved: return L"Export removed";
		case Kind::ImportAdded: return L"Import added";
		case Kind::ImportRemoved: return L"Import removed";
	}
	return L"";
}

namespace {
	std::wstring Lower(std::wstring text) {
		::CharLowerBuff(text.data(), (DWORD)text.size());
		return text;
	}

	std::wstring Wide(std::string const& text) {
		return (PCWSTR)CString(text.c_str());
	}

	std::wstring Folder(std::wstring const& path) {
		auto slash = path.rfind(L'\\');
		return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
	}

	bool IsFound(ModuleInfo const& mi) {
		return mi.PE.IsLoaded() && !mi.MachineMismatch;
	}

	struct Side {
		CView const& View;
		ModuleInfo const* Root{};
		std::wstring RootFolder;	// with the trailing backslash
		// by lowercase name; a second module with a name already taken goes by its name and place
		std::map<std::wstring, ModuleInfo const*> Modules;

		explicit Side(CView const& view) : View(view) {
			auto& path = view.GetSummary().Path;
			RootFolder = Folder(path);
			for (auto& mi : view.GetModules()) {
				if (!Root && _wcsicmp(mi->FullPath.c_str(), path.c_str()) == 0) {
					Root = mi.get();
					continue;
				}
				auto key = Lower(mi->Name);
				if (!Modules.try_emplace(key, mi.get()).second)
					Modules.try_emplace(key + L" (" + Lower(Place(*mi)) + L")", mi.get());
			}
		}

		// where the module is: relative to the program's folder if it's in it
		std::wstring Place(ModuleInfo const& mi) const {
			if (mi.IsApiSet)
				return L"(API set)";
			if (mi.FullPath.empty())
				return L"(not found)";
			if (!RootFolder.empty() && mi.FullPath.size() > RootFolder.size() &&
				_wcsnicmp(mi.FullPath.c_str(), RootFolder.c_str(), RootFolder.size()) == 0)
				return L"<program folder>\\" + mi.FullPath.substr(RootFolder.size());
			return mi.FullPath;
		}
	};

	// function keys (lowercase) -> what to show
	using FunctionSet = std::map<std::string, std::wstring>;

	FunctionSet ExportSet(ModuleInfo const& mi) {
		FunctionSet set;
		for (auto& exp : mi.Exports) {
			if (exp.FuncName.empty())
				set.try_emplace(std::format("#{}", exp.Ordinal), std::format(L"#{}", exp.Ordinal));
			else
				set.try_emplace(exp.FuncName, Wide(exp.FuncName));
		}
		return set;
	}

	FunctionSet ImportSet(ModuleInfo const& mi) {
		FunctionSet set;
		for (auto imports : { &mi.PE.GetImports(), &mi.PE.GetDelayImports() }) {
			for (auto& lib : *imports) {
				auto module = lib.ModuleName;
				std::ranges::transform(module, module.begin(), [](char c) { return (char)tolower((unsigned char)c); });
				for (auto& func : lib.Functions) {
					auto name = func.FuncName.empty() && func.Ordinal ? std::format("#{}", *func.Ordinal) : func.FuncName;
					set.try_emplace(module + "!" + name, Wide(lib.ModuleName + "!" + name));
				}
			}
		}
		return set;
	}

	void AddDifferences(std::vector<Difference>& diffs, FunctionSet const& older, FunctionSet const& newer,
		Difference const& base, Difference::Kind added, Difference::Kind removed) {
		for (auto& [key, text] : newer)
			if (!older.contains(key)) {
				auto diff = base;
				diff.Type = added;
				diff.Details = text;
				diffs.push_back(std::move(diff));
			}
		for (auto& [key, text] : older)
			if (!newer.contains(key)) {
				auto diff = base;
				diff.Type = removed;
				diff.Details = text;
				diffs.push_back(std::move(diff));
			}
	}

	std::wstring OrNone(std::wstring const& text) {
		return text.empty() ? L"(none)" : text;
	}

	void CompareModule(std::vector<Difference>& diffs, Side const& oldSide, Side const& newSide,
		ModuleInfo const& a, ModuleInfo const& b, std::wstring name) {
		Difference base{ Difference::Kind::ModuleChanged, std::move(name), {}, &a, &b };
		auto changed = [&](std::wstring details) {
			auto diff = base;
			diff.Details = std::move(details);
			diffs.push_back(std::move(diff));
		};

		if (a.IsApiSet || b.IsApiSet) {
			if (a.IsApiSet != b.IsApiSet)
				changed(a.IsApiSet ? L"Was an API set, now a file: " + newSide.Place(b) : L"Was a file, now an API set");
			else if (a.ApiSetHost != b.ApiSetHost)
				changed(std::format(L"Host: {} -> {}", OrNone(a.ApiSetHost), OrNone(b.ApiSetHost)));
			return;
		}

		bool foundA = IsFound(a), foundB = IsFound(b);
		if (foundA != foundB) {
			auto where = [](Side const& side, ModuleInfo const& mi) {
				return mi.MachineMismatch ? L"of another architecture at " + mi.FullPath : side.Place(mi);
			};
			changed(foundA ? L"Now missing (was " + oldSide.Place(a) + L")" : L"Now found: " + where(newSide, b));
			return;
		}
		if (!foundA) {
			if (a.MachineMismatch != b.MachineMismatch || oldSide.Place(a) != newSide.Place(b))
				changed(std::format(L"Location: {} -> {}", oldSide.Place(a), newSide.Place(b)));
			return;
		}

		if (auto pa = oldSide.Place(a), pb = newSide.Place(b); _wcsicmp(pa.c_str(), pb.c_str()) != 0)
			changed(std::format(L"Location: {} -> {}", pa, pb));
		if (a.GetArch() != b.GetArch())
			changed(std::format(L"Architecture: {} -> {}", CView::MachineTypeToString(a.GetArch()), CView::MachineTypeToString(b.GetArch())));
		auto va = VersionDetails::VersionText(a.GetVersion().FileVersion), vb = VersionDetails::VersionText(b.GetVersion().FileVersion);
		if (va != vb)
			changed(std::format(L"File version: {} -> {}", OrNone(va), OrNone(vb)));

		// the same file: nothing else can differ
		if (_wcsicmp(a.FullPath.c_str(), b.FullPath.c_str()) == 0)
			return;
		bool rebuilt = a.GetLinkTime() != b.GetLinkTime() || a.PE.GetFileSize() != b.PE.GetFileSize();
		if (!rebuilt && va == vb)
			return;
		if (rebuilt && va == vb)
			changed(std::format(L"Rebuilt: linked {} -> {}, {:L} -> {:L} bytes", (PCWSTR)a.GetLinkTimeText(), (PCWSTR)b.GetLinkTimeText(),
				a.PE.GetFileSize(), b.PE.GetFileSize()));
		AddDifferences(diffs, ExportSet(a), ExportSet(b), base, Difference::Kind::ExportAdded, Difference::Kind::ExportRemoved);
		AddDifferences(diffs, ImportSet(a), ImportSet(b), base, Difference::Kind::ImportAdded, Difference::Kind::ImportRemoved);
	}
}

std::vector<Difference> CompareViews(CView const& older, CView const& newer) {
	std::vector<Difference> diffs;
	Side oldSide(older), newSide(newer);

	if (oldSide.Root && newSide.Root) {
		auto name = oldSide.Root->Name == newSide.Root->Name ? newSide.Root->Name : oldSide.Root->Name + L" -> " + newSide.Root->Name;
		CompareModule(diffs, oldSide, newSide, *oldSide.Root, *newSide.Root, std::move(name));
	}
	for (auto& [key, mi] : newSide.Modules) {
		if (auto it = oldSide.Modules.find(key); it != oldSide.Modules.end())
			CompareModule(diffs, oldSide, newSide, *it->second, *mi, mi->Name);
		else
			diffs.push_back({ Difference::Kind::ModuleAdded, mi->Name, newSide.Place(*mi), nullptr, mi });
	}
	for (auto& [key, mi] : oldSide.Modules)
		if (!newSide.Modules.contains(key))
			diffs.push_back({ Difference::Kind::ModuleRemoved, mi->Name, oldSide.Place(*mi), mi, nullptr });

	// by module, modules' own changes first
	std::ranges::stable_sort(diffs, [](auto& d1, auto& d2) {
		if (auto c = _wcsicmp(d1.Module.c_str(), d2.Module.c_str()); c != 0)
			return c < 0;
		return d1.Type < d2.Type;
	});
	return diffs;
}
