/*****************************************************************************\
 * Tseng Labs ET6000, ET6100 and ET6300 graphics driver for BeOS 5.
 * Copyright (c) 2003-2004, Evgeniy Vladimirovich Bobkov.
 *
 * Hardware cursor enable/position/color-load register sequence translated
 * from xf86-video-tseng's tseng_cursor.c (TsengShowCursor, TsengHideCursor,
 * TsengSetCursorPosition, TsengSetCursorColors; ET6000 branch only):
 *   Copyright 2000 Rainer Keller, <Rainer.Keller@studmail.uni-stuttgart.de>
 *   Copyright 1990,91 Thomas Roell, Dinkelscherben, Germany.
 * See /boot/home/Progjets/xf86-video-tseng/COPYING for the full license.
 * The actual register pokes live in the kernel driver (driver.c) -- these
 * are legacy I/O-space ports, which userland accelerants cannot access
 * directly, so this file talks to them via ioctl(). Only the cursor pixel
 * data itself (a plain VRAM write) happens directly from here.
\*****************************************************************************/

#include "GlobalData.h"
#include "generic.h"
#include <string.h>
#include <math.h>
#include <sys/ioctl.h>


/*****************************************************************************/
/*
 * Animated hardware cursor: a dedicated thread recycles the frames
 * uploaded via SET_CURSOR_BITMAP, reprogramming only the frame-address
 * register on a timer. Same scheme as this fork's other drivers
 * (matrox/kyro/radeon_hd/ati).
 */
typedef struct {
	bool		running;
	bool		terminate;
	float		speedFactor;
	bigtime_t	frameInterval;
	bigtime_t	startDelay;
	uint32		uploadedFrameCount;
	uint32		nextUploadFrame;
	uint32		currentFrame;
	sem_id		semaphore;
	thread_id	thread;
} et6000_cursor_animation_state;

static et6000_cursor_animation_state sCursorAnimation = {
	false, false, 10.0f, 100000, 0, 1, 0, 0, -1, -1
};


static void
et6000CursorSetFrameAddress(uint32 frameIndex)
{
	ET6000CursorAddress ca;
	ca.magic = ET6000_PRIVATE_DATA_MAGIC;
	ca.offset = si->cursorBaseOffset + frameIndex * ET6000_CURSOR_FRAME_SIZE;
	ioctl(fd, ET6000_CURSOR_SET_ADDRESS, &ca, sizeof(ca));
	si->cursorActiveFrame = frameIndex;
}


static status_t
et6000_cursor_animation_thread(void* cookie)
{
	(void)cookie;

	while (!sCursorAnimation.terminate) {
		bigtime_t interval = sCursorAnimation.frameInterval;
		bigtime_t timeout;
		status_t status;

		if (sCursorAnimation.currentFrame == 0 && sCursorAnimation.startDelay > 0)
			interval += sCursorAnimation.startDelay;

		timeout = sCursorAnimation.running ? interval : 500000;
		status = acquire_sem_etc(sCursorAnimation.semaphore, 1,
			B_RELATIVE_TIMEOUT | B_CAN_INTERRUPT, timeout);
		if (sCursorAnimation.terminate)
			break;

		if (!sCursorAnimation.running || sCursorAnimation.uploadedFrameCount < 2)
			continue;
		if (status != B_TIMED_OUT)
			continue;

		sCursorAnimation.currentFrame++;
		if (sCursorAnimation.currentFrame >= sCursorAnimation.uploadedFrameCount)
			sCursorAnimation.currentFrame = 0;

		et6000CursorSetFrameAddress(sCursorAnimation.currentFrame);
	}

	return B_OK;
}


static status_t
et6000_ensure_animation_thread(void)
{
	if (sCursorAnimation.thread >= B_OK)
		return B_OK;

	sCursorAnimation.semaphore = create_sem(0, "et6x00 cursor ani");
	if (sCursorAnimation.semaphore < B_OK)
		return sCursorAnimation.semaphore;

	sCursorAnimation.terminate = false;
	sCursorAnimation.thread = spawn_thread(et6000_cursor_animation_thread,
		"et6x00 cursor ani", B_DISPLAY_PRIORITY, NULL);
	if (sCursorAnimation.thread < B_OK) {
		delete_sem(sCursorAnimation.semaphore);
		sCursorAnimation.semaphore = -1;
		return sCursorAnimation.thread;
	}

	resume_thread(sCursorAnimation.thread);
	return B_OK;
}


