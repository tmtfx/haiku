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
#include "SurrogateBackgroundImage.h"

#include <new>

#include <Entry.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Messenger.h>
#include <Node.h>
#include <Path.h>
#include <Screen.h>
#include <Shelf.h>
#include <View.h>

#include <WindowPrivate.h>

#include <be_apps/Tracker/Background.h>

#include <fcntl.h>
#include <unistd.h>


class BackgroundView : public BView {
public:
	BackgroundView(BRect frame)
		:
		BView(frame, "SurrogateDesktopBackground", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS)
	{
		// A plain placeholder until SurrogateDesktopWindow's constructor
		// applies the real, per-screen color (_ApplyBackgroundColor()) --
		// this view already accepts any replicant dropped onto it
		// regardless of color. A background image, if one is set
		// (_LoadBackgroundImage()), is applied via SetViewBitmap() by
		// SurrogateBackgroundImage -- no Draw() override needed here.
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
	fShelf(NULL),
	fBackgroundImage(NULL)
{
	fBackgroundView = new(std::nothrow) BackgroundView(Bounds());
	if (fBackgroundView != NULL)
		AddChild(fBackgroundView);

	_ApplyBackgroundColor();
	_LoadBackgroundImage();
	_InitShelf();
}


SurrogateDesktopWindow::~SurrogateDesktopWindow()
{
	delete fBackgroundImage;
	delete fShelf;
}


void
SurrogateDesktopWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_RESTORE_BACKGROUND_IMAGE:
			// Multi-GPU: the Backgrounds preflet's own notification after
			// applying a change (color and/or image) -- same message,
			// same meaning Tracker's real BDeskWindow already reacts to,
			// just re-aimed at this surrogate's own signature instead of
			// kTrackerSignature.
			_ApplyBackgroundColor();
			_LoadBackgroundImage();
			break;

		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
SurrogateDesktopWindow::ScreenChanged(BRect screenFrame, color_space mode)
{
	// Multi-GPU: a resolution change via the Screen preflet left this
	// window anchored at its old size, since nothing here ever reacted
	// to B_SCREEN_CHANGED before -- Desktop::_ScreenChanged() already
	// sends it correctly scoped to windows on the screen that actually
	// changed (confirmed server-side), this app just never listened.
	// This window is meant to fill its own screen exactly, same as
	// Tracker's own desktop background window does on the primary.
	MoveTo(screenFrame.LeftTop());
	ResizeTo(screenFrame.Width(), screenFrame.Height());

	if (fBackgroundView != NULL)
		fBackgroundView->ResizeTo(screenFrame.Width(), screenFrame.Height());

	// Re-apply color and image for the new size/aspect -- the image
	// placement math (centered/scaled/tiled/at-offset) depends on the
	// view's own bounds, which just changed.
	_ApplyBackgroundColor();
	_LoadBackgroundImage();
}


int32
SurrogateDesktopWindow::_DisplayedWorkspace() const
{
	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return -1;

	BMessage request('gdws');
	request.AddInt32("screen", fScreenIndex);

	BMessage reply;
	int32 workspace = -1;
	if (appServer.SendMessage(&request, &reply) == B_OK)
		reply.FindInt32("workspace", &workspace);

	return workspace;
}


void
SurrogateDesktopWindow::_ApplyBackgroundColor()
{
	if (fBackgroundView == NULL)
		return;

	// Multi-GPU: BScreen::DesktopColor(workspace)/SetDesktopColor() is a
	// stock, already-persisted (Workspace::StoreConfiguration(), the
	// existing per-workspace settings file) per-WORKSPACE color store,
	// with no notion of "screen" at the wire protocol level at all (see
	// ServerApp.cpp's AS_GET/SET_DESKTOP_COLOR -- purely a workspace
	// index) -- reused as-is instead of inventing a parallel, separately-
	// persisted color store just for this surrogate. One color for the
	// whole screen: read via whichever of this screen's own workspaces
	// is currently displayed, same simplification the real Desktop's own
	// "all workspaces" option already makes.
	int32 workspace = _DisplayedWorkspace();
	rgb_color color = workspace >= 0
		? BScreen().DesktopColor((uint32)workspace) : BScreen().DesktopColor();

	fBackgroundView->SetViewColor(color);
	fBackgroundView->SetLowColor(color);
	fBackgroundView->Invalidate();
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


BString
SurrogateDesktopWindow::_SettingsPath(const char* baseName) const
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return BString();

	// Multi-GPU: keyed by this screen's own PCI BDF, not its raw discovery
	// index (which can legitimately change between boots) -- falls back
	// to the index only if this card doesn't expose a BDF (eg. vesa).
	// Shared by both the replicant shelf and the background-image node
	// (gpu_desktop_bg_<bdf>, the exact same file -- and exact same
	// attribute format -- the Backgrounds preflet's BackgroundsView
	// writes to for a GPU tab), each under its own baseName.
	BString bdf = _QueryBdf(fScreenIndex);

	BString fileName(baseName);
	if (bdf.Length() > 0)
		fileName << bdf;
	else
		fileName << fScreenIndex;

	path.Append(fileName.String());
	return BString(path.Path());
}


void
SurrogateDesktopWindow::_InitShelf()
{
	if (fBackgroundView == NULL)
		return;

	BString pathString = _SettingsPath("gpu_desktop_shelf_");
	if (pathString.Length() == 0)
		return;

	close(open(pathString.String(), O_RDONLY | O_CREAT, S_IRUSR | S_IWUSR
		| S_IRGRP | S_IROTH));

	entry_ref ref;
	if (get_ref_for_path(pathString.String(), &ref) == B_OK)
		fShelf = new(std::nothrow) BShelf(&ref, fBackgroundView);
}


void
SurrogateDesktopWindow::_LoadBackgroundImage()
{
	delete fBackgroundImage;
	fBackgroundImage = NULL;

	if (fBackgroundView == NULL)
		return;

	BString pathString = _SettingsPath("gpu_desktop_bg_");
	if (pathString.Length() == 0)
		return;

	// Multi-GPU: the preflet's BackgroundsView already created this file
	// (same _SettingsPath()-equivalent naming) before ever writing to it,
	// but a fresh GPU that's never had its background touched yet
	// wouldn't have it -- create it here too so a plain BNode(path) below
	// doesn't fail outright (an empty/attribute-less node just means
	// SurrogateBackgroundImage::Get() returns NULL, same as "no image").
	close(open(pathString.String(), O_RDONLY | O_CREAT, S_IRUSR | S_IWUSR
		| S_IRGRP | S_IROTH));

	BNode node(pathString.String());
	if (node.InitCheck() != B_OK)
		return;

	fBackgroundImage = SurrogateBackgroundImage::Get(&node);
	if (fBackgroundImage != NULL)
		fBackgroundImage->Show(fBackgroundView, _DisplayedWorkspace());
}
