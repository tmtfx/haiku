/*
 * Copyright 2001-2016 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus, superstippi@gmx.de
 *		DarkWyrm, bpmagic@columbus.rr.com
 *		Axel Dörfler, axeld@pinc-software.de
 *		Michael Lotz, mmlr@mlotz.ch
 *		John Scipione, jscipione@gmail.com
 *		Fabio Tomat, f.t.public@gmail.com
 */


//!	Accelerant based HWInterface implementation


#include "AccelerantHWInterface.h"

#include <new>

#include <ctype.h>
#include <dirent.h>
#include <edid.h>
#include <driver_settings.h>
#include <graphic_driver.h>
#include <image.h>
#include <safemode_defs.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <syscalls.h>
#include <syslog.h>
#include <unistd.h>

#include <Accelerant.h>
#include <Cursor.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <Path.h>
#include <PathFinder.h>
#include <String.h>
#include <StringList.h>
#include <File.h>

#include "AccelerantBuffer.h"
#include "MallocBuffer.h"
#include "Overlay.h"
#include "RGBColor.h"
#include "ServerConfig.h"
#include "ServerCursor.h"
#include "ServerProtocol.h"
#include "SystemPalette.h"


using std::nothrow;


#ifdef DEBUG_DRIVER_MODULE
#	include <stdio.h>
#	define ATRACE(x) printf x
#else
#	define ATRACE(x) ;
#endif


const int32 kDefaultParamsCount = 64;


bool
operator==(const display_mode& a, const display_mode& b)
{
	return memcmp(&a, &b, sizeof(display_mode)) == 0;
}


bool
use_fail_safe_video_mode()
{
	char buffer[B_FILE_NAME_LENGTH];
	size_t size = sizeof(buffer);

	status_t status = _kern_get_safemode_option(
		B_SAFEMODE_FAIL_SAFE_VIDEO_MODE, buffer, &size);
	if (status == B_OK) {
		if (!strncasecmp(buffer, "true", size)
			|| !strncasecmp(buffer, "yes", size)
			|| !strncasecmp(buffer, "on", size)
			|| !strncasecmp(buffer, "enabled", size)) {
			return true;
		}
	}

	return false;
}


// Visual 2D acceleration debug indicator (3x3 pixels at bottom-right of screen):
// When true:
// - Idle / AGG only: Dark gray (35, 35, 35)
// - Hardware Screen-to-Screen Blit: Red (255, 0, 0)
// - Hardware Fill Rectangle: Green (0, 255, 0)


