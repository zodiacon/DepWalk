#include "pch.h"
#include "resource.h"
#include "AboutDlg.h"
#include "ProfileDlg.h"
#include "FindFunctionDlg.h"
#include "CompareDlg.h"
#include "SystemInfoDlg.h"
#include "View.h"
#include "MainFrm.h"
#include "AppSettings.h"
#include <ToolbarHelper.h>
#include <thread>

const int WINDOW_MENU_POSITION = 7;

static ToolBarButtonInfo const s_ToolBarButtons[] = {
	{ ID_FILE_OPEN, IDI_OPEN },
	{ ID_FILE_SAVE, IDI_SAVE },
	{ ID_VIEW_REFRESH, IDI_REFRESH },
	{ 0 },
	{ ID_EDIT_COPY, IDI_COPY },
	{ 0 },
	{ ID_MODULE_PREVIOUSPROBLEM, IDI_PREV },
	{ ID_MODULE_NEXTPROBLEM, IDI_NEXT },
	{ 0 },
	{ ID_TREE_GOTOORIGINAL, IDI_GOTO },
	{ ID_TREE_LOCATEMODULE, IDI_LOCATE },
	{ 0 },
	{ ID_TREE_EXPANDALL, IDI_EXPAND },
	{ ID_TREE_COLLAPSEALL, IDI_COLLAPSE },
	{ 0 },
	{ ID_PROFILE_START, IDI_PROFILE },
	{ ID_PROFILE_STOP, IDI_STOP },
	{ 0 },
	{ ID_EDIT_FINDNEXT, IDI_FIND },
};

BOOL CMainFrame::PreTranslateMessage(MSG* pMsg) {
	// the find box's own keys, before the accelerators (Ctrl+C, Ctrl+V... are the edit control's there)
	if (pMsg->hwnd == m_FindBox && pMsg->message == WM_KEYDOWN) {
		bool ctrl = ::GetKeyState(VK_CONTROL) < 0;
		switch (pMsg->wParam) {
			case VK_RETURN:
				PostMessage(WM_COMMAND, ::GetKeyState(VK_SHIFT) < 0 ? ID_EDIT_FINDPREVIOUS : ID_EDIT_FINDNEXT);
				return TRUE;
			case VK_ESCAPE:
				ClearFind();
				if (auto view = ActiveView())
					view->SetFocus();
				return TRUE;
			case VK_BACK: case VK_DELETE: case VK_INSERT: case VK_HOME: case VK_END: case VK_LEFT: case VK_RIGHT:
				return FALSE;
			case 'A': case 'C': case 'V': case 'X': case 'Z':
				if (ctrl)
					return FALSE;
				break;
		}
	}

	if (CFrameWindowImpl<CMainFrame>::PreTranslateMessage(pMsg))
		return TRUE;

	return m_view.PreTranslateMessage(pMsg);
}

CView* CMainFrame::ActiveView() const {
	int page = m_view.GetActivePage();
	return page < 0 ? nullptr : (CView*)m_view.GetPageData(page);
}

BOOL CMainFrame::OnIdle() {
	// the active view's commands, for the tool bar now and the menus when they open
	auto view = ActiveView();
	bool problems = view && view->HasProblems();
	UIEnable(ID_MODULE_NEXTPROBLEM, problems);
	UIEnable(ID_MODULE_PREVIOUSPROBLEM, problems);
	UIEnable(ID_TREE_GOTOORIGINAL, view && view->CanGoToOriginal());
	UIEnable(ID_TREE_LOCATEMODULE, view && view->CanLocateModule());
	UIEnable(ID_TREE_COLLAPSEALL, view != nullptr);
	UIEnable(ID_TREE_EXPANDALL, view != nullptr);
	UIEnable(ID_FILE_SAVE, view != nullptr);
	UIEnable(ID_VIEW_REFRESH, view && !view->IsProfiling());
	UIEnable(ID_PROFILE_START, view && view->CanProfile());
	UIEnable(ID_PROFILE_STOP, view && view->IsProfiling());
	UIEnable(ID_PROFILE_CLEARLOG, view && view->HasLog());
	UIEnable(ID_EDIT_FINDFUNCTION, view != nullptr);
	UIEnable(ID_TOOLS_COMPARE, view != nullptr);
	bool file = view && view->CanOpenModuleFile();
	for (UINT id : { ID_MODULE_OPENINNEWTAB, ID_MODULE_OPENFOLDER, ID_MODULE_PROPERTIES, ID_MODULE_COPYPATH })
		UIEnable(id, file);
	bool findText = view && m_FindBox.GetWindowTextLength() > 0;
	UIEnable(ID_EDIT_FINDNEXT, findText);
	UIEnable(ID_EDIT_FINDPREVIOUS, findText);
	UIUpdateToolBar();
	return FALSE;
}

