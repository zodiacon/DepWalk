#pragma once

#include "resource.h"

//
// Tools > System Information: what DepWalk resolves modules from (the OS, the search folders, the API set schema,
// KnownDLLs and PATH), in groups, with a button that copies it all as text
//
class CSystemInfoDlg :
	public CDialogImpl<CSystemInfoDlg>,
	public CDialogResize<CSystemInfoDlg> {
public:
	enum { IDD = IDD_SYSINFO };

	struct Item {
		int Group;
		std::wstring Name;
		std::wstring Value;
	};

	BEGIN_DLGRESIZE_MAP(CSystemInfoDlg)
		DLGRESIZE_CONTROL(IDC_INFOLIST, DLSZ_SIZE_X | DLSZ_SIZE_Y)
		DLGRESIZE_CONTROL(IDC_COPYINFO, DLSZ_MOVE_Y)
		DLGRESIZE_CONTROL(IDOK, DLSZ_MOVE_X | DLSZ_MOVE_Y)
	END_DLGRESIZE_MAP()

	BEGIN_MSG_MAP(CSystemInfoDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		COMMAND_ID_HANDLER(IDOK, OnCloseCmd)
		COMMAND_ID_HANDLER(IDCANCEL, OnCloseCmd)
		COMMAND_ID_HANDLER(IDC_COPYINFO, OnCopy)
		NOTIFY_HANDLER(IDC_INFOLIST, NM_CUSTOMDRAW, OnListCustomDraw)
		CHAIN_MSG_MAP(CDialogResize<CSystemInfoDlg>)
	END_MSG_MAP()

private:
	static std::vector<Item> Collect();
	static std::vector<std::wstring> const& GroupNames();

	LRESULT OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/);
	LRESULT OnCloseCmd(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	LRESULT OnCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/);
	// dark mode doesn't reach the groups' headers, which stay dark blue: they're drawn here in its colors
	LRESULT OnListCustomDraw(int /*idCtrl*/, LPNMHDR pnmh, BOOL& bHandled);

	std::vector<Item> m_Items;
	CListViewCtrl m_List;
};
