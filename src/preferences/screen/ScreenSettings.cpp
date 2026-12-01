/*
 * Copyright 2001-2015, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Rafael Romo
 *		Stefano Ceccherini (burton666@libero.it)
 *		Axel Dörfler, axeld@pinc-software.de
 *		Fabio Tomat, f.t.public@gmail.com
 */


#include "ScreenSettings.h"

#include <File.h>
#include <FindDirectory.h>
#include <Path.h>
#include <Message.h>
#include <Messenger.h>
#include <String.h>

#include "ServerProtocol.h"


static const char* kSettingsFileName = "Screen_data";
static const char* kGpuSettingsFileName = "Screen_data_gpu";


BString
ScreenSettings::_Key(const char* base, const BString& key)
{
	BString result(base);
	result << key;
	return result;
}


static void
write_legacy_file(const BPoint& offset, bool hardwareCursorEnabled,
	bool acceleration2DEnabled, bool compositor2DEnabled,
	bool visual2DDebugEnabled, bool cursorAnimationEnabled,
	int32 cursorAnimationSpeedPercent, int32 cursorAnimationIdleDelayMs)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) < B_OK)
		return;

	path.Append(kSettingsFileName);

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK) {
		file.Write(&offset, sizeof(BPoint));
		file.Write(&hardwareCursorEnabled, sizeof(bool));
		file.Write(&acceleration2DEnabled, sizeof(bool));
		file.Write(&compositor2DEnabled, sizeof(bool));
		file.Write(&visual2DDebugEnabled, sizeof(bool));
		file.Write(&cursorAnimationEnabled, sizeof(bool));
		file.Write(&cursorAnimationSpeedPercent, sizeof(int32));
		file.Write(&cursorAnimationIdleDelayMs, sizeof(int32));
	}
}


static void
send_cursor_animation_settings(int32 screenIndex, bool enabled,
	int32 speedPercent, int32 idleDelayMs)
{
	BMessage msg(AS_SET_CURSOR_ANI_SETTINGS);
	msg.AddBool("enable", enabled);
	msg.AddInt32("speed_percent", speedPercent);
	msg.AddInt32("idle_delay_ms", idleDelayMs);
	msg.AddInt32("screen", screenIndex);
	BMessenger appServerMessenger("application/x-vnd.Haiku-app_server");
	appServerMessenger.SendMessage(&msg);
}


ScreenSettings::ScreenSettings()
{
	fWindowFrame.Set(0, 0, 450, 250);
	BPoint offset;
	fHardwareCursorEnabled = false; // default
	fAcceleration2DEnabled = false; // default
	fCompositor2DEnabled = false; // default
	fVisual2DDebugEnabled = false; // default
	fCursorAnimationEnabled = false; // default
	fCursorAnimationSpeedPercent = 100; // default
	fCursorAnimationIdleDelayMs = 0; // default

	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
		BPath legacyPath(path);
		legacyPath.Append(kSettingsFileName);

		BFile file(legacyPath.Path(), B_READ_ONLY);
		if (file.InitCheck() == B_OK) {
			// read offset if present
			ssize_t read = file.Read(&offset, sizeof(BPoint));
			if (read == (ssize_t)sizeof(BPoint)) {
				// try to read saved hardware cursor flag
				bool hw = true;
				ssize_t read2 = file.Read(&hw, sizeof(bool));
				if (read2 == (ssize_t)sizeof(bool))
					fHardwareCursorEnabled = hw;

				// try to read saved 2D acceleration flag
				bool acc = false;
				ssize_t read3 = file.Read(&acc, sizeof(bool));
				if (read3 == (ssize_t)sizeof(bool))
					fAcceleration2DEnabled = acc;

				// try to read saved 2D compositor flag
				bool comp = false;
				ssize_t read4 = file.Read(&comp, sizeof(bool));
				if (read4 == (ssize_t)sizeof(bool))
					fCompositor2DEnabled = comp;

				// try to read saved 2D visual debug flag
				bool dbg = false;
				ssize_t read5 = file.Read(&dbg, sizeof(bool));
				if (read5 == (ssize_t)sizeof(bool))
					fVisual2DDebugEnabled = dbg;

				bool cursorAnimation = false;
				ssize_t read6 = file.Read(&cursorAnimation, sizeof(bool));
				if (read6 == (ssize_t)sizeof(bool))
					fCursorAnimationEnabled = cursorAnimation;

				int32 animationSpeed = 100;
				ssize_t read7 = file.Read(&animationSpeed, sizeof(int32));
				if (read7 == (ssize_t)sizeof(int32))
					fCursorAnimationSpeedPercent
						= animationSpeed < 10 ? 10 : animationSpeed;

				int32 animationDelay = 0;
				ssize_t read8 = file.Read(&animationDelay, sizeof(int32));
				if (read8 == (ssize_t)sizeof(int32))
					fCursorAnimationIdleDelayMs
						= animationDelay < 0 ? 0 : animationDelay;
			}
		}

		BPath gpuPath(path);
		gpuPath.Append(kGpuSettingsFileName);
		BFile gpuFile(gpuPath.Path(), B_READ_ONLY);
		if (gpuFile.InitCheck() == B_OK)
			fPerScreen.Unflatten(&gpuFile);
	}

	fWindowFrame.OffsetBy(offset);
}