LRESULT CMainFrame::OnCreate(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	// the font the views use, for the DPI of the monitor the window is on
	CView::SetAppFont(AppSettings::Get().Font(), DpiHelper::GetDpi(m_hWnd));

	CreateSimpleReBar(ATL_SIMPLE_REBAR_NOBORDER_STYLE);
	m_ToolBar = ToolbarHelper::CreateAndInitToolBar(m_hWnd, s_ToolBarButtons, _countof(s_ToolBarButtons));

	AddSimpleReBarBand(m_ToolBar);
	UIAddToolBar(m_ToolBar);

	// the find box, a band of its own: the rebar sends its notifications on to the frame
	m_FindBox.Create(m_hWndToolBar, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, IDC_FINDBOX);
	m_FindBox.SetCueBannerText(L"Module or function name", TRUE);
	// the spaces keep the label off the box (dark mode draws it right-aligned against the box)
	AddSimpleReBarBand(m_FindBox, L"Find:  ");
	{
		// an empty last band: the last band in a row fills it, and the find box keeps its width
		// it needs a child: the rebar gives no space to a band without one
		m_BandFiller.Create(m_hWndToolBar, rcDefault, nullptr, WS_CHILD | WS_VISIBLE);
		REBARBANDINFO band{ sizeof(band), RBBIM_STYLE | RBBIM_ID | RBBIM_CHILD | RBBIM_CHILDSIZE };
		band.fStyle = RBBS_NOGRIPPER;
		band.wID = ATL_IDW_BAND_FIRST + 2;
		band.hwndChild = m_BandFiller;
		CReBarCtrl(m_hWndToolBar).InsertBand(-1, &band);
	}
	// the tool bar's band was sized before its neighbors came: as wide as its buttons, or it shows a chevron
	UpdateToolBarBand();
	UpdateFindBand();

	CreateSimpleStatusBar();

	m_view.m_bTabCloseButton = FALSE;
	m_hWndClient = m_view.Create(m_hWnd, rcDefault, nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
	int iconSize = DpiHelper::SmallIconSize(m_hWnd);
	CImageList images;
	images.Create(iconSize, iconSize, ILC_COLOR32 | ILC_MASK, 4, 4);
	m_view.SetImageList(images);

	// register object for message filtering and idle updates
	CMessageLoop* pLoop = _Module.GetMessageLoop();
	ATLASSERT(pLoop != NULL);
	pLoop->AddMessageFilter(this);
	pLoop->AddIdleHandler(this);

	CMenuHandle menuMain = GetMenu();
	m_view.SetWindowMenu(menuMain.GetSubMenu(WINDOW_MENU_POSITION));

	if (sizeof(PVOID) == 8) {
		CString text;
		GetWindowText(text);
		text += L" (64 bit)";
		SetWindowText(text);
	}

	InitMenu(GetMenu());
	UIAddMenu(GetMenu());
	// after UIAddMenu: the UI map ignores IDs it doesn't have yet
	UISetCheck(ID_VIEW_TOOLBAR, 1);
	UISetCheck(ID_VIEW_STATUS_BAR, 1);


	if (AppSettings::Get().DarkMode())
		UISetCheck(ID_OPTIONS_DARKMODE, true);

	SetAlwaysOnTop(AppSettings::Get().AlwaysOnTop());

	m_RecentFiles.Set(AppSettings::Get().RecentFiles());
	UpdateRecentFilesMenu();

	// files dropped from Explorer, even when DepWalk runs elevated
	DragAcceptFiles(TRUE);
	for (UINT msg : { UINT(WM_DROPFILES), UINT(WM_COPYDATA), 0x0049u /* WM_COPYGLOBALDATA */ })
		::ChangeWindowMessageFilterEx(m_hWnd, msg, MSGFLT_ALLOW, nullptr);

	UpdateStatusBar();
	return 0;
}

LRESULT CMainFrame::OnDropFiles(UINT /*uMsg*/, WPARAM wParam, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	auto hDrop = reinterpret_cast<HDROP>(wParam);
	std::vector<std::wstring> paths;
	for (UINT i = 0, count = ::DragQueryFile(hDrop, 0xFFFFFFFF, nullptr, 0); i < count; i++) {
		std::wstring path(::DragQueryFile(hDrop, i, nullptr, 0), L'\0');
		::DragQueryFile(hDrop, i, path.data(), (UINT)path.size() + 1);
		paths.push_back(std::move(path));
	}
	// the source waits until DragFinish: release it before any error message box
	::DragFinish(hDrop);
	for (auto& path : paths)
		OpenFile(path.c_str());
	return 0;
}

LRESULT CMainFrame::OnSize(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	UpdateStatusBar();
	bHandled = FALSE;	// the frame lays out its bars and client
	return 0;
}

LRESULT CMainFrame::OnPageActivated(int /*idCtrl*/, LPNMHDR /*pnmh*/, BOOL& /*bHandled*/) {
	// the find box is the frame's: the view coming up takes its text
	if (auto view = ActiveView())
		view->SetFilter(FindText());
	UpdateStatusBar();
	return 0;
}

std::wstring CMainFrame::FindText() const {
	CString text;
	m_FindBox.GetWindowText(text);
	return (PCWSTR)text;
}

void CMainFrame::ClearFind() {
	m_FindBox.SetWindowText(L"");
	// EN_CHANGE does the same; this doesn't depend on its getting here first
	if (auto view = ActiveView())
		view->SetFilter(L"");
}

LRESULT CMainFrame::OnFind(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	m_FindBox.SetFocus();
	m_FindBox.SetSel(0, -1);
	return 0;
}

LRESULT CMainFrame::OnFindNext(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto view = ActiveView();
	if (!view || !view->FindInTree(FindText(), wID == ID_EDIT_FINDNEXT))
		::MessageBeep((UINT)-1);
	return 0;
}

LRESULT CMainFrame::OnFindChanged(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (auto view = ActiveView())
		view->SetFilter(FindText());
	return 0;
}

void CMainFrame::UpdateFindBand() {
	auto dpi = DpiHelper::GetDpi(m_hWnd);
	// the controls' own font, at the frame's DPI
	LOGFONT lf;
	::SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof(lf), &lf, 0, dpi);
	CFont font;
	font.CreateFontIndirect(&lf);
	m_FindBox.SetFont(font);
	if (m_FindFont)
		m_FindFont.DeleteObject();
	m_FindFont.Attach(font.Detach());

	CClientDC dc(m_FindBox);
	auto oldFont = dc.SelectFont(m_FindFont);
	TEXTMETRIC tm;
	dc.GetTextMetrics(&tm);
	dc.SelectFont(oldFont);

	CReBarCtrl rebar(m_hWndToolBar);
	int index = rebar.IdToIndex(ATL_IDW_BAND_FIRST + 1);
	if (index < 0)
		return;
	REBARBANDINFO band{ sizeof(band), RBBIM_CHILDSIZE | RBBIM_IDEALSIZE | RBBIM_STYLE };
	rebar.GetBandInfo(index, &band);
	int width = DpiHelper::Scale(200, dpi);
	band.cyMinChild = tm.tmHeight + DpiHelper::Scale(8, dpi);
	band.cxMinChild = band.cxIdeal = width;
	// no gripper, so it can't be dragged wider (a fixed size band would go to the row's end)
	band.fStyle |= RBBS_NOGRIPPER;
	rebar.SetBandInfo(index, &band);
	CRect borders;
	rebar.GetBandBorders(index, &borders);
	band.fMask = RBBIM_SIZE;
	band.cx = borders.left + width + borders.right;
	rebar.SetBandInfo(index, &band);
	// the filler band after it takes what's left, but not the tool bar's room: that grows back to its buttons
	if (int filler = rebar.IdToIndex(ATL_IDW_BAND_FIRST + 2); filler >= 0)
		rebar.MaximizeBand(filler);
	if (int toolbar = rebar.IdToIndex(ATL_IDW_BAND_FIRST); toolbar >= 0)
		rebar.MaximizeBand(toolbar, TRUE);
}

