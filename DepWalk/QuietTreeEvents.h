#pragma once

//
// A tree view announces every item it adds or deletes to accessibility listeners (NotifyWinEvent). With programs
// that watch window events running (PowerToys, screen readers) that's about half a millisecond an item: seconds for
// a big tree, whatever its redraw state. While a QuietTreeEvents is alive, the events the window raises for its items on
// this thread are dropped (NotifyWinEvent is detoured, the first time one is made), and when it ends, the window
// raises a single EVENT_OBJECT_REORDER, so listeners read it again
//
class QuietTreeEvents {
public:
	explicit QuietTreeEvents(HWND hWnd);
	~QuietTreeEvents();
	QuietTreeEvents(QuietTreeEvents const&) = delete;
	QuietTreeEvents& operator=(QuietTreeEvents const&) = delete;

private:
	HWND m_hWnd;
	HWND m_Previous;
};
