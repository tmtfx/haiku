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


// Settings persisted for the Screen preflet. The screen-0 (primary) fields
// below keep the exact legacy flat positional layout in "Screen_data" --
// Desktop::Init() reads that file's raw bytes directly (window offset,
// hardware cursor, 2D acceleration, compositor, 2D debug, cursor animation
// enabled/speed/idle) to restore the 2D-compositor preference at boot, so
// that file's byte layout for these fields cannot change. Every other
// screen's settings (screen index >= 1) are per-GPU and go in a separate,
// new, keyed file ("Screen_data_gpu", flattened BMessage) instead of trying
// to extend the flat file's fixed layout.
class ScreenSettings {
	public:
		ScreenSettings();
		virtual ~ScreenSettings();

		BRect WindowFrame() const { return fWindowFrame; };
		void SetWindowFrame(BRect);

		// hardware cursor preference
		bool HardwareCursorEnabled(int32 screen) const;
		void SetHardwareCursorEnabled(int32 screen, bool enabled);

		// 2d acceleration preference
		bool Acceleration2DEnabled(int32 screen) const;
		void SetAcceleration2DEnabled(int32 screen, bool enabled);

		// 2d compositor preference (Desktop-wide, not per-screen)
		bool Compositor2DEnabled() const { return fCompositor2DEnabled; }
		void SetCompositor2DEnabled(bool enabled);

		// 2d visual debug preference
		bool Visual2DDebugEnabled(int32 screen) const;
		void SetVisual2DDebugEnabled(int32 screen, bool enabled);

		// animated cursor preferences
		bool CursorAnimationEnabled(int32 screen) const;
		void SetCursorAnimationEnabled(int32 screen, bool enabled);
		int32 CursorAnimationSpeedPercent(int32 screen) const;
		void SetCursorAnimationSpeedPercent(int32 screen, int32 percent);
		int32 CursorAnimationIdleDelayMs(int32 screen) const;
		void SetCursorAnimationIdleDelayMs(int32 screen, int32 delayMs);

	private:
		void _WriteLegacyFile() const;
		void _SaveGpuFile() const;
		static BString _Key(const char* base, int32 screen);

		BRect fWindowFrame;

		// screen-0 (primary) fields -- legacy flat layout, see above
		bool fHardwareCursorEnabled;
		bool fAcceleration2DEnabled;
		bool fCompositor2DEnabled;
		bool fVisual2DDebugEnabled;
		bool fCursorAnimationEnabled;
		int32 fCursorAnimationSpeedPercent;
		int32 fCursorAnimationIdleDelayMs;

		// screen >= 1 fields, keyed by _Key(base, screen); see
		// "Screen_data_gpu"
		BMessage fPerScreen;
};

#endif	// SCREEN_SETTINGS_H