void CMainFrame::UpdateStatusBar() {
	CStatusBarCtrl status(m_hWndStatusBar);
	if (!status)
		return;
	int page = m_view.GetActivePage();
	auto view = page < 0 ? nullptr : (CView*)m_view.GetPageData(page);
	if (!view) {
		int right = -1;
		status.SetParts(1, &right);
		status.SetText(0, L"Ready");
		return;
	}

	auto& summary = view->GetSummary();
	auto count = [](int n, PCWSTR one, PCWSTR many) {
		CString text;
		text.Format(L"%d %s", n, n == 1 ? one : many);
		return text;
	};
	CString const texts[] = {
		summary.Path.c_str(),
		count(summary.Modules, L"module", L"modules"),
		count(summary.ApiSets, L"API set", L"API sets"),
		count(summary.Missing, L"missing module", L"missing modules"),
		count(summary.UnresolvedFunctions, L"unresolved function", L"unresolved functions"),
		CView::MachineTypeToString(summary.Machine),
	};
	const int panes = _countof(texts);

	// each count's pane fits its text; the file's path gets the rest
	CClientDC dc(status);
	auto oldFont = dc.SelectFont(status.GetFont());
	// the frame's width: on WM_SIZE the status bar hasn't been laid out yet
	CRect rc;
	GetClientRect(&rc);
	int padding = DpiHelper::Scale(16, DpiHelper::GetDpi(m_hWnd));
	int rights[panes];
	int right = rc.right - ::GetSystemMetricsForDpi(SM_CXVSCROLL, DpiHelper::GetDpi(m_hWnd));	// the size grip
	for (int i = panes - 1; i > 0; i--) {
		rights[i] = right;
		CSize size;
		dc.GetTextExtent(texts[i], texts[i].GetLength(), &size);
		right -= size.cx + padding;
	}
	rights[0] = (std::max)(right, 0);
	rights[panes - 1] = -1;
	dc.SelectFont(oldFont);

	status.SetParts(panes, rights);
	for (int i = 0; i < panes; i++)
		status.SetText(i, texts[i]);
}

