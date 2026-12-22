/*
 * Copyright 2001-2016, Haiku, Inc.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		DarkWyrm <bpmagic@columbus.rr.com>
 *		Axel Dörfler, axeld@pinc-software.de
 *		Stephan Aßmus <superstippi@gmx.de>
 * 		Christian Packmann
 *		Fabio Tomat, <f.t.public@gmail.com>
 */


#include "AppServer.h"

#include <syslog.h>

#include <AutoDeleter.h>
#include <LaunchRoster.h>
#include <PortLink.h>
#include <RosterPrivate.h>
#include <Autolock.h>
#include <StringList.h>

#include "AccelerantHWInterface.h"
#include "Screen.h"
#include "BitmapManager.h"
#include "Desktop.h"
#include "GlobalFontManager.h"
#include "InputManager.h"
#include "ScreenManager.h"
#include "ServerProtocol.h"
#include "HWInterface.h"
#include <edid.h>


//#define DEBUG_SERVER
#ifdef DEBUG_SERVER
#	include <stdio.h>
#	define STRACE(x) printf x
#else
#	define STRACE(x) ;
#endif


// Globals
port_id gAppServerPort;
BTokenSpace gTokenSpace;
uint32 gAppServerSIMDFlags = 0;


/*!	\brief Constructor

	This loads the default fonts, allocates all the major global variables,
	spawns the main housekeeping threads, loads user preferences for the UI
	and decorator, and allocates various locks.
*/
AppServer::AppServer(status_t* status)
	:
	SERVER_BASE("application/x-vnd.Haiku-app_server", "picasso", -1, false,
		status),
	fDesktopLock("AppServerDesktopLock")
{
	openlog("app_server", 0, LOG_DAEMON);

	gInputManager = new InputManager();

	// Create the font server and scan the proper directories.
	gFontManager = new GlobalFontManager;
	if (gFontManager->InitCheck() != B_OK)
		debugger("font manager could not be initialized!");

	gFontManager->Run();

	gScreenManager = new ScreenManager();
	gScreenManager->Run();

	// Create the bitmap allocator. Object declared in BitmapManager.cpp
	gBitmapManager = new BitmapManager();

#ifndef HAIKU_TARGET_PLATFORM_LIBBE_TEST
#if 0
	// This is not presently needed, as app_server is launched from the login session.
	// TODO: check the attached displays, and launch login session for them
	BMessage data;
	data.AddString("name", "app_server");
	data.AddInt32("session", 0);
	BLaunchRoster().Target("login", data);
#endif

	// Inform the registrar we've (re)started.
	BMessage request(kMsgAppServerStarted);
	BRoster::Private().SendTo(&request, NULL, false);
#endif
}


/*!	\brief Destructor
	Reached only when the server is asked to shut down in Test mode.
*/
AppServer::~AppServer()
{
	delete gBitmapManager;

	gScreenManager->Lock();
	gScreenManager->Quit();

	gFontManager->Lock();
	gFontManager->Quit();

	closelog();
}