void
et6000_cursor_animation_uninit(void)
{
	if (sCursorAnimation.thread >= B_OK) {
		status_t result;
		sCursorAnimation.terminate = true;
		if (sCursorAnimation.semaphore >= B_OK)
			release_sem(sCursorAnimation.semaphore);
		wait_for_thread(sCursorAnimation.thread, &result);
	}
	if (sCursorAnimation.semaphore >= B_OK)
		delete_sem(sCursorAnimation.semaphore);

	sCursorAnimation.running = false;
	sCursorAnimation.terminate = false;
	sCursorAnimation.uploadedFrameCount = 1;
	sCursorAnimation.nextUploadFrame = 0;
	sCursorAnimation.currentFrame = 0;
	sCursorAnimation.semaphore = -1;
	sCursorAnimation.thread = -1;
}


/*****************************************************************************/
/*
 * Convert a B_RGBA32 cursor bitmap into the ET6000's native 64x64,
 * 2-bits-per-pixel format: 16 bytes/scanline (4 pixels/byte, MSB-first),
 * 1024 bytes total. Per-pixel 2-bit value: bit1 = mask (1 = opaque,
 * 0 = transparent), bit0 = color select (1 = foreground, 0 = background).
 *
 * NOTE: this bit layout is a reasonable reading of XAA's
 * HARDWARE_CURSOR_SOURCE_MASK_INTERLEAVE_1 / AND_SOURCE_WITH_MASK /
 * INVERT_MASK flags (tseng_cursor.c's TsengHWCursorInit) but is NOT
 * confirmed against real hardware -- xf86-video-tseng never exposes the
 * raw bits itself, XAA core does the packing. If the cursor shows up
 * inverted or garbled on real hardware, this is the one place to fix
 * (try swapping which bit is mask vs. color first).
 */
static void
et6000ConvertCursorToFrame(uint16 width, uint16 height, uint16 bytesPerRow,
	const uint8* bitmapData, uint8* frame)
{
	uint16 x, y;

	memset(frame, 0x00, ET6000_CURSOR_FRAME_SIZE);

	for (y = 0; y < height && y < 64; y++) {
		const uint8* srcRow = bitmapData + y * bytesPerRow;
		uint8* destRow = frame + y * 16;

		for (x = 0; x < width && x < 64; x++) {
			const uint8* pixel = srcRow + x * 4;
			uint8 b = pixel[0];
			uint8 g = pixel[1];
			uint8 r = pixel[2];
			uint8 a = pixel[3];
			uint8 val = 0; /* 00 = transparent */

			if (a >= 128) {
				uint32 luma = (r + g + b) / 3;
				val = 0x02 /* mask: opaque */ | (luma > 128 ? 0x01 : 0x00);
			}

			{
				uint16 byteIndex = x / 4;
				uint8 bitShift = (uint8)((3 - (x % 4)) * 2);
				destRow[byteIndex] |= (uint8)(val << bitShift);
			}
		}
	}
}


