/*
Open Tracker License

Terms and Conditions

Copyright (c) 1991-2000, Be Incorporated. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice applies to all licensees
and shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF TITLE, MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
BE INCORPORATED BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF, OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of Be Incorporated shall not be
used in advertising or otherwise to promote the sale, use or other dealings in
this Software without prior written authorization from Be Incorporated.

Tracker(TM), Be(R), BeOS(R), and BeIA(TM) are trademarks or registered
trademarks of Be Incorporated in the United States and other countries. Other
brand product names are registered trademarks or trademarks of their respective
holders.
All rights reserved.
*/


#include "WindowMenuItem.h"

#include <Bitmap.h>
#include <ControlLook.h>
#include <Debug.h>
#include <GraphicsDefs.h>
#include <NaturalCompare.h>

#include "BarApp.h"
#include "BarMenuBar.h"
#include "BarView.h"
#include "ExpandoMenuBar.h"
#include "ResourceSet.h"
#include "TeamMenu.h"
#include "WindowMenu.h"

#include "icons.h"


static float sHPad, sVPad, sLabelOffset = 0.0f;

// Number of pure colors from the 3-bit RGB cube usable as a tint (one of
// black/white is skipped depending on the theme, to keep label text legible)
static const int32 kBaseTintCount = 7;
// Extra variants from a 6-bit RGB cube (4 levels per channel), excluding the
// 8 pure corners already covered by the base tints
static const int32 kExtendedTintCount = 56;
static const int32 kTintPaletteSize = kBaseTintCount + kExtendedTintCount;
// How strongly a workspace tint is mixed into the default gray background
static const uint8 kWorkspaceTintAmount = 36;


static int32
HomeWorkspace(uint32 workspaces)
{
	if (workspaces == 0)
		return 0;

	int32 workspace = 0;
	while ((workspaces & 1) == 0) {
		workspaces >>= 1;
		workspace++;
	}
	return workspace;
}


static rgb_color
WorkspaceTintSeed(int32 paletteIndex, bool darkTheme)
{
	if (paletteIndex < kBaseTintCount) {
		// 3-bit RGB cube corners 0..7 (bit layout R<<2 | G<<1 | B), skipping
		// black (0) on a light theme or white (7) on a dark theme
		int32 skipped = darkTheme ? 7 : 0;
		int32 cubeValue = paletteIndex + (paletteIndex >= skipped ? 1 : 0);
		return make_color((cubeValue & 0x4) ? 255 : 0,
			(cubeValue & 0x2) ? 255 : 0, (cubeValue & 0x1) ? 255 : 0);
	}

	// Extended 6-bit palette: 4 levels per channel, skipping the 8 pure
	// corners (every channel at level 0 or 3) already used above
	int32 extendedIndex = paletteIndex - kBaseTintCount;
	int32 count = 0;
	for (int32 r = 0; r < 4; r++) {
		for (int32 g = 0; g < 4; g++) {
			for (int32 b = 0; b < 4; b++) {
				bool isPureCorner = (r == 0 || r == 3) && (g == 0 || g == 3)
					&& (b == 0 || b == 3);
				if (isPureCorner)
					continue;

				if (count == extendedIndex)
					return make_color(r * 85, g * 85, b * 85);
				count++;
			}
		}
	}

	return make_color(128, 128, 128);
}


static rgb_color
WorkspaceBackgroundColor(rgb_color base, int32 homeWorkspace)
{
	if (homeWorkspace <= 0)
		return base;

	int32 paletteIndex = (homeWorkspace - 1) % kTintPaletteSize;
	rgb_color seed = WorkspaceTintSeed(paletteIndex, base.IsDark());
	return mix_color(base, seed, kWorkspaceTintAmount);
}


//	#pragma mark - TWindowMenuItem


TWindowMenuItem::TWindowMenuItem(const char* name, int32 id, bool minimized,
	uint32 workspaces, bool dragging)
	:
	TTruncatableMenuItem(name, NULL),
	fBitmap(NULL),
	fID(id),
	fIsModified(false),
	fIsMinimized(minimized),
	fIsLocal((workspaces & (1 << current_workspace())) != 0),
	fHomeWorkspace(HomeWorkspace(workspaces)),
	fDragging(dragging),
	fExpanded(false),
	fRequireUpdate(false)
{
	_Init(name);
}


void
TWindowMenuItem::GetContentSize(float* width, float* height)
{
	if (width != NULL) {
		if (!fExpanded) {
			*width = sHPad + fLabelWidth + sHPad;
			if (fID >= 0)
				*width += fBitmap->Bounds().Width() + sLabelOffset;
		} else
			*width = Frame().Width()/* - sHPad*/;
	}

	// Note: when the item is in "expanded mode", ie embedded into
	// the Deskbar itself, then a truncated label is used in SetLabel()
	// The code here is ignorant of this fact, but it doesn't seem to
	// hurt anything.

	if (height != NULL) {
		*height = (fID >= 0) ? fBitmap->Bounds().Height() : 0.0f;
		float labelHeight = fLabelAscent + fLabelDescent;
		*height = (labelHeight > *height) ? labelHeight : *height;
		*height += sVPad * 2;
	}
}