void CMainFrame::InitMenu(HMENU hMenu) {
	MenuItemData const commands[] = {
		{ ID_EDIT_COPY, IDI_COPY },
		{ ID_FILE_OPEN, IDI_OPEN },
		{ ID_FILE_SAVE, IDI_SAVE },
		{ ID_WINDOW_CLOSE, IDI_WIN_CLOSE },
		{ ID_WINDOW_CLOSE_ALL, IDI_WIN_CLOSEALL },
		{ ID_MODULE_NEXTPROBLEM, IDI_NEXT },
		{ ID_MODULE_PREVIOUSPROBLEM, IDI_PREV },
		{ ID_TREE_GOTOORIGINAL, IDI_GOTO },
		{ ID_TREE_LOCATEMODULE, IDI_LOCATE },
		{ ID_TREE_COLLAPSEALL, IDI_COLLAPSE },
		{ ID_TREE_EXPANDALL, IDI_EXPAND },
		{ ID_MODULE_OPENINNEWTAB, IDI_OPEN },
		{ ID_EDIT_FIND, IDI_FIND },
		{ ID_MODULE_LOCATEINTREE, IDI_LOCATE },
		{ ID_MODULE_OPENFOLDER, IDI_OPEN },
		{ ID_VIEW_REFRESH, IDI_REFRESH },
		{ ID_MODULE_COPYPATH, IDI_COPY },
		{ ID_PROFILE_START, IDI_PROFILE },
		{ ID_PROFILE_STOP, IDI_STOP },
		{ ID_EDIT_FINDFUNCTION, IDI_FUNC },
		{ ID_TOOLS_COMPARE, IDI_COMPARE },
	};

	// menus are drawn at the frame's DPI (context menus too: they're shown over it)
	WTLHelper::InitMenu(hMenu, commands, _countof(commands), DpiHelper::SmallIconSize(m_hWnd));
}

LRESULT CMainFrame::OnDpiChanged(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM lParam, BOOL& /*bHandled*/) {
	auto rc = reinterpret_cast<RECT const*>(lParam);
	SetWindowPos(nullptr, rc, SWP_NOZORDER | SWP_NOACTIVATE);
	// the child windows get WM_DPICHANGED_AFTERPARENT once this returns, and the controls rescale their own fonts then:
	// the app's font and images go in after that
	PostMessage(WM_UPDATE_DPI);
	return 0;
}

LRESULT CMainFrame::OnUpdateDpi(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	auto dpi = DpiHelper::GetDpi(m_hWnd);

	ToolbarHelper::UpdateToolBarImages(m_ToolBar, s_ToolBarButtons, _countof(s_ToolBarButtons));
	UpdateToolBarBand();
	UpdateFindBand();

	InitMenu(GetMenu());
	DrawMenuBar();

	CView::SetAppFont(AppSettings::Get().Font(), dpi);
	SendMessageToDescendants(WM_UPDATE_DPI);
	// after the views: the tabs' icons come from their image lists
	UpdateTabImages();

	UpdateLayout();
	UpdateStatusBar();
	return 0;
}

void CMainFrame::UpdateToolBarBand() {
	// the band keeps the size the tool bar had when it was added
	CReBarCtrl rebar(m_hWndToolBar);
	int index = rebar.IdToIndex(ATL_IDW_BAND_FIRST);
	int count = m_ToolBar.GetButtonCount();
	if (index < 0 || count == 0)
		return;

	CRect rcLast, rcFirst;
	m_ToolBar.GetItemRect(count - 1, &rcLast);
	m_ToolBar.GetItemRect(0, &rcFirst);
	REBARBANDINFO band{ sizeof(band), RBBIM_CHILDSIZE | RBBIM_SIZE | RBBIM_IDEALSIZE };
	rebar.GetBandInfo(index, &band);
	band.cyMinChild = rcLast.Height();
	band.cxMinChild = rcFirst.right;
	band.cx = band.cxIdeal = rcLast.right;
	rebar.SetBandInfo(index, &band);
	// cx counts the band's header too: the ideal width is the buttons', so the find band gets the rest
	rebar.MaximizeBand(index, TRUE);
}

