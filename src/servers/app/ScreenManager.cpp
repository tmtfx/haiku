/*
 * Copyright 2005-2009, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */

/**	Manages all available physical screens */


#include "ScreenManager.h"

#include "Screen.h"
#include "ServerConfig.h"

#include "RemoteHWInterface.h"

#include <Autolock.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <NodeMonitor.h>
#include <Path.h>
#include <StringList.h>

#include <cstdio>
#include <new>
#include <syslog.h>

using std::nothrow;


#ifndef HAIKU_TARGET_PLATFORM_LIBBE_TEST
#	include "AccelerantHWInterface.h"
#else
#	include "ViewHWInterface.h"
#	include "DWindowHWInterface.h"
#endif


ScreenManager* gScreenManager;


class ScreenChangeListener : public HWInterfaceListener {
public:
								ScreenChangeListener(ScreenManager& manager,
									Screen* screen);

private:
virtual	void					ScreenChanged(HWInterface* interface);

			ScreenManager&		fManager;
			Screen*				fScreen;
};


ScreenChangeListener::ScreenChangeListener(ScreenManager& manager,
	Screen* screen)
	:
	fManager(manager),
	fScreen(screen)
{
}


void
ScreenChangeListener::ScreenChanged(HWInterface* interface)
{
	fManager.ScreenChanged(fScreen);
}


ScreenManager::ScreenManager()
	:
	BLooper("screen manager"),
	fScreenList(4)
{
#ifdef HAIKU_TARGET_PLATFORM_LIBBE_TEST
#	if defined(USE_DIRECT_WINDOW_TEST_MODE)
	_AddHWInterface(new DWindowHWInterface());
#	else
	_AddHWInterface(new ViewHWInterface());
#	endif
#else
	_ScanDrivers();

	// turn on node monitoring the graphics driver directory
	BEntry entry("/dev/graphics");
	node_ref nodeRef;
	if (entry.InitCheck() == B_OK && entry.GetNodeRef(&nodeRef) == B_OK)
		watch_node(&nodeRef, B_WATCH_DIRECTORY, this);
#endif
}


ScreenManager::~ScreenManager()
{
}


Screen*
ScreenManager::ScreenAt(int32 index) const
{
	if (!IsLocked())
		debugger("Called ScreenManager::ScreenAt() without lock!");

	screen_item* item = fScreenList.ItemAt(index);
	if (item != NULL)
		return item->screen.Get();

	return NULL;
}


int32
ScreenManager::CountScreens() const
{
	if (!IsLocked())
		debugger("Called ScreenManager::CountScreens() without lock!");

	return fScreenList.CountItems();
}


status_t
ScreenManager::AcquireScreens(ScreenOwner* owner, int32* wishList,
	int32 wishCount, const char* target, bool force, ScreenList& list)
{
	BAutolock locker(this);
	int32 added = 0;

	// TODO: don't ignore the wish list

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);

		if (item->owner == NULL && list.AddItem(item->screen.Get())) {
			item->owner = owner;
			added++;
		}
	}

	if (added == 0 && target != NULL) {
		// there's a specific target screen we want to initialize
		// TODO: right now we only support remote screens, but we could
		// also target specific accelerants to support other graphics cards
		HWInterface* interface;
#ifdef HAIKU_TARGET_PLATFORM_LIBBE_TEST
		interface = new(nothrow) ViewHWInterface();
#else
		interface = new(nothrow) RemoteHWInterface(target);
#endif
		if (interface != NULL) {
			screen_item* item = _AddHWInterface(interface);
			if (item != NULL && list.AddItem(item->screen.Get())) {
				item->owner = owner;
				added++;
			}
		}
	}

	return added > 0 ? B_OK : B_ENTRY_NOT_FOUND;
}


void
ScreenManager::ReleaseScreens(ScreenList& list)
{
	BAutolock locker(this);

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);

		for (int32 j = 0; j < list.CountItems(); j++) {
			Screen* screen = list.ItemAt(j);

			if (item->screen.Get() == screen)
				item->owner = NULL;
		}
	}
}


