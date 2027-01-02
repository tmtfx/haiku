/*
 * Multi-GPU: surrogate Deskbar window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 3 -- surrogate Deskbar" discussion.
 *
 * Deliberately NOT a replicant tray: the user asked for a clock only, no
 * icon hosting -- so no BShelf here at all, unlike GPUDesktop's own
 * background window.
 */

#include "SurrogateDeskbarWindow.h"
#include "SurrogateToaster.h"

#include "CalendarMenuWindow.h"

#include <new>

#include <AppFileInfo.h>
#include <Bitmap.h>
#include <Button.h>
#include <ControlLook.h>
#include <File.h>
#include <FindDirectory.h>
#include <Font.h>
#include <InterfaceDefs.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuItem.h>
#include <Message.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <RadioButton.h>
#include <Rect.h>
#include <Roster.h>
#include <Screen.h>
#include <StringItem.h>
#include <StringView.h>
#include <String.h>
#include <View.h>

#include <WindowInfo.h>

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <vector>


static const uint32 kMsgLaunchSpielBarLite = 'lsbl';
static const uint32 kMsgRefreshWindowList = 'rfwl';
static const uint32 kMsgActivateWindow = 'actw';
static const uint32 kMsgModeBackground = 'MdBg';
static const uint32 kMsgModeAutoRaise = 'MdAr';
static const uint32 kMsgConfigClosed = 'CfgC';
static const uint32 kMsgClockShowCalendar = 'ClCl';
static const uint32 kMsgClockTimePrefs = 'ClTp';

static const bigtime_t kRefreshInterval = 1500000;	// 1.5s

// Multi-GPU: same pulse rate the real Deskbar's own clock runs at
// (StatusView.cpp's Window()->SetPulseRate()) -- cheap (a time() call plus
// a string compare, no redraw unless the displayed minute actually
// changes), and this is what makes the surrogate clock track the real one
// instead of lagging up to 30s behind it the way the old fixed-interval
// BMessageRunner did.
static const bigtime_t kClockPulseRate = 250000;	// 250ms


namespace {

// Multi-GPU: same team-to-icon lookup as the real Deskbar's own
// TBarApp::_CacheTeamIcon() (BarApp.cpp) -- the running app's executable
// (via BRoster::GetRunningAppInfo()) carries its own icon through
// BAppFileInfo, the standard way to get "this team's icon" without any
// Deskbar-private bookkeeping.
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


// One entry in the window list -- remembers which real window (by its
// app_server token) this row represents, so a double-click can activate
// the right one, and draws that window's own app icon ahead of its
// title instead of plain text alone.
class WindowListItem : public BStringItem {
public:
	WindowListItem(const char* title, int32 token, team_id team)
		:
		BStringItem(title),
		fToken(token),
		fTeam(team),
		fIcon(LoadTeamIcon(team))
	{
	}

	virtual ~WindowListItem()
	{
		delete fIcon;
	}

	int32 Token() const { return fToken; }
	team_id Team() const { return fTeam; }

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
	int32 fToken;
	team_id fTeam;
	BBitmap* fIcon;
};


class WindowListScroller;


// Multi-GPU: up/down "pressable zones" inside the beveled scroller frame,
// standing in for a BScrollBar -- same visual language as the real
// Deskbar's own scroll arrows (InlineScrollView.cpp's
// UpScrollArrow/DownScrollArrow), minus the menu-tracking plumbing those
// have no use for here.
class ScrollArrow : public BView {
public:
	ScrollArrow(BRect frame, bool pointsUp)
		:
		BView(frame, pointsUp ? "up arrow" : "down arrow",
			B_FOLLOW_LEFT_RIGHT | (pointsUp ? B_FOLLOW_TOP : B_FOLLOW_BOTTOM),
			B_WILL_DRAW),
		fPointsUp(pointsUp),
		fEnabled(false)
	{
		SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	}

	void SetEnabled(bool enabled)
	{
		if (fEnabled == enabled)
			return;
		fEnabled = enabled;
		Invalidate();
	}

	virtual void Draw(BRect updateRect)
	{
		rgb_color base = ui_color(B_MENU_BACKGROUND_COLOR);
		SetLowColor(tint_color(base, B_DARKEN_1_TINT));
		SetHighColor(fEnabled ? ui_color(B_MENU_ITEM_TEXT_COLOR)
			: tint_color(base, B_DARKEN_2_TINT));
		FillRect(Bounds(), B_SOLID_LOW);

		float middleX = Bounds().Width() / 2;
		float middleY = Bounds().Height() / 2;
		if (fPointsUp) {
			FillTriangle(BPoint(middleX, middleY - 3),
				BPoint(middleX + 5, middleY + 2),
				BPoint(middleX - 5, middleY + 2));
		} else {
			FillTriangle(BPoint(middleX, middleY + 3),
				BPoint(middleX + 5, middleY - 2),
				BPoint(middleX - 5, middleY - 2));
		}
	}