void CMainFrame::UpdateTabImages() {
	int size = DpiHelper::SmallIconSize(m_hWnd);
	CImageList images;
	images.Create(size, size, ILC_COLOR32 | ILC_MASK, m_view.GetPageCount() + 1, 4);
	CImageList old = m_view.SetImageList(images);
	for (int i = 0; i < m_view.GetPageCount(); i++) {
		auto view = (CView*)m_view.GetPageData(i);
		int image = -1;
		if (auto hIcon = view ? view->GetMainIcon() : nullptr) {
			image = images.AddIcon(hIcon);
			::DestroyIcon(hIcon);
		}
		m_view.SetPageImage(i, image);
	}
	if (old)
		old.Destroy();
}

void CMainFrame::SetAlwaysOnTop(bool alwaysOnTop) {
	SetWindowPos(alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
	UISetCheck(ID_OPTIONS_ALWAYSONTOP, alwaysOnTop);
}

void CMainFrame::SaveState() {
	// the views are destroyed after the frame: the active one's layout is the one kept
	if (!m_ReportMode && !CView::s_LayoutSaved) {
		if (auto view = ActiveView())
			view->SaveLayout();
		AppSettings::Get().SaveWindowPosition(m_hWnd, L"MainWindow");
		AppSettings::Get().Save();
	}
	CView::s_LayoutSaved = true;
}

LRESULT CMainFrame::OnClose(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	//
	// Destroying the windows deletes every tree item, and a tree view announces each deletion to accessibility
	// listeners (NotifyWinEvent). With programs that watch window events running (PowerToys, screen readers),
	// that's about half a millisecond an item: seconds for a big tree, whatever its redraw state. Nothing else
	// needs the teardown, so once the settings are saved the process ends, and Windows frees the windows
	// without running the controls' code
	//
	SaveState();
	ShowWindow(SW_HIDE);
	::ExitProcess(0);
}

LRESULT CMainFrame::OnDestroy(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	SaveState();

	// unregister message filtering and idle updates
	CMessageLoop* pLoop = _Module.GetMessageLoop();
	ATLASSERT(pLoop != NULL);
	pLoop->RemoveMessageFilter(this);
	pLoop->RemoveIdleHandler(this);

	bHandled = FALSE;
	return 1;
}

LRESULT CMainFrame::OnFileExit(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	PostMessage(WM_CLOSE);
	return 0;
}

LRESULT CMainFrame::OnFileOpen(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	if (auto path = AskForFile(m_hWnd); !path.empty())
		OpenFile(path.c_str());
	return 0;
}

std::wstring CMainFrame::AskForFile(HWND owner) {
	CSimpleFileDialog dlg(TRUE, nullptr, nullptr, OFN_EXPLORER | OFN_ENABLESIZING,
		L"PE Files\0*.exe;*.dll;*.ocx;*.efi\0All Files\0*.*\0", owner);
	WTLHelper::SuspendHook();
	auto ok = dlg.DoModal() == IDOK;
	WTLHelper::ResumeHook();
	return ok ? dlg.m_szFileName : L"";
}

LRESULT CMainFrame::OnFileSave(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto view = ActiveView();
	if (!view)
		return 0;
	// "<file name without extension>.txt" in the opened file's folder
	auto& path = view->GetSummary().Path;
	WCHAR name[MAX_PATH], folder[MAX_PATH];
	::StringCchCopy(name, _countof(name), ::PathFindFileName(path.c_str()));
	::PathRemoveExtension(name);
	::StringCchCopy(folder, _countof(folder), path.c_str());
	::PathRemoveFileSpec(folder);
	CSimpleFileDialog dlg(FALSE, L"txt", name, OFN_EXPLORER | OFN_ENABLESIZING | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST,
		L"Text Report (*.txt)\0*.txt\0Module List as CSV (*.csv)\0*.csv\0JSON Report (*.json)\0*.json\0", m_hWnd);
	dlg.m_ofn.lpstrInitialDir = folder;
	WTLHelper::SuspendHook();
	auto ok = dlg.DoModal() == IDOK;
	WTLHelper::ResumeHook();
	if (!ok)
		return 0;

	// the extension decides, else the type chosen
	auto ext = ::PathFindExtension(dlg.m_szFileName);
	auto format = CView::ReportFormatOf(dlg.m_szFileName);
	if (format == CView::ReportFormat::Text && _wcsicmp(ext, L".txt") != 0) {
		if (dlg.m_ofn.nFilterIndex == 2)
			format = CView::ReportFormat::Csv;
		else if (dlg.m_ofn.nFilterIndex == 3)
			format = CView::ReportFormat::Json;
	}
	if (!view->SaveReport(dlg.m_szFileName, format)) {
		auto error = ::GetLastError();
		CString text;
		PWSTR message = nullptr;
		if (::FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
			nullptr, error, 0, (PWSTR)&message, 0, nullptr)) {
			text = message;
			::LocalFree(message);
		}
		AtlMessageBox(m_hWnd, std::format(L"Failed to save {}.\n\n{}", dlg.m_szFileName, (PCWSTR)text).c_str(),
			IDR_MAINFRAME, MB_ICONERROR);
	}
	return 0;
}

