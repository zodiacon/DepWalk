#include "pch.h"
#include "SystemInfoDlg.h"
#include "ApiSets.h"
#include "FileDetails.h"
#include "ModuleResolver.h"
#include "View.h"
#include <ClipboardHelper.h>
#include <DpiHelper.h>
#include <WTLHelper.h>
#include <winternl.h>

#pragma comment(lib, "ntdll")

extern "C" NTSTATUS NTAPI RtlGetVersion(PRTL_OSVERSIONINFOW info);

namespace {
	enum Group { GroupWindows, GroupDepWalk, GroupFolders, GroupApiSets, GroupKnownDlls, GroupKnownDlls32, GroupPath };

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

std::vector<std::wstring> const& CSystemInfoDlg::GroupNames() {
	static std::vector<std::wstring> const names = {
		L"Windows", L"DepWalk", L"Search Folders", L"API Set Schema", L"KnownDLLs", L"KnownDLLs (32-bit processes)", L"PATH",
	};
	return names;
}

std::vector<CSystemInfoDlg::Item> CSystemInfoDlg::Collect() {
	std::vector<Item> items;
	auto add = [&](int group, std::wstring name, std::wstring value = {}) {
		items.push_back({ group, std::move(name), std::move(value) });
	};

	// Windows: GetVersionEx can be told less, RtlGetVersion can't
	PCWSTR currentVersion = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
	RTL_OSVERSIONINFOW os{ sizeof(os) };
	RtlGetVersion(&os);
	auto product = RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"ProductName");
	// Windows 11 keeps Windows 10's product name
	if (os.dwBuildNumber >= 22000 && product.starts_with(L"Windows 10"))
		product.replace(0, 10, L"Windows 11");
	add(GroupWindows, L"Product", product);
	add(GroupWindows, L"Edition", RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"EditionID"));
	add(GroupWindows, L"Release", RegistryString(HKEY_LOCAL_MACHINE, currentVersion, L"DisplayVersion"));
	auto ubr = RegistryDword(HKEY_LOCAL_MACHINE, currentVersion, L"UBR");
	add(GroupWindows, L"Version", std::format(L"{}.{}.{}.{}", os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber, ubr.value_or(0)));
	USHORT processMachine = 0, nativeMachine = 0;
	if (::IsWow64Process2(::GetCurrentProcess(), &processMachine, &nativeMachine))
		add(GroupWindows, L"Architecture", CView::MachineTypeToString(nativeMachine));

	// DepWalk itself
	WCHAR path[MAX_PATH];
	::GetModuleFileName(nullptr, path, _countof(path));
	add(GroupDepWalk, L"Version", VersionDetails::VersionText(ReadVersionDetails(path).FileVersion));
	add(GroupDepWalk, L"Architecture", CView::MachineTypeToString(OwnMachine()));
	add(GroupDepWalk, L"Elevated", IsElevated() ? L"Yes" : L"No");
	add(GroupDepWalk, L"Path", path);

	// the folders the loader searches, besides the image's own and PATH
	WCHAR dir[MAX_PATH];
	std::wstring windows = ::GetSystemWindowsDirectory(dir, _countof(dir)) ? dir : L"";
	add(GroupFolders, L"Windows directory", windows);
	if (::GetSystemDirectory(dir, _countof(dir)))
		add(GroupFolders, L"System directory", dir);
	if (::GetSystemWow64Directory(dir, _countof(dir)))
		add(GroupFolders, L"System directory (32-bit processes)", dir);
	add(GroupFolders, L"16-bit system directory", windows + L"\\System");
	auto safeSearch = RegistryDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager", L"SafeDllSearchMode");
	add(GroupFolders, L"Safe DLL search mode", safeSearch.value_or(1) ? L"On (the current directory comes after the system folders)" : L"Off");

	// API sets
	auto version = ApiSetSchemaVersion();
	add(GroupApiSets, L"Schema version", version ? std::to_wstring(version) : L"(none)");
	add(GroupApiSets, L"Supported", IsApiSetSchemaSupported() ? L"Yes" : L"No (DepWalk reads version 6, Windows 10 and later)");
	if (auto count = ApiSetContractCount())
		add(GroupApiSets, L"Contracts", std::to_wstring(count));

	// KnownDLLs: the native list, and the 32-bit one on a 64-bit system
	for (auto& name : ModuleResolver::KnownDlls(false))
		add(GroupKnownDlls, name);
	if (nativeMachine != IMAGE_FILE_MACHINE_I386 && nativeMachine != IMAGE_FILE_MACHINE_UNKNOWN)
		for (auto& name : ModuleResolver::KnownDlls(true))
			add(GroupKnownDlls32, name);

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
			add(GroupPath, entry, attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) ? L"" : L"(not found)");
		}
		start = end + 1;
	}
	return items;
}

