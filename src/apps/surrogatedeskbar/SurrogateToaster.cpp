#include "SurrogateToaster.h"

#include <new>

#include <AppFileInfo.h>
#include <Bitmap.h>
#include <File.h>
#include <Font.h>
#include <ListView.h>
#include <MessageRunner.h>
#include <Rect.h>
#include <Roster.h>
#include <Screen.h>
#include <StringItem.h>

#include <InterfaceDefs.h>

#include <WindowInfo.h>


static const uint32 kMsgCheckForRelease = 'STCR';

static const bigtime_t kReleaseCheckInterval = 100000;	// 100ms, same as the
														// real toaster's own
														// release-watch rate.


namespace {

// Multi-GPU: same team-to-icon lookup as SurrogateDeskbarWindow's own
// WindowListItem (see its own copy for the fuller explanation) --
// duplicated rather than shared, since each popup/list owns and deletes
// its own bitmaps independently.
BBitmap*
LoadTeamIcon(team_id team)
{
	app_info appInfo;
	if (be_roster->GetRunningAppInfo(team, &appInfo) != B_OK)
		return NULL;

	BBitmap* icon = new(std::nothrow) BBitmap(BRect(0, 0, 15, 15), B_RGBA32);
	if (icon == NULL)
		return NULL;

	BFile file(&appInfo.ref, B_READ_ONLY);
	BAppFileInfo appMime(&file);
	if (appMime.GetIcon(icon, B_MINI_ICON) == B_OK)
		return icon;

	delete icon;
	return NULL;
}


// Multi-GPU: draws the app's own icon ahead of the window title, instead
// of plain text -- easier to scan at a glance than a column of names
// alone.
class ToasterListItem : public BStringItem {
public:
	ToasterListItem(const char* title, team_id team)
		:
		BStringItem(title),
		fIcon(LoadTeamIcon(team))
	{
	}

	virtual ~ToasterListItem()
	{
		delete fIcon;
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		rgb_color textColor = ui_color(B_LIST_ITEM_TEXT_COLOR);
		if (IsSelected()) {
			owner->SetHighColor(ui_color(B_LIST_SELECTED_BACKGROUND_COLOR));
			owner->FillRect(frame);
			textColor = ui_color(B_LIST_SELECTED_ITEM_TEXT_COLOR);
		} else if (complete) {
			owner->SetHighColor(owner->ViewColor());
			owner->FillRect(frame);
		}

		float textX = frame.left + 4;
		if (fIcon != NULL) {
			BRect iconRect(frame.left + 2,
				frame.top + (frame.Height() - fIcon->Bounds().Height()) / 2,
				0, 0);
			iconRect.right = iconRect.left + fIcon->Bounds().Width();
			iconRect.bottom = iconRect.top + fIcon->Bounds().Height();

			owner->SetDrawingMode(B_OP_ALPHA);
			owner->DrawBitmap(fIcon, fIcon->Bounds(), iconRect);
			owner->SetDrawingMode(B_OP_COPY);

			textX = iconRect.right + 6;
		}

		owner->SetHighColor(textColor);

		font_height fh;
		owner->GetFontHeight(&fh);
		float textY = frame.top
			+ (frame.Height() - (fh.ascent + fh.descent)) / 2 + fh.ascent;

		owner->DrawString(Text(), BPoint(textX, textY));
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BStringItem::Update(owner, font);
		if (Height() < 20)
			SetHeight(20);
	}

private:
	BBitmap* fIcon;
};

}	// namespace


SurrogateToaster::SurrogateToaster(int32 screenIndex, const BMessenger& owner,
	const std::vector<SurrogateWindowEntry>& windows, int32 startIndex)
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

	for (size_t i = 0; i < fWindows.size(); i++) {
		fList->AddItem(new ToasterListItem(fWindows[i].name.String(),
			fWindows[i].team));
	}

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

	do_window_action(fWindows[fIndex].token, B_BRING_TO_FRONT,
		BRect(0, 0, 0, 0), false);
}