	virtual void MouseDown(BPoint where);

private:
	bool fPointsUp;
	bool fEnabled;
};


// Multi-GPU: replaces the plain BScrollView this list used to sit in -- a
// sunken B_FANCY_BORDER with a white B_LIST_BACKGROUND_COLOR interior and
// a side BScrollBar read as "a generic file-panel list", not "part of a
// Deskbar". This draws the same raised/beveled frame and grey
// B_MENU_BACKGROUND_COLOR the real Deskbar's own app list uses
// (InlineScrollView.cpp's be_control_look->DrawButtonBackground()), with
// its own top/bottom arrow strips standing in for the BScrollBar -- the
// list itself scrolls via plain BView::ScrollTo(), exactly how the real
// Deskbar's own ExpandoMenuBar (a BView with no attached BScrollBar
// either) does it.
class WindowListScroller : public BView {
public:
	WindowListScroller(BRect frame, BListView* target)
		:
		BView(frame, "windows_scroll", B_FOLLOW_ALL, B_WILL_DRAW),
		fTarget(target),
		fUpArrow(NULL),
		fDownArrow(NULL)
	{
		SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	}

	virtual void AttachedToWindow()
	{
		BView::AttachedToWindow();

		const float kBorder = 2;
		const float kArrow = 14;
		BRect bounds = Bounds();

		fUpArrow = new ScrollArrow(BRect(kBorder, kBorder,
			bounds.right - kBorder, kBorder + kArrow - 1), true);
		AddChild(fUpArrow);

		fDownArrow = new ScrollArrow(BRect(kBorder,
			bounds.bottom - kBorder - kArrow + 1, bounds.right - kBorder,
			bounds.bottom - kBorder), false);
		AddChild(fDownArrow);

		fTarget->MoveTo(kBorder, kBorder + kArrow);
		fTarget->ResizeTo(bounds.Width() - 2 * kBorder,
			bounds.Height() - 2 * kBorder - 2 * kArrow);
		AddChild(fTarget);

		UpdateArrows();
	}

	virtual void Draw(BRect updateRect)
	{
		BRect bounds = Bounds();
		be_control_look->DrawButtonBackground(this, bounds, updateRect,
			ui_color(B_MENU_BACKGROUND_COLOR));
	}

	// Called by ScrollArrow::MouseDown() and by WindowListView's own
	// B_MOUSE_WHEEL_CHANGED handler -- positive scrolls down, negative up.
	void ScrollBy(float step)
	{
		float limit = _ScrollLimit();
		float current = fTarget->Bounds().top;
		float next = current + step;
		if (next < 0)
			next = 0;
		else if (next > limit)
			next = limit;

		if (next != current)
			fTarget->ScrollTo(0, next);

		_UpdateArrowsFor(next, limit);
	}

	// Called after every _RefreshWindowList() -- the item count (and so
	// the scroll limit) changes every kRefreshInterval, not just once.
	void UpdateArrows()
	{
		float limit = _ScrollLimit();
		float current = fTarget->Bounds().top;
		if (current > limit) {
			fTarget->ScrollTo(0, limit);
			current = limit;
		}

		_UpdateArrowsFor(current, limit);
	}

private:
	float _ScrollLimit() const
	{
		int32 count = fTarget->CountItems();
		if (count == 0)
			return 0;

		float contentHeight = fTarget->ItemFrame(count - 1).bottom + 1;
		float visibleHeight = fTarget->Frame().Height();
		float limit = contentHeight - visibleHeight;
		return limit > 0 ? limit : 0;
	}

	void _UpdateArrowsFor(float offset, float limit)
	{
		if (fUpArrow != NULL)
			fUpArrow->SetEnabled(offset > 0);
		if (fDownArrow != NULL)
			fDownArrow->SetEnabled(offset < limit);
	}

	BListView* fTarget;
	ScrollArrow* fUpArrow;
	ScrollArrow* fDownArrow;
};


void
ScrollArrow::MouseDown(BPoint where)
{
	if (!fEnabled)
		return;

	WindowListScroller* scroller = static_cast<WindowListScroller*>(Parent());
	if (scroller == NULL)
		return;

	// Multi-GPU: same "hold Shift for a bigger jump" idiom the real
	// Deskbar's own ScrollArrow::MouseDown() uses.
	bool fast = (modifiers() & B_SHIFT_KEY) != 0;
	scroller->ScrollBy((fPointsUp ? -1 : 1) * (fast ? 60.0f : 20.0f));
}


// Multi-GPU: catches the mouse wheel the same way the real Deskbar's own
// TExpandoMenuBar::MessageReceived() does for B_MOUSE_WHEEL_CHANGED --
// needed because a plain BListView with no BScrollBar target otherwise
// ignores the wheel entirely.
class WindowListView : public BListView {
public:
	WindowListView(BRect frame, const char* name, list_view_type type,
		uint32 resizingMode)
		:
		BListView(frame, name, type, resizingMode)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_MOUSE_WHEEL_CHANGED) {
			float deltaY = 0;
			message->FindFloat("be:wheel_delta_y", &deltaY);
			if (deltaY != 0) {
				WindowListScroller* scroller
					= static_cast<WindowListScroller*>(Parent());
				if (scroller != NULL) {
					bool fast = (modifiers() & B_SHIFT_KEY) != 0;
					scroller->ScrollBy(deltaY * (fast ? 60.0f : 20.0f));
				}
			}
			return;
		}

