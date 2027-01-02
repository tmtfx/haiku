/*
 * Copyright 2026, Haiku.
 * Distributed under the terms of the MIT License.
 */


#include "GPUSettingsView.h"

#include <stdio.h>
#include <strings.h>

#include <Alert.h>
#include <Box.h>
#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <Directory.h>
#include <File.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Messenger.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <Slider.h>
#include <String.h>
#include <StringView.h>
#include <Window.h>

#include <edid.h>

#include "AlertWindow.h"
#include "Constants.h"
#include "MonitorView.h"
#include "RefreshWindow.h"
#include "ScreenSettings.h"

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "GPU Settings View"


// Same tables as ScreenWindow.cpp -- kept file-local there too, so
// duplicating rather than introducing a shared header for two small,
// stable, read-only tables.
static const struct {
	color_space	space;
	const char*	label;
} kColorSpaces[] = {
	{ B_CMAP8, B_TRANSLATE("8 bits/pixel, 256 colors") },
	{ B_RGB15, B_TRANSLATE("15 bits/pixel, 32768 colors") },
	{ B_RGB16, B_TRANSLATE("16 bits/pixel, 65536 colors") },
	{ B_RGB24, B_TRANSLATE("24 bits/pixel, 16 million colors") },
	{ B_RGB32, B_TRANSLATE("24 bits/pixel, 16 million colors") },
	{ B_RGB30, B_TRANSLATE("30 bits/pixel, 1 billion colors") }
};
static const int32 kColorSpaceCount = B_COUNT_OF(kColorSpaces);

static const int32 kRefreshRates[] = { 60, 70, 72, 75, 80, 85, 95, 100 };
static const int32 kRefreshRateCount = B_COUNT_OF(kRefreshRates);


static void
refresh_rate_to_string(float refresh, BString& string)
{
	snprintf(string.LockBuffer(32), 32, "%.*g", refresh >= 100.0 ? 4 : 3,
		refresh);
	string.UnlockBuffer();
	string << " " << B_TRANSLATE("Hz");
}


