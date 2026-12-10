#pragma once

#include "Interfaces.h"
#include <FrameView.h>
#include <VirtualListView.h>
#include <TreeViewHelper.h>
#include <CustomSplitterWindow.h>
#include <DpiHelper.h>
#include <PEFile.h>
#include "ModuleResolver.h"
#include "FileDetails.h"
#include "ModuleDetails.h"
#include "Profiler.h"
#include <unordered_set>
#include <functional>

struct ModuleInfo {
	PEFile PE;
	std::wstring FullPath;
	std::wstring Name;
	std::vector<PEExportFunction> Exports;
	std::unordered_set<std::string> ExportNames;
	std::unordered_set<DWORD> ExportOrdinals;
	// "MODULE.Function" or "MODULE.#ordinal" of each forwarded export, by name and by ordinal
	std::unordered_map<std::string, std::string> ForwardedNames;
	std::unordered_map<DWORD, std::string> ForwardedOrdinals;
	HTREEITEM TreeItem{ nullptr };	// the node its dependencies are expanded under
	ULONG64 LoadAddress{ 0 };		// where the profiled program loaded it (0: it didn't, or there was no profiling)
	bool HasDependencies{ false };	// it has imports of its own (static or delay-loaded), shown under TreeItem only
	int Icon{ 0 };
	bool IsApiSet{ false };
	bool MachineMismatch{ false };	// resolved to an image of another architecture
	std::wstring SearchNote;		// what changed the search for it, if anything (for its first importer)
	std::wstring ApiSetHost;
	mutable ULONG64 FileTime{ 0 };
	CString const& GetFileTime() const;
	ULONG64 GetFileTimeValue() const;
	DWORD GetLinkTime() const;
	CString const& GetLinkTimeText() const;
	ULONG64 GetImageBase() const;
	WORD GetArch() const;
	WORD GetSubsystem() const;
	// read on first use (empty for API sets and modules that weren't found)
	VersionDetails const& GetVersion() const;
	SignatureDetails const& GetSignature() const;
	ImageSecurity const& GetImageSecurity() const;
	// what SecurityWarnings says, read once
	std::wstring const& GetSecurityWarnings() const;

private:
	mutable std::optional<ImageSecurity> m_Security;
	mutable std::optional<std::wstring> m_SecurityWarnings;
	mutable std::optional<VersionDetails> m_Version;
	mutable std::optional<SignatureDetails> m_Signature;
	mutable CString m_FileTimeAsString;
	mutable CString m_LinkTimeAsString;
	mutable ULONG64 m_ImageBase{ 0 };
	mutable WORD m_Arch{ 0 };
	mutable WORD m_Subsystem{ 0 };
};

struct ModuleTreeInfo {
	std::vector<PEImportFunction> Imports;
	ModuleInfo* Module{ nullptr };
	std::wstring ApiSetHost;	// host resolved for this node's importer, if Module is an API set
	bool DelayLoad{ false };
	// the module whose exports the imports bind to: Module, or an API set's host (nullptr: not known)
	ModuleInfo* Target{ nullptr };
	int MissingImports{ 0 };	// imports Target doesn't export
	bool Forwarded{ false };	// loaded because exports the parent node uses forward to it
	bool Dynamic{ false };		// the profiled program loaded it at run time (the parent node's module asked for it), not an import table
};