void
AppServer::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case AS_GET_DESKTOP:
		{
			Desktop* desktop = NULL;

			int32 userID = message->GetInt32("user", 0);
			int32 version = message->GetInt32("version", 0);
			const char* targetScreen = message->GetString("target");

			if (version != AS_PROTOCOL_VERSION) {
				syslog(LOG_ERR, "Application for user %" B_PRId32 " does not "
					"support the current server protocol (%" B_PRId32 ").\n",
					userID, version);
			} else {
				desktop = _FindDesktop(userID, targetScreen);
				if (desktop == NULL) {
					// we need to create a new desktop object for this user
					// TODO: test if the user exists on the system
					// TODO: maybe have a separate AS_START_DESKTOP_SESSION for
					// authorizing the user
					desktop = _CreateDesktop(userID, targetScreen);
				}
			}

			BMessage reply;
			if (desktop != NULL)
				reply.AddInt32("port", desktop->MessagePort());
			else
				reply.what = (uint32)B_ERROR;

			message->SendReply(&reply);
			break;
		}
		case AS_SET_HW_CUR_BITMAP_ENABLED:
		{
			bool enable;
			if (message->FindBool("enable", &enable) == B_OK) {
				int32 screenIndex = 0;
				message->FindInt32("screen", &screenIndex);

				BAutolock locker(gScreenManager);
				if (gScreenManager && screenIndex >= 0
					&& screenIndex < gScreenManager->CountScreens()) {
					Screen* s = gScreenManager->ScreenAt(screenIndex);

					if (s != NULL && s->HWInterface() != NULL) {
						AccelerantHWInterface* interface = dynamic_cast<AccelerantHWInterface*>(s->HWInterface());

						if (interface != NULL) {
							interface->SetUserHardwareCursor(enable);
							interface->SetCursorVisible(interface->IsCursorVisible());
						}
					}
				}
			}
			break;
		}

		case AS_SET_CURSOR_ANI_SETTINGS:
		{
			bool enable;
			int32 speedPercent;
			int32 idleDelayMs;
			if (message->FindBool("enable", &enable) == B_OK
				&& message->FindInt32("speed_percent", &speedPercent) == B_OK
				&& message->FindInt32("idle_delay_ms", &idleDelayMs) == B_OK) {
				int32 screenIndex = 0;
				message->FindInt32("screen", &screenIndex);

				BAutolock locker(gScreenManager);
				if (gScreenManager && screenIndex >= 0
					&& screenIndex < gScreenManager->CountScreens()) {
					Screen* s = gScreenManager->ScreenAt(screenIndex);

					if (s != NULL && s->HWInterface() != NULL) {
						AccelerantHWInterface* interface
							= dynamic_cast<AccelerantHWInterface*>(s->HWInterface());

						if (interface != NULL) {
							if (speedPercent < 10)
								speedPercent = 10;
							if (idleDelayMs < 0)
								idleDelayMs = 0;
							interface->SetUserCursorAnimationSettings(enable,
								speedPercent / 100.0f, (uint32)idleDelayMs);
						}
					}
				}
			}
			break;
		}

		case AS_SET_2D_ACCELERATION_ENABLED:
		{
			bool enable;
			if (message->FindBool("enable", &enable) == B_OK) {
				int32 screenIndex = 0;
				message->FindInt32("screen", &screenIndex);

				BAutolock locker(gScreenManager);
				if (gScreenManager && screenIndex >= 0
					&& screenIndex < gScreenManager->CountScreens()) {
					Screen* s = gScreenManager->ScreenAt(screenIndex);

					if (s != NULL && s->HWInterface() != NULL) {
						AccelerantHWInterface* interface = dynamic_cast<AccelerantHWInterface*>(s->HWInterface());

						if (interface != NULL)
							interface->SetUser2DAcceleration(enable);
					}
				}
			}
			break;
		}

		case AS_SET_2D_COMPOSITOR_ENABLED:
		{
			bool enable;
			if (message->FindBool("enable", &enable) == B_OK) {
				BAutolock locker(fDesktopLock);
				for (int32 i = 0; i < fDesktops.CountItems(); i++) {
					Desktop* desktop = fDesktops.ItemAt(i);
					if (desktop != NULL)
						desktop->SetCompositor2DEnabled(enable);
				}
			}
			break;
		}

		case AS_SET_2D_DEBUG_ENABLED:
        {
            bool enable;
            if (message->FindBool("enable", &enable) == B_OK) {
				int32 screenIndex = 0;
				message->FindInt32("screen", &screenIndex);

				BAutolock locker(gScreenManager);
				if (gScreenManager && screenIndex >= 0
					&& screenIndex < gScreenManager->CountScreens()) {
					Screen* s = gScreenManager->ScreenAt(screenIndex);

                    if (s != NULL && s->HWInterface() != NULL) {
                        AccelerantHWInterface* interface = dynamic_cast<AccelerantHWInterface*>(s->HWInterface());

                        if (interface != NULL)
                            interface->SetUserDebugLed(enable);
                    }
                }
            }
            break;
        }

		case 'hsbm':
		{
			bool has = false;
			bool enabled = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s && s->HWInterface()) {
					has = s->HWInterface()->HasSetCursorBitmap();
					enabled = s->HWInterface()->IsHardwareCursorUserEnabled();
				}
			}

			BMessage reply;
			reply.AddBool("has_set_cursor_bitmap", has);
			reply.AddBool("hw_cursor_user_enabled", enabled);
			message->SendReply(&reply);
			break;
		}

		case 'h2da':
		{
			bool has = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s && s->HWInterface())
					has = s->HWInterface()->Has2DAcceleration();
			}

			BMessage reply;
			reply.AddBool("has_2d_acceleration", has);
			message->SendReply(&reply);
			break;
		}

		case 'gedc':
		{
			bool has = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s && s->HWInterface())
					has = s->HWInterface()->SupportsGetEDID();
			}

			BMessage reply;
			reply.AddBool("supports_get_edid", has);
			message->SendReply(&reply);
			break;
		}

		case 'sedc':
		{
			bool has = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s && s->HWInterface())
					has = s->HWInterface()->SupportsSetEDID();
			}

			BMessage reply;
			reply.AddBool("supports_set_edid", has);
			message->SendReply(&reply);
			break;
		}

		case 'cnts':
		{
			// Multi-GPU: how many screens (one per detected graphics
			// card) the Screen preflet should show a tab for.
			int32 count = 0;
			{
				BAutolock locker(gScreenManager);
				if (gScreenManager != NULL)
					count = gScreenManager->CountScreens();
			}

			BMessage reply;
			reply.AddInt32("count", count);
			message->SendReply(&reply);
			break;
		}

		case 'devn':
		{
			// Multi-GPU: a human-recognizable name for one screen's
			// card, for the Screen preflet's per-GPU tab label.
			BString name;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				accelerant_device_info info;
				if (s != NULL && s->HWInterface() != NULL
					&& s->HWInterface()->GetDeviceInfo(&info) == B_OK
					&& info.name[0] != '\0') {
					name = info.name;
				}
			}

			BMessage reply;
			reply.AddString("name", name);
			message->SendReply(&reply);
			break;
		}

		case 'gbdf':
		{
			// Multi-GPU: this screen's PCI bus/device/function as a
			// "bbddff" hex string, same convention as
			// AccelerantHWInterface::GetPciLocation() and
			// Desktop.cpp's own screen_bdf(). Used by the Screen preflet
			// to persist the user-configured GPU order -- empty if this
			// screen's card doesn't expose a PCI location (e.g. vesa/
			// framebuffer fallback).
			BString bdf;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				AccelerantHWInterface* accelerant = s != NULL
					? dynamic_cast<AccelerantHWInterface*>(s->HWInterface())
					: NULL;
				uint8 bus, device, function;
				if (accelerant != NULL
					&& accelerant->GetPciLocation(&bus, &device, &function)
						== B_OK) {
					char buffer[7];
					snprintf(buffer, sizeof(buffer), "%02x%02x%02x", bus,
						device, function);
					bdf = buffer;
				}
			}

			BMessage reply;
			reply.AddString("bdf", bdf);
			message->SendReply(&reply);
			break;
		}

		case 'hedi':
		{
			// Multi-GPU: whether this screen effectively has a usable
			// EDID right now -- the driver actually reports one via
			// GetEDID() (DDC, boot item, or .settings override) AND the
			// user hasn't forced it off via the Screen preflet's "Unset
			// EDID" button. Mirrors Desktop::_UpdateActiveGpuScreens()'s
			// own check exactly, so the preflet can gate a GPU's
			// controls (resolution, cursor, 2D, ...) the same way
			// Desktop gates DPMS/row-eligibility.
			bool hasEDID = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s != NULL && s->HWInterface() != NULL) {
					edid1_info edid;
					uint32 version = 0;
					hasEDID = s->HWInterface()->GetEDID(&edid, sizeof(edid),
						&version) == B_OK;
				}

				if (hasEDID) {
					AccelerantHWInterface* accelerant = s != NULL
						? dynamic_cast<AccelerantHWInterface*>(
							s->HWInterface())
						: NULL;
					uint8 bus, device, function;
					if (accelerant != NULL
						&& accelerant->GetPciLocation(&bus, &device,
							&function) == B_OK) {
						char bdf[7];
						snprintf(bdf, sizeof(bdf), "%02x%02x%02x", bus,
							device, function);
						if (Desktop::IsBdfEdidUnset(bdf))
							hasEDID = false;
					}
				}
			}

			BMessage reply;
			reply.AddBool("has_edid", hasEDID);
			message->SendReply(&reply);
			break;
		}

		case 'aord':
		{
			// Multi-GPU: the GPU order Desktop is actually applying right
			// now (ActiveGpuScreens(), primary first) expressed as
			// gScreenManager discovery indices (Screen::ID() -- the same
			// index space every other message here uses as "screen").
			// The Screen preflet uses this directly instead of
			// re-deriving the configured-order/discovery-fallback logic
			// client-side -- Desktop::_UpdateActiveGpuScreens() is the
			// only place that should ever compute this.
			BMessage reply;
			BAutolock locker(fDesktopLock);
			for (int32 i = 0; i < fDesktops.CountItems(); i++) {
				Desktop* desktop = fDesktops.ItemAt(i);
				if (desktop == NULL)
					continue;
				const ScreenList& active = desktop->ActiveGpuScreens();
				for (int32 j = 0; j < active.CountItems(); j++) {
					Screen* screen = active.ItemAt(j);
					if (screen != NULL)
						reply.AddInt32("index", screen->ID());
				}
				break;
			}
			message->SendReply(&reply);
			break;
		}

		case 'wkfs':
		{
			// Multi-GPU: every workspace index belonging to one screen,
			// as a bitmask (Desktop::WorkspacesForScreen(), the same
			// primitive ServerWindow::MakeWindow() and
			// Desktop::_ClampWorkspacesToWindowScreen() already use
			// server-side). Needed by a background-launched window (eg.
			// the surrogate Desktop app) that must pass its FULL target
			// row directly as its BWindow constructor's workspace
			// argument -- BWindow::SetWorkspaces() is a no-op for any
			// feel other than B_NORMAL_WINDOW_FEEL (see its own
			// "TODO: don't forget about Tracker's background window"),
			// so a kDesktopWindowFeel window can never correct a too-
			// narrow initial workspace mask after the fact; it must be
			// right from construction.
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			uint32 workspaces = 0;
			BAutolock locker(fDesktopLock);
			for (int32 i = 0; i < fDesktops.CountItems(); i++) {
				Desktop* desktop = fDesktops.ItemAt(i);
				if (desktop == NULL)
					continue;

				BAutolock screenLocker(gScreenManager);
				Screen* screen = gScreenManager != NULL
					? gScreenManager->ScreenAt(screenIndex) : NULL;
				if (screen != NULL)
					workspaces = desktop->WorkspacesForScreen(screen);
				break;
			}

			BMessage reply;
			reply.AddUInt32("workspaces", workspaces);
			message->SendReply(&reply);
			break;
		}

		case 'sgor':
		{
			// Multi-GPU: the Screen preflet's GPU-order list, persisted
			// server-side (Desktop::SetGpuOrder() -> the gpu_order
			// settings file) instead of the preflet keeping its own,
			// separate copy -- app_server is the single source of truth
			// for which GPU is primary and what order the others follow.
			BStringList order;
			message->FindStrings("order", &order);

			BAutolock locker(fDesktopLock);
			for (int32 i = 0; i < fDesktops.CountItems(); i++) {
				Desktop* desktop = fDesktops.ItemAt(i);
				if (desktop != NULL)
					desktop->SetGpuOrder(order);
			}
			break;
		}

		case 'seun':
		{
			// Multi-GPU: the Screen preflet's per-BDF "Unset EDID"
			// override, persisted server-side the same way as 'sgor'.
			BString bdf;
			bool unset = false;
			if (message->FindString("bdf", &bdf) == B_OK
				&& message->FindBool("unset", &unset) == B_OK) {
				BAutolock locker(fDesktopLock);
				for (int32 i = 0; i < fDesktops.CountItems(); i++) {
					Desktop* desktop = fDesktops.ItemAt(i);
					if (desktop != NULL)
						desktop->SetGpuEdidUnset(bdf, unset);
				}
			}
			break;
		}

		case 'gedi':
		{
			status_t status = B_NOT_SUPPORTED;
			edid1_info edid;
			memset(&edid, 0, sizeof(edid));
			uint32 version = 0;

			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s != NULL && s->HWInterface() != NULL)
					status = s->HWInterface()->GetEDID(&edid, sizeof(edid), &version);
			}

			BMessage reply;
			reply.AddInt32("status", status);
			if (status == B_OK) {
				reply.AddData("edid", B_RAW_TYPE, &edid, sizeof(edid));
				reply.AddInt32("version", (int32)version);
			}
			message->SendReply(&reply);
			break;
		}

		case 'sedi':
		{
			status_t status = B_BAD_VALUE;
			const void* edidData = NULL;
			ssize_t dataSize = 0;
			int32 version = EDID_VERSION_1;
			message->FindInt32("version", &version);

			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			if (message->FindData("edid", B_RAW_TYPE, &edidData, &dataSize) == B_OK
				&& dataSize == sizeof(edid1_info) && edidData != NULL) {
				BAutolock locker(gScreenManager);
				if (gScreenManager && screenIndex >= 0
					&& screenIndex < gScreenManager->CountScreens()) {
					Screen* s = gScreenManager->ScreenAt(screenIndex);
					if (s != NULL && s->HWInterface() != NULL)
						status = s->HWInterface()->SetEDID(edidData, dataSize, (uint32)version);
					else
						status = B_ERROR;
				} else {
					status = B_ERROR;
				}
			}

			if (status == B_OK) {
				// Multi-GPU: a newly-loaded EDID can make this screen
				// eligible for a workspace row (or change who the
				// primary is), so recompute every Desktop's active-GPU
				// list now instead of leaving it stale until reboot.
				BAutolock locker(fDesktopLock);
				for (int32 i = 0; i < fDesktops.CountItems(); i++) {
					Desktop* desktop = fDesktops.ItemAt(i);
					if (desktop != NULL)
						desktop->GpuConfigurationChanged();
				}
			}

			BMessage reply;
			reply.AddInt32("status", status);
			message->SendReply(&reply);
			break;
		}

		case 'hcai':
		{
			bool has = false;
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s && s->HWInterface())
					has = s->HWInterface()->HasAnimatedCursorSupport();
			}

			BMessage reply;
			reply.AddBool("has_cursor_animation", has);
			message->SendReply(&reply);
			break;
		}

		case 'gdws':
		{
			// Multi-GPU: which workspace this screen is CURRENTLY
			// showing live (Screen::DisplayedWorkspace()) -- used
			// instead of the caller's globally-focused
			// current_workspace() when applying a resolution change for
			// a specific GPU, since the user may well be adjusting a
			// secondary GPU's settings while physically sitting on a
			// different screen's own workspace. Without this, a
			// resolution change gets stored under the wrong workspace's
			// per-screen configuration record and appears to silently
			// revert the next time that screen's own workspace is
			// switched to. -1 if not currently assigned a row (not in
			// Desktop::ActiveGpuScreens()).
			int32 screenIndex = 0;
			message->FindInt32("screen", &screenIndex);

			int32 workspace = -1;
			BAutolock locker(gScreenManager);
			if (gScreenManager && screenIndex >= 0
				&& screenIndex < gScreenManager->CountScreens()) {
				Screen* s = gScreenManager->ScreenAt(screenIndex);
				if (s != NULL)
					workspace = s->DisplayedWorkspace();
			}

			BMessage reply;
			reply.AddInt32("workspace", workspace);
			message->SendReply(&reply);
			break;
		}

		default:
			// We don't allow application scripting
			STRACE(("AppServer received unexpected code %" B_PRId32 "\n",
				message->what));
			break;
	}
}


