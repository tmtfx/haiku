/*
 * Copyright 2026, Haiku.
 * Distributed under the terms of the MIT License.
 */
#ifndef GPU_SETTINGS_VIEW_H
#define GPU_SETTINGS_VIEW_H


#include <String.h>
#include <View.h>
#include <edid.h>

#include "ScreenMode.h"


class BBox;
class BButton;
class BCheckBox;
class BFilePanel;
class BMenuField;
class BMenuItem;
class BPopUpMenu;
class BSlider;
class BStringView;
class MonitorView;
class ScreenSettings;


// Per-GPU tab content for the Screen preflet's secondary cards (every
// screen index other than the primary's, which is always 0 -- see
// ScreenManager::_ReorderForPrimary()). Full parity with ScreenWindow's
// own tab for resolution/color depth/refresh rate (staged via fSelected,
// committed by Apply with the same AlertWindow confirm-or-revert
// countdown) and animated cursor controls; deliberately still does not
// replicate combine/swap/laptop-panel/TV-standard, which are rare,
// legacy multi-head features not worth duplicating here yet. Hardware
// cursor/2D acceleration/debug stay "apply immediately" checkboxes,
// exactly like on the primary's own tab.
class GPUSettingsView : public BView {
public:
							GPUSettingsView(const char* name, BWindow* window,
								int32 screenIndex, ScreenSettings* settings);
	virtual					~GPUSettingsView();

	virtual	void			AttachedToWindow();
	virtual	void			MessageReceived(BMessage* message);

private:
			void			_BuildResolutionMenu();
			void			_RefreshResolutionMenu();
			void			_PopulateResolutionMenu();
			void			_BuildSupportedColorSpaces();
			void			_CheckColorMenu();
			void			_CheckRefreshMenu();
			void			_UpdateRefreshControl();
			void			_UpdateColorLabel();
			void			_UpdateControls();
			void			_CheckApplyEnabled();
			void			_Apply();
			void			_DumpEDID(const entry_ref* dirRef,
								const char* name);
			void			_LoadEDID(const entry_ref* ref);
			bool			_QueryHasEDID() const;
			void			_RefreshEdidGatedControls();
			void			_OfferToSaveStableEdid(const edid1_info& edid);
			void			_SetEdidUnset(bool unset);
			void			_UpdateMonitor();
			// Which workspace this screen is actually showing right now
			// (Screen::DisplayedWorkspace(), via the 'gdws' message) --
			// -1 if unavailable/not assigned a row, meaning "fall back to
			// the caller's globally-focused workspace" (ScreenMode's own
			// default).
			int32			_DisplayedWorkspace() const;
			// Every workspace index belonging to this screen's own row,
			// as a bitmask (Desktop::WorkspacesForScreen(), via the
			// 'wkfs' message) -- what "All workspaces" loops over, never
			// another GPU's workspaces.
			uint32			_WorkspacesForThisScreen() const;

			BWindow*		fWindow;
			int32			fScreenIndex;
			BString			fBdf;
			// The key ScreenSettings' per-GPU preferences persist under --
			// fBdf if resolvable, else a fallback "idx<N>" (a card with no
			// resolvable PCI location still needs *some* stable-within-
			// the-session key). Deliberately not the same thing as fBdf
			// alone, since fBdf can be empty.
			BString			fScreenKey;
			ScreenSettings*	fSettings;
			ScreenMode		fScreenMode;
			ScreenMode		fUndoScreenMode;
				// separate checkpoint instance for the Apply-time
				// AlertWindow countdown, same split ScreenWindow uses --
				// decoupled from fScreenMode's own mode-list/original-mode
				// bookkeeping.

			screen_mode		fActive, fSelected;
				// screen mode for this screen's own displayed workspace;
				// fSelected is what the resolution/color/refresh controls
				// stage, fActive is what's actually applied right now.

			uint32			fSupportedColorSpaces;
			BMenuItem*		fUserSelectedColorSpace;

			// Hardware capability (fixed at construction -- these never
			// change at runtime): whether the accelerant exposes the
			// hooks at all. Combined with the dynamic EDID-presence
			// check (_QueryHasEDID(), re-checked after Load/Unset EDID)
			// to decide each control's actual enabled state.
			bool			fHasSetCursorBitmap;
			bool			fHas2DAcceleration;
			bool			fHasCursorAnimationCapability;

			BBox*			fScreenBox;
			BBox*			fControlsBox;
			BStringView*	fDeviceInfo;
			MonitorView*	fMonitorView;

			// "All workspaces" vs "Current workspace" for this screen's
			// own row -- same BBox-label idiom as the primary's own tab
			// (ScreenWindow.cpp's fAllWorkspacesItem).
			BMenuItem*		fAllWorkspacesItem;

			BPopUpMenu*		fResolutionMenu;
			BMenuField*		fResolutionField;
			BPopUpMenu*		fColorsMenu;
			BMenuField*		fColorsField;
			BPopUpMenu*		fRefreshMenu;
			BMenuField*		fRefreshField;
			BMenuItem*		fOtherRefresh;

			BSlider*		fBrightnessSlider;
			BCheckBox*		fHardwareCursorCheckbox;
			BCheckBox*		fCursorAnimationCheckbox;
			BSlider*		fCursorAnimationSpeedSlider;
			BSlider*		fCursorAnimationIdleSlider;
			BCheckBox*		f2DAccelerationCheckbox;
			BCheckBox*		f2DDebugCheckbox;

			BButton*		fApplyButton;

			BButton*		fDumpEDIDButton;
			BButton*		fLoadEDIDButton;
			BButton*		fUnsetEDIDButton;
			BFilePanel*		fDumpFilePanel;
			BFilePanel*		fLoadFilePanel;
};

#endif	/* GPU_SETTINGS_VIEW_H */