GPUSettingsView::GPUSettingsView(const char* name, BWindow* window,
	int32 screenIndex, ScreenSettings* settings)
	:
	BView(name, 0),
	fWindow(window),
	fScreenIndex(screenIndex),
	fSettings(settings),
	fScreenMode(window, screenIndex),
	fUndoScreenMode(window, screenIndex),
	fUserSelectedColorSpace(NULL),
	fHasSetCursorBitmap(false),
	fHas2DAcceleration(false),
	fHasCursorAnimationCapability(false),
	fOtherRefresh(NULL),
	fDumpFilePanel(NULL),
	fLoadFilePanel(NULL)
{
	screen_id id;
	id.id = fScreenIndex;
	BScreen screen(id);

	BMessenger msgr("application/x-vnd.haiku-app_server");
	{
		BMessage request('gbdf');
		request.AddInt32("screen", fScreenIndex);
		BMessage reply;
		if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
			reply.FindString("bdf", &fBdf);
	}

	if (!fBdf.IsEmpty())
		fScreenKey = fBdf;
	else
		fScreenKey.SetToFormat("idx%" B_PRId32, fScreenIndex);

	accelerant_device_info info;
	BString deviceLabel;
	if (fScreenMode.GetDeviceInfo(info) == B_OK
			&& (info.name[0] != '\0' || info.chipset[0] != '\0')) {
		// info.name alone is often just a generic driver name, the real
		// card identification is in info.chipset.
		if (info.name[0] != '\0' && info.chipset[0] != '\0')
			deviceLabel.SetToFormat("%s (%s)", info.name, info.chipset);
		else
			deviceLabel = info.name[0] != '\0' ? info.name : info.chipset;
	} else
		deviceLabel.SetToFormat(B_TRANSLATE("GPU %" B_PRId32), fScreenIndex);
	fDeviceInfo = new BStringView("device info", deviceLabel);
	fDeviceInfo->SetAlignment(B_ALIGN_CENTER);

	float scaling = std::max(1.0f, be_plain_font->Size() / 12.0f);
	fMonitorView = new MonitorView(BRect(0.0, 0.0, 80.0 * scaling,
			80.0 * scaling), "monitor", screen.Frame().IntegerWidth() + 1,
		screen.Frame().IntegerHeight() + 1, fScreenIndex);

	fDumpEDIDButton = new BButton("dumpEDID", B_TRANSLATE("Dump EDID"),
		new BMessage(BUTTON_DUMP_EDID_MSG));
	fLoadEDIDButton = new BButton("loadEDID", B_TRANSLATE("Load EDID"),
		new BMessage(BUTTON_LOAD_EDID_MSG));
	fUnsetEDIDButton = new BButton("unsetEDID", B_TRANSLATE("Unset EDID"),
		new BMessage(BUTTON_UNSET_EDID_MSG));

	bool supportsGetEDID = false, supportsSetEDID = false;
	{
		BMessage request('gedc');
		request.AddInt32("screen", fScreenIndex);
		BMessage reply;
		if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
			reply.FindBool("supports_get_edid", &supportsGetEDID);

		BMessage request2('sedc');
		request2.AddInt32("screen", fScreenIndex);
		BMessage reply2;
		if (msgr.IsValid()
			&& msgr.SendMessage(&request2, &reply2, 200000) == B_OK) {
			reply2.FindBool("supports_set_edid", &supportsSetEDID);
		}
	}
	fDumpEDIDButton->SetEnabled(supportsGetEDID);
	fLoadEDIDButton->SetEnabled(supportsSetEDID);

	fBrightnessSlider = new BSlider("brightness", B_TRANSLATE("Brightness:"),
		new BMessage(SLIDER_BRIGHTNESS_MSG), 0, 255, B_HORIZONTAL);
	float brightness;
	if (screen.GetBrightness(&brightness) == B_OK)
		fBrightnessSlider->SetValue(brightness * 255);
	else
		fBrightnessSlider->Hide();

	_BuildSupportedColorSpaces();

	int32 workspace = _DisplayedWorkspace();
	if (fScreenMode.Get(fActive, workspace >= 0 ? workspace : ~0) != B_OK)
		fScreenMode.Get(fActive);
	fSelected = fActive;

	_BuildResolutionMenu();

	fColorsMenu = new BPopUpMenu("colors", true, false);
	for (int32 i = 0; i < kColorSpaceCount; i++) {
		if ((fSupportedColorSpaces & (1 << i)) == 0)
			continue;

		BMessage* message = new BMessage(POP_COLORS_MSG);
		message->AddInt32("space", kColorSpaces[i].space);

		BMenuItem* item = new BMenuItem(kColorSpaces[i].label, message);
		if (kColorSpaces[i].space == fSelected.space)
			fUserSelectedColorSpace = item;

		fColorsMenu->AddItem(item);
	}
	fColorsField = new BMenuField("ColorsMenu", B_TRANSLATE("Colors:"),
		fColorsMenu);
	fColorsField->SetAlignment(B_ALIGN_RIGHT);

	fRefreshMenu = new BPopUpMenu("refresh rate", true, true);
	float refreshMin, refreshMax;
	if (fScreenMode.GetRefreshLimits(fActive, refreshMin, refreshMax) != B_OK) {
		refreshMin = kRefreshRates[0];
		refreshMax = kRefreshRates[kRefreshRateCount - 1];
	}
	if (refreshMin == refreshMax) {
		BString rname;
		refresh_rate_to_string(refreshMin, rname);
		BMessage* message = new BMessage(POP_REFRESH_MSG);
		message->AddFloat("refresh", refreshMin);
		BMenuItem* item = new BMenuItem(rname.String(), message);
		fRefreshMenu->AddItem(item);
		item->SetEnabled(false);
	} else {
		monitor_info monInfo;
		if (fScreenMode.GetMonitorInfo(monInfo) == B_OK) {
			refreshMin = max_c(monInfo.min_vertical_frequency, refreshMin);
			refreshMax = min_c(monInfo.max_vertical_frequency, refreshMax);
		}
		for (int32 i = 0; i < kRefreshRateCount; i++) {
			if (kRefreshRates[i] < refreshMin || kRefreshRates[i] > refreshMax)
				continue;
			BString rname;
			rname << kRefreshRates[i] << " " << B_TRANSLATE("Hz");
			BMessage* message = new BMessage(POP_REFRESH_MSG);
			message->AddFloat("refresh", kRefreshRates[i]);
			fRefreshMenu->AddItem(new BMenuItem(rname.String(), message));
		}
		fOtherRefresh = new BMenuItem(B_TRANSLATE("Other" B_UTF8_ELLIPSIS),
			new BMessage(POP_OTHER_REFRESH_MSG));
		fRefreshMenu->AddItem(fOtherRefresh);
	}
	fRefreshField = new BMenuField("RefreshMenu", B_TRANSLATE("Refresh rate:"),
		fRefreshMenu);
	fRefreshField->SetAlignment(B_ALIGN_RIGHT);

	{
		BMessage request('hsbm');
		request.AddInt32("screen", fScreenIndex);
		BMessage reply;
		if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
			reply.FindBool("has_set_cursor_bitmap", &fHasSetCursorBitmap);

		BMessage request2('h2da');
		request2.AddInt32("screen", fScreenIndex);
		BMessage reply2;
		if (msgr.IsValid()
			&& msgr.SendMessage(&request2, &reply2, 200000) == B_OK) {
			reply2.FindBool("has_2d_acceleration", &fHas2DAcceleration);
		}

		BMessage requestAni('hcai');
		requestAni.AddInt32("screen", fScreenIndex);
		BMessage replyAni;
		if (msgr.IsValid()
			&& msgr.SendMessage(&requestAni, &replyAni, 200000) == B_OK) {
			replyAni.FindBool("has_cursor_animation", &fHasCursorAnimationCapability);
		}
	}

	fHardwareCursorCheckbox = new BCheckBox("hardware_cursor",
		B_TRANSLATE("Enable hardware cursor bitmap"),
		new BMessage(TOGGLE_HARDWARE_CURSOR_MSG));
	fHardwareCursorCheckbox->SetValue(fHasSetCursorBitmap
			&& fSettings->HardwareCursorEnabled(fScreenKey)
		? B_CONTROL_ON : B_CONTROL_OFF);

	bool canEnableCursorAnimation = fHasSetCursorBitmap
		&& fHasCursorAnimationCapability
		&& fHardwareCursorCheckbox->Value() == B_CONTROL_ON;
	fCursorAnimationCheckbox = new BCheckBox("cursor_animation",
		B_TRANSLATE("Enable hardware cursor animation"),
		new BMessage(TOGGLE_CURSOR_ANIMATION_MSG));
	fCursorAnimationCheckbox->SetEnabled(canEnableCursorAnimation);
	fCursorAnimationCheckbox->SetValue(canEnableCursorAnimation
			&& fSettings->CursorAnimationEnabled(fScreenKey)
		? B_CONTROL_ON : B_CONTROL_OFF);

	fCursorAnimationSpeedSlider = new BSlider("cursor_ani_speed",
		B_TRANSLATE("Cursor animation speed (%):"),
		new BMessage(SLIDER_CURSOR_ANIMATION_SPEED_MSG), 25, 400, B_HORIZONTAL);
	fCursorAnimationSpeedSlider->SetValue(
		fSettings->CursorAnimationSpeedPercent(fScreenKey));
	fCursorAnimationSpeedSlider->SetEnabled(canEnableCursorAnimation
		&& fCursorAnimationCheckbox->Value() == B_CONTROL_ON);

	fCursorAnimationIdleSlider = new BSlider("cursor_ani_idle",
		B_TRANSLATE("Cursor animation idle delay (ms):"),
		new BMessage(SLIDER_CURSOR_ANIMATION_IDLE_MSG), 0, 15000, B_HORIZONTAL);
	fCursorAnimationIdleSlider->SetValue(
		fSettings->CursorAnimationIdleDelayMs(fScreenKey));
	fCursorAnimationIdleSlider->SetEnabled(canEnableCursorAnimation
		&& fCursorAnimationCheckbox->Value() == B_CONTROL_ON);

	f2DAccelerationCheckbox = new BCheckBox("2d_acceleration",
		B_TRANSLATE("Enable 2D hardware acceleration"),
		new BMessage(TOGGLE_2D_ACCELERATION_MSG));
	f2DAccelerationCheckbox->SetValue(fHas2DAcceleration
			&& fSettings->Acceleration2DEnabled(fScreenKey)
		? B_CONTROL_ON : B_CONTROL_OFF);

	f2DDebugCheckbox = new BCheckBox("2d_debug",
		B_TRANSLATE("Enable 2D debug indicator"),
		new BMessage(TOGGLE_2D_DEBUG_MSG));
	f2DDebugCheckbox->SetValue(fHas2DAcceleration
			&& f2DAccelerationCheckbox->Value() == B_CONTROL_ON
			&& fSettings->Visual2DDebugEnabled(fScreenKey)
		? B_CONTROL_ON : B_CONTROL_OFF);

	fApplyButton = new BButton("ApplyButton", B_TRANSLATE("Apply"),
		new BMessage(BUTTON_APPLY_MSG));
	fApplyButton->SetEnabled(false);

	// Same "first = All workspaces" BBox-label idiom as the primary's own
	// controlsBox (ScreenWindow.cpp) -- a resolution change here can apply
	// to just this screen's own currently-displayed workspace, or to every
	// workspace in this GPU's row (never another GPU's, see _Apply()).
	BPopUpMenu* workspacePopUpMenu = new BPopUpMenu(
		B_TRANSLATE("Current workspace"), true, true);
	fAllWorkspacesItem = new BMenuItem(B_TRANSLATE("All workspaces"),
		new BMessage(WORKSPACE_CHECK_MSG));
	workspacePopUpMenu->AddItem(fAllWorkspacesItem);
	workspacePopUpMenu->AddItem(new BMenuItem(
		B_TRANSLATE("Current workspace"), new BMessage(WORKSPACE_CHECK_MSG)));
	fAllWorkspacesItem->SetMarked(true);

	BMenuField* workspaceMenuField = new BMenuField("WorkspaceMenu", NULL,
		workspacePopUpMenu);
	workspaceMenuField->ResizeToPreferred();

	fScreenBox = new BBox("screen box");
	BGroupView* screenGroup = new BGroupView(B_VERTICAL, B_USE_SMALL_SPACING);
	fScreenBox->AddChild(screenGroup);
	screenGroup->GroupLayout()->SetInsets(B_USE_DEFAULT_SPACING,
		B_USE_DEFAULT_SPACING, B_USE_DEFAULT_SPACING, B_USE_DEFAULT_SPACING);
	screenGroup->AddChild(fDeviceInfo);
	screenGroup->AddChild(fMonitorView);
	screenGroup->AddChild(BLayoutBuilder::Group<>(B_HORIZONTAL,
			B_USE_SMALL_SPACING)
		.Add(fDumpEDIDButton)
		.Add(fLoadEDIDButton)
		.Add(fUnsetEDIDButton)
		.View());
	screenGroup->AddChild(fBrightnessSlider);

	fControlsBox = new BBox("controls box");
	fControlsBox->SetLabel(workspaceMenuField);
	BGroupView* outerControlsView = new BGroupView(B_VERTICAL);
	outerControlsView->GroupLayout()->SetInsets(B_USE_DEFAULT_SPACING,
		B_USE_DEFAULT_SPACING, B_USE_DEFAULT_SPACING, B_USE_DEFAULT_SPACING);
	fControlsBox->AddChild(outerControlsView);

	BLayoutBuilder::Group<>(outerControlsView)
		.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
			.Add(fResolutionField->CreateLabelLayoutItem(), 0, 0)
			.Add(fResolutionField->CreateMenuBarLayoutItem(), 1, 0)
			.Add(fColorsField->CreateLabelLayoutItem(), 0, 1)
			.Add(fColorsField->CreateMenuBarLayoutItem(), 1, 1)
			.Add(fRefreshField->CreateLabelLayoutItem(), 0, 2)
			.Add(fRefreshField->CreateMenuBarLayoutItem(), 1, 2)
			.End()
		.Add(fHardwareCursorCheckbox)
		.Add(fCursorAnimationCheckbox)
		.Add(fCursorAnimationSpeedSlider)
		.Add(fCursorAnimationIdleSlider)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(f2DAccelerationCheckbox)
			.Add(f2DDebugCheckbox)
			.AddGlue()
			.End()
		.AddGlue()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fApplyButton)
			.End();

	// Same two-column layout (fScreenBox + fControlsBox) as the primary's
	// own tab (ScreenWindow.cpp's screenPage), including the strut that
	// aligns the two boxes' top edges despite their differently-sized
	// labels (a plain BStringView label here, a BMenuField label there).
	BLayoutBuilder::Group<>(this, B_HORIZONTAL, B_USE_DEFAULT_SPACING)
		.AddGroup(B_VERTICAL, 0, 1)
			.AddStrut(floorf(fControlsBox->TopBorderOffset()
				- fScreenBox->TopBorderOffset()))
			.Add(fScreenBox)
			.AddGlue()
			.End()
		.AddGroup(B_VERTICAL, 0, 1)
			.Add(fControlsBox, 2)
			.End()
		.SetInsets(B_USE_WINDOW_SPACING);

	_UpdateControls();
	_RefreshEdidGatedControls();
}