bool
AppServer::QuitRequested()
{
#if TEST_MODE
	while (fDesktops.CountItems() > 0) {
		Desktop *desktop = fDesktops.RemoveItemAt(0);

		thread_id thread = desktop->Thread();
		desktop->PostMessage(B_QUIT_REQUESTED);

		// we just wait for the desktop to kill itself
		status_t status;
		wait_for_thread(thread, &status);
	}

	delete this;
	exit(0);

	return SERVER_BASE::QuitRequested();
#else
	return false;
#endif

}


/*!	\brief Creates a desktop object for an authorized user
*/
Desktop*
AppServer::_CreateDesktop(uid_t userID, const char* targetScreen)
{
	BAutolock locker(fDesktopLock);
	ObjectDeleter<Desktop> desktop;
	try {
		desktop.SetTo(new Desktop(userID, targetScreen));

		status_t status = desktop->Init();
		if (status == B_OK)
			status = desktop->Run();
		if (status == B_OK && !fDesktops.AddItem(desktop.Get()))
			status = B_NO_MEMORY;

		if (status != B_OK) {
			syslog(LOG_ERR, "Cannot initialize Desktop object: %s\n",
				strerror(status));
			return NULL;
		}
	} catch (...) {
		// there is obviously no memory left
		return NULL;
	}

	return desktop.Detach();
}


/*!	\brief Finds the desktop object that belongs to a certain user
*/
Desktop*
AppServer::_FindDesktop(uid_t userID, const char* targetScreen)
{
	BAutolock locker(fDesktopLock);

	for (int32 i = 0; i < fDesktops.CountItems(); i++) {
		Desktop* desktop = fDesktops.ItemAt(i);

		if (desktop->UserID() == userID
			&& ((desktop->TargetScreen() == NULL && targetScreen == NULL)
				|| (desktop->TargetScreen() != NULL && targetScreen != NULL
					&& strcmp(desktop->TargetScreen(), targetScreen) == 0))) {
			return desktop;
		}
	}

	return NULL;
}


//	#pragma mark -


int
main(int argc, char** argv)
{
	srand(real_time_clock_usecs());

	status_t status;
	AppServer* server = new AppServer(&status);
	if (status == B_OK)
		server->Run();

	return status == B_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}