		BListView::MessageReceived(message);
	}
};


// Multi-GPU: tracks the mouse the same way the real Deskbar's own
// TBarView does (BarView.cpp) -- B_POINTER_EVENTS/B_NO_POINTER_HISTORY
// (enabled only in auto-raise mode, see SurrogateDeskbarWindow::SetMode())
// delivers MouseMoved() even while the cursor is outside this view's own
// bounds, which is what lets "mouse approaches from outside" be detected
// at all without a separate polling thread (c.f. the much heavier,
// general-purpose src/apps/autoraise/ mechanism, not used here).
class TopView : public BView {
public:
	TopView(BRect frame, SurrogateDeskbarWindow* owner)
		:
		BView(frame, "top", B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS),
		fOwner(owner)
	{
	}

	virtual void MouseDown(BPoint where)
	{
		fOwner->HandleMouseDown();
		BView::MouseDown(where);
	}

	virtual void MouseMoved(BPoint where, uint32 transit,
		const BMessage* dragMessage)
	{
		// Multi-GPU: same trick TBarView::MouseMoved() uses -- while the
		// mouse is outside this view's own bounds, "where" (view-local)
		// is clamped/stale; the real screen position is only available
		// from the message itself.
		BMessage* currentMessage = Window()->CurrentMessage();
		BPoint whereScreen = currentMessage != NULL
			? currentMessage->GetPoint("screen_where", ConvertToScreen(where))
			: ConvertToScreen(where);

		fOwner->HandleMouseMoved(whereScreen);
		BView::MouseMoved(where, transit, dragMessage);
	}

private:
	SurrogateDeskbarWindow* fOwner;
};


// Multi-GPU: mirrors the real Deskbar's own TTimeView (TimeView.cpp) as
// closely as this panel's simpler, non-replicant-tray design allows --
// left click shows the calendar, right click shows a context menu with
// "Time preferences..." and "Show calendar...", and the display itself is
// kept current via B_PULSE_NEEDED (same mechanism and rate as the real
// one) instead of a coarse fixed-interval BMessageRunner.
class SurrogateClockView : public BStringView {
public:
	SurrogateClockView(BRect frame, SurrogateDeskbarWindow* owner)
		:
		BStringView(frame, "clock", "--:--",
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP,
			B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
		fOwner(owner),
		fLastMinute(-1),
		fCalendarWindow(NULL)
	{
		SetAlignment(B_ALIGN_CENTER);
		_Refresh();
	}

	virtual void Pulse()
	{
		_Refresh();
	}

	virtual void MouseDown(BPoint point)
	{
		// Multi-GPU: the clock sits on top of TopView at this exact rect,
		// so TopView::MouseDown() never sees clicks here -- forward
		// explicitly, same "bring to front in background mode" behavior
		// every other part of this panel already has.
		fOwner->HandleMouseDown();

		uint32 buttons = 0;
		BMessage* currentMessage = Window()->CurrentMessage();
		if (currentMessage != NULL)
			currentMessage->FindInt32("buttons", (int32*)&buttons);

		if (buttons == B_SECONDARY_MOUSE_BUTTON) {
			_ShowTimeOptions(ConvertToScreen(point));
			return;
		}

		_ShowCalendar(point);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgClockTimePrefs:
				be_roster->Launch("application/x-vnd.Haiku-Time");
				break;

			case kMsgClockShowCalendar:
			{
				BRect bounds(Bounds());
				_ShowCalendar(bounds.LeftTop()
					+ BPoint(bounds.Width() / 2, bounds.Height() / 2));
				break;
			}

			default:
				BStringView::MessageReceived(message);
				break;
		}
	}

private:
	void _Refresh()
	{
		time_t now = time(NULL);
		struct tm localTime;
		localtime_r(&now, &localTime);

		if (localTime.tm_min == fLastMinute)
			return;
		fLastMinute = localTime.tm_min;

		char text[16];
		snprintf(text, sizeof(text), "%02d:%02d", localTime.tm_hour,
			localTime.tm_min);
		SetText(text);
	}

	void _ShowCalendar(BPoint where)
	{
		if (fCalendarWindowMessenger.IsValid()) {
			BMessage activate(B_SET_PROPERTY);
			activate.AddSpecifier("Active");
			activate.AddBool("data", true);
			if (fCalendarWindowMessenger.SendMessage(&activate) == B_OK)
				return;
		}

		where.y = Bounds().bottom + 4.0;
		ConvertToScreen(&where);
		if (where.y >= BScreen().Frame().bottom)
			where.y -= (Bounds().Height() + 4.0);

		fCalendarWindow = new CalendarMenuWindow(where);
		fCalendarWindowMessenger = BMessenger(fCalendarWindow);
		fCalendarWindow->Show();
	}