LRESULT CMainFrame::OnRefresh(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto view = ActiveView();
	if (!view)
		return 0;
	if (!view->Refresh())
		AtlMessageBox(m_hWnd, std::format(L"Failed to open {}.", view->GetSummary().Path).c_str(), IDR_MAINFRAME, MB_ICONERROR);
	// the file's icon and the counts may have changed
	UpdateTabImages();
	UpdateStatusBar();
	return 0;
}

LRESULT CMainFrame::OnSystemInfo(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	CSystemInfoSheet sheet;
	// the size it had when it last closed, for the DPI it had then
	auto& settings = AppSettings::Get();
	if (auto size = settings.GetInts(L"SystemInfoSize"); size.size() == 3 && size[0] > 0 && size[1] > 0)
		sheet.SetSize(CSize(size[0], size[1]), size[2]);
	sheet.DoModal(m_hWnd);
	settings.SetInts(L"SystemInfoSize", { sheet.GetSize().cx, sheet.GetSize().cy, (int)sheet.GetSizeDpi() });
	return 0;
}

LRESULT CMainTabView::OnEraseBkgnd(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	// with no tabs, WM_PAINT paints it all
	if (GetPageCount() > 0)
		bHandled = FALSE;
	return 1;
}

LRESULT CMainTabView::OnPaint(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	if (GetPageCount() > 0) {
		bHandled = FALSE;
		return 0;
	}
	CPaintDC dc(m_hWnd);
	CRect rc;
	GetClientRect(&rc);
	// the views' colors (dark mode gives them its own), and the text halfway to the background
	auto back = ::GetSysColor(COLOR_WINDOW), text = ::GetSysColor(COLOR_WINDOWTEXT);
	dc.FillSolidRect(&rc, back);
	auto mix = [](BYTE a, BYTE b) { return BYTE((a + b) / 2); };
	dc.SetTextColor(RGB(mix(GetRValue(back), GetRValue(text)), mix(GetGValue(back), GetGValue(text)), mix(GetBValue(back), GetBValue(text))));
	dc.SetBkMode(TRANSPARENT);

	LOGFONT lf;
	::SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof(lf), &lf, 0, DpiHelper::GetDpi(m_hWnd));
	lf.lfHeight = lf.lfHeight * 4 / 3;
	CFont font;
	font.CreateFontIndirect(&lf);
	auto old = dc.SelectFont(font);
	dc.DrawText(L"Open a file with File > Open (Ctrl+O), or drop one here", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	dc.SelectFont(old);
	return 0;
}

LRESULT CMainFrame::OnEditCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto page = m_view.GetActivePage();
	if (page >= 0) {
		auto view = (CView*)m_view.GetPageData(page);
		if (view)
			view->CopySelected();
	}
	return 0;
}

LRESULT CMainFrame::OnForwardToView(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto page = m_view.GetActivePage();
	if (page >= 0)
		::SendMessage(m_view.GetPageHWND(page), WM_COMMAND, wID, 0);
	return 0;
}

LRESULT CMainFrame::OnStartProfiling(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto view = ActiveView();
	if (!view || !view->CanProfile())
		return 0;
	CProfileDlg dlg;
	dlg.Program = view->GetSummary().Path;
	dlg.Arguments = view->ProfileArguments();
	dlg.Folder = view->ProfileFolder();
	dlg.Options = view->GetProfileOptions();
	dlg.ClearLog = true;
	if (dlg.DoModal() != IDOK)
		return 0;
	std::wstring error;
	if (!view->StartProfiling(dlg.Arguments, dlg.Folder, dlg.Options, dlg.ClearLog, error) && !error.empty())
		AtlMessageBox(m_hWnd, error.c_str(), IDR_MAINFRAME, MB_ICONERROR);
	return 0;
}

LRESULT CMainFrame::OnFindFunction(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto view = ActiveView();
	if (!view)
		return 0;
	CFindFunctionDlg dlg(*view);
	if (dlg.DoModal() == IDOK)
		view->GoToFunction(dlg.Chosen());
	return 0;
}

