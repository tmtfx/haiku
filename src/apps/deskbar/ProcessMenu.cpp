/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ProcessMenu.h"

#include <stdio.h>
#include <string.h>

#include <Alert.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <Font.h>
#include <InterfaceDefs.h>
#include <MenuItem.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <String.h>

#include <scheduler.h>
#include <StringForSize.h>
#include <syscalls.h>

// Relative paths on purpose, instead of a Deskbar-wide SubDirHdrs for
// src/apps/processcontroller: that directory has its own Utilities.h, which
// collides with Tracker's (needed by DeskbarMenu.cpp) and made the wrong
// one win when both were on the header search path. These files' own
// sibling #includes (e.g. ProcessController.h's "AutoIcon.h") still resolve
// fine on their own, relative to processcontroller's directory.
#include "../processcontroller/Colors.h"
#include "../processcontroller/KernelMemoryBarMenuItem.h"
#include "../processcontroller/MemoryBarMenu.h"
#include "../processcontroller/MemoryBarMenuItem.h"
#include "../processcontroller/ProcessController.h"
#include "../processcontroller/QuitMenu.h"
#include "../processcontroller/TeamBarMenu.h"
#include "../processcontroller/TeamBarMenuItem.h"
#include "../processcontroller/ThreadBarMenu.h"
#include "../processcontroller/Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ProcessController"
	// same context as the reused menu classes, so their strings keep
	// matching whatever catalog is installed for ProcessController


// Same chip colors ProcessController's own DefaultColors()/AttachedToWindow()
// use, kept local since they're not exported from there.
static const rgb_color kKernelBlue = {20, 20, 231, 255};
static const rgb_color kIdleGreen = {110, 190, 110, 255};

static const char* kDebuggerSignature = "application/x-vnd.Haiku-Debugger";
static const char* kTerminalSignature = "application/x-vnd.Haiku-Terminal";

static int32 sPopupFlag = 0;
static thread_id sPopupThreadID = 0;

// Storage for the globals ProcessController.h declares extern - PC itself
// defines these in ProcessController.cpp/PCWorld.cpp, which Deskbar doesn't
// link, so the reused menu classes need their own definitions here.
BHandler* gMenuTarget;
uint32 gCPUcount;
rgb_color gIdleColor;
rgb_color gIdleColorSelected;
rgb_color gKernelColor;
rgb_color gKernelColorSelected;
rgb_color gUserColor;
rgb_color gUserColorSelected;
rgb_color gFrameColor;
rgb_color gFrameColorSelected;
rgb_color gMenuBackColor;
rgb_color gMenuBackColorSelected;
rgb_color gWhiteSelected;
ThreadBarMenu* gCurrentThreadBarMenu;
const char* kSignature = "application/x-vnd.Haiku-ProcessController";
	// only needed because Utilities.cpp's (unused, from here) find_self()
	// references it; same value PCWorld.cpp defines it to


struct ProcessMenuParams {
	BPoint	where;
	BRect	clickToOpenRect;
	bool	openAbove;
	bool	memoryOnly;
};


static void build_and_show_menu(BPoint where, BRect clickToOpenRect,
	bool openAbove);
static void build_and_show_memory_menu(BPoint where, BRect clickToOpenRect);


void
InitProcessMenuGlobals()
{
	system_info info;
	get_system_info(&info);
	gCPUcount = info.cpu_count;

	gIdleColor = kIdleGreen;
	gIdleColorSelected = tint_color(gIdleColor, B_HIGHLIGHT_BACKGROUND_TINT);
	gKernelColor = kKernelBlue;
	gKernelColorSelected = tint_color(gKernelColor, B_HIGHLIGHT_BACKGROUND_TINT);
	gUserColor = tint_color(gKernelColor, B_LIGHTEN_2_TINT);
	gUserColorSelected = tint_color(gUserColor, B_HIGHLIGHT_BACKGROUND_TINT);
	gFrameColor = tint_color(ui_color(B_PANEL_BACKGROUND_COLOR),
		B_HIGHLIGHT_BACKGROUND_TINT);
	gFrameColorSelected = tint_color(gFrameColor, B_HIGHLIGHT_BACKGROUND_TINT);
	gMenuBackColor = ui_color(B_MENU_BACKGROUND_COLOR);
	gMenuBackColorSelected = ui_color(B_MENU_SELECTION_BACKGROUND_COLOR);
	gWhiteSelected = tint_color(kWhite, B_HIGHLIGHT_BACKGROUND_TINT);

	gCurrentThreadBarMenu = NULL;
}


