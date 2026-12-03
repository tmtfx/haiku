/*
 * Multi-GPU: a simpler per-secondary-GPU tab for the Backgrounds preflet --
 * see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app" (the
 * Backgrounds-preflet follow-up).
 *
 * Deliberately does not reuse BackgroundsView's own machinery (image
 * placement, folder targets, recent-folder menu, etc.) -- a secondary
 * GPU's surrogate Desktop (src/apps/gpudesktop) only supports a flat
 * color today, so this stays a single BColorControl, same scope as that
 * app's own "color only for now" note.
 *
 * Reuses the stock, already-persisted BScreen::DesktopColor()/
 * SetDesktopColor() per-workspace color store instead of inventing a
 * parallel one -- see SurrogateDesktopWindow.cpp's own comment on why
 * that call is purely workspace-indexed, with no "screen" concept at the
 * wire protocol level at all.
 */

#include "GPUBackgroundView.h"

#include <be_apps/Tracker/Background.h>

#include <Catalog.h>
#include <ColorControl.h>
#include <LayoutBuilder.h>
#include <Message.h>
#include <Messenger.h>
#include <Screen.h>
#include <String.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "GPUBackgroundView"


static const uint32 kMsgUpdateColor = 'gbuc';


GPUBackgroundView::GPUBackgroundView(const char* name, int32 screenIndex)
	:
	BView(name, B_WILL_DRAW),
	fScreenIndex(screenIndex),
	fPicker(NULL)
{
	fPicker = new BColorControl(BPoint(0, 0), B_CELLS_32x8, 8.0, "Picker",
		new BMessage(kMsgUpdateColor));
	fPicker->SetValue(_CurrentColor());

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fPicker)
		.AddGlue()
		.SetInsets(B_USE_WINDOW_SPACING);
}


void
GPUBackgroundView::AttachedToWindow()
{
	fPicker->SetTarget(this);
}


void
GPUBackgroundView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgUpdateColor:
			_Apply();
			break;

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
	BString signature("application/x-vnd.Haiku-GPUDesktop-gpu");
	signature << fScreenIndex;
	BMessenger surrogate(signature.String());
	if (surrogate.IsValid())
		surrogate.SendMessage(B_RESTORE_BACKGROUND_IMAGE);
}
