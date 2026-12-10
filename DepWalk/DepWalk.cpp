// DepWalk.cpp : main source file for DepWalk.exe
//

#include "pch.h"
#include "resource.h"
#include "MainFrm.h"
#include "View.h"
#include "AppSettings.h"
#include <WTLHelper.h>

CAppModule _Module;
AppSettings g_Settings;

namespace {
	// to the console DepWalk was started from (or where its error output is redirected); DepWalk is a GUI app,
	// so a command prompt doesn't wait for it: "start /wait" or PowerShell's Start-Process -Wait does
	void Print(std::wstring const& text) {
		auto line = text + L"\r\n";
		HANDLE hOut = ::GetStdHandle(STD_ERROR_HANDLE);
		bool owned = false;
		if (!hOut || hOut == INVALID_HANDLE_VALUE) {
			if (!::AttachConsole(ATTACH_PARENT_PROCESS))
				return;
			hOut = ::CreateFile(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (hOut == INVALID_HANDLE_VALUE)
				return;
			owned = true;
		}
		DWORD mode, written;
		if (::GetConsoleMode(hOut, &mode)) {
			::WriteConsole(hOut, line.c_str(), (DWORD)line.size(), &written, nullptr);
		}
		else {
			// a file or a pipe: UTF-8
			CStringA utf8(CW2A(line.c_str(), CP_UTF8));
			::WriteFile(hOut, utf8.GetString(), utf8.GetLength(), &written, nullptr);
		}
		if (owned)
			::CloseHandle(hOut);
	}

	//
	// DepWalk /report <output> <file>: writes the file's report, without a window, and exits.
	// The exit code is 0 with no problems, 1 with missing modules or functions, 2 if it failed
	//
	std::optional<int> RunReport(int argc, PWSTR* argv) {
		if (argc < 2 || (_wcsicmp(argv[1], L"/report") != 0 && _wcsicmp(argv[1], L"-report") != 0))
			return {};
		if (argc != 4) {
			Print(L"Usage: DepWalk /report <output file> <image file>\r\n"
				L"  A .csv output gets the module list, a .json one the JSON report; any other, the text report.\r\n"
				L"  Exit code: 0 no problems, 1 missing modules or functions, 2 failed.");
			return 2;
		}
		CMessageLoop theLoop;
		_Module.AddMessageLoop(&theLoop);
		int code = 2;
		{
			CMainFrame wndMain;
			wndMain.SetReportMode();
			if (wndMain.CreateEx()) {
				std::wstring message;
				code = wndMain.WriteReport(argv[3], argv[2], message);
				Print(message);
				// destroying a big tree takes seconds (see CMainFrame::OnClose), and the report is written
				::ExitProcess(code);
			}
			else {
				Print(L"Failed to create the main window");
			}
		}
		_Module.RemoveMessageLoop();
		return code;
	}
}

int Run(LPCTSTR /*lpstrCmdLine*/ = NULL, int nCmdShow = SW_SHOWDEFAULT) {
	int argc;
	auto argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (argv) {
		auto code = RunReport(argc, argv);
		if (code) {
			::LocalFree(argv);
			return *code;
		}
	}

	CMessageLoop theLoop;
	_Module.AddMessageLoop(&theLoop);

	CMainFrame wndMain;

	if (wndMain.CreateEx() == nullptr) {
		ATLTRACE(_T("Main window creation failed!\n"));
		return 0;
	}

	// where it was when it last closed (restored, if it was minimized)
	if (AppSettings::Get().LoadWindowPosition(wndMain, L"MainWindow")) {
		if (wndMain.IsIconic())
			wndMain.ShowWindow(SW_RESTORE);
	}
	else {
		wndMain.ShowWindow(nCmdShow);
	}

	// files named on the command line, each in a tab
	if (argv) {
		for (int i = 1; i < argc; i++)
			if (*argv[i])	// "" opens nothing
				wndMain.OpenFile(argv[i]);
		::LocalFree(argv);
	}

	int nRet = theLoop.Run();

	_Module.RemoveMessageLoop();
	return nRet;
}

int WINAPI _tWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, LPTSTR lpstrCmdLine, int nCmdShow) {
	HRESULT hRes = ::CoInitialize(NULL);
	ATLASSERT(SUCCEEDED(hRes));

	AtlInitCommonControls(ICC_COOL_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES);

	auto& settings = AppSettings::Get();
	settings.LoadFromKey(L"SOFTWARE\\ScorpioSoftware\\DepWalk");

	hRes = _Module.Init(NULL, hInstance);
	ATLASSERT(SUCCEEDED(hRes));

	WTLHelper::InitDarkMode(settings.DarkMode() ? DarkModeKind::Dark : DarkModeKind::Light);

	int nRet = Run(lpstrCmdLine, nCmdShow);

	_Module.Term();
	::CoUninitialize();

	return nRet;
}
