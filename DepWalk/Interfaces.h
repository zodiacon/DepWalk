#pragma once

static const UINT WM_UPDATE_DARKMODE = WM_APP + 56;
static const UINT WM_UPDATE_FONT = WM_APP + 57;
// the window's DPI changed: sent to the descendants after the app font was made for the new DPI
static const UINT WM_UPDATE_DPI = WM_APP + 58;
// a view's profiler has queued events (Profiler::TakeEvents)
static const UINT WM_PROFILE_EVENTS = WM_APP + 59;

struct IMainFrame {
	virtual void InitMenu(HMENU) = 0;
	// empties the find box, so the views' lists show every row
	virtual void ClearFind() = 0;
	// opens a tab for the file; on failure tells the user why and returns false
	virtual bool OpenFile(PCWSTR path) = 0;
	// the active view's summary changed
	virtual void UpdateStatusBar() = 0;
};
