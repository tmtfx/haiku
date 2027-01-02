/*
 * Copyright 2001-2020, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Adrian Oanca, adioanca@cotty.iren.ro
 *		Stephan Aßmus, superstippi@gmx.de
 *		Axel Dörfler, axeld@pinc-software.de
 *		Andrej Spielmann, andrej.spielmann@seh.ox.ac.uk
 *		Brecht Machiels, brecht@mos6581.org
 *		Clemens Zeidler, haiku@clemens-zeidler.de
 *		Ingo Weinhold, ingo_weinhold@gmx.de
 *		Joseph Groover, looncraz@looncraz.net
 *		Tri-Edge AI
 *		Jacob Secunda, secundja@gmail.com
 */


/*!	Class used to encapsulate desktop management */


#include "Desktop.h"

#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <Debug.h>
#include <debugger.h>
#include <DirectWindow.h>
#include <edid.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <MessageFilter.h>
#include <Path.h>
#include <PthreadMutexLocker.h>
#include <Region.h>
#include <Roster.h>
#include <StringList.h>

#include <PrivateScreen.h>
#include <ServerProtocol.h>
#include <ServerReadOnlyMemory.h>
#include <ViewPrivate.h>
#include <WindowInfo.h>

#include "AccelerantHWInterface.h"
#include "AppServer.h"
#include "ClickTarget.h"
#include "DecorManager.h"
#include "DesktopSettingsPrivate.h"
#include "DrawingEngine.h"
#include "GlobalFontManager.h"
#include "HWInterface.h"
#include "RenderingBuffer.h"
#include "InputManager.h"
#include "Screen.h"
#include "ScreenManager.h"
#include "ServerApp.h"
#include "ServerConfig.h"
#include "ServerCursor.h"
#include "ServerWindow.h"
#include "SystemPalette.h"
#include "WindowPrivate.h"
#include "Window.h"
#include "Workspace.h"
#include "WorkspacesView.h"

#if TEST_MODE
#	include "EventStream.h"
#endif


//#define DEBUG_DESKTOP
#ifdef DEBUG_DESKTOP
#	define STRACE(a) printf a
#else
#	define STRACE(a) ;
#endif


static inline float
square_vector_length(float x, float y)
{
	return x * x + y * y;
}


static inline float
square_distance(const BPoint& a, const BPoint& b)
{
	return square_vector_length(a.x - b.x, a.y - b.y);
}


class KeyboardFilter : public EventFilter {
	public:
		KeyboardFilter(Desktop* desktop);

		virtual filter_result Filter(BMessage* message, EventTarget** _target,
			int32* _viewToken, BMessage* latestMouseMoved);
		virtual void RemoveTarget(EventTarget* target);

	private:
		void _UpdateFocus(int32 key, uint32 modifiers, EventTarget** _target);

		Desktop*		fDesktop;
		EventTarget*	fLastFocus;
		bigtime_t		fTimestamp;
};


class MouseFilter : public EventFilter {
public:
	MouseFilter(Desktop* desktop);

	virtual filter_result Filter(BMessage* message, EventTarget** _target,
		int32* _viewToken, BMessage* latestMouseMoved);

private:
	Desktop*	fDesktop;
	int32		fLastClickButtons;
	int32		fLastClickModifiers;
	int32		fResetClickCount;
	BPoint		fLastClickPoint;
	ClickTarget	fLastClickTarget;
};


//	#pragma mark -


KeyboardFilter::KeyboardFilter(Desktop* desktop)
	:
	fDesktop(desktop),
	fLastFocus(NULL),
	fTimestamp(0)
{
}


void
KeyboardFilter::_UpdateFocus(int32 key, uint32 modifiers, EventTarget** _target)
{
	if (!fDesktop->LockSingleWindow())
		return;

	EventTarget* focus = fDesktop->KeyboardEventTarget();

#if 0
	bigtime_t now = system_time();

	// TODO: this is a try to not steal focus from the current window
	//	in case you enter some text and a window pops up you haven't
	//	triggered yourself (like a pop-up window in your browser while
	//	you're typing a password in another window) - maybe this should
	//	be done differently, though (using something like B_LOCK_WINDOW_FOCUS)
	//	(at least B_WINDOW_ACTIVATED must be postponed)

	if (fLastFocus == NULL
		|| (focus != fLastFocus && now - fTimestamp > 100000)) {
		// if the time span between the key presses is very short
		// we keep our previous focus alive - this is safe even
		// if the target doesn't exist anymore, as we don't reset
		// it, and the event focus passed in is always valid (or NULL)
		*_target = focus;
		fLastFocus = focus;
	}
#endif
	*_target = focus;
	fLastFocus = focus;

	fDesktop->UnlockSingleWindow();

#if 0
	// we always allow to switch focus after the enter key has pressed
	if (key == B_ENTER || modifiers == B_COMMAND_KEY
		|| modifiers == B_CONTROL_KEY || modifiers == B_OPTION_KEY)
		fTimestamp = 0;
	else
		fTimestamp = now;
#endif
}


filter_result
KeyboardFilter::Filter(BMessage* message, EventTarget** _target,
	int32* /*_viewToken*/, BMessage* /*latestMouseMoved*/)
{
	int32 key = 0;
	int32 modifiers = 0;

	message->FindInt32("key", &key);
	message->FindInt32("modifiers", &modifiers);

	if ((message->what == B_KEY_DOWN || message->what == B_UNMAPPED_KEY_DOWN)) {
		// Check for safe video mode (shift + cmd + ctrl + escape)
		if (key == 0x01 && (modifiers & B_COMMAND_KEY) != 0
			&& (modifiers & B_CONTROL_KEY) != 0
			&& (modifiers & B_SHIFT_KEY) != 0) {
			system("screenmode --fall-back &");
			return B_SKIP_MESSAGE;
		}

		bool takeWindow = (modifiers & B_SHIFT_KEY) != 0
			|| fDesktop->MouseEventWindow() != NULL;
		if (key >= B_F1_KEY && key <= B_F12_KEY) {
			// workspace change

#if !TEST_MODE
			if ((modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY))
					== B_COMMAND_KEY)
#else
			if ((modifiers & B_CONTROL_KEY) != 0)
#endif
			{
				STRACE(("Set Workspace %" B_PRId32 "\n", key - 1));

				fDesktop->SetWorkspaceAsync(key - B_F1_KEY, takeWindow);
				return B_SKIP_MESSAGE;
			}
		} else if (key == 0x11
			&& (modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY))
					== B_COMMAND_KEY) {
			// switch to previous workspace (command + `)
			fDesktop->SetWorkspaceAsync(-1, takeWindow);
			return B_SKIP_MESSAGE;
		}
	}

	if (message->what == B_KEY_DOWN
		|| message->what == B_MODIFIERS_CHANGED
		|| message->what == B_UNMAPPED_KEY_DOWN
		|| message->what == B_INPUT_METHOD_EVENT)
		_UpdateFocus(key, modifiers, _target);

	return fDesktop->KeyEvent(message->what, key, modifiers);
}


void
KeyboardFilter::RemoveTarget(EventTarget* target)
{
	if (target == fLastFocus)
		fLastFocus = NULL;
}


//	#pragma mark -


MouseFilter::MouseFilter(Desktop* desktop)
	:
	fDesktop(desktop),
	fLastClickButtons(0),
	fLastClickModifiers(0),
	fResetClickCount(0),
	fLastClickPoint(),
	fLastClickTarget()
{
}


filter_result
MouseFilter::Filter(BMessage* message, EventTarget** _target, int32* _viewToken,
	BMessage* latestMouseMoved)
{
	BPoint where;
	if (message->FindPoint("where", &where) != B_OK)
		return B_DISPATCH_MESSAGE;

	int32 buttons;
	if (message->FindInt32("buttons", &buttons) != B_OK)
		buttons = 0;

	if (!fDesktop->LockAllWindows())
		return B_DISPATCH_MESSAGE;

	int32 viewToken = B_NULL_TOKEN;

	Window* window = fDesktop->MouseEventWindow();
	if (window == NULL)
		window = fDesktop->WindowAt(where);

	if (window != NULL) {
		// dispatch event to the window
		switch (message->what) {
			case B_MOUSE_DOWN:
			{
				int32 windowToken = window->ServerWindow()->ServerToken();

				// First approximation of click count validation. We reset the
				// click count when modifiers or pressed buttons have changed
				// or when we've got a different click target, or when the
				// previous click location is too far from the new one. We can
				// only check the window of the click target here; we'll recheck
				// after asking the window.
				int32 modifiers = message->FindInt32("modifiers");

				int32 originalClickCount = message->FindInt32("clicks");
				if (originalClickCount <= 0)
					originalClickCount = 1;

				int32 clickCount = originalClickCount;
				if (clickCount > 1) {
					if (modifiers != fLastClickModifiers
						|| buttons != fLastClickButtons
						|| !fLastClickTarget.IsValid()
						|| fLastClickTarget.WindowToken() != windowToken
						|| square_distance(where, fLastClickPoint) >= 16
						|| clickCount - fResetClickCount < 1) {
						clickCount = 1;
					} else
						clickCount -= fResetClickCount;
				}

				// notify the window
				ClickTarget clickTarget;
				window->MouseDown(message, where, fLastClickTarget, clickCount,
					clickTarget);

				// If the click target changed, always reset the click count.
				if (clickCount != 1 && clickTarget != fLastClickTarget)
					clickCount = 1;

				// update our click count management attributes
				fResetClickCount = originalClickCount - clickCount;
				fLastClickTarget = clickTarget;
				fLastClickButtons = buttons;
				fLastClickModifiers = modifiers;
				fLastClickPoint = where;

				// get the view token from the click target
				if (clickTarget.GetType() == ClickTarget::TYPE_WINDOW_CONTENTS)
					viewToken = clickTarget.WindowElement();

				// update the message's "clicks" field, if necessary
				if (clickCount != originalClickCount) {
					if (message->HasInt32("clicks"))
						message->ReplaceInt32("clicks", clickCount);
					else
						message->AddInt32("clicks", clickCount);
				}

				// notify desktop listeners
				fDesktop->NotifyMouseDown(window, message, where);
				break;
			}

			case B_MOUSE_UP:
				window->MouseUp(message, where, &viewToken);
				if (buttons == 0)
					fDesktop->SetMouseEventWindow(NULL);
				fDesktop->NotifyMouseUp(window, message, where);
				break;

			case B_MOUSE_MOVED:
				window->MouseMoved(message, where, &viewToken,
					latestMouseMoved == NULL || latestMouseMoved == message,
					false);
				fDesktop->NotifyMouseMoved(window, message, where);
				break;
		}

		if (viewToken != B_NULL_TOKEN) {
			fDesktop->SetViewUnderMouse(window, viewToken);

			*_viewToken = viewToken;
			*_target = &window->EventTarget();
		}
	} else if (message->what == B_MOUSE_DOWN) {
		// the mouse-down didn't hit a window -- reset the click target
		fResetClickCount = 0;
		fLastClickTarget = ClickTarget();
		fLastClickButtons = message->FindInt32("buttons");
		fLastClickModifiers = message->FindInt32("modifiers");
		fLastClickPoint = where;
	}

	if (window == NULL || viewToken == B_NULL_TOKEN) {
		// mouse is not over a window or over a decorator
		fDesktop->SetViewUnderMouse(window, B_NULL_TOKEN);
		fDesktop->SetCursor(NULL);

		*_target = NULL;
	}

	fDesktop->SetLastMouseState(where, buttons, window);

	fDesktop->NotifyMouseEvent(message);

	fDesktop->UnlockAllWindows();

	return B_DISPATCH_MESSAGE;
}


//	#pragma mark -


static inline uint32
workspace_to_workspaces(int32 index)
{
	return 1UL << index;
}


static inline bool
workspace_in_workspaces(int32 index, uint32 workspaces)
{
	return (workspaces & (1UL << index)) != 0;
}


//	#pragma mark -


Desktop::Desktop(uid_t userID, const char* targetScreen)
	:
	MessageLooper("desktop"),

	fUserID(userID),
	fTargetScreen(strdup(targetScreen)),
	fSettings(NULL),
	fSharedReadOnlyArea(-1),
	fApplicationsLock("application list"),
	fShutdownSemaphore(-1),
	fShutdownCount(0),
	fScreenLock("screen lock"),
	fDirectScreenLock("direct screen lock"),
	fDirectScreenTeam(-1),
	fCurrentWorkspace(0),
	fPreviousWorkspace(0),
	fAllWindows(kAllWindowList),
	fSubsetWindows(kSubsetList),
	fFocusList(kFocusList),
	fWorkspacesViews(false),

	fWorkspacesLock("workspaces list"),
	fWindowLock("window lock"),

	fMouseEventWindow(NULL),
	fWindowUnderMouse(NULL),
	fLockedFocusWindow(NULL),
	fViewUnderMouse(B_NULL_TOKEN),
	fLastMousePosition(B_ORIGIN),
	fLastMouseButtons(0),

	fFocus(NULL),
	fFront(NULL),
	fBack(NULL),

	fCompositor2DEnabled(false)
{
	memset(fLastWorkspaceFocus, 0, sizeof(fLastWorkspaceFocus));

	char name[B_OS_NAME_LENGTH];
	Desktop::_GetLooperName(name, sizeof(name));

	fMessagePort = create_port(DEFAULT_MONITOR_PORT_SIZE, name);
	if (fMessagePort < B_OK)
		return;

	fLink.SetReceiverPort(fMessagePort);

	// register listeners
	RegisterListener(&fStackAndTile);

	const DesktopListenerList& newListeners
		= gDecorManager.GetDesktopListeners();
	for (int i = 0; i < newListeners.CountItems(); i++)
 		RegisterListener(newListeners.ItemAt(i));
}


Desktop::~Desktop()
{
	delete_area(fSharedReadOnlyArea);
	delete_port(fMessagePort);

	free(fTargetScreen);
}


void
Desktop::RegisterListener(DesktopListener* listener)
{
	DesktopObservable::RegisterListener(listener, this);
}


/*!	This method is allowed to throw exceptions.
*/
status_t
Desktop::Init()
{
	if (fMessagePort < B_OK)
		return fMessagePort;

	// the system palette needs to be initialized before the
	// desktop settings, since it is used there already
	InitializeColorMap();

	const size_t areaSize = sizeof(server_read_only_memory);
	char name[B_OS_NAME_LENGTH];
	snprintf(name, sizeof(name), "d:%d:shared read only", fUserID);
	fSharedReadOnlyArea = create_area(name, (void **)&fServerReadOnlyMemory,
		B_ANY_ADDRESS, areaSize, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (fSharedReadOnlyArea < B_OK)
		return fSharedReadOnlyArea;

	fSettings.SetTo(new DesktopSettingsPrivate(fServerReadOnlyMemory));

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		_Windows(i).SetIndex(i);
		fWorkspaces[i].RestoreConfiguration(*fSettings->WorkspacesMessage(i));
	}

	status_t status = fVirtualScreen.SetConfiguration(*this,
		fWorkspaces[0].StoredScreenConfiguration(),
		fWorkspaces[0].CurrentScreenConfiguration());
	if (status != B_OK) {
		debug_printf("app_server: Failed to initialize virtual screen configuration: %s\n",
			strerror(status));
		return status;
	}

	if (fVirtualScreen.HWInterface() == NULL) {
		debug_printf("Could not initialize graphics output. Exiting.\n");
		return B_ERROR;
	}

	HWInterface()->SetDPMSMode(B_DPMS_ON);

	_UpdateActiveGpuScreens();

	// Restore brightness
	{
		Screen* screen = fVirtualScreen.ScreenAt(0);
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);

		screen_configuration* stored = fWorkspaces[0]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
		if (stored != NULL && stored->brightness > 0)
			HWInterface()->SetBrightness(stored->brightness);
	}

	// Restore 2D compositor preference
	{
		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
			path.Append("Screen_data");
			BFile file(path.Path(), B_READ_ONLY);
			if (file.InitCheck() == B_OK) {
				BPoint offset;
				file.Read(&offset, sizeof(BPoint));
				bool hw = true;
				file.Read(&hw, sizeof(bool));
				bool acc = false;
				file.Read(&acc, sizeof(bool));
				bool comp = false;
				if (file.Read(&comp, sizeof(bool)) == (ssize_t)sizeof(bool) && comp) {
					// Mirror the Screen preflet's own gate for enabling
					// the compositor checkbox in the first place
					// (ScreenWindow.cpp: hasSetCursorBitmap &&
					// hardwareCursorEnabled) instead of an unrelated
					// RAM/2D-hardware-acceleration heuristic that isn't
					// checked anywhere else (including the live toggle,
					// Desktop::SetCompositor2DEnabled) -- the compositor
					// itself blends in software and doesn't use 2D
					// hardware acceleration, so that check never
					// reflected a real requirement. Multi-GPU: the
					// compositor is still a single Desktop-wide switch,
					// so it only restores as enabled if every currently
					// active GPU -- not just one -- supports the
					// hardware cursor.
					if (AllActiveGpusHaveHardwareCursor() && hw)
						fCompositor2DEnabled = true;
				}
			}
		}
	}

	// now that the mode is set, see if we should increase the default font size
	if (fSettings->DefaultPlainFont() == *gFontManager->DefaultPlainFont()
			&& !fSettings->DidLoadFontSettings()) {
		float fontSize = fSettings->DefaultPlainFont().Size();
		gScreenManager->Lock();
		Screen* screen = gScreenManager->ScreenAt(0);
		if (screen != NULL) {
			display_mode mode;
			screen->GetMode(mode);

			if (mode.virtual_width > 3840 && mode.virtual_height > 2160)
				fontSize *= 2.0f;
			else if (mode.virtual_width > 1920 && mode.virtual_height > 1080)
				fontSize *= 1.5f;
		}
		gScreenManager->Unlock();

		// modify settings without saving them
		const_cast<ServerFont&>(fSettings->DefaultPlainFont()).SetSize(fontSize);
		const_cast<ServerFont&>(fSettings->DefaultBoldFont()).SetSize(fontSize);
		const_cast<ServerFont&>(fSettings->DefaultFixedFont()).SetSize(fontSize);
		const_cast<menu_info&>(fSettings->MenuInfo()).font_size = fontSize;
	}

#if 1
	// Migrate old default UI control color to the new one.
	// TODO: Drop this after R1/beta6 is released!
	if (fSettings->UIColor(B_CONTROL_BACKGROUND_COLOR) == make_color(245, 245, 245)
			&& fSettings->ControlLook().IsEmpty()) {
		rgb_color newControlBackground = make_color(222, 222, 222);
		fSettings->SetUIColor(B_CONTROL_BACKGROUND_COLOR, newControlBackground);
		fSettings->SetUIColor(B_SCROLL_BAR_THUMB_COLOR, newControlBackground);
	}
#endif

	fCursorManager.InitializeCursors(fSettings->DefaultBoldFont().Size() / 12.0f);

	// Multi-GPU: the cursor belongs to whichever screen the current
	// workspace is displayed on -- not Desktop::HWInterface() (the
	// single, stable, NOT focus-resolved interface every unrelated
	// caller elsewhere depends on, see its own comment), and not
	// fVirtualScreen.HWInterface() either (only ever the last screen
	// VirtualScreen::AddScreen() iterated over, unrelated to focus).
	// This narrow, call-site-local resolution is the fix; it does not
	// touch the general accessor's behavior for anyone else.
	::HWInterface* focusedInterface = ScreenForWorkspace(fCurrentWorkspace)->HWInterface();
	focusedInterface->MoveCursorTo(
		fVirtualScreen.Frame().Width() / 2,
		fVirtualScreen.Frame().Height() / 2);

#if TEST_MODE
	gInputManager->AddStream(new InputServerStream);
#endif

	EventStream* stream = focusedInterface->CreateEventStream();
	if (stream == NULL)
		stream = gInputManager->GetStream();

	fEventDispatcher.SetDesktop(this);
	fEventDispatcher.SetTo(stream);
	if (fEventDispatcher.InitCheck() != B_OK)
		_LaunchInputServer();

	fEventDispatcher.SetHWInterface(focusedInterface);

	fEventDispatcher.SetMouseFilter(new MouseFilter(this));
	fEventDispatcher.SetKeyboardFilter(new KeyboardFilter(this));

	// draw the background

	// Multi-GPU: seed clipping/background for EVERY active screen here,
	// not just fCurrentWorkspace's (always the primary's row at boot) --
	// _RebuildClippingForAllWindows()/_SetBackground() default to
	// fCurrentWorkspace when given none, so a single unparameterized call
	// only ever initializes the screen that happens to have focus at
	// this exact moment. Nothing else in Desktop::Init() ever visits a
	// secondary screen's own row (that only happens if/when the user
	// actually switches a workspace there), so without this loop a
	// secondary GPU's framebuffer is never actually drawn to by
	// app_server at all -- whatever was left in its VRAM before this
	// point (kernel boot-splash leftovers, raw post-reset garbage) just
	// stays on screen, looking exactly like "random corruption" while
	// app_server itself runs perfectly fine and never touches it.
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		Screen* screen = fActiveGpuScreens.ItemAt(i);
		int32 workspace = screen->DisplayedWorkspace();
		if (workspace < 0)
			workspace = fCurrentWorkspace;

		BRegion stillAvailableOnScreen;
		_RebuildClippingForAllWindows(stillAvailableOnScreen, workspace);
		_SetBackground(stillAvailableOnScreen, screen);
	}

	SetCursor(NULL);
		// this will set the default cursor

	focusedInterface->SetCursorVisible(true);

	return B_OK;
}


