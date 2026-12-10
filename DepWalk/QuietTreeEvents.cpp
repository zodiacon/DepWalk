#include "pch.h"
#include "QuietTreeEvents.h"
#include <detours/detours.h>

namespace {
	decltype(&::NotifyWinEvent) OrgNotifyWinEvent = ::NotifyWinEvent;
	thread_local HWND t_Quiet;

	void WINAPI HookedNotifyWinEvent(DWORD event, HWND hWnd, LONG idObject, LONG idChild) {
		// the items' events: the window's own (CHILDID_SELF) still go out
		if (hWnd && hWnd == t_Quiet && idChild != CHILDID_SELF)
			return;
		OrgNotifyWinEvent(event, hWnd, idObject, idChild);
	}

	bool Install() {
		static bool const installed = [] {
			if (DetourTransactionBegin() != NO_ERROR)
				return false;
			DetourUpdateThread(::GetCurrentThread());
			DetourAttach((PVOID*)&OrgNotifyWinEvent, HookedNotifyWinEvent);
			return DetourTransactionCommit() == NO_ERROR;
		}();
		return installed;
	}
}

QuietTreeEvents::QuietTreeEvents(HWND hWnd) : m_hWnd(hWnd), m_Previous(t_Quiet) {
	if (Install())
		t_Quiet = hWnd;
}

QuietTreeEvents::~QuietTreeEvents() {
	t_Quiet = m_Previous;
	if (::IsWindow(m_hWnd))
		::NotifyWinEvent(EVENT_OBJECT_REORDER, m_hWnd, OBJID_CLIENT, CHILDID_SELF);
}