/*****************************************************************************/
static status_t
et6000UploadCursorFrame(uint16 width, uint16 height, uint16 hotX, uint16 hotY,
	uint16 bytesPerRow, const uint8* bitmapData)
{
	uint8* frame;
	uint32 targetFrame;
	ET6000CursorColors cc;

	if (width > 64 || height > 64)
		return B_ERROR;

	if (et6000_ensure_animation_thread() != B_OK)
		return B_ERROR;

	if (!sCursorAnimation.running) {
		if (sCursorAnimation.nextUploadFrame == 0)
			sCursorAnimation.uploadedFrameCount = 0;
		sCursorAnimation.currentFrame = sCursorAnimation.nextUploadFrame;
	}

	targetFrame = sCursorAnimation.running
		? sCursorAnimation.currentFrame : sCursorAnimation.nextUploadFrame;
	if (targetFrame >= ET6000_CURSOR_MAX_FRAMES)
		targetFrame = 0;

	frame = (uint8*)localMemory + si->cursorBaseOffset
		+ targetFrame * ET6000_CURSOR_FRAME_SIZE;
	et6000ConvertCursorToFrame(width, height, bytesPerRow, bitmapData, frame);

	si->cursor.hot_x = hotX;
	si->cursor.hot_y = hotY;
	si->cursor.width = width;
	si->cursor.height = height;

	/* ET6000 only has two cursor colors (fg/bg), no third blend color --
	 * white foreground, black background, matching the luma threshold
	 * et6000ConvertCursorToFrame() already applies. 6-bit packed
	 * (2 bits/component): white = 0x3f, black = 0x00. */
	cc.magic = ET6000_PRIVATE_DATA_MAGIC;
	cc.fg = 0x3f;
	cc.bg = 0x00;
	ioctl(fd, ET6000_CURSOR_SET_COLORS, &cc, sizeof(cc));

	/* Only point the hardware at this slot if it's actually the one that
	 * should be on screen right now -- same reasoning as this fork's
	 * other animated-cursor drivers: frame 0 of a fresh upload burst, or
	 * whatever frame the animation thread is currently displaying if a
	 * reupload happens mid-playback. */
	if (sCursorAnimation.running || targetFrame == 0)
		et6000CursorSetFrameAddress(targetFrame);

	if (!sCursorAnimation.running) {
		sCursorAnimation.nextUploadFrame =
			(targetFrame + 1 < ET6000_CURSOR_MAX_FRAMES) ? targetFrame + 1 : 0;
		if (sCursorAnimation.uploadedFrameCount < targetFrame + 1)
			sCursorAnimation.uploadedFrameCount = targetFrame + 1;
	}

	si->cursorFrameCount = sCursorAnimation.uploadedFrameCount;

	return B_OK;
}


/*****************************************************************************/
/*
 * Legacy 16x16 monochrome AND/XOR cursor hook. Standard semantics:
 * transparent where AND=1, otherwise colored per XOR (0 = background,
 * 1 = foreground). Placed at the top-left of the 64x64 hardware frame,
 * rest left transparent.
 */
status_t
SET_CURSOR_SHAPE(uint16 width, uint16 height, uint16 hot_x, uint16 hot_y,
	uint8* andMask, uint8* xorMask)
{
	uint8 frame[ET6000_CURSOR_FRAME_SIZE];
	ET6000CursorColors cc;
	uint16 x, y;

	if (width != 16 || height != 16)
		return B_ERROR;
	if (hot_x >= width || hot_y >= height)
		return B_ERROR;

	memset(frame, 0x00, sizeof(frame));

	for (y = 0; y < 16; y++) {
		uint8* destRow = frame + y * 16;
		for (x = 0; x < 16; x++) {
			uint8 andBit = (andMask[y * 2 + x / 8] >> (7 - (x % 8))) & 1;
			uint8 xorBit = (xorMask[y * 2 + x / 8] >> (7 - (x % 8))) & 1;
			uint8 val = andBit ? 0x00 : (0x02 | xorBit);
			uint16 byteIndex = x / 4;
			uint8 bitShift = (uint8)((3 - (x % 4)) * 2);
			destRow[byteIndex] |= (uint8)(val << bitShift);
		}
	}

	if (et6000_ensure_animation_thread() != B_OK)
		return B_ERROR;

	memcpy((uint8*)localMemory + si->cursorBaseOffset, frame, sizeof(frame));

	si->cursor.width = width;
	si->cursor.height = height;
	si->cursor.hot_x = hot_x;
	si->cursor.hot_y = hot_y;

	cc.magic = ET6000_PRIVATE_DATA_MAGIC;
	cc.fg = 0x3f;
	cc.bg = 0x00;
	ioctl(fd, ET6000_CURSOR_SET_COLORS, &cc, sizeof(cc));
	et6000CursorSetFrameAddress(0);

	sCursorAnimation.uploadedFrameCount = 1;
	sCursorAnimation.nextUploadFrame = 0;
	si->cursorFrameCount = 1;

	return B_OK;
}