/*!	Which workspace this screen is actually showing right now -- see
	AppServer.cpp's 'gdws' handler. Resolution get/set must target this,
	not the caller's globally-focused current_workspace(): the user may
	well be adjusting a secondary GPU's settings while physically
	sitting on a different screen's own workspace, and ScreenMode's
	default (current_workspace()) would silently read/write the wrong
	workspace's per-screen configuration record.
*/
int32
GPUSettingsView::_DisplayedWorkspace() const
{
	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('gdws');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	int32 workspace = -1;
	if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
		reply.FindInt32("workspace", &workspace);
	return workspace;
}


/*!	Every workspace index belonging to this screen's own row, as a bitmask
	-- see AppServer.cpp's 'wkfs' handler (Desktop::WorkspacesForScreen()).
	"All workspaces" below loops over exactly this set, never another
	GPU's workspaces.
*/
uint32
GPUSettingsView::_WorkspacesForThisScreen() const
{
	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('wkfs');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	uint32 workspaces = 0;
	if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
		reply.FindUInt32("workspaces", &workspaces);
	return workspaces;
}


void
GPUSettingsView::_BuildSupportedColorSpaces()
{
	fSupportedColorSpaces = 0;

	for (int32 i = 0; i < kColorSpaceCount; i++) {
		for (int32 j = 0; j < fScreenMode.CountModes(); j++) {
			if (fScreenMode.ModeAt(j).space == kColorSpaces[i].space) {
				fSupportedColorSpaces |= 1 << i;
				break;
			}
		}
	}
}


