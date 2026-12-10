// View.cpp : implementation of the CView class
//
/////////////////////////////////////////////////////////////////////////////

#include "pch.h"
#include "resource.h"
#include "QuietTreeEvents.h"
#include "View.h"
#include "ApiSets.h"
#include "AppSettings.h"
#include "Json.h"
#include <SortHelper.h>
#include <ListViewhelper.h>
#include <ClipboardHelper.h>
#include <DbgHelp.h>
#include <WTLHelper.h>

#pragma comment(lib, "dbghelp")

const CView::ModuleColumn CView::s_ModuleColumns[] = {
	{ L"Module Name", LVCFMT_LEFT, 280, ColumnType::Name },
	{ L"Full Path", LVCFMT_LEFT, 350, ColumnType::Path },
	{ L"Implementation DLL", LVCFMT_LEFT, 150, ColumnType::ApiSetHost },
	{ L"File Version", LVCFMT_LEFT, 120, ColumnType::FileVersion },
	{ L"Product Version", LVCFMT_LEFT, 120, ColumnType::ProductVersion },
	{ L"Company", LVCFMT_LEFT, 170, ColumnType::Company },
	{ L"Description", LVCFMT_LEFT, 220, ColumnType::Description },
	{ L"Signer", LVCFMT_LEFT, 170, ColumnType::Signer },
	{ L"Security Warnings", LVCFMT_LEFT, 220, ColumnType::Security },
	{ L"File Size", LVCFMT_RIGHT, 100, ColumnType::FileSize },
	{ L"File Time", LVCFMT_LEFT, 150, ColumnType::FileTime },
	{ L"Link Time Stamp", LVCFMT_LEFT, 100, ColumnType::LinkTime },
	{ L"Arch", LVCFMT_LEFT, 60, ColumnType::Arch },
	{ L"Image Base", LVCFMT_RIGHT, 100, ColumnType::ImageBase },
	{ L"Subsystem", LVCFMT_LEFT, 70, ColumnType::Subsystem },
	{ L"Load Address", LVCFMT_RIGHT, 110, ColumnType::LoadAddress },
};

static std::wstring ApiSetHostText(PCWSTR apiSet, PCWSTR importer = nullptr) {
	if (!IsApiSetSchemaSupported())
		return L"(unsupported)";
	auto host = ResolveApiSetHost(apiSet, importer);
	if (!host)
		return L"(not found)";
	return host->empty() ? L"(none)" : *host;
}

BOOL CView::PreTranslateMessage(MSG* pMsg) {
	pMsg;
	return FALSE;
}

LRESULT CView::OnSetFocus(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	m_Tree.SetFocus();
	return 0;
}

bool CView::ParseModules(PCWSTR path) {
	WCHAR fullpath[MAX_PATH];
	if (!::GetFullPathName(path, _countof(fullpath), fullpath, nullptr))
		return false;

	WORD machine;
	bool kernelMode = false;
	{
		PEFile pe;
		if (!pe.Open(fullpath))
			return false;
		machine = pe.GetHeaders().File.Machine;
		if (pe.GetHeaders().Subsystem == IMAGE_SUBSYSTEM_NATIVE) {
			// native user-mode images (smss.exe, autochk.exe) import ntdll; drivers and the kernel can't
			auto& imports = pe.GetImports();
			kernelMode = !imports.empty() && std::ranges::none_of(imports,
				[](auto& lib) { return _stricmp(lib.ModuleName.c_str(), "ntdll.dll") == 0; });
		}
	}
	m_Resolver = std::make_unique<ModuleResolver>(fullpath, machine, kernelMode);

	m_Modules.reserve(64);
	// the tree announces every item it adds or deletes: not one at a time (see QuietTreeEvents.h)
	QuietTreeEvents quiet(m_Tree);
	m_Tree.DeleteAllItems();
	m_Tree.SetRedraw(FALSE);
	// the file's icon goes right after the fixed ones, so it keeps its index when CreateImageLists makes the list again
	m_RootPath = fullpath;
	int image = m_ModuleImages.GetImageCount();
	if (!AddFileIcon(m_ModuleImages, DpiHelper::SmallIconSize(m_hWnd))) {
		m_RootPath.clear();
		image = -1;
	}
	auto [hItem, m] = ParsePE(fullpath, TVI_ROOT, image);
	WalkPendingDelayImports();
	m_RootImage = m->Icon;
	auto tmi = std::make_unique<ModuleTreeInfo>();
	tmi->Module = m;
	m_TreeItems.insert({ hItem, std::move(tmi) });
	MarkRepeatedNodes();
	m_Summary.Path = fullpath;
	m_Summary.Machine = machine;
	BuildSummary();
	m_Tree.Expand(m_Tree.GetRootItem(), TVE_EXPAND);
	m_Tree.SelectItem(hItem);

	m_Tree.SetRedraw(TRUE);

	UpdateModuleRows();

	return true;
}

HICON CView::GetMainIcon() const {
	// caller owns the returned icon
	return m_RootImage < 0 ? nullptr : m_ModuleImages.GetIcon(m_RootImage);
}

bool CView::AddFileIcon(CImageList& images, int size) const {
	// the file's own icon in the size asked for; a file without one (most DLLs) gets the icon of its type
	HICON hIcon = nullptr;
	if (::SHDefExtractIcon(m_RootPath.c_str(), 0, 0, &hIcon, nullptr, size) != S_OK) {
		WCHAR path[MAX_PATH];
		wcscpy_s(path, m_RootPath.c_str());
		WORD index = 0;
		hIcon = ::ExtractAssociatedIcon(_Module.GetModuleInstance(), path, &index);
	}
	if (!hIcon)
		return false;
	images.AddIcon(hIcon);
	::DestroyIcon(hIcon);
	return true;
}

void CView::CreateImageLists() {
	int size = DpiHelper::SmallIconSize(m_hWnd);
	auto create = [size](std::initializer_list<UINT> icons) {
		CImageList images;
		images.Create(size, size, ILC_COLOR32 | ILC_MASK, (int)icons.size() + 1, 4);
		for (auto id : icons) {
			auto hIcon = AtlLoadIconImage(id, LR_DEFAULTCOLOR, size, size);
			images.AddIcon(hIcon);
			::DestroyIcon(hIcon);
		}
		return images;
	};

	// a copy of each image so far with a badge in its bottom-right corner
	auto addBadged = [size](CImageList& images, UINT badgeId) {
		int badgeSize = (std::max)(size * 5 / 8, 8);
		CImageList badge;
		badge.Create(badgeSize, badgeSize, ILC_COLOR32 | ILC_MASK, 1, 0);
		auto hBadge = AtlLoadIconImage(badgeId, LR_DEFAULTCOLOR, badgeSize, badgeSize);
		badge.AddIcon(hBadge);
		::DestroyIcon(hBadge);
		for (int i = 0, count = images.GetImageCount(); i < count; i++) {
			CImageList merged(::ImageList_Merge(images, i, badge, 0, size - badgeSize, size - badgeSize));
			auto hIcon = merged.GetIcon(0);
			images.AddIcon(hIcon);
			::DestroyIcon(hIcon);
			merged.Destroy();
		}
		badge.Destroy();
	};

	// the order of the module icons is ModuleIcon's, which ParsePE's icon indices assume
	auto modules = create({ IDI_DLL, IDI_INTERFACE, IDI_MOD_ERROR, IDI_SYSFILE });
	addBadged(modules, IDI_MOD_ERROR);	// imports that the module doesn't export
	ATLASSERT(modules.GetImageCount() == 2 * FixedModuleIcons);
	AddTreeOverlays(modules, size);
	ATLASSERT(modules.GetImageCount() == 2 * FixedModuleIcons + OverlayCount);
	if (m_RootImage >= modules.GetImageCount()) {
		// a placeholder if the icon can't be had again, so the root's index stays valid
		if (!AddFileIcon(modules, size)) {
			auto hIcon = modules.GetIcon(0);
			modules.AddIcon(hIcon);
			::DestroyIcon(hIcon);
		}
	}
	auto exports = create({ IDI_FUNC_EXPORT, IDI_FUNC });	// forwarded, exported
	addBadged(exports, IDI_CHECK);	// imported by the selected node's importer
	auto imports = create({ IDI_FUNC_IMPORT });
	addBadged(imports, IDI_MOD_ERROR);	// not exported by the module

	// the controls share the lists (LVS_SHAREIMAGELISTS; a tree view never destroys its list): the old ones go once replaced
	m_Tree.SetImageList(modules);
	m_ModuleList.SetImageList(modules, LVSIL_SMALL);
	m_ExportsList.SetImageList(exports, LVSIL_SMALL);
	m_ImportsList.SetImageList(imports, LVSIL_SMALL);
	for (auto [current, made] : { std::pair{ &m_ModuleImages, &modules }, { &m_ExportImages, &exports }, { &m_ImportImages, &imports } }) {
		if (*current)
			current->Destroy();
		current->Attach(made->Detach());
	}
}