LRESULT CMainFrame::OnCompare(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto active = ActiveView();
	if (!active)
		return 0;
	std::vector<CCompareDlg::Tab> tabs;
	int newer = 0;
	for (int i = 0; i < m_view.GetPageCount(); i++) {
		auto view = (CView*)m_view.GetPageData(i);
		if (view == active)
			newer = (int)tabs.size();
		tabs.push_back({ view, view->GetSummary().Path });
	}
	// the tab before the active one, as the older (a file opened later is usually the newer build)
	int older = tabs.size() < 2 ? newer : (newer > 0 ? newer - 1 : 1);
	CCompareDlg dlg(std::move(tabs), older, newer, [this]() -> CView* {
		auto path = AskForFile(::GetActiveWindow());	// the dialog's
		if (path.empty() || !OpenFile(path.c_str()))
			return nullptr;
		return ActiveView();
	});
	if (dlg.DoModal() == IDOK && dlg.GoToView) {
		for (int i = 0; i < m_view.GetPageCount(); i++)
			if (m_view.GetPageData(i) == dlg.GoToView) {
				m_view.SetActivePage(i);
				break;
			}
		dlg.GoToView->SelectModule(dlg.GoToModule);
	}
	return 0;
}

bool CMainFrame::OpenFile(PCWSTR path) {
	auto pView = new CView(this);
	pView->Create(m_view, rcDefault, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0);
	CWaitCursor wait;
	if (!pView->ParseModules(path)) {
		pView->DestroyWindow();
		if (m_ReportMode)
			return false;
		// a stale recent-files entry would just fail again
		if (m_RecentFiles.RemoveFile(path)) {
			AppSettings::Get().RecentFiles(m_RecentFiles.Files());
			UpdateRecentFilesMenu();
		}
		AtlMessageBox(m_hWnd, (PCWSTR)(CString(L"Failed to open ") + path), IDR_MAINFRAME, MB_ICONERROR);
		return false;
	}
	int index = -1;
	if (auto hIcon = pView->GetMainIcon()) {
		index = CImageList(m_view.GetImageList()).AddIcon(hIcon);
		::DestroyIcon(hIcon);
	}
	CString title(path);
	title = title.Mid(title.ReverseFind(L'\\') + 1);
	m_view.AddPage(pView->m_hWnd, title, index, pView);
	if (m_ReportMode)
		return true;

	m_RecentFiles.AddFile(path);
	AppSettings::Get().RecentFiles(m_RecentFiles.Files());
	UpdateRecentFilesMenu();

	return true;
}

void CMainFrame::SetReportMode() {
	ATLASSERT(!m_hWnd);
	m_ReportMode = true;
	CView::s_LayoutSaved = true;	// a view that fails to open saves its layout otherwise
}

int CMainFrame::WriteReport(PCWSTR file, PCWSTR output, std::wstring& message) {
	if (!OpenFile(file) || !ActiveView()) {
		message = std::format(L"Failed to open {}", file);
		return 2;
	}
	auto view = ActiveView();
	if (!view->SaveReport(output, CView::ReportFormatOf(output))) {
		message = std::format(L"Failed to write {}", output);
		return 2;
	}
	auto& summary = view->GetSummary();
	message = std::format(L"Wrote {}: {} modules, {} missing, {} unresolved function{}", output,
		summary.Modules, summary.Missing, summary.UnresolvedFunctions, summary.UnresolvedFunctions == 1 ? L"" : L"s");
	return summary.Missing || summary.UnresolvedFunctions ? 1 : 0;
}

void CMainFrame::UpdateRecentFilesMenu() {
	auto fileMenu = CMenuHandle(GetMenu()).GetSubMenu(0);
	CMenuHandle menu;
	CString text;
	for (int i = 0, count = fileMenu.GetMenuItemCount(); i < count; i++) {
		fileMenu.GetMenuString(i, text.GetBuffer(128), 128, MF_BYPOSITION);
		text.ReleaseBuffer();
		if (text == L"&Recent Files") {
			menu = fileMenu.GetSubMenu(i);
			break;
		}
	}
	ATLASSERT(menu);
	if (!menu)
		return;

	while (menu.DeleteMenu(0, MF_BYPOSITION))
		;

	if (m_RecentFiles.IsEmpty()) {
		menu.AppendMenu(MF_STRING | MF_GRAYED, ID_RECENTFILES_, L"(Empty)");
		return;
	}

	int i = 0;
	for (auto& file : m_RecentFiles.Files())
		menu.AppendMenu(MF_STRING, ATL_IDS_MRU_FILE + i++, file.c_str());
}

