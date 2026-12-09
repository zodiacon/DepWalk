#pragma once

#include <DialogHelper.h>
#include <VirtualListView.h>
#include <SortHelper.h>
#include <ClipboardHelper.h>
#include "Compare.h"
#include "View.h"

//
// Compares two open tabs (older and newer) and lists how they differ. Browse opens a file in a new tab to compare.
// A double-click (or Go To) closes it with the module to select (GoToView, GoToModule): the newer tab's, or the
// older one's for a module that was removed
//
class CCompareDlg :
	public CDialogImpl<CCompareDlg>,
	public CDialogResize<CCompareDlg>,
	public CVirtualListView<CCompareDlg>,
	public CDialogHelper<CCompareDlg> {
public:
	enum { IDD = IDD_COMPARE };

	struct Tab {
		CView* View;
		std::wstring Path;
	};
	// browse: opens a file in a new tab and returns its view (nullptr: canceled or failed)
	CCompareDlg(std::vector<Tab> tabs, int older, int newer, std::function<CView* ()> browse) :
		m_Tabs(std::move(tabs)), m_Older(older), m_Newer(newer), m_Browse(std::move(browse)) {}

	CView* GoToView{};
	ModuleInfo const* GoToModule{};

	CString GetColumnText(HWND, int row, int col) const {
		if (row >= (int)m_Diffs.size())
			return L"";
		auto& d = m_Diffs[row];
		switch (GetColumnManager(m_List)->GetColumnTag<Column>(col)) {
			case Column::Module: return d.Module.c_str();
			case Column::Change: return Difference::KindText(d.Type);
			case Column::Details: return d.Details.c_str();
		}
		return L"";
	}

	void DoSort(SortInfo const* si) {
		auto tag = GetColumnManager(m_List)->GetColumnTag<Column>(si->SortColumn);
		auto asc = si->SortAscending;
		std::ranges::stable_sort(m_Diffs, [&](auto& d1, auto& d2) {
			switch (tag) {
				case Column::Module: return SortHelper::Sort(d1.Module, d2.Module, asc);
				case Column::Change: return SortHelper::Sort((int)d1.Type, (int)d2.Type, asc);
				case Column::Details: return SortHelper::Sort(d1.Details, d2.Details, asc);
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

	BEGIN_DLGRESIZE_MAP(CCompareDlg)
		DLGRESIZE_CONTROL(IDC_OLDER, DLSZ_SIZE_X)
		DLGRESIZE_CONTROL(IDC_NEWER, DLSZ_SIZE_X)
		DLGRESIZE_CONTROL(IDC_BROWSE, DLSZ_MOVE_X)
		DLGRESIZE_CONTROL(IDC_SWAP, DLSZ_MOVE_X)
		DLGRESIZE_CONTROL(IDC_COUNT, DLSZ_SIZE_X)
		DLGRESIZE_CONTROL(IDC_RESULTS, DLSZ_SIZE_X | DLSZ_SIZE_Y)
		DLGRESIZE_CONTROL(IDC_COPYINFO, DLSZ_MOVE_Y)
		DLGRESIZE_CONTROL(IDOK, DLSZ_MOVE_X | DLSZ_MOVE_Y)
		DLGRESIZE_CONTROL(IDCANCEL, DLSZ_MOVE_X | DLSZ_MOVE_Y)
	END_DLGRESIZE_MAP()

	BEGIN_MSG_MAP(CCompareDlg)
		MESSAGE_HANDLER(WM_INITDIALOG, OnInitDialog)
		COMMAND_HANDLER(IDC_OLDER, CBN_SELCHANGE, OnSelChange)
		COMMAND_HANDLER(IDC_NEWER, CBN_SELCHANGE, OnSelChange)
		COMMAND_ID_HANDLER(IDC_BROWSE, OnBrowse)
		COMMAND_ID_HANDLER(IDC_SWAP, OnSwap)
		COMMAND_ID_HANDLER(IDC_COPYINFO, OnCopyAll)
		COMMAND_ID_HANDLER(IDOK, OnGoTo)
		COMMAND_ID_HANDLER(IDCANCEL, OnCancel)
		CHAIN_MSG_MAP(CVirtualListView<CCompareDlg>)
		CHAIN_MSG_MAP(CDialogResize<CCompareDlg>)
	END_MSG_MAP()

private:
	enum class Column { Module, Change, Details };

	LRESULT OnInitDialog(UINT, WPARAM, LPARAM, BOOL&) {
		DlgResize_Init(true, true, WS_THICKFRAME | WS_CLIPCHILDREN);
		SetDialogIcon(IDI_COMPARE);
		m_List.Attach(GetDlgItem(IDC_RESULTS));
		m_List.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
		auto cm = GetColumnManager(m_List);
		cm->AddColumn(L"Module", LVCFMT_LEFT, 200, Column::Module);
		cm->AddColumn(L"Change", LVCFMT_LEFT, 120, Column::Change);
		cm->AddColumn(L"Details", LVCFMT_LEFT, 520, Column::Details);
		FillCombos();
		CenterWindow(GetParent());
		Compare();
		return TRUE;
	}

	void FillCombos() {
		for (auto [id, sel] : { std::pair{ IDC_OLDER, m_Older }, { IDC_NEWER, m_Newer } }) {
			CComboBox combo(GetDlgItem(id));
			combo.ResetContent();
			for (auto& tab : m_Tabs)
				combo.AddString(tab.Path.c_str());
			combo.SetCurSel(sel);
		}
	}

	void Compare() {
		m_Diffs.clear();
		ClearSort();
		if (m_Older == m_Newer) {
			SetDlgItemText(IDC_COUNT, m_Tabs.size() < 2 ? L"Open another file to compare with (Browse...)" :
				L"Choose two different tabs");
		}
		else {
			CWaitCursor wait;
			m_Diffs = CompareViews(*m_Tabs[m_Older].View, *m_Tabs[m_Newer].View);
			int modules[3]{}, functions = 0;
			for (auto& d : m_Diffs) {
				switch (d.Type) {
					case Difference::Kind::ModuleAdded: modules[0]++; break;
					case Difference::Kind::ModuleRemoved: modules[1]++; break;
					case Difference::Kind::ModuleChanged: modules[2]++; break;
					default: functions++; break;
				}
			}
			SetDlgItemText(IDC_COUNT, m_Diffs.empty() ? L"No differences" :
				std::format(L"{} modules added, {} removed, {} changes to modules, {:L} functions added or removed",
					modules[0], modules[1], modules[2], functions).c_str());
		}
		m_List.SetItemCount((int)m_Diffs.size());
		m_List.Invalidate();
	}

	LRESULT OnSelChange(WORD, WORD, HWND, BOOL&) {
		m_Older = CComboBox(GetDlgItem(IDC_OLDER)).GetCurSel();
		m_Newer = CComboBox(GetDlgItem(IDC_NEWER)).GetCurSel();
		Compare();
		return 0;
	}

	LRESULT OnBrowse(WORD, WORD, HWND, BOOL&) {
		auto view = m_Browse();
		if (!view)
			return 0;
		m_Tabs.push_back({ view, view->GetSummary().Path });
		// the file opened is usually the older one, to compare the current tab with
		m_Older = (int)m_Tabs.size() - 1;
		FillCombos();
		Compare();
		return 0;
	}

	LRESULT OnSwap(WORD, WORD, HWND, BOOL&) {
		std::swap(m_Older, m_Newer);
		FillCombos();
		Compare();
		return 0;
	}

	LRESULT OnCopyAll(WORD, WORD, HWND, BOOL&) {
		std::wstring text;
		if (m_Older != m_Newer)
			text = std::format(L"Older: {}\r\nNewer: {}\r\n\r\n", m_Tabs[m_Older].Path, m_Tabs[m_Newer].Path);
		for (auto& d : m_Diffs)
			text += std::format(L"{}\t{}\t{}\r\n", d.Module, Difference::KindText(d.Type), d.Details);
		ClipboardHelper::CopyText(m_hWnd, text.c_str());
		return 0;
	}

	void Choose(int row) {
		auto& d = m_Diffs[row];
		GoToView = d.New ? m_Tabs[m_Newer].View : m_Tabs[m_Older].View;
		GoToModule = d.New ? d.New : d.Old;
		EndDialog(IDOK);
	}

	LRESULT OnGoTo(WORD, WORD, HWND, BOOL&) {
		if (int row = m_List.GetNextItem(-1, LVNI_SELECTED); row >= 0)
			Choose(row);
		return 0;
	}

	LRESULT OnCancel(WORD, WORD, HWND, BOOL&) {
		EndDialog(IDCANCEL);
		return 0;
	}

	std::vector<Tab> m_Tabs;
	int m_Older, m_Newer;
	std::function<CView* ()> m_Browse;
	CListViewCtrl m_List;
	std::vector<Difference> m_Diffs;
};