//
// the tree's overlay images: the shell's shortcut arrow for a node whose module is expanded elsewhere, a forward arrow
// in the top-left corner for a module loaded for forwarded exports, and both
//
void CView::AddTreeOverlays(CImageList& images, int size) {
	// a transparent image: no color, and a mask that's all "transparent"
	std::vector<BYTE> maskBits(((size + 15) / 16) * 2 * size, 0xff);
	CBitmap mask, color;
	mask.CreateBitmap(size, size, 1, 1, maskBits.data());
	BITMAPINFO bmi{ { sizeof(BITMAPINFOHEADER), size, -size, 1, 32 } };
	void* bits;
	color.Attach(::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
	ICONINFO ii{ TRUE, 0, 0, mask, color };
	auto hBlank = ::CreateIconIndirect(&ii);

	HICON hLink = nullptr;
	SHSTOCKICONINFO sii{ sizeof(sii) };
	if (SUCCEEDED(::SHGetStockIconInfo(SIID_LINK, SHGSI_ICONLOCATION, &sii)))
		::SHDefExtractIcon(sii.szPath, sii.iIcon, 0, &hLink, nullptr, size);

	CImageList bases;
	bases.Create(size, size, ILC_COLOR32 | ILC_MASK, 2, 0);
	bases.AddIcon(hLink ? hLink : hBlank);
	bases.AddIcon(hBlank);
	int badgeSize = (std::max)(size * 5 / 8, 8);
	CImageList badge;
	badge.Create(badgeSize, badgeSize, ILC_COLOR32 | ILC_MASK, 2, 0);
	auto hForward = AtlLoadIconImage(IDI_FORWARD, LR_DEFAULTCOLOR, badgeSize, badgeSize);
	badge.AddIcon(hForward);

	auto hDynamic = AtlLoadIconImage(IDI_DYNAMIC, LR_DEFAULTCOLOR, badgeSize, badgeSize);
	badge.AddIcon(hDynamic);

	int first = images.GetImageCount();
	images.AddIcon(hLink ? hLink : hBlank);	// OverlayRepeated
	for (int base : { 1, 0 }) {				// OverlayForwarded, OverlayForwardedRepeated
		CImageList merged(::ImageList_Merge(bases, base, badge, 0, 0, 0));
		auto hIcon = merged.GetIcon(0);
		images.AddIcon(hIcon);
		::DestroyIcon(hIcon);
		merged.Destroy();
	}
	{	// OverlayDynamic: a lightning bolt in the top-left corner
		CImageList merged(::ImageList_Merge(bases, 1, badge, 1, 0, 0));
		auto hIcon = merged.GetIcon(0);
		images.AddIcon(hIcon);
		::DestroyIcon(hIcon);
		merged.Destroy();
	}
	for (int i = 0; i < OverlayCount; i++)
		images.SetOverlayImage(first + i, OverlayRepeated + i);

	::DestroyIcon(hForward);
	::DestroyIcon(hDynamic);
	::DestroyIcon(hBlank);
	if (hLink)
		::DestroyIcon(hLink);
	badge.Destroy();
	bases.Destroy();
}

PCWSTR CView::MachineTypeToString(WORD type) {
	switch (type) {
		case IMAGE_FILE_MACHINE_I386: return L"x86";
		case IMAGE_FILE_MACHINE_ARM: return L"ARM";
		case IMAGE_FILE_MACHINE_ARMNT: return L"ARM NT";
		case IMAGE_FILE_MACHINE_IA64: return L"IA64";
		case IMAGE_FILE_MACHINE_AMD64: return L"x64";
		case IMAGE_FILE_MACHINE_ARM64: return L"ARM 64";
	}
	return L"";
}

CString CView::SubsystemToString(uint32_t type) {
	CString subsys;
	switch (type) {
		case IMAGE_SUBSYSTEM_UNKNOWN: return L"";
		case IMAGE_SUBSYSTEM_NATIVE: subsys = L"Native"; break;
		case IMAGE_SUBSYSTEM_WINDOWS_GUI: subsys = L"Window GUI"; break;
		case IMAGE_SUBSYSTEM_WINDOWS_CUI: subsys = L"Windows CUI"; break;
		case IMAGE_SUBSYSTEM_OS2_CUI: subsys = L"OS2 CUI"; break;
		case IMAGE_SUBSYSTEM_POSIX_CUI: subsys = L"POSIX CUI"; break;
		case IMAGE_SUBSYSTEM_NATIVE_WINDOWS: subsys = L"Native Windows 9x"; break;
		case IMAGE_SUBSYSTEM_WINDOWS_CE_GUI: subsys = L"Windows CE GUI"; break;
		case IMAGE_SUBSYSTEM_EFI_APPLICATION: subsys = L"EFI Application"; break;
		case IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER: subsys = L"EFI Boot Service Driver"; break;
		case IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER: subsys = L"EFI Runtime Driver"; break;
		case IMAGE_SUBSYSTEM_EFI_ROM: subsys = L"EFI ROM"; break;
		case IMAGE_SUBSYSTEM_XBOX: subsys = L"XBOX"; break;
		case IMAGE_SUBSYSTEM_WINDOWS_BOOT_APPLICATION: subsys = L"Windows Boot Application"; break;
		default: subsys = L"(Unknown)"; break;
	}
	CString temp;
	temp.Format(L" (%d)", (int)type);
	return subsys + temp;
}

namespace {
	// whether text contains pattern (lowercase), in any case; function names are ASCII
	template<typename Char>
	bool ContainsNoCase(std::basic_string_view<Char> text, std::wstring_view pattern) {
		if (pattern.size() > text.size())
			return false;
		for (size_t i = 0; i + pattern.size() <= text.size(); i++) {
			size_t j = 0;
			while (j < pattern.size() && ::towlower((wchar_t)(std::make_unsigned_t<Char>)text[i + j]) == pattern[j])
				j++;
			if (j == pattern.size())
				return true;
		}
		return false;
	}
	bool ContainsNoCase(std::wstring const& text, std::wstring_view pattern) {
		return ContainsNoCase(std::wstring_view(text), pattern);
	}
	bool ContainsNoCase(std::string const& text, std::wstring_view pattern) {
		return ContainsNoCase(std::string_view(text), pattern);
	}
}

void CView::SetFilter(std::wstring const& text) {
	auto filter = text;
	std::transform(filter.begin(), filter.end(), filter.begin(), ::towlower);
	if (filter == m_Filter)
		return;
	m_Filter = std::move(filter);
	// the rows selected now aren't the same items once filtered
	for (auto list : { &m_ModuleList, &m_ImportsList, &m_ExportsList })
		list->SetItemState(-1, 0, LVIS_SELECTED | LVIS_FOCUSED);
	UpdateModuleRows();
	UpdateNodeRows();
}

void CView::UpdateModuleRows() {
	m_ModuleRows.clear();
	for (size_t i = 0; i < m_Modules.size(); i++)
		if (ContainsNoCase(m_Modules[i]->Name, m_Filter))
			m_ModuleRows.push_back(i);
	m_ModuleList.SetItemCount((int)m_ModuleRows.size());
	m_ModuleList.Invalidate();
}

void CView::UpdateNodeRows() {
	m_ImportRows.clear();
	m_ExportRows.clear();
	if (auto node = SelectedNode()) {
		for (size_t i = 0; i < node->Imports.size(); i++)
			if (ContainsNoCase(node->Imports[i].FuncName, m_Filter))
				m_ImportRows.push_back(i);
		auto& exports = ExportsOf(*node);
		for (size_t i = 0; i < exports.size(); i++)
			if (ContainsNoCase(exports[i].FuncName, m_Filter))
				m_ExportRows.push_back(i);
	}
	m_ImportsList.SetItemCount((int)m_ImportRows.size());
	m_ExportsList.SetItemCount((int)m_ExportRows.size());
	m_ImportsList.Invalidate();
	m_ExportsList.Invalidate();
}

bool CView::FindInTree(std::wstring const& text, bool next) {
	std::wstring pattern(text);
	std::transform(pattern.begin(), pattern.end(), pattern.begin(), ::towlower);
	if (pattern.empty())
		return false;
	// the focus stays where it is (the find box), so Enter finds the next one
	return SelectNextNode([&](HTREEITEM hItem) {
		auto it = m_TreeItems.find(hItem);
		return it != m_TreeItems.end() && it->second->Module && ContainsNoCase(it->second->Module->Name, pattern);
		}, next, false);
}

CString CView::ModuleColumnText(ModuleInfo const& mi, ColumnType tag) {
	switch (tag) {
		case ColumnType::Name: return mi.Name.c_str();
		case ColumnType::Path: return mi.FullPath.c_str();
		case ColumnType::ApiSetHost: return mi.ApiSetHost.c_str();
		case ColumnType::FileSize:
			if (!mi.IsApiSet && mi.PE.IsLoaded()) {
				WCHAR text[64];
				::StrFormatByteSize(mi.PE.GetFileSize(), text, _countof(text));
				return text;
			}
			break;
		case ColumnType::FileTime:
			return mi.FullPath.empty() ? L"" : (PCWSTR)mi.GetFileTime();
		case ColumnType::LinkTime: return mi.GetLinkTimeText();
		case ColumnType::ImageBase: return mi.GetImageBase() == 0 ? L"" : std::format(L"0x{:X}", mi.GetImageBase()).c_str();
		case ColumnType::Arch: return MachineTypeToString(mi.GetArch());
		case ColumnType::Subsystem: return SubsystemToString(mi.GetSubsystem());
		case ColumnType::FileVersion: return VersionDetails::VersionText(mi.GetVersion().FileVersion).c_str();
		case ColumnType::ProductVersion: return VersionDetails::VersionText(mi.GetVersion().ProductVersion).c_str();
		case ColumnType::Company: return mi.GetVersion().Company.c_str();
		case ColumnType::Description: return mi.GetVersion().Description.c_str();
		case ColumnType::Signer:
			return mi.FullPath.empty() || mi.IsApiSet ? L"" : mi.GetSignature().Text().c_str();
		case ColumnType::Security: return mi.GetSecurityWarnings().c_str();
		case ColumnType::LoadAddress: return mi.LoadAddress ? std::format(L"0x{:X}", mi.LoadAddress).c_str() : L"";
	}
	return CString();
}

CString CView::GetColumnText(HWND h, int row, int col) const {
	auto tag = GetColumnManager(h)->GetColumnTag<ColumnType>(col);
	if (h == m_ModuleList) {
		if (row >= (int)m_ModuleRows.size())
			return CString();
		return ModuleColumnText(*m_Modules[m_ModuleRows[row]], tag);
	}
	else if (h == m_LogList) {
		if (row >= (int)m_Log.size())
			return CString();
		auto& ev = m_Log[row];
		switch (tag) {
			case ColumnType::LogTime: return LogTime(ev.Time).c_str();
			case ColumnType::LogEvent: return ev.Name();
			case ColumnType::LogThread: return ev.ThreadId ? std::to_wstring(ev.ThreadId).c_str() : L"";
			case ColumnType::LogDetails: return ev.Details().c_str();
			case ColumnType::LogProcess: return ev.ProcessId ? std::to_wstring(ev.ProcessId).c_str() : L"";
		}
		return CString();
	}
	else if (h == m_ExportsList) {
		if (row >= (int)m_ExportRows.size())
			return CString();
		auto& exp = ExportsOf(*SelectedNode())[m_ExportRows[row]];
		switch (tag) {
			case ColumnType::Name: return exp.FuncName.c_str();
			case ColumnType::ForwardedName: return exp.ForwarderName.c_str();
			case ColumnType::Ordinal: return std::to_wstring(exp.Ordinal).c_str();
			case ColumnType::RVA: return std::format(L"0x{:X}", exp.FuncRVA).c_str();
			case ColumnType::NameRVA: return std::format(L"0x{:X}", exp.NameRVA).c_str();
			case ColumnType::UndecoratedName: return exp.FuncName.empty() ? L"" : (PCWSTR)UndecorateName(exp.FuncName.c_str());
		}
	}
	else {
		if (row >= (int)m_ImportRows.size())
			return CString();
		auto const& mod = m_TreeItems.at(m_Tree.GetSelectedItem());
		auto const& func = mod->Imports[m_ImportRows[row]];
		switch (tag) {
			case ColumnType::Name: return func.FuncName.c_str();
			case ColumnType::Hint:
				// a forwarded function comes from an export's forwarder string, which has no hint
				return func.Ordinal || mod->Forwarded ? L"" : std::to_wstring(func.Hint).c_str();
			case ColumnType::Ordinal:
				if (auto ordinal = func.Ordinal)
					return std::to_wstring(*ordinal).c_str();
				break;
			case ColumnType::UndecoratedName: return func.FuncName.empty() ? L"" : (PCWSTR)UndecorateName(func.FuncName.c_str());
			case ColumnType::ApiSetHost: return mod->ApiSetHost.c_str();
		}
	}

	return CString();
}

CString CView::UndecorateName(PCSTR name) {
	CHAR result[2048];
	std::lock_guard lock(DbgHelpMutex());
	return 0 == ::UnDecorateSymbolName(name, result, _countof(result), 0) ? "" : result;
}

int CView::GetRowImage(HWND h, int row, int col) const {
	if (h == m_LogList)
		return -1;
	if (h == m_ModuleList) {
		if (row >= (int)m_ModuleRows.size())
			return -1;
		return m_Modules[m_ModuleRows[row]]->Icon;
	}
	else if (h == m_ExportsList) {
		if (row >= (int)m_ExportRows.size())
			return -1;
		auto& exp = ExportsOf(*SelectedNode())[m_ExportRows[row]];
		int image = exp.ForwarderName.empty() ? 1 : 0;
		if (m_UsedOrdinals.contains(exp.Ordinal) || (!exp.FuncName.empty() && m_UsedNames.contains(exp.FuncName)))
			image += 2;
		return image;
	}
	else {
		auto node = SelectedNode();
		if (!node || row >= (int)m_ImportRows.size())
			return -1;
		auto resolved = IsImportResolved(*node, node->Imports[m_ImportRows[row]]);
		return resolved && !*resolved ? 1 : 0;
	}
}

void CView::OnTreeSelChanged(HWND tree, HTREEITEM hOld, HTREEITEM hNew) {
	ATLASSERT(m_Tree.GetSelectedItem() == hNew);
	UpdateUsedExports();
	UpdateNodeRows();
	auto node = SelectedNode();
	ShowDetails(node ? node->Module : nullptr);
	if (m_TreeItems.contains(hNew)) {
		Sort(m_ExportsList);
		Sort(m_ImportsList);
	}
}

ModuleTreeInfo const* CView::SelectedNode() const {
	auto it = m_TreeItems.find(m_Tree.GetSelectedItem());
	return it == m_TreeItems.end() ? nullptr : it->second.get();
}

std::vector<PEExportFunction>& CView::ExportsOf(ModuleTreeInfo const& node) {
	// an API set exports nothing itself: its host's exports are the ones its importers get
	static std::vector<PEExportFunction> none;
	if (node.Target)
		return node.Target->Exports;
	return node.Module ? node.Module->Exports : none;
}

void CView::UpdateUsedExports() {
	m_UsedNames.clear();
	m_UsedOrdinals.clear();
	auto node = SelectedNode();
	if (!node)
		return;
	for (auto& func : node->Imports) {
		if (auto ordinal = func.Ordinal)
			m_UsedOrdinals.insert(*ordinal);
		else
			m_UsedNames.insert(func.FuncName);
	}
}

std::optional<bool> CView::IsImportResolved(ModuleTreeInfo const& node, PEImportFunction const& func) const {
	if (!node.Target)
		return std::nullopt;
	if (auto ordinal = func.Ordinal)
		return node.Target->ExportOrdinals.contains(*ordinal);
	return node.Target->ExportNames.contains(func.FuncName);
}

bool CView::OnTreeRightClick(HWND tree, HTREEITEM hItem, POINT const& pt) {
	m_Tree.SelectItem(hItem);
	m_Tree.SetFocus();

	CMenu menu;
	menu.CreatePopupMenu();
	menu.AppendMenu(MF_STRING, ID_TREE_LOCATEMODULE, L"&Locate in Module List");
	if (OriginalNode(hItem))
		menu.AppendMenu(MF_STRING, ID_TREE_GOTOORIGINAL, L"&Go to Original");
	menu.AppendMenu(MF_STRING, ID_TREE_EXPANDALL, L"&Expand All");
	menu.AppendMenu(MF_STRING, ID_TREE_COLLAPSEALL, L"Collapse &All");
	menu.AppendMenu(MF_SEPARATOR);
	AppendFileCommands(menu);
	menu.AppendMenu(MF_SEPARATOR);
	menu.AppendMenu(MF_STRING, ID_EDIT_COPY, L"&Copy");
	Frame()->InitMenu(menu);
	menu.TrackPopupMenu(TPM_RIGHTBUTTON | TPM_LEFTALIGN, pt.x, pt.y, m_hWnd);

	return true;
}

bool CView::OnRightClickList(HWND list, int row, int col, POINT const& pt) const {
	CListViewCtrl lv(list);
	if (row < 0)
		return false;

	if (!(lv.GetItemState(row, LVIS_SELECTED) & LVIS_SELECTED))
		lv.SelectItem(row);
	lv.SetFocus();

	CMenu menu;
	menu.CreatePopupMenu();
	if (list == m_ModuleList) {
		menu.AppendMenu(MF_STRING, ID_MODULE_LOCATEINTREE, L"Locate in &Tree\tDouble-click");
		menu.AppendMenu(MF_SEPARATOR);
		AppendFileCommands(menu);
		menu.AppendMenu(MF_SEPARATOR);
	}
	menu.AppendMenu(MF_STRING, ID_EDIT_COPY, L"&Copy");
	Frame()->InitMenu(menu);
	menu.TrackPopupMenu(TPM_RIGHTBUTTON | TPM_LEFTALIGN, pt.x, pt.y, m_hWnd);

	return true;
}

void CView::OnStateChanged(HWND list, int from, int to, UINT oldState, UINT newState) {
	// the module list's row that becomes selected (a single row: a range is a multiple selection's)
	if (list == m_ModuleList && from == to && from >= 0 && from < (int)m_ModuleRows.size() &&
		(newState & LVIS_SELECTED) && !(oldState & LVIS_SELECTED))
		ShowDetails(m_Modules[m_ModuleRows[from]].get());
}

bool CView::OnDoubleClickList(HWND list, int row, int /*col*/, POINT const& /*pt*/) {
	if (list != m_ModuleList || row < 0)
		return false;
	if (!LocateInTree(row))
		::MessageBeep((UINT)-1);
	return true;
}

LRESULT CView::OnLocateInTree(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	int row = m_ModuleList.GetSelectedIndex();
	if (row < 0 || !LocateInTree(row))
		::MessageBeep((UINT)-1);
	return 0;
}

bool CView::LocateInTree(int row) {
	if (row >= (int)m_ModuleRows.size())
		return false;
	auto hItem = m_Modules[m_ModuleRows[row]]->TreeItem;
	if (!hItem)
		return false;
	m_Tree.SelectItem(hItem);
	m_Tree.EnsureVisible(hItem);
	m_Tree.SetFocus();
	return true;
}

void CView::SetAppFont(LOGFONT const& lf, UINT dpi) {
	auto font = lf;
	if (font.lfFaceName[0] == 0) {
		// no font set (first run or "Reset Font"): the system UI font tree and list views default to
		::SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof(font), &font, 0, dpi);
	}
	else {
		font.lfHeight = DpiHelper::Scale(font.lfHeight, dpi);
		font.lfWidth = DpiHelper::Scale(font.lfWidth, dpi);
	}
	// the views still have the current font until they take the new one (WM_UPDATE_FONT, WM_UPDATE_DPI)
	if (s_OldFont)
		s_OldFont.DeleteObject();
	if (s_Font)
		s_OldFont.Attach(s_Font.Detach());
	s_Font.CreateFontIndirect(&font);
}

