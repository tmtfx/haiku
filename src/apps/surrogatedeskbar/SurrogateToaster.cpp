#include "SurrogateToaster.h"

#include <new>

#include <ListView.h>
#include <MessageRunner.h>
#include <Rect.h>
#include <Screen.h>
#include <StringItem.h>

#include <InterfaceDefs.h>

#include <WindowInfo.h>


static const uint32 kMsgCheckForRelease = 'STCR';

static const bigtime_t kReleaseCheckInterval = 100000;	// 100ms, same as the
														// real toaster's own
														// release-watch rate.


SurrogateToaster::SurrogateToaster(int32 screenIndex, const BMessenger& owner,
	const std::vector<std::pair<BString, int32> >& windows, int32 startIndex)
	:
	BWindow(BRect(0, 0, 239, 159), "SurrogateToaster",
		B_BORDERED_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
		B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_CLOSABLE
			| B_NOT_MINIMIZABLE | B_AVOID_FOCUS | B_AVOID_FRONT
			| B_ASYNCHRONOUS_CONTROLS),
	fWindows(windows),
	fIndex(startIndex),
	fOwner(owner),
	fList(NULL),
	fReleaseWatcher(NULL)
{
	screen_id id;
	id.id = screenIndex;
	BScreen screen(id);
	BRect screenFrame = screen.Frame();
	if (!screenFrame.IsValid())
		screenFrame = BScreen().Frame();

	BRect bounds = Bounds();
	MoveTo((screenFrame.left + screenFrame.right - bounds.Width()) / 2,
		(screenFrame.top + screenFrame.bottom - bounds.Height()) / 2);

	fList = new BListView(Bounds(), "windows", B_SINGLE_SELECTION_LIST,
		B_FOLLOW_ALL);
	fList->SetFlags(fList->Flags() & ~B_NAVIGABLE);

	for (size_t i = 0; i < fWindows.size(); i++)
		fList->AddItem(new BStringItem(fWindows[i].first.String()));

	AddChild(fList);

	fReleaseWatcher = new(std::nothrow) BMessageRunner(BMessenger(this),
		new BMessage(kMsgCheckForRelease), kReleaseCheckInterval);

	if (fIndex < 0 || fIndex >= (int32)fWindows.size())
		fIndex = 0;
	_UpdateSelection();
	// Deliberately no _ActivateCurrent() here -- the caller's own
	// Advance() call right after Show() performs the first step (and its
	// activation), matching the real Switcher's own "MainEntry always
	// ends with exactly one Process() call" behavior instead of double-
	// activating the starting window for nothing.
}


SurrogateToaster::~SurrogateToaster()
{
	delete fReleaseWatcher;
}


void
SurrogateToaster::Advance(bool forward)
{
	if (fWindows.empty())
		return;

	int32 count = (int32)fWindows.size();
	fIndex = forward ? (fIndex + 1) % count : (fIndex - 1 + count) % count;

	_UpdateSelection();
	_ActivateCurrent();
}


void
SurrogateToaster::MessageReceived(BMessage* message)
{
	if (message->what == kMsgCheckForRelease) {
		_CheckForRelease();
		return;
	}

	BWindow::MessageReceived(message);
}


void
SurrogateToaster::_CheckForRelease()
{
	// Multi-GPU: same technique the real Switcher.cpp uses (TIconView::
	// Pulse()) to notice Ctrl being released -- a plain, universally
	// available libbe call, nothing Deskbar-private. Driven by a
	// BMessageRunner here rather than BView::Pulse() itself, since this
	// window has no drawn, pulsing view of its own to hang that override
	// off of.
	if ((modifiers() & B_CONTROL_KEY) == 0) {
		fOwner.SendMessage(kMsgToasterDone);
		PostMessage(B_QUIT_REQUESTED);
	}
}


void
SurrogateToaster::_UpdateSelection()
{
	if (fList != NULL)
		fList->Select(fIndex);
}


void
SurrogateToaster::_ActivateCurrent()
{
	if (fIndex < 0 || fIndex >= (int32)fWindows.size())
		return;

	do_window_action(fWindows[fIndex].second, B_BRING_TO_FRONT,
		BRect(0, 0, 0, 0), false);
}