void
TWindowMenuItem::Draw()
{
	if (!fExpanded) {
		BMenuItem::Draw();
		return;
	}

	rgb_color menuColor = tint_color(ui_color(B_MENU_BACKGROUND_COLOR), 1.07);
	menuColor = WorkspaceBackgroundColor(menuColor, fHomeWorkspace);
	BRect frame(Frame());
	BMenu* menu = Menu();

	menu->PushState();

	// if not selected or being tracked on, fill with gray
	TBarView* barview = (static_cast<TBarApp*>(be_app))->BarView();
	if ((!IsSelected() && !menu->IsRedrawAfterSticky())
		|| barview->Dragging() || !IsEnabled()) {

		rgb_color shadow = tint_color(menuColor, 1.09);
		menu->SetHighColor(shadow);
		frame.right = frame.left + sHPad / 2;
		menu->FillRect(frame);

		menu->SetHighColor(menuColor);
		frame.left = frame.right + 1;
		frame.right = Frame().right;
		menu->FillRect(frame);
	}

	if (IsEnabled() && IsSelected() && !menu->IsRedrawAfterSticky()) {
		// fill
		rgb_color backColor = tint_color(menuColor,
			B_HIGHLIGHT_BACKGROUND_TINT);
		menu->SetLowColor(backColor);
		menu->SetHighColor(backColor);
		menu->FillRect(frame);
	} else {
		menu->SetLowColor(menuColor);
		menu->SetHighColor(menuColor);
	}

	DrawContent();

	menu->PopState();
}


void
TWindowMenuItem::DrawContent()
{
	BMenu* menu = Menu();
	BPoint contentLocation = ContentLocation() + BPoint(sHPad, 0);

	if (fID >= 0) {
		menu->SetDrawingMode(B_OP_OVER);

		const float bitmapWidth = fBitmap->Bounds().Width(),
			bitmapHeight = fBitmap->Bounds().Height();
		float shiftedBy = 0.0f;
		if (bitmapWidth > bitmapHeight) {
			shiftedBy = (bitmapHeight + 1) / 2.0f;
			contentLocation.x -= shiftedBy;
		}

		float height;
		GetContentSize(NULL, &height);
		contentLocation.y += (height - bitmapHeight) / 2;

		menu->MovePenTo(contentLocation);
		menu->DrawBitmapAsync(fBitmap);

		contentLocation.x += shiftedBy;
		contentLocation.x += (bitmapWidth - shiftedBy) + sLabelOffset;
	}
	contentLocation.y = ContentLocation().y + sVPad + fLabelAscent;

	menu->SetDrawingMode(B_OP_COPY);
	menu->MovePenTo(contentLocation);

	if (IsSelected())
		menu->SetHighColor(ui_color(B_MENU_SELECTED_ITEM_TEXT_COLOR));
	else
		menu->SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));

	float labelWidth = menu->StringWidth(Label());
	BPoint penLocation = menu->PenLocation();
	float offset = penLocation.x - Frame().left;

	menu->DrawString(Label(labelWidth + offset));
}


status_t
TWindowMenuItem::Invoke(BMessage* /*message*/)
{
	if (!fDragging) {
		if (fID >= 0) {
			int32 action = (modifiers() & B_CONTROL_KEY) != 0
				? B_MINIMIZE_WINDOW : B_BRING_TO_FRONT;

			bool doZoom = false;
			BRect zoomRect(0.0f, 0.0f, 0.0f, 0.0f);
			BMenuItem* item;
			if (!fExpanded)
				item = Menu()->Superitem();
			else
				item = this;

			if (item->Menu()->Window() != NULL) {
				zoomRect = item->Menu()->ConvertToScreen(item->Frame());
				doZoom = (fIsMinimized && action == B_BRING_TO_FRONT)
					|| (!fIsMinimized && action == B_MINIMIZE_WINDOW);
			}

			do_window_action(fID, action, zoomRect, doZoom);
		}
	}
	return B_OK;
}


void
TWindowMenuItem::SetTo(const char* name, int32 id, bool minimized,
	uint32 workspaces, bool dragging)
{
	bool local = (workspaces & (1 << current_workspace())) != 0;
	int32 homeWorkspace = HomeWorkspace(workspaces);

	fIsModified = fIsLocal != local || fIsMinimized != minimized
		|| fHomeWorkspace != homeWorkspace;

	fID = id;
	fIsMinimized = minimized;
	fIsLocal = local;
	fHomeWorkspace = homeWorkspace;
	fDragging = dragging;
	fRequireUpdate = false;

	_Init(name);
}


/*static*/ int32
TWindowMenuItem::InsertIndexFor(BMenu* menu, int32 startIndex,
	TWindowMenuItem* newItem)
{
	for (int32 index = startIndex;; index++) {
		TWindowMenuItem* item
			= dynamic_cast<TWindowMenuItem*>(menu->ItemAt(index));
		if (item == NULL
			|| NaturalCompare(item->Label(), newItem->Label()) > 0) {
			return index;
		}
	}
}


//	#pragma mark - TWindowMenuItem private methods


void
TWindowMenuItem::_Init(const char* name)
{
	if (sHPad == 0.0f) {
		// Initialize the padding values.
		sHPad = be_control_look->ComposeSpacing(B_USE_ITEM_SPACING) - 1.0f;
		sVPad = ceilf(be_control_look->ComposeSpacing(B_USE_SMALL_SPACING) / 4.0f);
		sLabelOffset = ceilf((be_control_look->DefaultLabelSpacing() / 3.0f) * 4.0f);
	}

	TBarApp* app = static_cast<TBarApp*>(be_app);
	fBitmap = app->FetchWindowIcon(fIsLocal, fIsMinimized);

	// use menu font (parent font not available yet)
	menu_info info;
	get_menu_info(&info);
	BFont font;
	font.SetFamilyAndStyle(info.f_family, info.f_style);
	font.SetSize(info.font_size);
	fLabelWidth = ceilf(font.StringWidth(name));
	font_height fontHeight;
	font.GetHeight(&fontHeight);
	fLabelAscent = ceilf(fontHeight.ascent);
	fLabelDescent = ceilf(fontHeight.descent + fontHeight.leading);

	SetLabel(name);
}