void CView::ApplyFont() {
	if (!s_Font)
		return;

	m_Tree.SetFont(s_Font);
	m_ModuleList.SetFont(s_Font);
	m_ImportsList.SetFont(s_Font);
	m_ExportsList.SetFont(s_Font);
	m_DetailsList.SetFont(s_Font);
	m_LogList.SetFont(s_Font);
}

LRESULT CView::OnUpdateFont(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	ApplyFont();
	return 0;
}

LRESULT CView::OnLocateModule(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto it = m_TreeItems.find(m_Tree.GetSelectedItem());
	auto mi = it == m_TreeItems.end() ? nullptr : it->second->Module;

	auto pos = mi ? std::ranges::find_if(m_Modules, [mi](auto& m) { return m.get() == mi; }) : m_Modules.end();
	if (pos == m_Modules.end()) {
		::MessageBeep((UINT)-1);
		return 0;
	}
	size_t index = pos - m_Modules.begin();
	auto row = std::ranges::find(m_ModuleRows, index);
	if (row == m_ModuleRows.end()) {
		// filtered out: the find box is cleared to show it
		Frame()->ClearFind();
		row = std::ranges::find(m_ModuleRows, index);
		if (row == m_ModuleRows.end())
			return 0;
	}

	m_ModuleList.SelectItem(static_cast<int>(row - m_ModuleRows.begin()));
	m_ModuleList.SetFocus();

	return 0;
}

HTREEITEM CView::OriginalNode(HTREEITEM hItem) const {
	auto it = m_TreeItems.find(hItem);
	auto module = it == m_TreeItems.end() ? nullptr : it->second->Module;
	// only worth going to if there's something there this node doesn't show: the module's own imports
	// (a node's forwarded modules are its own, as they depend on what it imports)
	return module && module->HasDependencies && module->TreeItem != hItem ? module->TreeItem : nullptr;
}

LRESULT CView::OnGoToOriginal(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto hOriginal = OriginalNode(m_Tree.GetSelectedItem());
	if (!hOriginal) {
		::MessageBeep((UINT)-1);
		return 0;
	}
	m_Tree.SelectItem(hOriginal);
	m_Tree.EnsureVisible(hOriginal);
	m_Tree.SetFocus();
	return 0;
}

CView::Summary const& CView::GetSummary() const {
	return m_Summary;
}

bool CView::CanGoToOriginal() const {
	return OriginalNode(m_Tree.GetSelectedItem()) != nullptr;
}

bool CView::CanLocateModule() const {
	auto node = SelectedNode();
	return node && node->Module;
}

bool CView::HasProblems() const {
	// IsProblemNode's two kinds: modules with the missing icon, and nodes with missing imports
	return m_Summary.Missing > 0 || m_Summary.UnresolvedFunctions > 0;
}

void CView::BuildSummary() {
	m_Summary.Modules = m_Summary.ApiSets = m_Summary.Missing = m_Summary.UnresolvedFunctions = 0;
	for (auto& m : m_Modules) {
		if (m->IsApiSet)
			m_Summary.ApiSets++;
		else
			m_Summary.Modules++;
		if (m->Icon == IconMissing)
			m_Summary.Missing++;
	}
	for (auto& [hItem, node] : m_TreeItems)
		m_Summary.UnresolvedFunctions += node->MissingImports;
}

bool CView::IsProblemNode(HTREEITEM hItem) const {
	auto it = m_TreeItems.find(hItem);
	if (it == m_TreeItems.end())
		return false;
	auto& node = *it->second;
	return node.MissingImports > 0 || (node.Module && node.Module->Icon == IconMissing);
}

HTREEITEM CView::NextItem(HTREEITEM hItem) const {
	if (auto hChild = m_Tree.GetChildItem(hItem))
		return hChild;
	for (; hItem; hItem = m_Tree.GetParentItem(hItem))
		if (auto hNext = m_Tree.GetNextSiblingItem(hItem))
			return hNext;
	return nullptr;
}

HTREEITEM CView::PreviousItem(HTREEITEM hItem) const {
	auto hPrev = m_Tree.GetPrevSiblingItem(hItem);
	if (!hPrev)
		return m_Tree.GetParentItem(hItem);
	// the previous sibling's last descendant
	for (auto hChild = m_Tree.GetChildItem(hPrev); hChild; hChild = m_Tree.GetChildItem(hPrev)) {
		hPrev = hChild;
		while (auto hNext = m_Tree.GetNextSiblingItem(hPrev))
			hPrev = hNext;
	}
	return hPrev;
}

HTREEITEM CView::LastItem() const {
	// the last sibling at each level down
	auto hItem = m_Tree.GetRootItem();
	while (hItem) {
		while (auto hNext = m_Tree.GetNextSiblingItem(hItem))
			hItem = hNext;
		auto hChild = m_Tree.GetChildItem(hItem);
		if (!hChild)
			break;
		hItem = hChild;
	}
	return hItem;
}

LRESULT CView::OnGoToProblem(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (!SelectNextNode([this](HTREEITEM hItem) { return IsProblemNode(hItem); }, wID == ID_MODULE_NEXTPROBLEM, true))
		::MessageBeep((UINT)-1);
	return 0;
}

bool CView::SelectNextNode(std::function<bool(HTREEITEM)> const& match, bool next, bool focus) {
	auto hStart = m_Tree.GetSelectedItem();
	if (!hStart)
		hStart = m_Tree.GetRootItem();
	// round the tree once, from the selected node
	auto hItem = hStart;
	for (size_t i = 0; hItem && i <= m_TreeItems.size(); i++) {
		hItem = next ? NextItem(hItem) : PreviousItem(hItem);
		if (!hItem)
			hItem = next ? m_Tree.GetRootItem() : LastItem();
		// the selected node is the last one tried: it may be the only match
		if (match(hItem)) {
			m_Tree.SelectItem(hItem);
			m_Tree.EnsureVisible(hItem);
			if (focus)
				m_Tree.SetFocus();
			return true;
		}
		if (hItem == hStart)
			break;
	}
	return false;
}

LRESULT CView::OnCollapseAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto hRoot = m_Tree.GetRootItem();
	if (!hRoot)
		return 0;
	// a node hidden by collapsing its parent stays expanded, and shows so when the parent is expanded again:
	// every expanded node goes, the deepest first, but the root, whose imports stay in view
	std::vector<HTREEITEM> expanded;
	for (auto hItem = NextItem(hRoot); hItem; hItem = NextItem(hItem))
		if (m_Tree.GetItemState(hItem, TVIS_EXPANDED) & TVIS_EXPANDED)
			expanded.push_back(hItem);
	m_Tree.SetRedraw(FALSE);
	{
		QuietTreeEvents quiet(m_Tree);
		for (auto it = expanded.rbegin(); it != expanded.rend(); ++it)
			m_Tree.Expand(*it, TVE_COLLAPSE);
		m_Tree.Expand(hRoot, TVE_EXPAND);
	}
	m_Tree.SetRedraw(TRUE);
	// the selection moves to the collapsed node that held it
	m_Tree.EnsureVisible(m_Tree.GetSelectedItem());
	return 0;
}

LRESULT CView::OnExpandAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto hRoot = m_Tree.GetRootItem();
	if (!hRoot)
		return 0;
	CWaitCursor wait;
	m_Tree.SetRedraw(FALSE);
	{
		QuietTreeEvents quiet(m_Tree);
		// NextItem walks the collapsed nodes' children too, so every node with children opens
		for (auto hItem = hRoot; hItem; hItem = NextItem(hItem))
			if (m_Tree.GetChildItem(hItem))
				m_Tree.Expand(hItem, TVE_EXPAND);
	}
	m_Tree.SetRedraw(TRUE);
	if (auto hSelected = m_Tree.GetSelectedItem())
		m_Tree.EnsureVisible(hSelected);
	return 0;
}

LRESULT CView::OnOpenInNewTab(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (CanOpenModuleFile())
		Frame()->OpenFile(CurrentModule()->FullPath.c_str());
	return 0;
}

void CView::ShowDetails(ModuleInfo const* mi) {
	if (mi == m_DetailsModule && (mi || m_DetailsList.GetItemCount() == 0))
		return;
	m_DetailsModule = mi;
	CWaitCursor wait;	// the signature can take a moment to check
	m_DetailsList.SetRedraw(FALSE);
	m_DetailsList.DeleteAllItems();
	if (mi) {
		int row = 0;
		for (auto& item : ModuleDetails(*mi)) {
			LVITEM lvi{ LVIF_TEXT | LVIF_GROUPID };
			lvi.iItem = row++;
			lvi.pszText = const_cast<PWSTR>(item.Name.c_str());
			lvi.iGroupId = (int)item.Group;
			int index = m_DetailsList.InsertItem(&lvi);
			m_DetailsList.SetItemText(index, 1, item.Value.c_str());
		}
		// the names as wide as the widest (or the header); the values as wide as theirs
		m_DetailsList.SetColumnWidth(0, LVSCW_AUTOSIZE);
		int width = m_DetailsList.GetColumnWidth(0);
		m_DetailsList.SetColumnWidth(0, (std::max)(width + DpiHelper::Scale(12, m_hWnd), DpiHelper::Scale(100, m_hWnd)));
		m_DetailsList.SetColumnWidth(1, LVSCW_AUTOSIZE);
		m_DetailsList.SetColumnWidth(1, (std::max)(m_DetailsList.GetColumnWidth(1) + DpiHelper::Scale(12, m_hWnd), DpiHelper::Scale(100, m_hWnd)));
	}
	m_DetailsList.SetRedraw(TRUE);
}