/*!	Whether this screen effectively has a usable EDID right now (driver
	reports one AND the user hasn't forced it off via "Unset EDID") --
	see AppServer.cpp's 'hedi' handler.
*/
bool
GPUSettingsView::_QueryHasEDID() const
{
	bool hasEDID = false;
	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('hedi');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	if (msgr.IsValid() && msgr.SendMessage(&request, &reply, 200000) == B_OK)
		reply.FindBool("has_edid", &hasEDID);
	return hasEDID;
}


/*!	Without an EDID, the driver has no idea what modes/cursor/2D behavior
	are actually safe for whatever (if anything) is connected, so every
	control that depends on that is disabled until one is assigned (via
	"Load EDID" here, or a driver .settings override). Capability
	(fHasSetCursorBitmap etc.) and EDID-presence are independent gates,
	both must hold.
*/
void
GPUSettingsView::_RefreshEdidGatedControls()
{
	bool hasEDID = _QueryHasEDID();

	fResolutionField->SetEnabled(hasEDID);
	fColorsField->SetEnabled(hasEDID);
	fRefreshField->SetEnabled(hasEDID);
	fBrightnessSlider->SetEnabled(hasEDID);

	fHardwareCursorCheckbox->SetEnabled(hasEDID && fHasSetCursorBitmap);
	if (!hasEDID) {
		fCursorAnimationCheckbox->SetEnabled(false);
		fCursorAnimationSpeedSlider->SetEnabled(false);
		fCursorAnimationIdleSlider->SetEnabled(false);
	}
	f2DAccelerationCheckbox->SetEnabled(hasEDID && fHas2DAcceleration);
	if (!hasEDID) {
		f2DDebugCheckbox->SetEnabled(false);
	} else {
		f2DDebugCheckbox->SetEnabled(fHas2DAcceleration
			&& f2DAccelerationCheckbox->Value() == B_CONTROL_ON);
	}

	fUnsetEDIDButton->SetEnabled(hasEDID);

	_UpdateMonitor();
}


/*!	Sets fScreenBox's label to the monitor name decoded from EDID (vendor
	+ name + diagonal size), same as ScreenWindow::_UpdateMonitor() does
	for the primary tab's fScreenBox -- without this, a monitor's actual
	name never appears here even after a successful EDID load. Falls back
	to a generic label when there's no EDID (or no monitor section in it)
	to decode yet.
*/
void
GPUSettingsView::_UpdateMonitor()
{
	monitor_info info;
	float diagonalInches;
	if (fScreenMode.GetMonitorInfo(info, &diagonalInches) == B_OK) {
		char text[512];
		snprintf(text, sizeof(text), "%s%s%s %g\"", info.vendor,
			info.name[0] ? " " : "", info.name, diagonalInches);
		fScreenBox->SetLabel(text);
	} else {
		fScreenBox->SetLabel(B_TRANSLATE("Display info"));
	}
}


/*!	Multi-GPU: persisted server-side (Desktop::SetGpuEdidUnset(), via the
	'seun' message) instead of this preflet keeping its own, separate
	copy -- app_server is the single source of truth for which screens
	are eligible for a workspace row.
*/
void
GPUSettingsView::_SetEdidUnset(bool unset)
{
	if (fBdf.IsEmpty())
		return;

	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('seun');
	request.AddString("bdf", fBdf);
	request.AddBool("unset", unset);
	msgr.SendMessage(&request);
}


GPUSettingsView::~GPUSettingsView()
{
	delete fDumpFilePanel;
	delete fLoadFilePanel;
}


void
GPUSettingsView::_BuildResolutionMenu()
{
	fResolutionMenu = new BPopUpMenu("resolution", true, true);
	_PopulateResolutionMenu();

	fResolutionField = new BMenuField("ResolutionMenu",
		B_TRANSLATE("Resolution:"), fResolutionMenu);
	fResolutionField->SetAlignment(B_ALIGN_RIGHT);
}