static status_t
process_menu_thread(void* arg)
{
	ProcessMenuParams* params = (ProcessMenuParams*)arg;
	if (params->memoryOnly)
		build_and_show_memory_menu(params->where, params->clickToOpenRect);
	else {
		build_and_show_menu(params->where, params->clickToOpenRect,
			params->openAbove);
	}
	delete params;

	atomic_add(&sPopupFlag, -1);
	sPopupThreadID = 0;
	return B_OK;
}


void
ShowProcessMenu(BHandler* target, BPoint where, BRect clickToOpenRect,
	bool openAbove)
{
	if (atomic_add(&sPopupFlag, 1) > 0) {
		atomic_add(&sPopupFlag, -1);
		return;
	}

	gMenuTarget = target;

	ProcessMenuParams* params = new ProcessMenuParams;
	params->where = where;
	params->clickToOpenRect = clickToOpenRect;
	params->openAbove = openAbove;
	params->memoryOnly = false;

	sPopupThreadID = spawn_thread(process_menu_thread, "Process menu",
		B_URGENT_DISPLAY_PRIORITY, params);
	resume_thread(sPopupThreadID);
}


void
ShowMemoryMenu(BPoint where, BRect clickToOpenRect)
{
	if (atomic_add(&sPopupFlag, 1) > 0) {
		atomic_add(&sPopupFlag, -1);
		return;
	}

	ProcessMenuParams* params = new ProcessMenuParams;
	params->where = where;
	params->clickToOpenRect = clickToOpenRect;
	params->openAbove = false;
	params->memoryOnly = true;

	sPopupThreadID = spawn_thread(process_menu_thread, "Memory menu",
		B_URGENT_DISPLAY_PRIORITY, params);
	resume_thread(sPopupThreadID);
}


void
WaitForProcessMenuThread()
{
	if (sPopupThreadID != 0) {
		status_t result;
		wait_for_thread(sPopupThreadID, &result);
	}
}


static void
build_and_show_menu(BPoint where, BRect clickToOpenRect, bool top)
{
	system_info systemInfo;
	get_system_info(&systemInfo);

	info_pack* infos = new info_pack[systemInfo.used_teams];
	int32 mcookie = 0;
	uint32 m;
	for (m = 0; m < systemInfo.used_teams; m++) {
		infos[m].team_icon = NULL;
		infos[m].team_name[0] = 0;
		infos[m].thread_info = NULL;
		if (get_next_team_info(&mcookie, &infos[m].team_info) == B_OK) {
			infos[m].thread_info
				= new thread_info[infos[m].team_info.thread_count];
			int32 hcookie = 0;
			for (int32 h = 0; h < infos[m].team_info.thread_count; h++) {
				if (get_next_thread_info(infos[m].team_info.team, &hcookie,
						&infos[m].thread_info[h]) != B_OK) {
					infos[m].thread_info[h].thread = -1;
				}
			}
			get_team_name_and_icon(infos[m], true);
		} else {
			systemInfo.used_teams = m;
			infos[m].team_info.team = -1;
		}
	}

	BPopUpMenu* popup = new BPopUpMenu("Process Popup", false, false);
	popup->SetFont(be_plain_font);

	BMenu* quitPopup = new QuitMenu(B_TRANSLATE("Quit an application"), infos,
		systemInfo.used_teams);
	quitPopup->SetFont(be_plain_font);
	popup->AddItem(quitPopup);

#define addtopbottom(x) if (top) popup->AddItem(x); else popup->AddItem(x, 0)

	TeamBarMenu* cpuPopup = new TeamBarMenu(
		B_TRANSLATE("Threads and CPU usage"), infos, systemInfo.used_teams);
	for (m = 0; m < systemInfo.used_teams; m++) {
		if (infos[m].team_info.team >= 0) {
			ThreadBarMenu* teamPopup = new ThreadBarMenu(infos[m].team_name,
				infos[m].team_info.team, infos[m].team_info.thread_count);
			BMessage* killTeam = new BMessage('KlTm');
			killTeam->AddInt32("team", infos[m].team_info.team);
			TeamBarMenuItem* item = new TeamBarMenuItem(teamPopup, killTeam,
				infos[m].team_info.team, infos[m].team_icon, false);
			item->SetTarget(gMenuTarget);
			cpuPopup->AddItem(item);
		}
	}

	addtopbottom(cpuPopup);
	addtopbottom(new BSeparatorItem());

	if (gCPUcount > 1) {
		for (uint32 i = 0; i < gCPUcount; i++) {
			BString itemName;
			itemName.SetToFormat(B_TRANSLATE("Processor %d"), (int)(i + 1));
			BMessage* cpuMessage = new BMessage('CPU ');
			cpuMessage->AddInt32("cpu", (int32)i);
			BMenuItem* item = new BMenuItem(itemName, cpuMessage);
			if (_kern_cpu_enabled(i))
				item->SetMarked(true);
			item->SetTarget(gMenuTarget);
			addtopbottom(item);
		}
		addtopbottom(new BSeparatorItem());
	}

	BMenuItem* schedulerItem = new BMenuItem(B_TRANSLATE("Power saving"),
		new BMessage('Schd'));
	schedulerItem->SetMarked(
		(uint32)get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING);
	schedulerItem->SetTarget(gMenuTarget);
	addtopbottom(schedulerItem);
	addtopbottom(new BSeparatorItem());

	BMenuItem* terminalItem = new BMenuItem(B_TRANSLATE("New Terminal"),
		new BMessage('Term'));
	terminalItem->SetTarget(gMenuTarget);
	addtopbottom(terminalItem);

#undef addtopbottom

	where.x -= 5;
	where.y -= 8;
	popup->Go(where, true, true, clickToOpenRect);

	delete popup;
	for (m = 0; m < systemInfo.used_teams; m++) {
		if (infos[m].team_info.team >= 0) {
			delete[] infos[m].thread_info;
			delete infos[m].team_icon;
		}
	}
	delete[] infos;
}