LRESULT CView::OnDetailsCustomDraw(int /*idCtrl*/, LPNMHDR pnmh, BOOL& bHandled) {
	auto cd = reinterpret_cast<NMLVCUSTOMDRAW*>(pnmh);
	if (!WTLHelper::IsDarkMode() || cd->dwItemType != LVCDI_GROUP || cd->nmcd.dwDrawStage != CDDS_PREPAINT ||
		cd->nmcd.dwItemSpec >= (DWORD_PTR)DetailGroup::Count) {
		bHandled = FALSE;
		return CDRF_DODEFAULT;
	}
	// as the light header: the name in an accent color, then a line to the right edge
	CDCHandle dc(cd->nmcd.hdc);
	CRect rc(cd->rcText);
	dc.FillSolidRect(&rc, m_DetailsList.GetBkColor());
	auto name = DetailGroupName(DetailGroup(cd->nmcd.dwItemSpec));
	auto oldFont = dc.SelectFont(m_DetailsList.GetFont());
	dc.SetBkMode(TRANSPARENT);
	dc.SetTextColor(RGB(0x60, 0xB0, 0xF0));
	CRect rcName(rc);
	rcName.left += DpiHelper::Scale(10, m_hWnd);
	dc.DrawText(name, -1, &rcName, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_CALCRECT);
	rcName.top = rc.top;
	rcName.bottom = rc.bottom;
	dc.DrawText(name, -1, &rcName, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
	dc.SelectFont(oldFont);
	int y = (rc.top + rc.bottom) / 2;
	CRect line(rcName.right + DpiHelper::Scale(6, m_hWnd), y, rc.right - DpiHelper::Scale(6, m_hWnd), y + 1);
	if (line.right > line.left)
		dc.FillSolidRect(&line, RGB(0x50, 0x50, 0x50));
	return CDRF_SKIPDEFAULT;
}

void CView::MarkRepeatedNodes() {
	for (auto& [hItem, node] : m_TreeItems) {
		bool repeated = OriginalNode(hItem) != nullptr;
		int overlay = node->Forwarded ? (repeated ? OverlayForwardedRepeated : OverlayForwarded) : (repeated ? OverlayRepeated : 0);
		if (node->Dynamic && !overlay)
			overlay = OverlayDynamic;
		if (overlay)
			m_Tree.SetItemState(hItem, INDEXTOOVERLAYMASK(overlay), TVIS_OVERLAYMASK);
	}
}

void CView::CopySelected() const {
	auto focus = ::GetFocus();
	CString text;

	if (focus == m_Tree.m_hWnd) {
		if (auto hItem = m_Tree.GetSelectedItem())
			m_Tree.GetItemText(hItem, text);
	}
	else if (focus == m_ModuleList.m_hWnd)
		text = ListViewHelper::GetSelectedRowsAsString(m_ModuleList);
	else if (focus == m_ImportsList.m_hWnd)
		text = ListViewHelper::GetSelectedRowsAsString(m_ImportsList);
	else if (focus == m_ExportsList.m_hWnd)
		text = ListViewHelper::GetSelectedRowsAsString(m_ExportsList);
	else if (focus == m_DetailsList.m_hWnd)
		text = ListViewHelper::GetSelectedRowsAsString(m_DetailsList);
	else if (focus == m_LogList.m_hWnd)
		text = ListViewHelper::GetSelectedRowsAsString(m_LogList);

	if (!text.IsEmpty())
		ClipboardHelper::CopyText(m_hWnd, text);
}

LRESULT CView::OnEditCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	CopySelected();
	return 0;
}

void CView::DoSort(SortInfo const* si) {
	auto asc = si->SortAscending;
	auto tag = GetColumnManager(si->hWnd)->GetColumnTag<ColumnType>(si->SortColumn);

	if (si->hWnd == m_ModuleList) {
		auto compare = [&](auto& m1, auto& m2) {
			switch (tag) {
				case ColumnType::Name: return SortHelper::Sort(m1->Name, m2->Name, asc);
				case ColumnType::Path: return SortHelper::Sort(m1->FullPath, m2->FullPath, asc);
				case ColumnType::ApiSetHost: return SortHelper::Sort(m1->ApiSetHost, m2->ApiSetHost, asc);
				case ColumnType::FileTime: return SortHelper::Sort(m1->GetFileTimeValue(), m2->GetFileTimeValue(), asc);
				case ColumnType::LinkTime: return SortHelper::Sort(m1->GetLinkTime(), m2->GetLinkTime(), asc);
				case ColumnType::FileSize: return SortHelper::Sort(m1->PE.GetFileSize(), m2->PE.GetFileSize(), asc);
				case ColumnType::ImageBase: return SortHelper::Sort(m1->GetImageBase(), m2->GetImageBase(), asc);
				case ColumnType::Arch: return SortHelper::Sort(m1->GetArch(), m2->GetArch(), asc);
				case ColumnType::Subsystem: return SortHelper::Sort(m1->GetSubsystem(), m2->GetSubsystem(), asc);
				case ColumnType::FileVersion: return SortHelper::Sort(m1->GetVersion().FileVersion, m2->GetVersion().FileVersion, asc);
				case ColumnType::ProductVersion: return SortHelper::Sort(m1->GetVersion().ProductVersion, m2->GetVersion().ProductVersion, asc);
				case ColumnType::Company: return SortHelper::Sort(m1->GetVersion().Company, m2->GetVersion().Company, asc);
				case ColumnType::Description: return SortHelper::Sort(m1->GetVersion().Description, m2->GetVersion().Description, asc);
				case ColumnType::Signer:
					return SortHelper::Sort(ModuleColumnText(*m1, tag), ModuleColumnText(*m2, tag), asc);
				case ColumnType::Security: return SortHelper::Sort(m1->GetSecurityWarnings(), m2->GetSecurityWarnings(), asc);
				case ColumnType::LoadAddress: return SortHelper::Sort(m1->LoadAddress, m2->LoadAddress, asc);
			}
			return false;
		};
		std::ranges::sort(m_Modules, compare);
		UpdateModuleRows();
	}
	else if (si->hWnd == m_ImportsList) {
		auto const& mod = m_TreeItems.at(m_Tree.GetSelectedItem());

		// imports by name have no ordinal, imports by ordinal have no hint: sort the missing value first
		auto ordinal = [&](auto& f) { return f.Ordinal ? (int)*f.Ordinal : -1; };
		auto hint = [&](auto& f) { return f.Ordinal || mod->Forwarded ? -1 : (int)f.Hint; };

		auto compare = [&](auto& f1, auto& f2) {
			switch (tag) {
				case ColumnType::Name: return SortHelper::Sort(f1.FuncName, f2.FuncName, asc);
				case ColumnType::Hint: return SortHelper::Sort(hint(f1), hint(f2), asc);
				case ColumnType::Ordinal: return SortHelper::Sort(ordinal(f1), ordinal(f2), asc);
				case ColumnType::UndecoratedName: return SortHelper::Sort(UndecorateName(f1.FuncName.c_str()), UndecorateName(f2.FuncName.c_str()), asc);
			}
			return false;
		};
		std::ranges::sort(mod->Imports, compare);
		UpdateNodeRows();
	}
	else {
		auto const& mod = m_TreeItems.at(m_Tree.GetSelectedItem());

		auto compare = [&](auto& f1, auto& f2) {
			switch (tag) {
				case ColumnType::Name: return SortHelper::Sort(f1.FuncName, f2.FuncName, asc);
				case ColumnType::ForwardedName: return SortHelper::Sort(f1.ForwarderName, f2.ForwarderName, asc);
				case ColumnType::Ordinal: return SortHelper::Sort(f1.Ordinal, f2.Ordinal, asc);
				case ColumnType::RVA: return SortHelper::Sort(f1.FuncRVA, f2.FuncRVA, asc);
				case ColumnType::NameRVA: return SortHelper::Sort(f1.NameRVA, f2.NameRVA, asc);
				case ColumnType::UndecoratedName: return SortHelper::Sort(UndecorateName(f1.FuncName.c_str()), UndecorateName(f2.FuncName.c_str()), asc);
			}
			return false;
		};
		std::ranges::sort(ExportsOf(*mod), compare);
		UpdateNodeRows();
	}
}

std::pair<HTREEITEM, ModuleInfo*> CView::ParsePE(PCWSTR name, HTREEITEM hParent, int icon, ModuleInfo const* importer) {
	auto apiSet = _wcsnicmp(name, L"api-ms-", 7) == 0 || _wcsnicmp(name, L"ext-ms-", 7) == 0;
	auto fullpath = !apiSet && wcschr(name, L'\\') != nullptr;

	std::wstring path;
	bool mismatch = false;
	std::wstring searchNote;
	if (fullpath)
		path = name;
	else if (!apiSet) {
		// the search depends on the importer: a DLL may have a manifest of its own, and dependent load flags
		WORD loadFlags = 0;
		if (importer && importer->PE.IsLoaded())
			if (auto& config = importer->PE.GetLoadConfig())
				loadFlags = config->DependentLoadFlags;
		if (auto result = m_Resolver->Resolve(name, importer ? importer->FullPath : std::wstring(), loadFlags)) {
			path = std::move(result->Path);
			mismatch = result->MachineMismatch;
			// .local: the folder searched first (the program's own, for a .local file)
			searchNote = result->DotLocal ? L"Redirected by .local, to " + m_Resolver->DotLocalDirectory() :
				result->SideBySide ? L"Redirected by a manifest (side-by-side)" : L"";
		}
		// a search the importer's load configuration limited: found or not, the standard search order didn't apply
		if (ModuleResolver::IsSearchRestricted(loadFlags)) {
			if (searchNote.empty())
				searchNote = std::format(L"Searched for only where {}'s dependent load flags (0x{:X}) allow", importer->Name, loadFlags);
		}
	}

	// one ModuleInfo per file; modules that aren't files (API sets, missing modules) go by name
	auto key = path.empty() ? std::wstring(name) : path;
	auto it = m_ModulesMap.find(key);
	auto newModule = it == m_ModulesMap.end();
	ModuleInfo* m;
	if (newModule) {
		auto mi = std::make_unique<ModuleInfo>();
		m = mi.get();
		m->Name = fullpath ? wcsrchr(name, L'\\') + 1 : name;
		m->FullPath = path;
		m->IsApiSet = apiSet;
		m->MachineMismatch = mismatch;
		m->SearchNote = std::move(searchNote);
		if (apiSet)
			m->ApiSetHost = ApiSetHostText(name);
		if (icon < 0) {
			auto ext = wcsrchr(name, L'.');
			if (apiSet)
				// not in the schema, so the loader can't resolve it
				icon = IsApiSetSchemaSupported() && !ResolveApiSetHost(name) ? 2 : 1;
			else if (path.empty() || mismatch)
				icon = 2;
			else
				icon = ext && _wcsicmp(ext, L".sys") == 0 ? 3 : 0;
		}
		m->Icon = icon;
		m_ModulesMap.insert({ std::move(key), m });
		m_Modules.push_back(std::move(mi));
	}
	else {
		m = it->second;
	}

	auto hItem = m_Tree.InsertItem(m->Name.c_str(), m->Icon, m->Icon, hParent, TVI_LAST);
	ATLASSERT(hItem);
	if (newModule)
		m->TreeItem = hItem;

	// a module's dependencies are expanded under its first node only
	if (newModule && !path.empty() && m->PE.Open(path)) {
		BuildExports(m);

		// the loader won't map an image of another architecture, so it brings in no imports
		if (!mismatch) {
			auto& imports = m->PE.GetImports();
			auto& delayImports = m->PE.GetDelayImports();
			m->HasDependencies = !imports.empty() || !delayImports.empty();
			for (auto& lib : imports)
				AddImports(hItem, m, lib.ModuleName, lib.Functions, false);
			// walked once the static tree is done, so a module loaded at startup is expanded where it loads then
			for (auto& lib : delayImports)
				m_PendingDelayImports.push_back({ hItem, m, lib.ModuleName, lib.Functions });
		}
	}
	return { hItem, m };
}

void CView::AddImports(HTREEITEM hParent, ModuleInfo* importer, std::string const& moduleName,
	std::vector<PEImportFunction> imports, bool delayLoad, int forwardDepth) {
	std::wstring name = (PCWSTR)CString(moduleName.c_str());
	auto [hItem, module] = ParsePE(name.c_str(), hParent, -1, importer);

	auto node = std::make_unique<ModuleTreeInfo>();
	node->Imports = std::move(imports);
	node->Module = module;
	node->DelayLoad = delayLoad;
	node->Forwarded = forwardDepth > 0;
	if (module->IsApiSet) {
		node->ApiSetHost = ApiSetHostText(name.c_str(), importer->Name.c_str());
		node->Target = ApiSetHostModule(name.c_str(), importer->Name.c_str());
	}
	else if (module->PE.IsLoaded() && !module->MachineMismatch) {
		// a missing module or one of another architecture already shows as an error
		node->Target = module;
	}

	if (node->Target) {
		for (auto& func : node->Imports)
			if (IsImportResolved(*node, func) == false)
				node->MissingImports++;
		if (node->MissingImports && module->Icon < FixedModuleIcons)
			m_Tree.SetItemImage(hItem, module->Icon + FixedModuleIcons, module->Icon + FixedModuleIcons);
	}
	// the loader maps a delay-loaded module on its first call, not at startup
	if (delayLoad)
		m_Tree.SetItemState(hItem, TVIS_CUT, TVIS_CUT);

	//
	// the modules that imports bound to forwarded exports bring in, with those functions as their imports.
	// The loader maps them along with the module (or on the first call, for delay-loaded imports)
	//
	std::vector<std::pair<std::string, std::vector<PEImportFunction>>> forwards;
	auto target = node->Target;
	// a chain of forwarders can't go on forever, but a cycle in broken images could
	if (target && forwardDepth < 8 && (!target->ForwardedNames.empty() || !target->ForwardedOrdinals.empty())) {
		std::wstring targetBase = target->Name.substr(0, target->Name.find_last_of(L'.'));
		for (auto& func : node->Imports) {
			std::string const* forwarder = nullptr;
			if (auto ordinal = func.Ordinal) {
				if (auto it = target->ForwardedOrdinals.find(*ordinal); it != target->ForwardedOrdinals.end())
					forwarder = &it->second;
			}
			else if (auto it = target->ForwardedNames.find(func.FuncName); it != target->ForwardedNames.end()) {
				forwarder = &it->second;
			}
			if (!forwarder)
				continue;
			// "MODULE.Function" or "MODULE.#ordinal"; the module's name may have dots of its own
			auto dot = forwarder->find_last_of('.');
			if (dot == std::string::npos || dot == 0 || dot + 1 == forwarder->size())
				continue;
			auto moduleBase = forwarder->substr(0, dot);
			if (_wcsicmp(std::wstring(CString(moduleBase.c_str())).c_str(), targetBase.c_str()) == 0)
				continue;	// forwards within the module
			auto forwardedModule = moduleBase.find('.') == std::string::npos ? moduleBase + ".dll" : moduleBase;

			PEImportFunction forwarded{};
			auto funcName = forwarder->substr(dot + 1);
			if (funcName[0] == '#') {
				forwarded.Ordinal = (WORD)strtoul(funcName.c_str() + 1, nullptr, 10);
			}
			else {
				forwarded.FuncName = std::move(funcName);
			}
			auto pos = std::ranges::find_if(forwards, [&](auto& f) { return _stricmp(f.first.c_str(), forwardedModule.c_str()) == 0; });
			if (pos == forwards.end()) {
				forwards.push_back({ forwardedModule, {} });
				pos = forwards.end() - 1;
			}
			pos->second.push_back(std::move(forwarded));
		}
	}

	m_TreeItems.insert({ hItem, std::move(node) });
	for (auto& [name, funcs] : forwards)
		AddImports(hItem, target, name, std::move(funcs), delayLoad, forwardDepth + 1);
}