	void _ShowTimeOptions(BPoint point)
	{
		BPopUpMenu* menu = new BPopUpMenu("", false, false);
		menu->SetFont(be_plain_font);
		menu->AddItem(new BMenuItem("Time preferences" B_UTF8_ELLIPSIS,
			new BMessage(kMsgClockTimePrefs)));
		menu->AddItem(new BMenuItem("Show calendar" B_UTF8_ELLIPSIS,
			new BMessage(kMsgClockShowCalendar)));
		menu->SetTargetForItems(this);
		menu->Go(point, true, true,
			BRect(point.x - 4, point.y - 4, point.x + 4, point.y + 4), true);
	}

	SurrogateDeskbarWindow* fOwner;
	int					fLastMinute;
	BWindow*			fCalendarWindow;
	BMessenger			fCalendarWindowMessenger;
};


// Multi-GPU: the config popup SpielBarLite's new settings button asks
// this screen's own SurrogateDeskbar to show (see kMsgShowDeskbarConfig)
// -- just the background/auto-raise choice, applied immediately on
// selection.
class ConfigWindow : public BWindow {
public:
	ConfigWindow(SurrogateDeskbarWindow* owner, DeskbarRaiseMode currentMode)
		:
		BWindow(BRect(100, 100, 420, 210), "SurrogateDeskbar settings",
			B_TITLED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
			B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_AUTO_UPDATE_SIZE_LIMITS
				| B_CLOSE_ON_ESCAPE),
		fOwner(owner)
	{
		BRadioButton* backgroundRadio = new BRadioButton("background",
			"Background (click the clock to bring it forward)",
			new BMessage(kMsgModeBackground));
		BRadioButton* autoRaiseRadio = new BRadioButton("autoraise",
			"Auto-raise when the mouse approaches",
			new BMessage(kMsgModeAutoRaise));

		if (currentMode == kDeskbarModeAutoRaise)
			autoRaiseRadio->SetValue(B_CONTROL_ON);
		else
			backgroundRadio->SetValue(B_CONTROL_ON);

		BButton* closeButton = new BButton("close", "Close",
			new BMessage(B_QUIT_REQUESTED));

		BLayoutBuilder::Group<>(this, B_VERTICAL, 10)
			.SetInsets(10)
			.Add(backgroundRadio)
			.Add(autoRaiseRadio)
			.AddGlue()
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(closeButton)
			.End()
			.End();

		backgroundRadio->SetTarget(this);
		autoRaiseRadio->SetTarget(this);
		closeButton->SetTarget(this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgModeBackground:
			case kMsgModeAutoRaise:
				// Multi-GPU: forward to fOwner's own thread instead of
				// calling SetMode() directly from here -- it touches
				// fTopView, a BView that belongs to fOwner's window, not
				// this one. BView::SetEventMask() requires ITS OWN
				// window to be locked by the calling thread; calling it
				// from this (ConfigWindow's) thread hit app_server's
				// "Looper must be locked" debugger() check. A plain
				// BMessenger send lets fOwner's own MessageReceived()
				// (running on its own, correctly-locked thread) make the
				// change safely.
				BMessenger(fOwner).SendMessage(message->what);
				break;

			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

	virtual bool QuitRequested()
	{
		BMessenger(fOwner).SendMessage(kMsgConfigClosed);
		return true;
	}

private:
	SurrogateDeskbarWindow* fOwner;
};

}	// namespace


BRect
SurrogateDeskbarWindow::_InitialFrame(int32 screenIndex)
{
	screen_id id;
	id.id = screenIndex;
	BScreen screen(id);
	BRect screenFrame = screen.Frame();
	if (!screenFrame.IsValid())
		screenFrame = BRect(0, 0, 1023, 767);

	// Multi-GPU: flush against the top-right corner of this screen, same
	// corner and same zero-gap docking the real Deskbar defaults to -- not
	// an attempt to replicate its drag-to-dock/resize behavior, just its
	// default resting position.
	const float width = 200;
	const float height = 320;
	BRect frame(0, 0, width - 1, height - 1);
	frame.OffsetTo(screenFrame.right - width + 1, screenFrame.top);
	return frame;
}


uint32
SurrogateDeskbarWindow::_TargetWorkspaces(int32 screenIndex)
{
	// Multi-GPU: same fix as GPUDesktop's own SurrogateDesktopWindow --
	// ServerWindow::MakeWindow() binds a new window to whichever screen
	// owns Desktop's CURRENTLY FOCUSED workspace unless this window asks
	// for one or more SPECIFIC workspaces instead of
	// B_ALL_WORKSPACES/B_CURRENT_WORKSPACE. This app is launched at boot
	// by its own coordinator, when focus is always the primary's own,
	// regardless of which GPU --gpu= asked for.
	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return B_CURRENT_WORKSPACE;

	BMessage request('wkfs');
	request.AddInt32("screen", screenIndex);

	BMessage reply;
	uint32 workspaces = 0;
	if (appServer.SendMessage(&request, &reply) == B_OK)
		reply.FindUInt32("workspaces", &workspaces);

	return workspaces != 0 ? workspaces : (uint32)B_CURRENT_WORKSPACE;
}


SurrogateDeskbarWindow::SurrogateDeskbarWindow(int32 screenIndex)
	:
	// Multi-GPU: B_NORMAL_WINDOW_FEEL, not B_FLOATING_ALL_WINDOW_FEEL --
	// the old hardcoded "always on top" made a maximized window on a
	// secondary screen permanently unusable, covered by this panel. Both
	// of the two modes below (see DeskbarRaiseMode) share this same base
	// feel; auto-raise only ever *temporarily* switches to floating (see
	// _RaiseDeskbar()), mirroring the real Deskbar's own mechanism.
	BWindow(_InitialFrame(screenIndex), "Deskbar", B_BORDERED_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL,
		B_WILL_ACCEPT_FIRST_CLICK | B_NOT_ZOOMABLE | B_NOT_CLOSABLE
			| B_NOT_MINIMIZABLE | B_NOT_MOVABLE | B_NOT_RESIZABLE
			| B_AVOID_FRONT | B_ASYNCHRONOUS_CONTROLS,
		_TargetWorkspaces(screenIndex)),
	fScreenIndex(screenIndex),
	fTopView(NULL),
	fClockView(NULL),
	fLauncherButton(NULL),
	fWindowList(NULL),
	fRefreshRunner(NULL),
	fToaster(NULL),
	fMode(kDeskbarModeBackground),
	fIsRaised(false),
	fConfigWindow(NULL)
{
	TopView* topView = new TopView(Bounds(), this);
	topView->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	AddChild(topView);
	fTopView = topView;

	BRect bounds = topView->Bounds();

	fClockView = new SurrogateClockView(BRect(5, 5, bounds.right - 5, 22),
		this);
	topView->AddChild(fClockView);
	SetPulseRate(kClockPulseRate);

	fLauncherButton = new BButton(BRect(5, 28, bounds.right - 5, 52),
		"launcher", "Launch" B_UTF8_ELLIPSIS,
		new BMessage(kMsgLaunchSpielBarLite));
	fLauncherButton->SetResizingMode(B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
	// Multi-GPU: stays visually pressed for as long as this screen's own
	// SpielBarLite instance is alive (kept in sync by _RefreshWindowList(),
	// which already queries its existence for the window-list exclusion
	// above) -- B_TOGGLE_BEHAVIOR is what makes SetValue() actually show
	// as a sunken/pressed look instead of just a momentary click flash.
	fLauncherButton->SetBehavior(BButton::B_TOGGLE_BEHAVIOR);
	topView->AddChild(fLauncherButton);

	fWindowList = new WindowListView(BRect(0, 0, 0, 0), "windows",
		B_SINGLE_SELECTION_LIST, B_FOLLOW_ALL);
	fWindowList->SetInvocationMessage(new BMessage(kMsgActivateWindow));
	fWindowList->SetViewUIColor(B_MENU_BACKGROUND_COLOR);

	WindowListScroller* scroller = new WindowListScroller(
		BRect(5, 60, bounds.right - 5, bounds.bottom - 5), fWindowList);
	topView->AddChild(scroller);

	fLauncherButton->SetTarget(this);
	fWindowList->SetTarget(this);

	_LoadMode();
	if (fMode == kDeskbarModeAutoRaise)
		fTopView->SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);

	_RefreshWindowList();

	fRefreshRunner = new(std::nothrow) BMessageRunner(BMessenger(this),
		new BMessage(kMsgRefreshWindowList), kRefreshInterval);
}


SurrogateDeskbarWindow::~SurrogateDeskbarWindow()
{
	delete fRefreshRunner;

	if (fToaster != NULL)
		fToaster->PostMessage(B_QUIT_REQUESTED);

	if (fConfigWindow != NULL)
		fConfigWindow->PostMessage(B_QUIT_REQUESTED);
}


void
SurrogateDeskbarWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRefreshWindowList:
			_RefreshWindowList();
			break;

