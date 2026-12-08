#include "pch.h"
#include "resource.h"
#include "AboutDlg.h"
#include "View.h"
#include "MainFrm.h"
#include "AppSettings.h"
#include <ToolbarHelper.h>
#include <thread>

const int WINDOW_MENU_POSITION = 6;

static ToolBarButtonInfo const s_ToolBarButtons[] = {
	{ ID_FILE_OPEN, IDI_OPEN },
	{ 0 },
	{ ID_EDIT_COPY, IDI_COPY },
};

BOOL CMainFrame::PreTranslateMessage(MSG* pMsg) {
	if (CFrameWindowImpl<CMainFrame>::PreTranslateMessage(pMsg))
		return TRUE;

	return m_view.PreTranslateMessage(pMsg);
}

BOOL CMainFrame::OnIdle() {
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

	CreateSimpleStatusBar();

	m_view.m_bTabCloseButton = FALSE;
	m_hWndClient = m_view.Create(m_hWnd, rcDefault, nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
	int iconSize = DpiHelper::SmallIconSize(m_hWnd);
	CImageList images;
	images.Create(iconSize, iconSize, ILC_COLOR32 | ILC_MASK, 4, 4);
	m_view.SetImageList(images);

	UISetCheck(ID_VIEW_TOOLBAR, 1);
	UISetCheck(ID_VIEW_STATUS_BAR, 1);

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

	// not implemented yet
	UIEnable(ID_FILE_SAVE, false);
	UIEnable(ID_FILE_SAVE_AS, false);
	UIEnable(ID_TOOLS_SYSTEMINFORMATION, false);

	if (AppSettings::Get().DarkMode())
		UISetCheck(ID_OPTIONS_DARKMODE, true);

	SetAlwaysOnTop(AppSettings::Get().AlwaysOnTop());

	m_RecentFiles.Set(AppSettings::Get().RecentFiles());
	UpdateRecentFilesMenu();

	return 0;
}

void CMainFrame::InitMenu(HMENU hMenu) {
	MenuItemData const commands[] = {
		{ ID_EDIT_COPY, IDI_COPY },
		{ ID_FILE_OPEN, IDI_OPEN },
		{ ID_FILE_SAVE, IDI_SAVE },
		{ ID_WINDOW_CLOSE, IDI_WIN_CLOSE },
		{ ID_WINDOW_CLOSE_ALL, IDI_WIN_CLOSEALL },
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

	InitMenu(GetMenu());
	DrawMenuBar();

	CView::SetAppFont(AppSettings::Get().Font(), dpi);
	SendMessageToDescendants(WM_UPDATE_DPI);
	// after the views: the tabs' icons come from their image lists
	UpdateTabImages();

	UpdateLayout();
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

LRESULT CMainFrame::OnDestroy(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& bHandled) {
	AppSettings::Get().Save();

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
	CSimpleFileDialog dlg(TRUE, nullptr, nullptr, OFN_EXPLORER | OFN_ENABLESIZING,
		L"PE Files\0*.exe;*.dll;*.ocx;*.efi\0All Files\0*.*\0", m_hWnd);
	WTLHelper::SuspendHook();
	auto ok = dlg.DoModal() == IDOK;
	WTLHelper::ResumeHook();
	if (ok)
		OpenFile(dlg.m_szFileName);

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

bool CMainFrame::OpenFile(PCWSTR path) {
	auto pView = new CView(this);
	pView->Create(m_view, rcDefault, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0);
	CWaitCursor wait;
	if (!pView->ParseModules(path)) {
		pView->DestroyWindow();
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

	m_RecentFiles.AddFile(path);
	AppSettings::Get().RecentFiles(m_RecentFiles.Files());
	UpdateRecentFilesMenu();

	return true;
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