void
GPUSettingsView::_PopulateResolutionMenu()
{
	int32 fullModeCount = fScreenMode.CountModes();
	uint16 previousWidth = 0, previousHeight = 0;
	uint16 maxWidth = 0, maxHeight = 0;

	BMenuItem* selected = NULL;
	for (int32 i = 0; i < fullModeCount; i++) {
		screen_mode mode = fScreenMode.ModeAt(i);
		if (mode.width == previousWidth && mode.height == previousHeight)
			continue;
		previousWidth = mode.width;
		previousHeight = mode.height;
		if (maxWidth < mode.width)
			maxWidth = mode.width;
		if (maxHeight < mode.height)
			maxHeight = mode.height;

		BMessage* message = new BMessage(POP_RESOLUTION_MSG);
		message->AddInt32("width", mode.width);
		message->AddInt32("height", mode.height);

		BString name;
		name.SetToFormat(B_TRANSLATE_COMMENT("%" B_PRId32" × %" B_PRId32,
			"The '×' is the Unicode multiplication sign U+00D7"),
			mode.width, mode.height);

		BMenuItem* item = new BMenuItem(name.String(), message);
		fResolutionMenu->AddItem(item);
		if (mode.width == fSelected.width && mode.height == fSelected.height)
			selected = item;
	}

	if (selected != NULL)
		selected->SetMarked(true);

	// Without this, fMonitorView keeps its construction-time default
	// (1920x1200) as the bounds its monitor silhouette scales against --
	// unlike ScreenWindow's own tab, which sets this from its own mode
	// scan, this view never did, so the secondary's monitor preview
	// never looked right relative to its actual supported resolutions.
	if (maxWidth > 0 && maxHeight > 0)
		fMonitorView->SetMaxResolution(maxWidth, maxHeight);

	// Likewise, fMonitorView's actual drawn width/height was only ever
	// set once, at construction, from whatever BScreen::Frame() reported
	// at that moment -- never refreshed afterward. Keeping it in sync
	// with the real current mode here is what makes the monitor
	// silhouette actually show up properly, instead of as a degenerate
	// sliver.
	if (fActive.width > 0 && fActive.height > 0)
		fMonitorView->SetResolution(fActive.width, fActive.height);
}


void
GPUSettingsView::_RefreshResolutionMenu()
{
	while (fResolutionMenu->CountItems() > 0)
		delete fResolutionMenu->RemoveItem((int32)0);

	fScreenMode.UpdateModeList();
	_BuildSupportedColorSpaces();
	_PopulateResolutionMenu();

	for (int32 i = 0; i < fResolutionMenu->CountItems(); i++)
		fResolutionMenu->ItemAt(i)->SetTarget(this);
}


/*!	Enable/disable color space options according to the selected
	resolution -- mirrors ScreenWindow::_CheckColorMenu() exactly (same
	kColorSpaces table, same "pick the next best enabled one if the
	current selection becomes invalid" logic).
*/
void
GPUSettingsView::_CheckColorMenu()
{
	bool supportsAnything = false;
	int32 index = 0;

	for (int32 i = 0; i < kColorSpaceCount; i++) {
		if ((fSupportedColorSpaces & (1 << i)) == 0)
			continue;

		bool supported = false;
		for (int32 j = 0; j < fScreenMode.CountModes(); j++) {
			screen_mode mode = fScreenMode.ModeAt(j);
			if (fSelected.width == mode.width && fSelected.height == mode.height
				&& kColorSpaces[i].space == mode.space) {
				supportsAnything = true;
				supported = true;
				break;
			}
		}

		BMenuItem* item = fColorsMenu->ItemAt(index++);
		if (item != NULL)
			item->SetEnabled(supported);
	}

	fColorsField->SetEnabled(supportsAnything && _QueryHasEDID());

	if (!supportsAnything)
		return;

	BMenuItem* item = fColorsMenu->FindMarked();
	bool changed = false;

	if (item != fUserSelectedColorSpace) {
		if (fUserSelectedColorSpace != NULL
			&& fUserSelectedColorSpace->IsEnabled()) {
			fUserSelectedColorSpace->SetMarked(true);
			item = fUserSelectedColorSpace;
			changed = true;
		}
	}
	if (item != NULL && !item->IsEnabled()) {
		int32 itemIndex = fColorsMenu->IndexOf(item);
		bool found = false;
		for (int32 i = itemIndex + 1; i < fColorsMenu->CountItems(); i++) {
			item = fColorsMenu->ItemAt(i);
			if (item->IsEnabled()) {
				found = true;
				break;
			}
		}
		if (!found) {
			for (int32 i = itemIndex - 1; i >= 0; i--) {
				item = fColorsMenu->ItemAt(i);
				if (item->IsEnabled())
					break;
			}
		}
		item->SetMarked(true);
		changed = true;
	}

	if (changed) {
		BMessage* message = item->Message();
		int32 space;
		if (message->FindInt32("space", &space) == B_OK) {
			fSelected.space = (color_space)space;
			_UpdateColorLabel();
		}
	}
}


void
GPUSettingsView::_CheckRefreshMenu()
{
	float min, max;
	if (fScreenMode.GetRefreshLimits(fSelected, min, max) != B_OK || min == max)
		return;

	for (int32 i = fRefreshMenu->CountItems(); i-- > 0;) {
		BMenuItem* item = fRefreshMenu->ItemAt(i);
		BMessage* message = item->Message();
		float refresh;
		if (message != NULL && message->FindFloat("refresh", &refresh) == B_OK)
			item->SetEnabled(refresh >= min && refresh <= max);
	}
}


void
GPUSettingsView::_UpdateRefreshControl()
{
	if (isnan(fSelected.refresh)) {
		fRefreshMenu->SetEnabled(false);
		if (fOtherRefresh != NULL) {
			fOtherRefresh->SetLabel(B_TRANSLATE("Unknown"));
			fOtherRefresh->SetMarked(true);
		}
		return;
	}
	fRefreshMenu->SetEnabled(true);

	for (int32 i = 0; i < fRefreshMenu->CountItems(); i++) {
		BMenuItem* item = fRefreshMenu->ItemAt(i);
		if (item->Message()->FindFloat("refresh") == fSelected.refresh) {
			item->SetMarked(true);
			if (fOtherRefresh != NULL)
				fOtherRefresh->SetLabel(B_TRANSLATE("Other" B_UTF8_ELLIPSIS));
			return;
		}
	}

	if (fOtherRefresh != NULL) {
		fOtherRefresh->Message()->ReplaceFloat("refresh", fSelected.refresh);
		fOtherRefresh->SetMarked(true);

		BString string;
		refresh_rate_to_string(fSelected.refresh, string);
		fRefreshMenu->Superitem()->SetLabel(string.String());

		string.Append(B_TRANSLATE("/other" B_UTF8_ELLIPSIS));
		fOtherRefresh->SetLabel(string.String());
	}
}