/*!	\brief Send a quick (no attachments) message to all applications.

	Quite useful for notification for things like server shutdown, system
	color changes, etc.
*/
void
Desktop::BroadcastToAllApps(int32 code)
{
	BAutolock locker(fApplicationsLock);

	for (int32 i = fApplications.CountItems(); i-- > 0;)
		fApplications.ItemAt(i)->PostMessage(code);
}


/*!	\brief Send a quick (no attachments) message to all windows.
*/
void
Desktop::BroadcastToAllWindows(int32 code)
{
	AutoReadLocker _(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		window->ServerWindow()->PostMessage(code);
	}
}


/*!	\brief Send a message to all client applications.
*/
void
Desktop::BroadcastToAllClients(BMessage* message)
{
	BAutolock appListLock(fApplicationsLock);
	for (int32 i = fApplications.CountItems(); i-- > 0;)
		fApplications.ItemAt(i)->SendMessageToClient(message);
}


int32
Desktop::GetAllWindowTargets(DelayedMessage& message)
{
	AutoReadLocker _(fWindowLock);
	int32 count = 0;

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		message.AddTarget(window->ServerWindow()->MessagePort());
		++count;
	}

	return count;
}


int32
Desktop::GetAllAppTargets(DelayedMessage& message)
{
	BAutolock _(fApplicationsLock);

	for (int32 index = 0; index < fApplications.CountItems(); ++index)
		message.AddTarget(fApplications.ItemAt(index)->MessagePort());

	return fApplications.CountItems();
}


filter_result
Desktop::KeyEvent(uint32 what, int32 key, int32 modifiers)
{
	filter_result result = B_DISPATCH_MESSAGE;
	if (LockAllWindows()) {
		Window* window = MouseEventWindow();
		if (window == NULL)
			window = WindowAt(fLastMousePosition);

		if (window != NULL) {
			if (what == B_MODIFIERS_CHANGED)
				window->ModifiersChanged(modifiers);
		}

		if (NotifyKeyPressed(what, key, modifiers))
			result = B_SKIP_MESSAGE;

		UnlockAllWindows();
	}

	return result;
}


// #pragma mark - Mouse and cursor methods


void
Desktop::SetCursor(ServerCursor* newCursor)
{
	AutoWriteLocker _(fWindowLock);

	if (newCursor == NULL)
		newCursor = fCursorManager.GetCursor(B_CURSOR_ID_SYSTEM_DEFAULT);

	if (newCursor == fCursor)
		return;

	fCursor.SetTo(newCursor, false);

	if (!fManagementCursor.IsSet())
		_SetCursorOnAllScreens(newCursor);
}


ServerCursorReference
Desktop::Cursor() const
{
	return fCursor;
}


void
Desktop::SetManagementCursor(ServerCursor* newCursor)
{
	AutoWriteLocker _(fWindowLock);

	if (newCursor == fManagementCursor)
		return;

	fManagementCursor.SetTo(newCursor, false);

	_SetCursorOnAllScreens(newCursor != NULL ? newCursor : fCursor.Get());
}


/*!	Multi-GPU: Desktop::HWInterface() (used directly here until this fix) is
	the single, stable, not-focus-resolved interface every unrelated caller
	depends on (see its own comment) -- it only ever points at the primary.
	The cursor *shape* (as opposed to just visibility, handled separately in
	_SetWorkspace()) was therefore only ever being set on the primary's own
	HWInterface; a secondary screen's interface never received a cursor
	bitmap at all, so SetCursorVisible(true) there had nothing to actually
	draw. Apply the shape to every active screen's interface instead, so
	whichever one becomes the focus target later already has the right
	cursor ready to show.
*/
void
Desktop::_SetCursorOnAllScreens(ServerCursor* cursor)
{
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		::HWInterface* interface = fActiveGpuScreens.ItemAt(i)->HWInterface();
		if (interface != NULL)
			interface->SetCursor(cursor);
	}
}


void
Desktop::SetLastMouseState(const BPoint& position, int32 buttons,
	Window* windowUnderMouse)
{
	// The all-window-lock is write-locked.
	fLastMousePosition = position;
	fLastMouseButtons = buttons;

	if (fLastMouseButtons == 0 && fLockedFocusWindow) {
		fLockedFocusWindow = NULL;
		if (fSettings->FocusFollowsMouse())
			SetFocusWindow(windowUnderMouse);
	}
}


void
Desktop::GetLastMouseState(BPoint* position, int32* buttons) const
{
	*position = fLastMousePosition;
	*buttons = fLastMouseButtons;
}


//	#pragma mark - Screen methods


status_t
Desktop::SetScreenMode(int32 workspace, int32 id, const display_mode& mode,
	bool makeDefault)
{
	AutoWriteLocker _(fWindowLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);
	if (screen == NULL)
		return B_NAME_NOT_FOUND;

	// Multi-GPU: whether this screen's own hardware should be touched
	// live right now depends on whether \a workspace is the one THIS
	// SCREEN is currently displaying (Screen::DisplayedWorkspace()) --
	// not whether it's the globally-focused workspace (fCurrentWorkspace,
	// a single, Desktop-wide concept unrelated to which screen a given
	// workspace actually belongs to). A screen can be live and visible
	// while a *different* screen's row has keyboard/mouse focus; using
	// fCurrentWorkspace here meant setting a secondary GPU's resolution
	// while sitting on another screen's own workspace only ever updated
	// the stored configuration, with no visible effect until the user
	// actually switched to that screen's own workspace. Single-GPU
	// behavior is unchanged: the one screen's DisplayedWorkspace() is
	// always kept equal to fCurrentWorkspace by _SetWorkspace()/Init().
	bool isDisplayedWorkspace = workspace == screen->DisplayedWorkspace();

	// Check if the mode has actually changed

	if (isDisplayedWorkspace) {
		// retrieve from current screen
		display_mode oldMode;
		screen->GetMode(oldMode);

		if (!memcmp(&oldMode, &mode, sizeof(display_mode)))
			return B_OK;

		// Set the new one

		_SuspendDirectFrameBufferAccess();

		AutoWriteLocker locker(fScreenLock);

		status_t status = screen->SetMode(mode);
		if (status != B_OK) {
			locker.Unlock();

			_ResumeDirectFrameBufferAccess();
			return status;
		}
	} else {
		// retrieve from settings
		screen_configuration* configuration
			= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(
				screen->ID());
		if (configuration != NULL
			&& !memcmp(&configuration->mode, &mode, sizeof(display_mode)))
			return B_OK;
	}

	// Update our configurations

	monitor_info info;
	bool hasInfo = screen->GetMonitorInfo(info) == B_OK;

	fWorkspaces[workspace].CurrentScreenConfiguration().Set(id,
		hasInfo ? &info : NULL, screen->Frame(), mode);
	if (makeDefault) {
		fWorkspaces[workspace].StoredScreenConfiguration().Set(id,
			hasInfo ? &info : NULL, screen->Frame(), mode);
		StoreWorkspaceConfiguration(workspace);
	}

	_ScreenChanged(screen);
	if (isDisplayedWorkspace)
		_ResumeDirectFrameBufferAccess();

	return B_OK;
}


status_t
Desktop::GetScreenMode(int32 workspace, int32 id, display_mode& mode)
{
	AutoReadLocker _(fScreenLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);

	if (workspace == fCurrentWorkspace) {
		// retrieve from current screen
		if (screen == NULL)
			return B_NAME_NOT_FOUND;

		screen->GetMode(mode);
		return B_OK;
	}

	// retrieve from settings
	screen_configuration* configuration
		= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(id);
	if (configuration == NULL && screen != NULL) {
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);
		configuration = fWorkspaces[workspace]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
	}
	if (configuration == NULL)
		return B_NAME_NOT_FOUND;

	mode = configuration->mode;
	return B_OK;
}


status_t
Desktop::GetScreenFrame(int32 workspace, int32 id, BRect& frame)
{
	AutoReadLocker _(fScreenLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);

	if (workspace == fCurrentWorkspace) {
		// retrieve from current screen
		if (screen == NULL)
			return B_NAME_NOT_FOUND;

		frame = screen->Frame();
		return B_OK;
	}

	// retrieve from settings
	screen_configuration* configuration
		= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(id);
	if (configuration == NULL && screen != NULL) {
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);
		configuration = fWorkspaces[workspace]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
	}
	if (configuration == NULL)
		return B_NAME_NOT_FOUND;

	frame = configuration->frame;
	return B_OK;
}


void
Desktop::RevertScreenModes(uint32 workspaces)
{
	if (workspaces == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	for (int32 workspace = 0; workspace < kMaxWorkspaces; workspace++) {
		if ((workspaces & (1U << workspace)) == 0)
			continue;

		// Revert all screens on this workspace

		// TODO: ideally, we would know which screens to revert - this way, too
		// many of them could be reverted

		for (int32 index = 0; index < fVirtualScreen.CountScreens(); index++) {
			Screen* screen = fVirtualScreen.ScreenAt(index);
			monitor_info info;
			bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);

			// retrieve configurations
			screen_configuration* stored = fWorkspaces[workspace]
				.StoredScreenConfiguration().BestFit(screen->ID(),
					hasInfo ? &info : NULL);
			screen_configuration* current = fWorkspaces[workspace]
				.CurrentScreenConfiguration().GetByID(screen->ID());

			if ((stored != NULL && current != NULL
					&& !memcmp(&stored->mode, &current->mode,
							sizeof(display_mode)))
				|| (stored == NULL && current == NULL))
				continue;

			if (stored == NULL) {
				fWorkspaces[workspace].CurrentScreenConfiguration()
					.Remove(current);

				if (workspace == fCurrentWorkspace) {
					_SuspendDirectFrameBufferAccess();
					_SetCurrentWorkspaceConfiguration();
					_ResumeDirectFrameBufferAccess();
				}
			} else
				SetScreenMode(workspace, screen->ID(), stored->mode, false);
		}
	}
}


status_t
Desktop::SetBrightness(int32 id, float brightness)
{
	// Multi-GPU: target the specific screen \a id refers to, not
	// whichever one happens to be active for the current workspace --
	// otherwise a brightness change issued for one GPU's tab could
	// silently land on a different GPU's hardware while still being
	// recorded under the requested id's configuration.
	Screen* targetScreen = fVirtualScreen.ScreenByID(id);
	::HWInterface* interface = targetScreen != NULL
		? targetScreen->HWInterface() : HWInterface();

	status_t result = interface->SetBrightness(brightness);

	if (result == B_OK) {
		screen_configuration* current = fWorkspaces[0].CurrentScreenConfiguration().GetByID(id);
		if (current != NULL) {
			interface->GetBrightness(&brightness);
			current->brightness = brightness;

			// Save brightness for next boot
			fWorkspaces[0].StoredScreenConfiguration().Set(id,
				current->has_info ? &current->info : NULL, current->frame, current->mode, brightness);
			StoreWorkspaceConfiguration(0);
		}
	}

	return result;
}


status_t
Desktop::LockDirectScreen(team_id team)
{
	// TODO: BWindowScreens should use the same mechanism as BDirectWindow,
	// which would make this method superfluous.

	status_t status = fDirectScreenLock.LockWithTimeout(1000000L);
	if (status == B_OK)
		fDirectScreenTeam = team;

	return status;
}


status_t
Desktop::UnlockDirectScreen(team_id team)
{
	if (fDirectScreenTeam == team) {
		fDirectScreenLock.Unlock();
		fDirectScreenTeam = -1;
		return B_OK;
	}

	return B_PERMISSION_DENIED;
}


// #pragma mark - Workspaces methods


/*!	Changes the current workspace to the one specified by \a index.
*/
void
Desktop::SetWorkspaceAsync(int32 index, bool moveFocusWindow)
{
	BPrivate::LinkSender link(MessagePort());
	link.StartMessage(AS_ACTIVATE_WORKSPACE);
	link.Attach<int32>(index);
	link.Attach<bool>(moveFocusWindow);
	link.Flush();
}


/*!	Changes the current workspace to the one specified by \a index.
	You must not hold any window lock when calling this method.
*/
void
Desktop::SetWorkspace(int32 index, bool moveFocusWindow)
{
	LockAllWindows();
	DesktopSettings settings(this);

	if (index < 0 || index >= settings.WorkspacesCount()
		|| index == fCurrentWorkspace) {
		UnlockAllWindows();
		return;
	}

	_SetWorkspace(index, moveFocusWindow);
	UnlockAllWindows();

	_SendFakeMouseMoved();
}


status_t
Desktop::SetWorkspacesLayout(int32 newColumns, int32 newRows)
{
	int32 newCount = newColumns * newRows;
	if (newCount < 1 || newCount > kMaxWorkspaces)
		return B_BAD_VALUE;

	if (!LockAllWindows())
		return B_ERROR;

	fSettings->SetWorkspacesLayout(newColumns, newRows);

	// either update the workspaces window, or switch to
	// the last available workspace - which will update
	// the workspaces window automatically
	bool workspaceChanged = CurrentWorkspace() >= newCount;
	if (workspaceChanged)
		_SetWorkspace(newCount - 1);
	else
		_WindowChanged(NULL);

	UnlockAllWindows();

	if (workspaceChanged)
		_SendFakeMouseMoved();

	return B_OK;
}


/*!	Returns the virtual screen frame of the workspace specified by \a index.
*/
BRect
Desktop::WorkspaceFrame(int32 index) const
{
	BRect frame;
	if (index == fCurrentWorkspace)
		frame = fVirtualScreen.Frame();
	else if (index >= 0 && index < fSettings->WorkspacesCount()) {
		BMessage screenData;
		if (fSettings->WorkspacesMessage(index)->FindMessage("screen",
				&screenData) != B_OK
			|| screenData.FindRect("frame", &frame) != B_OK) {
			frame = fVirtualScreen.Frame();
		}
	}

	return frame;
}


/*!	\brief Stores the workspace configuration.
	You must hold the window lock when calling this method.
*/
void
Desktop::StoreWorkspaceConfiguration(int32 index)
{
	// Retrieve settings

	BMessage settings;
	fWorkspaces[index].StoreConfiguration(settings);

	// and store them

	fSettings->SetWorkspacesMessage(index, settings);
	fSettings->Save(kWorkspacesSettings);
}


void
Desktop::AddWorkspacesView(WorkspacesView* view)
{
	if (view->Window() == NULL || view->Window()->IsHidden())
		return;

	BAutolock _(fWorkspacesLock);

	if (!fWorkspacesViews.HasItem(view))
		fWorkspacesViews.AddItem(view);
}


void
Desktop::RemoveWorkspacesView(WorkspacesView* view)
{
	BAutolock _(fWorkspacesLock);
	fWorkspacesViews.RemoveItem(view);
}


//	#pragma mark - Methods for Window manipulation


/*!	\brief Activates or focusses the window based on the pointer position.
*/
void
Desktop::SelectWindow(Window* window)
{
	if (fSettings->ClickToFocusMouse()) {
		// Only bring the window to front when it is not the window under the
		// mouse pointer. This should result in sensible behaviour.
		if (window != fWindowUnderMouse
			|| (window == fWindowUnderMouse && window != FocusWindow()))
			ActivateWindow(window);
		else
			SetFocusWindow(window);
	} else
		ActivateWindow(window);
}


/*!	\brief Tries to move the specified window to the front of the screen,
		and make it the focus window.

	If there are any modal windows on this screen, it might not actually
	become the frontmost window, though, as modal windows stay in front
	of their subset.
*/
void
Desktop::ActivateWindow(Window* window)
{
	STRACE(("ActivateWindow(%p, %s)\n", window, window
		? window->Title() : "<none>"));

	if (window == NULL) {
		fBack = NULL;
		fFront = NULL;
		return;
	}
	if (window->Workspaces() == 0 && window->IsNormal())
		return;

	AutoWriteLocker allWindowLocker(fWindowLock);

	NotifyWindowActivated(window);

	bool windowOnOtherWorkspace = !window->InWorkspace(fCurrentWorkspace);
	if (windowOnOtherWorkspace
		&& (window->Flags() & B_NOT_ANCHORED_ON_ACTIVATE) == 0) {
		if ((window->Flags() & B_NO_WORKSPACE_ACTIVATION) == 0) {
			// Switch to the workspace on which this window is
			// (we'll take the first one that the window is on)
			uint32 workspaces = window->Workspaces();
			for (int32 i = 0; i < fSettings->WorkspacesCount(); i++) {
				uint32 workspace = workspace_to_workspaces(i);
				if (workspaces & workspace) {
					SetWorkspace(i);
					windowOnOtherWorkspace = false;
					break;
				}
			}
		} else
			return;
	}

	if (windowOnOtherWorkspace) {
		if (!window->IsNormal()) {
			// Bring a window to front that this floating window belongs to
			Window* front = _LastFocusSubsetWindow(window);
			if (front == NULL) {
				// We can't do anything about those.
				return;
			}

			ActivateWindow(front);

			if (!window->InWorkspace(fCurrentWorkspace)) {
				// This window can't be made active
				return;
			}
		} else {
			// Bring the window to the current workspace
			// TODO: what if this window is on multiple workspaces?!?
			uint32 workspaces = workspace_to_workspaces(fCurrentWorkspace);
			SetWindowWorkspaces(window, workspaces);
		}
	}

	if (window->IsMinimized()) {
		// Unlike WindowAction(), this is called from the application itself,
		// so we will just unminimize the window here.
		window->SetMinimized(false);
		ShowWindow(window);
	}

	if (window == FrontWindow()) {
		// see if there is a normal B_AVOID_FRONT window still in front of us
		Window* avoidsFront = window->NextWindow(fCurrentWorkspace);
		while (avoidsFront && avoidsFront->IsNormal()
			&& (avoidsFront->Flags() & B_AVOID_FRONT) == 0) {
			avoidsFront = avoidsFront->NextWindow(fCurrentWorkspace);
		}

		if (avoidsFront == NULL) {
			// we're already the frontmost window, we might just not have focus
			// yet
			if ((window->Flags() & B_AVOID_FOCUS) == 0)
				SetFocusWindow(window);
			return;
		}
	}

	WindowList windows(kWorkingList);
	Window* frontmost = window->Frontmost();
	const Window* lastWindowUnderMouse = fWindowUnderMouse;

	CurrentWindows().RemoveWindow(window);
	windows.AddWindow(window);
	window->MoveToTopStackLayer();

	if (frontmost != NULL && frontmost->IsModal()) {
		// all modal windows follow their subsets to the front
		// (ie. they are staying in front of them, but they are
		// not supposed to change their order because of that)

		Window* nextModal;
		for (Window* modal = frontmost; modal != NULL; modal = nextModal) {
			// get the next modal window
			nextModal = modal->NextWindow(fCurrentWorkspace);
			while (nextModal != NULL && !nextModal->IsModal()) {
				nextModal = nextModal->NextWindow(fCurrentWorkspace);
			}
			if (nextModal != NULL && !nextModal->HasInSubset(window))
				nextModal = NULL;

			CurrentWindows().RemoveWindow(modal);
			windows.AddWindow(modal);
		}
	}

	_BringWindowsToFront(windows, kWorkingList, true);

	if ((window->Flags() & B_AVOID_FOCUS) == 0)
		SetFocusWindow(window);

	bool sendFakeMouseMoved = _CheckSendFakeMouseMoved(lastWindowUnderMouse);

	allWindowLocker.Unlock();

	if (sendFakeMouseMoved)
		_SendFakeMouseMoved();
}


void
Desktop::SendWindowBehind(Window* window, Window* behindOf, bool sendStack)
{
	if (!LockAllWindows())
		return;

	Window* orgWindow = window;
	WindowStack* stack = window->GetWindowStack();
	if (sendStack && stack != NULL)
		window = stack->TopLayerWindow();

	// TODO: should the "not in current workspace" be handled anyway?
	//	(the code below would have to be changed then, though)
	if (window == BackWindow()
		|| !window->InWorkspace(fCurrentWorkspace)
		|| (behindOf != NULL && !behindOf->InWorkspace(fCurrentWorkspace))) {
		UnlockAllWindows();
		return;
	}

	// Is this a valid behindOf window?
	if (behindOf != NULL && window->HasInSubset(behindOf))
		behindOf = NULL;

	// what is currently visible of the window
	// might be dirty after the window is send to back
	BRegion dirty(window->VisibleRegion());

	Window* backmost = window->Backmost(behindOf);
	const Window* lastWindowUnderMouse = fWindowUnderMouse;

	CurrentWindows().RemoveWindow(window);
	CurrentWindows().AddWindow(window, backmost
		? backmost->NextWindow(fCurrentWorkspace) : BackWindow());

	BRegion dummy;
	_RebuildClippingForAllWindows(dummy);

	// only redraw the top layer window to avoid flicker
	if (sendStack) {
		// mark everything dirty that is no longer visible
		BRegion clean(window->VisibleRegion());
		dirty.Exclude(&clean);
		MarkDirty(dirty);
	}

	_UpdateFronts();
	if (fSettings->FocusFollowsMouse())
		SetFocusWindow(WindowAt(fLastMousePosition));
	else if (fSettings->NormalMouse())
		SetFocusWindow(NULL);

	_WindowChanged(window);

	if (sendStack && stack != NULL) {
		for (int32 i = 0; i < stack->CountWindows(); i++) {
			Window* stackWindow = stack->LayerOrder().ItemAt(i);
			if (stackWindow == window)
				continue;
			SendWindowBehind(stackWindow, behindOf, false);
		}
	}

	bool sendFakeMouseMoved = _CheckSendFakeMouseMoved(lastWindowUnderMouse);
	NotifyWindowSentBehind(orgWindow, behindOf);

	UnlockAllWindows();

	if (sendFakeMouseMoved)
		_SendFakeMouseMoved();
}