ModuleInfo* CView::ApiSetHostModule(PCWSTR apiSet, PCWSTR importer) {
	auto host = IsApiSetSchemaSupported() ? ResolveApiSetHost(apiSet, importer) : std::nullopt;
	if (!host || host->empty())
		return nullptr;
	auto resolved = m_Resolver->Resolve(*host);
	if (!resolved || resolved->MachineMismatch)
		return nullptr;

	// the host is usually in the tree already (its exports are built before its own imports are walked)
	if (auto it = m_ModulesMap.find(resolved->Path); it != m_ModulesMap.end())
		return it->second->PE.IsLoaded() ? it->second : nullptr;

	auto& hidden = m_HostModules[resolved->Path];
	if (!hidden) {
		hidden = std::make_unique<ModuleInfo>();
		hidden->FullPath = resolved->Path;
		hidden->Name = *host;
		if (hidden->PE.Open(resolved->Path))
			BuildExports(hidden.get());
	}
	return hidden->PE.IsLoaded() ? hidden.get() : nullptr;
}

void CView::BuildExports(ModuleInfo* mi) const {
	mi->Exports = mi->PE.GetExports();
	for (auto& exp : mi->Exports) {
		mi->ExportOrdinals.insert(exp.Ordinal);
		if (!exp.FuncName.empty())
			mi->ExportNames.insert(exp.FuncName);
		if (!exp.ForwarderName.empty()) {
			mi->ForwardedOrdinals.insert({ exp.Ordinal, exp.ForwarderName });
			if (!exp.FuncName.empty())
				mi->ForwardedNames.insert({ exp.FuncName, exp.ForwarderName });
		}
	}
}

LRESULT CView::OnCreate(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	m_hWndClient = m_MainSplitter.Create(m_hWnd, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);
	m_VSplitter.Create(m_MainSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);
	m_HSplitter.Create(m_VSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);

	// the profile log, under the module list and the details; hidden until there's a log
	m_LogSplitter.Create(m_MainSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);
	m_BottomSplitter.Create(m_LogSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN);
	m_LogList.Create(m_LogSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
		LVS_OWNERDATA | LVS_REPORT | LVS_NOSORTHEADER | LVS_SHOWSELALWAYS, 0, IDC_LOG);
	m_LogList.SetExtendedListViewStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_FULLROWSELECT);
	m_LogSplitter.SetSplitterPanes(m_BottomSplitter, m_LogList);
	m_LogSplitter.SetSplitterPosPct(60);
	m_LogSplitter.SetSinglePaneMode(SPLIT_PANE_TOP);
	m_ModuleList.Create(m_BottomSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
		LVS_OWNERDATA | LVS_REPORT | LVS_SHAREIMAGELISTS);
	m_ModuleList.SetExtendedListViewStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_FULLROWSELECT);

	m_Tree.Create(m_VSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS);
	m_Tree.SetExtendedStyle(TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);

	// the selected module's details, beside the module list
	m_DetailsList.Create(m_BottomSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
		LVS_REPORT | LVS_NOSORTHEADER | LVS_SHOWSELALWAYS, 0, IDC_DETAILS);
	m_DetailsList.SetExtendedListViewStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_FULLROWSELECT);
	m_DetailsList.InsertColumn(0, L"Item", LVCFMT_LEFT, DpiHelper::Scale(150, m_hWnd));
	m_DetailsList.InsertColumn(1, L"Value", LVCFMT_LEFT, DpiHelper::Scale(300, m_hWnd));
	m_DetailsList.EnableGroupView(TRUE);
	for (int i = 0; i < (int)DetailGroup::Count; i++) {
		LVGROUP group{ sizeof(group), LVGF_HEADER | LVGF_GROUPID };
		group.pszHeader = const_cast<PWSTR>(DetailGroupName(DetailGroup(i)));
		group.iGroupId = i;
		m_DetailsList.InsertGroup(-1, &group);
	}
	m_BottomSplitter.SetSplitterPanes(m_ModuleList, m_DetailsList);
	m_BottomSplitter.SetSplitterPosPct(65);

	m_MainSplitter.SetSplitterPanes(m_VSplitter, m_LogSplitter);
	m_MainSplitter.SetSplitterPosPct(65);
	m_VSplitter.SetSplitterPanes(m_Tree, m_HSplitter);
	m_VSplitter.SetSplitterPosPct(30);
	m_HSplitter.SetSplitterPosPct(50);

	m_ImportsList.Create(m_HSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
		LVS_OWNERDATA | LVS_REPORT | LVS_SHAREIMAGELISTS);
	m_ImportsList.SetExtendedListViewStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_FULLROWSELECT);
	m_ExportsList.Create(m_HSplitter, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS |
		LVS_OWNERDATA | LVS_REPORT | LVS_SHAREIMAGELISTS);
	m_ExportsList.SetExtendedListViewStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP | LVS_EX_FULLROWSELECT);
	m_HSplitter.SetSplitterPanes(m_ImportsList, m_ExportsList);

	CreateImageLists();

	auto cm = GetColumnManager(m_ModuleList);
	for (auto& column : s_ModuleColumns)
		cm->AddColumn(column.Name, column.Format, column.Width, column.Tag);

	cm = GetColumnManager(m_ImportsList);
	cm->AddColumn(L"Name", LVCFMT_LEFT, 250, ColumnType::Name);
	cm->AddColumn(L"Ordinal", LVCFMT_RIGHT, 70, ColumnType::Ordinal);
	cm->AddColumn(L"Hint", LVCFMT_RIGHT, 70, ColumnType::Hint);
	cm->AddColumn(L"Undecorated Name", LVCFMT_LEFT, 250, ColumnType::UndecoratedName);
	cm->AddColumn(L"Implementation DLL", LVCFMT_LEFT, 150, ColumnType::ApiSetHost);

	cm = GetColumnManager(m_ExportsList);
	cm->AddColumn(L"Name", LVCFMT_LEFT, 250, ColumnType::Name);
	cm->AddColumn(L"Forwarder Name", LVCFMT_LEFT, 250, ColumnType::ForwardedName);
	cm->AddColumn(L"Ordinal", LVCFMT_RIGHT, 70, ColumnType::Ordinal);
	cm->AddColumn(L"Function RVA", LVCFMT_RIGHT, 100, ColumnType::RVA);
	cm->AddColumn(L"Name RVA", LVCFMT_RIGHT, 100, ColumnType::NameRVA);
	cm->AddColumn(L"Undecorated Name", LVCFMT_LEFT, 250, ColumnType::UndecoratedName);

	cm = GetColumnManager(m_LogList);
	cm->AddColumn(L"Time", LVCFMT_RIGHT, 70, ColumnType::LogTime);
	cm->AddColumn(L"Event", LVCFMT_LEFT, 160, ColumnType::LogEvent);
	cm->AddColumn(L"Thread", LVCFMT_RIGHT, 70, ColumnType::LogThread);
	cm->AddColumn(L"Details", LVCFMT_LEFT, 800, ColumnType::LogDetails);
	cm->AddColumn(L"Process", LVCFMT_RIGHT, 70, ColumnType::LogProcess);	// last, as saved layouts keep their columns' places

	ApplyLayout();
	ApplyFont();

	return 0;
}

LRESULT CView::OnDestroy(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	// a closed tab's layout is the one the next view gets (when the app closes, the active view's is saved first)
	if (!s_LayoutSaved)
		SaveLayout();
	m_Profiler.reset();	// ends the program, if it's still running
	// before the tree's own WM_DESTROY deletes them, announcing each one
	if (m_Tree) {
		QuietTreeEvents quiet(m_Tree);
		m_Tree.DeleteAllItems();
	}

	// the controls share the lists (LVS_SHAREIMAGELISTS; a tree view never destroys its list)
	for (auto images : { &m_ModuleImages, &m_ExportImages, &m_ImportImages })
		if (*images)
			images->Destroy();
	bHandled = FALSE;
	return 0;
}

LRESULT CView::OnUpdateDpi(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	// after the controls' own WM_DPICHANGED_AFTERPARENT (the frame posts the change), so nothing undoes these
	CreateImageLists();
	ApplyFont();
	return 0;
}

CString const& ModuleInfo::GetFileTime() const {
	if (!FullPath.empty() && m_FileTimeAsString.IsEmpty()) {
		auto hFile = ::CreateFile(FullPath.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile != INVALID_HANDLE_VALUE) {
			FILETIME dummy;
			::GetFileTime(hFile, &dummy, &dummy, (FILETIME*)&FileTime);
			WCHAR ft[96];
			DWORD flags = FDTF_SHORTDATE | FDTF_SHORTTIME | FDTF_NOAUTOREADINGORDER;
			if (::SHFormatDateTime((FILETIME*)&FileTime, &flags, ft, _countof(ft)))
				m_FileTimeAsString = ft;
			::CloseHandle(hFile);
		}
	}
	return m_FileTimeAsString;
}

ULONG64 ModuleInfo::GetFileTimeValue() const {
	GetFileTime();	// FileTime is filled in on first use
	return FileTime;
}

DWORD ModuleInfo::GetLinkTime() const {
	return PE ? PE.GetHeaders().File.TimeDateStamp : 0;
}

CString const& ModuleInfo::GetLinkTimeText() const {
	if (m_LinkTimeAsString.IsEmpty()) {
		if (auto stamp = GetLinkTime(); stamp) {
			// seconds since 1970 -> FILETIME (100ns units since 1601)
			ULONG64 ft = stamp * 10000000ULL + 116444736000000000ULL;
			WCHAR text[96];
			DWORD flags = FDTF_SHORTDATE | FDTF_SHORTTIME | FDTF_NOAUTOREADINGORDER;
			if (::SHFormatDateTime((FILETIME*)&ft, &flags, text, _countof(text)))
				m_LinkTimeAsString = text;
		}
	}
	return m_LinkTimeAsString;
}

ULONG64 ModuleInfo::GetImageBase() const {
	if (m_ImageBase == 0 && PE) {
		m_ImageBase = PE.GetHeaders().ImageBase;
	}
	return m_ImageBase;
}

WORD ModuleInfo::GetArch() const {
	if (m_Arch == 0 && PE) {
		m_Arch = PE.GetHeaders().File.Machine;
	}
	return m_Arch;
}

WORD ModuleInfo::GetSubsystem() const {
	if (!PE)
		return 0;

	if (m_Subsystem == 0) {
		m_Subsystem = PE.GetHeaders().Subsystem;
	}
	return m_Subsystem;
}


VersionDetails const& ModuleInfo::GetVersion() const {
	if (!m_Version)
		m_Version = FullPath.empty() || IsApiSet ? VersionDetails{} : ReadVersionDetails(FullPath);
	return *m_Version;
}

ImageSecurity const& ModuleInfo::GetImageSecurity() const {
	if (!m_Security)
		m_Security = IsApiSet || FullPath.empty() || !PE.IsLoaded() ? ImageSecurity{} : ReadImageSecurity(PE);
	return *m_Security;
}

std::wstring const& ModuleInfo::GetSecurityWarnings() const {
	if (!m_SecurityWarnings)
		m_SecurityWarnings = SecurityWarnings(*this);
	return *m_SecurityWarnings;
}