void
GPUSettingsView::_UpdateColorLabel()
{
	BString string;
	string << fSelected.BitsPerPixel() << " " << B_TRANSLATE("bits/pixel");
	fColorsMenu->Superitem()->SetLabel(string.String());
}


void
GPUSettingsView::_UpdateControls()
{
	_CheckColorMenu();
	_CheckRefreshMenu();
	_UpdateColorLabel();
	_UpdateRefreshControl();
	_CheckApplyEnabled();
}


void
GPUSettingsView::_CheckApplyEnabled()
{
	bool applyEnabled = fSelected != fActive;

	// Same "All workspaces" re-check as the primary's own tab
	// (ScreenWindow.cpp's _CheckApplyEnabled()) -- even with nothing
	// staged for the displayed workspace, some other workspace in this
	// screen's own row may still be on a different mode.
	if (!applyEnabled && fAllWorkspacesItem->IsMarked()) {
		uint32 workspaces = _WorkspacesForThisScreen();
		for (int32 i = 0; workspaces != 0; i++, workspaces >>= 1) {
			if ((workspaces & 1) == 0)
				continue;

			screen_mode mode;
			if (fScreenMode.Get(mode, i) == B_OK && mode != fSelected) {
				applyEnabled = true;
				break;
			}
		}
	}

	fApplyButton->SetEnabled(applyEnabled);
}


void
GPUSettingsView::_Apply()
{
	fUndoScreenMode.UpdateOriginalModes();

	int32 workspace = _DisplayedWorkspace();
	int32 effectiveWorkspace = workspace >= 0 ? workspace : ~0;

	status_t status = fScreenMode.Set(fSelected, effectiveWorkspace);
	if (status == B_OK) {
		fActive = fSelected;
		fMonitorView->SetResolution(fActive.width, fActive.height);

		if (fAllWorkspacesItem->IsMarked()) {
			// Multi-GPU: loop over this screen's OWN row only ('wkfs',
			// never a raw 0..count_workspaces() scan) -- applying a
			// secondary's resolution to a workspace that actually
			// belongs to another GPU would be wrong, unlike the
			// primary's own tab, which has always owned every workspace
			// in single-GPU Haiku and still scans all of them today.
			int32 appliedWorkspace = effectiveWorkspace == ~0
				? current_workspace() : effectiveWorkspace;
			uint32 workspaces = _WorkspacesForThisScreen();
			for (int32 i = 0; workspaces != 0; i++, workspaces >>= 1) {
				if ((workspaces & 1) != 0 && i != appliedWorkspace)
					fScreenMode.Set(fSelected, i);
			}
		}

		_CheckApplyEnabled();

		// Same confirm-or-revert countdown as the primary's own tab --
		// if nothing is clicked (and nothing crashed/hung), this reverts
		// to the previous mode on its own after 12 seconds.
		BAlert* window = new AlertWindow(BMessenger(this));
		window->Go(NULL);
	} else {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"), strerror(status),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
	}
}


void
GPUSettingsView::AttachedToWindow()
{
	fDumpEDIDButton->SetTarget(this);
	fLoadEDIDButton->SetTarget(this);
	fUnsetEDIDButton->SetTarget(this);
	fBrightnessSlider->SetTarget(this);
	fHardwareCursorCheckbox->SetTarget(this);
	fCursorAnimationCheckbox->SetTarget(this);
	fCursorAnimationSpeedSlider->SetTarget(this);
	fCursorAnimationIdleSlider->SetTarget(this);
	f2DAccelerationCheckbox->SetTarget(this);
	f2DDebugCheckbox->SetTarget(this);
	fApplyButton->SetTarget(this);

	// A BMenuItem with no explicit target defaults to this tab's own
	// BWindow (the single ScreenWindow shared by every GPU's tab), not
	// this specific GPUSettingsView -- unlike the primary's own
	// workspace menu, which lives directly in that BWindow and so never
	// needs this.
	BMenu* workspaceMenu = fAllWorkspacesItem->Menu();
	for (int32 i = 0; i < workspaceMenu->CountItems(); i++)
		workspaceMenu->ItemAt(i)->SetTarget(this);

	for (int32 i = 0; i < fResolutionMenu->CountItems(); i++)
		fResolutionMenu->ItemAt(i)->SetTarget(this);
	for (int32 i = 0; i < fColorsMenu->CountItems(); i++)
		fColorsMenu->ItemAt(i)->SetTarget(this);
	for (int32 i = 0; i < fRefreshMenu->CountItems(); i++)
		fRefreshMenu->ItemAt(i)->SetTarget(this);
}