void
Desktop::ShowWindow(Window* window)
{
	if (!window->IsHidden())
		return;

	AutoWriteLocker locker(fWindowLock);

	window->SetHidden(false);
	fFocusList.AddWindow(window);

	// Multi-GPU: show it if ANY of its own workspaces is the one its own
	// screen is currently displaying right now -- not just whether it's
	// on the globally-focused CurrentWorkspace(). A window created on a
	// secondary screen's own currently-displayed workspace (eg. the
	// surrogate Desktop app, launched at boot while the primary has
	// focus) must appear there right away instead of staying invisible
	// until some later, unrelated workspace switch. Special handling for
	// floating windows, as they can only be shown if their subset is.
	int32 displayedWorkspace = _DisplayedWorkspaceFor(window);

	if (displayedWorkspace >= 0
		|| (window->IsFloating() && _LastFocusSubsetWindow(window) != NULL)) {
		_ShowWindow(window, true, displayedWorkspace);
		_UpdateSubsetWorkspaces(window);

		// Only steal system-wide input focus if this is actually
		// appearing on the globally-focused screen -- a window popping
		// up on a different, non-focused screen (or the floating-subset
		// case above, which is itself tied to the focused screen's own
		// subset owner) has no business grabbing focus away from
		// whatever the user is doing elsewhere.
		if (displayedWorkspace < 0 || displayedWorkspace == fCurrentWorkspace)
			ActivateWindow(window);
	} else {
		// then we don't need to send the fake mouse event either
		_WindowChanged(window);
		return;
	}

	if (window->HasWorkspacesViews()) {
		// find workspaces views in view hierarchy
		BAutolock _(fWorkspacesLock);
		window->FindWorkspacesViews(fWorkspacesViews);
	}

	// If the mouse cursor is directly over the newly visible window,
	// we'll send a fake mouse moved message to the window, so that
	// it knows the mouse is over it.

	_SendFakeMouseMoved(window);
}


void
Desktop::HideWindow(Window* window, bool fromMinimize)
{
	if (window->IsHidden())
		return;

	if (!LockAllWindows())
		return;

	window->SetHidden(true);
	fFocusList.RemoveWindow(window);

	if (fMouseEventWindow == window) {
		// Make its decorator lose the current mouse action
		BMessage message;
		int32 viewToken;
		window->MouseUp(&message, fLastMousePosition, &viewToken);

		fMouseEventWindow = NULL;
	}

	if (fLockedFocusWindow == window) {
		// Remove the focus lock so the focus can be changed below
		fLockedFocusWindow = NULL;
	}

	int32 displayedWorkspace = _DisplayedWorkspaceFor(window);
	if (displayedWorkspace >= 0) {
		_UpdateSubsetWorkspaces(window);
		_HideWindow(window, displayedWorkspace);
		_UpdateFronts();
	} else
		_WindowChanged(window);

	if (FocusWindow() == window)
		SetFocusWindow();

	_WindowRemoved(window);

	if (window->HasWorkspacesViews()) {
		// remove workspaces views from this window
		BObjectList<WorkspacesView> list(false);
		window->FindWorkspacesViews(list);

		BAutolock _(fWorkspacesLock);

		while (WorkspacesView* view = list.RemoveItemAt(0)) {
			fWorkspacesViews.RemoveItem(view);
		}
	}

	NotifyWindowHidden(window, fromMinimize);

	UnlockAllWindows();

	if (window == fWindowUnderMouse)
		_SendFakeMouseMoved();
}


void
Desktop::MinimizeWindow(Window* window, bool minimize)
{
	if (!LockAllWindows())
		return;

	if (minimize && !window->IsHidden()) {
		HideWindow(window, true);
		window->SetMinimized(minimize);
		NotifyWindowMinimized(window, minimize);
	} else if (!minimize && window->IsHidden()) {
		ActivateWindow(window);
			// this will unminimize the window for us
		NotifyWindowMinimized(window, minimize);
	}

	UnlockAllWindows();
}


void
Desktop::MoveWindowBy(Window* window, float x, float y, int32 workspace)
{
	if (x == 0 && y == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	Window* topWindow = window->TopLayerStackWindow();
	if (topWindow != NULL)
		window = topWindow;

	if (workspace == -1)
		workspace = fCurrentWorkspace;

	// Multi-GPU: whether "workspace" is actually being displayed live
	// right now, on ITS OWN screen -- not whether it's the one with
	// global focus. A window being moved on a secondary screen's own
	// currently-displayed workspace is genuinely visible there in real
	// time and must actually move on screen (the branch below); only a
	// workspace that isn't being shown anywhere should fall back to
	// anchor-only bookkeeping. Without this, moving a window on a
	// secondary screen while the primary had focus never actually moved
	// it -- only its workspace anchor silently drifted away from its
	// real, unchanged on-screen position, by the exact move delta, every
	// single time. The next cross-screen switch back to that workspace
	// then "caught up" by snapping the window to that drifted anchor,
	// which is what made it look like it jumped to an arbitrary fixed
	// point.
	Screen* workspaceScreen = ScreenForWorkspace(workspace);
	bool workspaceIsDisplayed = workspaceScreen != NULL
		&& workspaceScreen->DisplayedWorkspace() == workspace;

	if (!window->IsVisible() || !workspaceIsDisplayed) {
		if (!workspaceIsDisplayed) {
			WindowStack* stack = window->GetWindowStack();
			if (stack != NULL) {
				for (int32 s = 0; s < stack->CountWindows(); s++) {
					Window* stackWindow = stack->WindowAt(s);
					// move the window on another workspace - this doesn't
					// change it's current position
					if (stackWindow->Anchor(workspace).position
						== kInvalidWindowPosition) {
						stackWindow->Anchor(workspace).position
							= stackWindow->Frame().LeftTop();
					}

					stackWindow->Anchor(workspace).position += BPoint(x, y);
					stackWindow->SetPriorWorkspace(workspace);
					_WindowChanged(stackWindow);
				}
			}
		} else
			window->MoveBy((int32)x, (int32)y);

		NotifyWindowMoved(window);
		return;
	}

	// the dirty region starts with the visible area of the window being moved
	BRegion newDirtyRegion(window->VisibleRegion());

	// stop direct frame buffer access
	bool direct = false;
	if (window->ServerWindow()->IsDirectlyAccessing()) {
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
		direct = true;
	}

	window->MoveBy((int32)x, (int32)y);

	// Multi-GPU: keep this workspace's own anchor for the window in sync
	// with its real new position right away, instead of relying solely
	// on the "leaving workspace" bookkeeping in _SetWorkspace() to
	// refresh it -- that bookkeeping is deliberately skipped for a
	// cross-screen departure (a screen that isn't being left at all has
	// no reason to touch its own windows), so a window that's only ever
	// left by jumping to a DIFFERENT screen would otherwise never get
	// its anchor refreshed again after this point. Confirmed on real
	// hardware: without this, a window on a secondary screen snapped
	// back to a stale, no-longer-accurate position every time that
	// screen's workspace was re-entered, regardless of how many times
	// it had actually (and correctly) been moved since.
	window->Anchor(workspace).position = window->Frame().LeftTop();

	BRegion background;
	_RebuildClippingForAllWindows(background, workspace);

	if ((window->Flags() & kWindowAlphaCompositingFlag) == 0) {
		// construct the region that is possible to be blitted
		// to move the contents of the window
		BRegion copyRegion(window->VisibleRegion());
		copyRegion.OffsetBy((int32)-x, (int32)-y);
		copyRegion.IntersectWith(&newDirtyRegion);
			// newDirtyRegion == the windows old visible region

		// include the the new visible region of the window being
		// moved into the dirty region (for now)
		newDirtyRegion.Include(&window->VisibleRegion());

		// NOTE: Having all windows locked should prevent any
		// problems with locking the drawing engine here.
		//
		// Multi-GPU: this blit slides pixels that are ALREADY on the real
		// screen, so it must go through the SCREEN's own HWInterface --
		// window->GetDrawingEngine() is NOT reliably that: with the 2D
		// compositor enabled and a backing store allocated for this
		// window, Window::AllocateBackingStore() rebinds that same
		// DrawingEngine object to the window's own off-screen bitmap
		// instead (BitmapHWInterface, origin-shifted via
		// SetWindowOrigin()) -- sliding pixels there by the move delta
		// corrupts the window's own rendered content instead of moving
		// it on screen. Confirmed on real hardware: with the compositor
		// on, dragging an ordinary window made it progressively
		// disappear (its backing store content sliding out of its own
		// bounds, a few pixels at a time), while alpha-compositing
		// windows (already on the "else" branch below, no blit at all)
		// were unaffected. window->Screen()'s own HWInterface always
		// represents the physical framebuffer regardless of compositor
		// state -- it's exactly what CompositeDirtyRegion() itself
		// writes composited pixels into -- so resolve a fresh
		// DrawingEngine from THAT instead of trusting the window's own,
		// possibly backing-store-bound one.
		const Screen* windowScreen = window->Screen();
		ObjectDeleter<DrawingEngine> screenEngine;
		if (windowScreen != NULL && windowScreen->HWInterface() != NULL) {
			screenEngine.SetTo(
				windowScreen->HWInterface()->CreateDrawingEngine());
		}

		if (screenEngine.IsSet() && screenEngine->LockParallelAccess()) {
			screenEngine->CopyRegion(&copyRegion, (int32)x, (int32)y);
			screenEngine->UnlockParallelAccess();
		}

		// in the dirty region, exclude the parts that we
		// could move by blitting
		copyRegion.OffsetBy((int32)x, (int32)y);
		newDirtyRegion.Exclude(&copyRegion);
	} else {
		// A window with real alpha compositing can't be moved by
		// blitting: the pixels already on screen are a blend against
		// whatever was beneath its OLD position, not valid content to
		// just slide over to the new one. Recomposite its whole old+new
		// footprint instead, so the move correctly re-blends it against
		// what's really beneath the new position (see
		// Window::CompositingVisibleRegion()).
		newDirtyRegion.Include(&window->VisibleRegion());
	}

	if (fCompositor2DEnabled) {
		CompositeDirtyRegion(newDirtyRegion, workspace);
	} else {
		MarkDirty(newDirtyRegion, workspace);
	}
	_SetBackground(background, workspaceScreen);
	_WindowChanged(window);

	// resume direct frame buffer access
	if (direct) {
		// TODO: the clipping actually only changes when we move our window
		// off screen, or behind some other window
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_MOVED | B_CLIPPING_MODIFIED);
	}

	NotifyWindowMoved(window);
}


void
Desktop::ResizeWindowBy(Window* window, float x, float y)
{
	if (x == 0 && y == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	Window* topWindow = window->TopLayerStackWindow();
	if (topWindow)
		window = topWindow;

	if (!window->IsVisible()) {
		window->ResizeBy((int32)x, (int32)y, NULL);
		NotifyWindowResized(window);
		return;
	}

	// The dirty region for the inside of the window is constructed by the window itself in
	// ResizeBy()
	BRegion newDirtyRegion;
	// Track the dirty region outside the window in case it is shrunk in "previouslyOccupiedRegion"
	BRegion previouslyOccupiedRegion(window->VisibleRegion());
	// Track the region that was drawn in previous update sessions, so we can compute the newly
	// exposed areas by excluding this from the update region.
	BRegion previousVisibleContentRegion(window->VisibleContentRegion());

	// stop direct frame buffer access
	bool direct = false;
	if (window->ServerWindow()->IsDirectlyAccessing()) {
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
		direct = true;
	}

	window->ResizeBy((int32)x, (int32)y, &newDirtyRegion);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	// we just care for the region outside the window
	previouslyOccupiedRegion.Exclude(&window->VisibleRegion());

	// make sure the window cannot mark stuff dirty outside
	// its visible region...
	newDirtyRegion.IntersectWith(&window->VisibleRegion());
	// ...because we do this ourselves
	newDirtyRegion.Include(&previouslyOccupiedRegion);

	// calculate old expose region as window visible region difference
	BRegion exposeRegion(previouslyOccupiedRegion);
	exposeRegion.Exclude(&window->VisibleRegion());
	// ...and new expose region as window content visible region difference
	BRegion tmp(window->VisibleContentRegion());
	tmp.Exclude(&previousVisibleContentRegion);
	exposeRegion.Include(&tmp);

	MarkDirty(newDirtyRegion, exposeRegion);
	_SetBackground(background);
	_WindowChanged(window);

	// resume direct frame buffer access
	if (direct) {
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_RESIZED | B_CLIPPING_MODIFIED);
	}

	NotifyWindowResized(window);
}


void
Desktop::SetWindowOutlinesDelta(Window* window, BPoint delta)
{
	AutoWriteLocker _(fWindowLock);

	if (!window->IsVisible())
		return;

	BRegion newDirtyRegion;
	window->SetOutlinesDelta(delta, &newDirtyRegion);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	MarkDirty(newDirtyRegion);
	_SetBackground(background);
}


bool
Desktop::SetWindowTabLocation(Window* window, float location, bool isShifting)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	bool changed = window->SetTabLocation(location, isShifting, dirty);
	if (changed)
		RebuildAndRedrawAfterWindowChange(window, dirty);

	NotifyWindowTabLocationChanged(window, location, isShifting);

	return changed;
}


bool
Desktop::SetWindowDecoratorSettings(Window* window, const BMessage& settings)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	bool changed = window->SetDecoratorSettings(settings, dirty);
	bool listenerChanged = SetDecoratorSettings(window, settings);
	if (changed || listenerChanged)
		RebuildAndRedrawAfterWindowChange(window, dirty);

	return changed;
}


void
Desktop::SetWindowWorkspaces(Window* window, uint32 workspaces)
{
	LockAllWindows();

	if (window->IsNormal() && workspaces == B_CURRENT_WORKSPACE)
		workspaces = workspace_to_workspaces(CurrentWorkspace());

	WindowStack* stack = window->GetWindowStack();
	if (stack != NULL) {
		for (int32 s = 0; s < stack->CountWindows(); s++) {
			window = stack->LayerOrder().ItemAt(s);

			uint32 oldWorkspaces = window->Workspaces();

			// Multi-GPU: never let a normal window gain membership in a
			// workspace belonging to a different screen than the one its
			// DrawingEngine is bound to. If every requested workspace
			// was rejected (none belong to this window's own screen),
			// reject the whole request rather than leave the window on
			// no workspace at all.
			uint32 clampedWorkspaces
				= _ClampWorkspacesToWindowScreen(window, workspaces);
			if (clampedWorkspaces == 0 && workspaces != 0)
				clampedWorkspaces = oldWorkspaces;

			window->WorkspacesChanged(oldWorkspaces, clampedWorkspaces);
			_ChangeWindowWorkspaces(window, oldWorkspaces, clampedWorkspaces);
		}
	}
	UnlockAllWindows();
}


/*!	\brief Adds the window to the desktop.
	At this point, the window is still hidden and must be shown explicitly
	via ShowWindow().
*/
void
Desktop::AddWindow(Window *window)
{
	LockAllWindows();

	fAllWindows.AddWindow(window);
	if (!window->IsNormal())
		fSubsetWindows.AddWindow(window);

	if (window->IsNormal()) {
		if (window->Workspaces() == B_CURRENT_WORKSPACE)
			window->SetWorkspaces(workspace_to_workspaces(CurrentWorkspace()));
	} else {
		// subset windows are visible on all workspaces their subset is on
		// (Multi-GPU: clamped to this window's own screen -- see
		// _ClampWorkspacesToWindowScreen()'s comment)
		window->SetWorkspaces(
			_ClampWorkspacesToWindowScreen(window, window->SubsetWorkspaces()));
	}

	_ChangeWindowWorkspaces(window, 0, window->Workspaces());

	NotifyWindowAdded(window);

	UnlockAllWindows();
}


void
Desktop::RemoveWindow(Window *window)
{
	LockAllWindows();

	if (!window->IsHidden())
		HideWindow(window);

	fAllWindows.RemoveWindow(window);
	if (!window->IsNormal())
		fSubsetWindows.RemoveWindow(window);

	_ChangeWindowWorkspaces(window, window->Workspaces(), 0);

	NotifyWindowRemoved(window);

	UnlockAllWindows();

	// make sure this window won't get any events anymore

	EventDispatcher().RemoveTarget(window->EventTarget());
}


bool
Desktop::AddWindowToSubset(Window* subset, Window* window)
{
	if (!subset->AddToSubset(window))
		return false;

	_ChangeWindowWorkspaces(subset, subset->Workspaces(),
		_ClampWorkspacesToWindowScreen(subset, subset->SubsetWorkspaces()));
	return true;
}


void
Desktop::RemoveWindowFromSubset(Window* subset, Window* window)
{
	subset->RemoveFromSubset(window);
	_ChangeWindowWorkspaces(subset, subset->Workspaces(),
		_ClampWorkspacesToWindowScreen(subset, subset->SubsetWorkspaces()));
}


void
Desktop::FontsChanged(Window* window)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->FontsChanged(&dirty);

	RebuildAndRedrawAfterWindowChange(window, dirty);

	fCursorManager.InitializeCursors(fSettings->DefaultBoldFont().Size() / 12.0f);
}


void
Desktop::ColorUpdated(Window* window, color_which which, rgb_color color)
{
	AutoWriteLocker _(fWindowLock);

	window->TopView()->ColorUpdated(which, color);

	switch (which) {
		case B_WINDOW_TAB_COLOR:
		case B_WINDOW_TEXT_COLOR:
		case B_WINDOW_INACTIVE_TAB_COLOR:
		case B_WINDOW_INACTIVE_TEXT_COLOR:
		case B_WINDOW_BORDER_COLOR:
		case B_WINDOW_INACTIVE_BORDER_COLOR:
			break;
		default:
			return;
	}

	BRegion dirty;
	window->ColorsChanged(&dirty);
	RebuildAndRedrawAfterWindowChange(window, dirty);
}


void
Desktop::SetWindowLook(Window* window, window_look newLook)
{
	if (window->Look() == newLook)
		return;

	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetLook(newLook, &dirty);
		// TODO: test what happens when the window
		// finds out it needs to resize itself...

	RebuildAndRedrawAfterWindowChange(window, dirty);

	NotifyWindowLookChanged(window, newLook);
}


void
Desktop::SetWindowFeel(Window* window, window_feel newFeel)
{
	if (window->Feel() == newFeel)
		return;

	LockAllWindows();

	bool wasNormal = window->IsNormal();

	window->SetFeel(newFeel);

	// move the window out of or into the subset window list as needed
	if (window->IsNormal() && !wasNormal)
		fSubsetWindows.RemoveWindow(window);
	else if (!window->IsNormal() && wasNormal)
		fSubsetWindows.AddWindow(window);

	// A normal window that was once a floating or modal window will
	// adopt the window's current workspaces

	if (!window->IsNormal()) {
		_ChangeWindowWorkspaces(window, window->Workspaces(),
			_ClampWorkspacesToWindowScreen(window, window->SubsetWorkspaces()));
	}

	// make sure the window has the correct position in the window lists
	// (ie. all floating windows have to be on the top, ...)

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (!workspace_in_workspaces(i, window->Workspaces()))
			continue;

		bool changed = false;
		BRegion visibleBefore;
		if (i == fCurrentWorkspace && window->IsVisible())
			visibleBefore = window->VisibleRegion();

		Window* backmost = window->Backmost(_Windows(i).LastWindow(), i);
		if (backmost != NULL) {
			// check if the backmost window is really behind it
			Window* previous = window->PreviousWindow(i);
			while (previous != NULL) {
				if (previous == backmost)
					break;

				previous = previous->PreviousWindow(i);
			}

			if (previous == NULL) {
				// need to reinsert window before its backmost window
				_Windows(i).RemoveWindow(window);
				_Windows(i).AddWindow(window, backmost->NextWindow(i));
				changed = true;
			}
		}

		Window* frontmost = window->Frontmost(_Windows(i).FirstWindow(), i);
		if (frontmost != NULL) {
			// check if the frontmost window is really in front of it
			Window* next = window->NextWindow(i);
			while (next != NULL) {
				if (next == frontmost)
					break;

				next = next->NextWindow(i);
			}

			if (next == NULL) {
				// need to reinsert window behind its frontmost window
				_Windows(i).RemoveWindow(window);
				_Windows(i).AddWindow(window, frontmost);
				changed = true;
			}
		}

		if (i == fCurrentWorkspace && changed) {
			BRegion dummy;
			_RebuildClippingForAllWindows(dummy);

			// mark everything dirty that is no longer visible, or
			// is now visible and wasn't before
			BRegion visibleAfter(window->VisibleRegion());
			BRegion dirty(visibleAfter);
			dirty.Exclude(&visibleBefore);
			visibleBefore.Exclude(&visibleAfter);
			dirty.Include(&visibleBefore);

			MarkDirty(dirty);
		}
	}

	_UpdateFronts();

	if (window == FocusWindow() && !window->IsVisible())
		SetFocusWindow();

	NotifyWindowFeelChanged(window, newFeel);

	UnlockAllWindows();
}