ScreenSettings::~ScreenSettings()
{
	_WriteLegacyFile();
	_SaveGpuFile();
}


void
ScreenSettings::_WriteLegacyFile() const
{
	BPoint offset = fWindowFrame.LeftTop();
	write_legacy_file(offset, fHardwareCursorEnabled, fAcceleration2DEnabled,
		fCompositor2DEnabled, fVisual2DDebugEnabled, fCursorAnimationEnabled,
		fCursorAnimationSpeedPercent, fCursorAnimationIdleDelayMs);
}


void
ScreenSettings::_SaveGpuFile() const
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;
	path.Append(kGpuSettingsFileName);

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK)
		fPerScreen.Flatten(&file);
}


void
ScreenSettings::SetWindowFrame(BRect frame)
{
	fWindowFrame = frame;
	_WriteLegacyFile();
}


bool
ScreenSettings::HardwareCursorEnabled(const BString& key) const
{
	if (key.IsEmpty())
		return fHardwareCursorEnabled;

	bool enabled = false;
	fPerScreen.FindBool(_Key("hwcursor", key), &enabled);
	return enabled;
}


void
ScreenSettings::SetHardwareCursorEnabled(const BString& key,
	int32 screenIndex, bool enabled)
{
	if (key.IsEmpty()) {
		fHardwareCursorEnabled = enabled;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("hwcursor", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddBool(fullKey, enabled);
		_SaveGpuFile();
	}

	BMessage msg(AS_SET_HW_CUR_BITMAP_ENABLED);
	msg.AddBool("enable", enabled);
	msg.AddInt32("screen", screenIndex);
	BMessenger appServerMessenger("application/x-vnd.Haiku-app_server");
	appServerMessenger.SendMessage(&msg);
}


bool
ScreenSettings::Acceleration2DEnabled(const BString& key) const
{
	if (key.IsEmpty())
		return fAcceleration2DEnabled;

	bool enabled = false;
	fPerScreen.FindBool(_Key("accel2d", key), &enabled);
	return enabled;
}


void
ScreenSettings::SetAcceleration2DEnabled(const BString& key,
	int32 screenIndex, bool enabled)
{
	if (key.IsEmpty()) {
		fAcceleration2DEnabled = enabled;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("accel2d", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddBool(fullKey, enabled);
		_SaveGpuFile();
	}

	BMessage msg(AS_SET_2D_ACCELERATION_ENABLED);
	msg.AddBool("enable", enabled);
	msg.AddInt32("screen", screenIndex);
	BMessenger appServerMessenger("application/x-vnd.Haiku-app_server");
	appServerMessenger.SendMessage(&msg);
}


void
ScreenSettings::SetCompositor2DEnabled(bool enabled)
{
	fCompositor2DEnabled = enabled;
	_WriteLegacyFile();

	BMessage msg(AS_SET_2D_COMPOSITOR_ENABLED);
	msg.AddBool("enable", enabled);
	BMessenger appServerMessenger("application/x-vnd.Haiku-app_server");
	appServerMessenger.SendMessage(&msg);
}


bool
ScreenSettings::Visual2DDebugEnabled(const BString& key) const
{
	if (key.IsEmpty())
		return fVisual2DDebugEnabled;

	bool enabled = false;
	fPerScreen.FindBool(_Key("debug2d", key), &enabled);
	return enabled;
}


void
ScreenSettings::SetVisual2DDebugEnabled(const BString& key,
	int32 screenIndex, bool enabled)
{
	if (key.IsEmpty()) {
		fVisual2DDebugEnabled = enabled;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("debug2d", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddBool(fullKey, enabled);
		_SaveGpuFile();
	}

	BMessage msg(AS_SET_2D_DEBUG_ENABLED);
	msg.AddBool("enable", enabled);
	msg.AddInt32("screen", screenIndex);
	BMessenger appServerMessenger("application/x-vnd.Haiku-app_server");
	appServerMessenger.SendMessage(&msg);
}


bool
ScreenSettings::CursorAnimationEnabled(const BString& key) const
{
	if (key.IsEmpty())
		return fCursorAnimationEnabled;

	bool enabled = false;
	fPerScreen.FindBool(_Key("cursorani", key), &enabled);
	return enabled;
}


int32
ScreenSettings::CursorAnimationSpeedPercent(const BString& key) const
{
	if (key.IsEmpty())
		return fCursorAnimationSpeedPercent;

	int32 percent = 100;
	fPerScreen.FindInt32(_Key("cursoranispeed", key), &percent);
	return percent;
}


int32
ScreenSettings::CursorAnimationIdleDelayMs(const BString& key) const
{
	if (key.IsEmpty())
		return fCursorAnimationIdleDelayMs;

	int32 delay = 0;
	fPerScreen.FindInt32(_Key("cursoranidelay", key), &delay);
	return delay;
}


void
ScreenSettings::SetCursorAnimationEnabled(const BString& key,
	int32 screenIndex, bool enabled)
{
	if (key.IsEmpty()) {
		fCursorAnimationEnabled = enabled;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("cursorani", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddBool(fullKey, enabled);
		_SaveGpuFile();
	}
	send_cursor_animation_settings(screenIndex, enabled,
		CursorAnimationSpeedPercent(key), CursorAnimationIdleDelayMs(key));
}


void
ScreenSettings::SetCursorAnimationSpeedPercent(const BString& key,
	int32 screenIndex, int32 percent)
{
	if (percent < 10)
		percent = 10;

	if (key.IsEmpty()) {
		fCursorAnimationSpeedPercent = percent;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("cursoranispeed", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddInt32(fullKey, percent);
		_SaveGpuFile();
	}
	send_cursor_animation_settings(screenIndex, CursorAnimationEnabled(key),
		percent, CursorAnimationIdleDelayMs(key));
}


void
ScreenSettings::SetCursorAnimationIdleDelayMs(const BString& key,
	int32 screenIndex, int32 delayMs)
{
	if (delayMs < 0)
		delayMs = 0;

	if (key.IsEmpty()) {
		fCursorAnimationIdleDelayMs = delayMs;
		_WriteLegacyFile();
	} else {
		BString fullKey = _Key("cursoranidelay", key);
		fPerScreen.RemoveName(fullKey);
		fPerScreen.AddInt32(fullKey, delayMs);
		_SaveGpuFile();
	}
	send_cursor_animation_settings(screenIndex, CursorAnimationEnabled(key),
		CursorAnimationSpeedPercent(key), delayMs);
}