SignatureDetails const& ModuleInfo::GetSignature() const {
	if (!m_Signature)
		m_Signature = FullPath.empty() || IsApiSet ? SignatureDetails{} : ReadSignature(FullPath);
	return *m_Signature;
}

namespace {
	std::wstring Widen(std::string const& text) {
		return std::wstring(text.begin(), text.end());	// function and module names are ASCII
	}

	std::wstring CsvField(std::wstring_view text) {
		if (text.find_first_of(L",\"\r\n") == std::wstring_view::npos)
			return std::wstring(text);
		std::wstring field = L"\"";
		for (auto ch : text) {
			if (ch == L'"')
				field += L'"';
			field += ch;
		}
		return field + L"\"";
	}

	bool WriteUtf8File(PCWSTR path, std::wstring const& text, bool bom) {
		int size = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
		// a BOM, so Excel and Notepad take it as UTF-8 (JSON mustn't have one)
		std::string bytes = bom ? "\xEF\xBB\xBF" : "";
		auto offset = bytes.size();
		bytes.resize(offset + size);
		::WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), bytes.data() + offset, size, nullptr, nullptr);
		auto hFile = ::CreateFile(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;
		DWORD written = 0;
		bool ok = ::WriteFile(hFile, bytes.data(), (DWORD)bytes.size(), &written, nullptr) && written == bytes.size();
		auto error = ::GetLastError();
		::CloseHandle(hFile);
		::SetLastError(error);
		return ok;
	}
}

CView::ReportFormat CView::ReportFormatOf(PCWSTR path) {
	auto ext = ::PathFindExtension(path);
	if (_wcsicmp(ext, L".csv") == 0)
		return ReportFormat::Csv;
	if (_wcsicmp(ext, L".json") == 0)
		return ReportFormat::Json;
	return ReportFormat::Text;
}

bool CView::SaveReport(PCWSTR path, ReportFormat format) const {
	CWaitCursor wait;
	switch (format) {
		case ReportFormat::Csv: return WriteUtf8File(path, CsvReport(), true);
		case ReportFormat::Json: return WriteUtf8File(path, JsonReport(), false);
	}
	return WriteUtf8File(path, TextReport(), true);
}

std::wstring CView::FunctionReportText(PEImportFunction const& func) {
	if (func.FuncName.empty())
		return func.Ordinal ? std::format(L"#{}", *func.Ordinal) : L"";
	auto text = Widen(func.FuncName);
	if (auto undecorated = ::UndecorateName(func.FuncName); !undecorated.empty())
		text += L"  (" + undecorated + L")";
	return text;
}

std::wstring CView::CsvReport() const {
	std::wstring out;
	for (auto& column : s_ModuleColumns) {
		if (&column != s_ModuleColumns)
			out += L',';
		out += CsvField(column.Name);
	}
	out += L"\r\n";
	// every module, in the list's order, whatever the find box hides
	for (auto& mi : m_Modules) {
		for (auto& column : s_ModuleColumns) {
			if (&column != s_ModuleColumns)
				out += L',';
			out += CsvField((PCWSTR)ModuleColumnText(*mi, column.Tag));
		}
		out += L"\r\n";
	}
	return out;
}

std::wstring CView::NodePath(HTREEITEM hItem) const {
	std::vector<CString> names;
	for (; hItem; hItem = m_Tree.GetParentItem(hItem)) {
		CString text;
		m_Tree.GetItemText(hItem, text);
		names.push_back(text);
	}
	std::wstring path;
	for (auto it = names.rbegin(); it != names.rend(); ++it) {
		if (!path.empty())
			path += L" > ";
		path += (PCWSTR)*it;
	}
	return path;
}

std::wstring CView::NodeReportText(HTREEITEM hItem) const {
	CString name;
	m_Tree.GetItemText(hItem, name);
	std::wstring text = (PCWSTR)name;
	auto it = m_TreeItems.find(hItem);
	if (it == m_TreeItems.end())
		return text;
	auto& node = *it->second;
	if (auto mi = node.Module) {
		if (mi->IsApiSet)
			text += L" -> " + (node.ApiSetHost.empty() ? mi->ApiSetHost : node.ApiSetHost);
		if (mi->Icon == IconMissing)
			text += mi->MachineMismatch ? L"  [other architecture]" : mi->IsApiSet ? L"  [not in the API set schema]" : L"  [not found]";
	}
	if (node.DelayLoad)
		text += L"  [delay-load]";
	if (node.Forwarded)
		text += L"  [forwarded]";
	if (node.Dynamic)
		text += L"  [dynamic]";
	if (OriginalNode(hItem))
		text += L"  [repeated]";
	if (node.MissingImports > 0)
		text += std::format(L"  [{} missing function{}]", node.MissingImports, node.MissingImports == 1 ? L"" : L"s");
	return text;
}

void CView::WriteTreeReport(std::wstring& out, HTREEITEM hItem, int depth) const {
	for (; hItem; hItem = m_Tree.GetNextSiblingItem(hItem)) {
		out.append(depth * 4, L' ');
		out += NodeReportText(hItem);
		out += L"\r\n";
		WriteTreeReport(out, m_Tree.GetChildItem(hItem), depth + 1);
	}
}

std::wstring CView::TextReport() const {
	std::wstring out;
	FILETIME now;
	::GetSystemTimeAsFileTime(&now);
	WCHAR created[96]{};
	DWORD flags = FDTF_SHORTDATE | FDTF_SHORTTIME | FDTF_NOAUTOREADINGORDER;
	::SHFormatDateTime(&now, &flags, created, _countof(created));
	auto& summary = m_Summary;
	out += std::format(L"DepWalk report\r\n\r\nFile:                  {}\r\nArchitecture:          {}\r\nCreated:               {}\r\n"
		L"Modules:               {}\r\nAPI sets:              {}\r\nMissing modules:       {}\r\nUnresolved functions:  {}\r\n",
		summary.Path, MachineTypeToString(summary.Machine), created,
		summary.Modules, summary.ApiSets, summary.Missing, summary.UnresolvedFunctions);

	// problems, in the tree's order: each missing module once, each node with missing functions
	out += L"\r\nProblems\r\n--------\r\n";
	std::unordered_set<ModuleInfo const*> missing;
	bool problems = false;
	for (auto hItem = m_Tree.GetRootItem(); hItem; hItem = NextItem(hItem)) {
		auto it = m_TreeItems.find(hItem);
		if (it == m_TreeItems.end())
			continue;
		auto& node = *it->second;
		if (node.Module && node.Module->Icon == IconMissing && missing.insert(node.Module).second) {
			out += std::format(L"{}\r\n    {}\r\n", NodeReportText(hItem), NodePath(hItem));
			// why it wasn't found where the standard search order would have looked
			if (!node.Module->SearchNote.empty())
				out += L"    " + node.Module->SearchNote + L"\r\n";
			problems = true;
		}
		if (node.MissingImports > 0) {
			auto target = node.Target ? node.Target : node.Module;
			out += std::format(L"{} doesn't export {} function{} imported through:\r\n    {}\r\n",
				target ? target->Name : L"?", node.MissingImports, node.MissingImports == 1 ? L"" : L"s", NodePath(hItem));
			for (auto& func : node.Imports) {
				if (IsImportResolved(node, func).value_or(true))
					continue;
				if (auto text = FunctionReportText(func); !text.empty())
					out += L"        " + text + L"\r\n";
			}
			problems = true;
		}
	}
	if (!problems)
		out += L"None\r\n";

	// what the Security Warnings column says, for the modules it says something about
	out += L"\r\nSecurity warnings\r\n-----------------\r\n";
	bool warnings = false;
	for (auto& mi : m_Modules) {
		if (auto& text = mi->GetSecurityWarnings(); !text.empty()) {
			out += std::format(L"{}: {}\r\n    {}\r\n", mi->Name, text, mi->FullPath);
			warnings = true;
		}
	}
	if (!warnings)
		out += L"None\r\n";

	out += L"\r\nDependency tree\r\n---------------\r\n";
	WriteTreeReport(out, m_Tree.GetRootItem(), 0);

	// the modules, as a table padded to the widest value of each column
	out += L"\r\nModules\r\n-------\r\n";
	ColumnType const columns[] = { ColumnType::Name, ColumnType::FileVersion, ColumnType::Arch, ColumnType::Signer, ColumnType::Path };
	std::vector<std::vector<std::wstring>> rows;
	rows.push_back({ L"Name", L"File Version", L"Arch", L"Signer", L"Path" });
	for (auto& mi : m_Modules) {
		if (mi->IsApiSet)
			continue;	// they're in the tree with their hosts
		auto& row = rows.emplace_back();
		for (auto tag : columns)
			row.push_back((PCWSTR)ModuleColumnText(*mi, tag));
	}
	std::vector<size_t> widths(_countof(columns));
	for (auto& row : rows)
		for (size_t i = 0; i < row.size(); i++)
			widths[i] = (std::max)(widths[i], row[i].size());
	for (auto& row : rows) {
		std::wstring line;
		for (size_t i = 0; i < row.size(); i++) {
			line += row[i];
			if (i + 1 < row.size())
				line.append(widths[i] - row[i].size() + 2, L' ');
		}
		out += line + L"\r\n";
	}

	if (!m_Log.empty()) {
		out += L"\r\nProfile log\r\n-----------\r\n";
		out += std::format(L"{:>9}  {:<25} {:>7} {:>7}  {}\r\n", L"Time", L"Event", L"Process", L"Thread", L"Details");
		for (auto& ev : m_Log)
			out += std::format(L"{:>9}  {:<25} {:>7} {:>7}  {}\r\n", LogTime(ev.Time), ev.Name(),
				ev.ProcessId ? std::to_wstring(ev.ProcessId) : L"", ev.ThreadId ? std::to_wstring(ev.ThreadId) : L"", ev.Details());
	}
	return out;
}