static void
_Fill3x3(RenderingBuffer* buffer, uint8 r, uint8 g, uint8 b)
{
	if (buffer == NULL || buffer->Bits() == NULL)
		return;

	int32 width = buffer->Width();
	int32 height = buffer->Height();
	if (width < 3 || height < 3)
		return;

	uint8* base = (uint8*)buffer->Bits();
	uint32 bpr = buffer->BytesPerRow();
	color_space cs = buffer->ColorSpace();

	int32 startX = width - 3;
	int32 startY = height - 3;

	for (int32 y = startY; y < height; y++) {
		uint8* row = base + y * bpr;
		for (int32 x = startX; x < width; x++) {
			switch (cs) {
				case B_RGB32:
				case B_RGBA32:
				case B_RGB32_BIG:
				case B_RGBA32_BIG:
				{
					uint32* pixel = (uint32*)(row + x * 4);
					*pixel = (uint32)((255 << 24) | (r << 16) | (g << 8) | b);
					break;
				}
				case B_RGB16:
				case B_RGB16_BIG:
				{
					uint16* pixel = (uint16*)(row + x * 2);
					*pixel = (uint16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
					break;
				}
				case B_RGB15:
				case B_RGBA15:
				case B_RGB15_BIG:
				case B_RGBA15_BIG:
				{
					uint16* pixel = (uint16*)(row + x * 2);
					*pixel = (uint16)(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
					break;
				}
				case B_CMAP8:
				case B_GRAY8:
				{
					uint8* pixel = row + x;
					*pixel = (r > 128 || g > 128) ? 0xFF : 0x00;
					break;
				}
				default:
					break;
			}
		}
	}
}


static void
_Set2DDebugIndicator(AccelerantHWInterface* hw, uint8 r, uint8 g, uint8 b,
	bool updateBackBuffer = false)
{
	if (hw == NULL || !hw->IsVisual2DDebugEnabled())
		return;

	_Fill3x3(hw->FrontBuffer(), r, g, b);
	if (updateBackBuffer)
		_Fill3x3(hw->BackBuffer(), r, g, b);
}


//	#pragma mark - AccelerantHWInterface


AccelerantHWInterface::AccelerantHWInterface(const BString& devicePath)
	:
	AccelerantHWInterface()
{
	fPinnedDevicePath = devicePath;
}


AccelerantHWInterface::AccelerantHWInterface()
	:
	HWInterface(),
	fPinnedDevicePath(),
	fCardFD(-1),
	fAccelerantImage(-1),
	fAccelerantHook(NULL),
	fEngineToken(NULL),
	fSyncToken(),

	// required hooks
	fAccGetModeCount(NULL),
	fAccGetModeList(NULL),
	fAccGetFrameBufferConfig(NULL),
	fAccSetDisplayMode(NULL),
	fAccGetDisplayMode(NULL),
	fAccGetPixelClockLimits(NULL),

	// optional accelerant hooks
	fAccAcquireEngine(NULL),
	fAccReleaseEngine(NULL),
	fAccSyncToToken(NULL),
	fAccGetTimingConstraints(NULL),
	fAccProposeDisplayMode(NULL),
	fAccIsBootPrimary(NULL),
	fAccScreenBlit(NULL),
	fAccFillRect(NULL),
	fAccSetCursorShape(NULL),
	fAccSetCursorBitmap(NULL),
	fAccGetCursorBits(NULL),
	fAccMoveCursor(NULL),
	fAccShowCursor(NULL),
	fAccSupportsCursorAni(NULL),
	fAccCursorSupportedFrames(NULL),
	fAccStartCursorAni(NULL),
	fAccStopCursorAni(NULL),
	fAccSetCursorAniSpeed(NULL),
	fAccSetCursorAniStartDelay(NULL),
	fCursorBits(0),

	// dpms hooks
	fAccDPMSCapabilities(NULL),
	fAccDPMSMode(NULL),
	fAccSetDPMSMode(NULL),

	// brightness hooks
	fAccSetBrightness(NULL),
	fAccGetBrightness(NULL),
	fAccSetEDIDInfo(NULL),

	// overlay hooks
	fAccOverlayCount(NULL),
	fAccOverlaySupportedSpaces(NULL),
	fAccOverlaySupportedFeatures(NULL),
	fAccAllocateOverlayBuffer(NULL),
	fAccReleaseOverlayBuffer(NULL),
	fAccGetOverlayConstraints(NULL),
	fAccAllocateOverlay(NULL),
	fAccReleaseOverlay(NULL),
	fAccConfigureOverlay(NULL),

	fModeCount(0),
	fModeList(NULL),

	fBackBuffer(NULL),
	fFrontBuffer(new (nothrow) AccelerantBuffer()),

	fInitialModeSwitch(true),

	fRetraceSemaphore(B_UNSUPPORTED),

	fRectParams(new (nothrow) fill_rect_params[kDefaultParamsCount]),
	fRectParamsCount(kDefaultParamsCount),
	fBlitParams(new (nothrow) blit_params[kDefaultParamsCount]),
	fBlitParamsCount(kDefaultParamsCount),

	fUserEnableHardwareCursor(true),
	fUserEnableCursorAnimation(false),
	fUserEnable2DAcceleration(false),
	fVisual2DDebug(false),
	fCursorAnimationThread(-1),
	fCursorAnimationSem(-1),
	fCursorAnimationTerminate(false),
	fCursorAnimationActive(false),
	fCursorAnimationRunning(false),
	fCursorAnimationFrameCount(0),
	fCursorAnimationCurrentFrame(0),
	fCursorAnimationGeneration(0),
	fCursorAnimationNextFrameAt(0),
	fCursorAnimationStartAt(0),
	fCursorAnimationLastMoveAt(0),
	fCursorAnimationIdleDelay(0),
	fCursorAnimationFrameDelay(0),
	fCursorAnimationStartDelay(0),
	fCursorAnimationTrigger(ServerCursor::B_CURSOR_ANI_TRIGGER_IMMEDIATE),
	fCursorAnimationSupportedFrames(0),
	fCursorAnimationSpeedFactor(1.0f),
	fUserCursorAnimationSpeedFactor(1.0f),
	fUserCursorAnimationIdleDelayMs(0)
{
	fDisplayMode.virtual_width = 0;
	fDisplayMode.virtual_height = 0;
	fDisplayMode.space = B_RGB32;

	// NOTE: I have no clue what I'm doing here.
	//fSyncToken.counter = 0;
	//fSyncToken.engine_id = 0;
	memset(&fSyncToken, 0, sizeof(sync_token));

	fCursorAnimationSem = create_sem(0, "cursor animation");
	if (fCursorAnimationSem >= B_OK) {
		fCursorAnimationThread = spawn_thread(_CursorAnimationThreadEntry,
			"cursor animation thread", B_DISPLAY_PRIORITY, this);
		if (fCursorAnimationThread >= B_OK)
			resume_thread(fCursorAnimationThread);
		else {
			delete_sem(fCursorAnimationSem);
			fCursorAnimationSem = -1;
		}
	}
}


AccelerantHWInterface::~AccelerantHWInterface()
{
	if (fCursorAnimationThread >= B_OK) {
		fCursorAnimationTerminate = true;
		if (fCursorAnimationSem >= B_OK)
			release_sem(fCursorAnimationSem);
		status_t result;
		wait_for_thread(fCursorAnimationThread, &result);
	}
	if (fCursorAnimationSem >= B_OK)
		delete_sem(fCursorAnimationSem);

	delete[] fRectParams;
	delete[] fBlitParams;

	delete[] fModeList;
}


bool
AccelerantHWInterface::HasSetCursorBitmap() const
{
	return fAccSetCursorBitmap != NULL;
}


bool
AccelerantHWInterface::IsHardwareCursorUserEnabled() const
{
	return fUserEnableHardwareCursor;
}


bool
AccelerantHWInterface::HasAnimatedCursorSupport() const
{
	return fAccSetCursorBitmap != NULL
		&& fAccSupportsCursorAni != NULL
		&& fAccCursorSupportedFrames != NULL
		&& fAccStartCursorAni != NULL
		&& fAccStopCursorAni != NULL
		&& fAccSetCursorAniSpeed != NULL
		&& fAccSupportsCursorAni();
}


bool
AccelerantHWInterface::Has2DAcceleration() const
{
	return fAccAcquireEngine != NULL
		&& (fAccScreenBlit != NULL || fAccFillRect != NULL);
}


/*!	Opens the first available graphics device and initializes it.

	\return B_OK on success or an appropriate error message on failure.
*/
status_t
AccelerantHWInterface::Initialize()
{
	status_t ret = HWInterface::Initialize();

	if (!fRectParams || !fBlitParams)
		return B_NO_MEMORY;

	if (ret >= B_OK) {
		if (fPinnedDevicePath.Length() > 0) {
			// Pinned to a specific, already-enumerated device path (see
			// CollectDevicePaths()) - open exactly this one, no scanning
			// and no vesa/framebuffer fallback. This is what lets
			// ScreenManager bind one AccelerantHWInterface per physical
			// graphics card instead of just the first one found.
			fCardFD = open(fPinnedDevicePath.String(), B_READ_WRITE);
			if (fCardFD >= 0 && _OpenAccelerant(fCardFD) != B_OK) {
				close(fCardFD);
				fCardFD = B_ENTRY_NOT_FOUND;
			}
		} else {
			for (int32 i = 0; fCardFD != B_ENTRY_NOT_FOUND; i++) {
				fCardFD = _OpenGraphicsDevice(i);
				if (fCardFD < 0) {
					ATRACE(("Failed to open graphics device\n"));
					continue;
				}

				if (_OpenAccelerant(fCardFD) == B_OK)
					break;

				close(fCardFD);
				// _OpenAccelerant() failed, try to open next graphics card
			}
		}

		// Read user preference for hardware cursor from user settings Screen_data
		{
			BPath path;
			if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
				path.Append("Screen_data");
				BFile file(path.Path(), B_READ_ONLY);
				if (file.InitCheck() == B_OK) {
					// skip offset
					BPoint offset;
					file.Read(&offset, sizeof(BPoint));
					bool hw = true;
					if (file.Read(&hw, sizeof(bool)) == (ssize_t)sizeof(bool))
						fUserEnableHardwareCursor = hw;
					bool acc = false;
					if (file.Read(&acc, sizeof(bool)) == (ssize_t)sizeof(bool))
						fUserEnable2DAcceleration = acc;
					bool comp = false;
					file.Read(&comp, sizeof(bool));
					bool dbg = false;
					file.Read(&dbg, sizeof(bool));
					bool cursorAnimation = false;
					if (file.Read(&cursorAnimation, sizeof(bool))
							== (ssize_t)sizeof(bool)) {
						fUserEnableCursorAnimation = cursorAnimation;
					}
					int32 animationSpeed = 100;
					if (file.Read(&animationSpeed, sizeof(int32))
							== (ssize_t)sizeof(int32)) {
						fUserCursorAnimationSpeedFactor
							= max_c(0.1f, animationSpeed / 100.0f);
					}
					int32 animationIdleDelayMs = 0;
					if (file.Read(&animationIdleDelayMs, sizeof(int32))
							== (ssize_t)sizeof(int32)) {
						fUserCursorAnimationIdleDelayMs
							= max_c((int32)0, animationIdleDelayMs);
					}
				}
			}
		}

		return fCardFD >= 0 ? B_OK : fCardFD;
	}
	return ret;
}


static void
_CollectDevicePathsRecursive(const char* directory, BStringList& paths)
{
	BEntry entry;
	BDirectory dir(directory);
	while (dir.GetNextEntry(&entry) == B_OK) {
		BPath path;
		entry.GetPath(&path);
		if (!strcmp(path.Path(), "/dev/graphics/vesa")
			|| !strcmp(path.Path(), "/dev/graphics/framebuffer")) {
			continue;
		}

		if (entry.IsDirectory())
			_CollectDevicePathsRecursive(path.Path(), paths);
		else
			paths.Add(path.Path());
	}
}


/*!	Collects every real graphics device path under /dev/graphics/, excluding
	the vesa and framebuffer fallback drivers - one entry per physical card
	that ScreenManager can try to bind an AccelerantHWInterface to.
*/
void
AccelerantHWInterface::CollectDevicePaths(BStringList& paths)
{
	paths.MakeEmpty();
	if (!use_fail_safe_video_mode())
		_CollectDevicePathsRecursive("/dev/graphics/", paths);
}


/*!	Proceeds with a recursive scan, avoiding vesa and framebuffer devices.


	\return Whether a device path matching the \a deviceNumber is found.
*/
bool
AccelerantHWInterface::_RecursiveScan(const char* directory, int deviceNumber, int &count,
	char *_path)
{
	ATRACE(("_RecursiveScan directory: %s\n", directory));

	BEntry entry;
	BDirectory dir(directory);
	while (dir.GetNextEntry(&entry) == B_OK) {
		BPath path;
		entry.GetPath(&path);
		if (!strcmp(path.Path(), "/dev/graphics/vesa")
			|| !strcmp(path.Path(), "/dev/graphics/framebuffer")) {
			continue;
		}

		if (entry.IsDirectory()) {
			if (_RecursiveScan(path.Path(), deviceNumber, count, _path))
				return true;
		} else {
			if (count == deviceNumber) {
				strlcpy(_path, path.Path(), PATH_MAX);
				return true;
			}
			count++;
		}
	}
	return false;
}


/*!	Opens a graphics device for read-write access.

	The \a deviceNumber is relative to the number of graphics devices that can
	be opened. One represents the first card that can be opened (not necessarily
	the first one listed in the directory).

	Graphics drivers must be able to be opened more than once, so we really get
	the first working entry.

	\param deviceNumber Number identifying which graphics card to open
	       (1 for first card).

	\return The file descriptor of the opened graphics device.
*/
int
AccelerantHWInterface::_OpenGraphicsDevice(int deviceNumber)
{
	int device = -1;
	int count = 0;
	if (!use_fail_safe_video_mode()) {
		char path[PATH_MAX];
		if (_RecursiveScan("/dev/graphics/", deviceNumber, count, path))
			device = open(path, B_READ_WRITE);
	}

	// Open VESA or Framebuffer driver if we were not able to get a better one.
	if (device == -1 && count < deviceNumber) {
		device = open("/dev/graphics/vesa", B_READ_WRITE);
		if (device > 0) {
			// store the device, so that we can access the planar blitter
			fVGADevice = device;
		} else {
			device = open("/dev/graphics/framebuffer", B_READ_WRITE);
		}

		if (device < 0)
			return B_ENTRY_NOT_FOUND;
	}

	return device;
}


status_t
AccelerantHWInterface::_OpenAccelerant(int device)
{
	char signature[1024];
	if (ioctl(device, B_GET_ACCELERANT_SIGNATURE,
			&signature, sizeof(signature)) != B_OK) {
		return B_ERROR;
	}

	ATRACE(("accelerant signature is: %s\n", signature));

	fAccelerantImage = -1;

	BString leafPath("/accelerants/");
	leafPath << signature;
	BStringList addOnPaths;
	BPathFinder::FindPaths(B_FIND_PATH_ADD_ONS_DIRECTORY, leafPath.String(),
		addOnPaths);
	int32 count = addOnPaths.CountStrings();
	for (int32 i = 0; i < count; i++) {
		const char* path = addOnPaths.StringAt(i).String();
		struct stat accelerantStat;
		if (stat(path, &accelerantStat) != 0)
			continue;

		ATRACE(("accelerant path is: %s\n", path));

		fAccelerantImage = load_add_on(path);
		if (fAccelerantImage >= 0) {
			if (get_image_symbol(fAccelerantImage, B_ACCELERANT_ENTRY_POINT,
					B_SYMBOL_TYPE_ANY, (void**)(&fAccelerantHook)) != B_OK) {
				ATRACE(("unable to get B_ACCELERANT_ENTRY_POINT\n"));
				unload_add_on(fAccelerantImage);
				fAccelerantImage = -1;
				fAccelerantHook = NULL;
				return B_ERROR;
			}

			init_accelerant initAccelerant;
			initAccelerant = (init_accelerant)fAccelerantHook(
				B_INIT_ACCELERANT, NULL);
			if (!initAccelerant || initAccelerant(device) != B_OK) {
				ATRACE(("InitAccelerant unsuccessful\n"));
				// fAccelerantHook now points into an add-on we're about to
				// unload -- must not survive past this point. Left
				// dangling, a later Shutdown() (e.g. this Screen gets
				// destroyed right after a failed Initialize(), which the
				// multi-GPU per-device path makes a real, common case
				// rather than a near-impossible one) calls straight into
				// unmapped memory via "if (fAccelerantHook != NULL)
				// fAccelerantHook(...)".
				unload_add_on(fAccelerantImage);
				fAccelerantImage = -1;
				fAccelerantHook = NULL;
				return B_ERROR;
			}

			break;
		}
	}

	if (fAccelerantImage < B_OK)
		return B_ERROR;

	if (_SetupDefaultHooks() != B_OK) {
		syslog(LOG_ERR, "Accelerant %s does not export the required hooks.\n",
			signature);

		uninit_accelerant uninitAccelerant = (uninit_accelerant)
			fAccelerantHook(B_UNINIT_ACCELERANT, NULL);
		if (uninitAccelerant != NULL)
			uninitAccelerant();

		unload_add_on(fAccelerantImage);
		fAccelerantImage = -1;
		fAccelerantHook = NULL;
		return B_ERROR;
	}

	return B_OK;
}


status_t
AccelerantHWInterface::_SetupDefaultHooks()
{
	// required
	fAccGetModeCount
		= (accelerant_mode_count)fAccelerantHook(B_ACCELERANT_MODE_COUNT, NULL);
	fAccGetModeList = (get_mode_list)fAccelerantHook(B_GET_MODE_LIST, NULL);
	fAccGetFrameBufferConfig = (get_frame_buffer_config)fAccelerantHook(
		B_GET_FRAME_BUFFER_CONFIG, NULL);
	fAccSetDisplayMode
		= (set_display_mode)fAccelerantHook(B_SET_DISPLAY_MODE, NULL);
	fAccGetDisplayMode
		= (get_display_mode)fAccelerantHook(B_GET_DISPLAY_MODE, NULL);
	fAccGetPixelClockLimits = (get_pixel_clock_limits)fAccelerantHook(
		B_GET_PIXEL_CLOCK_LIMITS, NULL);

	if (!fAccGetFrameBufferConfig || !fAccGetModeCount || !fAccGetModeList
			|| !fAccSetDisplayMode || !fAccGetDisplayMode || !fAccGetPixelClockLimits) {
		return B_ERROR;
	}

	// optional
	fAccAcquireEngine = (acquire_engine)fAccelerantHook(B_ACQUIRE_ENGINE, NULL);
	fAccReleaseEngine = (release_engine)fAccelerantHook(B_RELEASE_ENGINE, NULL);
	fAccSyncToToken = (sync_to_token)fAccelerantHook(B_SYNC_TO_TOKEN, NULL);

	fAccGetTimingConstraints = (get_timing_constraints)fAccelerantHook(
		B_GET_TIMING_CONSTRAINTS, NULL);
	fAccProposeDisplayMode = (propose_display_mode)fAccelerantHook(
		B_PROPOSE_DISPLAY_MODE, NULL);
	fAccGetPreferredDisplayMode = (get_preferred_display_mode)fAccelerantHook(
		B_GET_PREFERRED_DISPLAY_MODE, NULL);
	fAccGetMonitorInfo
		= (get_monitor_info)fAccelerantHook(B_GET_MONITOR_INFO, NULL);
	fAccGetEDIDInfo = (get_edid_info)fAccelerantHook(B_GET_EDID_INFO, NULL);
	fAccIsBootPrimary = (is_boot_primary)fAccelerantHook(
		B_IS_BOOT_PRIMARY_PIRATI, NULL);

	// cursor
	fAccSetCursorShape
		= (set_cursor_shape)fAccelerantHook(B_SET_CURSOR_SHAPE, NULL);
	fAccSetCursorBitmap
		= (set_cursor_bitmap)fAccelerantHook(B_SET_CURSOR_BITMAP, NULL);
	fAccGetCursorBits
		= (get_cursor_bits)fAccelerantHook(B_GET_CURSOR_BITS, NULL);
	fAccMoveCursor = (move_cursor)fAccelerantHook(B_MOVE_CURSOR, NULL);
	fAccShowCursor = (show_cursor)fAccelerantHook(B_SHOW_CURSOR, NULL);
	fAccSupportsCursorAni
		= (supports_cursor_ani)fAccelerantHook(B_SUPPORTS_CURSOR_ANI, NULL);
	fAccCursorSupportedFrames = (cursor_supported_frames)fAccelerantHook(
		B_CURSOR_SUPPORTED_FRAMES, NULL);
	fAccStartCursorAni
		= (start_cursor_ani)fAccelerantHook(B_START_CURSOR_ANI, NULL);
	fAccStopCursorAni
		= (stop_cursor_ani)fAccelerantHook(B_STOP_CURSOR_ANI, NULL);
	fAccSetCursorAniSpeed = (set_cursor_ani_speed)fAccelerantHook(
		B_SET_CURSOR_ANI_SPEED, NULL);
	fAccSetCursorAniStartDelay = (set_cursor_ani_start_delay)fAccelerantHook(
		B_SET_CURSOR_ANI_START_DELAY, NULL);

	fCursorBits = fAccGetCursorBits != NULL ? fAccGetCursorBits() : 0;
	fCursorAnimationSupportedFrames = fAccCursorSupportedFrames != NULL
		? fAccCursorSupportedFrames() : 0;

	// dpms
	fAccDPMSCapabilities
		= (dpms_capabilities)fAccelerantHook(B_DPMS_CAPABILITIES, NULL);
	fAccDPMSMode = (dpms_mode)fAccelerantHook(B_DPMS_MODE, NULL);
	fAccSetDPMSMode = (set_dpms_mode)fAccelerantHook(B_SET_DPMS_MODE, NULL);

	// brightness
	fAccGetBrightness = (get_brightness)fAccelerantHook(B_GET_BRIGHTNESS, NULL);
	fAccSetBrightness = (set_brightness)fAccelerantHook(B_SET_BRIGHTNESS, NULL);

	fAccSetEDIDInfo = (set_edid_info)fAccelerantHook(B_SET_EDID_INFO, NULL);

	return B_OK;
}


void
AccelerantHWInterface::_UpdateHooksAfterModeChange()
{
	// 2D acceleration hooks
	fAccScreenBlit = (screen_to_screen_blit)fAccelerantHook(
		B_SCREEN_TO_SCREEN_BLIT, (void*)&fDisplayMode);
	fAccFillRect = (fill_rectangle)fAccelerantHook(
		B_FILL_RECTANGLE, (void*)&fDisplayMode);

	// pre-query retrace semaphore while under mode-switch write lock
	accelerant_retrace_semaphore AccelerantRetraceSemaphore =
		(accelerant_retrace_semaphore)fAccelerantHook(
			B_ACCELERANT_RETRACE_SEMAPHORE, NULL);
	if (AccelerantRetraceSemaphore != NULL) {
		fRetraceSemaphore = AccelerantRetraceSemaphore();
		if (fRetraceSemaphore < 0)
			fRetraceSemaphore = B_UNSUPPORTED;
	} else {
		fRetraceSemaphore = B_UNSUPPORTED;
	}

	// overlay
	fAccOverlayCount = (overlay_count)fAccelerantHook(B_OVERLAY_COUNT, NULL);
	fAccOverlaySupportedSpaces = (overlay_supported_spaces)fAccelerantHook(
		B_OVERLAY_SUPPORTED_SPACES, NULL);
	fAccOverlaySupportedFeatures = (overlay_supported_features)fAccelerantHook(
		B_OVERLAY_SUPPORTED_FEATURES, NULL);
	fAccAllocateOverlayBuffer = (allocate_overlay_buffer)fAccelerantHook(
		B_ALLOCATE_OVERLAY_BUFFER, NULL);
	fAccReleaseOverlayBuffer = (release_overlay_buffer)fAccelerantHook(
		B_RELEASE_OVERLAY_BUFFER, NULL);
	fAccGetOverlayConstraints = (get_overlay_constraints)fAccelerantHook(
		B_GET_OVERLAY_CONSTRAINTS, NULL);
	fAccAllocateOverlay
		= (allocate_overlay)fAccelerantHook(B_ALLOCATE_OVERLAY, NULL);
	fAccReleaseOverlay
		= (release_overlay)fAccelerantHook(B_RELEASE_OVERLAY, NULL);
	fAccConfigureOverlay
		= (configure_overlay)fAccelerantHook(B_CONFIGURE_OVERLAY, NULL);

	// initialize visual 2D debug indicator to idle dark gray
	if (fVisual2DDebug)
		_Set2DDebugIndicator(this, 35, 35, 35, true);
}


status_t
AccelerantHWInterface::Shutdown()
{
	if (LockExclusiveAccess()) {
		_StopCursorAnimationLocked();
		UnlockExclusiveAccess();
	}

	fAccAcquireEngine = NULL;
	fAccReleaseEngine = NULL;
	fAccSyncToToken = NULL;
	fAccScreenBlit = NULL;
	fAccFillRect = NULL;
	fAccSupportsCursorAni = NULL;
	fAccCursorSupportedFrames = NULL;
	fAccStartCursorAni = NULL;
	fAccStopCursorAni = NULL;
	fAccSetCursorAniSpeed = NULL;
	fAccSetCursorAniStartDelay = NULL;
	fRetraceSemaphore = B_UNSUPPORTED;

	if (fAccelerantHook != NULL) {
		uninit_accelerant uninitAccelerant
			= (uninit_accelerant)fAccelerantHook(B_UNINIT_ACCELERANT, NULL);
		if (uninitAccelerant != NULL)
			uninitAccelerant();

		fAccelerantHook = NULL;
	}

	if (fAccelerantImage >= 0) {
		unload_add_on(fAccelerantImage);
		fAccelerantImage = -1;
	}

	if (fCardFD >= 0) {
		close(fCardFD);
		fCardFD = -1;
	}

	return B_OK;
}


/*!	Finds the mode in the mode list that is closest to the mode specified.
	As long as the mode list is not empty, this method will always succeed.
*/
status_t
AccelerantHWInterface::_FindBestMode(const display_mode& compareMode,
	float compareAspectRatio, display_mode& modeFound, int32 *_diff) const
{
	int32 bestDiff = 0;
	int32 bestIndex = -1;
	for (int32 i = 0; i < fModeCount; i++) {
		display_mode& mode = fModeList[i];
		float aspectRatio = 0;

		if (compareAspectRatio != 0 && mode.timing.v_display != 0)
			aspectRatio = mode.timing.h_display / mode.timing.v_display;

		// compute some random equality score
		// TODO: check if these scores make sense
		int32 diff
			= 1000 * abs(mode.timing.h_display - compareMode.timing.h_display)
			+ 1000 * abs(mode.timing.v_display - compareMode.timing.v_display)
			+ abs(mode.timing.h_total * mode.timing.v_total
					- compareMode.timing.h_total * compareMode.timing.v_total)
				/ 100
			+ abs((int)(mode.timing.pixel_clock - compareMode.timing.pixel_clock))
				/ 100
			+ (int32)(500 * fabs(aspectRatio - compareAspectRatio))
			+ 100 * abs((int)(mode.space - compareMode.space));

		if (bestIndex == -1 || diff < bestDiff) {
			bestDiff = diff;
			bestIndex = i;
		}
	}

	if (bestIndex < 0)
		return B_ERROR;

	modeFound = fModeList[bestIndex];
	if (_diff != 0)
		*_diff = bestDiff;

	return B_OK;
}


/*!	This method is used for the initial mode set only - because that one
	should really not fail.

	Basically we try to set all modes as found in the mode list the driver
	returned, but we start with the one that best fits the originally
	desired mode.

	The mode list must have been retrieved already.
*/
status_t
AccelerantHWInterface::_SetFallbackMode(display_mode& newMode) const
{
	// At first, we search the closest display mode from the list of
	// supported modes - if that fails, we just take one

	if (_FindBestMode(newMode, 0, newMode) == B_OK
		&& fAccSetDisplayMode(&newMode) == B_OK) {
		return B_OK;
	}

	// That failed as well, this looks like a bug in the graphics
	// driver, but we have to try to be as forgiving as possible
	// here - just take the first mode that works!

	for (int32 i = 0; i < fModeCount; i++) {
		newMode = fModeList[i];
		if (fAccSetDisplayMode(&newMode) == B_OK)
			return B_OK;
	}

	// Well, we tried.
	return B_ERROR;
}


status_t
AccelerantHWInterface::SetMode(const display_mode& mode)
{
	AutoWriteLocker _(this);
	// TODO: There are places this function can fail,
	// maybe it needs to roll back changes in case of an
	// error.

	// prevent from doing the unnecessary
	if (fModeCount > 0 && fFrontBuffer.IsSet() && fDisplayMode == mode) {
		// TODO: better comparison of display modes
		return B_OK;
	}

	// some safety checks
	// TODO: more of those!
	if (!_IsValidMode(mode))
		return B_BAD_VALUE;

	if (!fFrontBuffer.IsSet())
		return B_NO_INIT;

	// just try to set the mode - we let the graphics driver
	// approve or deny the request, as it should know best

	display_mode newMode = mode;

	status_t status = B_ERROR;
	if (!use_fail_safe_video_mode() || !fInitialModeSwitch)
		status = fAccSetDisplayMode(&newMode);
	if (status != B_OK) {
		ATRACE(("setting display mode failed\n"));
		if (!fInitialModeSwitch)
			return status;

		if (fModeList == NULL) {
			status = _UpdateModeList();
			if (status != B_OK)
				return status;
		}

		// If this is the initial mode switch, we try a number of fallback
		// modes first, before we have to fail

		status = use_fail_safe_video_mode()
			? B_ERROR : _SetFallbackMode(newMode);
		if (status != B_OK) {
			// The driver doesn't allow us the mode switch - this usually
			// means we have a driver that doesn't allow mode switches at
			// all.
			// All we can do now is to ask the driver which mode we can
			// use - this is always necessary for VESA mode, for example.
			if (fAccGetDisplayMode(&newMode) != B_OK)
				return B_ERROR;

			// TODO: check if the mode returned is valid!
			if (!_IsValidMode(newMode))
				return B_BAD_DATA;

			// TODO: if the mode switch before fails as well, we must forbid
			//	any uses of this class!
			status = B_OK;
		}
	}

	fDisplayMode = newMode;
	fInitialModeSwitch = false;

	// update frontbuffer
	fFrontBuffer->SetDisplayMode(fDisplayMode);
	if (_UpdateFrameBufferConfig() != B_OK) {
		// TODO: if this fails, we're basically toasted - we need to handle this
		//	differently to crashing later on!
		return B_ERROR;
	}

	// Update the frame buffer used by the on-screen KDL
#ifndef HAIKU_TARGET_PLATFORM_LIBBE_TEST
	uint32 depth = (fFrameBufferConfig.bytes_per_row
		/ fFrontBuffer->Width()) << 3;
	if (fDisplayMode.space == B_RGB15)
		depth = 15;

	_kern_frame_buffer_update((addr_t)fFrameBufferConfig.frame_buffer,
		fFrontBuffer->Width(), fFrontBuffer->Height(),
		depth, fFrameBufferConfig.bytes_per_row);
#endif

	_UpdateHooksAfterModeChange();

	// update backbuffer if neccessary
	if (!fBackBuffer.IsSet()
		|| fBackBuffer->Width() != fFrontBuffer->Width()
		|| fBackBuffer->Height() != fFrontBuffer->Height()
		|| (fFrontBuffer->ColorSpace() == B_RGB32 && fBackBuffer.IsSet())) {
		// NOTE: backbuffer is always B_RGBA32, this simplifies the
		// drawing backend implementation tremendously for the time
		// being. The color space conversion is handled in CopyBackToFront()

		fBackBuffer.Unset();

		fBackBuffer.SetTo(new(nothrow) MallocBuffer(
			fFrontBuffer->Width(), fFrontBuffer->Height()));

		status = fBackBuffer.IsSet()
			? fBackBuffer->InitCheck() : B_NO_MEMORY;
		if (status < B_OK) {
			fBackBuffer.Unset();
			return status;
		}
		// clear out backbuffer, alpha is 255 this way
		memset(fBackBuffer->Bits(), 255, fBackBuffer->BitsLength());
	}

	// update color palette configuration if necessary
	if (fDisplayMode.space == B_CMAP8)
		_SetSystemPalette();
	else if (fDisplayMode.space == B_GRAY8)
		_SetGrayscalePalette();

	// notify all listeners about the mode change
	_NotifyFrameBufferChanged();

	return status;
}


void
AccelerantHWInterface::GetMode(display_mode* mode)
{
	if (mode && LockParallelAccess()) {
		*mode = fDisplayMode;
		UnlockParallelAccess();
	}
}


status_t
AccelerantHWInterface::_UpdateModeList()
{
	fModeCount = fAccGetModeCount();
	if (fModeCount <= 0)
		return B_ERROR;

	delete[] fModeList;
	fModeList = new(nothrow) display_mode[fModeCount];
	if (!fModeList)
		return B_NO_MEMORY;

	if (fAccGetModeList(fModeList) != B_OK) {
		ATRACE(("unable to get mode list\n"));
		return B_ERROR;
	}

	return B_OK;
}


status_t
AccelerantHWInterface::_UpdateFrameBufferConfig()
{
	if (fAccGetFrameBufferConfig(&fFrameBufferConfig) != B_OK) {
		ATRACE(("unable to get frame buffer config\n"));
		return B_ERROR;
	}

	fFrontBuffer->SetFrameBufferConfig(fFrameBufferConfig);

	return B_OK;
}


status_t
AccelerantHWInterface::GetDeviceInfo(accelerant_device_info* info)
{
	get_accelerant_device_info GetAccelerantDeviceInfo
		= (get_accelerant_device_info)fAccelerantHook(
			B_GET_ACCELERANT_DEVICE_INFO, NULL);
	if (!GetAccelerantDeviceInfo) {
		ATRACE(("No B_GET_ACCELERANT_DEVICE_INFO hook found\n"));
		return B_UNSUPPORTED;
	}

	return GetAccelerantDeviceInfo(info);
}


status_t
AccelerantHWInterface::GetFrameBufferConfig(frame_buffer_config& config)
{
	config = fFrameBufferConfig;
	return B_OK;
}


status_t
AccelerantHWInterface::GetModeList(display_mode** _modes, uint32* _count)
{
	AutoReadLocker _(this);

	if (_count == NULL || _modes == NULL)
		return B_BAD_VALUE;

	status_t status = B_OK;

	if (fModeList == NULL)
		status = _UpdateModeList();

	if (status >= B_OK) {
		*_modes = new(nothrow) display_mode[fModeCount];
		if (*_modes) {
			*_count = fModeCount;
			memcpy(*_modes, fModeList, sizeof(display_mode) * fModeCount);
		} else {
			*_count = 0;
			status = B_NO_MEMORY;
		}
	}
	return status;
}


status_t
AccelerantHWInterface::GetPixelClockLimits(display_mode *mode, uint32* _low,
	uint32* _high)
{
	if (mode == NULL || _low == NULL || _high == NULL)
		return B_BAD_VALUE;

	AutoReadLocker _(this);
	return fAccGetPixelClockLimits(mode, _low, _high);
}


status_t
AccelerantHWInterface::GetTimingConstraints(
	display_timing_constraints* constraints)
{
	if (constraints == NULL)
		return B_BAD_VALUE;

	AutoReadLocker _(this);

	if (fAccGetTimingConstraints)
		return fAccGetTimingConstraints(constraints);

	return B_UNSUPPORTED;
}


status_t
AccelerantHWInterface::ProposeMode(display_mode* candidate,
	const display_mode* _low, const display_mode* _high)
{
	if (candidate == NULL || _low == NULL || _high == NULL)
		return B_BAD_VALUE;

	AutoReadLocker _(this);

	if (fAccProposeDisplayMode == NULL)
		return B_UNSUPPORTED;

	// avoid const issues
	display_mode high, low;
	high = *_high;
	low = *_low;

	return fAccProposeDisplayMode(candidate, &low, &high);
}


status_t
AccelerantHWInterface::GetPreferredMode(display_mode* preferredMode)
{
	status_t status = B_NOT_SUPPORTED;

	if (fAccGetPreferredDisplayMode != NULL) {
		status = fAccGetPreferredDisplayMode(preferredMode);
		if (status == B_OK)
			return B_OK;
	}

	if (fAccGetEDIDInfo != NULL) {
		edid1_info info;
		uint32 version;
		status = fAccGetEDIDInfo(&info, sizeof(info), &version);
		if (status < B_OK)
			return status;
		if (version != EDID_VERSION_1)
			return B_NOT_SUPPORTED;

		if (fModeList == NULL) {
			status = _UpdateModeList();
			if (status != B_OK)
				return status;
		}

		status = B_NOT_SUPPORTED;
		display_mode bestMode;
		int32 bestDiff = INT_MAX;

		// find preferred mode from EDID info
		for (uint32 i = 0; i < EDID1_NUM_DETAILED_MONITOR_DESC; ++i) {
			if (info.detailed_monitor[i].monitor_desc_type
					!= EDID1_IS_DETAILED_TIMING)
				continue;

			// construct basic mode and find it in the mode list
			const edid1_detailed_timing& timing
				= info.detailed_monitor[i].data.detailed_timing;
			if (timing.h_active < 640 || timing.v_active < 350)
				continue;

			float aspectRatio = 0.0f;
			if (timing.h_size > 0 && timing.v_size > 0)
				aspectRatio = 1.0f * timing.h_size / timing.v_size;

			display_mode modeFound;
			display_mode mode;

			mode.timing.pixel_clock = timing.pixel_clock * 10;
			mode.timing.h_display = timing.h_active;
			mode.timing.h_sync_start = timing.h_active + timing.h_sync_off;
			mode.timing.h_sync_end = mode.timing.h_sync_start
				+ timing.h_sync_width;
			mode.timing.h_total = timing.h_active + timing.h_blank;
			mode.timing.v_display = timing.v_active;
			mode.timing.v_sync_start = timing.v_active + timing.v_sync_off;
			mode.timing.v_sync_end = mode.timing.v_sync_start
				+ timing.v_sync_width;
			mode.timing.v_total = timing.v_active + timing.v_blank;

			mode.space = B_RGB32;
			mode.virtual_width = mode.timing.h_display;
			mode.virtual_height = mode.timing.v_display;

			// TODO: eventually ignore detailed modes for the preferred one
			// if there are more than one usable?
			int32 diff;
			if (_FindBestMode(mode, aspectRatio, modeFound, &diff) == B_OK) {
				status = B_OK;
				if (diff < bestDiff) {
					bestMode = modeFound;
					bestDiff = diff;
				}
			}
		}

		if (status == B_OK)
			*preferredMode = bestMode;
	}

	return status;
}


status_t
AccelerantHWInterface::GetMonitorInfo(monitor_info* info)
{
	status_t status = B_NOT_SUPPORTED;

	if (fAccGetMonitorInfo != NULL) {
		status = fAccGetMonitorInfo(info);
		if (status == B_OK)
			return B_OK;
	}

	if (fAccGetEDIDInfo == NULL)
		return status;

	edid1_info edid;
	uint32 version;
	status = fAccGetEDIDInfo(&edid, sizeof(edid), &version);
	if (status < B_OK)
		return status;
	if (version != EDID_VERSION_1)
		return B_NOT_SUPPORTED;

	memset(info, 0, sizeof(monitor_info));
	strlcpy(info->vendor, edid.vendor.manufacturer, sizeof(info->vendor));
	if (edid.vendor.serial != 0) {
		snprintf(info->serial_number, sizeof(info->serial_number), "%" B_PRIu32,
			edid.vendor.serial);
	}
	info->product_id = edid.vendor.prod_id;
	info->produced.week = edid.vendor.week;
	info->produced.year = edid.vendor.year;
	info->width = edid.display.h_size;
	info->height = edid.display.v_size;

	for (uint32 i = 0; i < EDID1_NUM_DETAILED_MONITOR_DESC; ++i) {
		edid1_detailed_monitor *monitor = &edid.detailed_monitor[i];

		switch (monitor->monitor_desc_type) {
			case EDID1_SERIAL_NUMBER:
				strlcpy(info->serial_number, monitor->data.serial_number,
					sizeof(info->serial_number));
				break;

			case EDID1_MONITOR_NAME:
				// There can be several of these; in this case we'll just
				// overwrite the previous entries
				// TODO: we could append them as well
				strlcpy(info->name, monitor->data.monitor_name,
					sizeof(info->name));
				break;

			case EDID1_MONITOR_RANGES:
			{
				edid1_monitor_range& range = monitor->data.monitor_range;

				info->min_horizontal_frequency = range.min_h;
				info->max_horizontal_frequency = range.max_h;
				info->min_vertical_frequency = range.min_v;
				info->max_vertical_frequency = range.max_v;
				info->max_pixel_clock = range.max_clock * 10000;
				break;
			}

			case EDID1_IS_DETAILED_TIMING:
			{
				edid1_detailed_timing& timing = monitor->data.detailed_timing;
				info->width = timing.h_size / 10.0;
				info->height = timing.v_size / 10.0;
			}

			default:
				break;
		}
	}

	return B_OK;
}


sem_id
AccelerantHWInterface::RetraceSemaphore()
{
	return fRetraceSemaphore;
}


status_t
AccelerantHWInterface::WaitForRetrace(bigtime_t timeout)
{
	if (fRetraceSemaphore < 0)
		return fRetraceSemaphore;

	return acquire_sem_etc(fRetraceSemaphore, 1, B_RELATIVE_TIMEOUT, timeout);
}


status_t
AccelerantHWInterface::SetDPMSMode(uint32 state)
{
	AutoWriteLocker _(this);

	if (!fAccSetDPMSMode)
		return B_UNSUPPORTED;

	return fAccSetDPMSMode(state);
}


uint32
AccelerantHWInterface::DPMSMode()
{
	AutoReadLocker _(this);

	if (!fAccDPMSMode)
		return B_UNSUPPORTED;

	return fAccDPMSMode();
}


uint32
AccelerantHWInterface::DPMSCapabilities()
{
	AutoReadLocker _(this);

	if (!fAccDPMSCapabilities)
		return B_UNSUPPORTED;

	return fAccDPMSCapabilities();
}


status_t
AccelerantHWInterface::SetBrightness(float brightness)
{
	AutoReadLocker _(this);

	if (!fAccSetBrightness)
		return B_UNSUPPORTED;

	return fAccSetBrightness(brightness);
}


status_t
AccelerantHWInterface::GetBrightness(float* brightness)
{
	AutoReadLocker _(this);

	if (!fAccGetBrightness)
		return B_UNSUPPORTED;

	return fAccGetBrightness(brightness);
}


status_t
AccelerantHWInterface::GetEDID(void* info, uint32 size, uint32* version)
{
	AutoReadLocker _(this);

	if (fAccGetEDIDInfo == NULL)
		return B_UNSUPPORTED;

	return fAccGetEDIDInfo(info, size, version);
}


status_t
AccelerantHWInterface::SetEDID(const void* info, uint32 size, uint32 version)
{
	AutoWriteLocker _(this);

	if (fAccSetEDIDInfo == NULL)
		return B_UNSUPPORTED;

	status_t status = fAccSetEDIDInfo(const_cast<void*>(info), size, version);
	if (status == B_OK)
		_UpdateModeList();

	return status;
}


bool
AccelerantHWInterface::SupportsGetEDID() const
{
	return fAccGetEDIDInfo != NULL;
}


bool
AccelerantHWInterface::SupportsSetEDID() const
{
	return fAccSetEDIDInfo != NULL;
}


/*!	Multi-GPU: whether this card's accelerant can tell us it's the real
	boot-primary (see boot_primary_hook.h). B_UNSUPPORTED (not just
	"false") when the accelerant doesn't implement the optional hook at
	all -- callers must treat "unsupported" and "supported but false" as
	different things.
*/
status_t
AccelerantHWInterface::IsBootPrimary(bool* isPrimary)
{
	AutoReadLocker _(this);

	if (fAccIsBootPrimary == NULL)
		return B_UNSUPPORTED;

	*isPrimary = fAccIsBootPrimary();
	return B_OK;
}


status_t
AccelerantHWInterface::GetAccelerantPath(BString& string)
{
	image_info info;
	status_t status = get_image_info(fAccelerantImage, &info);
	if (status == B_OK)
		string = info.name;
	return status;
}


status_t
AccelerantHWInterface::GetDriverPath(BString& string)
{
	// TODO: this currently assumes that the accelerant's clone info
	//	is always the path name of its driver (that's the case for
	//	all of our drivers)
	char path[B_PATH_NAME_LENGTH];
	get_accelerant_clone_info getCloneInfo;
	getCloneInfo = (get_accelerant_clone_info)fAccelerantHook(
		B_GET_ACCELERANT_CLONE_INFO, NULL);

	if (getCloneInfo == NULL)
		return B_NOT_SUPPORTED;

	getCloneInfo((void*)path);
	string.SetTo(path);
	return B_OK;
}


/*!	Best-effort PCI bus/device/function of the open card.

	Every graphics driver except virtio names its /dev/graphics device
	path with the bus/device/function encoded as the trailing 6 hex
	digits (e.g. the DEVICE_FORMAT "%04x_%04x_%02x%02x%02x" convention
	used by ati, sm750, and others). virtio names its devices with a
	plain incrementing index instead, so this returns B_NOT_SUPPORTED for
	it (and for vesa/framebuffer, which have no fixed PCI identity at all).

	Prefers the pinned device path set by the multi-GPU constructor (the
	exact /dev/graphics path ScreenManager opened this instance with)
	over GetDriverPath(), which round-trips through the accelerant's
	B_GET_ACCELERANT_CLONE_INFO hook -- radeon_hd has that hook commented
	out (never implemented the clone-accelerant feature at all), so
	GetDriverPath() always fails for it and this would otherwise always
	return B_NOT_SUPPORTED for a radeon_hd screen, regardless of its real
	PCI location. Falls back to GetDriverPath() when unpinned (the legacy
	no-arg constructor, e.g. vesa/framebuffer).
*/
status_t
AccelerantHWInterface::GetPciLocation(uint8* bus, uint8* device,
	uint8* function)
{
	BString path = DevicePath();
	if (path.IsEmpty() && GetDriverPath(path) != B_OK)
		return B_NOT_SUPPORTED;

	int32 length = path.Length();
	if (length < 6)
		return B_NOT_SUPPORTED;

	const char* suffix = path.String() + length - 6;
	for (int32 i = 0; i < 6; i++) {
		if (!isxdigit((unsigned char)suffix[i]))
			return B_NOT_SUPPORTED;
	}

	unsigned int b, d, f;
	if (sscanf(suffix, "%02x%02x%02x", &b, &d, &f) != 3)
		return B_NOT_SUPPORTED;

	*bus = (uint8)b;
	*device = (uint8)d;
	*function = (uint8)f;
	return B_OK;
}


// #pragma mark - acceleration


uint32
AccelerantHWInterface::AvailableHWAcceleration() const
{
	if (!fUserEnable2DAcceleration)
		return 0;

	uint32 flags = 0;

	if (fAccAcquireEngine != NULL) {
		if (fAccScreenBlit != NULL)
			flags |= HW_ACC_COPY_REGION;
		if (fAccFillRect != NULL)
			flags |= HW_ACC_FILL_REGION;
	}

	return flags;
}


void
AccelerantHWInterface::CopyRegion(const clipping_rect* sortedRectList,
	uint32 count, int32 xOffset, int32 yOffset)
{
	_CopyRegion(sortedRectList, count, xOffset, yOffset);
}


bigtime_t
AccelerantHWInterface::_RetraceTimeout() const
{
	if (fDisplayMode.timing.pixel_clock > 0
		&& fDisplayMode.timing.h_total > 0
		&& fDisplayMode.timing.v_total > 0) {
		uint64 period = ((uint64)fDisplayMode.timing.h_total
			* fDisplayMode.timing.v_total * 1000)
			/ fDisplayMode.timing.pixel_clock;
		// 1.5x frame period to ensure catching the next VBLANK interval
		return (bigtime_t)(period + period / 2);
	}

	return 25000;
}


void
AccelerantHWInterface::_CopyRegion(const clipping_rect* sortedRectList,
	uint32 count, int32 xOffset, int32 yOffset)
{
	if (fAccScreenBlit == NULL || fAccAcquireEngine == NULL || count == 0)
		return;

	RenderingBuffer* frontBuffer = FrontBuffer();
	if (frontBuffer == NULL)
		return;

	int32 maxWidth = frontBuffer->Width();
	int32 maxHeight = frontBuffer->Height();

	if (!fHardwareCursorEnabled)
		_RestoreCursorArea();

	if (fAccAcquireEngine(B_2D_ACCELERATION, 0xff, &fSyncToken,
			&fEngineToken) >= B_OK) {
		if (fBlitParamsCount < count) {
			fBlitParamsCount = (count / kDefaultParamsCount + 1)
				* kDefaultParamsCount;
			blit_params* params = new (nothrow) blit_params[fBlitParamsCount];
			if (params != NULL) {
				delete[] fBlitParams;
				fBlitParams = params;
			} else {
				count = fBlitParamsCount;
			}
		}

		uint32 validCount = 0;
		for (uint32 i = 0; i < count; i++) {
			clipping_rect src = sortedRectList[i];
			clipping_rect dst;
			dst.left = src.left + xOffset;
			dst.top = src.top + yOffset;
			dst.right = src.right + xOffset;
			dst.bottom = src.bottom + yOffset;

			// Clip src and dst to screen bounds
			if (src.left < 0) {
				dst.left -= src.left;
				src.left = 0;
			}
			if (src.top < 0) {
				dst.top -= src.top;
				src.top = 0;
			}
			if (src.right >= maxWidth) {
				dst.right -= (src.right - maxWidth + 1);
				src.right = maxWidth - 1;
			}
			if (src.bottom >= maxHeight) {
				dst.bottom -= (src.bottom - maxHeight + 1);
				src.bottom = maxHeight - 1;
			}

			if (dst.left < 0) {
				src.left -= dst.left;
				dst.left = 0;
			}
			if (dst.top < 0) {
				src.top -= dst.top;
				dst.top = 0;
			}
			if (dst.right >= maxWidth) {
				src.right -= (dst.right - maxWidth + 1);
				dst.right = maxWidth - 1;
			}
			if (dst.bottom >= maxHeight) {
				dst.bottom -= (dst.bottom - maxHeight + 1);
				dst.bottom = maxHeight - 1;
			}

			if (src.left <= src.right && src.top <= src.bottom
				&& dst.left <= dst.right && dst.top <= dst.bottom) {
				fBlitParams[validCount].src_left = (uint16)src.left;
				fBlitParams[validCount].src_top = (uint16)src.top;
				fBlitParams[validCount].dest_left = (uint16)dst.left;
				fBlitParams[validCount].dest_top = (uint16)dst.top;
				fBlitParams[validCount].width = (uint16)(src.right - src.left);
				fBlitParams[validCount].height = (uint16)(src.bottom - src.top);
				validCount++;
			}
		}

		if (validCount > 0) {
			if (fVisual2DDebug)
				_Set2DDebugIndicator(this, 255, 0, 0);

			fAccScreenBlit(fEngineToken, fBlitParams, validCount);
		}

		if (fAccReleaseEngine != NULL)
			fAccReleaseEngine(fEngineToken, &fSyncToken);

		if (fVisual2DDebug) {
			if (fAccSyncToToken != NULL)
				fAccSyncToToken(&fSyncToken);
			_Set2DDebugIndicator(this, 35, 35, 35);
		}
	}

	if (!fHardwareCursorEnabled)
		_DrawCursor(_CursorFrame());
}


void
AccelerantHWInterface::FillRegion(const BRegion& region, const rgb_color& color)
{
	if (fAccFillRect == NULL || fAccAcquireEngine == NULL || region.CountRects() == 0)
		return;

	if (!fHardwareCursorEnabled)
		_RestoreCursorArea();

	if (fAccAcquireEngine(B_2D_ACCELERATION, 0xff, &fSyncToken,
			&fEngineToken) >= B_OK) {
		uint32 count = 0;
		_RegionToRectParams(&const_cast<BRegion&>(region), &count);

		if (count > 0) {
			if (fVisual2DDebug)
				_Set2DDebugIndicator(this, 0, 255, 0);

			fAccFillRect(fEngineToken, _NativeColor(color), fRectParams, count);
		}

		if (fAccReleaseEngine != NULL)
			fAccReleaseEngine(fEngineToken, &fSyncToken);

		if (fVisual2DDebug) {
			if (fAccSyncToToken != NULL)
				fAccSyncToToken(&fSyncToken);
			_Set2DDebugIndicator(this, 35, 35, 35);
		}
	}

	if (!fHardwareCursorEnabled)
		_DrawCursor(_CursorFrame());
}


void
AccelerantHWInterface::Sync()
{
	if (fAccSyncToToken != NULL)
		fAccSyncToToken(&fSyncToken);
}


// #pragma mark - overlays


overlay_token
AccelerantHWInterface::AcquireOverlayChannel()
{
	if (fAccAllocateOverlay == NULL
		|| fAccReleaseOverlay == NULL)
		return NULL;

	// The current display mode only matters at the time we're planning on
	// showing the overlay channel on screen - that's why we can't use
	// the B_OVERLAY_COUNT hook.
	// TODO: remove fAccOverlayCount if we're not going to need it at all.

	return fAccAllocateOverlay();
}


void
AccelerantHWInterface::ReleaseOverlayChannel(overlay_token token)
{
	if (token == NULL)
		return;

	fAccReleaseOverlay(token);
}


status_t
AccelerantHWInterface::GetOverlayRestrictions(const Overlay* overlay,
	overlay_restrictions* restrictions)
{
	if (overlay == NULL || restrictions == NULL)
		return B_BAD_VALUE;
	if (fAccGetOverlayConstraints == NULL)
		return B_NOT_SUPPORTED;

	overlay_constraints constraints;
	status_t status = fAccGetOverlayConstraints(&fDisplayMode,
		overlay->OverlayBuffer(), &constraints);
	if (status < B_OK)
		return status;

	memset(restrictions, 0, sizeof(overlay_restrictions));
	memcpy(&restrictions->source, &constraints.view, sizeof(overlay_limits));
	memcpy(&restrictions->destination, &constraints.window,
		sizeof(overlay_limits));
	restrictions->min_width_scale = constraints.h_scale.min;
	restrictions->max_width_scale = constraints.h_scale.max;
	restrictions->min_height_scale = constraints.v_scale.min;
	restrictions->max_height_scale = constraints.v_scale.max;

	return B_OK;
}


bool
AccelerantHWInterface::CheckOverlayRestrictions(int32 width, int32 height,
	color_space colorSpace)
{
	if (fAccOverlaySupportedSpaces == NULL
		|| fAccGetOverlayConstraints == NULL
		|| fAccAllocateOverlayBuffer == NULL
		|| fAccReleaseOverlayBuffer == NULL)
		return false;

	// Note: we can't really check the size of the overlay upfront - we
	// must assume fAccAllocateOverlayBuffer() will fail in that case.
	if (width < 0 || width > 65535 || height < 0 || height > 65535)
		return false;

	// check color space

	const uint32* spaces = fAccOverlaySupportedSpaces(&fDisplayMode);
	if (spaces == NULL)
		return false;

	for (int32 i = 0; spaces[i] != 0; i++) {
		if (spaces[i] == (uint32)colorSpace)
			return true;
	}

	return false;
}


const overlay_buffer*
AccelerantHWInterface::AllocateOverlayBuffer(int32 width, int32 height,
	color_space space)
{
	if (fAccAllocateOverlayBuffer == NULL)
		return NULL;

	return fAccAllocateOverlayBuffer(space, width, height);
}


void
AccelerantHWInterface::FreeOverlayBuffer(const overlay_buffer* buffer)
{
	if (buffer == NULL || fAccReleaseOverlayBuffer == NULL)
		return;

	fAccReleaseOverlayBuffer(buffer);
}


void
AccelerantHWInterface::ConfigureOverlay(Overlay* overlay)
{
	// TODO: this only needs to be done on mode changes!
	overlay->SetColorSpace(fDisplayMode.space);

	fAccConfigureOverlay(overlay->OverlayToken(), overlay->OverlayBuffer(),
		overlay->OverlayWindow(), overlay->OverlayView());
}


void
AccelerantHWInterface::HideOverlay(Overlay* overlay)
{
	fAccConfigureOverlay(overlay->OverlayToken(), overlay->OverlayBuffer(),
		NULL, NULL);
}


// #pragma mark - cursor



void
AccelerantHWInterface::_UpdateHardwareCursor(bool wasHardwareCursorEnabled)
{
	ServerCursorReference cursor = CursorAndDragBitmap();
	if (!cursor.IsSet() || !LockExclusiveAccess())
		return;

	bool cursorSet = false;

	// Drag bitmaps need full-color alpha compositing, while some hardware
	// cursor backends only expose limited palette/shape formats.
	const bool canUseBitmapCursorForDrag = fDragBitmap == NULL || fCursorBits >= 32;
	if (canUseBitmapCursorForDrag && fAccSetCursorBitmap != NULL && fUserEnableHardwareCursor) {
		// The accelerant picks the VRAM slot for a bitmap upload from its own
		// animation state: while an animation is running it writes into the
		// frame currently on screen, otherwise into the next free slot. Reset
		// it first, so the new cursor always lands in slot 0 - otherwise a
		// later stop reprograms slot 0, which still holds the old cursor.
		_ResetCursorAnimationLocked();

		uint16 xHotSpot = (uint16)cursor->GetHotSpot().x;
		uint16 yHotSpot = (uint16)cursor->GetHotSpot().y;
		uint16 width = (uint16)cursor->Bounds().IntegerWidth() + 1;
		uint16 height = (uint16)cursor->Bounds().IntegerHeight() + 1;

		const uint8* bits = cursor->Bits();
		ArrayDeleter<uint8> unpremultiplied;
		if (fDragBitmap != NULL && cursor->ColorSpace() == B_RGBA32) {
			unpremultiplied.SetTo(new(nothrow) uint8[cursor->BitsLength()]);
			if (unpremultiplied.IsSet()) {
				memcpy(unpremultiplied.Get(), bits, cursor->BitsLength());
				for (uint32 i = 0; i < cursor->BitsLength(); i += 4) {
					uint8* p = unpremultiplied.Get() + i;
					uint8 a = p[3];
					if (a == 0) {
						p[0] = p[1] = p[2] = 0;
						continue;
					}

					p[0] = (uint8)min_c(255, (p[0] * 255 + a / 2) / a);
					p[1] = (uint8)min_c(255, (p[1] * 255 + a / 2) / a);
					p[2] = (uint8)min_c(255, (p[2] * 255 + a / 2) / a);
				}
				bits = unpremultiplied.Get();
			}
		}

		cursorSet = fAccSetCursorBitmap(width, height, xHotSpot, yHotSpot,
			cursor->ColorSpace(), (uint16)cursor->BytesPerRow(), bits) == B_OK;
	} else if (fDragBitmap == NULL && cursor->CursorData() != NULL
		&& fAccSetCursorShape != NULL) {
		// BeOS BCursor, 16x16 monochrome
		uint8 size = cursor->CursorData()[0];
		// CursorData()[1] is color depth (always monochrome)
		// x and y are switched
		uint8 xHotSpot = cursor->CursorData()[3];
		uint8 yHotSpot = cursor->CursorData()[2];

		// Create pointers to the cursor and/xor bit arrays
		// for the BeOS BCursor there are two 32 byte, 16x16 bit arrays
		// in the first:  1 is black,  0 is white
		// in the second: 1 is opaque, 0 is transparent
		// 1st	2nd
		//  0	 0	 transparent
		//  0	 1	 white
		//  1	 0	 transparent
		//  1	 1	 black
		// for the HW cursor the first is ANDed and the second is XORed
		// AND	XOR
		//  0	 0	 white
		//  0	 1	 black
		//  1	 0	 transparent
		//  1	 1	 reverse
		// so, the first 32 bytes are the XOR mask
		const uint8* xorMask = cursor->CursorData() + 4;
		// the second 32 bytes *NOTed* are the AND mask
		// TODO maybe this should be NOTed when copied to the ServerCursor
		uint8 andMask[32];
		const uint8* transMask = cursor->CursorData() + 36;
		for (int32 i = 0; i < 32; i++)
			andMask[i] = ~transMask[i];

		cursorSet = fAccSetCursorShape(size, size, xHotSpot, yHotSpot, andMask,
			xorMask) == B_OK;
	}

	if (cursorSet && !wasHardwareCursorEnabled) {
		// We switched from SW to HW, so we need to erase the SW cursor.
		if (fCursorVisible && fFloatingOverlaysLock.Lock()) {
			IntRect r = _CursorFrame();
			fCursorVisible = false;
				// so the Invalidate doesn't draw it again
			_RestoreCursorArea();
			Invalidate(r);
			fCursorVisible = true;
			fFloatingOverlaysLock.Unlock();
		}
		if (fAccMoveCursor != NULL) {
			fAccMoveCursor((uint16)fCursorLocation.x, (uint16)fCursorLocation.y);
		}
	}

	if (fAccShowCursor != NULL)
		fAccShowCursor(cursorSet);

	fHardwareCursorEnabled = cursorSet;
	_UpdateCursorAnimationLocked();

	UnlockExclusiveAccess();

	if (!cursorSet && wasHardwareCursorEnabled && fFloatingOverlaysLock.Lock()) {
		Invalidate(_CursorFrame());
		fFloatingOverlaysLock.Unlock();
	}
}

void
AccelerantHWInterface::SetCursor(ServerCursor* cursor)
{
	// cursor should never be NULL, but let us be safe!!
	if (cursor == NULL)
		return;

	bool wasHardwareCursorEnabled = fHardwareCursorEnabled;
	HWInterface::SetCursor(cursor);
	_UpdateHardwareCursor(wasHardwareCursorEnabled);
}

void AccelerantHWInterface::SetUserHardwareCursor(bool enable)
{
	fUserEnableHardwareCursor = enable; 
	if (!enable && LockExclusiveAccess()) {
		_StopCursorAnimationLocked();
		UnlockExclusiveAccess();
	}
}


void AccelerantHWInterface::SetUserCursorAnimationSettings(bool enable,
	float speedFactor, uint32 idleDelayMs)
{
	fUserEnableCursorAnimation = enable;
	fUserCursorAnimationSpeedFactor = max_c(0.1f, speedFactor);
	fUserCursorAnimationIdleDelayMs = idleDelayMs;

	if (LockExclusiveAccess()) {
		_UpdateCursorAnimationLocked();
		UnlockExclusiveAccess();
	}
}

void AccelerantHWInterface::SetUser2DAcceleration(bool enable)
{
	if (fUserEnable2DAcceleration != enable) {
		fUserEnable2DAcceleration = enable;
		_NotifyFrameBufferChanged();
	}
}

void AccelerantHWInterface::SetUserDebugLed(bool enable)
{
	fVisual2DDebug = enable;
}

void
AccelerantHWInterface::SetDragBitmap(const ServerBitmap* bitmap,
	const BPoint& offsetFromCursor)
{
	bool wasHardwareCursorEnabled = fHardwareCursorEnabled;

	bool canUseBitmapCursorForDrag = bitmap == NULL
		|| (fAccSetCursorBitmap != NULL && fCursorBits >= 32);
	if (!fUserEnableHardwareCursor)
		canUseBitmapCursorForDrag = false;

	if (bitmap != NULL && wasHardwareCursorEnabled && !canUseBitmapCursorForDrag
		&& LockExclusiveAccess()) {
		_StopCursorAnimationLocked();
		if (fAccShowCursor != NULL)
			fAccShowCursor(false);
		UnlockExclusiveAccess();
		fHardwareCursorEnabled = false;
	}

	HWInterface::SetDragBitmap(bitmap, offsetFromCursor);
	_UpdateHardwareCursor(wasHardwareCursorEnabled);
}



void
AccelerantHWInterface::SetCursorVisible(bool visible)
{
	HWInterface::SetCursorVisible(visible);

	if (fHardwareCursorEnabled && LockExclusiveAccess()) {
		if (fAccShowCursor != NULL)
				fAccShowCursor(visible);
		else
			fHardwareCursorEnabled = false;

		_UpdateCursorAnimationLocked();

		UnlockExclusiveAccess();
	}
}


void
AccelerantHWInterface::MoveCursorTo(float x, float y)
{
	HWInterface::MoveCursorTo(x, y);

	if (fHardwareCursorEnabled && LockExclusiveAccess()) {
		fCursorAnimationLastMoveAt = system_time();
		if (fCursorAnimationActive
			&& fCursorAnimationTrigger == ServerCursor::B_CURSOR_ANI_TRIGGER_IDLE) {
			if (fCursorAnimationRunning && fAccStopCursorAni != NULL) {
				fAccStopCursorAni();
				fCursorAnimationRunning = false;
				fCursorAnimationCurrentFrame = 0;
			}

			fCursorAnimationStartAt = fCursorAnimationLastMoveAt
				+ fCursorAnimationIdleDelay;
			if (fCursorAnimationSem >= B_OK)
				release_sem_etc(fCursorAnimationSem, 1, B_DO_NOT_RESCHEDULE);
		}

		if (fAccMoveCursor != NULL)
				fAccMoveCursor((uint16)x, (uint16)y);
		else {
			fHardwareCursorEnabled = false;
			if (fAccShowCursor != NULL)
				fAccShowCursor(false);
		}

		UnlockExclusiveAccess();
	}
}


void
AccelerantHWInterface::_ResetCursorAnimationLocked()
{
	// Always stop the accelerant side, even if no animation is running yet
	// (e.g. still waiting for the start/idle delay): stopping also rewinds
	// the accelerant's upload slot to 0 and shows slot 0.
	if (fAccStopCursorAni != NULL)
		fAccStopCursorAni();

	fCursorAnimationActive = false;
	fCursorAnimationRunning = false;
	fCursorAnimationFrameCount = 0;
	fCursorAnimationCurrentFrame = 0;
	fCursorAnimationGeneration++;
}


void
AccelerantHWInterface::_StopCursorAnimationLocked()
{
	bool wasActive = fCursorAnimationActive || fCursorAnimationRunning;
	if (!wasActive)
		return;

	_ResetCursorAnimationLocked();

	// Slot 0 is now on screen: refresh it with the current cursor's base
	// frame (fails harmlessly if the current cursor has no animation, in
	// which case it was already uploaded to slot 0 as a static bitmap).
	if (fAccSetCursorBitmap != NULL)
		_ApplyCursorAnimationFrameLocked(0);
}


status_t
AccelerantHWInterface::_ApplyCursorAnimationFrameLocked(uint32 frameIndex)
{
	ServerCursorReference cursor = CursorAndDragBitmap();
	if (!cursor.IsSet())
		return B_BAD_VALUE;

	const uint8* bits = NULL;
	uint16 width = 0;
	uint16 height = 0;
	uint16 bytesPerRow = 0;
	color_space colorSpace = B_NO_COLOR_SPACE;
	if (!cursor->GetAnimationFrame(frameIndex, bits, width, height, bytesPerRow,
			colorSpace) || bits == NULL) {
		return B_BAD_DATA;
	}

	return fAccSetCursorBitmap(width, height, (uint16)cursor->GetHotSpot().x,
		(uint16)cursor->GetHotSpot().y, colorSpace, bytesPerRow, bits);
}


void
AccelerantHWInterface::_UpdateCursorAnimationLocked()
{
	if (!HasAnimatedCursorSupport() || !fUserEnableCursorAnimation
		|| !fHardwareCursorEnabled || !fCursorVisible || fAccSetCursorBitmap == NULL) {
		_StopCursorAnimationLocked();
		return;
	}

	if (fAccSupportsCursorAni == NULL || !fAccSupportsCursorAni()) {
		_StopCursorAnimationLocked();
		return;
	}

	ServerCursorReference cursor = CursorAndDragBitmap();
	if (!cursor.IsSet() || !cursor->HasAnimation()) {
		_StopCursorAnimationLocked();
		return;
	}

	uint32 frameCount = cursor->AnimationFrameCount();
	if (frameCount < 2 || frameCount > ServerCursor::B_CURSOR_MAX_ANIMATION_FRAMES) {
		_StopCursorAnimationLocked();
		return;
	}

	uint32 supportedFrames = fAccCursorSupportedFrames != NULL
		? fAccCursorSupportedFrames() : 0;
	fCursorAnimationSupportedFrames = supportedFrames;
	if (frameCount - 1 > supportedFrames) {
		_StopCursorAnimationLocked();
		return;
	}

	fCursorAnimationFrameCount = frameCount;
	fCursorAnimationCurrentFrame = 0;
	fCursorAnimationFrameDelay = max_c((bigtime_t)1000,
		(bigtime_t)cursor->AnimationFrameDelayMs() * 1000);

	uint32 idleDelayMs = cursor->AnimationIdleDelayMs();
	if (fUserCursorAnimationIdleDelayMs > 0)
		idleDelayMs = fUserCursorAnimationIdleDelayMs;
	fCursorAnimationIdleDelay = (bigtime_t)idleDelayMs * 1000;

	fCursorAnimationTrigger = cursor->AnimationTrigger();
	fCursorAnimationStartDelay = cursor->AnimationStartDelayMs();
	fCursorAnimationSpeedFactor = (1000.0f
		/ max_c(1.0f, (float)cursor->AnimationFrameDelayMs()))
		* fUserCursorAnimationSpeedFactor;

	// Rewind the accelerant's upload slot to 0 unconditionally, so frames
	// 0..frameCount-1 land in slots 0..frameCount-1 (the base bitmap uploaded
	// by _UpdateHardwareCursor() is simply overwritten by frame 0).
	if (fAccStopCursorAni != NULL)
		fAccStopCursorAni();
	fCursorAnimationRunning = false;

	for (uint32 i = 0; i < frameCount; i++) {
		if (_ApplyCursorAnimationFrameLocked(i) != B_OK) {
			_StopCursorAnimationLocked();
			return;
		}
	}

	bigtime_t now = system_time();
	fCursorAnimationLastMoveAt = now;
	if (fCursorAnimationTrigger == ServerCursor::B_CURSOR_ANI_TRIGGER_IDLE) {
		fCursorAnimationStartAt = now + fCursorAnimationIdleDelay;
	} else if (fAccSetCursorAniStartDelay != NULL) {
		fCursorAnimationStartAt = now;
	} else {
		fCursorAnimationStartAt = now
			+ (bigtime_t)fCursorAnimationStartDelay * 1000;
	}
	fCursorAnimationNextFrameAt = fCursorAnimationStartAt;
	fCursorAnimationActive = true;
	fCursorAnimationRunning = false;
	fCursorAnimationGeneration++;

	if (fCursorAnimationSem >= B_OK)
		release_sem_etc(fCursorAnimationSem, 1, B_DO_NOT_RESCHEDULE);
}


status_t
AccelerantHWInterface::_CursorAnimationThreadEntry(void* cookie)
{
	return ((AccelerantHWInterface*)cookie)->_CursorAnimationThread();
}


status_t
AccelerantHWInterface::_CursorAnimationThread()
{
	while (!fCursorAnimationTerminate) {
		bigtime_t timeout = 500000;
		if (LockExclusiveAccess()) {
			if (fCursorAnimationActive && !fCursorAnimationRunning) {
				bigtime_t now = system_time();
				if (fCursorAnimationStartAt > now)
					timeout = fCursorAnimationStartAt - now;
				else
					timeout = 0;
			}
			UnlockExclusiveAccess();
		}

		acquire_sem_etc(fCursorAnimationSem, 1,
			B_RELATIVE_TIMEOUT | B_CAN_INTERRUPT, timeout);

		if (fCursorAnimationTerminate)
			break;

		if (!LockExclusiveAccess())
			continue;

		if (!fCursorAnimationActive || !fHardwareCursorEnabled || !fCursorVisible) {
			UnlockExclusiveAccess();
			continue;
		}

		bigtime_t now = system_time();
		if (fCursorAnimationRunning) {
			UnlockExclusiveAccess();
			continue;
		}

		bigtime_t dueAt = fCursorAnimationStartAt;

		if (now < dueAt) {
			UnlockExclusiveAccess();
			continue;
		}

		if (fAccSetCursorAniSpeed != NULL)
			fAccSetCursorAniSpeed(fCursorAnimationSpeedFactor);
		if (fAccSetCursorAniStartDelay != NULL)
			fAccSetCursorAniStartDelay(fCursorAnimationStartDelay);
		if (fAccStartCursorAni == NULL || fAccStartCursorAni() != B_OK) {
			_StopCursorAnimationLocked();
			UnlockExclusiveAccess();
			continue;
		}

		fCursorAnimationRunning = true;
		fCursorAnimationCurrentFrame = 0;

		UnlockExclusiveAccess();
	}

	return B_OK;
}


// #pragma mark - buffer access


RenderingBuffer*
AccelerantHWInterface::FrontBuffer() const
{
	return fFrontBuffer.Get();
}


RenderingBuffer*
AccelerantHWInterface::BackBuffer() const
{
	return fBackBuffer.Get();
}


bool
AccelerantHWInterface::IsDoubleBuffered() const
{
	return fBackBuffer.IsSet();
}


void
AccelerantHWInterface::_CopyBackToFront(/*const*/ BRegion& region)
{
	Sync();
	HWInterface::_CopyBackToFront(region);
	if (fVisual2DDebug)
		_Set2DDebugIndicator(this, 35, 35, 35);
}


// #pragma mark -


void
AccelerantHWInterface::_DrawCursor(IntRect area) const
{
	if (!fHardwareCursorEnabled) {
		const_cast<AccelerantHWInterface*>(this)->Sync();
		HWInterface::_DrawCursor(area);
	}
}


void
AccelerantHWInterface::_RegionToRectParams(/*const*/ BRegion* region,
	uint32* count) const
{
	*count = region->CountRects();
	// TODO: locking!!
	if (fRectParamsCount < *count) {
		fRectParamsCount = (*count / kDefaultParamsCount + 1)
			* kDefaultParamsCount;
		// NOTE: realloc() could be used instead...
		fill_rect_params* params
			= new (nothrow) fill_rect_params[fRectParamsCount];
		if (params) {
			delete[] fRectParams;
			fRectParams = params;
		} else {
			*count = fRectParamsCount;
		}
	}

	for (uint32 i = 0; i < *count; i++) {
		clipping_rect r = region->RectAtInt(i);
		fRectParams[i].left = (uint16)r.left;
		fRectParams[i].top = (uint16)r.top;
		fRectParams[i].right = (uint16)r.right;
		fRectParams[i].bottom = (uint16)r.bottom;
	}
}


uint32
AccelerantHWInterface::_NativeColor(const rgb_color& color) const
{
	// NOTE: This functions looks somehow suspicios to me.
	// It assumes that all graphics cards have the same native endianess, no?
	switch (fDisplayMode.space) {
		case B_CMAP8:
		case B_GRAY8:
			return RGBColor(color).GetColor8();

		case B_RGB15_BIG:
		case B_RGBA15_BIG:
		case B_RGB15_LITTLE:
		case B_RGBA15_LITTLE:
			return RGBColor(color).GetColor15();

		case B_RGB16_BIG:
		case B_RGB16_LITTLE:
			return RGBColor(color).GetColor16();

		case B_RGB32_BIG:
		case B_RGBA32_BIG:
		case B_RGB32_LITTLE:
		case B_RGBA32_LITTLE: {
			return (uint32)((color.alpha << 24) | (color.red << 16)
				| (color.green << 8) | color.blue);
		}
	}
	return 0;
}


void
AccelerantHWInterface::_SetSystemPalette()
{
	set_indexed_colors setIndexedColors = (set_indexed_colors)fAccelerantHook(
		B_SET_INDEXED_COLORS, NULL);
	if (setIndexedColors == NULL)
		return;

	const rgb_color* palette = SystemPalette();
	uint8 colors[3 * 256];
		// the color table is an array with 3 bytes per color
	uint32 j = 0;

	for (int32 i = 0; i < 256; i++) {
		colors[j++] = palette[i].red;
		colors[j++] = palette[i].green;
		colors[j++] = palette[i].blue;
	}

	setIndexedColors(256, 0, colors, 0);
}


void
AccelerantHWInterface::_SetGrayscalePalette()
{
	set_indexed_colors setIndexedColors = (set_indexed_colors)fAccelerantHook(
		B_SET_INDEXED_COLORS, NULL);
	if (setIndexedColors == NULL)
		return;

	uint8 colors[3 * 256];
		// the color table is an array with 3 bytes per color
	uint32 j = 0;

	if (fFrontBuffer->Width() > fFrontBuffer->BytesPerRow()) {
		// VGA 16 color grayscale planar mode
		for (int32 i = 0; i < 256; i++) {
			colors[j++] = (i & 0xf) * 17;
			colors[j++] = (i & 0xf) * 17;
			colors[j++] = (i & 0xf) * 17;
		}

		setIndexedColors(256, 0, colors, 0);
	} else {
		for (int32 i = 0; i < 256; i++) {
			colors[j++] = i;
			colors[j++] = i;
			colors[j++] = i;
		}

		setIndexedColors(256, 0, colors, 0);
	}
}