		case kMsgActivateWindow:
			_ActivateSelectedWindow();
			break;

		case kMsgLaunchSpielBarLite:
			_LaunchSpielBarLite();
			break;

		case 'TASK':
			// Multi-GPU: forwarded here by the real Deskbar's own
			// TBarApp::MessageReceived() -- the triggering app's
			// frontmost window lives on THIS screen, so its
			// TSwitcherWindow (bound to the primary's own DrawingEngine)
			// could never have shown anything useful here anyway.
			_HandleTaskMessage(message);
			break;

		case kMsgToasterDone:
			// The toaster already posted its own B_QUIT_REQUESTED; just
			// drop our now-stale pointer to it.
			fToaster = NULL;
			break;

		case kMsgShowDeskbarConfig:
			// Multi-GPU: sent by SpielBarLite's own settings button (same
			// screen, same per-GPU signature it already knows).
			_ShowConfigWindow();
			break;

		case kMsgConfigClosed:
			// The config window already posted its own B_QUIT_REQUESTED;
			// just drop our now-stale pointer to it.
			fConfigWindow = NULL;
			break;

		case kMsgSpielBarLiteQuit:
			// Multi-GPU: immediate un-press instead of waiting for the
			// next periodic liveness check in _RefreshWindowList().
			if (fLauncherButton != NULL)
				fLauncherButton->SetValue(B_CONTROL_OFF);
			break;