void
GPUSettingsView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case WORKSPACE_CHECK_MSG:
			_CheckApplyEnabled();
			break;

		case POP_RESOLUTION_MSG:
		{
			message->FindInt32("width", &fSelected.width);
			message->FindInt32("height", &fSelected.height);
			_UpdateControls();
			break;
		}

		case POP_COLORS_MSG:
		{
			int32 space;
			if (message->FindInt32("space", &space) != B_OK)
				break;

			int32 index;
			if (message->FindInt32("index", &index) == B_OK
				&& fColorsMenu->ItemAt(index) != NULL)
				fUserSelectedColorSpace = fColorsMenu->ItemAt(index);

			fSelected.space = (color_space)space;
			_UpdateColorLabel();
			_CheckApplyEnabled();
			break;
		}

		case POP_REFRESH_MSG:
		{
			message->FindFloat("refresh", &fSelected.refresh);
			if (fOtherRefresh != NULL)
				fOtherRefresh->SetLabel(B_TRANSLATE("Other" B_UTF8_ELLIPSIS));
			_CheckApplyEnabled();
			break;
		}

		case POP_OTHER_REFRESH_MSG:
		{
			_UpdateRefreshControl();

			float min = 0, max = 999;
			fScreenMode.GetRefreshLimits(fSelected, min, max);
			if (min < gMinRefresh)
				min = gMinRefresh;
			if (max > gMaxRefresh)
				max = gMaxRefresh;

			monitor_info monInfo;
			if (fScreenMode.GetMonitorInfo(monInfo) == B_OK) {
				min = max_c(monInfo.min_vertical_frequency, min);
				max = min_c(monInfo.max_vertical_frequency, max);
			}

			RefreshWindow* refreshWindow = new RefreshWindow(
				fRefreshField->ConvertToScreen(B_ORIGIN), fSelected.refresh,
				min, max);
			refreshWindow->Show();
			break;
		}

		case SET_CUSTOM_REFRESH_MSG:
		{
			message->FindFloat("refresh", &fSelected.refresh);
			_UpdateRefreshControl();
			_CheckApplyEnabled();
			break;
		}

		case BUTTON_APPLY_MSG:
			_Apply();
			break;

		case BUTTON_UNDO_MSG:
			fUndoScreenMode.Revert();
			{
				int32 workspace = _DisplayedWorkspace();
				if (fScreenMode.Get(fActive, workspace >= 0 ? workspace : ~0)
						!= B_OK) {
					fScreenMode.Get(fActive);
				}
			}
			fSelected = fActive;
			_RefreshResolutionMenu();
			_UpdateControls();
			break;

		case MAKE_INITIAL_MSG:
			// user pressed "Keep" in the confirmation dialog -- nothing
			// else to do, the change already stands.
			break;

		case SLIDER_BRIGHTNESS_MSG:
		{
			screen_id id;
			id.id = fScreenIndex;
			BScreen screen(id);
			screen.SetBrightness(message->FindInt32("be:value") / 255.f);
			break;
		}

		case TOGGLE_HARDWARE_CURSOR_MSG:
		{
			bool enabled = fHardwareCursorCheckbox->Value() == B_CONTROL_ON;
			fSettings->SetHardwareCursorEnabled(fScreenKey, fScreenIndex,
				enabled);

			bool canEnableCursorAnimation = enabled
				&& fHasCursorAnimationCapability;
			fCursorAnimationCheckbox->SetEnabled(canEnableCursorAnimation);
			if (!canEnableCursorAnimation) {
				fCursorAnimationCheckbox->SetValue(B_CONTROL_OFF);
				fCursorAnimationSpeedSlider->SetEnabled(false);
				fCursorAnimationIdleSlider->SetEnabled(false);
				fSettings->SetCursorAnimationEnabled(fScreenKey, fScreenIndex,
					false);
			} else {
				fCursorAnimationCheckbox->SetValue(
					fSettings->CursorAnimationEnabled(fScreenKey)
						? B_CONTROL_ON : B_CONTROL_OFF);
				fCursorAnimationSpeedSlider->SetEnabled(
					fCursorAnimationCheckbox->Value() == B_CONTROL_ON);
				fCursorAnimationIdleSlider->SetEnabled(
					fCursorAnimationCheckbox->Value() == B_CONTROL_ON);
			}

			fWindow->PostMessage(GPU_HW_CURSOR_CHANGED_MSG);
			break;
		}

		case TOGGLE_CURSOR_ANIMATION_MSG:
		{
			bool enabled = fCursorAnimationCheckbox->Value() == B_CONTROL_ON;
			fSettings->SetCursorAnimationEnabled(fScreenKey, fScreenIndex,
				enabled);
			fCursorAnimationSpeedSlider->SetEnabled(enabled);
			fCursorAnimationIdleSlider->SetEnabled(enabled);
			break;
		}

		case SLIDER_CURSOR_ANIMATION_SPEED_MSG:
		{
			fSettings->SetCursorAnimationSpeedPercent(fScreenKey, fScreenIndex,
				fCursorAnimationSpeedSlider->Value());
			break;
		}

		case SLIDER_CURSOR_ANIMATION_IDLE_MSG:
		{
			fSettings->SetCursorAnimationIdleDelayMs(fScreenKey, fScreenIndex,
				fCursorAnimationIdleSlider->Value());
			break;
		}

		case TOGGLE_2D_ACCELERATION_MSG:
		{
			bool enabled = f2DAccelerationCheckbox->Value() == B_CONTROL_ON;
			fSettings->SetAcceleration2DEnabled(fScreenKey, fScreenIndex,
				enabled);
			if (enabled) {
				f2DDebugCheckbox->SetEnabled(_QueryHasEDID());
			} else {
				f2DDebugCheckbox->SetValue(B_CONTROL_OFF);
				f2DDebugCheckbox->SetEnabled(false);
				fSettings->SetVisual2DDebugEnabled(fScreenKey, fScreenIndex,
					false);
			}
			break;
		}

		case TOGGLE_2D_DEBUG_MSG:
		{
			bool enabled = f2DDebugCheckbox->Value() == B_CONTROL_ON;
			fSettings->SetVisual2DDebugEnabled(fScreenKey, fScreenIndex,
				enabled);
			break;
		}

		case BUTTON_DUMP_EDID_MSG:
			if (fDumpFilePanel == NULL) {
				BMessenger messenger(this);
				fDumpFilePanel = new BFilePanel(B_SAVE_PANEL, &messenger,
					NULL, B_FILE_NODE, false, NULL);
				fDumpFilePanel->SetSaveText("edid_info.bin");
			}
			fDumpFilePanel->Show();
			break;

		case BUTTON_LOAD_EDID_MSG:
			if (fLoadFilePanel == NULL) {
				BMessenger messenger(this);
				fLoadFilePanel = new BFilePanel(B_OPEN_PANEL, &messenger,
					NULL, B_FILE_NODE, false, NULL);
			}
			fLoadFilePanel->Show();
			break;

		case BUTTON_UNSET_EDID_MSG:
			_SetEdidUnset(true);
			_RefreshEdidGatedControls();
			fWindow->PostMessage(GPU_HW_CURSOR_CHANGED_MSG);
			break;

		case B_SAVE_REQUESTED:
		{
			entry_ref dirRef;
			const char* name;
			if (message->FindRef("directory", &dirRef) == B_OK
				&& message->FindString("name", &name) == B_OK) {
				_DumpEDID(&dirRef, name);
			}
			break;
		}

		case B_REFS_RECEIVED:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) == B_OK)
				_LoadEDID(&ref);
			break;
		}

		default:
			BView::MessageReceived(message);
			break;
	}
}