void
Desktop::SetWindowFlags(Window *window, uint32 newFlags)
{
	if (window->Flags() == newFlags)
		return;

	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetFlags(newFlags, &dirty);
		// TODO: test what happens when the window
		// finds out it needs to resize itself...

	RebuildAndRedrawAfterWindowChange(window, dirty);
}


void
Desktop::SetWindowTitle(Window *window, const char* title)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetTitle(title, dirty);

	RebuildAndRedrawAfterWindowChange(window, dirty);
}


/*!	Returns the window under the mouse cursor.
	You need to have acquired the All Windows lock when calling this method.
*/
Window*
Desktop::WindowAt(BPoint where)
{
	for (Window* window = CurrentWindows().LastWindow(); window;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (window->IsVisible() && window->VisibleRegion().Contains(where))
			return window->StackedWindowAt(where);
	}

	return NULL;
}


void
Desktop::SetMouseEventWindow(Window* window)
{
	fMouseEventWindow = window;
}


void
Desktop::SetViewUnderMouse(const Window* window, int32 viewToken)
{
	fWindowUnderMouse = window;
	fViewUnderMouse = viewToken;
}


int32
Desktop::ViewUnderMouse(const Window* window)
{
	if (window != NULL && fWindowUnderMouse == window)
		return fViewUnderMouse;

	return B_NULL_TOKEN;
}


/*!	Returns the current keyboard event target candidate - which is either the
	top-most window (in case it has the kAcceptKeyboardFocusFlag flag set), or
	the one having focus.
	The window lock must be held when calling this function.
*/
EventTarget*
Desktop::KeyboardEventTarget()
{
	// Get the top most non-hidden window
	Window* window = CurrentWindows().LastWindow();
	while (window != NULL && window->IsHidden()) {
		window = window->PreviousWindow(fCurrentWorkspace);
	}

	if (window != NULL && (window->Flags() & kAcceptKeyboardFocusFlag) != 0)
		return &window->EventTarget();

	if (FocusWindow() != NULL)
		return &FocusWindow()->EventTarget();

	return NULL;
}


/*!	Tries to set the focus to the specified \a focus window. It will make sure,
	however, that the window actually can have focus. You are allowed to pass
	in a NULL pointer for \a focus.

	Besides the B_AVOID_FOCUS flag, a modal window, or a BWindowScreen can both
	prevent it from getting focus.

	In any case, this method makes sure that there is a focus window, if there
	is any window at all, that is.
*/
void
Desktop::SetFocusWindow(Window* nextFocus)
{
	if (!LockAllWindows())
		return;

	// test for B_LOCK_WINDOW_FOCUS
	if (fLockedFocusWindow && nextFocus != fLockedFocusWindow) {
		UnlockAllWindows();
		return;
	}

	bool hasModal = _WindowHasModal(nextFocus);
	bool hasWindowScreen = false;

	if (!hasModal && nextFocus != NULL) {
		// Check whether or not a window screen is in front of the window
		// (if it has a modal, the right thing is done, anyway)
		Window* window = nextFocus;
		while (true) {
			window = window->NextWindow(fCurrentWorkspace);
			if (window == NULL || window->Feel() == kWindowScreenFeel)
				break;
		}
		if (window != NULL)
			hasWindowScreen = true;
	}

	if (nextFocus == fFocus && nextFocus != NULL && !nextFocus->IsHidden()
		&& (nextFocus->Flags() & B_AVOID_FOCUS) == 0
		&& !hasModal && !hasWindowScreen) {
		// the window that is supposed to get focus already has focus
		UnlockAllWindows();
		return;
	}

	uint32 listIndex = fCurrentWorkspace;
	WindowList* list = &_Windows(fCurrentWorkspace);
	if (!fSettings->NormalMouse()) {
		listIndex = kFocusList;
		list = &fFocusList;
	}

	if (nextFocus == NULL || hasModal || hasWindowScreen) {
		nextFocus = list->LastWindow();

		if (fSettings->NormalMouse()) {
			// If the last window having focus is a window that cannot make it
			// to the front, we use that as the next focus
			Window* lastFocus = fFocusList.LastWindow();
			if (lastFocus != NULL && !lastFocus->SupportsFront()
				&& _WindowCanHaveFocus(lastFocus)) {
				nextFocus = lastFocus;
			}
		}
	}

	// make sure no window is chosen that doesn't want focus or cannot have it
	while (nextFocus != NULL && !_WindowCanHaveFocus(nextFocus)) {
		nextFocus = nextFocus->PreviousWindow(listIndex);
	}

	if (fFocus == nextFocus) {
		// turns out the window that is supposed to get focus now already has it
		UnlockAllWindows();
		return;
	}

	team_id oldActiveApp = -1;
	team_id newActiveApp = -1;

	if (fFocus != NULL) {
		fFocus->SetFocus(false);
		oldActiveApp = fFocus->ServerWindow()->App()->ClientTeam();
	}

	fFocus = nextFocus;

	if (fFocus != NULL) {
		fFocus->SetFocus(true);
		newActiveApp = fFocus->ServerWindow()->App()->ClientTeam();

		// move current focus to the end of the focus list
		fFocusList.RemoveWindow(fFocus);
		fFocusList.AddWindow(fFocus);
	}

	if (newActiveApp == -1) {
		// make sure the cursor is visible
		HWInterface()->SetCursorVisible(true);
	}

	UnlockAllWindows();

	// change the "active" app if appropriate
	if (oldActiveApp == newActiveApp)
		return;

	BAutolock locker(fApplicationsLock);

	for (int32 i = 0; i < fApplications.CountItems(); i++) {
		ServerApp* app = fApplications.ItemAt(i);

		if (oldActiveApp != -1 && app->ClientTeam() == oldActiveApp)
			app->Activate(false);
		else if (newActiveApp != -1 && app->ClientTeam() == newActiveApp)
			app->Activate(true);
	}
}


void
Desktop::SetFocusLocked(const Window* window)
{
	AutoWriteLocker _(fWindowLock);

	if (window != NULL) {
		// Don't allow this to be set when no mouse buttons
		// are pressed. (BView::SetMouseEventMask() should only be called
		// from mouse hooks.)
		if (fLastMouseButtons == 0)
			return;
	}

	fLockedFocusWindow = window;
}


Window*
Desktop::FindWindowByClientToken(int32 token, team_id teamID)
{
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientToken() == token
			&& window->ServerWindow()->ClientTeam() == teamID) {
			return window;
		}
	}

	return NULL;
}


::EventTarget*
Desktop::FindTarget(BMessenger& messenger)
{
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->EventTarget().Messenger() == messenger)
			return &window->EventTarget();
	}

	return NULL;
}


void
Desktop::SetCompositor2DEnabled(bool enable)
{
	if (fCompositor2DEnabled == enable)
		return;

	// Multi-GPU: the compositor is a single Desktop-wide switch, so it
	// may only be turned on if every currently active GPU supports the
	// hardware cursor -- this fork's AGG-based compositor has no true
	// double buffering, and a software cursor would smear during a
	// window drag; a hardware cursor sidesteps that entirely because the
	// compositor never has to draw it itself.
	if (enable && !AllActiveGpusHaveHardwareCursor())
		return;

	if (!LockAllWindows())
		return;

	fCompositor2DEnabled = enable;

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (enable)
			window->AllocateBackingStore();
		else
			window->FreeBackingStore();
	}

	UnlockAllWindows();

	// Multi-GPU: same bug class as Desktop::Redraw() (see that function's
	// own comment) -- fVirtualScreen.Frame() is the combined, summed-width
	// span of every discovered screen, not any one screen's own local
	// geometry. Every window on every active screen just had its backing
	// store allocated or freed above (the compositor's rendering model
	// just changed for all of them at once), so every active screen needs
	// its own correctly-sized dirty region against its own workspace, not
	// one oversized region fed to whichever screen fCurrentWorkspace
	// happens to resolve to.
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		Screen* screen = fActiveGpuScreens.ItemAt(i);
		int32 workspace = screen->DisplayedWorkspace();
		if (workspace < 0)
			workspace = fCurrentWorkspace;

		BRegion dirty(screen->Frame());
		MarkDirty(dirty, workspace);
	}
}


static inline void
BlendSpanRGB30(uint32* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		uint32 alpha = (s >> 24) & 0xff;
		if (alpha == 255) {
			uint32 b = s & 0xff;
			uint32 g = (s >> 8) & 0xff;
			uint32 r = (s >> 16) & 0xff;
			dst[i] = ((r * 1023 / 255))
				| (((g * 1023 / 255)) << 10)
				| (((b * 1023 / 255)) << 20);
		} else if (alpha > 0) {
			uint32 d = dst[i];
			uint32 d_r = (d & 0x3ff) * 255 / 1023;
			uint32 d_g = ((d >> 10) & 0x3ff) * 255 / 1023;
			uint32 d_b = ((d >> 20) & 0x3ff) * 255 / 1023;

			uint32 s_b = s & 0xff;
			uint32 s_g = (s >> 8) & 0xff;
			uint32 s_r = (s >> 16) & 0xff;

			uint32 invAlpha = 255 - alpha;
			uint32 r = (s_r * alpha + d_r * invAlpha + 127) / 255;
			uint32 g = (s_g * alpha + d_g * invAlpha + 127) / 255;
			uint32 b = (s_b * alpha + d_b * invAlpha + 127) / 255;

			dst[i] = ((r * 1023 / 255))
				| (((g * 1023 / 255)) << 10)
				| (((b * 1023 / 255)) << 20);
		}
	}
}


static inline void
BlendSpanRGB24(uint8* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		uint32 alpha = (s >> 24) & 0xff;
		uint8* d = dst + (i * 3);
		if (alpha == 255) {
			d[0] = (uint8)(s & 0xff);
			d[1] = (uint8)((s >> 8) & 0xff);
			d[2] = (uint8)((s >> 16) & 0xff);
		} else if (alpha > 0) {
			uint32 invAlpha = 255 - alpha;
			uint32 s_b = s & 0xff;
			uint32 s_g = (s >> 8) & 0xff;
			uint32 s_r = (s >> 16) & 0xff;

			d[0] = (uint8)((s_b * alpha + (uint32)d[0] * invAlpha + 127) / 255);
			d[1] = (uint8)((s_g * alpha + (uint32)d[1] * invAlpha + 127) / 255);
			d[2] = (uint8)((s_r * alpha + (uint32)d[2] * invAlpha + 127) / 255);
		}
	}
}


static inline void
BlendSpanCMAP8(uint8* dst, const uint32* src, int32 count)
{
	const color_map* colorMap = SystemColorMap();
	const rgb_color* palette = SystemPalette();
	if (colorMap == NULL || palette == NULL)
		return;

	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		uint32 alpha = (s >> 24) & 0xff;
		if (alpha == 255) {
			uint8 b = s & 0xff;
			uint8 g = (s >> 8) & 0xff;
			uint8 r = (s >> 16) & 0xff;
			uint16 index = ((r & 0xf8) << 7) | ((g & 0xf8) << 2) | (b >> 3);
			dst[i] = colorMap->index_map[index];
		} else if (alpha > 0) {
			uint8 currentIdx = dst[i];
			rgb_color d = palette[currentIdx];

			uint32 s_b = s & 0xff;
			uint32 s_g = (s >> 8) & 0xff;
			uint32 s_r = (s >> 16) & 0xff;

			uint32 invAlpha = 255 - alpha;
			uint32 r = (s_r * alpha + (uint32)d.red * invAlpha + 127) / 255;
			uint32 g = (s_g * alpha + (uint32)d.green * invAlpha + 127) / 255;
			uint32 b = (s_b * alpha + (uint32)d.blue * invAlpha + 127) / 255;

			uint16 index = ((r & 0xf8) << 7) | ((g & 0xf8) << 2) | (b >> 3);
			dst[i] = colorMap->index_map[index];
		}
	}
}


static inline void
BlendSpanGRAY8(uint8* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		uint32 alpha = (s >> 24) & 0xff;
		uint32 s_b = s & 0xff;
		uint32 s_g = (s >> 8) & 0xff;
		uint32 s_r = (s >> 16) & 0xff;
		uint8 s_gray = (uint8)((308 * s_r + 600 * s_g + 116 * s_b) / 1024);

		if (alpha == 255) {
			dst[i] = s_gray;
		} else if (alpha > 0) {
			uint32 invAlpha = 255 - alpha;
			dst[i] = (uint8)((s_gray * alpha + (uint32)dst[i] * invAlpha + 127) / 255);
		}
	}
}


static inline void
BlendSpanRGB32(uint32* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		if (s == 0)
			continue;

		uint32 alpha = (s >> 24) & 0xff;
		if (alpha == 255) {
			dst[i] = s | 0xff000000;
		} else if (alpha > 0) {
			uint32 invAlpha = 255 - alpha;
			uint8* d = (uint8*)&dst[i];
			const uint8* sc = (const uint8*)&s;
			d[0] = (uint8)(((uint32)sc[0] * alpha + (uint32)d[0] * invAlpha + 127) / 255);
			d[1] = (uint8)(((uint32)sc[1] * alpha + (uint32)d[1] * invAlpha + 127) / 255);
			d[2] = (uint8)(((uint32)sc[2] * alpha + (uint32)d[2] * invAlpha + 127) / 255);
			d[3] = 255;
		}
		// alpha == 0: fully transparent, leave dst untouched.
	}
}


static inline void
BlendSpanRGB16(uint16* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		if (s == 0)
			continue;

		uint32 alpha = (s >> 24) & 0xff;
		if (alpha == 255) {
			uint8 b = s & 0xff;
			uint8 g = (s >> 8) & 0xff;
			uint8 r = (s >> 16) & 0xff;
			dst[i] = (uint16)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
		} else if (alpha > 0) {
			uint8 s_b = s & 0xff;
			uint8 s_g = (s >> 8) & 0xff;
			uint8 s_r = (s >> 16) & 0xff;

			uint16 d = dst[i];
			uint32 d_r = (d >> 8) & 0xf8;
			uint32 d_g = (d >> 3) & 0xfc;
			uint32 d_b = (d << 3) & 0xf8;

			uint32 invAlpha = 255 - alpha;
			uint32 r = (s_r * alpha + d_r * invAlpha + 127) / 255;
			uint32 g = (s_g * alpha + d_g * invAlpha + 127) / 255;
			uint32 b = (s_b * alpha + d_b * invAlpha + 127) / 255;

			dst[i] = (uint16)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
		}
		// alpha == 0: fully transparent, leave dst untouched.
	}
}


static inline void
BlendSpanRGB15(uint16* dst, const uint32* src, int32 count)
{
	for (int32 i = 0; i < count; i++) {
		uint32 s = src[i];
		if (s == 0)
			continue;

		uint32 alpha = (s >> 24) & 0xff;
		if (alpha == 255) {
			uint8 b = s & 0xff;
			uint8 g = (s >> 8) & 0xff;
			uint8 r = (s >> 16) & 0xff;
			dst[i] = (uint16)(((r & 0xf8) << 7) | ((g & 0xf8) << 2) | (b >> 3));
		} else if (alpha > 0) {
			uint8 s_b = s & 0xff;
			uint8 s_g = (s >> 8) & 0xff;
			uint8 s_r = (s >> 16) & 0xff;

			uint16 d = dst[i];
			uint32 d_r = (d >> 7) & 0xf8;
			uint32 d_g = (d >> 2) & 0xf8;
			uint32 d_b = (d << 3) & 0xf8;

			uint32 invAlpha = 255 - alpha;
			uint32 r = (s_r * alpha + d_r * invAlpha + 127) / 255;
			uint32 g = (s_g * alpha + d_g * invAlpha + 127) / 255;
			uint32 b = (s_b * alpha + d_b * invAlpha + 127) / 255;

			dst[i] = (uint16)(((r & 0xf8) << 7) | ((g & 0xf8) << 2) | (b >> 3));
		}
		// alpha == 0: fully transparent, leave dst untouched.
	}
}