/*****************************************************************************/
void
MOVE_CURSOR(uint16 x, uint16 y)
{
	ET6000CursorPosition cp;

	if (x >= si->dm.virtual_width)
		x = si->dm.virtual_width - 1;
	if (y >= si->dm.virtual_height)
		y = si->dm.virtual_height - 1;

	si->cursor.x = x;
	si->cursor.y = y;

	cp.magic = ET6000_PRIVATE_DATA_MAGIC;
	cp.x = (int16)(x - si->cursor.hot_x);
	cp.y = (int16)(y - si->cursor.hot_y);
	ioctl(fd, ET6000_CURSOR_SET_POSITION, &cp, sizeof(cp));
}


/*****************************************************************************/
void
SHOW_CURSOR(bool is_visible)
{
	ET6000CursorEnable ce;

	si->cursor.is_visible = is_visible;

	ce.magic = ET6000_PRIVATE_DATA_MAGIC;
	ce.enable = is_visible;
	ioctl(fd, ET6000_CURSOR_SET_ENABLE, &ce, sizeof(ce));
}


/*****************************************************************************/
uint32
GET_CURSOR_BITS(void)
{
	/* fg/bg only, no third blend color -- same meaning as this fork's
	 * other drivers' "1 bit" pre-G-series case. */
	return 1;
}


status_t
SET_CURSOR_BITMAP(uint16 width, uint16 height, uint16 hotX, uint16 hotY,
	color_space colorSpace, uint16 bytesPerRow, const uint8* bitmapData)
{
	(void)colorSpace; /* assumed B_RGBA32, same as this fork's other drivers */
	return et6000UploadCursorFrame(width, height, hotX, hotY, bytesPerRow, bitmapData);
}


/*****************************************************************************/
bool
SUPPORTS_CURSOR_ANI(void)
{
	return si->settings.hardcursor && si->cursorFrameCount >= 2;
}


uint32
CURSOR_SUPPORTED_FRAMES(void)
{
	if (!SUPPORTS_CURSOR_ANI())
		return 0;
	return si->cursorFrameCount - 1;
}


status_t
START_CURSOR_ANI(void)
{
	if (!SUPPORTS_CURSOR_ANI())
		return B_NOT_SUPPORTED;
	if (sCursorAnimation.uploadedFrameCount < 2)
		return B_BAD_VALUE;
	if (et6000_ensure_animation_thread() != B_OK)
		return B_ERROR;

	sCursorAnimation.currentFrame = 0;
	et6000CursorSetFrameAddress(0);

	sCursorAnimation.running = true;
	if (sCursorAnimation.semaphore >= B_OK)
		release_sem(sCursorAnimation.semaphore);
	return B_OK;
}


status_t
STOP_CURSOR_ANI(void)
{
	if (!SUPPORTS_CURSOR_ANI())
		return B_NOT_SUPPORTED;

	sCursorAnimation.running = false;
	sCursorAnimation.currentFrame = 0;
	sCursorAnimation.nextUploadFrame = 0;

	et6000CursorSetFrameAddress(0);
	return B_OK;
}


status_t
SET_CURSOR_ANI_SPEED(float speedFactor)
{
	if (!SUPPORTS_CURSOR_ANI())
		return B_NOT_SUPPORTED;
	if (!isfinite(speedFactor) || speedFactor <= 0.0f)
		return B_BAD_VALUE;

	sCursorAnimation.speedFactor = speedFactor;
	sCursorAnimation.frameInterval = (bigtime_t)(1000000.0f / speedFactor);
	if (sCursorAnimation.frameInterval < 5000)
		sCursorAnimation.frameInterval = 5000;
	return B_OK;
}


status_t
SET_CURSOR_ANI_START_DELAY(uint32 startDelayMs)
{
	if (!SUPPORTS_CURSOR_ANI())
		return B_NOT_SUPPORTED;
	sCursorAnimation.startDelay = (bigtime_t)startDelayMs * 1000;
	return B_OK;
}
