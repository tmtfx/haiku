/*
 * Copyright 2001-2006, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Rafael Romo
 *		Stefano Ceccherini (burton666@libero.it)
 */
#ifndef CONSTANTS_H
#define CONSTANTS_H


#include <ScreenDefs.h>
#include <SupportDefs.h>


// Messages
static const uint32 WORKSPACE_CHECK_MSG = 'wchk';
static const uint32 BUTTON_LAUNCH_BACKGROUNDS_MSG = 'blbk';
static const uint32 BUTTON_DEFAULTS_MSG = 'bdef';
static const uint32 BUTTON_REVERT_MSG = 'brev';
static const uint32 BUTTON_APPLY_MSG = 'bapl';
static const uint32 BUTTON_DONE_MSG = 'bdon';
static const uint32 BUTTON_KEEP_MSG = 'bkep';
static const uint32 BUTTON_UNDO_MSG = 'bund';
static const uint32 BUTTON_DUMP_EDID_MSG = 'dmpE';
static const uint32 BUTTON_LOAD_EDID_MSG = 'lodE';
static const uint32 BUTTON_UNSET_EDID_MSG = 'unsE';
static const uint32 MOVE_GPU_UP_MSG = 'mgpu';
static const uint32 MOVE_GPU_DOWN_MSG = 'mgpd';
static const uint32 POP_RESOLUTION_MSG = 'pres';
static const uint32 POP_COLORS_MSG = 'pclr';
static const uint32 POP_REFRESH_MSG = 'prfr';
static const uint32 POP_OTHER_REFRESH_MSG = 'porf';
static const uint32 POP_COMBINE_DISPLAYS_MSG = 'pcdi';
static const uint32 POP_SWAP_DISPLAYS_MSG = 'psdi';
static const uint32 POP_USE_LAPTOP_PANEL_MSG = 'pulp';
static const uint32 POP_TV_STANDARD_MSG = 'ptvs';
//static const uint32 UPDATE_DESKTOP_COLOR_MSG = 'udsc';
	// This is now defined in headers/private/preferences/ScreenDefs.h
static const uint32 UPDATE_DESKTOP_MSG = 'udsk';
static const uint32 SLIDER_MODIFICATION_MSG = 'sldm';
static const uint32 SLIDER_INVOKE_MSG = 'sldi';
static const uint32 SLIDER_BRIGHTNESS_MSG = 'brig';
static const uint32 SET_CUSTOM_REFRESH_MSG = 'scrf';
static const uint32 DIM_COUNT_MSG = 'scrf';
static const uint32 MAKE_INITIAL_MSG = 'mkin';
static const uint32 kMsgWorkspaceLayoutChanged = 'wslc';
static const uint32 kMsgWorkspaceColumnsChanged = 'wscc';
static const uint32 kMsgWorkspaceRowsChanged = 'wsrc';
static const uint32 TOGGLE_HARDWARE_CURSOR_MSG = 'thcr';
static const uint32 TOGGLE_CURSOR_ANIMATION_MSG = 'tcan';
static const uint32 SLIDER_CURSOR_ANIMATION_SPEED_MSG = 'scas';
static const uint32 SLIDER_CURSOR_ANIMATION_IDLE_MSG = 'scai';
static const uint32 TOGGLE_2D_ACCELERATION_MSG = 't2da';
static const uint32 TOGGLE_2D_DEBUG_MSG = 't2db';
static const uint32 TOGGLE_2D_COMPOSITOR_MSG = 't2dc';
// Sent by a secondary GPUSettingsView to ScreenWindow whenever something
// that affects ScreenWindow::_AllActiveGpusHaveHardwareCursor()'s result
// changed on that tab (hardware cursor toggled, or EDID assigned/unset --
// the latter changes whether that GPU even counts as "active"), so the
// "Enable 2D compositor" checkbox -- which lives on ScreenWindow's own
// Workspaces tab -- gets re-gated even though its own tab never changed.
static const uint32 GPU_HW_CURSOR_CHANGED_MSG = 'ghcc';

// Constants
extern const char* kBackgroundsSignature;

static const int32 gMinRefresh = 45;	// This is the minimum selectable refresh
static const int32 gMaxRefresh = 140;	// This is the maximum selectable refresh

#endif	/* CONSTANTS_H */