namespace {
	// "2026-12-09T18:31:02Z" (UTC) from a FILETIME's value
	std::wstring IsoTime(ULONG64 filetime) {
		FILETIME ft{ (DWORD)filetime, DWORD(filetime >> 32) };
		SYSTEMTIME st;
		if (filetime == 0 || !::FileTimeToSystemTime(&ft, &st))
			return {};
		return std::format(L"{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	}

	// "No ASLR, Unsigned" -> its parts
	std::vector<std::wstring> SplitList(std::wstring const& text) {
		std::vector<std::wstring> parts;
		for (size_t start = 0; start < text.size(); ) {
			auto end = text.find(L", ", start);
			parts.push_back(text.substr(start, end - start));
			if (end == std::wstring::npos)
				break;
			start = end + 2;
		}
		return parts;
	}

	PCWSTR MissingReason(ModuleInfo const& mi) {
		return mi.MachineMismatch ? L"otherArchitecture" : mi.IsApiSet ? L"notInApiSetSchema" : L"notFound";
	}

	void WriteFunction(JsonWriter& json, PEImportFunction const& func) {
		json.BeginObject();
		if (func.FuncName.empty()) {
			if (func.Ordinal)
				json.Number(L"ordinal", *func.Ordinal);
		}
		else {
			json.String(L"name", std::wstring(func.FuncName.begin(), func.FuncName.end()));
			if (auto undecorated = UndecorateName(func.FuncName); !undecorated.empty())
				json.String(L"undecorated", undecorated);
		}
		json.EndObject();
	}
}

//
// the JSON report has what the text report has, as data: see CLAUDE.md for its members
//
std::wstring CView::JsonReport() const {
	JsonWriter json;
	FILETIME now;
	::GetSystemTimeAsFileTime(&now);
	auto& summary = m_Summary;
	json.BeginObject()
		.String(L"file", summary.Path)
		.String(L"architecture", MachineTypeToString(summary.Machine))
		.String(L"created", IsoTime(((ULONG64)now.dwHighDateTime << 32) | now.dwLowDateTime))
		.BeginObject(L"summary")
			.Number(L"modules", summary.Modules)
			.Number(L"apiSets", summary.ApiSets)
			.Number(L"missingModules", summary.Missing)
			.Number(L"unresolvedFunctions", summary.UnresolvedFunctions)
		.EndObject();

	auto pathOf = [&](HTREEITEM hItem) {
		std::vector<std::wstring> names;
		for (; hItem; hItem = m_Tree.GetParentItem(hItem)) {
			CString text;
			m_Tree.GetItemText(hItem, text);
			names.insert(names.begin(), (PCWSTR)text);
		}
		json.BeginArray(L"path");
		for (auto& name : names)
			json.String({}, name);
		json.EndArray();
	};

	// as the text report's: each missing module once, each node with missing functions, in the tree's order
	json.BeginArray(L"problems");
	std::unordered_set<ModuleInfo const*> missing;
	for (auto hItem = m_Tree.GetRootItem(); hItem; hItem = NextItem(hItem)) {
		auto it = m_TreeItems.find(hItem);
		if (it == m_TreeItems.end())
			continue;
		auto& node = *it->second;
		if (node.Module && node.Module->Icon == IconMissing && missing.insert(node.Module).second) {
			json.BeginObject().String(L"kind", L"missingModule").String(L"module", node.Module->Name)
				.String(L"reason", MissingReason(*node.Module));
			if (!node.Module->SearchNote.empty())
				json.String(L"search", node.Module->SearchNote);
			pathOf(hItem);
			json.EndObject();
		}
		if (node.MissingImports > 0) {
			auto target = node.Target ? node.Target : node.Module;
			json.BeginObject().String(L"kind", L"missingFunctions").String(L"module", target ? target->Name : L"");
			pathOf(hItem);
			json.BeginArray(L"functions");
			for (auto& func : node.Imports)
				if (!IsImportResolved(node, func).value_or(true))
					WriteFunction(json, func);
			json.EndArray().EndObject();
		}
	}
	json.EndArray();

	// the tree: a node's flags are there only when they're set (key: the root's member name; empty for the children)
	std::function<void(HTREEITEM, std::wstring_view)> writeNode = [&](HTREEITEM hItem, std::wstring_view key) {
		CString name;
		m_Tree.GetItemText(hItem, name);
		json.BeginObject(key).String(L"name", (PCWSTR)name);
		if (auto it = m_TreeItems.find(hItem); it != m_TreeItems.end()) {
			auto& node = *it->second;
			if (auto mi = node.Module) {
				if (mi->IsApiSet)
					json.String(L"apiSetHost", node.ApiSetHost.empty() ? mi->ApiSetHost : node.ApiSetHost);
				if (mi->Icon == IconMissing)
					json.String(L"missing", MissingReason(*mi));
			}
			if (node.DelayLoad)
				json.Bool(L"delayLoad", true);
			if (node.Forwarded)
				json.Bool(L"forwarded", true);
			if (node.Dynamic)
				json.Bool(L"dynamic", true);
			if (OriginalNode(hItem))
				json.Bool(L"repeated", true);
			if (node.MissingImports > 0) {
				json.BeginArray(L"missingFunctions");
				for (auto& func : node.Imports)
					if (!IsImportResolved(node, func).value_or(true))
						WriteFunction(json, func);
				json.EndArray();
			}
		}
		if (auto hChild = m_Tree.GetChildItem(hItem)) {
			json.BeginArray(L"children");
			for (; hChild; hChild = m_Tree.GetNextSiblingItem(hChild))
				writeNode(hChild, {});
			json.EndArray();
		}
		json.EndObject();
	};
	if (auto hRoot = m_Tree.GetRootItem())
		writeNode(hRoot, L"tree");

	json.BeginArray(L"modules");
	for (auto& mi : m_Modules) {
		json.BeginObject().String(L"name", mi->Name);
		if (mi->IsApiSet) {
			json.Bool(L"apiSet", true).String(L"apiSetHost", mi->ApiSetHost);
			if (mi->Icon == IconMissing)
				json.String(L"missing", MissingReason(*mi));
			json.EndObject();
			continue;
		}
		if (mi->Icon == IconMissing)
			json.String(L"missing", MissingReason(*mi));
		if (!mi->FullPath.empty())
			json.String(L"path", mi->FullPath);
		if (mi->PE.IsLoaded()) {
			auto& version = mi->GetVersion();
			json.String(L"architecture", MachineTypeToString(mi->GetArch()))
				.String(L"subsystem", (PCWSTR)SubsystemToString(mi->GetSubsystem()))
				.Number(L"fileSize", (long long)mi->PE.GetFileSize())
				.String(L"fileTime", IsoTime(mi->GetFileTimeValue()))
				.String(L"linkTime", mi->GetLinkTime() ? IsoTime(mi->GetLinkTime() * 10000000ULL + 116444736000000000ULL) : L"")
				.String(L"imageBase", std::format(L"0x{:X}", mi->GetImageBase()))
				.String(L"fileVersion", VersionDetails::VersionText(version.FileVersion))
				.String(L"productVersion", VersionDetails::VersionText(version.ProductVersion))
				.String(L"company", version.Company)
				.String(L"description", version.Description);
			auto& signature = mi->GetSignature();
			json.String(L"signature", signature.Status == SignatureDetails::State::Signed ? L"signed" :
				signature.Status == SignatureDetails::State::NotTrusted ? L"notTrusted" : L"notSigned");
			if (!signature.Signer.empty())
				json.String(L"signer", signature.Signer);
			json.BeginArray(L"securityWarnings");
			for (auto& warning : SplitList(mi->GetSecurityWarnings()))
				json.String({}, warning);
			json.EndArray();
		}
		if (mi->LoadAddress)
			json.String(L"loadAddress", std::format(L"0x{:X}", mi->LoadAddress));
		json.EndObject();
	}
	json.EndArray();

	if (!m_Log.empty()) {
		json.BeginArray(L"log");
		for (auto& ev : m_Log) {
			json.BeginObject().Number(L"time", ev.Time).String(L"event", ev.Name());
			if (ev.ProcessId)
				json.Number(L"process", ev.ProcessId);
			if (ev.Child)
				json.Bool(L"child", true);
			if (ev.ThreadId)
				json.Number(L"thread", ev.ThreadId);
			json.String(L"details", ev.Details());
			if (!ev.Path.empty())
				json.String(L"path", ev.Path);
			if (!ev.Caller.empty())
				json.String(L"caller", ev.Caller);
			if (!ev.CallerText.empty())
				json.String(L"callerLocation", ev.CallerText);
			if (ev.Type == ProfileEvent::Kind::GetProcAddress) {
				if (ev.Function.empty())
					json.Number(L"ordinal", ev.Ordinal);
				else {
					json.String(L"function", std::wstring(ev.Function.begin(), ev.Function.end()));
					if (auto undecorated = ::UndecorateName(ev.Function); !undecorated.empty())
						json.String(L"undecorated", undecorated);
				}
				if (!ev.Text.empty())
					json.Bool(L"fails", true);
			}
			json.EndObject();
		}
		json.EndArray();
	}
	json.EndObject();
	return json.Text();
}

//
// layout: "Splitters" holds the three splitters' positions in percent; "<list>Columns" holds a list's column count,
// then its column order, then the widths at 96 DPI
//
void CView::SaveLayout() const {
	auto& settings = AppSettings::Get();
	int positions[] = { m_MainSplitter.GetSplitterPosPct(), m_VSplitter.GetSplitterPosPct(), m_HSplitter.GetSplitterPosPct(),
		m_BottomSplitter.GetSplitterPosPct(), m_LogSplitter.GetSplitterPosPct() };
	// -1: the view was never laid out
	if (std::ranges::all_of(positions, [](int pos) { return pos > 0 && pos < 100; }))
		settings.SetInts(L"Splitters", std::vector<int>(std::begin(positions), std::end(positions)));

	UINT dpi = DpiHelper::GetDpi(m_hWnd);
	for (auto [name, list] : { std::pair{ L"ModuleColumns", &m_ModuleList }, { L"ImportColumns", &m_ImportsList },
		{ L"ExportColumns", &m_ExportsList }, { L"LogColumns", &m_LogList } }) {
		int count = list->GetHeader().GetItemCount();
		if (count <= 0)
			continue;
		std::vector<int> values(1 + 2 * count);
		values[0] = count;
		list->GetColumnOrderArray(count, values.data() + 1);
		for (int i = 0; i < count; i++)
			values[1 + count + i] = DpiHelper::Scale(list->GetColumnWidth(i), USER_DEFAULT_SCREEN_DPI, dpi);
		settings.SetInts(name, values);
	}
}

void CView::ApplyLayout() {
	auto& settings = AppSettings::Get();
	// three before the details pane, four before the profile log, five since
	if (auto positions = settings.GetInts(L"Splitters"); positions.size() >= 3 && positions.size() <= 5 &&
		std::ranges::all_of(positions, [](int pos) { return pos > 0 && pos < 100; })) {
		m_MainSplitter.SetSplitterPosPct(positions[0]);
		m_VSplitter.SetSplitterPosPct(positions[1]);
		m_HSplitter.SetSplitterPosPct(positions[2]);
		if (positions.size() >= 4)
			m_BottomSplitter.SetSplitterPosPct(positions[3]);
		if (positions.size() >= 5)
			m_LogSplitter.SetSplitterPosPct(positions[4]);
	}

	UINT dpi = DpiHelper::GetDpi(m_hWnd);
	for (auto [name, list] : { std::pair{ L"ModuleColumns", &m_ModuleList }, { L"ImportColumns", &m_ImportsList },
		{ L"ExportColumns", &m_ExportsList }, { L"LogColumns", &m_LogList } }) {
		auto values = settings.GetInts(name);
		int count = list->GetHeader().GetItemCount();
		// saved by an older version, with fewer columns: those keep their places and widths, and the new ones
		// (always added at the end) come last, as wide as they start
		int saved = values.empty() ? 0 : values[0];
		if (saved <= 0 || saved > count || values.size() != size_t(1 + 2 * saved))
			continue;
		std::vector<int> order(values.begin() + 1, values.begin() + 1 + saved);
		for (int i = saved; i < count; i++)
			order.push_back(i);
		auto sorted = order;
		std::ranges::sort(sorted);
		bool valid = true;
		for (int i = 0; i < count; i++)
			valid = valid && sorted[i] == i;
		if (valid)
			list->SetColumnOrderArray(count, order.data());
		for (int i = 0; i < saved; i++)
			if (int width = values[1 + saved + i]; width >= 0 && width < 5000)
				list->SetColumnWidth(i, DpiHelper::Scale(width, dpi));
	}
}

//
// file commands
//
ModuleInfo const* CView::CurrentModule() const {
	if (::GetFocus() == m_ModuleList) {
		int row = m_ModuleList.GetSelectedIndex();
		return row >= 0 && row < (int)m_ModuleRows.size() ? m_Modules[m_ModuleRows[row]].get() : nullptr;
	}
	auto node = SelectedNode();
	return node ? node->Module : nullptr;
}

bool CView::CanOpenModuleFile() const {
	auto mi = CurrentModule();
	return mi && !mi->IsApiSet && !mi->FullPath.empty();
}

void CView::AppendFileCommands(CMenu& menu) const {
	UINT flags = MF_STRING | (CanOpenModuleFile() ? 0 : MF_GRAYED);
	menu.AppendMenu(flags, ID_MODULE_OPENINNEWTAB, L"Open in &New Tab");
	menu.AppendMenu(flags, ID_MODULE_OPENFOLDER, L"Open Containing &Folder");
	menu.AppendMenu(flags, ID_MODULE_PROPERTIES, L"P&roperties\tAlt+Enter");
	menu.AppendMenu(flags, ID_MODULE_COPYPATH, L"Copy Full &Path");
}

LRESULT CView::OnOpenFolder(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (!CanOpenModuleFile())
		return 0;
	// an Explorer window on the folder, with the file selected
	if (auto pidl = ::ILCreateFromPath(CurrentModule()->FullPath.c_str())) {
		::SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
		::ILFree(pidl);
	}
	return 0;
}

LRESULT CView::OnProperties(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (CanOpenModuleFile())
		::SHObjectProperties(m_hWnd, SHOP_FILEPATH, CurrentModule()->FullPath.c_str(), nullptr);
	return 0;
}

LRESULT CView::OnCopyPath(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (CanOpenModuleFile())
		ClipboardHelper::CopyText(m_hWnd, CurrentModule()->FullPath.c_str());
	return 0;
}

//
// refresh
//
bool CView::Refresh() {
	auto path = m_Summary.Path;
	// the selected node, as the names from the root down
	std::vector<CString> names;
	for (auto hItem = m_Tree.GetSelectedItem(); hItem; hItem = m_Tree.GetParentItem(hItem)) {
		CString text;
		m_Tree.GetItemText(hItem, text);
		names.insert(names.begin(), text);
	}

	CWaitCursor wait;
	// the tree goes first: deleting it changes the selection, and that reads the nodes' data
	{
		QuietTreeEvents quiet(m_Tree);
		m_Tree.DeleteAllItems();
	}
	ShowDetails(nullptr);
	m_TreeItems.clear();
	m_ModulesMap.clear();
	m_ModuleFileIds.clear();
	m_FileIdsDone = 0;
	m_HostModules.clear();
	m_PendingDelayImports.clear();
	m_UsedNames.clear();
	m_UsedOrdinals.clear();
	m_ModuleRows.clear();
	m_ImportRows.clear();
	m_ExportRows.clear();
	for (auto list : { &m_ModuleList, &m_ImportsList, &m_ExportsList })
		list->SetItemCount(0);
	m_Modules.clear();
	m_Summary = {};
	m_Summary.Path = path;	// what the status bar and an error show if it can't be opened now
	m_Resolver.reset();
	// without the old file's icon (the file may have a new one)
	m_RootPath.clear();
	m_RootImage = -1;
	CreateImageLists();

	if (!ParseModules(path.c_str()))
		return false;
	Sort(m_ModuleList);

	// the same node, or as far down its path as the tree still goes
	HTREEITEM hSelect = nullptr;
	auto hLevel = m_Tree.GetRootItem();
	for (auto& name : names) {
		auto hItem = hLevel;
		for (; hItem; hItem = m_Tree.GetNextSiblingItem(hItem)) {
			CString text;
			m_Tree.GetItemText(hItem, text);
			if (text == name)
				break;
		}
		if (!hItem)
			break;
		hSelect = hItem;
		hLevel = m_Tree.GetChildItem(hItem);
	}
	if (hSelect) {
		m_Tree.SelectItem(hSelect);
		m_Tree.EnsureVisible(hSelect);
	}
	return true;
}

void CView::WalkPendingDelayImports() {
	for (size_t i = 0; i < m_PendingDelayImports.size(); i++) {
		auto pending = std::move(m_PendingDelayImports[i]);
		AddImports(pending.Parent, pending.Importer, pending.ModuleName, std::move(pending.Imports), true);
	}
	m_PendingDelayImports.clear();
}

//
// profiling
//
bool CView::CanProfile() const {
	if (IsProfiling())
		return false;
	auto it = m_ModulesMap.find(m_Summary.Path);
	if (it == m_ModulesMap.end() || !it->second->PE.IsLoaded())
		return false;
	auto& headers = it->second->PE.GetHeaders();
	// a program (not a DLL) that runs in user mode
	return (headers.File.Characteristics & IMAGE_FILE_DLL) == 0 && headers.Subsystem != IMAGE_SUBSYSTEM_NATIVE &&
		headers.Subsystem != IMAGE_SUBSYSTEM_UNKNOWN;
}

bool CView::IsProfiling() const {
	return m_Profiler != nullptr;
}

bool CView::HasLog() const {
	return !m_Log.empty();
}

std::wstring const& CView::ProfileArguments() const {
	return m_ProfileArgs;
}

std::wstring CView::ProfileFolder() const {
	return m_ProfileFolder.empty() ? m_Summary.Path.substr(0, m_Summary.Path.rfind(L'\\')) : m_ProfileFolder;
}

ProfileOptions const& CView::GetProfileOptions() const {
	return m_ProfileOptions;
}

bool CView::StartProfiling(std::wstring const& args, std::wstring const& folder, ProfileOptions const& options, bool clearLog,
	std::wstring& error) {
	if (!CanProfile())
		return false;
	m_ProfileArgs = args;
	m_ProfileFolder = folder;
	m_ProfileOptions = options;
	if (clearLog) {
		m_Log.clear();
		m_LogList.SetItemCount(0);
	}
	auto profiler = std::make_unique<Profiler>();
	if (!profiler->Start(m_Summary.Path, args, folder, m_Summary.Machine, options, m_hWnd, WM_PROFILE_EVENTS, error))
		return false;
	m_Profiler = std::move(profiler);
	// the last run's addresses are gone with it
	for (auto& mi : m_Modules)
		mi->LoadAddress = 0;
	m_ModuleList.Invalidate(FALSE);
	m_LogSplitter.SetSinglePaneMode(SPLIT_PANE_NONE);
	return true;
}

LRESULT CView::OnStopProfiling(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (m_Profiler)
		m_Profiler->Stop();	// its last events (the process ending) come as usual
	return 0;
}

LRESULT CView::OnClearLog(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	m_Log.clear();
	m_LogList.SetItemCount(0);
	return 0;
}

namespace {
	// the same for every path of a file (its hard links; System32 and SysWOW64 for a 32-bit DepWalk): empty if it can't be opened
	std::wstring FileId(std::wstring const& path) {
		auto hFile = ::CreateFile(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return {};
		FILE_ID_INFO info;
		bool ok = ::GetFileInformationByHandleEx(hFile, FileIdInfo, &info, sizeof(info));
		::CloseHandle(hFile);
		if (!ok)
			return {};
		std::wstring id(L"0123456789abcdef0123456789abcdef");
		static_assert(sizeof(info.FileId.Identifier) == 16);
		for (int i = 0; i < 16; i++) {
			id[i * 2] = L"0123456789abcdef"[info.FileId.Identifier[i] >> 4];
			id[i * 2 + 1] = L"0123456789abcdef"[info.FileId.Identifier[i] & 15];
		}
		return std::to_wstring(info.VolumeSerialNumber) + L':' + id;
	}
}

ModuleInfo* CView::FindModule(std::wstring const& path) {
	if (auto it = m_ModulesMap.find(path); it != m_ModulesMap.end())
		return it->second;
	// another path of a module's file: the loader reports the name it opened a file by (ntdll.dll is ntdllmp.dll too,
	// and a 32-bit DepWalk's System32 is SysWOW64)
	auto id = FileId(path);
	if (id.empty())
		return nullptr;
	for (; m_FileIdsDone < m_Modules.size(); m_FileIdsDone++)
		if (auto& mi = m_Modules[m_FileIdsDone]; !mi->FullPath.empty())
			if (auto mid = FileId(mi->FullPath); !mid.empty())
				m_ModuleFileIds.insert({ std::move(mid), mi.get() });
	auto it = m_ModuleFileIds.find(id);
	return it == m_ModuleFileIds.end() ? nullptr : it->second;
}

bool CView::IsApiSetHost(std::wstring const& path) const {
	if (m_HostModules.contains(path))
		return true;
	auto id = FileId(path);
	return !id.empty() && std::ranges::any_of(m_HostModules, [&](auto& host) { return FileId(host.first) == id; });
}

ModuleInfo* CView::AddDynamicModule(std::wstring const& path, std::wstring const& caller) {
	auto hParent = m_Tree.GetRootItem();
	auto importer = m_TreeItems.at(hParent)->Module;
	if (!caller.empty()) {
		if (auto mi = FindModule(caller); mi && mi->TreeItem) {
			hParent = mi->TreeItem;
			importer = mi;
		}
	}
	auto [hItem, m] = ParsePE(path.c_str(), hParent, -1, importer);
	WalkPendingDelayImports();
	auto node = std::make_unique<ModuleTreeInfo>();
	node->Module = m;
	node->Dynamic = true;
	if (m->PE.IsLoaded() && !m->MachineMismatch)
		node->Target = m;	// the exports list shows its exports; what's called through GetProcAddress isn't known
	m_TreeItems.insert({ hItem, std::move(node) });
	return m;
}

LRESULT CView::OnProfileEvents(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	if (!m_Profiler)
		return 0;
	// once it isn't running, every event is in the queue
	bool ended = !m_Profiler->IsRunning();
	auto events = m_Profiler->TakeEvents();

	bool added = false;
	for (auto& ev : events) {
		// the processes the program starts are only logged: the tree is the program's
		if (ev.Child) {
			m_Log.push_back(std::move(ev));
			continue;
		}
		switch (ev.Type) {
			case ProfileEvent::Kind::ProcessStarted:
			case ProfileEvent::Kind::ModuleLoaded:
				if (auto mi = FindModule(ev.Path))
					mi->LoadAddress = ev.Address;
				else if (IsApiSetHost(ev.Path))
					ev.Text = L"the host of API sets in the tree";
				else if (ev.Type == ProfileEvent::Kind::ModuleLoaded && !ev.Path.empty()) {
					if (!added)
						m_Tree.SetRedraw(FALSE);
					AddDynamicModule(ev.Path, ev.Caller)->LoadAddress = ev.Address;
					ev.Text = L"not in the tree: added";
					added = true;
				}
				break;

			case ProfileEvent::Kind::ModuleUnloaded:
				if (auto mi = FindModule(ev.Path); mi && mi->LoadAddress == ev.Address)
					mi->LoadAddress = 0;
				break;

			case ProfileEvent::Kind::GetProcAddress:
				// whether the call finds the function (forwarders aren't followed)
				if (ev.Path.empty())
					ev.Text = L"not a loaded module's handle: the call fails";
				else if (auto mi = FindExporter(ev.Path); mi && mi->PE.IsLoaded()) {
					bool found = ev.Function.empty() ? mi->ExportOrdinals.contains(ev.Ordinal) : mi->ExportNames.contains(ev.Function);
					if (!found)
						ev.Text = L"not exported: the call fails";
				}
				break;
		}
		m_Log.push_back(std::move(ev));
	}

	if (added) {
		MarkRepeatedNodes();
		BuildSummary();
		UpdateModuleRows();
		Sort(m_ModuleList);
		m_Tree.SetRedraw(TRUE);
		Frame()->UpdateStatusBar();
	}
	m_ModuleList.Invalidate(FALSE);	// the load addresses

	if (!events.empty()) {
		// the newest event stays in view, unless the list was scrolled away from the end
		int count = m_LogList.GetItemCount();
		bool atEnd = count == 0 || m_LogList.GetTopIndex() + m_LogList.GetCountPerPage() >= count;
		m_LogList.SetItemCountEx((int)m_Log.size(), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
		if (atEnd)
			m_LogList.EnsureVisible((int)m_Log.size() - 1, FALSE);
	}
	if (ended)
		m_Profiler.reset();
	return 0;
}

std::wstring CView::LogTime(DWORD ms) {
	return std::format(L"{}.{:03}", ms / 1000, ms % 1000);
}

ModuleInfo const* CView::FindExporter(std::wstring const& path) {
	if (auto mi = FindModule(path))
		return mi;
	if (auto it = m_HostModules.find(path); it != m_HostModules.end())
		return it->second.get();
	auto id = FileId(path);
	if (id.empty())
		return nullptr;
	for (auto& [hostPath, host] : m_HostModules)
		if (FileId(hostPath) == id)
			return host.get();
	return nullptr;
}

//
// searching every module's imports and exports
//
std::vector<CView::FunctionMatch> CView::FindFunctions(std::wstring const& text, bool imports, bool exports) const {
	std::vector<FunctionMatch> matches;
	if (text.empty())
		return matches;
	// "#n": the ordinal
	std::optional<DWORD> ordinal;
	if (text.size() > 1 && text[0] == L'#' && std::all_of(text.begin() + 1, text.end(), iswdigit) && text.size() < 8)
		ordinal = std::stoul(text.substr(1));
	CStringA needle(text.c_str());	// function names are ASCII
	auto isMatch = [&](std::string const& name, DWORD ord) {
		if (ordinal)
			return ord == *ordinal;
		return !name.empty() && ::StrStrIA(name.c_str(), needle) != nullptr;
	};

	if (imports) {
		// each importer's import table is under its first node only; forwarded nodes repeat imports bound elsewhere
		for (auto& [hItem, node] : m_TreeItems) {
			if (node->Forwarded || node->Imports.empty())
				continue;
			ModuleInfo const* importer = nullptr;
			if (auto hParent = m_Tree.GetParentItem(hItem))
				if (auto it = m_TreeItems.find(hParent); it != m_TreeItems.end())
					importer = it->second->Module;
			for (auto& func : node->Imports) {
				DWORD ord = func.Ordinal.value_or(0);
				if (isMatch(func.FuncName, ord))
					matches.push_back({ node->DelayLoad ? FunctionMatch::Kind::DelayImport : FunctionMatch::Kind::Import,
						func.FuncName, ord, node->Module, importer, {}, hItem });
			}
		}
	}
	if (exports) {
		for (auto& mi : m_Modules) {
			if (!mi->TreeItem)
				continue;
			for (auto& exp : mi->Exports)
				if (isMatch(exp.FuncName, exp.Ordinal))
					matches.push_back({ exp.ForwarderName.empty() ? FunctionMatch::Kind::Export : FunctionMatch::Kind::ForwardedExport,
						exp.FuncName, exp.Ordinal, mi.get(), nullptr, exp.ForwarderName, mi->TreeItem });
		}
	}
	return matches;
}

void CView::GoToFunction(FunctionMatch const& match) {
	if (!match.Node)
		return;
	m_Tree.EnsureVisible(match.Node);
	m_Tree.SelectItem(match.Node);	// fills the lists for the node
	auto node = SelectedNode();
	if (!node)
		return;
	bool import = match.Type == FunctionMatch::Kind::Import || match.Type == FunctionMatch::Kind::DelayImport;
	// rows change order with sorting, so the function is found by name and ordinal
	auto findRow = [&]() -> int {
		if (import) {
			for (size_t row = 0; row < m_ImportRows.size(); row++)
				if (auto& func = node->Imports[m_ImportRows[row]]; func.FuncName == match.Name && func.Ordinal.value_or(0) == match.Ordinal)
					return (int)row;
		}
		else {
			auto& exports = ExportsOf(*node);
			for (size_t row = 0; row < m_ExportRows.size(); row++)
				if (auto& exp = exports[m_ExportRows[row]]; exp.FuncName == match.Name && exp.Ordinal == match.Ordinal)
					return (int)row;
		}
		return -1;
	};
	int row = findRow();
	if (row < 0 && !m_Filter.empty()) {
		// filtered out: the find box is cleared to show it
		Frame()->ClearFind();
		row = findRow();
	}
	auto& list = import ? m_ImportsList : m_ExportsList;
	if (row < 0) {
		m_Tree.SetFocus();
		return;
	}
	list.SetItemState(-1, 0, LVIS_SELECTED);
	list.SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	list.EnsureVisible(row, FALSE);
	list.SetFocus();
}

void CView::SelectModule(ModuleInfo const* mi) {
	if (!mi || !mi->TreeItem)
		return;
	m_Tree.EnsureVisible(mi->TreeItem);
	m_Tree.SelectItem(mi->TreeItem);
	m_Tree.SetFocus();
}

std::vector<std::unique_ptr<ModuleInfo>> const& CView::GetModules() const {
	return m_Modules;
}
