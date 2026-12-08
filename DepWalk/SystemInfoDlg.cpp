#include "pch.h"
#include "SystemInfoDlg.h"
#include "ApiSets.h"
#include "FileDetails.h"
#include "ModuleResolver.h"
#include "View.h"
#include <ClipboardHelper.h>
#include <DpiHelper.h>
#include <winternl.h>

#pragma comment(lib, "ntdll")

extern "C" NTSTATUS NTAPI RtlGetVersion(PRTL_OSVERSIONINFOW info);

namespace {
	std::wstring RegistryString(HKEY root, PCWSTR path, PCWSTR name) {
		WCHAR value[256]{};
		DWORD size = sizeof(value) - sizeof(WCHAR);
		if (::RegGetValue(root, path, name, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
			return {};
		return value;
	}

	std::optional<DWORD> RegistryDword(HKEY root, PCWSTR path, PCWSTR name) {
		DWORD value = 0, size = sizeof(value);
		if (::RegGetValue(root, path, name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
			return {};
		return value;
	}

	bool IsElevated() {
		HANDLE hToken;
		if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &hToken))
			return false;
		TOKEN_ELEVATION elevation{};
		DWORD size;
		bool elevated = ::GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
		::CloseHandle(hToken);
		return elevated;
	}

	WORD OwnMachine() {
#if defined(_M_ARM64)
		return IMAGE_FILE_MACHINE_ARM64;
#elif defined(_M_X64)
		return IMAGE_FILE_MACHINE_AMD64;
#else
		return IMAGE_FILE_MACHINE_I386;
#endif
	}
}

//
// a page
//
CInfoPage::CInfoPage(PCWSTR title, PCWSTR nameColumn, PCWSTR valueColumn) :
	CPropertyPageImpl<CInfoPage>(title), m_NameColumn(nameColumn), m_ValueColumn(valueColumn) {
}

LRESULT CInfoPage::OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	// no gripper: the sheet has its own
	DlgResize_Init(false, false, WS_CHILD | WS_CLIPCHILDREN);

	m_List.Attach(GetDlgItem(IDC_INFOLIST));
	m_List.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
	m_List.InsertColumn(0, m_NameColumn, LVCFMT_LEFT, DpiHelper::Scale(240, m_hWnd));
	m_List.InsertColumn(1, m_ValueColumn, LVCFMT_LEFT, DpiHelper::Scale(360, m_hWnd));
	int row = 0;
	for (auto& item : Rows) {
		int index = m_List.InsertItem(row++, item.Name.c_str());
		m_List.SetItemText(index, 1, item.Value.c_str());
	}
	// each column as wide as its widest text, the header's included (LVSCW_AUTOSIZE_USEHEADER can't tell: for the
	// last column it fills the rest of the list)
	int padding = DpiHelper::Scale(12, m_hWnd);
	auto fit = [&](int column, PCWSTR header) {
		m_List.SetColumnWidth(column, LVSCW_AUTOSIZE);
		int width = (std::max)(m_List.GetColumnWidth(column), m_List.GetStringWidth(header) + padding) + padding;
		m_List.SetColumnWidth(column, width);
		return width;
	};
	fit(0, m_NameColumn);
	m_ValueWidth = fit(1, m_ValueColumn);
	FillValueColumn();
	PostMessage(WM_FILLCOLUMN);
	return TRUE;
}

LRESULT CInfoPage::OnPageSize(UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL& bHandled) {
	// the controls first, then the column for the list's new width
	auto result = CDialogResize<CInfoPage>::OnSize(uMsg, wParam, lParam, bHandled);
	FillValueColumn();
	return result;
}

LRESULT CInfoPage::OnFillColumn(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	FillValueColumn();
	return 0;
}

BOOL CInfoPage::OnSetActive() {
	FillValueColumn();
	return TRUE;
}

void CInfoPage::FillValueColumn() {
	if (!m_List || m_ValueWidth == 0)
		return;
	CRect rc;
	m_List.GetClientRect(&rc);
	m_List.SetColumnWidth(1, (std::max)(m_ValueWidth, rc.Width() - m_List.GetColumnWidth(0)));
}

LRESULT CInfoPage::OnCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	// the sheet has all the pages
	GetParent().SendMessage(WM_COMMAND, IDC_COPYINFO);
	return 0;
}

//
// the sheet
//
CSystemInfoSheet::CSystemInfoSheet() : CResizablePropertySheetImpl<CSystemInfoSheet>(L"System Information") {
	m_psh.dwFlags |= PSH_NOAPPLYNOW | PSH_NOCONTEXTHELP;
	m_Pages.push_back(std::make_unique<CInfoPage>(L"Windows", L"Item", L"Value"));
	m_Pages.push_back(std::make_unique<CInfoPage>(L"DepWalk", L"Item", L"Value"));
	m_Pages.push_back(std::make_unique<CInfoPage>(L"Search Folders", L"Item", L"Folder"));
	m_Pages.push_back(std::make_unique<CInfoPage>(L"API Sets", L"Item", L"Value"));
	m_Pages.push_back(std::make_unique<CInfoPage>(L"KnownDLLs", L"Name", L"Processes"));
	m_Pages.push_back(std::make_unique<CInfoPage>(L"PATH", L"Folder", L"Status"));
	ATLASSERT(m_Pages.size() == PageCount);
	Collect();
	for (auto& page : m_Pages)
		AddPage(*page);
}