class CView : 
	public CFrameView<CView, IMainFrame>,
	public CVirtualListView<CView>,
	public CTreeViewHelper<CView> {
public:
	using CFrameView::CFrameView;

	bool ParseModules(PCWSTR path);
	// parses the file again, keeping the find box's filter and, where the node's still there, the selection
	bool Refresh();
	HICON GetMainIcon() const;

	// what the status bar shows for the view
	struct Summary {
		std::wstring Path;
		WORD Machine{ 0 };
		int Modules{ 0 };				// files
		int ApiSets{ 0 };
		int Missing{ 0 };				// not found, of another architecture, or API sets the schema doesn't have
		int UnresolvedFunctions{ 0 };	// imports their target module doesn't export, counted per importing node
	};
	Summary const& GetSummary() const;
	// whether the commands for the selected node, and problem navigation, apply
	bool CanGoToOriginal() const;
	bool CanLocateModule() const;
	bool HasProblems() const;
	// whether the module of the selected node (or module list row, if the list has the focus) is a file
	bool CanOpenModuleFile() const;

	// the splitters' positions and the lists' columns: saved when a view closes, and applied to new views
	void SaveLayout() const;
	// set when the app closes: the active view has saved its layout, and the others don't replace it
	inline static bool s_LayoutSaved{ false };

	// the find box: the lists show only the rows whose name contains text, in any case ("": all of them)
	void SetFilter(std::wstring const& text);
	// selects the next (or previous) tree node whose module's name contains text; false if there's none
	bool FindInTree(std::wstring const& text, bool next);
	enum class ReportFormat {
		Text,	// the summary, problems, security warnings, the tree, the modules and the profile log
		Csv,	// the module list
		Json,	// all the text report has, structured
	};
	// the format a report file's extension asks for: .csv, .json, else text
	static ReportFormat ReportFormatOf(PCWSTR path);
	// writes a report in UTF-8 (with a BOM, but for JSON)
	bool SaveReport(PCWSTR path, ReportFormat format) const;
	CString GetColumnText(HWND h, int row, int col) const;
	int GetRowImage(HWND h, int row, int col) const;
	void OnTreeSelChanged(HWND tree, HTREEITEM hOld, HTREEITEM hNew);
	bool OnTreeRightClick(HWND tree, HTREEITEM hItem, POINT const& pt);
	bool OnRightClickList(HWND list, int row, int col, POINT const& pt) const;
	bool OnDoubleClickList(HWND list, int row, int col, POINT const& pt);
	void OnStateChanged(HWND list, int from, int to, UINT oldState, UINT newState);
	void DoSort(SortInfo const* si);
	void CopySelected() const;

	// profiling (Profiler): runs the root image under the debugger and logs what happens; modules it loads that the
	// tree doesn't have are added under the module that asked for them
	bool CanProfile() const;	// the root is a user-mode program and it isn't running already
	bool IsProfiling() const;
	bool HasLog() const;
	bool StartProfiling(std::wstring const& args, std::wstring const& folder, ProfileOptions const& options, bool clearLog,
		std::wstring& error);
	// what the last run had (the folder defaults to the program's)
	std::wstring const& ProfileArguments() const;
	std::wstring ProfileFolder() const;
	ProfileOptions const& GetProfileOptions() const;

	// a function that a module imports or exports (FindFunctions)
	struct FunctionMatch {
		enum class Kind { Import, DelayImport, Export, ForwardedExport };
		Kind Type;
		std::string Name;				// empty: by ordinal only
		DWORD Ordinal{ 0 };				// 0: none (imports by name)
		ModuleInfo const* Module{};		// imports: the module (or API set) it's imported from; exports: the exporting module
		ModuleInfo const* Importer{};	// imports: the module that imports it
		std::string Forwarder;			// a forwarded export's target
		HTREEITEM Node{};				// the node whose imports or exports list has it
	};
	// the imports (one per importing module) and exports whose names contain text, in any case; "#n" finds ordinal n
	std::vector<FunctionMatch> FindFunctions(std::wstring const& text, bool imports, bool exports) const;
	// selects the match's node and its row in the imports or exports list (clearing the find box if that hides it)
	void GoToFunction(FunctionMatch const& match);
	// selects the module's first node
	void SelectModule(ModuleInfo const* mi);
	std::vector<std::unique_ptr<ModuleInfo>> const& GetModules() const;

	// lf: the setting, at 96 DPI (no face name: the system's control font); makes the font for dpi
	static void SetAppFont(LOGFONT const& lf, UINT dpi);

	BOOL PreTranslateMessage(MSG* pMsg);
	static CString UndecorateName(PCSTR name);
	static PCWSTR MachineTypeToString(WORD arch);
	static CString SubsystemToString(uint32_t type);
	// the image indices of the module icons; each has a copy with the "imports missing" badge FixedModuleIcons later,
	// and the opened file's icon comes after those
	enum ModuleIcon { IconModule, IconApiSet, IconMissing, IconSysFile, FixedModuleIcons = 4 };
	// tree overlays (INDEXTOOVERLAYMASK), whose images follow the badged module icons; the opened file's icon is after them
	enum TreeOverlay { OverlayRepeated = 1, OverlayForwarded, OverlayForwardedRepeated, OverlayDynamic, OverlayCount = 4 };

protected:
	BEGIN_MSG_MAP(CView)
		MESSAGE_HANDLER(WM_SETFOCUS, OnSetFocus)
		MESSAGE_HANDLER(WM_CREATE, OnCreate)
		MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
		MESSAGE_HANDLER(WM_UPDATE_FONT, OnUpdateFont)
		MESSAGE_HANDLER(WM_UPDATE_DPI, OnUpdateDpi)
		MESSAGE_HANDLER(WM_PROFILE_EVENTS, OnProfileEvents)
		COMMAND_ID_HANDLER(ID_PROFILE_STOP, OnStopProfiling)
		COMMAND_ID_HANDLER(ID_PROFILE_CLEARLOG, OnClearLog)
		COMMAND_ID_HANDLER(ID_TREE_LOCATEMODULE, OnLocateModule)
		COMMAND_ID_HANDLER(ID_TREE_GOTOORIGINAL, OnGoToOriginal)
		COMMAND_ID_HANDLER(ID_TREE_COLLAPSEALL, OnCollapseAll)
		COMMAND_ID_HANDLER(ID_TREE_EXPANDALL, OnExpandAll)
		COMMAND_ID_HANDLER(ID_MODULE_OPENINNEWTAB, OnOpenInNewTab)
		NOTIFY_HANDLER(IDC_DETAILS, NM_CUSTOMDRAW, OnDetailsCustomDraw)
		COMMAND_ID_HANDLER(ID_MODULE_LOCATEINTREE, OnLocateInTree)
		COMMAND_ID_HANDLER(ID_MODULE_OPENFOLDER, OnOpenFolder)
		COMMAND_ID_HANDLER(ID_MODULE_PROPERTIES, OnProperties)
		COMMAND_ID_HANDLER(ID_MODULE_COPYPATH, OnCopyPath)
		COMMAND_ID_HANDLER(ID_MODULE_NEXTPROBLEM, OnGoToProblem)
		COMMAND_ID_HANDLER(ID_MODULE_PREVIOUSPROBLEM, OnGoToProblem)
		COMMAND_ID_HANDLER(ID_EDIT_COPY, OnEditCopy)
		CHAIN_MSG_MAP(BaseFrame)
		CHAIN_MSG_MAP(CVirtualListView<CView>)
		CHAIN_MSG_MAP(CTreeViewHelper<CView>)
	END_MSG_MAP()

	// Handler prototypes (uncomment arguments if needed):
	//	LRESULT MessageHandler(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/)
	//	LRESULT CommandHandler(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/)
	//	LRESULT NotifyHandler(int /*idCtrl*/, LPNMHDR /*pnmh*/, BOOL& /*bHandled*/)

private:
	enum class ColumnType {
		Name, Path, FileTime, LinkTime, FileSize, LinkChecksum, Arch, Subsystem, ImageBase, OSVersion, ApiSetHost,
		Hint, Ordinal, UndecoratedName, ForwardedName, RVA, NameRVA,
		FileVersion, ProductVersion, Company, Description, Signer, Security, LoadAddress,
		LogTime, LogEvent, LogThread, LogDetails, LogProcess,
	};
	// the module list's columns, which the CSV report has too
	struct ModuleColumn {
		PCWSTR Name;
		int Format;
		int Width;
		ColumnType Tag;
	};
	static const ModuleColumn s_ModuleColumns[];
	static CString ModuleColumnText(ModuleInfo const& mi, ColumnType tag);
	// a node's line in the text report: its name and what's special about it
	std::wstring NodeReportText(HTREEITEM hItem) const;
	// "root > ... > node"
	std::wstring NodePath(HTREEITEM hItem) const;
	void WriteTreeReport(std::wstring& out, HTREEITEM hItem, int depth) const;
	std::wstring TextReport() const;
	std::wstring CsvReport() const;
	std::wstring JsonReport() const;
	// a missing function's line in the reports: the name (with its undecorated form) or "#ordinal"
	static std::wstring FunctionReportText(PEImportFunction const& func);
	// selects the tree node a module's imports are shown under; row is in the module list
	bool LocateInTree(int row);
	// the module the file commands act on: the module list's selected row if the list has the focus, else the tree's node
	ModuleInfo const* CurrentModule() const;
	// the file commands, for the menus that offer them
	void AppendFileCommands(CMenu& menu) const;
	void ApplyLayout();
	// the details pane shows mi (nullptr: nothing); the tree's selected node, or the module list's selected row
	void ShowDetails(ModuleInfo const* mi);

	std::pair<HTREEITEM, ModuleInfo*> ParsePE(PCWSTR name, HTREEITEM hParent, int icon = -1, ModuleInfo const* importer = nullptr);
	void BuildExports(ModuleInfo* mi) const;
	void ApplyFont();
	void CreateImageLists();
	static void AddTreeOverlays(CImageList& images, int size);
	// forwardDepth: 0 for an import table's entry; above 0 for a module loaded for forwarded exports
	void AddImports(HTREEITEM hParent, ModuleInfo* importer, std::string const& moduleName,
		std::vector<PEImportFunction> imports, bool delayLoad, int forwardDepth = 0);
	void MarkRepeatedNodes();
	// the delay-loaded modules ParsePE queued, level by level (walking one can queue more)
	void WalkPendingDelayImports();
	// the module with this path, or another path of its file, if the tree has it
	ModuleInfo* FindModule(std::wstring const& path);
	// one of the hidden modules that API sets in the tree resolve to (m_HostModules)
	bool IsApiSetHost(std::wstring const& path) const;
	// a module the profiled program loaded that the tree doesn't have, under the module that asked for it (or the root)
	ModuleInfo* AddDynamicModule(std::wstring const& path, std::wstring const& caller);
	// the module with this path (or another of its file's), in the tree or an API set host that isn't: what a
	// GetProcAddress call's handle is checked against
	ModuleInfo const* FindExporter(std::wstring const& path);
	static std::wstring LogTime(DWORD ms);
	void BuildSummary();
	// a node the tree marks as an error: a missing module, or one with imports it doesn't export
	bool IsProblemNode(HTREEITEM hItem) const;
	// the item before or after hItem in the tree's order, expanded or not (nullptr past either end)
	HTREEITEM NextItem(HTREEITEM hItem) const;
	HTREEITEM PreviousItem(HTREEITEM hItem) const;
	HTREEITEM LastItem() const;
	// selects the first node after (or before) the selected one that matches, round the tree once
	bool SelectNextNode(std::function<bool(HTREEITEM)> const& match, bool next, bool focus);
	// the rows the filter leaves in each list, as indices into m_Modules, the node's Imports and ExportsOf(node)
	void UpdateModuleRows();
	void UpdateNodeRows();
	// the node whose module is expanded elsewhere in the tree (nullptr: none, or it's the node itself)
	HTREEITEM OriginalNode(HTREEITEM hItem) const;
	ModuleInfo* ApiSetHostModule(PCWSTR apiSet, PCWSTR importer);
	// whether the node's target exports func (nullopt: not known, as the target isn't)
	std::optional<bool> IsImportResolved(ModuleTreeInfo const& node, PEImportFunction const& func) const;
	ModuleTreeInfo const* SelectedNode() const;
	static std::vector<PEExportFunction>& ExportsOf(ModuleTreeInfo const& node);
	void UpdateUsedExports();
	bool AddFileIcon(CImageList& images, int size) const;

	LRESULT OnCreate(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnDestroy(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnSetFocus(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnLocateModule(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnGoToOriginal(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnLocateInTree(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnOpenFolder(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnProperties(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnCopyPath(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnCollapseAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnExpandAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnOpenInNewTab(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	// dark mode doesn't theme a list view's group headers
	LRESULT OnDetailsCustomDraw(int /*idCtrl*/, LPNMHDR pnmh, BOOL& bHandled);
	LRESULT OnGoToProblem(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnEditCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnUpdateFont(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnUpdateDpi(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnProfileEvents(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnStopProfiling(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnClearLog(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);

	CListViewCtrl m_ModuleList, m_ImportsList, m_ExportsList;
	CListViewCtrl m_DetailsList;	// not virtual: a module's details, in groups (DetailGroup)
	ModuleInfo const* m_DetailsModule{ nullptr };
	CTreeViewCtrl m_Tree;
	CCustomHorSplitterWindow m_HSplitter, m_MainSplitter;
	CCustomHorSplitterWindow m_LogSplitter;	// the module list and details over the profile log (shown once there's a log)
	CListViewCtrl m_LogList;
	std::vector<ProfileEvent> m_Log;
	std::unique_ptr<Profiler> m_Profiler;
	std::wstring m_ProfileArgs, m_ProfileFolder;
	ProfileOptions m_ProfileOptions;
	// FindModule's: the modules' files by ID, for the first m_FileIdsDone modules
	std::unordered_map<std::wstring, ModuleInfo*> m_ModuleFileIds;
	size_t m_FileIdsDone{ 0 };
	CCustomSplitterWindow m_VSplitter, m_BottomSplitter;
	inline static CFont s_Font;
	inline static CFont s_OldFont;	// the font before the last change, kept until the views have the new one
	// the views own their image lists (the controls share them): 16x16 icons at 96 DPI, made again for a new DPI
	CImageList m_ModuleImages, m_ExportImages, m_ImportImages;
	std::wstring m_RootPath;
	int m_RootImage{ -1 };
	std::unique_ptr<ModuleResolver> m_Resolver;
	Summary m_Summary;
	std::wstring m_Filter;	// lowercase
	std::vector<size_t> m_ModuleRows, m_ImportRows, m_ExportRows;

	struct Compare {
		bool operator()(std::wstring const& s1, std::wstring const& s2) const {
			return _wcsicmp(s1.c_str(), s2.c_str()) < 0;
		}
	};

	std::map<std::wstring, ModuleInfo*, Compare> m_ModulesMap;
	std::vector<std::unique_ptr<ModuleInfo>> m_Modules;
	std::unordered_map<HTREEITEM, std::unique_ptr<ModuleTreeInfo>> m_TreeItems;
	// API set hosts that aren't in the tree, opened only for their exports
	std::map<std::wstring, std::unique_ptr<ModuleInfo>, Compare> m_HostModules;
	struct PendingDelayImport {
		HTREEITEM Parent;
		ModuleInfo* Importer;
		std::string ModuleName;
		std::vector<PEImportFunction> Imports;
	};
	std::vector<PendingDelayImport> m_PendingDelayImports;
	// what the selected node imports, to mark those exports
	std::unordered_set<std::string> m_UsedNames;
	std::unordered_set<DWORD> m_UsedOrdinals;
};