		case kMsgModeBackground:
			// Forwarded here by ConfigWindow (a different window/thread)
			// -- safe to call SetMode() directly now, this is our own,
			// correctly-locked thread.
			SetMode(kDeskbarModeBackground);
			break;

		case kMsgModeAutoRaise:
			SetMode(kDeskbarModeAutoRaise);
			break;

		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
SurrogateDeskbarWindow::ScreenChanged(BRect screenFrame, color_space mode)
{
	// Multi-GPU: a resolution change via the Screen preflet left this
	// window docked at the OLD right edge -- nothing here ever reacted
	// to B_SCREEN_CHANGED before. Same flush-top-right math as
	// _InitialFrame(), just against the new frame; size never changes,
	// only position.
	MoveTo(screenFrame.right - Bounds().Width(), screenFrame.top);
}


uint32
SurrogateDeskbarWindow::_WorkspaceMask() const
{
	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return 0;

	BMessage request('wkfs');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	uint32 workspaces = 0;
	if (appServer.SendMessage(&request, &reply) == B_OK)
		reply.FindUInt32("workspaces", &workspaces);

	return workspaces;
}


void
SurrogateDeskbarWindow::_RefreshWindowList()
{
	if (fWindowList == NULL)
		return;

	// Keep track of which window (if any) was selected, so a refresh
	// mid-browse doesn't visibly reset the user's selection.
	int32 selectedToken = -1;
	WindowListItem* selectedItem
		= static_cast<WindowListItem*>(fWindowList->ItemAt(
			fWindowList->CurrentSelection()));
	if (selectedItem != NULL)
		selectedToken = selectedItem->Token();

	fWindowList->MakeEmpty();

	// Multi-GPU: every window belonging to THIS screen's own workspaces
	// -- not just the one currently displayed -- same private protocol
	// Deskbar's own Switcher.cpp uses (get_token_list()/get_window_info()),
	// filtered client-side by each window's own workspaces bitmask
	// against this screen's row (Desktop::WorkspacesForScreen(), queried
	// via the already-existing 'wkfs' message). This is safe to do
	// client-side only because Phase 1 already guarantees server-side
	// that an ordinary window's workspaces bitmask never spans more than
	// one screen's own row.
	uint32 myWorkspaces = _WorkspaceMask();
	if (myWorkspaces == 0)
		return;

	// Multi-GPU: this screen's own SpielBarLite instance is the launcher
	// itself, not something to list and re-activate (the real Deskbar's
	// own Switcher excludes itself the same way) -- exclude it by team,
	// the one thing that reliably identifies "that specific instance"
	// regardless of its window's title.
	team_id spielBarLiteTeam = -1;
	BString spielBarLiteSignature("application/x-vnd.Haiku-SpielBarLite-gpu");
	spielBarLiteSignature << fScreenIndex;
	BMessenger spielBarLite(spielBarLiteSignature.String());
	if (spielBarLite.IsValid())
		spielBarLiteTeam = spielBarLite.Team();

	// Multi-GPU: keep the launcher button looking pressed for exactly as
	// long as this screen's own SpielBarLite instance is actually alive
	// -- reuses the same existence check just made above for the window-
	// list exclusion, no extra querying needed.
	if (fLauncherButton != NULL) {
		fLauncherButton->SetValue(
			spielBarLite.IsValid() ? B_CONTROL_ON : B_CONTROL_OFF);
	}

	// Multi-GPU: this window's own team -- excludes not just this very
	// window itself (its title is literally "Deskbar", which is why it
	// showed up as a same-named entry) but also any other window this
	// same process owns, eg. the SurrogateToaster popup, the same way
	// the real Deskbar's own Switcher excludes itself.
	team_id ownTeam = Team();

	int32 tokenCount;
	int32* tokens = get_token_list(-1, &tokenCount);
	if (tokens == NULL)
		return;

	for (int32 i = 0; i < tokenCount; i++) {
		client_window_info* info = get_window_info(tokens[i]);
		if (info == NULL)
			continue;

		// layer > 2: an ordinary, visible window -- excludes the desktop
		// background window (layer == 2) and hidden/non-workspace-
		// visible windows (layer < 2), same filter Switcher.cpp uses.
		if (info->layer > 2 && (info->workspaces & myWorkspaces) != 0
			&& info->name[0] != '\0' && info->team != spielBarLiteTeam
			&& info->team != ownTeam) {
			WindowListItem* item = new WindowListItem(info->name,
				info->server_token, info->team);
			fWindowList->AddItem(item);

			if (info->server_token == selectedToken)
				fWindowList->Select(fWindowList->CountItems() - 1);
		}

		free(info);
	}

	free(tokens);

	// Multi-GPU: the item count (and so the scroll limit/arrow states)
	// just changed -- re-evaluate the up/down "pressable zones" the same
	// way the real Deskbar's own CheckForScrolling() does after adding or
	// removing a team.
	WindowListScroller* scroller
		= static_cast<WindowListScroller*>(fWindowList->Parent());
	if (scroller != NULL)
		scroller->UpdateArrows();
}


void
SurrogateDeskbarWindow::_ActivateSelectedWindow()
{
	WindowListItem* item = static_cast<WindowListItem*>(
		fWindowList->ItemAt(fWindowList->CurrentSelection()));
	if (item == NULL)
		return;

	// Multi-GPU: this already correctly moves focus to the window's own
	// screen/workspace -- confirmed working today from the real
	// Deskbar's own window list, same underlying mechanism.
	do_window_action(item->Token(), B_BRING_TO_FRONT, BRect(0, 0, 0, 0),
		false);
}


void
SurrogateDeskbarWindow::_SwitchToNextWindow()
{
	// Multi-GPU: re-filter right now rather than trusting the last
	// periodic refresh -- Ctrl+Tab should always step relative to this
	// screen's actual current window set, not a snapshot up to
	// kRefreshInterval stale.
	_RefreshWindowList();

	int32 count = fWindowList->CountItems();
	if (count == 0)
		return;

	int32 next = fWindowList->CurrentSelection() + 1;
	if (next < 0 || next >= count)
		next = 0;

	fWindowList->Select(next);
	_ActivateSelectedWindow();
}


// Multi-GPU: same check the real Switcher.cpp's own IsKeyDown() uses --
// a plain, universally-available libbe call (get_key_info()), nothing
// Deskbar-private.
bool
SurrogateDeskbarWindow::_IsKeyDown(int32 key)
{
	key_info keyInfo;
	get_key_info(&keyInfo);
	return (keyInfo.key_states[key >> 3] & (1 << ((7 - key) & 7))) != 0;
}


void
SurrogateDeskbarWindow::_HandleTaskMessage(BMessage* message)
{
	int32 modifiersValue = 0;
	message->FindInt32("modifiers", &modifiersValue);
	bool forward = (modifiersValue & B_SHIFT_KEY) == 0;

	if (fToaster != NULL) {
		// Already mid-session (the hold delay below already elapsed once
		// for this Ctrl+Tab gesture) -- every subsequent tap just steps,
		// same as the real Switcher's own "first message calls MainEntry,
		// subsequent ones call Process()" split.
		fToaster->Advance(forward);
		return;
	}

	// Multi-GPU: same "hair trigger" delay the real Switcher.cpp's own
	// TSwitchManager::MainEntry() uses (180ms, polled every 20ms) -- a
	// quick tap switches immediately with no popup; only a Ctrl+Tab held
	// past this delay shows one. Built from the same plain, universally-
	// available libbe calls (get_key_info()/modifiers()) that function
	// uses, nothing Deskbar-private, so it reproduces the primary's own
	// feel exactly instead of inventing a different threshold.
	int32 key = 0;
	message->FindInt32("key", &key);

	bigtime_t timeout = system_time() + 180000;
	bool quick = false;
	while (system_time() < timeout) {
		if (!_IsKeyDown(key) || (modifiers() & B_CONTROL_KEY) == 0) {
			quick = true;
			break;
		}
		snooze(20000);
	}

	if (quick) {
		_SwitchToNextWindow();
		return;
	}

	_RefreshWindowList();

	std::vector<SurrogateWindowEntry> windows;
	for (int32 i = 0; i < fWindowList->CountItems(); i++) {
		WindowListItem* item
			= static_cast<WindowListItem*>(fWindowList->ItemAt(i));
		if (item != NULL) {
			SurrogateWindowEntry entry;
			entry.name = item->Text();
			entry.token = item->Token();
			entry.team = item->Team();
			windows.push_back(entry);
		}
	}

	if (windows.empty())
		return;

	int32 startIndex = fWindowList->CurrentSelection();
	if (startIndex < 0)
		startIndex = 0;

	fToaster = new(std::nothrow) SurrogateToaster(fScreenIndex,
		BMessenger(this), windows, startIndex);
	if (fToaster != NULL) {
		fToaster->Show();
		fToaster->Advance(forward);
	}
}


void
SurrogateDeskbarWindow::_LaunchSpielBarLite()
{
	// Multi-GPU: a private, per-screen instance -- not the single shared
	// one a second Launch() would just re-activate wherever it already
	// lives (possibly a different screen, stealing focus there). Same
	// signature-per-GPU idiom as GPUDesktop/SurrogateDeskbar themselves
	// -- SpielBarLite's own main() builds this exact string from --gpu=.
	BString signature("application/x-vnd.Haiku-SpielBarLite-gpu");
	signature << fScreenIndex;

	// Already running on this screen -- re-activate it instead of
	// launching (by the base signature below) a second instance that
	// would fail to register under the same per-GPU signature anyway.
	BMessenger existing(signature.String());
	if (existing.IsValid()) {
		existing.SendMessage(B_SILENT_RELAUNCH);
		if (fLauncherButton != NULL)
			fLauncherButton->SetValue(B_CONTROL_ON);
		return;
	}

	// Multi-GPU: tell it where THIS window actually is, so it can dock
	// next to it (to the left, top-aligned) instead of defaulting to the
	// screen's top-left corner regardless of where SurrogateDeskbar
	// itself is docked.
	BRect myFrame = Frame();
	BString gpuArg;
	gpuArg << "--gpu=" << fScreenIndex;
	BString leftArg;
	leftArg << "--anchor-left=" << (int32)myFrame.left;
	BString topArg;
	topArg << "--anchor-top=" << (int32)myFrame.top;
	const char* args[] = { gpuArg.String(), leftArg.String(), topArg.String() };
	be_roster->Launch("application/x-vnd.Haiku-SpielBarLite", 3, args);

	if (fLauncherButton != NULL)
		fLauncherButton->SetValue(B_CONTROL_ON);
}


BString
SurrogateDeskbarWindow::_QueryBdf() const
{
	BString bdf;

	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return bdf;

	BMessage request('gbdf');
	request.AddInt32("screen", fScreenIndex);

	BMessage reply;
	if (appServer.SendMessage(&request, &reply) == B_OK)
		reply.FindString("bdf", &bdf);

	return bdf;
}


BString
SurrogateDeskbarWindow::_SettingsPath() const
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return BString();