// Builds the same per-team memory breakdown ShowProcessMenu() used to nest
// under a "Memory usage" submenu, but as the popup's own top level, shown
// from Deskbar's Memory section instead of the chip. The items involved
// (KernelMemoryBarMenuItem, MemoryBarMenuItem) are purely informational -
// they're built the same way ProcessController's own menu construction
// builds them (manual UpdateSituation() call, no target), just added
// directly to a BPopUpMenu instead of to a nested MemoryBarMenu.
static void
build_and_show_memory_menu(BPoint where, BRect clickToOpenRect)
{
	system_info systemInfo;
	get_system_info(&systemInfo);

	info_pack* infos = new info_pack[systemInfo.used_teams];
	int32 mcookie = 0;
	uint32 m;
	for (m = 0; m < systemInfo.used_teams; m++) {
		infos[m].team_icon = NULL;
		infos[m].team_name[0] = 0;
		infos[m].thread_info = NULL;
		if (get_next_team_info(&mcookie, &infos[m].team_info) == B_OK)
			get_team_name_and_icon(infos[m], true);
		else {
			systemInfo.used_teams = m;
			infos[m].team_info.team = -1;
		}
	}

	BPopUpMenu* popup = new BPopUpMenu(B_TRANSLATE("Memory usage"), false,
		false);
	popup->SetFont(be_plain_font);

	// Same text-column width heuristic MemoryBarMenu's constructor computes
	// for its items - gMemoryTextWidth is a shared global, recomputed fresh
	// by whichever menu is built last.
	char buffer[64];
	string_for_size(99999999.9, buffer, sizeof(buffer));
	gMemoryTextWidth = 2 * popup->StringWidth(buffer) + 32;

	popup->AddItem(new KernelMemoryBarMenuItem(systemInfo));

	int64 committedMemory = (int64)systemInfo.used_pages * B_PAGE_SIZE / 1024;
	for (m = 0; m < systemInfo.used_teams; m++) {
		if (infos[m].team_info.team >= 0) {
			MemoryBarMenuItem* memoryItem = new MemoryBarMenuItem(
				infos[m].team_name, infos[m].team_info.team,
				infos[m].team_icon, false, NULL);
			popup->AddItem(memoryItem);
			memoryItem->UpdateSituation(committedMemory);
		}
	}

	where.x -= 5;
	where.y -= 8;
	popup->Go(where, true, true, clickToOpenRect);

	delete popup;
	for (m = 0; m < systemInfo.used_teams; m++) {
		if (infos[m].team_info.team >= 0)
			delete infos[m].team_icon;
	}
	delete[] infos;
}


static status_t
thread_quit_application(void* arg)
{
	BMessenger messenger(NULL, (addr_t)arg);
	messenger.SendMessage(B_QUIT_REQUESTED);
	return B_OK;
}


static void
launch_debugger(team_id team, thread_id thread)
{
	char paramString[16];
	char idString[16];
	strlcpy(paramString, thread > 0 ? "--thread" : "--team",
		sizeof(paramString));
	snprintf(idString, sizeof(idString), "%" B_PRId32,
		thread > 0 ? thread : team);

	const char* argv[] = {paramString, idString, NULL};
	be_roster->Launch(kDebuggerSignature, 2, argv);
}