void
Desktop::CompositeDirtyRegion(BRegion& dirtyRegion, int32 workspace)
{
	if (workspace < 0)
		workspace = fCurrentWorkspace;
	// Multi-GPU: composite against the screen that owns \a workspace,
	// not always the single Desktop-wide HWInterface() -- otherwise a
	// window updating itself on a screen other than the focused one
	// would either be silently skipped or, worse, blended onto the
	// wrong card's framebuffer.
	::HWInterface* targetInterface = ScreenForWorkspace(workspace)->HWInterface();

	RenderingBuffer* drawingBuffer = targetInterface != NULL
		? targetInterface->DrawingBuffer() : NULL;
	if (drawingBuffer == NULL || drawingBuffer->Bits() == NULL || dirtyRegion.CountRects() == 0)
		return;

	uint8* dstBits = (uint8*)drawingBuffer->Bits();
	uint32 dstBytesPerRow = drawingBuffer->BytesPerRow();
	int32 dstWidth = drawingBuffer->Width();
	int32 dstHeight = drawingBuffer->Height();
	color_space dstSpace = drawingBuffer->ColorSpace();

	// Composite all visible windows back-to-front
	for (Window* window = _Windows(workspace).FirstWindow(); window != NULL;
			window = window->NextWindow(workspace)) {
		if (window->IsHidden() || !window->IsVisible())
			continue;

		ServerBitmap* bitmap = window->BackingStoreBitmap();
		if (bitmap == NULL || bitmap->Bits() == NULL)
			continue;

		BRegion windowDirty(dirtyRegion);
		windowDirty.IntersectWith(&window->CompositingVisibleRegion());
		if (windowDirty.CountRects() == 0)
			continue;

		BRect fullFrame = window->FullFrame();
		int32 fullLeft = (int32)fullFrame.left;
		int32 fullTop = (int32)fullFrame.top;

		uint8* srcBits = (uint8*)bitmap->Bits();
		uint32 srcBytesPerRow = bitmap->BytesPerRow();
		int32 bmpWidth = bitmap->Width();
		int32 bmpHeight = bitmap->Height();

		BRect contentFrame = window->Frame();
		int32 cLeft = (int32)contentFrame.left;
		int32 cTop = (int32)contentFrame.top;
		int32 cRight = (int32)contentFrame.right;
		int32 cBottom = (int32)contentFrame.bottom;

		// Ordinary windows always get the full-overwrite "hasContent"
		// fast path below: Haiku's renderer forces alpha=255 for all
		// normal drawing, and an incremental/partial redraw can leave
		// stale or zero-alpha bytes in untouched backing store regions
		// that must be stamped over, not blended, or old content and
		// window-move/resize trails never get erased. Only a window
		// that explicitly opts in (kWindowAlphaCompositingFlag) wants
		// its content area truly alpha-blended against what's beneath.
		bool wantsAlphaCompositing =
			(window->Flags() & kWindowAlphaCompositingFlag) != 0;

		int32 rectCount = windowDirty.CountRects();
		for (int32 i = 0; i < rectCount; i++) {
			clipping_rect r = windowDirty.RectAtInt(i);

			int32 srcX = r.left - fullLeft;
			int32 srcY = r.top - fullTop;
			int32 copyWidth = r.right - r.left + 1;
			int32 copyHeight = r.bottom - r.top + 1;

			// Clamp source
			if (srcX < 0) {
				copyWidth += srcX;
				r.left -= srcX;
				srcX = 0;
			}
			if (srcY < 0) {
				copyHeight += srcY;
				r.top -= srcY;
				srcY = 0;
			}
			if (srcX + copyWidth > bmpWidth)
				copyWidth = bmpWidth - srcX;
			if (srcY + copyHeight > bmpHeight)
				copyHeight = bmpHeight - srcY;

			// Clamp destination
			if (r.left < 0) {
				copyWidth += r.left;
				srcX -= r.left;
				r.left = 0;
			}
			if (r.top < 0) {
				copyHeight += r.top;
				srcY -= r.top;
				r.top = 0;
			}
			if (r.left + copyWidth > dstWidth)
				copyWidth = dstWidth - r.left;
			if (r.top + copyHeight > dstHeight)
				copyHeight = dstHeight - r.top;

			if (copyWidth <= 0 || copyHeight <= 0)
				continue;

			for (int32 y = 0; y < copyHeight; y++) {
				const uint32* s = (const uint32*)(srcBits + ((srcY + y) * srcBytesPerRow) + (srcX * 4));
				int32 screenY = r.top + y;

				int32 segContentStart = max_c((int32)r.left, cLeft);
				int32 segContentEnd = min_c((int32)(r.left + copyWidth - 1), cRight);
				bool hasContent = (screenY >= cTop && screenY <= cBottom && segContentStart <= segContentEnd);

				switch (dstSpace) {
					case B_RGB32:
					case B_RGBA32:
					case B_RGB32_BIG:
					case B_RGBA32_BIG:
					{
						uint32* d = (uint32*)(dstBits + (screenY * dstBytesPerRow) + (r.left * 4));
						if (wantsAlphaCompositing) {
							BlendSpanRGB32(d, s, copyWidth);
						} else if (!hasContent) {
							BlendSpanRGB32(d, s, copyWidth);
						} else {
							int32 cStartIdx = segContentStart - r.left;
							int32 cEndIdx = segContentEnd - r.left;

							if (cStartIdx > 0)
								BlendSpanRGB32(d, s, cStartIdx);

							memcpy(d + cStartIdx, s + cStartIdx,
								(cEndIdx - cStartIdx + 1) * sizeof(uint32));

							if (cEndIdx + 1 < copyWidth) {
								BlendSpanRGB32(d + cEndIdx + 1, s + cEndIdx + 1,
									copyWidth - (cEndIdx + 1));
							}
						}
						break;
					}

					case B_RGB30:
					case B_RGB30_BIG:
					{
						uint32* d = (uint32*)(dstBits + (screenY * dstBytesPerRow) + (r.left * 4));
						BlendSpanRGB30(d, s, copyWidth);
						break;
					}

					case B_RGB24:
					case B_RGB24_BIG:
					{
						uint8* d = dstBits + (screenY * dstBytesPerRow) + (r.left * 3);
						BlendSpanRGB24(d, s, copyWidth);
						break;
					}

					case B_RGB16:
					case B_RGB16_BIG:
					{
						uint16* d = (uint16*)(dstBits + (screenY * dstBytesPerRow) + (r.left * 2));
						if (wantsAlphaCompositing) {
							BlendSpanRGB16(d, s, copyWidth);
						} else if (!hasContent) {
							BlendSpanRGB16(d, s, copyWidth);
						} else {
							int32 cStartIdx = segContentStart - r.left;
							int32 cEndIdx = segContentEnd - r.left;

							if (cStartIdx > 0)
								BlendSpanRGB16(d, s, cStartIdx);

							for (int32 px = cStartIdx; px <= cEndIdx; px++) {
								uint32 sp = s[px];
								uint8 b = sp & 0xff;
								uint8 g = (sp >> 8) & 0xff;
								uint8 r_c = (sp >> 16) & 0xff;
								d[px] = (uint16)(((r_c & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
							}

							if (cEndIdx + 1 < copyWidth) {
								BlendSpanRGB16(d + cEndIdx + 1, s + cEndIdx + 1,
									copyWidth - (cEndIdx + 1));
							}
						}
						break;
					}

					case B_RGB15:
					case B_RGBA15:
					case B_RGB15_BIG:
					case B_RGBA15_BIG:
					{
						uint16* d = (uint16*)(dstBits + (screenY * dstBytesPerRow) + (r.left * 2));
						if (wantsAlphaCompositing) {
							BlendSpanRGB15(d, s, copyWidth);
						} else if (!hasContent) {
							BlendSpanRGB15(d, s, copyWidth);
						} else {
							int32 cStartIdx = segContentStart - r.left;
							int32 cEndIdx = segContentEnd - r.left;

							if (cStartIdx > 0)
								BlendSpanRGB15(d, s, cStartIdx);

							for (int32 px = cStartIdx; px <= cEndIdx; px++) {
								uint32 sp = s[px];
								uint8 b = sp & 0xff;
								uint8 g = (sp >> 8) & 0xff;
								uint8 r_c = (sp >> 16) & 0xff;
								d[px] = (uint16)(((r_c & 0xf8) << 7) | ((g & 0xf8) << 2) | (b >> 3));
							}

							if (cEndIdx + 1 < copyWidth) {
								BlendSpanRGB15(d + cEndIdx + 1, s + cEndIdx + 1,
									copyWidth - (cEndIdx + 1));
							}
						}
						break;
					}

					case B_CMAP8:
					{
						uint8* d = dstBits + ((r.top + y) * dstBytesPerRow) + r.left;
						BlendSpanCMAP8(d, s, copyWidth);
						break;
					}

					case B_GRAY8:
					{
						uint8* d = dstBits + ((r.top + y) * dstBytesPerRow) + r.left;
						BlendSpanGRAY8(d, s, copyWidth);
						break;
					}

					default:
						break;
				}
			}
		}
	}

	targetInterface->InvalidateRegion(dirtyRegion);
}


void
Desktop::MarkDirty(BRegion& dirtyRegion, BRegion& exposeRegion, int32 workspace)
{
	if (dirtyRegion.CountRects() == 0)
		return;

	if (LockAllWindows()) {
		_TriggerWindowRedrawing(dirtyRegion, exposeRegion, workspace);

		if (fCompositor2DEnabled)
			CompositeDirtyRegion(dirtyRegion, workspace);

		UnlockAllWindows();
	}
}


void
Desktop::Redraw()
{
	// Multi-GPU: fVirtualScreen.Frame() is the combined span of every
	// discovered screen's width added together (stock Haiku's "extended
	// desktop" semantics from VirtualScreen::UpdateFrame()), not any one
	// screen's own local, (0,0)-based geometry -- using it as a single
	// dirty region against whichever one screen MarkDirty()'s default
	// resolves to would both under-cover that screen's real bounds (if
	// it's the smaller of the two) and feed every other screen's extra
	// width/height into clamping math that was never meant to see it.
	// Mark every active screen dirty with its own frame, against its
	// own displayed workspace, instead.
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		Screen* screen = fActiveGpuScreens.ItemAt(i);
		int32 workspace = screen->DisplayedWorkspace();
		if (workspace < 0)
			workspace = fCurrentWorkspace;

		BRegion dirty(screen->Frame());
		MarkDirty(dirty, workspace);
	}
}


/*!	\brief Redraws the background (ie. the desktop window, if any).
*/
void
Desktop::RedrawBackground()
{
	LockAllWindows();

	BRegion redraw;

	Window* window = CurrentWindows().FirstWindow();
	if (window != NULL && window->Feel() == kDesktopWindowFeel) {
		redraw = window->VisibleContentRegion();

		// look for desktop background view, and update its background color
		// TODO: is there a better way to do this?
		View* view = window->TopView();
		if (view != NULL)
			view = view->FirstChild();

		while (view != NULL) {
			if (view->IsDesktopBackground()) {
				view->SetViewColor(fWorkspaces[fCurrentWorkspace].Color());
				break;
			}
			view = view->NextSibling();
		}

		window->ProcessDirtyRegion(redraw);
	} else {
		redraw = BackgroundRegion();
		BackgroundRegion().MakeEmpty();
		_SetBackground(redraw);
	}

	_WindowChanged(NULL);
		// update workspaces view as well

	UnlockAllWindows();
}


bool
Desktop::ReloadDecor(DecorAddOn* oldDecor)
{
	AutoWriteLocker _(fWindowLock);

	bool returnValue = true;

	if (oldDecor != NULL) {
		const DesktopListenerList* oldListeners
			= &oldDecor->GetDesktopListeners();
		for (int i = 0; i < oldListeners->CountItems(); i++)
			UnregisterListener(oldListeners->ItemAt(i));
	}

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		BRegion oldBorder;
		window->GetBorderRegion(&oldBorder);

		if (!window->ReloadDecor()) {
			// prevent unloading previous add-on
			returnValue = false;
		}

		BRegion border;
		window->GetBorderRegion(&border);

		border.Include(&oldBorder);
		RebuildAndRedrawAfterWindowChange(window, border);
	}

	// register new listeners
	const DesktopListenerList& newListeners
		= gDecorManager.GetDesktopListeners();
	for (int i = 0; i < newListeners.CountItems(); i++)
 		RegisterListener(newListeners.ItemAt(i));

 	return returnValue;
}


void
Desktop::MinimizeApplication(team_id team)
{
	AutoWriteLocker locker(fWindowLock);

	// Just minimize all windows of that application

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientTeam() != team)
			continue;

		window->ServerWindow()->NotifyMinimize(true);
	}
}


void
Desktop::BringApplicationToFront(team_id team)
{
	AutoWriteLocker locker(fWindowLock);

	// TODO: for now, just maximize all windows of that application
	// TODO: have the ability to lock the current workspace

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientTeam() != team)
			continue;

		window->ServerWindow()->NotifyMinimize(false);
	}
}


void
Desktop::WindowAction(int32 windowToken, int32 action)
{
	if (action != B_MINIMIZE_WINDOW && action != B_BRING_TO_FRONT)
		return;

	LockAllWindows();

	::ServerWindow* serverWindow;
	Window* window;
	if (BPrivate::gDefaultTokens.GetToken(windowToken,
			B_SERVER_TOKEN, (void**)&serverWindow) != B_OK
		|| (window = serverWindow->Window()) == NULL) {
		UnlockAllWindows();
		return;
	}

	if (action == B_BRING_TO_FRONT && !window->IsMinimized()) {
		// the window is visible, we just need to make it the front window
		ActivateWindow(window);
	} else {
		// if not, ask the window if it wants to be unminimized
		serverWindow->NotifyMinimize(action == B_MINIMIZE_WINDOW);
	}

	UnlockAllWindows();
}


void
Desktop::WriteWindowList(team_id team, BPrivate::LinkSender& sender)
{
	AutoWriteLocker locker(fWindowLock);

	// compute the number of windows

	int32 count = 0;

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (team < B_OK || window->ServerWindow()->ClientTeam() == team)
			count++;
	}

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	// first write the windows of the current workspace correctly ordered
	for (Window *window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (team >= B_OK && window->ServerWindow()->ClientTeam() != team)
			continue;

		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	// then write all the other windows
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if ((team >= B_OK && window->ServerWindow()->ClientTeam() != team)
			|| window->InWorkspace(fCurrentWorkspace))
			continue;

		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	sender.Flush();
}


void
Desktop::WriteWindowInfo(int32 serverToken, BPrivate::LinkSender& sender)
{
	AutoWriteLocker locker(fWindowLock);
	PthreadMutexLocker tokenLocker(BPrivate::gDefaultTokens.GetLock());

	::ServerWindow* window;
	if (BPrivate::gDefaultTokens.GetToken(serverToken,
			B_SERVER_TOKEN, (void**)&window) != B_OK) {
		sender.StartMessage(B_ENTRY_NOT_FOUND);
		sender.Flush();
		return;
	}

	window_info info;
	window->GetInfo(info);

	float tabSize = 0.0;
	float borderSize = 0.0;
	::Window* tmp = window->Window();
	if (tmp) {
		BMessage message;
		if (tmp->GetDecoratorSettings(&message)) {
			BRect tabFrame;
			message.FindRect("tab frame", &tabFrame);
			tabSize = tabFrame.bottom - tabFrame.top;
			message.FindFloat("border width", &borderSize);
		}
	}

	int32 length = window->Title() ? strlen(window->Title()) : 0;

	sender.StartMessage(B_OK);
	sender.Attach<int32>(sizeof(client_window_info) + length + 1);
	sender.Attach(&info, sizeof(window_info));
	sender.Attach<float>(tabSize);
	sender.Attach<float>(borderSize);

	if (length > 0)
		sender.Attach(window->Title(), length + 1);
	else
		sender.Attach<char>('\0');

	sender.Flush();
}


void
Desktop::WriteWindowOrder(int32 workspace, BPrivate::LinkSender& sender)
{
	LockSingleWindow();

	if (workspace < 0)
		workspace = fCurrentWorkspace;
	else if (workspace >= kMaxWorkspaces) {
		sender.StartMessage(B_BAD_VALUE);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	int32 count = _Windows(workspace).Count();

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	for (Window *window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	sender.Flush();

	UnlockSingleWindow();
}


void
Desktop::WriteApplicationOrder(int32 workspace, BPrivate::LinkSender& sender)
{
	fApplicationsLock.Lock();
	LockSingleWindow();

	int32 maxCount = fApplications.CountItems();

	fApplicationsLock.Unlock();
		// as long as we hold the window lock, no new window can appear

	if (workspace < 0)
		workspace = fCurrentWorkspace;
	else if (workspace >= kMaxWorkspaces) {
		sender.StartMessage(B_BAD_VALUE);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	// compute the list of applications on this workspace

	team_id* teams = (team_id*)malloc(maxCount * sizeof(team_id));
	if (teams == NULL) {
		sender.StartMessage(B_NO_MEMORY);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	int32 count = 0;

	for (Window *window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		team_id team = window->ServerWindow()->ClientTeam();
		if (count > 1) {
			// see if we already have this team
			bool found = false;
			for (int32 i = 0; i < count; i++) {
				if (teams[i] == team) {
					found = true;
					break;
				}
			}
			if (found)
				continue;
		}

		ASSERT(count < maxCount);
		teams[count++] = team;
	}

	UnlockSingleWindow();

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	for (int32 i = 0; i < count; i++) {
		sender.Attach<int32>(teams[i]);
	}

	sender.Flush();
	free(teams);
}


void
Desktop::_LaunchInputServer()
{
	BRoster roster;
	status_t status = roster.Launch("application/x-vnd.Be-input_server");
	if (status == B_OK || status == B_ALREADY_RUNNING)
		return;

	// Could not load input_server by signature, try well-known location

	BEntry entry;
	BPath inputServerPath;
	if (find_directory(B_SYSTEM_SERVERS_DIRECTORY, &inputServerPath) == B_OK
		&& inputServerPath.Append("input_server") == B_OK) {
		entry.SetTo(inputServerPath.Path());
	} else
		entry.SetTo("/system/servers/input_server");
	entry_ref ref;
	status_t entryStatus = entry.GetRef(&ref);
	if (entryStatus == B_OK)
		entryStatus = roster.Launch(&ref);
	if (entryStatus == B_OK || entryStatus == B_ALREADY_RUNNING) {
		syslog(LOG_ERR, "Failed to launch the input server by signature: %s!\n",
			strerror(status));
		return;
	}

	syslog(LOG_ERR, "Failed to launch the input server: %s!\n",
		strerror(entryStatus));
}


void
Desktop::_GetLooperName(char* name, size_t length)
{
	snprintf(name, length, "d:%d:%s", fUserID,
		fTargetScreen == NULL ? "baron" : fTargetScreen);
}


void
Desktop::_PrepareQuit()
{
	// let's kill all remaining applications

	fApplicationsLock.Lock();

	int32 count = fApplications.CountItems();
	for (int32 i = 0; i < count; i++) {
		ServerApp *app = fApplications.ItemAt(i);
		team_id clientTeam = app->ClientTeam();

		app->Quit();
		kill_team(clientTeam);
	}

	// wait for the last app to die
	if (count > 0) {
		acquire_sem_etc(fShutdownSemaphore, fShutdownCount, B_RELATIVE_TIMEOUT,
			250000);
	}

	fApplicationsLock.Unlock();
}


void
Desktop::_DispatchMessage(int32 code, BPrivate::LinkReceiver& link)
{
	switch (code) {
		case AS_CREATE_APP:
		{
			// Create the ServerApp to node monitor a new BApplication

			// Attached data:
			// 1) port_id - receiver port of a regular app
			// 2) port_id - client looper port - for sending messages to the
			//		client
			// 2) team_id - app's team ID
			// 3) int32 - handler token of the regular app
			// 4) char * - signature of the regular app

			// Find the necessary data
			team_id	clientTeamID = -1;
			port_id	clientLooperPort = -1;
			port_id clientReplyPort = -1;
			int32 htoken = B_NULL_TOKEN;
			char* appSignature = NULL;

			link.Read<port_id>(&clientReplyPort);
			link.Read<port_id>(&clientLooperPort);
			link.Read<team_id>(&clientTeamID);
			link.Read<int32>(&htoken);
			if (link.ReadString(&appSignature) != B_OK)
				break;

			ObjectDeleter<ServerApp> app(new (std::nothrow) ServerApp(this, clientReplyPort,
				clientLooperPort, clientTeamID, htoken, appSignature));
			status_t status = B_OK;
			if (!app.IsSet())
				status = B_NO_MEMORY;
			if (status == B_OK)
				status = app->InitCheck();
			if (status == B_OK)
				status = app->Run();
			if (status == B_OK) {
				// add the new ServerApp to the known list of ServerApps
				fApplicationsLock.Lock();
				fApplications.AddItem(app.Detach());
				fApplicationsLock.Unlock();
			} else {
				// if everything went well, ServerApp::Run() will notify
				// the client - but since it didn't, we do it here
				BPrivate::LinkSender reply(clientReplyPort);
				reply.StartMessage(status);
				reply.Flush();
			}

			// This is necessary because BPortLink::ReadString allocates memory
			free(appSignature);
			break;
		}

		case AS_DELETE_APP:
		{
			// Delete a ServerApp. Received only from the respective ServerApp
			// when a BApplication asks it to quit.

			// Attached Data:
			// 1) thread_id - thread ID of the ServerApp to be deleted

			thread_id thread = -1;
			if (link.Read<thread_id>(&thread) < B_OK)
				break;

			fApplicationsLock.Lock();

			// Run through the list of apps and nuke the proper one

			int32 count = fApplications.CountItems();
			ServerApp* removeApp = NULL;

			for (int32 i = 0; i < count; i++) {
				ServerApp* app = fApplications.ItemAt(i);

				if (app->Thread() == thread) {
					fApplications.RemoveItemAt(i);
					removeApp = app;
					break;
				}
			}

			fApplicationsLock.Unlock();

			if (removeApp != NULL)
				removeApp->Quit(fShutdownSemaphore);

			if (fQuitting && count <= 1) {
				// wait for the last app to die
				acquire_sem_etc(fShutdownSemaphore, fShutdownCount,
					B_RELATIVE_TIMEOUT, 500000);
				PostMessage(kMsgQuitLooper);
			}
			break;
		}

		case AS_ACTIVATE_APP:
		{
			// Someone is requesting to activation of a certain app.

			// Attached data:
			// 1) port_id reply port
			// 2) team_id team

			status_t status;

			// get the parameters
			port_id replyPort;
			team_id team;
			if (link.Read(&replyPort) == B_OK
				&& link.Read(&team) == B_OK)
				status = _ActivateApp(team);
			else
				status = B_ERROR;

			// send the reply
			BPrivate::PortLink replyLink(replyPort);
			replyLink.StartMessage(status);
			replyLink.Flush();
			break;
		}

		case AS_APP_CRASHED:
		case AS_DUMP_ALLOCATOR:
		case AS_DUMP_BITMAPS:
		{
			BAutolock locker(fApplicationsLock);

			team_id team;
			if (link.Read(&team) != B_OK)
				break;

			for (int32 i = 0; i < fApplications.CountItems(); i++) {
				ServerApp* app = fApplications.ItemAt(i);

				if (app->ClientTeam() == team)
					app->PostMessage(code);
			}
			break;
		}

		case AS_EVENT_STREAM_CLOSED:
			_LaunchInputServer();
			break;

		case B_QUIT_REQUESTED:
			// We've been asked to quit, so (for now) broadcast to all
			// test apps to quit. This situation will occur only when the
			// server is compiled as a regular Be application.

			fApplicationsLock.Lock();
			fShutdownSemaphore = create_sem(0, "desktop shutdown");
			fShutdownCount = fApplications.CountItems();
			fApplicationsLock.Unlock();

			fQuitting = true;
			BroadcastToAllApps(AS_QUIT_APP);

			// We now need to process the remaining AS_DELETE_APP messages.
			// We quit the looper when the last app is deleted.

			// if there are no apps to quit, shutdown directly
			if (fShutdownCount == 0)
				PostMessage(kMsgQuitLooper);

			break;

		case AS_ACTIVATE_WORKSPACE:
		{
			int32 index;
			link.Read<int32>(&index);
			if (index == -1)
				index = fPreviousWorkspace;

			bool moveFocusWindow;
			link.Read<bool>(&moveFocusWindow);

			SetWorkspace(index, moveFocusWindow);
			break;
		}

		case AS_TALK_TO_DESKTOP_LISTENER:
		{
			port_id clientReplyPort;
			if (link.Read<port_id>(&clientReplyPort) != B_OK)
				break;

			BPrivate::LinkSender reply(clientReplyPort);
			AutoWriteLocker locker(fWindowLock);
			if (MessageForListener(NULL, link, reply) != true) {
				// unhandled message, at least send an error if needed
				if (link.NeedsReply()) {
					reply.StartMessage(B_ERROR);
					reply.Flush();
				}
			}
			break;
		}

		case AS_SET_UI_COLOR:
		{
			color_which which;
			rgb_color color;

			if (link.Read<color_which>(&which) == B_OK
					&& link.Read<rgb_color>(&color) == B_OK) {

				const char* colorName = ui_color_name(which);
				fPendingColors.SetColor(colorName, color);

				DelayedMessage delayed(AS_SET_UI_COLORS, DM_60HZ_DELAY);
				delayed.AddTarget(MessagePort());
				delayed.SetMerge(DM_MERGE_CANCEL);

				delayed.Attach<bool>(true);
				delayed.Flush();
			}

			break;
		}

		case AS_SET_UI_COLORS:
		{
			bool flushPendingOnly = false;

			if (link.Read<bool>(&flushPendingOnly) != B_OK
				|| (flushPendingOnly &&
						fPendingColors.CountNames(B_RGB_32_BIT_TYPE) == 0)) {
				break;
			}

			if (!flushPendingOnly) {
				// Client wants to set a color map
				color_which which = B_NO_COLOR;
				rgb_color color;

				do {
					if (link.Read<color_which>(&which) != B_OK
						|| link.Read<rgb_color>(&color) != B_OK)
						break;

					fPendingColors.SetColor(ui_color_name(which), color);
				} while (which != B_NO_COLOR);
			}

			_FlushPendingColors();
			break;
		}

		// ToDo: Remove this again. It is a message sent by the
		// invalidate_on_exit kernel debugger add-on to trigger a redraw
		// after exiting a kernel debugger session.
		case 'KDLE':
		{
			BRegion dirty;
			dirty.Include(fVirtualScreen.Frame());
			MarkDirty(dirty);
			break;
		}

		default:
			printf("Desktop %d:%s received unexpected code %" B_PRId32 "\n", 0,
				"baron", code);

			if (link.NeedsReply()) {
				// the client is now blocking and waiting for a reply!
				fLink.StartMessage(B_ERROR);
				fLink.Flush();
			}
			break;
	}
}


WindowList&
Desktop::CurrentWindows()
{
	return fWorkspaces[fCurrentWorkspace].Windows();
}


WindowList&
Desktop::AllWindows()
{
	return fAllWindows;
}


Window*
Desktop::WindowForClientLooperPort(port_id port)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientLooperPort() == port)
			return window;
	}
	return NULL;
}


WindowList&
Desktop::_Windows(int32 index)
{
	ASSERT(index >= 0 && index < kMaxWorkspaces);
	return fWorkspaces[index].Windows();
}


void
Desktop::_FlushPendingColors()
{
	// Update all windows while we are holding the write lock.

	int32 count = fPendingColors.CountNames(B_RGB_32_BIT_TYPE);
	if (count == 0)
		return;

	bool changed[count];
	LockedDesktopSettings settings(this);
	settings.SetUIColors(fPendingColors, &changed[0]);

	int32 index = 0;
	char* name = NULL;
	type_code type = B_RGB_32_BIT_TYPE;
	rgb_color color;
	color_which which = B_NO_COLOR;
	BMessage clientMessage(B_COLORS_UPDATED);

	while (fPendingColors.GetInfo(type, index, &name, &type) == B_OK) {
		which = which_ui_color(name);
		if (which == B_NO_COLOR || fPendingColors.FindColor(name,
				&color) != B_OK || !changed[index]) {
			++index;
			continue;
		}

		for (Window* window = fAllWindows.FirstWindow(); window != NULL;
				window = window->NextWindow(kAllWindowList)) {
			ColorUpdated(window, which, color);
		}

		// Ensure client only gets list of changed colors
		clientMessage.AddColor(name, color);
		++index;
	}

	// Notify client applications
	BroadcastToAllClients(&clientMessage);

	fPendingColors.MakeEmpty();
}


void
Desktop::_UpdateFloating(int32 previousWorkspace, int32 nextWorkspace,
	Window* mouseEventWindow)
{
	if (previousWorkspace == -1)
		previousWorkspace = fCurrentWorkspace;
	if (nextWorkspace == -1)
		nextWorkspace = previousWorkspace;

	for (Window* floating = fSubsetWindows.FirstWindow(); floating != NULL;
			floating = floating->NextWindow(kSubsetList)) {
		// we only care about app/subset floating windows
		if (floating->Feel() != B_FLOATING_SUBSET_WINDOW_FEEL
			&& floating->Feel() != B_FLOATING_APP_WINDOW_FEEL)
			continue;

		if (fFront != NULL && fFront->IsNormal()
			&& floating->HasInSubset(fFront)) {
			// is now visible
			if (_Windows(previousWorkspace).HasWindow(floating)
				&& previousWorkspace != nextWorkspace
				&& !floating->InSubsetWorkspace(previousWorkspace)) {
				// but no longer on the previous workspace
				_Windows(previousWorkspace).RemoveWindow(floating);
				floating->SetCurrentWorkspace(-1);
			}

			if (!_Windows(nextWorkspace).HasWindow(floating)) {
				// but wasn't before
				_Windows(nextWorkspace).AddWindow(floating,
					floating->Frontmost(_Windows(nextWorkspace).FirstWindow(),
					nextWorkspace));
				floating->SetCurrentWorkspace(nextWorkspace);
				if (mouseEventWindow != fFront)
					_ShowWindow(floating);

				// TODO: put the floating last in the floating window list to
				// preserve the on screen window order
			}
		} else if (_Windows(previousWorkspace).HasWindow(floating)
			&& !floating->InSubsetWorkspace(previousWorkspace)) {
			// was visible, but is no longer

			_Windows(previousWorkspace).RemoveWindow(floating);
			floating->SetCurrentWorkspace(-1);
			_HideWindow(floating);

			if (FocusWindow() == floating)
				SetFocusWindow();
		}
	}
}


/*!	Search the visible windows for a valid back window
	(only desktop windows can't be back windows)
*/
void
Desktop::_UpdateBack()
{
	fBack = NULL;

	for (Window* window = CurrentWindows().FirstWindow(); window != NULL;
			window = window->NextWindow(fCurrentWorkspace)) {
		if (window->IsHidden() || window->Feel() == kDesktopWindowFeel)
			continue;

		fBack = window;
		break;
	}
}


/*!	Search the visible windows for a valid front window
	(only normal and modal windows can be front windows)

	The only place where you don't want to update floating windows is
	during a workspace change - because then you'll call _UpdateFloating()
	yourself.
*/
void
Desktop::_UpdateFront(bool updateFloating)
{
	fFront = NULL;

	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (window->IsHidden() || window->IsFloating()
			|| !window->SupportsFront())
			continue;

		fFront = window;
		break;
	}

	if (updateFloating)
		_UpdateFloating();
}