	// Multi-GPU: same BDF-keyed naming convention as GPUDesktop's own
	// per-screen settings files -- falls back to the raw discovery index
	// only if this card doesn't expose a PCI BDF.
	BString bdf = _QueryBdf();

	BString fileName("surrogate_deskbar_mode_");
	if (bdf.Length() > 0)
		fileName << bdf;
	else
		fileName << fScreenIndex;

	path.Append(fileName.String());
	return BString(path.Path());
}


void
SurrogateDeskbarWindow::_LoadMode()
{
	fMode = kDeskbarModeBackground;

	BString pathString = _SettingsPath();
	if (pathString.Length() == 0)
		return;

	BFile file(pathString.String(), B_READ_ONLY);
	if (file.InitCheck() != B_OK)
		return;

	BMessage settings;
	if (settings.Unflatten(&file) != B_OK)
		return;

	int32 mode = kDeskbarModeBackground;
	if (settings.FindInt32("mode", &mode) == B_OK
		&& mode == kDeskbarModeAutoRaise) {
		fMode = kDeskbarModeAutoRaise;
	}
}


void
SurrogateDeskbarWindow::_SaveMode()
{
	BString pathString = _SettingsPath();
	if (pathString.Length() == 0)
		return;

	BFile file(pathString.String(),
		B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK)
		return;

	BMessage settings;
	settings.AddInt32("mode", (int32)fMode);
	settings.Flatten(&file);
}


