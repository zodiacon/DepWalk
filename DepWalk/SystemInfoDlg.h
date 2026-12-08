#pragma once

#include "resource.h"
#include <ResizablePropertySheet.h>

//
// Tools > System Information: what DepWalk resolves modules from (the OS, the search folders, the API set schema,
// KnownDLLs and PATH), a tab each, in a sheet the user can resize. Copy All on any page copies every page as text.
//

// a page: a list of rows with two columns, which fills the page
class CInfoPage :
	public CPropertyPageImpl<CInfoPage>,
	public CDialogResize<CInfoPage> {
public:
	enum { IDD = IDD_INFOPAGE };

	struct Row {
		std::wstring Name;
		std::wstring Value;
	};

	// the strings must outlive the page (the sheet keeps the title's pointer)
	CInfoPage(PCWSTR title, PCWSTR nameColumn, PCWSTR valueColumn);

	std::vector<Row> Rows;

	BOOL OnSetActive();

	BEGIN_DLGRESIZE_MAP(CInfoPage)
		DLGRESIZE_CONTROL(IDC_INFOLIST, DLSZ_SIZE_X | DLSZ_SIZE_Y)
		DLGRESIZE_CONTROL(IDC_COPYINFO, DLSZ_MOVE_Y)
	END_DLGRESIZE_MAP()

	BEGIN_MSG_MAP(CInfoPage)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		COMMAND_ID_HANDLER(IDC_COPYINFO, OnCopy)
		MESSAGE_HANDLER(WM_SIZE, OnPageSize)
		MESSAGE_HANDLER(WM_FILLCOLUMN, OnFillColumn)
		CHAIN_MSG_MAP(CDialogResize<CInfoPage>)
		CHAIN_MSG_MAP(CPropertyPageImpl<CInfoPage>)
	END_MSG_MAP()

private:
	LRESULT OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnPageSize(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled);
	// posted from WM_INITDIALOG: dark mode changes the list's border (and so its client width) when it themes the
	// sheet, after the pages were made and the first one activated
	static constexpr UINT WM_FILLCOLUMN = WM_APP + 1;
	LRESULT OnFillColumn(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	// the value column fills the list's width (or is as wide as its widest value, if that's wider)
	void FillValueColumn();

	PCWSTR m_NameColumn, m_ValueColumn;
	CListViewCtrl m_List;
	int m_ValueWidth{ 0 };
};

class CSystemInfoSheet : public CResizablePropertySheetImpl<CSystemInfoSheet> {
public:
	CSystemInfoSheet();

	BEGIN_MSG_MAP(CSystemInfoSheet)
		COMMAND_ID_HANDLER(IDC_COPYINFO, OnCopyAll)
		CHAIN_MSG_MAP(CResizablePropertySheetImpl<CSystemInfoSheet>)
	END_MSG_MAP()

	void OnSheetInitialized();

private:
	enum Page { PageWindows, PageDepWalk, PageFolders, PageApiSets, PageKnownDlls, PagePath, PageCount };

	void Collect();
	LRESULT OnCopyAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);

	std::vector<std::unique_ptr<CInfoPage>> m_Pages;
};