void
Desktop::_UpdateFronts(bool updateFloating)
{
	_UpdateBack();
	_UpdateFront(updateFloating);
}


bool
Desktop::_WindowHasModal(Window* window) const
{
	if (window == NULL)
		return false;

	for (Window* modal = fSubsetWindows.FirstWindow(); modal != NULL;
			modal = modal->NextWindow(kSubsetList)) {
		// only visible modal windows count
		if (!modal->IsModal() || modal->IsHidden())
			continue;

		if (modal->HasInSubset(window))
			return true;
	}

	return false;
}


/*!	Determines whether or not the specified \a window can have focus at all.
*/
bool
Desktop::_WindowCanHaveFocus(Window* window) const
{
	return window != NULL
		&& window->InWorkspace(fCurrentWorkspace)
		&& (window->Flags() & B_AVOID_FOCUS) == 0
		&& !_WindowHasModal(window)
		&& !window->IsHidden();
}


/*!	You must at least hold a single window lock when calling this method.
*/
void
Desktop::_WindowChanged(Window* window)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	BAutolock _(fWorkspacesLock);

	for (uint32 i = fWorkspacesViews.CountItems(); i-- > 0;) {
		WorkspacesView* view = fWorkspacesViews.ItemAt(i);
		view->WindowChanged(window);
	}
}


/*!	You must at least hold a single window lock when calling this method.
*/
void
Desktop::_WindowRemoved(Window* window)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	BAutolock _(fWorkspacesLock);

	for (uint32 i = fWorkspacesViews.CountItems(); i-- > 0;) {
		WorkspacesView* view = fWorkspacesViews.ItemAt(i);
		view->WindowRemoved(window);
	}
}


/*!	Shows the window on the screen - it does this independently of the
	Window::IsHidden() state.
*/
void
Desktop::_ShowWindow(Window* window, bool affectsOtherWindows,
	int32 workspace)
{
	BRegion background;
	_RebuildClippingForAllWindows(background, workspace);
	_SetBackground(background,
		workspace >= 0 ? ScreenForWorkspace(workspace) : NULL);
	_WindowChanged(window);

	BRegion dirty(window->VisibleRegion());

	if (fCompositor2DEnabled && !window->HasBackingStore())
		window->AllocateBackingStore();

	if (!affectsOtherWindows) {
		// everything that is now visible in the
		// window needs a redraw, but other windows
		// are not affected, we can call ProcessDirtyRegion()
		// of the window, and don't have to use MarkDirty()
		window->ProcessDirtyRegion(dirty);
	} else
		MarkDirty(dirty, workspace);

	if (window->ServerWindow()->HasDirectFrameBufferAccess()) {
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_RESET);
	}
}


/*!	Hides the window from the screen - it does this independently of the
	Window::IsHidden() state.
*/
void
Desktop::_HideWindow(Window* window, int32 workspace)
{
	if (window->ServerWindow()->IsDirectlyAccessing())
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);

	// after rebuilding the clipping,
	// this window will not have a visible
	// region anymore, so we need to remember
	// it now
	// (actually that's not true, since
	// hidden windows are excluded from the
	// clipping calculation, but anyways)
	BRegion dirty(window->VisibleRegion());

	BRegion background;
	_RebuildClippingForAllWindows(background, workspace);
	_SetBackground(background,
		workspace >= 0 ? ScreenForWorkspace(workspace) : NULL);
	_WindowChanged(window);

	// MarkDirty() triggers a real client redraw first (_TriggerWindowRedrawing)
	// and only then recomposites if the compositor is active -- calling
	// CompositeDirtyRegion() directly here would just re-blend whatever is
	// already in the exposed windows' backing stores, which may never have
	// held real content there (e.g. a window that's been fully covered by
	// this one since before it ever got to draw).
	MarkDirty(dirty, workspace);
}


/*!	Updates the workspaces of all subset windows with regard to the
	specified window.
	If newIndex is not -1, it will move all subset windows that belong to
	the specified window to the new workspace; this form is only called by
	SetWorkspace().
*/
void
Desktop::_UpdateSubsetWorkspaces(Window* window, int32 previousIndex,
	int32 newIndex)
{
	STRACE(("_UpdateSubsetWorkspaces(window %p, %s)\n", window,
		window->Title()));

	// if the window is hidden, the subset windows are up-to-date already
	if (!window->IsNormal() || window->IsHidden())
		return;

	for (Window* subset = fSubsetWindows.FirstWindow(); subset != NULL;
			subset = subset->NextWindow(kSubsetList)) {
		if (subset->Feel() == B_MODAL_ALL_WINDOW_FEEL
			|| subset->Feel() == B_FLOATING_ALL_WINDOW_FEEL) {
			// These windows are always visible on all workspaces,
			// no need to update them.
			continue;
		}

		if (subset->IsFloating()) {
			// Floating windows are inserted and removed to the current
			// workspace as the need arises - they are not handled here
			// but in _UpdateFront()
			continue;
		}

		if (subset->HasInSubset(window)) {
			// adopt the workspace change
			SetWindowWorkspaces(subset, subset->SubsetWorkspaces());
		}
	}
}


/*!	Multi-GPU: which of this window's own workspaces (it may belong to
	more than one, eg. a B_ALL_WORKSPACES window scoped to its own
	screen's row) is the one its own screen is currently displaying right
	now, if any -- used instead of a plain InWorkspace(fCurrentWorkspace)
	check so showing/hiding a window actually reflects a secondary
	screen's own displayed workspace, not just whichever screen is
	globally focused. Returns -1 if none of this window's workspaces are
	currently displayed anywhere.
*/
int32
Desktop::_DisplayedWorkspaceFor(Window* window) const
{
	uint32 workspaces = window->Workspaces();
	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (!workspace_in_workspaces(i, workspaces))
			continue;

		Screen* screen = ScreenForWorkspace(i);
		if (screen != NULL && screen->DisplayedWorkspace() == i)
			return i;
	}

	return -1;
}


/*!	\brief Adds or removes the window to or from the workspaces it's on.
*/
void
Desktop::_ChangeWindowWorkspaces(Window* window, uint32 oldWorkspaces,
	uint32 newWorkspaces)
{
	if (oldWorkspaces == newWorkspaces)
		return;

	// apply changes to the workspaces' window lists

	LockAllWindows();

	// NOTE: we bypass the anchor-mechanism by intention when switching
	// the workspace programmatically.

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		// Multi-GPU: whether workspace i is the one ITS OWN screen is
		// currently displaying -- not whether it's the globally-focused
		// fCurrentWorkspace (single-GPU: these are always the same thing,
		// since fCurrentWorkspace's own screen is the only screen there
		// is). A window being added to (or removed from) a SECONDARY
		// screen's own currently-displayed workspace must still get shown
		// (or hidden) there right away, independent of which screen is
		// globally focused -- confirmed on real hardware: without this, a
		// window added to a secondary's row while the primary had focus
		// (eg. the surrogate Desktop app, launched at boot) was correctly
		// tracked in that workspace's window list but never actually
		// composited there until a later, unrelated workspace switch
		// finally gave it its first real clipping/redraw pass.
		Screen* ownerScreen = ScreenForWorkspace(i);
		bool isDisplayedOnOwnScreen
			= ownerScreen != NULL && ownerScreen->DisplayedWorkspace() == i;

		if (workspace_in_workspaces(i, oldWorkspaces)) {
			// window is on this workspace, is it anymore?
			if (!workspace_in_workspaces(i, newWorkspaces)) {
				_Windows(i).RemoveWindow(window);
				if (fLastWorkspaceFocus[i] == window)
					fLastWorkspaceFocus[i] = NULL;

				if (isDisplayedOnOwnScreen) {
					// remove its appearance from the displayed workspace
					window->SetCurrentWorkspace(-1);

					if (!window->IsHidden())
						_HideWindow(window, i);
				}
			}
		} else {
			// window was not on this workspace, is it now?
			if (workspace_in_workspaces(i, newWorkspaces)) {
				_Windows(i).AddWindow(window,
					window->Frontmost(_Windows(i).FirstWindow(), i));

				if (isDisplayedOnOwnScreen) {
					// make the window visible in the workspace its own
					// screen is currently displaying
					window->SetCurrentWorkspace(i);

					if (!window->IsHidden()) {
						// This only affects other windows if this window has
						// floating or modal windows that need to be shown as
						// well
						// TODO: take care of this
						_ShowWindow(window, FrontWindow() == window, i);
					}
				}
			}
		}
	}

	// If the window is visible only on one workspace, we set it's current
	// position in that workspace (so that WorkspacesView will find us).
	int32 firstWorkspace = -1;
	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if ((newWorkspaces & (1L << i)) != 0) {
			if (firstWorkspace != -1) {
				firstWorkspace = -1;
				break;
			}
			firstWorkspace = i;
		}
	}
	if (firstWorkspace >= 0)
		window->Anchor(firstWorkspace).position = window->Frame().LeftTop();

	// take care about modals and floating windows
	_UpdateSubsetWorkspaces(window);

	NotifyWindowWorkspacesChanged(window, newWorkspaces);

	UnlockAllWindows();
}


uint32
Desktop::WorkspacesForScreen(const Screen* screen) const
{
	if (screen == NULL)
		return 0;

	uint32 allowed = 0;
	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (ScreenForWorkspace(i) == screen)
			allowed |= (1UL << i);
	}
	return allowed;
}


/*!	Multi-GPU: a window's DrawingEngine is bound to the screen it was
	created on for its whole lifetime and is deliberately never rebound
	(rebinding deadlocked real hardware in the predecessor project) -- so
	a workspace belonging to a DIFFERENT screen must never be added to an
	ordinary window's membership. Without a compositor, the window would
	keep physically drawing through its original screen's engine
	regardless of which workspace it's nominally considered part of now
	-- confirmed on real hardware: a window dragged into a secondary
	GPU's workspace kept rendering on the primary the whole time, while
	the primary's own idea of "what's currently displayed" never changed
	to match. Strips just the offending bits; a window not yet bound to
	any screen (Screen() == NULL, e.g. before its first clipping pass) is
	left untouched.

	B_ALL_WORKSPACES is deliberately NOT exempt here (it used to be,
	before "all workspaces" was redefined to mean "all of this window's
	own screen's workspaces" instead of literally every workspace in the
	system -- see MULTIGPU_PLAN.md): intersecting 0xffffffff with
	WorkspacesForScreen(windowScreen) correctly yields exactly that
	screen's own bits, which is now the right answer for
	B_ALL_WORKSPACES too, not a special case.
*/
uint32
Desktop::_ClampWorkspacesToWindowScreen(Window* window, uint32 workspaces) const
{
	const Screen* windowScreen = window->Screen();
	if (windowScreen == NULL) {
		// Not yet through its first clipping pass (eg. still being added
		// to the Desktop, or a subset/floating-all window that never gets
		// one of its own). Mirror ServerWindow::MakeWindow()'s own
		// resolution exactly: a window constructed with a SPECIFIC
		// workspace bitmask (fWorkspaces != 0 -- B_CURRENT_WORKSPACE is 0
		// and is left unresolved at construction, the only case that
		// still needs the fCurrentWorkspace fallback below) must clamp
		// against THAT bitmask's own screen, not whichever workspace
		// currently has focus. Without this, a B_FLOATING_ALL_WINDOW_FEEL/
		// B_MODAL_ALL_WINDOW_FEEL window created for one GPU's own row
		// (eg. the surrogate Deskbar, boot-launched while focus is always
		// on the primary) got clamped here against the PRIMARY's row
		// instead -- confirmed on real hardware: it became a real member
		// of the primary's own workspace too, drawing a ghost rectangle
		// over the real Deskbar there and stealing its clicks.
		uint32 ownWorkspaces = window->Workspaces();
		for (int32 i = 0; i < 32 && windowScreen == NULL; i++) {
			if ((ownWorkspaces & (1UL << i)) != 0)
				windowScreen = ScreenForWorkspace(i);
		}
	}
	if (windowScreen == NULL)
		windowScreen = ScreenForWorkspace(fCurrentWorkspace);
	if (windowScreen == NULL)
		return workspaces;

	return workspaces & WorkspacesForScreen(windowScreen);
}


void
Desktop::_BringWindowsToFront(WindowList& windows, int32 list, bool wereVisible)
{
	// we don't need to redraw what is currently
	// visible of the window
	BRegion clean;

	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(list)) {
		if (wereVisible)
			clean.Include(&window->VisibleRegion());

		CurrentWindows().AddWindow(window,
			window->Frontmost(CurrentWindows().FirstWindow(),
				fCurrentWorkspace));

		_WindowChanged(window);
	}

	BRegion dummy;
	_RebuildClippingForAllWindows(dummy);

	// redraw what became visible of the window(s)

	BRegion dirty;
	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(list)) {
		dirty.Include(&window->VisibleRegion());
	}

	dirty.Exclude(&clean);
	MarkDirty(dirty);

	_UpdateFront();

	if (windows.FirstWindow() == fBack || fBack == NULL)
		_UpdateBack();
}


/*!	Returns the last focussed non-hidden subset window belonging to the
	specified \a window.
*/
Window*
Desktop::_LastFocusSubsetWindow(Window* window)
{
	if (window == NULL)
		return NULL;

	for (Window* front = fFocusList.LastWindow(); front != NULL;
			front = front->PreviousWindow(kFocusList)) {
		if (front != window && !front->IsHidden()
			&& window->HasInSubset(front))
			return front;
	}

	return NULL;
}


/*!	\brief Checks whether or not a fake mouse moved message needs to be sent
	to the previous mouse window.

	You need to have the all window lock held when calling this method.
*/
bool
Desktop::_CheckSendFakeMouseMoved(const Window* lastWindowUnderMouse)
{
	Window* window = WindowAt(fLastMousePosition);
	return window != lastWindowUnderMouse;
}


/*!	\brief Sends a fake B_MOUSE_MOVED event to the window under the mouse,
		and also updates the current view under the mouse.

	This has only to be done in case the view changed without mouse movement,
	ie. because of a workspace change, a closing window, or programmatic window
	movement.

	You must not have locked any windows when calling this method.
*/
void
Desktop::_SendFakeMouseMoved(Window* window)
{
	int32 viewToken = B_NULL_TOKEN;
	EventTarget* target = NULL;

	LockAllWindows();

	if (window == NULL)
		window = WindowAt(fLastMousePosition);

	if (window != NULL) {
		BMessage message;
		window->MouseMoved(&message, fLastMousePosition, &viewToken, true,
			true);

		if (viewToken != B_NULL_TOKEN)
			target = &window->EventTarget();
	}

	if (viewToken != B_NULL_TOKEN)
		SetViewUnderMouse(window, viewToken);
	else {
		SetViewUnderMouse(NULL, B_NULL_TOKEN);
		SetCursor(NULL);
	}

	UnlockAllWindows();

	if (target != NULL)
		EventDispatcher().SendFakeMouseMoved(*target, viewToken);
}


