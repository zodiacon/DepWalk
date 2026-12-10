#pragma once

#include <DialogHelper.h>
#include "Profiler.h"

// what to run the program with: its arguments and starting folder, what to log, and whether to clear the log first
class CProfileDlg :
	public CDialogImpl<CProfileDlg>,
	public CDialogHelper<CProfileDlg> {
public:
	enum { IDD = IDD_PROFILE };

	std::wstring Program, Arguments, Folder;
	ProfileOptions Options;
	bool ClearLog{ true };

	BEGIN_MSG_MAP(CProfileDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		COMMAND_ID_HANDLER(IDOK, OnCloseCmd)
		COMMAND_ID_HANDLER(IDCANCEL, OnCloseCmd)
	END_MSG_MAP()

private:
	LRESULT OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
		SetDlgItemText(IDC_PROGRAM, Program.c_str());
		SetDlgItemText(IDC_ARGS, Arguments.c_str());
		SetDlgItemText(IDC_FOLDER, Folder.c_str());
		CheckDlgButton(IDC_CLEARLOG, ClearLog ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(IDC_GETPROCADDRESS, Options.GetProcAddress ? BST_CHECKED : BST_UNCHECKED);
		// a 32-bit DepWalk on a 64-bit Windows can't debug the 64-bit programs a child may be
		bool children = Profiler::CanFollowChildProcesses();
		CheckDlgButton(IDC_CHILDPROCESSES, children && Options.ChildProcesses ? BST_CHECKED : BST_UNCHECKED);
		if (!children) {
			GetDlgItem(IDC_CHILDPROCESSES).EnableWindow(FALSE);
			SetDlgItemText(IDC_CHILDPROCESSES, L"Follow child processes (only in DepWalk64.exe)");
		}
		CenterWindow(GetParent());
		return TRUE;
	}

	LRESULT OnCloseCmd(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
		if (wID == IDOK) {
			CString text;
			GetDlgItemText(IDC_ARGS, text);
			Arguments = text;
			GetDlgItemText(IDC_FOLDER, text);
			Folder = text.Trim();
			if (!Folder.empty() && !::PathIsDirectory(Folder.c_str())) {
				AtlMessageBox(m_hWnd, L"The starting folder doesn't exist.", IDR_MAINFRAME, MB_ICONWARNING);
				GotoDlgCtrl(GetDlgItem(IDC_FOLDER));
				return 0;
			}
			ClearLog = IsDlgButtonChecked(IDC_CLEARLOG) == BST_CHECKED;
			Options.GetProcAddress = IsDlgButtonChecked(IDC_GETPROCADDRESS) == BST_CHECKED;
			if (Profiler::CanFollowChildProcesses())
				Options.ChildProcesses = IsDlgButtonChecked(IDC_CHILDPROCESSES) == BST_CHECKED;
		}
		EndDialog(wID);
		return 0;
	}
};
