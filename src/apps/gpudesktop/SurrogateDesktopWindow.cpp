/*
 * Multi-GPU: surrogate Desktop window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app".
 *
 * Deliberately NOT a Tracker BContainerWindow: a plain BView background
 * wrapped in a BShelf is all BShelf's replicant mechanism actually needs
 * (confirmed against Tracker's own BDeskWindow/PoseView use of the same
 * mechanism), and this app needs to be launchable once per active
 * secondary GPU with a distinct runtime signature, which a window inside
 * Tracker's single team cannot do.
 */

#include "SurrogateDesktopWindow.h"

#include <new>

#include <Entry.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Messenger.h>
#include <Path.h>
#include <Screen.h>
#include <Shelf.h>
#include <View.h>

#include <WindowPrivate.h>

#include <fcntl.h>
#include <unistd.h>


class BackgroundView : public BView {
public:
	BackgroundView(BRect frame)
		:
		BView(frame, "SurrogateDesktopBackground", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS)
	{
		// Multi-GPU: a fixed system color for now -- the Backgrounds
		// preflet's own multi-GPU tab support (MULTIGPU_PLAN.md's Phase 2
		// note) is what will let the user actually choose a color/bitmap
		// per GPU; this view already accepts any replicant dropped onto
		// it regardless.
		SetViewColor(ui_color(B_DESKTOP_COLOR));
		SetLowColor(ui_color(B_DESKTOP_COLOR));
	}
};


BRect
SurrogateDesktopWindow::_ScreenFrame(int32 screenIndex)
{
	screen_id id;
	id.id = screenIndex;
	BScreen screen(id);
	BRect frame = screen.Frame();
	if (frame.IsValid())
		return frame;

	// Fallback only reached if the screen already vanished between the
	// coordinator's 'aord' query and this window's construction.
	return BRect(0, 0, 639, 479);
}


uint32
SurrogateDesktopWindow::_TargetWorkspaces(int32 screenIndex)
{
	// Multi-GPU: two separate problems this must solve at once --
	//
	// 1) ServerWindow::MakeWindow() binds a new window's DrawingEngine to
	//    whichever screen owns Desktop's CURRENTLY FOCUSED workspace,
	//    unless this window asks for one or more SPECIFIC workspaces
	//    instead of B_ALL_WORKSPACES/B_CURRENT_WORKSPACE -- needed since
	//    this app is launched at boot, when the focused workspace is
	//    always the primary's own, regardless of which GPU --gpu= asked
	//    for. Confirmed on real hardware: without this, every surrogate
	//    instance rendered on the primary, on top of the real desktop.
	//
	// 2) BWindow::SetWorkspaces() is a no-op for any feel other than
	//    B_NORMAL_WINDOW_FEEL (its own long-standing "TODO: don't forget
	//    about Tracker's background window") -- so a kDesktopWindowFeel
	//    window, like this one, can never widen a too-narrow initial
	//    workspace mask after construction. Confirmed on real hardware:
	//    passing just one workspace at construction and calling
	//    SetWorkspaces(B_ALL_WORKSPACES) afterward left the window
	//    permanently stuck on that one workspace only -- the call simply
	//    never reached the server at all.
	//
	// The only fix for both is to compute the FULL target row up front
	// and pass it directly as the constructor's workspace argument.
	// 'wkfs' mirrors Desktop::WorkspacesForScreen() exactly, so this
	// never re-derives the row/column formula client-side.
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


SurrogateDesktopWindow::SurrogateDesktopWindow(int32 screenIndex)
	:
	BWindow(_ScreenFrame(screenIndex), "Desktop", kDesktopWindowLook,
		kDesktopWindowFeel,
		B_NOT_MOVABLE | B_WILL_ACCEPT_FIRST_CLICK | B_NOT_ZOOMABLE
			| B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE
			| B_ASYNCHRONOUS_CONTROLS,
		_TargetWorkspaces(screenIndex)),
	fScreenIndex(screenIndex),
	fBackgroundView(NULL),
	fShelf(NULL)
{
	fBackgroundView = new(std::nothrow) BackgroundView(Bounds());
	if (fBackgroundView != NULL)
		AddChild(fBackgroundView);

	_InitShelf();
}


SurrogateDesktopWindow::~SurrogateDesktopWindow()
{
	delete fShelf;
}


BString
SurrogateDesktopWindow::_QueryBdf(int32 screenIndex) const
{
	BString bdf;

	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return bdf;

	BMessage request('gbdf');
	request.AddInt32("screen", screenIndex);

	BMessage reply;
	if (appServer.SendMessage(&request, &reply) == B_OK)
		reply.FindString("bdf", &bdf);

	return bdf;
}


void
SurrogateDesktopWindow::_InitShelf()
{
	if (fBackgroundView == NULL)
		return;

	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;

	// Multi-GPU: keyed by this screen's own PCI BDF, not its raw discovery
	// index (which can legitimately change between boots) -- falls back
	// to the index only if this card doesn't expose a BDF (eg. vesa).
	BString bdf = _QueryBdf(fScreenIndex);

	BString fileName("gpu_desktop_shelf_");
	if (bdf.Length() > 0)
		fileName << bdf;
	else
		fileName << fScreenIndex;

	path.Append(fileName.String());

	close(open(path.Path(), O_RDONLY | O_CREAT, S_IRUSR | S_IWUSR
		| S_IRGRP | S_IROTH));

	entry_ref ref;
	if (get_ref_for_path(path.Path(), &ref) == B_OK)
		fShelf = new(std::nothrow) BShelf(&ref, fBackgroundView);
}