void
Desktop::_RebuildClippingForAllWindows(BRegion& stillAvailableOnScreen,
	int32 workspace)
{
	if (workspace < 0)
		workspace = fCurrentWorkspace;

	// Multi-GPU: every window in this loop comes from the same
	// workspace's own list, so they all belong to the same screen --
	// look it up once instead of per-window, and seed the available
	// region from THAT screen's own frame instead of a single
	// Desktop-wide cache (which could be stale/wrong for any screen
	// other than whichever last ran _ScreenChanged()).
	Screen* screen = ScreenForWorkspace(workspace);

	// the available region on screen starts with the entire screen area
	// each window on the screen will take a portion from that area
	stillAvailableOnScreen.Set(screen->Frame());

	// Parallel accumulator for CompositingVisibleRegion(): same idea as
	// stillAvailableOnScreen, except a window carrying
	// kWindowAlphaCompositingFlag does not exclude the area it covers --
	// so whatever is beneath it still contributes to
	// Desktop::CompositeDirtyRegion()'s blend there. Windows without the
	// flag exclude exactly as for stillAvailableOnScreen, so when no
	// alpha-compositing window is present the two stay identical.
	BRegion stillAvailableForCompositing(screen->Frame());

	// set clipping of each window
	for (Window* window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (!window->IsHidden()) {
			// Multi-GPU: a B_ALL_WORKSPACES window (Tracker's desktop
			// background, Deskbar) is a member of every workspace's list,
			// including rows belonging to screens other than the one its
			// DrawingEngine is actually bound to -- confirmed on real
			// hardware: without this guard, a secondary screen's own
			// clipping pass would overwrite such a window's SetScreen()/
			// SetClipping()/SetCompositingClipping() with ITS geometry,
			// even though the window keeps physically drawing through
			// its original screen's engine regardless. That leaves the
			// window clipped against the wrong screen's shape/resolution
			// whenever its real screen later tries to actually redraw
			// it, and corrupts its Screen() bookkeeping for anything
			// that reads it later (e.g. the cross-GPU drag guard). Only
			// the pass belonging to a window's own screen is allowed to
			// touch its clipping/Screen() -- every other screen's pass
			// still excludes its region below (reserving its space, so
			// real windows on that other screen don't draw under it),
			// just without touching the window itself.
			bool ownsThisWindow = window->Screen() == NULL
				|| window->Screen() == screen;
			if (ownsThisWindow) {
				window->SetClipping(&stillAvailableOnScreen);
				window->SetCompositingClipping(&stillAvailableForCompositing);
				window->SetScreen(screen);

				if (window->ServerWindow()->IsDirectlyAccessing()) {
					window->ServerWindow()->HandleDirectConnection(
						B_DIRECT_MODIFY | B_CLIPPING_MODIFIED);
				}
			}

			// that windows region is not available on screen anymore
			stillAvailableOnScreen.Exclude(&window->VisibleRegion());
			if ((window->Flags() & kWindowAlphaCompositingFlag) == 0)
				stillAvailableForCompositing.Exclude(&window->VisibleRegion());
		}
	}
}


void
Desktop::_TriggerWindowRedrawing(BRegion& dirtyRegion, BRegion& exposeRegion,
	int32 workspace)
{
	if (workspace < 0)
		workspace = fCurrentWorkspace;

	// send redraw messages to all windows intersecting the dirty region
	for (Window* window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (!window->IsHidden()
			&& dirtyRegion.Intersects(window->VisibleRegion().Frame()))
			window->ProcessDirtyRegion(dirtyRegion, exposeRegion);
	}
}


void
Desktop::_SetBackground(BRegion& background, Screen* screen)
{
	// NOTE: the drawing operation is carried out
	// in the clipping region rebuild, but it is
	// ok actually, because it also avoids trails on
	// moving windows

	if (screen == NULL)
		screen = ScreenForWorkspace(fCurrentWorkspace);

	int32 workspace = screen->DisplayedWorkspace();
	if (workspace < 0)
		workspace = fCurrentWorkspace;

	// Multi-GPU: each screen keeps its own "what's not covered by any
	// window" staleness cache (Screen::BackgroundRegion()) and its own
	// DrawingEngine, instead of one shared Desktop-wide region/engine --
	// otherwise a background-fill meant for one screen could land on
	// (or be suppressed by the staleness check of) a completely
	// different screen's framebuffer.
	BRegion& backgroundRegion = screen->BackgroundRegion();

	// remember the region not covered by any windows
	// and redraw the dirty background
	BRegion dirtyBackground(background);
	dirtyBackground.Exclude(&backgroundRegion);
	dirtyBackground.IntersectWith(&background);
	backgroundRegion = background;
	if (dirtyBackground.Frame().IsValid()) {
		DrawingEngine* engine = screen->GetDrawingEngine();
		if (engine != NULL && engine->LockParallelAccess()) {
			engine->FillRegion(dirtyBackground,
				fWorkspaces[workspace].Color());

			engine->UnlockParallelAccess();
		}
	}
}


//!	The all window lock must be held when calling this function.
void
Desktop::RebuildAndRedrawAfterWindowChange(Window* changedWindow,
	BRegion& dirty)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);
	if (!changedWindow->IsVisible() || dirty.CountRects() == 0)
		return;

	// The following loop is pretty much a copy of
	// _RebuildClippingForAllWindows(), but will also
	// take care about restricting our dirty region.

	// Multi-GPU: operate against changedWindow's OWN workspace/screen,
	// not fCurrentWorkspace -- changedWindow can legitimately be on a
	// screen other than the one currently focused (e.g. a window
	// updating itself on a background monitor), and iterating the
	// globally-focused workspace's window list in that case would both
	// miss changedWindow entirely and touch unrelated windows.
	int32 workspace = changedWindow->CurrentWorkspace();
	if (workspace < 0)
		workspace = fCurrentWorkspace;
	Screen* screen = ScreenForWorkspace(workspace);

	// figure out what the entire screen area is
	BRegion stillAvailableOnScreen(screen->Frame());

	// see _RebuildClippingForAllWindows() for what this is
	BRegion stillAvailableForCompositing(screen->Frame());

	// set clipping of each window
	for (Window* window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (!window->IsHidden()) {
			if (window == changedWindow)
				dirty.IntersectWith(&stillAvailableOnScreen);

			window->SetClipping(&stillAvailableOnScreen);
			window->SetCompositingClipping(&stillAvailableForCompositing);
			window->SetScreen(screen);

			if (window->ServerWindow()->IsDirectlyAccessing()) {
				window->ServerWindow()->HandleDirectConnection(
					B_DIRECT_MODIFY | B_CLIPPING_MODIFIED);
			}

			// that windows region is not available on screen anymore
			stillAvailableOnScreen.Exclude(&window->VisibleRegion());
			if ((window->Flags() & kWindowAlphaCompositingFlag) == 0)
				stillAvailableForCompositing.Exclude(&window->VisibleRegion());
		}
	}

	_SetBackground(stillAvailableOnScreen, screen);
	_WindowChanged(changedWindow);

	_TriggerWindowRedrawing(dirty, dirty, workspace);
}


//! Suspend all windows with direct access to the frame buffer
void
Desktop::_SuspendDirectFrameBufferAccess()
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->IsDirectlyAccessing())
			window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
	}
}


//! Resume all windows with direct access to the frame buffer
void
Desktop::_ResumeDirectFrameBufferAccess()
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->IsHidden() || !window->InWorkspace(fCurrentWorkspace))
			continue;

		if (window->ServerWindow()->HasDirectFrameBufferAccess()) {
			window->ServerWindow()->HandleDirectConnection(
				B_DIRECT_START | B_BUFFER_RESET, B_MODE_CHANGED);
		}
	}
}


void
Desktop::ScreenChanged(Screen* screen)
{
	AutoWriteLocker windowLocker(fWindowLock);

	AutoWriteLocker screenLocker(fScreenLock);
	screen->SetPreferredMode();
	screenLocker.Unlock();

	_ScreenChanged(screen);
}


void
Desktop::_ScreenChanged(Screen* screen)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	fVirtualScreen.UpdateFrame();

	if (fCompositor2DEnabled) {
		for (Window* window = fAllWindows.FirstWindow(); window != NULL;
				window = window->NextWindow(kAllWindowList)) {
			if (!window->HasBackingStore())
				window->AllocateBackingStore();
		}
	}

	// the entire screen is dirty, because we're actually
	// operating on an all new buffer in memory
	BRegion dirty(screen->Frame());

	// Multi-GPU: input_server's screen-bounds clamp is a single global
	// rectangle that pre-dates multi-GPU support -- it has no notion of
	// "whose" bounds these are, it's just the one rect absolute cursor
	// movement gets confined to. Only push an update when the screen
	// that just changed mode is the one that actually owns the cursor
	// right now (the one showing the focused workspace); otherwise
	// changing a NON-focused secondary screen's resolution from the
	// preflet would clamp cursor movement on the screen the user is
	// actually looking at down to the other screen's resolution.
	// Confirmed on real hardware.
	if (screen == ScreenForWorkspace(fCurrentWorkspace))
		gInputManager->UpdateScreenBounds(screen->Frame());

	// Multi-GPU: operate against the SPECIFIC screen that changed, not
	// whichever workspace/screen happens to be globally focused -- a
	// secondary GPU's mode can change while a different screen has
	// focus, and this must never touch that other screen's clipping,
	// background, or window list.
	int32 workspace = screen->DisplayedWorkspace();
	if (workspace < 0)
		workspace = fCurrentWorkspace;

	BRegion background;
	_RebuildClippingForAllWindows(background, workspace);

	screen->BackgroundRegion().MakeEmpty();
		// makes sure that the complete background is redrawn
	_SetBackground(background, screen);

	// figure out dirty region
	dirty.Exclude(&background);
	_TriggerWindowRedrawing(dirty, dirty, workspace);

	// send B_SCREEN_CHANGED to windows on that screen
	BMessage update(B_SCREEN_CHANGED);
	update.AddInt64("when", real_time_clock_usecs());
	update.AddRect("frame", screen->Frame());
	update.AddInt32("mode", screen->ColorSpace());

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->Screen() == screen)
			window->ServerWindow()->ScreenChanged(&update);
	}
}


/*!	\brief activate one of the app's windows.
*/
status_t
Desktop::_ActivateApp(team_id team)
{
	// search for an unhidden window in the current workspace

	AutoWriteLocker locker(fWindowLock);

	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (!window->IsHidden() && window->IsNormal()
			&& window->ServerWindow()->ClientTeam() == team) {
			ActivateWindow(window);
			return B_OK;
		}
	}

	// search for an unhidden window to give focus to

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		// if window is a normal window of the team, and not hidden,
		// we've found our target
		if (!window->IsHidden() && window->IsNormal()
			&& window->ServerWindow()->ClientTeam() == team) {
			ActivateWindow(window);
			return B_OK;
		}
	}

	// TODO: we cannot maximize minimized windows here (with the window lock
	// write locked). To work-around this, we could forward the request to
	// the ServerApp of this team - it maintains its own window list, and can
	// therefore call ActivateWindow() without holding the window lock.
	return B_BAD_VALUE;
}


void
Desktop::_SetCurrentWorkspaceConfiguration()
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	status_t status = fDirectScreenLock.LockWithTimeout(1000000L);
	if (status != B_OK) {
		// The application having the direct screen lock didn't give it up in
		// time, make it crash
		syslog(LOG_ERR, "Team %" B_PRId32 " did not give up its direct screen "
			"lock.\n", fDirectScreenTeam);

		debug_thread(fDirectScreenTeam);
		fDirectScreenTeam = -1;
	} else
		fDirectScreenLock.Unlock();

	AutoWriteLocker _(fScreenLock);

	// Multi-GPU: only the screen this workspace actually belongs to
	// should have its hardware touched here -- SetConfiguration() below
	// otherwise unconditionally re-runs SetMode()/SetPreferredMode()/
	// SetBestMode() on every discovered screen on every single workspace
	// switch, including ones that have nothing to do with it. Ported
	// from the old MultiGPU branch (commit 82289e7a47), which found this
	// to be a plausible source of visible disturbance on real hardware
	// sharing a bus/bridge, not just wasted work.
	Screen* targetScreen = ScreenForWorkspace(fCurrentWorkspace);

	uint32 changedScreens;
	fVirtualScreen.SetConfiguration(*this,
		fWorkspaces[fCurrentWorkspace].StoredScreenConfiguration(),
		fWorkspaces[fCurrentWorkspace].CurrentScreenConfiguration(),
		&changedScreens, targetScreen);

	// Multi-GPU: this tests the bit that's actually at position 0 of the
	// already-shifted changedScreens, not (1 << i) against it -- after i
	// shifts, bit 0 of the shifted value IS original bit i. The previous
	// "& (1 << i)" tested bit i of an i-times-shifted value, i.e.
	// original bit 2*i, and on top of that passed the wrong index (i, not
	// 2*i) to ScreenAt() whenever it did happen to match -- for any
	// screen index >= 1 whose bit wasn't exactly reproduced by that
	// coincidence, _ScreenChanged() was silently never called at all.
	// Confirmed on real hardware: switching to a secondary GPU's
	// workspace with a different stored resolution visibly changed the
	// mode but left every window's clipping/backing store and any
	// B_SCREEN_CHANGED-dependent window position (e.g. the surrogate
	// Deskbar) completely stale -- striped/torn redraws of already-open
	// windows, and the surrogate Deskbar staying wherever the last
	// *explicit* Screen-preflet Apply (Desktop::SetScreenMode(), which
	// calls _ScreenChanged() directly and was never affected by this)
	// had left it, ignoring every resolution change actually triggered
	// by a workspace switch instead.
	for (int32 i = 0; changedScreens != 0; i++, changedScreens /= 2) {
		if ((changedScreens & 1) != 0)
			_ScreenChanged(fVirtualScreen.ScreenAt(i));
	}
}


/*!	Path to the dedicated multi-GPU settings file (BDF-keyed GPU order and
	per-BDF EDID-unset overrides), a flattened BMessage under the same
	settings directory DesktopSettings uses, kept entirely separate from
	the existing flat, positional "Screen_data" file (which has no keying
	and is already read redundantly in three different places) so this
	feature can't corrupt or depend on that file's layout.
*/
static status_t
gpu_order_settings_path(BPath& path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status != B_OK)
		return status;

	status = path.Append("system/app_server");
	if (status != B_OK)
		return status;

	status = create_directory(path.Path(), 0755);
	if (status != B_OK)
		return status;

	return path.Append("gpu_order");
}


static bool
read_gpu_order_settings(BMessage& stored)
{
	BPath path;
	if (gpu_order_settings_path(path) != B_OK)
		return false;

	BFile file(path.Path(), B_READ_ONLY);
	return file.InitCheck() == B_OK && stored.Unflatten(&file) == B_OK;
}


static status_t
write_gpu_order_settings(const BMessage& stored)
{
	BPath path;
	status_t status = gpu_order_settings_path(path);
	if (status != B_OK)
		return status;

	BFile file(path.Path(), B_CREATE_FILE | B_ERASE_FILE | B_WRITE_ONLY);
	if (file.InitCheck() != B_OK)
		return file.InitCheck();

	return stored.Flatten(&file);
}


static BStringList
read_configured_gpu_order(const BMessage& stored)
{
	BStringList order;
	BString bdf;
	for (int32 i = 0; stored.FindString("gpu_order", i, &bdf) == B_OK; i++)
		order.Add(bdf);
	return order;
}


/*!	User override (the Screen preflet's "Unset EDID" button, secondary
	GPUs only) forcing \a bdf to be treated as EDID-less regardless of
	what the driver actually reports.
*/
static bool
is_edid_unset(const BMessage& stored, const BString& bdf)
{
	if (bdf.IsEmpty())
		return false;

	BString key("edidunset_");
	key << bdf;
	bool unset = false;
	stored.FindBool(key, &unset);
	return unset;
}


/*!	Best-effort PCI BDF ("bbddff" hex) for \a screen, empty if its
	HWInterface isn't an AccelerantHWInterface or doesn't expose one (see
	AccelerantHWInterface::GetPciLocation()).
*/
static BString
screen_bdf(Screen* screen)
{
	AccelerantHWInterface* accelerant
		= dynamic_cast<AccelerantHWInterface*>(screen->HWInterface());
	uint8 bus, device, function;
	if (accelerant == NULL
		|| accelerant->GetPciLocation(&bus, &device, &function) != B_OK) {
		return BString();
	}

	char bdf[7];
	snprintf(bdf, sizeof(bdf), "%02x%02x%02x", bus, device, function);
	return bdf;
}


/*!	The BDF of the screen that should be treated as primary -- the
	configured GPU order's first entry, if it actually matches one of
	\a discoveredBdfs; empty otherwise, meaning "fall back further" (see
	auto_detected_primary_bdf() below, and ultimately whichever screen
	was discovered first).
*/
static BString
determine_primary_bdf(const BStringList& order, const BStringList& discoveredBdfs)
{
	if (order.CountStrings() == 0 || order.StringAt(0).IsEmpty())
		return BString();

	if (discoveredBdfs.HasString(order.StringAt(0)))
		return order.StringAt(0);

	return BString();
}


/*!	Last-resort auto-detected primary BDF, used only when
	determine_primary_bdf() above found no configured order: asks each
	screen's accelerant (via the optional B_IS_BOOT_PRIMARY_PIRATI hook,
	see boot_primary_hook.h) whether IT is the one the boot loader
	actually used. Empty if no screen answers (its accelerant doesn't
	implement the hook, e.g. a driver not yet in scope for it) or more
	than one claims to be primary (should never happen in practice;
	treated as ambiguous rather than guessing) -- callers fall back
	further to discovery index 0 in that case, same as before this
	existed.
*/
static BString
auto_detected_primary_bdf(const ScreenList& screens, const BStringList& bdfs)
{
	BString found;
	for (int32 i = 0; i < screens.CountItems(); i++) {
		Screen* screen = screens.ItemAt(i);
		AccelerantHWInterface* accelerant = screen != NULL
			? dynamic_cast<AccelerantHWInterface*>(screen->HWInterface())
			: NULL;
		if (accelerant == NULL)
			continue;

		bool isPrimary = false;
		if (accelerant->IsBootPrimary(&isPrimary) == B_OK && isPrimary) {
			if (!found.IsEmpty())
				return BString();		// more than one claims primary
			found = bdfs.StringAt(i);
		}
	}
	return found;
}