void
SurrogateDeskbarWindow::SetMode(DeskbarRaiseMode mode)
{
	if (fMode == mode)
		return;

	fMode = mode;

	if (fMode == kDeskbarModeAutoRaise) {
		fTopView->SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	} else {
		fTopView->SetEventMask(0);
		if (fIsRaised)
			_RaiseDeskbar(false);
	}

	_SaveMode();
}


void
SurrogateDeskbarWindow::HandleMouseMoved(BPoint screenWhere)
{
	if (fMode != kDeskbarModeAutoRaise)
		return;

	if (Frame().Contains(screenWhere)) {
		if (!fIsRaised)
			_RaiseDeskbar(true);
	} else {
		if (fIsRaised)
			_RaiseDeskbar(false);
	}
}


void
SurrogateDeskbarWindow::HandleMouseDown()
{
	// Multi-GPU: mirrors TBarView::MouseDown()'s own condition exactly --
	// only the "background" mode needs an explicit Activate() to come
	// forward on click (B_AVOID_FRONT otherwise suppresses the usual
	// click-to-front behavior). Auto-raise mode already brings itself
	// forward via proximity, so a click there shouldn't also fight over
	// system-wide activation.
	if (fMode == kDeskbarModeBackground)
		Activate(true);
}


void
SurrogateDeskbarWindow::_RaiseDeskbar(bool raise)
{
	fIsRaised = raise;

	// Multi-GPU: identical trick to the real Deskbar's own TBarView::
	// RaiseDeskbar() -- briefly switching to B_FLOATING_ALL_WINDOW_FEEL
	// moves this window to the front of the stacking order, then
	// immediately reverting to B_NORMAL_WINDOW_FEEL leaves it there
	// without making it permanently float above everything (which is
	// exactly the "always on top" behavior this whole feature exists to
	// avoid).
	if (raise) {
		SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
		SetFeel(B_NORMAL_WINDOW_FEEL);
	} else
		SendBehind(this);
}


void
SurrogateDeskbarWindow::_ShowConfigWindow()
{
	if (fConfigWindow != NULL) {
		fConfigWindow->Activate(true);
		return;
	}

	fConfigWindow = new(std::nothrow) ConfigWindow(this, fMode);
	if (fConfigWindow != NULL)
		fConfigWindow->Show();
}
