/*
 * Copyright 2001-2006, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Rafael Romo
 *		Stefano Ceccherini (burton666@libero.it)
 *		Axel Dörfler, axeld@pinc-software.de
 *		Fabio Tomat, f.t.public@gmail.com
 */
#ifndef SCREEN_SETTINGS_H
#define SCREEN_SETTINGS_H


#include <Message.h>
#include <Rect.h>
#include <String.h>


// Settings persisted for the Screen preflet.
//
// The primary's own fields (the ones ScreenWindow's own tab controls)
// keep the exact legacy flat positional layout in "Screen_data" --
// Desktop::Init() reads that file's raw bytes directly (window offset,
// hardware cursor, 2D acceleration, compositor, 2D debug, cursor
// animation enabled/speed/idle) to restore the 2D-compositor preference
// at boot, so that file's byte layout cannot change. Pass an empty \a
// key to address these (ScreenWindow does, for its own screen).
//
// Every other screen's settings are per-GPU, keyed by PCI BDF (or a
// caller-chosen fallback such as "idx1" for a card with no resolvable
// PCI location) rather than by the live gScreenManager "screen" index --
// the BDF is what actually persists correctly across reboots (discovery
// order can change when cards are added/removed/reordered on the bus),
// while \a screenIndex only identifies which *currently running*
// HWInterface instance to notify live. These go in a separate, new,
// keyed file ("Screen_data_gpu", flattened BMessage) instead of trying
// to extend the legacy flat file's fixed layout.
class ScreenSettings {
	public:
		ScreenSettings();
		virtual ~ScreenSettings();

		BRect WindowFrame() const { return fWindowFrame; };
		void SetWindowFrame(BRect);

		// hardware cursor preference
		bool HardwareCursorEnabled(const BString& key) const;
		void SetHardwareCursorEnabled(const BString& key, int32 screenIndex,
			bool enabled);

		// 2d acceleration preference
		bool Acceleration2DEnabled(const BString& key) const;
		void SetAcceleration2DEnabled(const BString& key, int32 screenIndex,
			bool enabled);

		// 2d compositor preference (Desktop-wide, not per-screen)
		bool Compositor2DEnabled() const { return fCompositor2DEnabled; }
		void SetCompositor2DEnabled(bool enabled);

		// 2d visual debug preference
		bool Visual2DDebugEnabled(const BString& key) const;
		void SetVisual2DDebugEnabled(const BString& key, int32 screenIndex,
			bool enabled);

		// animated cursor preferences
		bool CursorAnimationEnabled(const BString& key) const;
		void SetCursorAnimationEnabled(const BString& key, int32 screenIndex,
			bool enabled);
		int32 CursorAnimationSpeedPercent(const BString& key) const;
		void SetCursorAnimationSpeedPercent(const BString& key,
			int32 screenIndex, int32 percent);
		int32 CursorAnimationIdleDelayMs(const BString& key) const;
		void SetCursorAnimationIdleDelayMs(const BString& key,
			int32 screenIndex, int32 delayMs);

	private:
		void _WriteLegacyFile() const;
		void _SaveGpuFile() const;
		static BString _Key(const char* base, const BString& key);

		BRect fWindowFrame;

		// primary's own fields -- legacy flat layout, see above
		bool fHardwareCursorEnabled;
		bool fAcceleration2DEnabled;
		bool fCompositor2DEnabled;
		bool fVisual2DDebugEnabled;
		bool fCursorAnimationEnabled;
		int32 fCursorAnimationSpeedPercent;
		int32 fCursorAnimationIdleDelayMs;

		// every other screen's fields, keyed by _Key(base, key); see
		// "Screen_data_gpu"
		BMessage fPerScreen;
};

#endif	// SCREEN_SETTINGS_H
