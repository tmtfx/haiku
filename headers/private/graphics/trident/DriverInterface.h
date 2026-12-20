/*
 * Copyright 1992-2003, Alan Hourihane. All rights reserved.
 * Copyright 2026, Fabio Tomat. All rights reserved.
 * Copyright 2026, Gemini CLI. All rights reserved.
 *
 * SPDX-License-Identifier: HPND
 *
 * No code here is copied from xf86-video-trident; the ioctl ABI and
 * structures declared in this header (TRIDENT_GET_PRIVATE_DATA and
 * friends) are Haiku-specific. It carries Alan Hourihane's copyright
 * notice for consistency with the rest of this driver/accelerant
 * module - see accel.h, mode.cpp, cursor.cpp, driver.cpp, i2c.cpp,
 * overlay.cpp and power.cpp for the specific ported algorithms, each
 * cited at its own point of use. (An earlier commit in this module's
 * history declared the whole module MIT-licensed; it is not.)
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that the above copyright notice appear in all copies and that both that
 * copyright notice and this permission notice appear in supporting
 * documentation, and that the name of Alan Hourihane not be used in
 * advertising or publicity pertaining to distribution of the software
 * without specific, written prior permission. Alan Hourihane makes no
 * representations about the suitability of this software for any purpose.
 * It is provided "as is" without express or implied warranty.
 *
 * ALAN HOURIHANE DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE,
 * INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO
 * EVENT SHALL ALAN HOURIHANE BE LIABLE FOR ANY SPECIAL, INDIRECT OR
 * CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE,
 * DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
 * TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 *
 * Authors:
 *		Alan Hourihane <alanh@fairlite.demon.co.uk>
 *		Fabio Tomat <f.t.public@gmail.com>
 *		Gemini CLI <gemini-cli@google.com>
 */
#ifndef TRIDENT_DRIVERINTERFACE_H
#define TRIDENT_DRIVERINTERFACE_H


#include <Accelerant.h>
#include <GraphicsDefs.h>
#include <Drivers.h>
#include <edid.h>


#define ENABLE_DEBUG_TRACE

#define TRIDENT_MAX_CURSOR_FRAMES 16
	// Maximum animated hardware cursor frame buffers (matches
	// ServerCursor::B_CURSOR_MAX_ANIMATION_FRAMES in the app_server)


struct Benaphore {
	sem_id	sem;
	int32	count;

	status_t Init(const char* name)
	{
		count = 0;
		sem = create_sem(0, name);
		return sem < 0 ? sem : B_OK;
	}

	status_t Acquire()
	{
		if (atomic_add(&count, 1) > 0)
			return acquire_sem(sem);
		return B_OK;
	}

	status_t Release()
	{
		if (atomic_add(&count, -1) > 1)
			return release_sem(sem);
		return B_OK;
	}

	void Delete()	{ delete_sem(sem); }
};


#define TRIDENT_PRIVATE_DATA_MAGIC	0x9880

enum {
	TRIDENT_GET_PRIVATE_DATA = B_DEVICE_OP_CODES_END + 1,
	TRIDENT_DEVICE_NAME,
	TRIDENT_GET_EDID,
	TRIDENT_RUN_INTERRUPTS,
	TRIDENT_GET_PIO, // UNUSED
	TRIDENT_SET_PIO, // UNUSED
	TRIDENT_ENABLE_MMIO,
	// Multi-GPU: whether this device owns the boot loader's
	// FRAME_BUFFER_BOOT_INFO (see headers/private/graphics/common/
	// boot_primary_ownership.h). Returns a bool.
	TRIDENT_IS_BOOT_PRIMARY,
};


struct TridentGetSetPIO {
	uint32	magic;
	uint16	offset;
	uint8	size;
	uint32	value;
}; // UNUSED


enum ChipType {
	TRIDENT_BLADE3D = 1,
};


struct DisplayModeEx : display_mode {
	uint32	bpp;
	uint32	bytesPerRow;
};

typedef struct {
	char	accelerant[B_FILE_NAME_LENGTH];
	bool	dumprom;
	uint32 	memory;		/* Forza riconoscimento memoria */
	bool	hardcursor;
	uint32	cursorbits;
} trident_settings;

struct SharedInfo {
	// Device ID info
	uint16	vendorID;
	uint16	deviceID;
	uint8	revision;
	uint32	chipType;
	char	chipName[32];

	bool	bAccelerantInUse;
	bool	bInterruptAssigned;

	bool	bDisableHdwCursor;
	bool	bDisableAccelDraw;

	sem_id	vertBlankSem;

	// Memory mappings
	area_id	regsArea;			// mapped BAR 1
	area_id	videoMemArea;		// mapped BAR 0
	addr_t	videoMemAddr;
	phys_addr_t	videoMemPCI;
	uint32	videoMemSize;

	uint32	cursorOffset;		// offset of cursor in video memory (frame 0)
	uint32	cursorFrameCount;	// number of reserved animated cursor frame slots (>= 1)
	uint32	cursorFrameOffsets[TRIDENT_MAX_CURSOR_FRAMES];
	uint32	frameBufferOffset;
	uint32	maxFrameBufferSize;

	// Color spaces
	color_space	colorSpaces[6];
	uint32	colorSpaceCount;

	// List of screen modes
	area_id	modeArea;
	uint32	modeCount;

	uint16	cursorHotX;
	uint16	cursorHotY;

	DisplayModeEx displayMode;
	uint32	dpmsMode;

	int32	commonCmd;

	edid1_info	edidInfo;
	bool		bHaveEDID;
	bool		bypassEdid;	// edidInfo is an override (trident.settings
						// "edid" or B_SET_EDID_INFO): don't probe I2C/BIOS

	Benaphore	engineLock;

	bool	has_boot_info;
	uint32	boot_width;
	uint32	boot_height;
	uint32	boot_depth;
	trident_settings settings;
};

struct TridentGetPrivateData {
	uint32	magic;
	area_id	sharedInfoArea;
};


#endif	// TRIDENT_DRIVERINTERFACE_H
