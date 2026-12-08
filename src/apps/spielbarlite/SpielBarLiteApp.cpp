/*
 * Copyright 2026, I Pirati Del Frico
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include <AppFileInfo.h>
#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <GroupLayout.h>
#include <IconUtils.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <LocaleRoster.h>
#include <MenuItem.h>
#include <Message.h>
#include <Messenger.h>
#include <MessageRunner.h>
#include <MimeType.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Path.h>
#include <Point.h>
#include <PopUpMenu.h>
#include <Rect.h>
#include <Roster.h>
#include <Screen.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <TextControl.h>
#include <View.h>
#include <Window.h>

#include <RosterPrivate.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SpielBar"
#include <Resources.h>

#include <stdio.h>
#include <stdlib.h>

#include <cmath>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cctype>
#include <atomic>

// Infrastruttura di sistema (taskbar/desktop, non app utente): va
// installata ma non deve comparire nel catalogo.
static const char* const kHiddenSignatures[] = {
	"application/x-vnd.SpielBar",
	"application/x-vnd.Haiku-SpielBarLite",
	"application/x-vnd.Haiku-GPUDesktop",
	"application/x-vnd.Haiku-SurrogateDeskbar",
};


static bool
IsHiddenSignature(const char* signature)
{
	for (size_t i = 0;
			i < sizeof(kHiddenSignatures) / sizeof(kHiddenSignatures[0]);
			i++) {
		if (strcasecmp(signature, kHiddenSignatures[i]) == 0)
			return true;
	}
	return false;
}

enum {
	kMsgAbout    = '_ABT',
	kMsgShutDown = '_SHD',

	kMsgGetInfo = '_NFO',
	kMsgAddFavorite = '_AFV',
	kMsgRemoveItem = '_RMI',

	kMsgReboot = '_RBT',
	kMsgAskHalt = 'AHLT',
	kMsgRevealInTracker = '_RTR',

	kMsgOpenMenu = '_MEN',
	kMsgLaunch = '_LAU',
	kMsgApplyFilter = '_AFI',
	kMsgDeleteFilter = '_DFI',
	kMsgDelayedClose = '_DCL',
	kMsgConfigureDeskbar = 'CfgD',
	kMsgSpielBarLiteQuit = 'SBLQ',

	kShowApps = 'ShAp',
	kShowDemos = 'ShDe',
	kShowRecentApps = 'ShRA',
	kShowRecentDocs = 'ShRD',
	kShowPrefs = 'ShPr',
	kShowFavorites = 'ShFa',

	kRaiseBtn = 'RBTN',
	kRaiseQuit = 'RQTM'
};

enum {
	kIconShutdown = 1000,
	kIconAbout = 1040,
	kIconApps = 1050,
	kIconRecentApps = 1060,
	kIconRecentDocs = 1070,
	kIconFavorites = 1090,
	kIconPreferences = 1130,
	kIconDemos = 1140,
	kIconConfig = 1150
};

// -------------------------------------------------------------
// Helpers
// -------------------------------------------------------------

static void OpenInfo(const char* path) {
	BEntry entry(path, true);
	if (entry.InitCheck() != B_OK)
		return;

	entry_ref ref;
	if (entry.GetRef(&ref) != B_OK)
		return;

	BMessage message('Tinf');
	message.AddRef("refs", &ref);

	BMessenger tracker("application/x-vnd.Be-TRAK");
	if (tracker.IsValid())
		tracker.SendMessage(&message);
}

static void RevealInTracker(const entry_ref& ref) {
	BEntry entry(&ref, true);
	if (!entry.Exists())
		return;

	node_ref node;
	if (entry.GetNodeRef(&node) != B_OK)
		return;

	BEntry parent;
	if (entry.GetParent(&parent) != B_OK)
		return;
	
	entry_ref parentRef;
	if (parent.GetRef(&parentRef) != B_OK)
		return;

	// Ask Tracker to open the containing folder and select
	// the file.
	BMessenger trackerMessenger("application/x-vnd.Be-TRAK");
	if (trackerMessenger.IsValid()) {
		BMessage message(B_REFS_RECEIVED);
		message.AddRef("refs", &parentRef);
		message.AddData("nodeRefToSelect", B_RAW_TYPE, &node, sizeof(node_ref));
		trackerMessenger.SendMessage(&message);
	}
}

static BBitmap* LoadVectorIcon(int32 resourceID, float size = 32) {
	app_info appInfo;
	if (be_app->GetAppInfo(&appInfo) != B_OK)
		return NULL;

	BFile file(&appInfo.ref, B_READ_ONLY);
	if (file.InitCheck() != B_OK)
		return NULL;

	BResources res;
	if (res.SetTo(&file) != B_OK)
		return NULL;

	size_t len;
	const void* data = res.LoadResource(B_VECTOR_ICON_TYPE, resourceID, &len);
	if (!data) return NULL;

	BBitmap* bmp = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
	if (BIconUtils::GetVectorIcon((const uint8*)data, len, bmp) != B_OK) {
		delete bmp;
		return NULL;
	}
	return bmp;
}

static BBitmap* MakeIconBitmap(int32 size) {
	return new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
}

static icon_size IconSizeFor(int32 size) {
	return (size <= 16) ? B_MINI_ICON : B_LARGE_ICON;
}

static bool TryGetIcon(BMimeType& mt, BBitmap* out, int32 size) {
	if (!mt.IsInstalled())
		return false;

	BBitmap* tmp = MakeIconBitmap(size);
	bool ok = false;
	if (mt.GetIcon(tmp, IconSizeFor(size)) == B_OK) {
		memcpy(out->Bits(), tmp->Bits(), tmp->BitsLength());
		ok = true;
	}
	delete tmp;
	return ok;
}

static BBitmap* LoadBestIconForRef(const entry_ref& ref, const char* signatureOpt, int32 size) {
	BBitmap* outIcon = MakeIconBitmap(size);
	bool loaded = false;

	{
		BNode node(&ref);
		if (node.InitCheck() == B_OK) {
			if (BIconUtils::GetVectorIcon(&node, "BEOS:ICON", outIcon) == B_OK) {
				loaded = true;
			}
		}
	}

	if (!loaded) {
		char mimeType[B_MIME_TYPE_LENGTH] = {0};
		if (signatureOpt && signatureOpt[0]) {
			strcpy(mimeType, signatureOpt);
		} else {
			BNode node(&ref);
			BNodeInfo nodeInfo(&node);
			nodeInfo.GetType(mimeType);
		}

		if (mimeType[0] != '\0') {
			BMimeType mt(mimeType);
			if (TryGetIcon(mt, outIcon, size)) {
				loaded = true;
			} else {
				BMimeType super;
				if (mt.GetSupertype(&super) == B_OK) {
					if (TryGetIcon(super, outIcon, size)) {
						loaded = true;
					}
				}
			}
		} else {
			BEntry entry(&ref, true);
			if (entry.InitCheck() == B_OK) {
				if (entry.IsDirectory()) {
					BMimeType folderType("application/x-vnd.Be-directory");
					if (TryGetIcon(folderType, outIcon, size))
						loaded = true;
				} else {
					BMimeType fileType("application/octet-stream");
					if (TryGetIcon(fileType, outIcon, size))
						loaded = true;
				}
			}
		}
	}

	if (!loaded) {
		BMimeType generic("application/octet-stream");
		if (TryGetIcon(generic, outIcon, size))
			loaded = true;
	}

	if (!loaded) {
		delete outIcon;
		return nullptr;
	}
	return outIcon;
}

// Multi-GPU: the original v1's fixed 500x600 was sized for whatever
// screen the primary happened to be -- a secondary GPU's own resolution
// can be much smaller (or larger). Scale with it instead: height is half
// the screen's own height, floored at 600 so it's never cramped on a
// small screen; width is derived from that height using a 300:600
// proportion (narrower than the original's own 500:600, a deliberate
// look-and-feel adjustment), floored at 300, and finally corrected to
// never ask for more than the screen's own width.
static BRect
_InitialFrame(int32 screenIndex)
{
	screen_id id;
	id.id = screenIndex;
	BScreen screen(id);
	BRect screenFrame = screen.Frame();
	if (!screenFrame.IsValid())
		screenFrame = BScreen().Frame();

	float screenWidth = screenFrame.Width() + 1;
	float screenHeight = screenFrame.Height() + 1;

	float height = screenHeight / 2;
	if (height < 600)
		height = 600;

	float width = height * (300.0f / 600.0f);
	if (width < 300)
		width = 300;
	if (width > screenWidth)
		width = screenWidth;

	// Off-screen until the first WindowActivated() moves it into place
	// (same convention the original used), just at this computed size
	// instead of a literal -501,-601,-1,-1.
	return BRect(-(width + 1), -(height + 1), -1, -1);
}


static BPoint
CalculateAppPosition(BRect windowRect, int32 screenIndex, bool hasAnchor,
	float anchorLeft, float anchorTop)
{
	screen_id id;
	id.id = screenIndex;
	BScreen screen(id);
	BRect screenFrame = screen.Frame();
	if (!screenFrame.IsValid())
		screenFrame = BScreen().Frame();

	BPoint targetPoint;
	if (hasAnchor) {
		targetPoint.x = anchorLeft - windowRect.Width() - 5;
		targetPoint.y = anchorTop + 5;
	} else {
		targetPoint.x = screenFrame.left + 20;
		targetPoint.y = screenFrame.top + 20;
	}

	if (targetPoint.x + windowRect.Width() > screenFrame.right)
		targetPoint.x = screenFrame.right - windowRect.Width() - 5;
	if (targetPoint.y + windowRect.Height() > screenFrame.bottom)
		targetPoint.y = screenFrame.bottom - windowRect.Height() - 5;

	// A screen narrower/shorter than this window (eg. a low-resolution
	// secondary GPU) would otherwise push targetPoint negative here,
	// placing most of the window off that screen's own left/top edge --
	// only its right-hand sliver (the nav strip) would remain visible,
	// which is exactly what made the window look "too narrow to read."
	// Clamp to the screen's own corner instead: the window may still run
	// past the opposite edge, but stays fully reachable from this corner.
	if (targetPoint.x < screenFrame.left)
		targetPoint.x = screenFrame.left;
	if (targetPoint.y < screenFrame.top)
		targetPoint.y = screenFrame.top;

	return targetPoint;
}


class IconButton : public BButton {
public:
	IconButton(const char* name, int32 resID, BMessage* msg)
		: BButton(name, NULL, msg)
	{
		if (BBitmap* icon = LoadVectorIcon(resID, 32))
			SetIcon(icon);
	}

	virtual void InvokePrimaryAction() {
		Invoke();
	}

	virtual BPopUpMenu* BuildContextMenu() {
		return nullptr;
	}

	void InvokeContextMenu() {
		BRect bounds = Bounds();
		BPoint where(bounds.left, bounds.bottom + 2);
		ConvertToScreen(&where);
		InvokeContextMenu(where);
	}

	void InvokeContextMenu(BPoint screenWhere) {
		BPopUpMenu* menu = BuildContextMenu();
		if (!menu)
			return;

		menu->SetTargetForItems(Window());
		menu->Go(screenWhere, true, false, true);
		delete menu;
	}

	void MouseDown(BPoint where) override {
		uint32 buttons;
		GetMouse(&where, &buttons);
		bool state = Value();

		if (buttons & B_SECONDARY_MOUSE_BUTTON) {
			ConvertToScreen(&where);
			InvokeContextMenu(where);
			if (state) SetValue(B_CONTROL_ON);
		} else if (buttons & B_PRIMARY_MOUSE_BUTTON) {
			if (!Value()){
				Window()->PostMessage(kRaiseBtn);
				SetValue(B_CONTROL_ON);
				Invalidate();
			
				SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			}
		}
	}
	
	void MouseUp(BPoint where) override {
		if (Value() == B_CONTROL_ON) {
			
			if (Bounds().Contains(where)) {
				InvokePrimaryAction();
				SetValue(B_CONTROL_ON);
			} else {
				SetValue(B_CONTROL_OFF);
			}
			Invalidate();
		}
	}
};

class ShutdownButton : public IconButton {
public:
	ShutdownButton(const char* name, int32 resID)
		: IconButton(name, resID, new BMessage(kMsgShutDown)) {}

	void InvokePrimaryAction() override {
		BRoster roster;
		BRoster::Private rosterPrivate(roster);
		rosterPrivate.ShutDown(false, true, true);
	}

	BPopUpMenu* BuildContextMenu() override {
		BPopUpMenu* menu = new BPopUpMenu("Shutdown Menu", false, false);
		menu->AddItem(new BMenuItem(B_TRANSLATE("Power Off"), new BMessage(kMsgShutDown)));
		menu->AddItem(new BMenuItem(B_TRANSLATE("Restart System"), new BMessage(kMsgReboot)));
		return menu;
	}
	
	void MouseDown(BPoint where) override {
		uint32 buttons;
		GetMouse(&where, &buttons);

		if (buttons & B_SECONDARY_MOUSE_BUTTON) {
			ConvertToScreen(&where);
			InvokeContextMenu(where);
		} else if (buttons & B_PRIMARY_MOUSE_BUTTON) {
			SetValue(B_CONTROL_ON);
			Invalidate();
			
			SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		}
	}
	
	void MouseUp(BPoint where) override {
		if (Value() == B_CONTROL_ON) {
			SetValue(B_CONTROL_OFF);
			Invalidate();
			
			if (Bounds().Contains(where)) {
				//InvokePrimaryAction();
				
				Window()->PostMessage(kMsgAskHalt);
			}
		}
	}
};

class ButtonStripView : public BView {
private:
	std::vector<BButton*> fButtons;
	int32 fSelectedIndex;
	bool fIsVertical;
	int32 fActiveButtonIndex;
	
public:
	ButtonStripView(const char* name, bool vertical = false)
		: BView(name, B_WILL_DRAW | B_NAVIGABLE | B_FRAME_EVENTS)
		, fSelectedIndex(-1)
		, fIsVertical(vertical)
		, fActiveButtonIndex(-1)
	{
		SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	}
	
	void SetActiveButton(int32 index) {
		if (fActiveButtonIndex != index) {
			if (fActiveButtonIndex >= 0 && fActiveButtonIndex < (int32)fButtons.size()) {
				fButtons[fActiveButtonIndex]->SetValue(B_CONTROL_OFF);
			}
			
			fActiveButtonIndex = index;
			if (fActiveButtonIndex >= 0 && fActiveButtonIndex < (int32)fButtons.size()) {
				fButtons[fActiveButtonIndex]->SetValue(B_CONTROL_ON);
			}
			
			Invalidate();
		}
	}
	void InvokeButton(int32 index) {
		if (index >= 0 && index < (int32)fButtons.size()) {
			fButtons[index]->Invoke();
			fActiveButtonIndex = index;
			fButtons[index]->SetValue(B_CONTROL_ON);
		}
	}
	void RaiseButton(int32 index) {
		fButtons[index]->SetValue(B_CONTROL_OFF);
		fActiveButtonIndex=-1;
	}
	int32 GetActiveButtonIndex(void){
		return fActiveButtonIndex;
	}
	
	int32 IndexOfButton(uint32 what) {
		for (size_t i = 0; i < fButtons.size(); i++) {
			if (fButtons[i]->Message() && fButtons[i]->Message()->what == what) {
				return i;
			}
		}
		return -1;
	}
	
	void AddButton(BButton* button) {
		button->SetFlags(button->Flags() & ~B_NAVIGABLE);
		
		fButtons.push_back(button);
		AddChild(button);
		
		float buttonSize = 48;
		float spacing = 5;
		
		if (fIsVertical) {
			float y = fButtons.size() > 1 ? (fButtons.size() - 1) * (buttonSize + spacing) : 0;
			button->MoveTo(0, y);
			button->ResizeTo(buttonSize, buttonSize);
			
			float height = fButtons.size() * (buttonSize + spacing) - spacing;
			ResizeTo(buttonSize, height);
			SetExplicitMinSize(BSize(buttonSize, height));
			SetExplicitMaxSize(BSize(buttonSize, height));
		} else {
			float x = fButtons.size() > 1 ? (fButtons.size() - 1) * (buttonSize + spacing) : 0;
			button->MoveTo(x, 0);
			button->ResizeTo(buttonSize, buttonSize);

			float width = fButtons.size() * (buttonSize + spacing) - spacing;
			ResizeTo(width, buttonSize);
			SetExplicitMinSize(BSize(width, buttonSize));
			// Multi-GPU: a hard max WIDTH here (as the vertical branch
			// above correctly does for ITS OWN axis) back-propagates
			// through B_AUTO_UPDATE_SIZE_LIMITS to cap the WHOLE window's
			// width, since this horizontal strip is a direct top-level
			// child of the window's own outer group -- confirmed on real
			// hardware: with only 2 action buttons (Shutdown/About,
			// ~101px) left after trimming, the entire window got clamped
			// down to that width. Only the height genuinely needs
			// capping here; leave width unlimited and align left instead
			// of letting the view stretch to fill whatever width the
			// window actually ends up being.
			SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, buttonSize));
			SetExplicitAlignment(BAlignment(B_ALIGN_LEFT, B_ALIGN_TOP));
		}
	}
	
	void AttachedToWindow() override {
		BView::AttachedToWindow();
		
		for (auto* button : fButtons) {
			button->SetFlags(button->Flags() & ~B_NAVIGABLE);
		}
	}
	
	void MakeFocus(bool focused) override {
		BView::MakeFocus(focused);
		
		if (focused) {
			if (fSelectedIndex < 0 && !fButtons.empty()) {
				fSelectedIndex = 0;
				_HighlightButton(fSelectedIndex);
			}
		} else {
			_HighlightButton(-1);
			fSelectedIndex = -1;
		}
		Invalidate();
	}
	
	void KeyDown(const char* bytes, int32 numBytes) override {
		if (numBytes == 1 && !fButtons.empty()) {
			int32 oldIndex = fSelectedIndex;
			
			switch (bytes[0]) {
				case B_UP_ARROW:
					if (fIsVertical && fSelectedIndex > 0) {
						fSelectedIndex--;
					}
					break;
					
				case B_DOWN_ARROW:
					if (fIsVertical && fSelectedIndex < (int32)fButtons.size() - 1) {
						fSelectedIndex++;
					}
					break;
					
				case B_LEFT_ARROW:
					if (!fIsVertical && fSelectedIndex > 0) {
						fSelectedIndex--;
					}
					break;
					
				case B_RIGHT_ARROW:
					if (!fIsVertical && fSelectedIndex < (int32)fButtons.size() - 1) {
						fSelectedIndex++;
					}
					break;
					
				case B_HOME:
					fSelectedIndex = 0;
					break;
					
				case B_END:
					fSelectedIndex = fButtons.size() - 1;
					break;

				case B_ENTER:
					if (fSelectedIndex >= 0 && fSelectedIndex < (int32)fButtons.size()) {
						if (auto* btn = dynamic_cast<IconButton*>(fButtons[fSelectedIndex])) {
							btn->InvokePrimaryAction();
						}
					}
					return;

				case B_SPACE:
					if (fSelectedIndex >= 0 && fSelectedIndex < (int32)fButtons.size()) {
						if (auto* btn = dynamic_cast<IconButton*>(fButtons[fSelectedIndex])) {
							btn->InvokeContextMenu();
						}
					}
					return;
					
				case B_TAB:
					BView::KeyDown(bytes, numBytes);
					return;
					
				default:
					BView::KeyDown(bytes, numBytes);
					return;
			}
			
			if (oldIndex != fSelectedIndex) {
				_HighlightButton(fSelectedIndex);
				Invalidate();
			}
		} else {
			BView::KeyDown(bytes, numBytes);
		}
	}
	
	void MouseDown(BPoint where) override {
		MakeFocus(true);
		
		for (size_t i = 0; i < fButtons.size(); i++) {
			if (fButtons[i]->Frame().Contains(where)) {
				fSelectedIndex = i;
				_HighlightButton(fSelectedIndex);
				Invalidate();
				break;
			}
		}
	}
	
private:
	void _HighlightButton(int32 index) {

		for (size_t i = 0; i < fButtons.size(); i++) {
			if (fButtons[i]) {
				fButtons[i]->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
				fButtons[i]->Invalidate();
			}
		}
		
		if (index >= 0 && index < (int32)fButtons.size() && fButtons[index]) {
			rgb_color highlightColor = ui_color(B_KEYBOARD_NAVIGATION_COLOR);
			fButtons[index]->SetViewColor(highlightColor);
			fButtons[index]->Invalidate();
		}
	}
};

class UnifiedListItem : public BStringItem {
public:
	UnifiedListItem(const char* name, const char* path, 
					const entry_ref& ref = entry_ref(),
					const char* sig = nullptr,
					BBitmap* icon = nullptr,
					const char* symlinkPath = nullptr,
					const char* mimeType = nullptr)
		: BStringItem("")
		, fName(name)
		, fPath(path)
		, fRef(ref)
		, fSignature(sig ? sig : "")
		, fIcon(icon)
		, fSymlinkPath(symlinkPath ? symlinkPath : "")
		, fMimeType(mimeType ? mimeType : "")
		, fUnrelated(false)
		, fIsLink(false)
	{}

	const BString& MimeType() const { return fMimeType; }

	~UnifiedListItem() { delete fIcon; }

	const BString& SymlinkPath() const { return fSymlinkPath; }
	const BString& Name() const { return fName; }
	const BString& Path() const { return fPath; }
	const entry_ref& Ref() const { return fRef; }
	const BString& Signature() const { return fSignature; }
	BBitmap* Icon() const { return fIcon; }
	
	void SetUnrelated(bool value){
		fUnrelated=value;
	}
	bool IsUnrelated(){
		return fUnrelated;
	}
	void SetLink(bool value){
		fIsLink=value;
	}
	bool IsLink(){
		return fIsLink;
	}

	void DrawItem(BView* owner, BRect frame, bool complete) override {
		rgb_color textColor = ui_color(B_LIST_ITEM_TEXT_COLOR);

		if (IsSelected()) {
			owner->SetHighColor(ui_color(B_LIST_SELECTED_BACKGROUND_COLOR));
			owner->FillRect(frame);
			textColor = ui_color(B_LIST_SELECTED_ITEM_TEXT_COLOR);
		} else if (complete) {
			owner->SetHighColor(owner->ViewColor());
			owner->FillRect(frame);
		}
		if (fUnrelated)	{
			textColor.red=255;
			textColor.green=0;
			textColor.blue=(fIsLink) ? 255 : 0;
			textColor.alpha=255;
		} else if (fIsLink) {
			textColor.blue=255;
		}

		if (fIcon && fIcon->IsValid()) {
			BRect iconRect(frame.left + 4, 
						  frame.top + 4,
						  frame.left + 36, 
						  frame.top + 36);
			owner->SetDrawingMode(B_OP_ALPHA);
			owner->DrawBitmap(fIcon, fIcon->Bounds(), iconRect);
			owner->SetDrawingMode(B_OP_COPY);
		}

		float textX = frame.left + 44;
		float maxTextWidth = frame.Width() - 48;

		BFont boldFont(be_plain_font);
		boldFont.SetFace(B_BOLD_FACE);
		owner->SetFont(&boldFont);
		owner->SetHighColor(textColor);
		
		float nameY = frame.top + 16;
		BString truncatedName(fName);
		owner->TruncateString(&truncatedName, B_TRUNCATE_END, maxTextWidth);
		owner->DrawString(truncatedName.String(), BPoint(textX, nameY));

		BFont italicFont(be_plain_font);
		italicFont.SetFace(B_ITALIC_FACE);
		owner->SetFont(&italicFont);
		
		float pathY = frame.top + 32;
		BString truncatedPath(fPath);
		owner->TruncateString(&truncatedPath, B_TRUNCATE_MIDDLE, maxTextWidth);
		owner->DrawString(truncatedPath.String(), BPoint(textX, pathY));
		
		owner->SetFont(be_plain_font);
	}

	void Update(BView* owner, const BFont* font) override {
		BStringItem::Update(owner, font);
		SetHeight(44);
	}

private:
	BString fName;
	BString fPath;
	entry_ref fRef;
	BString fSignature;
	BBitmap* fIcon;
	BString fSymlinkPath;
	BString fMimeType;
	bool fUnrelated;
	bool fIsLink;
};

class UnifiedListView : public BListView {
private:
	BPoint fDragStart;
	bool fDragging;
	int32 fDragIndex;
	BString fEmptyMessage;
	
public:
	UnifiedListView(const char* name) 
		: BListView(name)
		, fDragging(false)
		, fDragIndex(-1)
		, fEmptyMessage("<empty>") {}
	
	void SetEmptyMessage(const char* message) {
		fEmptyMessage = message;
		if (CountItems() == 0)
			Invalidate();
	}
		
	void MouseDown(BPoint where) override {
		BMessage* msg = Window()->CurrentMessage();
		int32 buttons = 0;
		msg->FindInt32("buttons", &buttons);
		
		int32 index = IndexOf(where);
		
		if (buttons & B_SECONDARY_MOUSE_BUTTON) {
			if (index >= 0) {
				Select(index);
				BMessage contextMsg(kMsgOpenMenu);
				contextMsg.AddPoint("where", where);
				contextMsg.AddInt32("index", index);
				Window()->PostMessage(&contextMsg);
			}
		} else if (buttons & B_PRIMARY_MOUSE_BUTTON) {
			if (index >= 0) {
				fDragStart = where;
				fDragging = true;
				fDragIndex = index;
				SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
			}
			BListView::MouseDown(where);
		}
	}
	
	void MouseMoved(BPoint where, uint32 transit, const BMessage* dragMessage) override {
		if (fDragging && !dragMessage && fDragIndex >= 0) {
			float distance = sqrtf(powf(where.x - fDragStart.x, 2) + powf(where.y - fDragStart.y, 2));
			if (distance > 5.0) {
				UnifiedListItem* item = dynamic_cast<UnifiedListItem*>(ItemAt(fDragIndex));
				if (item) {
					BMessage drag(B_SIMPLE_DATA);
					drag.AddRef("refs", &item->Ref());
					drag.AddString("be:types", B_FILE_MIME_TYPE);
					drag.AddString("be:clip_name", item->Name());
					
					BBitmap* dragBitmap = nullptr;
					if (item->Icon()) {
						dragBitmap = new BBitmap(item->Icon());
					} else {
						dragBitmap = new BBitmap(BRect(0, 0, 31, 31), B_RGBA32);
					}
					
					DragMessage(&drag, dragBitmap, B_OP_ALPHA, BPoint(16, 16));
					fDragging = false;
				}
			}
		}
		BListView::MouseMoved(where, transit, dragMessage);
	}
	
	void Draw(BRect updateRect) override {
		BListView::Draw(updateRect);
		
		if (CountItems() == 0 && !fEmptyMessage.IsEmpty()) {
			SetHighColor(140, 140, 140);
			
			BFont font;
			GetFont(&font);
			font.SetFace(B_ITALIC_FACE);
			SetFont(&font);
			
			float stringWidth = StringWidth(fEmptyMessage.String());
			BRect bounds = Bounds();
			float x = (bounds.Width() - stringWidth) / 2;
			float y = bounds.Height() / 3;
			
			DrawString(fEmptyMessage.String(), BPoint(x, y));
			
			font.SetFace(B_REGULAR_FACE);
			SetFont(&font);
		}
	}
	
	void MouseUp(BPoint where) override {
		fDragging = false;
		if (fDragStart == where) {
			Select(IndexOf(where));
			Window()->PostMessage(kMsgLaunch);
		}
		BListView::MouseUp(where);
	}
};

class DeskbarWindow : public BWindow {
public:
	DeskbarWindow(int32 screenIndex, bool hasAnchor, float anchorLeft,
		float anchorTop)
		: BWindow(_InitialFrame(screenIndex), "SpielBarLite",
			B_BORDERED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
			B_NOT_H_RESIZABLE | B_QUIT_ON_WINDOW_CLOSE | B_AUTO_UPDATE_SIZE_LIMITS)
		, fScreenIndex(screenIndex)
		, fHasAnchor(hasAnchor)
		, fAnchorLeft(anchorLeft)
		, fAnchorTop(anchorTop)
		, fCurrentView(kShowApps)
		, fCloseRunner(NULL)
		, fDebounceRunner(nullptr)
	{
		// Multi-GPU: launched on demand while the user is already
		// interacting with this screen's own SurrogateDeskbar, so the
		// globally-focused workspace is already the right one -- no
		// explicit workspace argument needed the way the always-visible,
		// boot-launched SurrogateDeskbar/GPUDesktop apps require.
		SetWorkspaces(B_ALL_WORKSPACES);

		fNavStrip = new ButtonStripView("nav_strip", true);

		IconButton* appsBtn = new IconButton("apps", kIconApps, new BMessage(kShowApps));
		IconButton* demosBtn = new IconButton("demos", kIconDemos, new BMessage(kShowDemos));
		IconButton* recentAppsBtn = new IconButton("recent_apps", kIconRecentApps, new BMessage(kShowRecentApps));
		IconButton* recentDocsBtn = new IconButton("recent_docs", kIconRecentDocs, new BMessage(kShowRecentDocs));
		IconButton* preferencesBtn = new IconButton("preferences", kIconPreferences, new BMessage(kShowPrefs));
		IconButton* favoritesBtn = new IconButton("favorites", kIconFavorites, new BMessage(kShowFavorites));


		appsBtn->SetToolTip(B_TRANSLATE("Applications\tCMD+A"));
		demosBtn->SetToolTip(B_TRANSLATE("Demos\tCMD+D"));
		recentAppsBtn->SetToolTip(B_TRANSLATE("Recent Applications"));
		recentDocsBtn->SetToolTip(B_TRANSLATE("Recent Documents"));
		preferencesBtn->SetToolTip(B_TRANSLATE("Preferences"));
		favoritesBtn->SetToolTip(B_TRANSLATE("Favorites\tCMD+S"));

		fNavStrip->AddButton(appsBtn);
		fNavStrip->AddButton(demosBtn);
		fNavStrip->AddButton(recentAppsBtn);
		fNavStrip->AddButton(recentDocsBtn);
		fNavStrip->AddButton(preferencesBtn);
		fNavStrip->AddButton(favoritesBtn);

		fActionStrip = new ButtonStripView("action_strip", false);

		ShutdownButton* shutdownBtn = new ShutdownButton("shutdown", kIconShutdown);
		IconButton* configBtn = new IconButton("config", kIconConfig, new BMessage(kMsgConfigureDeskbar));
		IconButton* aboutBtn = new IconButton("about", kIconAbout, new BMessage(kMsgAbout));

		shutdownBtn->SetToolTip(B_TRANSLATE("Shutdown"));
		configBtn->SetToolTip(B_TRANSLATE("SurrogateDeskbar settings"));
		aboutBtn->SetToolTip(B_TRANSLATE("About"));

		fActionStrip->AddButton(shutdownBtn);
		fActionStrip->AddButton(configBtn);
		fActionStrip->AddButton(aboutBtn);
		
		fMainList = new UnifiedListView("main_list");
		fMainList->SetInvocationMessage(new BMessage(kMsgLaunch));
		fMainList->SetTarget(this);

		BScrollView* listScroll = new BScrollView("list_scroll",
			fMainList, 0, false, true);

		fFilter = new BTextControl("", "", "", new BMessage(kMsgApplyFilter));
		fFilter->SetTarget(this);
		fFilter->SetModificationMessage(new BMessage(kMsgApplyFilter));

		fContentView = new BGroupView(B_VERTICAL, 5);
		
		BLayoutBuilder::Group<>(fContentView, B_VERTICAL, 0)
			.Add(listScroll, 1.0f)
			.Add(fFilter);
				
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.SetInsets(10)
			.Add(fActionStrip)
			.AddGroup(B_HORIZONTAL, 5)
				.AddGroup(B_VERTICAL, 5)
					.Add(fContentView, 1.0f)
				.End()
				.AddGroup(B_VERTICAL, 5)
					.Add(fNavStrip)
				.End()
			.End();
		
		_LoadApplications();
		_LoadDemos();

		fMainList->SetFlags(fMainList->Flags() & ~B_NAVIGABLE);
		
		fFilter->MakeFocus(true);
		
		BString filterTooltip = B_TRANSLATE("Type to filter.");
		filterTooltip << B_TRANSLATE("\nUse:\narrow keys to move through the list;\nENTER to launch;\nF10 to open the menu.");
		
		fFilter->SetToolTip(filterTooltip);

		//CenterOnScreen();
		
		// Multi-GPU: index 5, not 4 -- the new Demos button occupies slot
		// 1, shifting every button after it (including Favorites) down
		// by one.
		fNavStrip->InvokeButton(5); //Favorites
	}
	
	~DeskbarWindow() {
		delete fDebounceRunner;
		delete fCloseRunner;

		// Multi-GPU: let this screen's own SurrogateDeskbar know right
		// away that its launcher button should un-press, instead of
		// waiting for its own periodic (up to 1.5s) liveness check to
		// notice we're gone.
		BString signature("application/x-vnd.Haiku-SurrogateDeskbar-gpu");
		signature << fScreenIndex;
		BMessenger surrogate(signature.String());
		if (surrogate.IsValid())
			surrogate.SendMessage(kMsgSpielBarLiteQuit);
	}
	
	void WindowActivated(bool active) override {
		BWindow::WindowActivated(active);

		if (!active) {
			delete fCloseRunner;
			BMessage closeMsg(kMsgDelayedClose);
			fCloseRunner = new BMessageRunner(this, &closeMsg, 50000, 1);
		} else {
			BPoint targetPoint = CalculateAppPosition(Bounds(), fScreenIndex,
				fHasAnchor, fAnchorLeft, fAnchorTop);
			MoveTo(targetPoint);
			delete fCloseRunner;
			fCloseRunner = NULL;
		}
	}

	void MessageReceived(BMessage* msg) override {
		switch (msg->what) {

			case kRaiseQuit:
				PostMessage(B_QUIT_REQUESTED);
				break;

			case kMsgDelayedClose:
				if (!IsActive()) {
					//PostMessage(B_QUIT_REQUESTED);
					PostMessage(kRaiseQuit);
				}
				break;
				
			case kRaiseBtn:
				if (fNavStrip->GetActiveButtonIndex()>-1) fNavStrip->RaiseButton(fNavStrip->GetActiveButtonIndex());
				if (fActionStrip->GetActiveButtonIndex()>-1) fActionStrip->RaiseButton(fActionStrip->GetActiveButtonIndex());
				break;
				
			case kShowApps:
				fCurrentView = kShowApps;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowApps));
				break;

			case kShowDemos:
				fCurrentView = kShowDemos;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowDemos));
				break;

			case kShowPrefs:
				fCurrentView = kShowPrefs;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowPrefs));
				break;
			

			case kShowRecentApps:
				fCurrentView = kShowRecentApps;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowRecentApps));
				break;

			case kShowRecentDocs:
				fCurrentView = kShowRecentDocs;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowRecentDocs));
				break;

			case kShowFavorites:
				fCurrentView = kShowFavorites;
				fFilter->SetText("");
				fFilter->MakeFocus(true);
				_ApplyFilter("");
				fNavStrip->SetActiveButton(fNavStrip->IndexOfButton(kShowFavorites));
				break;

			case kMsgGetInfo: {
				entry_ref ref;
				if (msg->FindRef("refs", &ref) == B_OK) {
					BPath path(&ref);
					OpenInfo(path.Path());
				}
				break;
			}
				
			case kMsgApplyFilter: {
				delete fDebounceRunner;
				fDebounceRunner = nullptr;

				BMessage delayed(kMsgDeleteFilter);
				fDebounceRunner = new BMessageRunner(this, &delayed,
													 kDebounceTime, 1);
				break;
			}

			case kMsgDeleteFilter: {
				delete fDebounceRunner;
				fDebounceRunner = nullptr;

				BString filterText = fFilter->Text();
				_ApplyFilter(filterText);
				break;
			}
				
			case kMsgLaunch:
				_LaunchSelectedItem();
				break;
				
			case kMsgOpenMenu:
			{
				BPoint where;
				int32 index;
				if (msg->FindPoint("where", &where) == B_OK &&
					msg->FindInt32("index", &index) == B_OK) {
					_ShowContextMenu(where, index);
				}
				break;
			}
				
			case kMsgRevealInTracker:
			{
				entry_ref ref;
				if (msg->FindRef("refs", &ref) == B_OK) {
					RevealInTracker(ref);
				}
				break;
			}
			
			case kMsgAbout:
				be_roster->Launch("application/x-vnd.Haiku-About");
				fActionStrip->SetActiveButton(fActionStrip->IndexOfButton(kMsgAbout));

				break;

			case kMsgConfigureDeskbar: {
				// Multi-GPU: ask THIS screen's own SurrogateDeskbar to show
				// its background/auto-raise config popup -- forwarded via
				// SurrogateDeskbarApp::MessageReceived(), same pattern as
				// the 'TASK' Ctrl+Tab routing.
				BString signature(
					"application/x-vnd.Haiku-SurrogateDeskbar-gpu");
				signature << fScreenIndex;
				BMessenger surrogate(signature.String());
				if (surrogate.IsValid())
					surrogate.SendMessage('SDCF');
				break;
			}


			case kMsgShutDown: {
				BRoster r;
				BRoster::Private rp(r);
				rp.ShutDown(false, false, true);
				break;
			}
			
			case kMsgReboot: {
				BRoster r;
				BRoster::Private rp(r);
				rp.ShutDown(true, false, true);
				break;
			}
			
			case kMsgAskHalt: {
				BRoster roster;
				BRoster::Private rosterPrivate(roster);
				rosterPrivate.ShutDown(false, true, true);
			}
			
			case kMsgAddFavorite:
			{
				entry_ref ref;
				if (msg->FindRef("refs", &ref) == B_OK) {
					_AddToFavorites(ref);
				}
				break;
			}

			case kMsgRemoveItem:
			{
				BString symlinkPath;
				int32 itemIndex;
				if (msg->FindString("symlink_path", &symlinkPath) == B_OK &&
					msg->FindInt32("index", &itemIndex) == B_OK) {
					
					BEntry symlink(symlinkPath.String());
					if (symlink.InitCheck() == B_OK && symlink.Exists()) {
						symlink.Remove();
					}
					
					if (itemIndex >= 0 && itemIndex < fMainList->CountItems()) {
						BListItem* item = fMainList->RemoveItem(itemIndex);
						delete item;
						
						if (fMainList->CountItems() == 0) {
							fMainList->Invalidate();
						}
						
						int32 newSelection = itemIndex;
						if (newSelection >= fMainList->CountItems() && newSelection > 0) {
							newSelection--;
						}
						if (newSelection < fMainList->CountItems()) {
							fMainList->Select(newSelection);
							fMainList->ScrollToSelection();
						}
					}
				}
				break;
			}
			
			default:
				BWindow::MessageReceived(msg);
				break;
		}
	}

private:
	int32 fScreenIndex;
	bool fHasAnchor;
	float fAnchorLeft;
	float fAnchorTop;
	UnifiedListView* fMainList;
	BTextControl* fFilter;
	BView* fContentView;
	ButtonStripView* fNavStrip;
	ButtonStripView* fActionStrip;
	uint32 fCurrentView;
	BMessageRunner* fCloseRunner;
	BMessageRunner* fDebounceRunner;
	static constexpr bigtime_t kDebounceTime = 250000;
	BString fLastFilterApplied;
	uint32  fLastViewApplied = 0;

	std::vector<std::pair<BString, UnifiedListItem*>> fAllAppsMaster;
	std::vector<std::pair<BString, UnifiedListItem*>> fAllDemosMaster;

	void _AddToFavorites(const entry_ref& ref) {
		BPath userSettings;
		if (find_directory(B_USER_DESKBAR_DIRECTORY, &userSettings) != B_OK)
			return;
		userSettings.Append("Favorites");
		{
			BEntry a(userSettings.Path());
			if (!a.Exists()) {
				create_directory(userSettings.Path(), 0640);
			}
		}
		_CreateSymlink(ref, userSettings.Path());
		
		if (fCurrentView == kShowFavorites) {
			_ApplyFilter(fFilter->Text());
		}
	}

	void _CreateSymlink(const entry_ref& ref, const char* targetDir) {
		BDirectory dir(targetDir);
		if (dir.InitCheck() != B_OK) {
			create_directory(targetDir, 0755);
			dir.SetTo(targetDir);
		}
		
		BEntry entry(&ref);
		BPath sourcePath;
		entry.GetPath(&sourcePath);
		
		BString linkName(ref.name);
		BPath linkPath(targetDir);
		linkPath.Append(linkName.String());
		
		int counter = 1;
		while (BEntry(linkPath.Path()).Exists()) {
			linkName = ref.name;
			linkName << " " << counter++;
			linkPath.SetTo(targetDir);
			linkPath.Append(linkName.String());
		}
		
		dir.CreateSymLink(linkName.String(), sourcePath.Path(), NULL);
	}


	
	void _LoadApplications() {
		fMainList->MakeEmpty();
		fAllAppsMaster.clear();
		BPath sysPath;

		if (find_directory(B_SYSTEM_APPS_DIRECTORY, &sysPath) == B_OK) {
			_ScanAppsDirectory(sysPath.Path(), fAllAppsMaster);
		}

		BPath userAppsPath;
		if (find_directory(B_USER_NONPACKAGED_BIN_DIRECTORY, &userAppsPath) == B_OK) {
			_ScanAppsDirectory(userAppsPath.Path(), fAllAppsMaster);
		}

		if (find_directory(B_USER_APPS_DIRECTORY, &userAppsPath) == B_OK) {
			_ScanAppsDirectory(userAppsPath.Path(), fAllAppsMaster);
		}

		std::sort(fAllAppsMaster.begin(), fAllAppsMaster.end(),
			[](const auto& a, const auto& b) {
				return strcasecmp(a.first.String(), b.first.String()) < 0;
			});

		for (auto& pair : fAllAppsMaster) {
			fMainList->AddItem(pair.second);
		}
	}

	void _LoadDemos() {
		fAllDemosMaster.clear();

		// Multi-GPU: same B_SYSTEM_DIRECTORY + "/demos" path SpielBar v3's
		// own KnownPaths uses (MimeCatalog.h) -- there's no dedicated
		// find_directory() constant for it.
		BPath demosPath;
		if (find_directory(B_SYSTEM_DIRECTORY, &demosPath) != B_OK)
			return;
		demosPath.Append("demos");

		_ScanAppsDirectory(demosPath.Path(), fAllDemosMaster);

		std::sort(fAllDemosMaster.begin(), fAllDemosMaster.end(),
			[](const auto& a, const auto& b) {
				return strcasecmp(a.first.String(), b.first.String()) < 0;
			});
	}

	void _ScanAppsDirectory(const char* dirPath,
		std::vector<std::pair<BString, UnifiedListItem*>>& target,
		int depth = 0) {
		BDirectory dir(dirPath);
		if (dir.InitCheck() != B_OK) return;

		BEntry entry;
		while (dir.GetNextEntry(&entry, false) == B_OK) {
			if (!entry.Exists())
				continue;

			if (entry.IsDirectory() && depth < 1) {
				BPath subPath;
				if (entry.GetPath(&subPath) == B_OK) {
					_ScanAppsDirectory(subPath.Path(), target, depth + 1);
				}
				continue;
			}

			BFile file(&entry, B_READ_ONLY);
			if (file.InitCheck() != B_OK) continue;

			BAppFileInfo appInfo(&file);
			char signature[B_MIME_TYPE_LENGTH];

			if (appInfo.GetSignature(signature) == B_OK && signature[0] != '\0'
					&& !IsHiddenSignature(signature)) {
				entry_ref ref;
				if (entry.GetRef(&ref) != B_OK) continue;

				BString appName = _GetAppName(signature, ref);
				BPath path;
				entry.GetPath(&path);

				BPath parentPath;
				path.GetParent(&parentPath);

				BBitmap* icon = LoadBestIconForRef(ref, signature, 32);

				UnifiedListItem* item = new UnifiedListItem(
					appName.String(),
					parentPath.Path(),
					ref,
					signature,
					icon
				);

				target.emplace_back(appName, item);
			}
		}
	}
	
	void _LoadPreferences(BList* outList) {
		if (!outList)
			return;
		
		BPath prefsPath;
		if (find_directory(B_SYSTEM_PREFERENCES_DIRECTORY, &prefsPath) != B_OK)
			return;
		
		BDirectory dir(prefsPath.Path());
		if (dir.InitCheck() != B_OK)
			return;
		
		_ScanPrefsDirectory(outList, prefsPath.Path());
		
		BPath userPrefsPath;
		if (find_directory(B_USER_PREFERENCES_DIRECTORY, &userPrefsPath) != B_OK)
			return;
		
		BDirectory userDir(userPrefsPath.Path());
		if (userDir.InitCheck() != B_OK)
			return;
		
		_ScanPrefsDirectory(outList, userPrefsPath.Path());

	}
	
	void _ApplyFilter(const BString& filter) {
		if (filter == fLastFilterApplied && fCurrentView == fLastViewApplied)
			return;

		fLastFilterApplied = filter;
		fLastViewApplied = fCurrentView;

		fMainList->MakeEmpty();

		BString filterTooltip = B_TRANSLATE("Type to filter.");

		if (!filter.IsEmpty()) {
			fMainList->SetEmptyMessage(B_TRANSLATE("No matches"));
		} else {
			fMainList->SetEmptyMessage(B_TRANSLATE("<empty>"));
		}

		
		filterTooltip << B_TRANSLATE("\nUse:\narrow keys to move through the list;\nENTER to launch;\nF10 to open the menu.");
		
		fFilter->SetToolTip(filterTooltip);

		switch (fCurrentView) {
			case kShowApps:
			{
				for (auto& pair : fAllAppsMaster) {
					UnifiedListItem* item = pair.second;
					if (filter.IsEmpty() ||
						item->Name().IFindFirst(filter) >= 0 ||
						item->Path().IFindFirst(filter) >= 0) {
						item->SetUnrelated(false);
						fMainList->AddItem(item);
					}
				}
				break;
			}

			case kShowDemos:
			{
				for (auto& pair : fAllDemosMaster) {
					UnifiedListItem* item = pair.second;
					if (filter.IsEmpty() ||
						item->Name().IFindFirst(filter) >= 0 ||
						item->Path().IFindFirst(filter) >= 0) {
						item->SetUnrelated(false);
						fMainList->AddItem(item);
					}
				}
				break;
			}

			case kShowPrefs:
			{
				BList temp;
				_LoadPreferences(&temp);
				for (int32 i = 0; i < temp.CountItems(); i++) {
					UnifiedListItem* item = (UnifiedListItem*)temp.ItemAt(i);
					if (filter.IsEmpty() ||
						item->Name().IFindFirst(filter) >= 0 ||
						item->Path().IFindFirst(filter) >= 0) {
						item->SetUnrelated(false);
						fMainList->AddItem(item);
					} else {
						delete item;
					}
				}
				
				break;
			}
			
			case kShowFavorites:
			{
				BList temp;
				_LoadFavorites(&temp);
				
				for (int32 i = 0; i < temp.CountItems(); i++) {
					UnifiedListItem* item = (UnifiedListItem*)temp.ItemAt(i);
					if (filter.IsEmpty() ||
						item->Name().IFindFirst(filter) >= 0 ||
						item->Path().IFindFirst(filter) >= 0) {
						item->SetUnrelated(false);
						fMainList->AddItem(item);
					} else {
						delete item;
					}
				}
				
				if (fMainList->CountItems() > 0) {
					fMainList->Select(0);
					fMainList->ScrollToSelection();
				} else if (filter.Length() >= 3) {
					for (auto& pair : fAllAppsMaster) {
						UnifiedListItem* item = pair.second;
						if (filter.IsEmpty() ||
							item->Name().IFindFirst(filter) >= 0 ||
							item->Path().IFindFirst(filter) >= 0) {
							item->SetUnrelated(true);
							fMainList->AddItem(item);
						}
					}
				} else {
					fNavStrip->InvokeButton(0);
				}
				
				break;
			}
			case kShowRecentApps:
			case kShowRecentDocs:
			{
				BList temp;

				switch (fCurrentView) {
					case kShowRecentApps:
						_LoadRecentApps(&temp);
						break;
					case kShowRecentDocs:
						_LoadRecentDocs(&temp);
						break;
					case kShowFavorites:
						_LoadFavorites(&temp);
						break;
					default:
						break;
				}

				for (int32 i = 0; i < temp.CountItems(); i++) {
					UnifiedListItem* item = (UnifiedListItem*)temp.ItemAt(i);
					if (filter.IsEmpty() ||
						item->Name().IFindFirst(filter) >= 0 ||
						item->Path().IFindFirst(filter) >= 0) {
						item->SetUnrelated(false);
						fMainList->AddItem(item);
					} else {
						delete item;
					}
				}
				
				if (fMainList->CountItems() > 0) {
					fMainList->Select(0);
					fMainList->ScrollToSelection();
				}

				break;
			}
		}

		if (fMainList->CountItems() > 0) {
			fMainList->Select(0);
			fMainList->ScrollToSelection();
		}
	}
	  
	void _LoadRecentApps(BList* outList) {
		if (!outList)
			return;

		BMessage list;
		be_roster->GetRecentApps(&list, 10);

		int32 count = 0;
		list.GetInfo("refs", NULL, &count);

		for (int32 i = 0; i < count; i++) {
			entry_ref ref;
			if (list.FindRef("refs", i, &ref) == B_OK) {
				BEntry entry(&ref, true);
				if (entry.Exists()) {
					BString signature;
					BFile f(&ref, B_READ_ONLY);
					if (f.InitCheck() == B_OK) {
						BAppFileInfo afi(&f);
						char sig[B_MIME_TYPE_LENGTH];
						if (afi.GetSignature(sig) == B_OK)
							signature = sig;
					}

					BString label = _GetAppName(signature.String(), ref);

					BPath path;
					entry.GetPath(&path);
					BPath parentPath;
					path.GetParent(&parentPath);

					BBitmap* icon = LoadBestIconForRef(ref, signature.String(), 32);

					UnifiedListItem* item = new UnifiedListItem(
						label.String(),
						parentPath.Path(),
						ref,
						signature.String(),
						icon
					);

					outList->AddItem(item);
				}
			}
		}
	}
	
	void _LoadRecentDocs(BList* outList) {
		if (!outList)
			return;

		BMessage list;
		be_roster->GetRecentDocuments(&list, 10);

		int32 count = 0;
		list.GetInfo("refs", NULL, &count);

		for (int32 i = 0; i < count; i++) {
			entry_ref ref;
			if (list.FindRef("refs", i, &ref) == B_OK) {
				BEntry entry(&ref, true);
				if (entry.Exists()) {
					BPath path;
					entry.GetPath(&path);
					BPath parentPath;
					path.GetParent(&parentPath);

					BBitmap* icon = LoadBestIconForRef(ref, NULL, 32);

					UnifiedListItem* item = new UnifiedListItem(
						ref.name,
						parentPath.Path(),
						ref,
						"",
						icon
					);
					outList->AddItem(item);
				}
			}
		}
	}
	
	void _ScanPrefsDirectory(BList* outList, const char* dirPath, int depth = 0) {
		BDirectory dir(dirPath);
		if (dir.InitCheck() != B_OK)
			return;

		BEntry entry;
		while (dir.GetNextEntry(&entry, false) == B_OK) {
			entry_ref ref;
			if (entry.GetRef(&ref) != B_OK)
				continue;
				
			BPath symlinkPath;
			entry.GetPath(&symlinkPath);

			BEntry target(&ref, true);
			if (target.InitCheck() != B_OK || !target.Exists())
				continue;

			entry_ref targetRef;
			if (target.GetRef(&targetRef) != B_OK)
				continue;

			BPath path;
			target.GetPath(&path);
			BPath parentPath;
			path.GetParent(&parentPath);

			BNode node(&target);
			BNodeInfo nodeInfo(&node);
			char mimeType[B_MIME_TYPE_LENGTH] = {};

			BString signature;
			BString name = targetRef.name;
			BBitmap* icon = nullptr;

			if (nodeInfo.GetType(mimeType) == B_OK) {
				if (strstr(mimeType, "application/x-vnd.") == mimeType) {
					BFile f(&targetRef, B_READ_ONLY);
					BAppFileInfo appInfo(&f);
					char sig[B_MIME_TYPE_LENGTH];
					if (appInfo.GetSignature(sig) == B_OK) {
						signature = sig;
						name = _GetAppName(sig, targetRef);
					}
				}
				icon = LoadBestIconForRef(targetRef, signature.String(), 32);
			}

			if (!icon)
				icon = LoadBestIconForRef(targetRef, nullptr, 32);

			UnifiedListItem* item = new UnifiedListItem(
				name.String(),
				parentPath.Path(),
				targetRef,
				signature.String(),
				icon,
				symlinkPath.Path()
			);
			outList->AddItem(item);
		}
	}
	
	void _LoadFavorites(BList* outList) {
		if (!outList)
			return;

		
		BPath favPath;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &favPath) != B_OK)
			return;

		favPath.Append("deskbar/menu/Favorites");
		BDirectory dir(favPath.Path());
		if (dir.InitCheck() != B_OK)
			return;

		BEntry entry;
		while (dir.GetNextEntry(&entry, false) == B_OK) {
			entry_ref ref;
			if (entry.GetRef(&ref) != B_OK)
				continue;
				
			BPath symlinkPath;
			entry.GetPath(&symlinkPath);

			BEntry target(&ref, true);
			if (target.InitCheck() != B_OK || !target.Exists())
				continue;

			entry_ref targetRef;
			if (target.GetRef(&targetRef) != B_OK)
				continue;

			BPath path;
			target.GetPath(&path);
			BPath parentPath;
			path.GetParent(&parentPath);

			BNode node(&target);
			BNodeInfo nodeInfo(&node);
			char mimeType[B_MIME_TYPE_LENGTH] = {};

			BString signature;
			BString name = targetRef.name;
			BBitmap* icon = nullptr;

			if (nodeInfo.GetType(mimeType) == B_OK) {
				if (strstr(mimeType, "application/x-vnd.") == mimeType) {
					BFile f(&targetRef, B_READ_ONLY);
					BAppFileInfo appInfo(&f);
					char sig[B_MIME_TYPE_LENGTH];
					if (appInfo.GetSignature(sig) == B_OK) {
						signature = sig;
						name = _GetAppName(sig, targetRef);
					}
				}
				icon = LoadBestIconForRef(targetRef, signature.String(), 32);
			}

			if (!icon)
				icon = LoadBestIconForRef(targetRef, nullptr, 32);

			UnifiedListItem* item = new UnifiedListItem(
				name.String(),
				parentPath.Path(),
				targetRef,
				signature.String(),
				icon,
				symlinkPath.Path()
			);

			outList->AddItem(item);
		}
	}
	
	void _OpenInfoOnSelected() {
		int32 index = fMainList->CurrentSelection();
		if (index >= 0) {
			auto* item = dynamic_cast<UnifiedListItem*>(fMainList->ItemAt(index));
			if (item) {
				BPath fullPath(&item->Ref());
				OpenInfo(fullPath.Path());
			}
		}
	}
		
	void _LaunchSelectedItem() {
		int32 index = fMainList->CurrentSelection();
		if (index >= 0) {
			UnifiedListItem* item = dynamic_cast<UnifiedListItem*>(fMainList->ItemAt(index));
			if (item) {
				BEntry entry(&item->Ref(), true);
				if (entry.Exists()) {
					if (entry.IsDirectory()) {
						BMessenger tracker("application/x-vnd.Be-TRAK");
						if (tracker.IsValid()) {
							BMessage openMsg(B_REFS_RECEIVED);
							openMsg.AddRef("refs", &item->Ref());
							tracker.SendMessage(&openMsg);
							PostMessage(kRaiseQuit); //B_QUIT_REQUESTED);
						}
					} else {
						if (!item->Signature().IsEmpty()) {
							be_roster->Launch(item->Signature().String());
							PostMessage(kRaiseQuit); //B_QUIT_REQUESTED);
						} else {
							BNode node(&item->Ref());
							if (node.InitCheck() == B_OK) {
								BNodeInfo nodeInfo(&node);
								char mimeType[B_MIME_TYPE_LENGTH];
								if (nodeInfo.GetType(mimeType) == B_OK) {
									if (strcmp(mimeType, "application/x-vnd.Be-elfexecutable") == 0 ||
										strstr(mimeType, "application/x-vnd.") == mimeType) {
										be_roster->Launch(&item->Ref());
									} else {
										be_roster->Launch(&item->Ref());
									}
								} else {
									be_roster->Launch(&item->Ref());
								}
								PostMessage(kRaiseQuit); //B_QUIT_REQUESTED);
							}
						}
					}
				}
			}
		}
	}
	
	void _ShowContextMenu(BPoint where, int32 index) {
		UnifiedListItem* item = dynamic_cast<UnifiedListItem*>(fMainList->ItemAt(index));
		if (!item) return;
		
		BPopUpMenu* menu = new BPopUpMenu("context_menu", false, false);
		
		menu->AddItem(new BMenuItem(B_TRANSLATE("Launch"), new BMessage(kMsgLaunch)));
		
		BMessage* showMsg = new BMessage(kMsgRevealInTracker);
		showMsg->AddRef("refs", &item->Ref());
		menu->AddItem(new BMenuItem(B_TRANSLATE("Reveal in Tracker"), showMsg , 'R'));
		
		BMessage* infoMsg = new BMessage(kMsgGetInfo);
		infoMsg->AddRef("refs", &item->Ref());
		menu->AddItem(new BMenuItem(B_TRANSLATE("Get Info"), infoMsg , 'I'));
		
		bool isUnrelated=false;
		if (item->IsUnrelated()) isUnrelated = true;
		
		if (isUnrelated || fCurrentView != kShowFavorites) { //fUnrelated
			menu->AddSeparatorItem();

			BMessage* addFavMsg = new BMessage(kMsgAddFavorite);
			addFavMsg->AddRef("refs", &item->Ref());
			menu->AddItem(new BMenuItem(B_TRANSLATE("Add to Favorites"), addFavMsg));
		}

		if (fCurrentView == kShowFavorites && !item->SymlinkPath().IsEmpty()) {
			menu->AddSeparatorItem();
			BMessage* removeMsg = new BMessage(kMsgRemoveItem);
			removeMsg->AddString("symlink_path", item->SymlinkPath());
			removeMsg->AddInt32("index", index);
			menu->AddItem(new BMenuItem(B_TRANSLATE("Remove"), removeMsg, B_DELETE));
		}
		
		menu->SetTargetForItems(this);
		menu->Go(fMainList->ConvertToScreen(where), true, false, true);
	}
	
   
	static bool _CompareItems(const UnifiedListItem* a, const UnifiedListItem* b) {

		int cmp = strcasecmp(a->MimeType().String(), b->MimeType().String());
		if (cmp != 0)
			return cmp < 0;
		

		return strcasecmp(a->Name().String(), b->Name().String()) < 0;
	}

	void _InsertSortedItem(UnifiedListItem* item) {
		int32 insertIndex = fMainList->CountItems();
		for (int32 j = 0; j < fMainList->CountItems(); j++) {
			auto* existing = dynamic_cast<UnifiedListItem*>(fMainList->ItemAt(j));
			if (existing && _CompareItems(item, existing)) {
				insertIndex = j;
				break;
			}
		}
		fMainList->AddItem(item, insertIndex);
	}

	BString _GetSignature(const entry_ref& ref) {
		BString sig;
		BFile f(&ref, B_READ_ONLY);
		if (f.InitCheck() == B_OK) {
			BAppFileInfo afi(&f);
			char s[B_MIME_TYPE_LENGTH];
			if (afi.GetSignature(s) == B_OK)
				sig = s;
		}
		return sig;
	}
	
	BString _GetAppName(const char* signature, const entry_ref& ref) {
		// Try localized file name first
		if (BLocaleRoster::Default()->IsFilesystemTranslationPreferred()) {
			BString localizedName;
			if (BLocaleRoster::Default()->GetLocalizedFileName(
					localizedName, ref) == B_OK && localizedName.Length() > 0)
				return localizedName;
		}
		// Fall back to MIME short description, then file name
		BString label = ref.name;
		if (signature && signature[0]) {
			BMimeType mt(signature);
			if (mt.IsInstalled()) {
				char shortDesc[B_MIME_TYPE_LENGTH];
				if (mt.GetShortDescription(shortDesc) == B_OK && shortDesc[0] != '\0')
					label = shortDesc;
			}
		}
		return label;
	}
	
	void _RevealInTrackerOnSelected() {
		int32 index = fMainList->CurrentSelection();
		if (index >= 0) {
			auto* item = dynamic_cast<UnifiedListItem*>(fMainList->ItemAt(index));
			if (item) {
				RevealInTracker(item->Ref());
			}
		}
	}
	
	void DispatchMessage(BMessage* message, BHandler* target) override {
		if (message->what == B_KEY_DOWN) {
			const char* bytes;
			if (message->FindString("bytes", &bytes) == B_OK) {
				// Multi-GPU: a standalone, on-demand launcher (unlike the
				// original, summoned-from-Deskbar v1, which only ever
				// closed via the activate/deactivate timer) needs its own
				// explicit "dismiss" key, regardless of which control
				// currently has focus -- standard launcher/popup
				// convention. First press clears an active filter (same
				// as before); a second press, or a first press with an
				// already-empty filter, closes the window.
				if (bytes[0] == B_ESCAPE) {
					if (fFilter->Text() != NULL && fFilter->Text()[0] != '\0') {
						fFilter->SetText("");
						_ApplyFilter("");
					} else {
						PostMessage(B_QUIT_REQUESTED);
					}
					return;
				}

				if (fFilter->TextView()->IsFocus()) {
					bool handled = false;

					switch (bytes[0]) {
						case B_ENTER: {
							int32 selected = fMainList->CurrentSelection();
							if (selected < 0 && fMainList->CountItems() > 0)
								selected = 0;

							if (selected >= 0) {
								fMainList->Select(selected);
								_LaunchSelectedItem();
							}
							handled = true;
							break;
						}

						case B_DOWN_ARROW: {
							int32 current = fMainList->CurrentSelection();
							int32 count = fMainList->CountItems();

							if (count > 0) {
								if (current < 0)
									fMainList->Select(0);
								else if (current < count - 1)
									fMainList->Select(current + 1);

								fMainList->ScrollToSelection();
							}
							handled = true;
							break;
						}

						case B_UP_ARROW: {
							int32 current = fMainList->CurrentSelection();
							if (current > 0) {
								fMainList->Select(current - 1);
								fMainList->ScrollToSelection();
							}
							handled = true;
							break;
						}
						
						case B_PAGE_UP:
						{
							if (fMainList->CountItems() > 0) {
								fMainList->Select(0);
								fMainList->ScrollToSelection();
							}
							handled = true;
							break;
						}
						
						case B_PAGE_DOWN:
						{
							int32 count = fMainList->CountItems();
							if (count > 0) {
								fMainList->Select(count - 1);
								fMainList->ScrollToSelection();
							}
							handled = true;
							break;
						}

						case B_FUNCTION_KEY:
						{
							int32 key;
							if (message->FindInt32("key", &key) == B_OK && key == B_F10_KEY) {
								int32 selected = fMainList->CurrentSelection();
								if (selected >= 0) {
									BRect itemRect = fMainList->ItemFrame(selected);
									BPoint where(itemRect.left + 10, itemRect.bottom);

									BMessage contextMsg(kMsgOpenMenu);
									contextMsg.AddPoint("where", where);
									contextMsg.AddInt32("index", selected);
									PostMessage(&contextMsg);
								}
								handled = true;
								break;
							}
						}
					}

					if (handled) 
						return;
				}
			}
		}
		
		int32 modifiers = 0;
		if (message->FindInt32("modifiers", &modifiers) == B_OK) {
			const char* bytes;
			if (message->FindString("bytes", &bytes) == B_OK) {
				if ((modifiers & B_COMMAND_KEY) != 0) {
					switch (bytes[0]) {
						case 'a': case 'A':
							PostMessage(kShowApps);
							return;

						case 'd': case 'D':
							PostMessage(kShowDemos);
							return;

						case 's': case 'S':
							PostMessage(kShowFavorites);
							return;

						case 'p': case 'P':
							PostMessage(kShowPrefs);
							return;

						case 'j': case 'J':
							PostMessage(kShowRecentApps);
							return;

						case 'k': case 'K':
							PostMessage(kShowRecentDocs);
							return;

						case 'i': case 'I':
							_OpenInfoOnSelected();
							return;

						case 'r': case 'R':
							_RevealInTrackerOnSelected();
							return;
					}
				}
			}
		}

		BWindow::DispatchMessage(message, target);
	}
};

// -------------------------------------------------------------
// App
// -------------------------------------------------------------

// Multi-GPU: always launched on demand by a specific GPU's own
// SurrogateDeskbar (src/apps/surrogatedeskbar), never at boot and never
// shared across screens -- see SurrogateDeskbarWindow::_LaunchSpielBarLite().
// A distinct runtime signature per GPU (built in main(), below) so the
// registrar never treats a second screen's instance as "already
// running"; a *repeated* launch for the SAME screen is instead caught by
// SurrogateDeskbarWindow itself (it checks whether this exact signature
// is already live before ever calling Launch() again) and turned into a
// B_SILENT_RELAUNCH, handled here by just activating the existing window.
class DeskbarApp : public BApplication {
public:
	DeskbarApp(const char* signature, int32 screenIndex, bool hasAnchor,
		float anchorLeft, float anchorTop)
		:
		BApplication(signature),
		fScreenIndex(screenIndex),
		fHasAnchor(hasAnchor),
		fAnchorLeft(anchorLeft),
		fAnchorTop(anchorTop),
		fWindow(NULL)
	{
	}

	void ReadyToRun() override {
		fWindow = new DeskbarWindow(fScreenIndex, fHasAnchor, fAnchorLeft,
			fAnchorTop);
		fWindow->Show();
	}

	void MessageReceived(BMessage* message) override {
		if (message->what == B_SILENT_RELAUNCH) {
			if (fWindow != NULL)
				fWindow->Activate();
			return;
		}
		BApplication::MessageReceived(message);
	}

private:
	int32 fScreenIndex;
	bool fHasAnchor;
	float fAnchorLeft;
	float fAnchorTop;
	DeskbarWindow* fWindow;
};


int main(int argc, char** argv) {
	int32 screenIndex = -1;
	bool hasAnchor = false;
	float anchorLeft = 0;
	float anchorTop = 0;
	for (int32 i = 1; i < argc; i++) {
		if (strncmp(argv[i], "--gpu=", 6) == 0) {
			screenIndex = atol(argv[i] + 6);
		} else if (strncmp(argv[i], "--anchor-left=", 14) == 0) {
			anchorLeft = atof(argv[i] + 14);
			hasAnchor = true;
		} else if (strncmp(argv[i], "--anchor-top=", 13) == 0) {
			anchorTop = atof(argv[i] + 13);
			hasAnchor = true;
		}
	}

	if (screenIndex < 0) {
		fprintf(stderr,
			"SpielBarLite: missing required --gpu=<screen index> argument "
			"(this app is only ever launched by SurrogateDeskbar)\n");
		return 1;
	}

	BString signature("application/x-vnd.Haiku-SpielBarLite-gpu");
	signature << screenIndex;

	DeskbarApp app(signature.String(), screenIndex, hasAnchor, anchorLeft,
		anchorTop);
	app.Run();
	return 0;
}
