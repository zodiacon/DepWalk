#pragma once

#include <DialogHelper.h>
#include <VirtualListView.h>
#include <SortHelper.h>
#include "View.h"

//
// Searches every import and export of a view's modules by name (or "#ordinal"), as the text is typed. Go To (or a
// double-click) closes it with Chosen set, for CView::GoToFunction
//
class CFindFunctionDlg :
	public CDialogImpl<CFindFunctionDlg>,
	public CDialogResize<CFindFunctionDlg>,
	public CVirtualListView<CFindFunctionDlg>,
	public CDialogHelper<CFindFunctionDlg> {
public:
	enum { IDD = IDD_FINDFUNCTION };

	explicit CFindFunctionDlg(CView const& view) : m_View(view) {}
	CView::FunctionMatch const& Chosen() const {
		return m_Chosen;
	}

	CString GetColumnText(HWND, int row, int col) const {
		if (row >= (int)m_Matches.size())
			return L"";
		auto& m = m_Matches[row];
		switch (GetColumnManager(m_List)->GetColumnTag<Column>(col)) {
			case Column::Name: return m.Name.empty() ? CString(std::format(L"#{}", m.Ordinal).c_str()) : CString(m.Name.c_str());
			case Column::Kind: return KindText(m.Type);
			case Column::Module: return m.Module ? m.Module->Name.c_str() : L"";
			case Column::Importer: return m.Importer ? m.Importer->Name.c_str() : L"";
			case Column::Ordinal: return m.Ordinal ? CString(std::to_wstring(m.Ordinal).c_str()) : CString();
			case Column::Forwarder: return CString(m.Forwarder.c_str());
			case Column::Undecorated: return m.Name.empty() ? CString() : CView::UndecorateName(m.Name.c_str());
		}
		return L"";
	}

	void DoSort(SortInfo const* si) {
		auto tag = GetColumnManager(m_List)->GetColumnTag<Column>(si->SortColumn);
		auto asc = si->SortAscending;
		std::ranges::stable_sort(m_Matches, [&](auto& m1, auto& m2) {
			switch (tag) {
				case Column::Name: return SortHelper::Sort(m1.Name, m2.Name, asc);
				case Column::Kind: return SortHelper::Sort((int)m1.Type, (int)m2.Type, asc);
				case Column::Module: return SortHelper::Sort(m1.Module->Name, m2.Module->Name, asc);
				case Column::Importer: return SortHelper::Sort(m1.Importer ? m1.Importer->Name : L"", m2.Importer ? m2.Importer->Name : L"", asc);
				case Column::Ordinal: return SortHelper::Sort(m1.Ordinal, m2.Ordinal, asc);
				case Column::Forwarder: return SortHelper::Sort(m1.Forwarder, m2.Forwarder, asc);
				case Column::Undecorated: return SortHelper::Sort(CView::UndecorateName(m1.Name.c_str()), CView::UndecorateName(m2.Name.c_str()), asc);
			}
			return false;
		});
	}

	bool OnDoubleClickList(HWND, int row, int, POINT const&) {
		if (row < 0)
			return false;
		Choose(row);
		return true;
	}

	BEGIN_DLGRESIZE_MAP(CFindFunctionDlg)
		DLGRESIZE_CONTROL(IDC_FUNCTEXT, DLSZ_SIZE_X)
		DLGRESIZE_CONTROL(IDC_FINDIMPORTS, DLSZ_MOVE_X)
		DLGRESIZE_CONTROL(IDC_FINDEXPORTS, DLSZ_MOVE_X)
		DLGRESIZE_CONTROL(IDC_COUNT, DLSZ_SIZE_X)
		DLGRESIZE_CONTROL(IDC_RESULTS, DLSZ_SIZE_X | DLSZ_SIZE_Y)
		DLGRESIZE_CONTROL(IDOK, DLSZ_MOVE_X | DLSZ_MOVE_Y)
		DLGRESIZE_CONTROL(IDCANCEL, DLSZ_MOVE_X | DLSZ_MOVE_Y)
	END_DLGRESIZE_MAP()

	BEGIN_MSG_MAP(CFindFunctionDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		MESSAGE_HANDLER(WM_TIMER, OnTimer)
		COMMAND_HANDLER(IDC_FUNCTEXT, EN_CHANGE, OnTextChanged)
		COMMAND_ID_HANDLER(IDC_FINDIMPORTS, OnTextChanged)
		COMMAND_ID_HANDLER(IDC_FINDEXPORTS, OnTextChanged)
		COMMAND_ID_HANDLER(IDOK, OnGoTo)
		COMMAND_ID_HANDLER(IDCANCEL, OnCancel)
		CHAIN_MSG_MAP(CVirtualListView<CFindFunctionDlg>)
		CHAIN_MSG_MAP(CDialogResize<CFindFunctionDlg>)
	END_MSG_MAP()

private:
	enum class Column { Name, Kind, Module, Importer, Ordinal, Forwarder, Undecorated };

	static PCWSTR KindText(CView::FunctionMatch::Kind kind) {
		switch (kind) {
			case CView::FunctionMatch::Kind::Import: return L"Import";
			case CView::FunctionMatch::Kind::DelayImport: return L"Delay-load import";
			case CView::FunctionMatch::Kind::Export: return L"Export";
			case CView::FunctionMatch::Kind::ForwardedExport: return L"Forwarded export";
		}
		return L"";
	}

	LRESULT OnInitDialog(UINT, WPARAM, LPARAM, BOOL&) {
		DlgResize_Init(true, true, WS_THICKFRAME | WS_CLIPCHILDREN);
		SetDialogIcon(IDI_FIND);
		m_List.Attach(GetDlgItem(IDC_RESULTS));
		m_List.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
		auto cm = GetColumnManager(m_List);
		cm->AddColumn(L"Function", LVCFMT_LEFT, 240, Column::Name);
		cm->AddColumn(L"Kind", LVCFMT_LEFT, 110, Column::Kind);
		cm->AddColumn(L"Module", LVCFMT_LEFT, 180, Column::Module);
		cm->AddColumn(L"Imported By", LVCFMT_LEFT, 140, Column::Importer);
		cm->AddColumn(L"Ordinal", LVCFMT_RIGHT, 60, Column::Ordinal);
		cm->AddColumn(L"Forwarded To", LVCFMT_LEFT, 160, Column::Forwarder);
		cm->AddColumn(L"Undecorated Name", LVCFMT_LEFT, 250, Column::Undecorated);
		CheckDlgButton(IDC_FINDIMPORTS, s_Imports ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(IDC_FINDEXPORTS, s_Exports ? BST_CHECKED : BST_UNCHECKED);
		SetDlgItemText(IDC_FUNCTEXT, s_Text.c_str());	// searches, through EN_CHANGE
		Search();
		CEdit edit(GetDlgItem(IDC_FUNCTEXT));
		edit.SetSelAll();
		CenterWindow(GetParent());
		GotoDlgCtrl(edit);
		return FALSE;
	}

	LRESULT OnTextChanged(WORD, WORD, HWND, BOOL&) {
		// typing quickly searches once
		SetTimer(1, 250);
		return 0;
	}

	LRESULT OnTimer(UINT, WPARAM id, LPARAM, BOOL& handled) {
		if (id != 1) {
			handled = FALSE;
			return 0;
		}
		KillTimer(1);
		Search();
		return 0;
	}

	void Search() {
		CString text;
		GetDlgItemText(IDC_FUNCTEXT, text);
		s_Text = text.Trim();
		s_Imports = IsDlgButtonChecked(IDC_FINDIMPORTS) == BST_CHECKED;
		s_Exports = IsDlgButtonChecked(IDC_FINDEXPORTS) == BST_CHECKED;
		CWaitCursor wait;
		m_Matches = m_View.FindFunctions(s_Text, s_Imports, s_Exports);
		ClearSort();
		// by name, then kind, module and importer
		std::ranges::sort(m_Matches, [](auto& m1, auto& m2) {
			if (m1.Name != m2.Name)
				return m1.Name < m2.Name;
			if (m1.Type != m2.Type)
				return m1.Type < m2.Type;
			if (auto c = _wcsicmp(m1.Module->Name.c_str(), m2.Module->Name.c_str()); c != 0)
				return c < 0;
			return _wcsicmp(m1.Importer ? m1.Importer->Name.c_str() : L"", m2.Importer ? m2.Importer->Name.c_str() : L"") < 0;
		});
		m_List.SetItemCount((int)m_Matches.size());
		m_List.Invalidate();
		if (!m_Matches.empty())
			m_List.SetItemState(0, LVIS_FOCUSED, LVIS_FOCUSED);
		SetDlgItemText(IDC_COUNT, s_Text.empty() ? L"Type part of a function's name, or #ordinal" :
			std::format(L"{:L} {}", m_Matches.size(), m_Matches.size() == 1 ? L"match" : L"matches").c_str());
	}

	void Choose(int row) {
		m_Chosen = m_Matches[row];
		EndDialog(IDOK);
	}

	LRESULT OnGoTo(WORD, WORD, HWND, BOOL&) {
		if (KillTimer(1))
			Search();	// Enter right after typing: the search that was due
		int row = m_List.GetNextItem(-1, LVNI_SELECTED);
		if (row < 0 && !m_Matches.empty())
			row = 0;
		if (row >= 0)
			Choose(row);
		return 0;
	}

	LRESULT OnCancel(WORD, WORD, HWND, BOOL&) {
		EndDialog(IDCANCEL);
		return 0;
	}

	CView const& m_View;
	CListViewCtrl m_List;
	std::vector<CView::FunctionMatch> m_Matches;
	CView::FunctionMatch m_Chosen{};
	// kept for the next time
	inline static std::wstring s_Text;
	inline static bool s_Imports{ true }, s_Exports{ true };
};