void CSystemInfoSheet::OnSheetInitialized() {
	CResizablePropertySheetImpl<CSystemInfoSheet>::OnSheetInitialized();
	// nothing to apply or cancel: one Close button (Esc still closes it)
	GetDlgItem(IDCANCEL).ShowWindow(SW_HIDE);
	GetDlgItem(IDOK).SetWindowText(L"Close");
}

void CSystemInfoSheet::Collect() {
	auto add = [&](Page page, std::wstring name, std::wstring value = {}) {
		m_Pages[page]->Rows.push_back({ std::move(name), std::move(value) });
	};

	// Windows: GetVersionEx can be told less, RtlGetVersion can't
	PCWSTR currentVersion = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
	RTL_OSVERSIONINFOW os{ sizeof(os) };
	RtlGetVersion(&os);
	auto product = RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"ProductName");
	// Windows 11 keeps Windows 10's product name
	if (os.dwBuildNumber >= 22000 && product.starts_with(L"Windows 10"))
		product.replace(0, 10, L"Windows 11");
	add(PageWindows, L"Product", product);
	add(PageWindows, L"Edition", RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"EditionID"));
	add(PageWindows, L"Release", RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"DisplayVersion"));
	auto ubr = RegistryDword(HKEY_LOCAL_MACHINE, currentVersion, L"UBR");
	add(PageWindows, L"Version", std::format(L"{}.{}.{}.{}", os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber, ubr.value_or(0)));
	USHORT processMachine = 0, nativeMachine = 0;
	if (::IsWow64Process2(::GetCurrentProcess(), &processMachine, &nativeMachine))
		add(PageWindows, L"Architecture", CView::MachineTypeToString(nativeMachine));

	// DepWalk itself
	WCHAR path[MAX_PATH];
	::GetModuleFileName(nullptr, path, _countof(path));
	add(PageDepWalk, L"Version", VersionDetails::VersionText(ReadVersionDetails(path).FileVersion));
	add(PageDepWalk, L"Architecture", CView::MachineTypeToString(OwnMachine()));
	add(PageDepWalk, L"Elevated", IsElevated() ? L"Yes" : L"No");
	add(PageDepWalk, L"Path", path);

	// the folders the loader searches, besides the image's own and PATH
	WCHAR dir[MAX_PATH];
	std::wstring windows = ::GetSystemWindowsDirectory(dir, _countof(dir)) ? dir : L"";
	add(PageFolders, L"Windows directory", windows);
	if (::GetSystemDirectory(dir, _countof(dir)))
		add(PageFolders, L"System directory", dir);
	if (::GetSystemWow64Directory(dir, _countof(dir)))
		add(PageFolders, L"System directory (32-bit processes)", dir);
	add(PageFolders, L"16-bit system directory", windows + L"\\System");
	auto safeSearch = RegistryDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager", L"SafeDllSearchMode");
	add(PageFolders, L"Safe DLL search mode", safeSearch.value_or(1) ? L"On (the current directory comes after the system folders)" : L"Off");

	// API sets
	auto version = ApiSetSchemaVersion();
	add(PageApiSets, L"Schema version", version ? std::to_wstring(version) : L"(none)");
	add(PageApiSets, L"Supported", IsApiSetSchemaSupported() ? L"Yes" : L"No (DepWalk reads version 6, Windows 10 and later)");
	if (auto count = ApiSetContractCount())
		add(PageApiSets, L"Contracts", std::to_wstring(count));

	// KnownDLLs: the native list, and on a 64-bit system the 32-bit one; a name in both is listed once
	bool wow = nativeMachine != IMAGE_FILE_MACHINE_I386 && nativeMachine != IMAGE_FILE_MACHINE_UNKNOWN;
	auto& native = ModuleResolver::KnownDlls(false);
	ModuleResolver::NameSet all(native.begin(), native.end());
	ModuleResolver::NameSet const* wow32 = nullptr;
	if (wow) {
		wow32 = &ModuleResolver::KnownDlls(true);
		all.insert(wow32->begin(), wow32->end());
	}
	for (auto& name : all) {
		bool inNative = native.contains(name), inWow = wow32 && wow32->contains(name);
		add(PageKnownDlls, name, !wow ? L"All" : inNative && inWow ? L"64-bit and 32-bit" : inNative ? L"64-bit" : L"32-bit");
	}

	// PATH, as DepWalk's process has it (the resolver searches the same)
	auto size = ::GetEnvironmentVariable(L"PATH", nullptr, 0);
	std::wstring pathVar(size, L'\0');
	pathVar.resize(::GetEnvironmentVariable(L"PATH", pathVar.data(), size));
	for (size_t start = 0; start <= pathVar.size();) {
		auto end = pathVar.find(L';', start);
		if (end == std::wstring::npos)
			end = pathVar.size();
		auto entry = pathVar.substr(start, end - start);
		if (!entry.empty()) {
			auto attributes = ::GetFileAttributes(entry.c_str());
			add(PagePath, entry, attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) ? L"" : L"Not found");
		}
		start = end + 1;
	}
}

LRESULT CSystemInfoSheet::OnCopyAll(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	std::wstring text;
	for (auto& page : m_Pages) {
		if (!text.empty())
			text += L"\r\n";
		text += std::wstring(page->m_psp.pszTitle) + L"\r\n";
		for (auto& row : page->Rows) {
			text += L"    " + row.Name;
			if (!row.Value.empty())
				text += L": " + row.Value;
			text += L"\r\n";
		}
	}
	ClipboardHelper::CopyText(m_hWnd, text.c_str());
	return 0;
}