void
GPUSettingsView::_DumpEDID(const entry_ref* dirRef, const char* name)
{
	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('gedi');
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	if (!msgr.IsValid() || msgr.SendMessage(&request, &reply, 200000) != B_OK) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Could not communicate with the app_server."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	status_t status = B_ERROR;
	reply.FindInt32("status", &status);
	if (status != B_OK) {
		BString errStr(B_TRANSLATE("Could not retrieve EDID from display driver:\n\t"));
		errStr << strerror(status);
		BAlert* alert = new BAlert(B_TRANSLATE("Error"), errStr.String(),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	const void* edidData = NULL;
	ssize_t dataSize = 0;
	if (reply.FindData("edid", B_RAW_TYPE, &edidData, &dataSize) != B_OK
		|| edidData == NULL || dataSize <= 0) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Invalid EDID data received from app_server."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	BDirectory directory(dirRef);
	BFile file(&directory, name, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK) {
		BString errStr(B_TRANSLATE("Could not create file:\n\t"));
		errStr << strerror(file.InitCheck());
		BAlert* alert = new BAlert(B_TRANSLATE("Error"), errStr.String(),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	ssize_t written = file.Write(edidData, dataSize);
	if (written < dataSize) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Failed to write complete EDID data to file."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	BAlert* alert = new BAlert(B_TRANSLATE("Dump EDID"),
		B_TRANSLATE("EDID successfully saved to disk."),
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
	alert->Go();
}


void
GPUSettingsView::_LoadEDID(const entry_ref* ref)
{
	BFile file(ref, B_READ_ONLY);
	if (file.InitCheck() != B_OK) {
		BString errStr(B_TRANSLATE("Could not open file:\n\t"));
		errStr << strerror(file.InitCheck());
		BAlert* alert = new BAlert(B_TRANSLATE("Error"), errStr.String(),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	off_t size = 0;
	file.GetSize(&size);
	if (size < (off_t)sizeof(edid1_info)) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("File is too small to contain valid edid1_info structure."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	edid1_info edid;
	if (file.Read(&edid, sizeof(edid)) != (ssize_t)sizeof(edid)) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Error reading EDID data from file."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	BMessenger msgr("application/x-vnd.haiku-app_server");
	BMessage request('sedi');
	request.AddData("edid", B_RAW_TYPE, &edid, sizeof(edid));
	request.AddInt32("version", 1);
	request.AddInt32("screen", fScreenIndex);
	BMessage reply;
	if (!msgr.IsValid() || msgr.SendMessage(&request, &reply, 200000) != B_OK) {
		BAlert* alert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Could not communicate with the app_server."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	status_t status = B_ERROR;
	reply.FindInt32("status", &status);
	if (status != B_OK) {
		BString errStr(B_TRANSLATE("Could not set EDID on display driver:\n\t"));
		errStr << strerror(status);
		BAlert* alert = new BAlert(B_TRANSLATE("Error"), errStr.String(),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->Go();
		return;
	}

	// Loading a real EDID is an explicit reassignment -- any prior
	// "Unset EDID" override no longer applies.
	_SetEdidUnset(false);

	int32 workspace = _DisplayedWorkspace();
	if (fScreenMode.Get(fActive, workspace >= 0 ? workspace : ~0) != B_OK)
		fScreenMode.Get(fActive);
	fSelected = fActive;

	_RefreshResolutionMenu();
	_UpdateControls();
	_RefreshEdidGatedControls();
	fWindow->PostMessage(GPU_HW_CURSOR_CHANGED_MSG);
	_OfferToSaveStableEdid(edid);
		// its own BAlert covers "EDID successfully loaded", no need for
		// a second one here
}


/*!	Load EDID is always session-only (the driver's set_edid_info hook
	only ever touches its own in-memory shared_info). Offers to also
	save \a edid to a fixed, predictable location and tells the user the
	exact ".settings" line to add -- but does NOT edit any driver's
	.settings file automatically: driver settings filenames aren't
	consistent enough to guess safely (some are "<module>", some
	"<module>.settings"), and silently writing to the wrong one would
	fail without any visible error.
*/
void
GPUSettingsView::_OfferToSaveStableEdid(const edid1_info& edid)
{
	BAlert* offer = new BAlert(B_TRANSLATE("Load EDID"),
		B_TRANSLATE("EDID successfully loaded for this session. "
			"Make it permanent (load automatically on every boot)?"),
		B_TRANSLATE("Just this session"), B_TRANSLATE("Make permanent"),
		NULL, B_WIDTH_AS_USUAL, B_IDEA_ALERT);
	if (offer->Go() != 1)
		return;

	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;
	path.Append("edid");
	create_directory(path.Path(), 0755);

	BString fileName(fBdf.IsEmpty() ? "default" : fBdf.String());
	fileName << ".bin";
	path.Append(fileName.String());

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK
		|| file.Write(&edid, sizeof(edid)) != (ssize_t)sizeof(edid)) {
		BAlert* errAlert = new BAlert(B_TRANSLATE("Error"),
			B_TRANSLATE("Could not save the EDID file."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		errAlert->Go();
		return;
	}

	BString message(B_TRANSLATE(
		"Saved to:\n\t%path%\n\n"
		"To load it automatically on every boot, add this line to this "
		"card's driver .settings file, under:\n\t"
		"~/config/settings/kernel/drivers/\n"
		"(named after the driver module -- conventions vary, e.g. "
		"\"intel_extreme\" or \"radeon_hd.settings\"):\n\n"
		"\tedid %path%"));
	message.ReplaceAll("%path%", path.Path());

	BAlert* doneAlert = new BAlert(B_TRANSLATE("Load EDID"),
		message.String(), B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL,
		B_INFO_ALERT);
	doneAlert->Go();
}