/*!	Rebuilds fActiveGpuScreens. The primary GPU is always treated as in
	use, DPMS_ON, and eligible for row 0 -- regardless of whether it has
	a usable EDID. Only secondary GPUs are gated on EDID presence
	(driver-reported, or forced off via the preflet's "Unset EDID").
	This matters on real hardware: some drivers (e.g. this fork's
	matrox) don't implement GetEDID() at all and instead query the
	monitor's valid modes over DDC internally -- that card still
	obviously has a working, in-use display, so gating it the same way
	as an EDID-less *secondary* (which really might have no monitor
	attached) would be wrong, and if it's the only GPU in the system,
	would wrongly DPMS it off entirely.

	The primary is determined by, in order: the configured GPU order's
	first entry (if it matches a discovered screen), then the
	auto-detected boot primary (if exactly one screen's accelerant can
	answer that), then whichever screen was discovered first.
*/
void
Desktop::_UpdateActiveGpuScreens()
{
	fActiveGpuScreens.MakeEmpty();

	BMessage stored;
	bool haveStored = read_gpu_order_settings(stored);
	BStringList order = haveStored ? read_configured_gpu_order(stored)
		: BStringList();

	ScreenList allScreens;
	BStringList allBdfs;
	for (int32 i = 0; i < fVirtualScreen.CountScreens(); i++) {
		Screen* screen = fVirtualScreen.ScreenAt(i);
		if (screen == NULL || screen->HWInterface() == NULL)
			continue;
		allScreens.AddItem(screen);
		allBdfs.Add(screen_bdf(screen));
	}

	BString primaryBdf = determine_primary_bdf(order, allBdfs);
	if (primaryBdf.IsEmpty())
		primaryBdf = auto_detected_primary_bdf(allScreens, allBdfs);
	bool primaryIsFallback = primaryBdf.IsEmpty();

	// Multi-GPU: this decision (which screens end up DPMS_ON/active vs.
	// DPMS_OFF/skipped) is exactly the kind of thing that's otherwise
	// invisible on real hardware -- app_server logs nothing here by
	// default (ATRACE/STRACE are no-ops in release builds). syslog() is
	// not compiled out; log unconditionally until this has seen enough
	// real multi-GPU hardware to be trusted blind, same discipline as
	// the old MultiGPU branch's own diagnostic-logging commits.
	syslog(LOG_INFO, "Multi-GPU: _UpdateActiveGpuScreens(): %" B_PRId32
		" screen(s) discovered, primaryBdf=\"%s\"%s", allScreens.CountItems(),
		primaryBdf.String(), primaryIsFallback ? " (fallback: index 0)" : "");

	ScreenList candidates;
	BStringList candidateBdfs;
	for (int32 i = 0; i < allScreens.CountItems(); i++) {
		Screen* screen = allScreens.ItemAt(i);
		const BString& bdf = allBdfs.StringAt(i);
		bool isPrimary = primaryIsFallback ? (i == 0) : (bdf == primaryBdf);

		bool hasEDID;
		if (isPrimary) {
			hasEDID = true;
		} else {
			edid1_info edid;
			uint32 version = 0;
			status_t edidStatus = screen->HWInterface()->GetEDID(&edid,
				sizeof(edid), &version);
			hasEDID = edidStatus == B_OK;
			bool unsetOverride = hasEDID && haveStored
				&& is_edid_unset(stored, bdf);
			if (unsetOverride)
				hasEDID = false;
			syslog(LOG_INFO, "Multi-GPU:   [%" B_PRId32 "] bdf=\"%s\" "
				"primary=no GetEDID()=%" B_PRId32 " edid_unset_override=%s"
				" -> hasEDID=%s", i, bdf.String(), (int32)edidStatus,
				unsetOverride ? "yes" : "no", hasEDID ? "yes" : "no");
		}

		screen->HWInterface()->SetDPMSMode(
			hasEDID ? B_DPMS_ON : B_DPMS_OFF);
		syslog(LOG_INFO, "Multi-GPU:   [%" B_PRId32 "] bdf=\"%s\" primary=%s"
			" -> DPMS %s", i, bdf.String(), isPrimary ? "yes" : "no",
			hasEDID ? "ON" : "OFF");

		if (hasEDID) {
			candidates.AddItem(screen);
			candidateBdfs.Add(bdf);
		}
	}

	// Apply the user-configured order, if any: listed screens first (in
	// the order given, primary == first), then every screen not in the
	// list keeps its relative discovery-order position.
	for (int32 i = 0; i < order.CountStrings(); i++) {
		if (order.StringAt(i).IsEmpty())
			continue;

		int32 j = candidateBdfs.IndexOf(order.StringAt(i));
		if (j < 0)
			continue;

		fActiveGpuScreens.AddItem(candidates.ItemAt(j));
		candidates.RemoveItemAt(j);
		candidateBdfs.Remove(j, 1);
	}
	// Multi-GPU: the determined primary (primaryBdf, computed above --
	// configured order's first entry, else auto-detected boot primary,
	// else discovery index 0) must always end up first in
	// ActiveGpuScreens(), even with no configured order at all. Without
	// this, whatever's left in `candidates` here is in raw discovery
	// order, which has no relation to which GPU is primary -- confirmed
	// on real hardware: ATI was discovered before SM750, so with no
	// saved gpu_order file SM750 (the actual, correctly-auto-detected
	// primary) ended up second, meaning workspace 0 -- where every app,
	// Tracker's desktop window, and the boot-time cursor all land by
	// default -- was bound to ATI instead. Insert the primary first if
	// it's still an unplaced candidate (the configured-order loop above
	// already placed it if the user's saved order listed it explicitly).
	if (!primaryBdf.IsEmpty()) {
		int32 primaryIndex = candidateBdfs.IndexOf(primaryBdf);
		if (primaryIndex >= 0) {
			fActiveGpuScreens.AddItem(candidates.ItemAt(primaryIndex));
			candidates.RemoveItemAt(primaryIndex);
			candidateBdfs.Remove(primaryIndex, 1);
		}
	}
	for (int32 j = 0; j < candidates.CountItems(); j++)
		fActiveGpuScreens.AddItem(candidates.ItemAt(j));

	// Multi-GPU: give each active screen its own initial displayed
	// workspace -- the first workspace of the row it owns (row i, for
	// screen index i in this list; see ScreenForWorkspace()). Screens
	// not in this list (DPMS_OFF, no monitor) keep whatever they had.
	int32 columns = fSettings.IsSet() ? fSettings->WorkspacesColumns() : 1;
	if (columns < 1)
		columns = 1;
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++)
		fActiveGpuScreens.ItemAt(i)->SetDisplayedWorkspace(i * columns);

	syslog(LOG_INFO, "Multi-GPU: result: %" B_PRId32 " active screen(s),"
		" columns=%" B_PRId32, fActiveGpuScreens.CountItems(), columns);
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		Screen* screen = fActiveGpuScreens.ItemAt(i);
		syslog(LOG_INFO, "Multi-GPU:   active[%" B_PRId32 "] bdf=\"%s\""
			" displayedWorkspace=%" B_PRId32, i, screen_bdf(screen).String(),
			screen->DisplayedWorkspace());
	}

	// Multi-GPU: pin VirtualScreen's single legacy interface (the thing
	// Desktop::HWInterface()/GetDrawingEngine() still forward to, relied
	// on by every pre-existing, non-multi-GPU-aware caller -- ServerApp's
	// BScreen-style mode/DPMS/brightness/EDID queries among others) to
	// the primary we just determined, instead of leaving it on whatever
	// screen VirtualScreen::AddScreen() happened to iterate last.
	if (fActiveGpuScreens.CountItems() > 0)
		fVirtualScreen.SetPrimaryInterface(fActiveGpuScreens.ItemAt(0));
}


/*!	Multi-GPU: which active screen owns \a workspace's row (row =
	workspace / columns, screen = row % ActiveGpuScreens().CountItems(),
	cycling if there are more rows than active GPUs). Falls back to
	fVirtualScreen.ScreenAt(0) when there are no active GPU screens yet
	(very early boot, before the first _UpdateActiveGpuScreens() call) --
	same single screen every other code path already assumes at that
	point. With zero or one active GPU screens (today's single-GPU case),
	this always returns that same one screen for every workspace.
*/
Screen*
Desktop::ScreenForWorkspace(int32 workspace) const
{
	if (fActiveGpuScreens.CountItems() == 0)
		return fVirtualScreen.ScreenAt(0);

	int32 columns = fSettings.IsSet() ? fSettings->WorkspacesColumns() : 1;
	if (columns < 1)
		columns = 1;

	int32 row = workspace / columns;
	return fActiveGpuScreens.ItemAt(row % fActiveGpuScreens.CountItems());
}


bool
Desktop::AllActiveGpusHaveHardwareCursor() const
{
	for (int32 i = 0; i < fActiveGpuScreens.CountItems(); i++) {
		::HWInterface* interface = fActiveGpuScreens.ItemAt(i)->HWInterface();
		if (interface == NULL || !interface->HasSetCursorBitmap()
			|| !interface->IsHardwareCursorUserEnabled()) {
			return false;
		}
	}
	return true;
}


void
Desktop::GpuConfigurationChanged()
{
	AutoWriteLocker _(fScreenLock);
	_UpdateActiveGpuScreens();
}


void
Desktop::SetGpuOrder(const BStringList& order)
{
	BMessage stored;
	read_gpu_order_settings(stored);

	stored.RemoveName("gpu_order");
	for (int32 i = 0; i < order.CountStrings(); i++)
		stored.AddString("gpu_order", order.StringAt(i));

	write_gpu_order_settings(stored);
	GpuConfigurationChanged();
}


void
Desktop::SetGpuEdidUnset(const BString& bdf, bool unset)
{
	if (bdf.IsEmpty())
		return;

	BMessage stored;
	read_gpu_order_settings(stored);

	BString key("edidunset_");
	key << bdf;
	stored.RemoveName(key);
	if (unset)
		stored.AddBool(key, true);

	write_gpu_order_settings(stored);
	GpuConfigurationChanged();
}


/*static*/ bool
Desktop::IsBdfEdidUnset(const BString& bdf)
{
	BMessage stored;
	if (!read_gpu_order_settings(stored))
		return false;
	return is_edid_unset(stored, bdf);
}


/*!	Changes the current workspace to the one specified by \a index.
	You must hold the all window lock when calling this method.
*/
void
Desktop::_SetWorkspace(int32 index, bool moveFocusWindow)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	int32 previousIndex = fCurrentWorkspace;
	rgb_color previousColor = fWorkspaces[fCurrentWorkspace].Color();
	bool movedMouseEventWindow = false;
	Window* movedWindow = NULL;
	if (moveFocusWindow) {
		if (fMouseEventWindow != NULL)
			movedWindow = fMouseEventWindow;
		else
			movedWindow = FocusWindow();
	}

	// Multi-GPU: never let the dragged/focused window follow a workspace
	// switch onto a different screen than the one its DrawingEngine is
	// bound to -- confirmed on real hardware that without this, the
	// window keeps physically drawing through its original screen's
	// engine while nominally considered part of the other screen's
	// workspace (see _ClampWorkspacesToWindowScreen()'s comment). Treat
	// it exactly as if there were no window to move for this switch;
	// the window itself is left untouched, still a member of
	// previousIndex, simply no longer visible once the user has moved on
	// to the other screen's row.
	if (movedWindow != NULL && movedWindow->Screen() != NULL
		&& ScreenForWorkspace(index) != movedWindow->Screen()) {
		// Multi-GPU: this window was being actively dragged/clicked --
		// MouseFilter::Filter() checks Desktop::MouseEventWindow() first,
		// before any real hit-test, so leaving it set would keep routing
		// every subsequent mouse move/click to this window regardless of
		// which workspace is now current (confirmed on real hardware:
		// clicks kept landing on the abandoned screen, and an in-progress
		// title-bar drag kept visibly repositioning/redrawing the window
		// there, entirely server-side, oblivious to the switch). Release
		// the grab -- the window stays exactly where it was, but the
		// drag/click gesture itself ends here, same as letting go of the
		// mouse button would.
		//
		// ResetMouseTracking() is the important part: it also clears the
		// window's OWN internal drag-delta tracking (DefaultWindowBehaviour's
		// DragState), which SetMouseEventWindow(NULL) alone does not touch.
		// Without it, the window still believed it was mid-drag the next
		// time the mouse legitimately hit it again (e.g. after returning to
		// its own screen) -- confirmed on real hardware: the stale
		// fLastMousePosition made it compute a huge delta against the new,
		// unrelated cursor position and jump away, repeatedly, every time
		// the mouse approached it.
		movedWindow->ResetMouseTracking();
		SetMouseEventWindow(NULL);
		SetViewUnderMouse(NULL, B_NULL_TOKEN);
		movedWindow = NULL;
	}

	if (movedWindow != NULL) {
		if (movedWindow->IsNormal()) {
			if (!movedWindow->InWorkspace(index)) {
				// The window currently being dragged will follow us to this
				// workspace if it's not already on it.
				// But only normal windows are following
				uint32 oldWorkspaces = movedWindow->Workspaces();

				WindowStack* stack = movedWindow->GetWindowStack();
				if (stack != NULL) {
					for (int32 s = 0; s < stack->CountWindows(); s++) {
						Window* stackWindow = stack->LayerOrder().ItemAt(s);

						_Windows(previousIndex).RemoveWindow(stackWindow);
						_Windows(index).AddWindow(stackWindow,
							stackWindow->Frontmost(
								_Windows(index).FirstWindow(), index));

						// send B_WORKSPACES_CHANGED message
						stackWindow->WorkspacesChanged(oldWorkspaces,
							stackWindow->Workspaces());
					}
				}
				// TODO: subset windows will always flicker this way

				movedMouseEventWindow = true;

				NotifyWindowWorkspacesChanged(movedWindow,
					movedWindow->Workspaces());
			} else {
				// make sure it's frontmost
				_Windows(index).RemoveWindow(movedWindow);
				_Windows(index).AddWindow(movedWindow,
					movedWindow->Frontmost(_Windows(index).FirstWindow(),
					index));
			}
		}

		movedWindow->Anchor(index).position = movedWindow->Frame().LeftTop();
	}

	if (movedWindow == NULL || movedWindow->InWorkspace(previousIndex))
		fLastWorkspaceFocus[previousIndex] = FocusWindow();
	else
		fLastWorkspaceFocus[previousIndex] = NULL;

	// build region of windows that are no longer visible in the new workspace

	BRegion dirty;

	// Multi-GPU: previousIndex and index can belong to entirely
	// different screens (switching global focus from one GPU's row to
	// another's) -- in that case previousIndex's screen isn't changing
	// at all and must be left completely alone: don't deactivate its
	// windows, don't mark anything dirty, don't clear their current-
	// workspace membership. Only run this "leaving" bookkeeping when
	// previousIndex and index actually share the same screen (including
	// the ordinary single-GPU case, where they always do).
	Screen* targetScreen = ScreenForWorkspace(index);
	Screen* previousScreen = ScreenForWorkspace(previousIndex);
	if (previousScreen == targetScreen) {
		for (Window* window = CurrentWindows().FirstWindow();
				window != NULL; window = window->NextWindow(previousIndex)) {
			// store current position in Workspace anchor
			window->Anchor(previousIndex).position = window->Frame().LeftTop();

			if (!window->IsHidden()
				&& window->ServerWindow()->IsDirectlyAccessing())
				window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);

			window->WorkspaceActivated(previousIndex, false);

			if (window->InWorkspace(index))
				continue;

			if (!window->IsHidden()) {
				// this window will no longer be visible
				dirty.Include(&window->VisibleRegion());
			}

			window->SetCurrentWorkspace(-1);
		}
	}

	fPreviousWorkspace = fCurrentWorkspace;
	fCurrentWorkspace = index;
	targetScreen->SetDisplayedWorkspace(index);

	// Multi-GPU: the mouse cursor (EventDispatcher's MoveCursorTo target)
	// must follow focus to whichever screen now owns the current
	// workspace -- EventDispatcher caches this pointer and is never asked
	// to re-resolve it on its own (see EventDispatcher::SetHWInterface()'s
	// only other caller, in Desktop::Init()).
	fEventDispatcher.SetHWInterface(targetScreen->HWInterface());

	// Multi-GPU: Desktop::Init() only ever calls SetCursorVisible(true)
	// once, on whichever single screen it resolved at boot -- a screen
	// that only becomes the focus target later via a cross-screen switch
	// (like this one) may never have had its own cursor turned on at
	// all. Confirmed on real hardware: a secondary screen that otherwise
	// shows a real signal never displayed a cursor. Idempotent if it was
	// already visible.
	if (targetScreen->HWInterface() != NULL)
		targetScreen->HWInterface()->SetCursorVisible(true);

	// Multi-GPU: explicitly hide the cursor on the screen being left
	// behind, instead of just letting it go stale (MoveCursorTo() simply
	// stops being called there once EventDispatcher's interface changes
	// above, which leaves the cursor frozen in place, still drawn, rather
	// than actually hidden).
	if (previousScreen != NULL && previousScreen != targetScreen
		&& previousScreen->HWInterface() != NULL) {
		previousScreen->HWInterface()->SetCursorVisible(false);
	}

	// Change the display modes, if needed
	_SetCurrentWorkspaceConfiguration();

	// Multi-GPU: input_server's cursor-clamp bounds must track whichever
	// screen now has focus on every single workspace switch, not just
	// ones where _SetCurrentWorkspaceConfiguration() above actually
	// detected a real mode change (it only calls _ScreenChanged(), the
	// ONLY other place this gets asserted, when a screen's mode
	// genuinely differs from what it was already showing). Switching
	// focus to a screen whose own stored mode hasn't changed -- by far
	// the common case -- left the bounds stuck at whatever the
	// previously-focused screen's resolution was. Confirmed on real
	// hardware: after changing a secondary GPU's workspace to a smaller
	// resolution, then switching back to the (unchanged) primary, the
	// cursor stayed clamped to the secondary's smaller bounds. Harmless
	// to call unconditionally -- same value as before when the screen
	// or its mode didn't actually change.
	gInputManager->UpdateScreenBounds(targetScreen->Frame());

	// Show windows, and include them in the changed region - but only
	// those that were not visible before (or whose position changed)

	WindowList windows(kWorkingList);
	BList previousRegions;

	for (Window* window = _Windows(index).FirstWindow();
			window != NULL; window = window->NextWindow(index)) {
		window->SetCurrentWorkspace(index);

		if (window->IsHidden())
			continue;

		// Multi-GPU: a cross-screen switch never actually hid this
		// window at all -- it belongs to targetScreen, which (per the
		// previousScreen == targetScreen guard above, for the symmetric
		// "leaving" loop) is left completely untouched by a cross-screen
		// switch and keeps rendering live the whole time, regardless of
		// which screen is globally focused. There is nothing to
		// "restore" here; trust its real, current frame instead of a
		// workspace anchor that was never meant to track a window that
		// never actually left -- confirmed on real hardware: without
		// this, a window's very first cross-screen round trip still
		// snapped it to a stale anchor once, even though every
		// subsequent round trip (once the anchor happened to already
		// match, purely by chance) stayed correct.
		if (previousScreen != targetScreen)
			continue;

		BPoint position = window->Anchor(index).position;

		if (position == kInvalidWindowPosition) {
			// if you enter a workspace for the first time, the position
			// of the window in the previous workspace is adopted
			position = window->Frame().LeftTop();
				// TODO: make sure the window is still on-screen if it
				//	was before!
		}

		if (!window->InWorkspace(previousIndex)) {
			// This window was not visible before, make sure its frame
			// is up-to-date
			if (window->Frame().LeftTop() != position) {
				BPoint offset = position - window->Frame().LeftTop();
				window->MoveBy((int32)offset.x, (int32)offset.y);
			}
			continue;
		}

		if (window->Frame().LeftTop() != position) {
			// the window was visible before, but its on-screen location changed
			BPoint offset = position - window->Frame().LeftTop();
			MoveWindowBy(window, offset.x, offset.y);
				// TODO: be a bit smarter than this...
		} else {
			// We need to remember the previous visible region of the
			// window if they changed their order
			ObjectDeleter<BRegion> region(new (std::nothrow)
				BRegion(window->VisibleRegion()));
			if (region.IsSet()) {
				if (previousRegions.AddItem(region.Detach()))
					windows.AddWindow(window);
			}
		}
	}

	_UpdateFronts(false);
	_UpdateFloating(previousIndex, index,
		movedMouseEventWindow ? movedWindow : NULL);

	// Multi-GPU: _SetBackground() below only repaints the part of its
	// given region that Screen::BackgroundRegion() doesn't already
	// believe is background -- a safe optimization when the compositor
	// rebuilds the whole picture from each window's own backing bitmap
	// every frame regardless. Without a compositor (direct rendering
	// straight onto the physical framebuffer), that assumption breaks
	// across a workspace switch: an area the OLD workspace's now-hidden
	// windows were actually still drawn over physically stays exactly as
	// it was, even though BackgroundRegion() still believes it's already
	// correctly painted background from some earlier, unrelated
	// computation -- leaving stale pixels from the previous workspace
	// visible as "background" in the new one. Force a full background
	// repaint on every switch when there's no compositor to rebuild the
	// picture some other way. Ported from the old MultiGPU branch
	// (commit 82289e7a47).
	if (!fCompositor2DEnabled)
		targetScreen->BackgroundRegion().MakeEmpty();

	BRegion stillAvailableOnScreen;
	_RebuildClippingForAllWindows(stillAvailableOnScreen);
	_SetBackground(stillAvailableOnScreen);

	for (Window* window = _Windows(index).FirstWindow(); window != NULL;
			window = window->NextWindow(index)) {
		// send B_WORKSPACE_ACTIVATED message
		window->WorkspaceActivated(index, true);

		if (!window->IsHidden()
			&& window->ServerWindow()->HasDirectFrameBufferAccess()) {
			window->ServerWindow()->HandleDirectConnection(
				B_DIRECT_START | B_BUFFER_RESET, B_MODE_CHANGED);
		}

		if (window->InWorkspace(previousIndex) || window->IsHidden()
			|| (window == movedWindow && movedWindow->IsNormal())
			|| (!window->IsNormal()
				&& window->HasInSubset(movedWindow))) {
			// This window was visible before, and is already handled in the
			// above loop
			continue;
		}

		dirty.Include(&window->VisibleRegion());
	}

	// Catch order changes in the new workspaces window list
	int32 i = 0;
	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(kWorkingList), i++) {
		BRegion* region = (BRegion*)previousRegions.ItemAt(i);
		region->ExclusiveInclude(&window->VisibleRegion());
		dirty.Include(region);
		delete region;
	}

	// Set new focus, but keep focus to a floating window if still visible
	if (movedWindow != NULL)
		SetFocusWindow(movedWindow);
	else if (!_Windows(index).HasWindow(FocusWindow())
		|| (FocusWindow() != NULL && !FocusWindow()->IsFloating()))
		SetFocusWindow(fLastWorkspaceFocus[index]);

	_WindowChanged(NULL);
	MarkDirty(dirty);

#if 0
	// Show the dirty regions of this workspace switch
	if (GetDrawingEngine()->LockParallelAccess()) {
		GetDrawingEngine()->FillRegion(dirty, (rgb_color){255, 0, 0});
		GetDrawingEngine()->UnlockParallelAccess();
		snooze(100000);
	}
#endif

	if (previousColor != fWorkspaces[fCurrentWorkspace].Color())
		RedrawBackground();
}