void
ScreenManager::ScreenChanged(Screen* screen)
{
	BAutolock locker(this);

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);
		if (item->screen.Get() == screen)
			item->owner->ScreenChanged(screen);
	}
}


void
ScreenManager::_ScanDrivers()
{
	// ToDo: to make monitoring the driver directory useful, we need more
	//	power and data here, and should do the scanning on our own

#ifndef HAIKU_TARGET_PLATFORM_LIBBE_TEST
	// Enumerate every real graphics device (one per physical card) and try
	// to bind one AccelerantHWInterface to each - this is what lets
	// multiple GPUs each get their own live Screen/HWInterface/DrawingEngine
	// instead of only the first one found.
	BStringList devicePaths;
	AccelerantHWInterface::CollectDevicePaths(devicePaths);

	bool addedAny = false;
	for (int32 i = 0; i < devicePaths.CountStrings(); i++) {
		HWInterface* interface
			= new AccelerantHWInterface(devicePaths.StringAt(i));
		if (_AddHWInterface(interface) != NULL)
			addedAny = true;
	}

	if (!addedAny) {
		// No usable real graphics device was found at all (or none were
		// enumerated, e.g. fail-safe video mode) - fall back to the
		// original single-instance scan, which itself falls back to the
		// vesa/framebuffer driver. Preserves today's exact behavior for
		// hardware with no real accelerant.
		_AddHWInterface(new AccelerantHWInterface());
	}

	_ReorderForPrimary();
#endif
}


