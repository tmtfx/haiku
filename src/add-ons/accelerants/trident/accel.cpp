/*
 * Copyright 1992-2003, Alan Hourihane. All rights reserved.
 * Copyright 2026, Fabio Tomat. All rights reserved.
 * Copyright 2026, Gemini CLI. All rights reserved.
 *
 * SPDX-License-Identifier: HPND
 *
 * No code in this file is copied from xf86-video-trident; it carries
 * Alan Hourihane's copyright notice for consistency with the rest of
 * this driver/accelerant module - see accel.h, mode.cpp, cursor.cpp,
 * driver.cpp, i2c.cpp, overlay.cpp and power.cpp for the specific
 * ported algorithms, each cited at its own point of use. (An earlier
 * commit in this module's history declared the whole module
 * MIT-licensed; it is not.)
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


#include "accel.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>


AccelerantInfo gInfo;


static status_t 
InitCommon(int fileDesc)
{
	gInfo.deviceFileDesc = fileDesc;

	TridentGetPrivateData gpd;
	gpd.magic = TRIDENT_PRIVATE_DATA_MAGIC;

	status_t result = ioctl(gInfo.deviceFileDesc, TRIDENT_GET_PRIVATE_DATA, &gpd, sizeof(gpd));
	if (result != B_OK)
		return result;

	gInfo.sharedInfoArea = clone_area("Trident shared info", (void**)&(gInfo.sharedInfo),
		B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, gpd.sharedInfoArea);
	if (gInfo.sharedInfoArea < 0)
		return gInfo.sharedInfoArea;

	gInfo.regsArea = clone_area("Trident regs area", (void**)&(gInfo.regs),
		B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, gInfo.sharedInfo->regsArea);
	if (gInfo.regsArea < 0) {
		delete_area(gInfo.sharedInfoArea);
		return gInfo.regsArea;
	}

	return B_OK;
}


static void 
UninitCommon(void)
{
	delete_area(gInfo.regsArea);
	gInfo.regs = 0;

	delete_area(gInfo.sharedInfoArea);
	gInfo.sharedInfo = 0;
}


status_t 
InitAccelerant(int fileDesc)
{
	TRACE("Enter InitAccelerant()\n");

	gInfo.bAccelerantIsClone = false;

	status_t result = InitCommon(fileDesc);
	if (result == B_OK) {
		SharedInfo& si = *gInfo.sharedInfo;

		TRACE("Vendor ID: 0x%X, Device ID: 0x%X\n", si.vendorID, si.deviceID);

		// Reserve as many 4096-byte slots as fit (up to TRIDENT_MAX_CURSOR_FRAMES)
		// at the tail of VRAM for the animated hardware cursor; slot 0 is the
		// normal static cursor.
		{
			uint32 frameCount = TRIDENT_MAX_CURSOR_FRAMES;
			while (frameCount > 1 && si.videoMemSize < (uint64)frameCount * 4096)
				frameCount--;

			uint32 base = si.videoMemSize - frameCount * 4096;

			si.cursorFrameCount = frameCount;
			for (uint32 i = 0; i < frameCount; i++)
				si.cursorFrameOffsets[i] = base + i * 4096;
			si.cursorOffset = si.cursorFrameOffsets[0];
		}
		si.maxFrameBufferSize = si.cursorOffset;

		if (si.bAccelerantInUse) {
			result = B_NOT_ALLOWED;
		} else {
			result = si.engineLock.Init("Trident engine lock");
			if (result == B_OK) {
				si.bAccelerantInUse = true;
			}
		}

		if (result != B_OK)
			UninitCommon();
	}

	TRACE("Leave InitAccelerant(), result: 0x%X\n", result);
	return result;
}


ssize_t 
AccelerantCloneInfoSize(void)
{
	return B_OS_NAME_LENGTH;
}


void 
GetAccelerantCloneInfo(void* data)
{
	ioctl(gInfo.deviceFileDesc, TRIDENT_DEVICE_NAME, data, B_OS_NAME_LENGTH);
}


status_t 
CloneAccelerant(void* data)
{
	TRACE("Enter CloneAccelerant()\n");

	char path[MAXPATHLEN] = "/dev/";
	strcat(path, (const char*)data);

	gInfo.deviceFileDesc = open(path, B_READ_WRITE);
	if (gInfo.deviceFileDesc < 0)
		return errno;

	gInfo.bAccelerantIsClone = true;

	status_t result = InitCommon(gInfo.deviceFileDesc);
	if (result != B_OK) {
		close(gInfo.deviceFileDesc);
		return result;
	}

	result = gInfo.modeListArea = clone_area("Trident cloned display_modes",
		(void**) &gInfo.modeList, B_ANY_ADDRESS, B_READ_AREA,
		gInfo.sharedInfo->modeArea);
	if (result < 0) {
		UninitCommon();
		close(gInfo.deviceFileDesc);
		return result;
	}

	TRACE("Leave CloneAccelerant()\n");
	return B_OK;
}


void
UninitAccelerant(void)
{
	CursorAnimationUninit();

	delete_area(gInfo.modeListArea);
	gInfo.modeList = NULL;

	UninitCommon();

	if (gInfo.bAccelerantIsClone)
		close(gInfo.deviceFileDesc);
}


sem_id 
AccelerantRetraceSemaphore(void)
{
	return B_ERROR;
}


status_t 
GetAccelerantDeviceInfo(accelerant_device_info* adi)
{
	SharedInfo& si = *gInfo.sharedInfo;

	adi->version = 1;
	strcpy(adi->name, "Trident Chipset");
	strcpy(adi->chipset, si.chipName);
	strcpy(adi->serial_no, "unknown");
	adi->memory = si.maxFrameBufferSize;
	adi->dac_speed = 230;

	return B_OK;
}


bool
IsBootPrimary(void)
{
	// Multi-GPU: see boot_primary_hook.h -- only the kernel driver can
	// call get_boot_item(), so ask it via TRIDENT_IS_BOOT_PRIMARY.
	bool isPrimary = false;
	if (ioctl(gInfo.deviceFileDesc, TRIDENT_IS_BOOT_PRIMARY, &isPrimary,
			sizeof(isPrimary)) != B_OK) {
		return false;
	}

	return isPrimary;
}
