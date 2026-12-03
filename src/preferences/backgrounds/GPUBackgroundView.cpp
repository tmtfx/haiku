/*
 * Multi-GPU: a simpler per-secondary-GPU tab for the Backgrounds preflet --
 * see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app" (the
 * Backgrounds-preflet follow-up).
 *
 * Deliberately does not reuse BackgroundsView's own machinery (placement
 * modes, folder targets, recent-folder menu, etc.) -- a secondary GPU's
 * surrogate Desktop (src/apps/gpudesktop) only supports one scaled-to-
 * fill image, so this stays a color picker plus a single image chooser.
 *
 * Reuses the stock, already-persisted BScreen::DesktopColor()/
 * SetDesktopColor() per-workspace color store instead of inventing a
 * parallel one -- see SurrogateDesktopWindow.cpp's own comment on why
 * that call is purely workspace-indexed, with no "screen" concept at the
 * wire protocol level at all. The background IMAGE path has no such
 * stock store to reuse (Tracker persists it as a node attribute on the
 * real ~/Desktop folder, which doesn't exist for a secondary's abstract
 * surrogate), so that part is a custom message straight to the
 * surrogate's own signature -- it persists its own copy.
 */

#include "GPUBackgroundView.h"

#include "ImageFilePanel.h"

#include <be_apps/Tracker/Background.h>

#include <Button.h>
#include <Catalog.h>
#include <ColorControl.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <Message.h>
#include <Messenger.h>
#include <Path.h>
#include <Screen.h>
#include <String.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "GPUBackgroundView"


static const uint32 kMsgUpdateColor = 'gbuc';
static const uint32 kMsgChooseImage = 'gbci';
static const uint32 kMsgClearImage = 'gbcl';

// Multi-GPU: mirrors src/apps/gpudesktop/SurrogateDesktopWindow.h's own
// kSetBackgroundImage -- the two apps don't share a header, same as every
// other private message code already matched by literal across this
// project's app_server/preflet boundaries.
static const uint32 kSetBackgroundImage = 'sbgi';


GPUBackgroundView::GPUBackgroundView(const char* name, int32 screenIndex)
	:
	BView(name, B_WILL_DRAW),
	fScreenIndex(screenIndex),
	fPicker(NULL),
	fChooseImageButton(NULL),
	fClearImageButton(NULL),
	fImagePanel(NULL)
{
	fPicker = new BColorControl(BPoint(0, 0), B_CELLS_32x8, 8.0, "Picker",
		new BMessage(kMsgUpdateColor));
	fPicker->SetValue(_CurrentColor());

	fChooseImageButton = new BButton(B_TRANSLATE("Choose image" B_UTF8_ELLIPSIS),
		new BMessage(kMsgChooseImage));
	fClearImageButton = new BButton(B_TRANSLATE("Clear image"),
		new BMessage(kMsgClearImage));

	BPath path;
	entry_ref ref;
	if (find_directory(B_SYSTEM_DATA_DIRECTORY, &path) == B_OK) {
		path.Append("artwork");
		get_ref_for_path(path.Path(), &ref);
	}

	BMessenger messenger(this);
	fImagePanel = new ImageFilePanel(B_OPEN_PANEL, &messenger, &ref,
		B_FILE_NODE, false, NULL, new ImageFilter(true));
	fImagePanel->SetButtonLabel(B_DEFAULT_BUTTON, B_TRANSLATE("Select"));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fPicker)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(fChooseImageButton)
			.Add(fClearImageButton)
			.AddGlue()
			.End()
		.AddGlue()
		.SetInsets(B_USE_WINDOW_SPACING);
}


GPUBackgroundView::~GPUBackgroundView()
{
	delete fImagePanel;
}


void
GPUBackgroundView::AttachedToWindow()
{
	fPicker->SetTarget(this);
	fChooseImageButton->SetTarget(this);
	fClearImageButton->SetTarget(this);
}


void
GPUBackgroundView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgUpdateColor:
			_Apply();
			break;

		case kMsgChooseImage:
			fImagePanel->Show();
			break;

		case kMsgClearImage:
		{
			BMessage clear(kSetBackgroundImage);
			_SendToSurrogate(&clear);
			break;
		}

		case B_REFS_RECEIVED:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) == B_OK) {
				BMessage setImage(kSetBackgroundImage);
				setImage.AddRef("ref", &ref);
				_SendToSurrogate(&setImage);
			}
			break;
		}

		default:
			BView::MessageReceived(message);
			break;
	}
}


rgb_color
GPUBackgroundView::_CurrentColor() const
{
	BMessenger appServer("application/x-vnd.haiku-app_server");
	int32 workspace = -1;
	if (appServer.IsValid()) {
		BMessage request('gdws');
		request.AddInt32("screen", fScreenIndex);
		BMessage reply;
		if (appServer.SendMessage(&request, &reply) == B_OK)
			reply.FindInt32("workspace", &workspace);
	}

	return workspace >= 0 ? BScreen().DesktopColor((uint32)workspace)
		: BScreen().DesktopColor();
}


void
GPUBackgroundView::_SendToSurrogate(BMessage* message)
{
	// Multi-GPU: same per-GPU runtime signature SurrogateDesktopApp.cpp
	// constructs (kBaseSignature + "-gpu" + screenIndex).
	BString signature("application/x-vnd.Haiku-GPUDesktop-gpu");
	signature << fScreenIndex;
	BMessenger surrogate(signature.String());
	if (surrogate.IsValid())
		surrogate.SendMessage(message);
}


void
GPUBackgroundView::_Apply()
{
	rgb_color color = fPicker->ValueAsColor();

	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return;

	// Every workspace belonging to this screen gets the same color --
	// the surrogate Desktop is one window spanning the whole row, same
	// simplification the real Desktop's own "all workspaces" choice
	// already makes.
	BMessage request('wkfs');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	if (appServer.SendMessage(&request, &reply) != B_OK)
		return;

	uint32 workspaces = 0;
	reply.FindUInt32("workspaces", &workspaces);

	BScreen screen;
	for (int32 i = 0; i < 32; i++) {
		if ((workspaces & (1UL << i)) != 0)
			screen.SetDesktopColor(color, (uint32)i, true);
	}

	// Multi-GPU: tell this GPU's own surrogate to pick the new color up
	// live -- same notification (and the same meaning) Tracker's real
	// desktop already reacts to from BackgroundsView::_NotifyServer().
	BMessage restore(B_RESTORE_BACKGROUND_IMAGE);
	_SendToSurrogate(&restore);
}