#ifndef HAIKU_TARGET_PLATFORM_LIBBE_TEST
/*!	Multi-GPU: the ONE place in the whole system where a Screen's ID is
	ever anything other than raw discovery order -- done once here,
	before ScreenManager::Run() starts (i.e. before any Desktop/
	VirtualScreen/BScreen client can possibly have observed the old
	order), so that B_MAIN_SCREEN_ID (wire value 0) and "the real primary
	GPU" are ALWAYS the same screen, everywhere, for the lifetime of this
	app_server process.

	Without this, VirtualScreen::ScreenByID()'s dispatch of id==0 is
	genuinely ambiguous whenever a secondary GPU's own raw discovery-
	order ID happens to be 0 (e.g. it's discovered before the real
	primary) -- the sentinel and a perfectly ordinary screen collide at
	the wire-protocol level, with no way to tell them apart, including
	through the system's own unshiftable window->screen round trip
	(AS_GET_SCREEN_ID_FROM_WINDOW). Deciding this once, here, before
	anyone else can observe it, is the only sound fix (confirmed by
	reading the old MultiGPU branch's full history: it has the exact same
	ambiguity, unfixed, because it never renumbers Screen::ID() either --
	it was just never triggered there before that branch was abandoned
	for an unrelated bug).

	Deliberate, accepted limitation: this only runs once, at scan time.
	Changing which GPU is configured as primary via the Screen preflet's
	GPU-order list takes effect after an app_server restart/reboot, not
	live -- the preflet should say so explicitly rather than implying
	otherwise.
*/
void
ScreenManager::_ReorderForPrimary()
{
	if (fScreenList.CountItems() < 2)
		return;

	// Same BDF convention as Desktop.cpp's screen_bdf()/_UpdateActiveGpuScreens().
	BStringList bdfs;
	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);
		AccelerantHWInterface* accelerant = dynamic_cast<AccelerantHWInterface*>(
			item->screen->HWInterface());
		uint8 bus, device, function;
		BString bdf;
		if (accelerant != NULL
			&& accelerant->GetPciLocation(&bus, &device, &function) == B_OK) {
			char buffer[7];
			snprintf(buffer, sizeof(buffer), "%02x%02x%02x", bus, device,
				function);
			bdf = buffer;
		}
		bdfs.Add(bdf);
	}

	// Same file/format Desktop::_UpdateActiveGpuScreens() reads
	// (gpu_order_settings_path()/read_gpu_order_settings() in
	// Desktop.cpp) -- reading it again here, once, at a point before any
	// Desktop exists, is an accepted layering shortcut on this single-
	// user personal fork.
	BString primaryBdf;
	{
		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
			path.Append("system/app_server");
			path.Append("gpu_order");
			BFile file(path.Path(), B_READ_ONLY);
			BMessage stored;
			if (file.InitCheck() == B_OK && stored.Unflatten(&file) == B_OK) {
				BString configured;
				if (stored.FindString("gpu_order", 0, &configured) == B_OK
					&& !configured.IsEmpty() && bdfs.HasString(configured)) {
					primaryBdf = configured;
				}
			}
		}
	}

	// No configured order (or it didn't match a discovered screen) --
	// fall back to asking each screen's accelerant whether it's the one
	// the boot loader actually used (same hook Desktop's
	// auto_detected_primary_bdf() uses; ambiguous -- i.e. no decision --
	// if more than one claims it, exactly like that function).
	if (primaryBdf.IsEmpty()) {
		BString found;
		for (int32 i = 0; i < fScreenList.CountItems(); i++) {
			screen_item* item = fScreenList.ItemAt(i);
			AccelerantHWInterface* accelerant
				= dynamic_cast<AccelerantHWInterface*>(
					item->screen->HWInterface());
			bool isPrimary = false;
			if (accelerant != NULL
				&& accelerant->IsBootPrimary(&isPrimary) == B_OK
				&& isPrimary) {
				if (!found.IsEmpty()) {
					found = "";
					break;
				}
				found = bdfs.StringAt(i);
			}
		}
		primaryBdf = found;
	}

	if (primaryBdf.IsEmpty()) {
		syslog(LOG_INFO, "Multi-GPU: _ReorderForPrimary(): no determinable "
			"primary (no configured gpu_order match, and either no "
			"screen or more than one screen claims IsBootPrimary) -- "
			"keeping raw discovery order");
		return;
	}

	int32 primaryIndex = bdfs.IndexOf(primaryBdf);
	if (primaryIndex <= 0) {
		syslog(LOG_INFO, "Multi-GPU: _ReorderForPrimary(): determined "
			"primary bdf=\"%s\" is already at discovery index 0, no "
			"reorder needed", primaryBdf.String());
		return;
	}

	syslog(LOG_INFO, "Multi-GPU: _ReorderForPrimary(): moving primary "
		"bdf=\"%s\" from discovery index %" B_PRId32 " to Screen::ID() 0",
		primaryBdf.String(), primaryIndex);

	fScreenList.MoveItem(primaryIndex, 0);
	for (int32 i = 0; i < fScreenList.CountItems(); i++)
		fScreenList.ItemAt(i)->screen->SetID(i);

	syslog(LOG_INFO, "Multi-GPU: _ReorderForPrimary(): done, "
		"Screen::ID() 0 is now bdf=\"%s\"", primaryBdf.String());
}
#endif


ScreenManager::screen_item*
ScreenManager::_AddHWInterface(HWInterface* interface)
{
	interface->LockExclusiveAccess();

	ObjectDeleter<Screen> screen(
		new(nothrow) Screen(interface, fScreenList.CountItems()));
	if (!screen.IsSet()) {
		delete interface;
		return NULL;
	}

	// The interface is now owned by the screen

	if (screen->Initialize() >= B_OK) {
		screen_item* item = new(nothrow) screen_item;

		if (item != NULL) {
			item->screen.SetTo(screen.Detach());
			item->owner = NULL;
			item->listener.SetTo(
				new(nothrow) ScreenChangeListener(*this, item->screen.Get()));
			if (item->listener.IsSet()
				&& interface->AddListener(item->listener.Get())) {
				if (fScreenList.AddItem(item)) {
					interface->UnlockExclusiveAccess();
					return item;
				}

				interface->RemoveListener(item->listener.Get());
			}

			delete item;
		}
	}

	interface->UnlockExclusiveAccess();
	return NULL;
}


void
ScreenManager::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_NODE_MONITOR:
			// TODO: handle notification
			break;

		default:
			BHandler::MessageReceived(message);
	}
}
