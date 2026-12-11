/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PROCESS_MENU_H
#define PROCESS_MENU_H


#include <Point.h>
#include <Rect.h>


class BHandler;
class BMessage;


// Reuses ProcessController's menu classes (TeamBarMenu, MemoryBarMenu,
// QuitMenu, ...) to show the same process/CPU/memory management menu from
// Deskbar's Processor chip, without needing ProcessController installed or
// running.

void			InitProcessMenuGlobals();

// Spawns a thread that builds and tracks the popup menu (same pattern as
// ProcessController::MouseDown()/thread_popup()); a no-op if one is already
// open. "target" becomes the handler the menu's items are targeted at - it
// must be attached to a BLooper and handle the messages described in
// HandleProcessMenuMessage().
void			ShowProcessMenu(BHandler* target, BPoint where,
					BRect clickToOpenRect, bool openAbove);

// Call from DetachedFromWindow() so a still-open popup's thread doesn't
// outlive the view.
void			WaitForProcessMenuThread();

// Handles the messages sent by the reused menu classes and by the
// CPU on/off, Scheduler mode, and New Terminal items ShowProcessMenu()
// builds itself. Returns false if the message wasn't one of these.
bool			HandleProcessMenuMessage(BMessage* message);


#endif	// PROCESS_MENU_H