LRESULT CSystemInfoDlg::OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	DlgResize_Init(true, true);
	CenterWindow(GetParent());

	m_List.Attach(GetDlgItem(IDC_INFOLIST));
	m_List.SetExtendedListViewStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
	m_List.InsertColumn(0, L"Item", LVCFMT_LEFT, DpiHelper::Scale(260, m_hWnd));
	m_List.InsertColumn(1, L"Value", LVCFMT_LEFT, DpiHelper::Scale(380, m_hWnd));
	m_List.EnableGroupView(TRUE);
	auto& names = GroupNames();
	for (int i = 0; i < (int)names.size(); i++) {
		LVGROUP group{ sizeof(group), LVGF_HEADER | LVGF_GROUPID };
		group.pszHeader = const_cast<PWSTR>(names[i].c_str());
		group.iGroupId = i;
		m_List.InsertGroup(-1, &group);
	}

	CWaitCursor wait;
	m_Items = Collect();
	int row = 0;
	for (auto& item : m_Items) {
		LVITEM lvi{ LVIF_TEXT | LVIF_GROUPID };
		lvi.iItem = row;
		lvi.pszText = const_cast<PWSTR>(item.Name.c_str());
		lvi.iGroupId = item.Group;
		int index = m_List.InsertItem(&lvi);
		m_List.SetItemText(index, 1, item.Value.c_str());
		row++;
	}
	return TRUE;
}

LRESULT CSystemInfoDlg::OnListCustomDraw(int /*idCtrl*/, LPNMHDR pnmh, BOOL& bHandled) {
	auto cd = reinterpret_cast<NMLVCUSTOMDRAW*>(pnmh);
	if (!WTLHelper::IsDarkMode() || cd->dwItemType != LVCDI_GROUP || cd->nmcd.dwDrawStage != CDDS_PREPAINT) {
		bHandled = FALSE;
		return CDRF_DODEFAULT;
	}
	auto group = (int)cd->nmcd.dwItemSpec;
	if (group < 0 || group >= (int)GroupNames().size()) {
		bHandled = FALSE;
		return CDRF_DODEFAULT;
	}
	CDCHandle dc(cd->nmcd.hdc);
	CRect rc(cd->rcText);
	dc.FillSolidRect(&rc, m_List.GetBkColor());
	// as the light header: the name in an accent color, then a line to the right edge
	auto& name = GroupNames()[group];
	auto oldFont = dc.SelectFont(m_List.GetFont());
	dc.SetBkMode(TRANSPARENT);
	dc.SetTextColor(RGB(0x60, 0xB0, 0xF0));
	CRect rcName(rc);
	rcName.left += DpiHelper::Scale(10, m_hWnd);
	dc.DrawText(name.c_str(), -1, &rcName, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_CALCRECT);
	rcName.top = rc.top;
	rcName.bottom = rc.bottom;
	dc.DrawText(name.c_str(), -1, &rcName, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
	dc.SelectFont(oldFont);
	int y = (rc.top + rc.bottom) / 2;
	CRect line(rcName.right + DpiHelper::Scale(6, m_hWnd), y, rc.right - DpiHelper::Scale(6, m_hWnd), y + 1);
	if (line.right > line.left)
		dc.FillSolidRect(&line, RGB(0x50, 0x50, 0x50));
	return CDRF_SKIPDEFAULT;
}

LRESULT CSystemInfoDlg::OnCopy(WORD /*wNotifyCode*/, WORD /*wID*/, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	std::wstring text;
	int group = -1;
	for (auto& item : m_Items) {
		if (item.Group != group) {
			group = item.Group;
			if (!text.empty())
				text += L"\r\n";
			text += GroupNames()[group] + L"\r\n";
		}
		text += L"    " + item.Name;
		if (!item.Value.empty())
			text += L": " + item.Value;
		text += L"\r\n";
	}
	ClipboardHelper::CopyText(m_hWnd, text.c_str());
	return 0;
}

LRESULT CSystemInfoDlg::OnCloseCmd(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	EndDialog(wID);
	return 0;
}