bool
HandleProcessMenuMessage(BMessage* message)
{
	switch (message->what) {
		case 'QtTm':
		{
			team_id team;
			if (message->FindInt32("team", &team) == B_OK) {
				resume_thread(spawn_thread(thread_quit_application,
					B_TRANSLATE("Quit application"), B_NORMAL_PRIORITY,
					(void*)(addr_t)team));
			}
			return true;
		}

		case 'KlTm':
		{
			team_id team;
			if (message->FindInt32("team", &team) != B_OK)
				return true;

			info_pack infos;
			BAlert* alert;
			if (get_team_info(team, &infos.team_info) == B_OK) {
				get_team_name_and_icon(infos);
				BString question;
				question.SetToFormat(
					B_TRANSLATE("What do you want to do with the team \"%s\"?"),
					infos.team_name);
				alert = new BAlert(B_TRANSLATE("Please confirm"), question,
					B_TRANSLATE("Cancel"), B_TRANSLATE("Debug this team!"),
					B_TRANSLATE("Kill this team!"), B_WIDTH_AS_USUAL,
					B_STOP_ALERT);
				alert->SetShortcut(0, B_ESCAPE);
				alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
				switch (alert->Go()) {
					case 1:
						launch_debugger(team, -1);
						break;
					case 2:
						kill_team(team);
						break;
					default:
						break;
				}
			} else {
				alert = new BAlert(B_TRANSLATE("Info"),
					B_TRANSLATE("This team is already gone" B_UTF8_ELLIPSIS),
					B_TRANSLATE("Ok!"), NULL, NULL, B_WIDTH_AS_USUAL,
					B_STOP_ALERT);
				alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
				alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
				alert->Go();
			}
			return true;
		}

		case 'KlTh':
		{
			thread_id thread;
			if (message->FindInt32("thread", &thread) != B_OK)
				return true;

			thread_info threadInfo;
			BAlert* alert;
			if (get_thread_info(thread, &threadInfo) == B_OK) {
				BString question;
				question.SetToFormat(
					B_TRANSLATE("Are you sure you want to kill the thread "
						"\"%s\"?"), threadInfo.name);
				alert = new BAlert(B_TRANSLATE("Please confirm"), question,
					B_TRANSLATE("Cancel"), B_TRANSLATE("Kill this thread!"),
					NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
				alert->SetShortcut(0, B_ESCAPE);
				alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
				if (alert->Go() == 1)
					kill_thread(thread);
			} else {
				alert = new BAlert(B_TRANSLATE("Info"),
					B_TRANSLATE("This thread is already gone" B_UTF8_ELLIPSIS),
					B_TRANSLATE("Ok!"), NULL, NULL, B_WIDTH_AS_USUAL,
					B_STOP_ALERT);
				alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
				alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
				alert->Go();
			}
			return true;
		}

		case 'PrTh':
		{
			thread_id thread;
			int32 priority;
			if (message->FindInt32("thread", &thread) == B_OK
				&& message->FindInt32("priority", &priority) == B_OK) {
				set_thread_priority(thread, priority);
			}
			return true;
		}

		case 'CPU ':
		{
			uint32 cpu;
			if (message->FindInt32("cpu", (int32*)&cpu) != B_OK)
				return true;

			bool last = true;
			for (uint32 p = 0; p < gCPUcount; p++) {
				if (p != cpu && _kern_cpu_enabled(p)) {
					last = false;
					break;
				}
			}
			if (last) {
				BAlert* alert = new BAlert(B_TRANSLATE("Info"),
					B_TRANSLATE("This is the last active processor"
						B_UTF8_ELLIPSIS "\n"
						"You can't turn it off!"),
					B_TRANSLATE("That's no Fun!"), NULL, NULL,
					B_WIDTH_AS_USUAL, B_WARNING_ALERT);
				alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
				alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
				alert->Go();
			} else
				_kern_set_cpu_enabled(cpu, !_kern_cpu_enabled(cpu));
			return true;
		}

		case 'Schd':
		{
			BMenuItem* source;
			if (message->FindPointer("source", (void**)&source) != B_OK)
				return true;

			if (!source->IsMarked())
				set_scheduler_mode(SCHEDULER_MODE_POWER_SAVING);
			else
				set_scheduler_mode(SCHEDULER_MODE_LOW_LATENCY);
			return true;
		}

		case 'Term':
			be_roster->Launch(kTerminalSignature);
			return true;

		default:
			return false;
	}
}