LRESULT CMainFrame::OnRecentFile(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	size_t index = wID - ATL_IDS_MRU_FILE;
	if (index >= m_RecentFiles.Files().size())
		return 0;

	// copy: OpenFile reorders the list, which would leave a reference into it dangling
	auto path = m_RecentFiles.Files()[index];
	OpenFile(path.c_str());
	return 0;
}

LRESULT CMainFrame::OnViewToolBar(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	static bool bVisible = TRUE;	// initially visible
	bVisible = !bVisible;
	CReBarCtrl rebar = m_hWndToolBar;
	int nBandIndex = rebar.IdToIndex(ATL_IDW_BAND_FIRST);	// the tool bar is the only band
	rebar.ShowBand(nBandIndex, bVisible);
	UISetCheck(ID_VIEW_TOOLBAR, bVisible);
	UpdateLayout();
	return 0;
}

LRESULT CMainFrame::OnViewStatusBar(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto bVisible = !::IsWindowVisible(m_hWndStatusBar);
	::ShowWindow(m_hWndStatusBar, bVisible ? SW_SHOWNOACTIVATE : SW_HIDE);
	UISetCheck(ID_VIEW_STATUS_BAR, bVisible);
	UpdateLayout();
	return 0;
}

LRESULT CMainFrame::OnAppAbout(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	CAboutDlg dlg;
	dlg.DoModal();
	return 0;
}

LRESULT CMainFrame::OnAboutWindows(WORD, WORD, HWND, BOOL&) {
	std::thread([this]() { ::ShellAbout(m_hWnd, L"Windows", nullptr, nullptr); }).detach();
	return 0;
}

LRESULT CMainFrame::OnWindowClose(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	int nActivePage = m_view.GetActivePage();
	if (nActivePage != -1)
		m_view.RemovePage(nActivePage);
	else
		::MessageBeep((UINT)-1);

	return 0;
}

LRESULT CMainFrame::OnWindowCloseAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	m_view.RemoveAllPages();

	return 0;
}

LRESULT CMainFrame::OnWindowActivate(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	int nPage = wID - ID_WINDOW_TABFIRST;
	m_view.SetActivePage(nPage);

	return 0;
}

LRESULT CMainFrame::OnToggleDarkMode(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto& settings = AppSettings::Get();
	settings.DarkMode(!settings.DarkMode());
	PostMessage(WM_UPDATE_DARKMODE, 0, 0);
	return 0;
}

LRESULT CMainFrame::OnUpdateDarkMode(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	auto& settings = AppSettings::Get();

	WTLHelper::SwitchToMode(settings.DarkMode() ? DarkModeKind::Dark : DarkModeKind::Light, m_hWnd);
	UISetCheck(ID_OPTIONS_DARKMODE, settings.DarkMode());
	InitMenu(GetMenu());
	DrawMenuBar();
	SendMessageToDescendants(WM_UPDATE_DARKMODE);
	SendMessageToDescendants(::RegisterWindowMessage(L"WTLHelperUpdateTheme"));

	return 0;
}

LRESULT CMainFrame::OnAlwaysOnTop(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	auto alwaysOnTop = !(GetExStyle() & WS_EX_TOPMOST);
	SetAlwaysOnTop(alwaysOnTop);
	AppSettings::Get().AlwaysOnTop(alwaysOnTop);
	return 0;
}

LRESULT CMainFrame::OnOptionsFont(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	// the setting is at 96 DPI; the dialog turns heights into point sizes with the screen's LOGPIXELSY, the system DPI
	auto dpi = ::GetDpiForSystem();
	auto lf = AppSettings::Get().Font();
	if (lf.lfFaceName[0] == 0)
		::SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof(lf), &lf, 0, dpi);
	else {
		lf.lfHeight = DpiHelper::Scale(lf.lfHeight, dpi);
		lf.lfWidth = DpiHelper::Scale(lf.lfWidth, dpi);
	}

	CFontDialog dlg(&lf, CF_SCREENFONTS | CF_EFFECTS, nullptr, m_hWnd);
	if (WTLHelper::InvokeFontDialog(dlg)) {
		LOGFONT newFont;
		dlg.GetCurrentFont(&newFont);
		newFont.lfHeight = DpiHelper::Scale(newFont.lfHeight, USER_DEFAULT_SCREEN_DPI, dpi);
		newFont.lfWidth = DpiHelper::Scale(newFont.lfWidth, USER_DEFAULT_SCREEN_DPI, dpi);
		ApplyFont(newFont);
	}
	return 0;
}

LRESULT CMainFrame::OnResetFont(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	ApplyFont(LOGFONT{});
	return 0;
}

void CMainFrame::ApplyFont(LOGFONT const& lf) {
	AppSettings::Get().Font(lf);
	CView::SetAppFont(lf, DpiHelper::GetDpi(m_hWnd));
	SendMessageToDescendants(WM_UPDATE_FONT);
}
