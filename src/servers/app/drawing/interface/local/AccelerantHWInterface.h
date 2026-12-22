/*
 * Copyright 2005-2016, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 *		Axel Dörfler, axeld@pinc-software.de
 *		Michael Lotz <mmlr@mlotz.ch>
 *		Fabio Tomat, <f.t.public@gmail.com>
 */
#ifndef ACCELERANT_HW_INTERFACE_H
#define ACCELERANT_HW_INTERFACE_H


#include "HWInterface.h"

#include <AutoDeleter.h>
#include <image.h>
#include <String.h>
#include <StringList.h>
#include <video_overlay.h>

#include <boot_primary_hook.h>


class AccelerantBuffer;
class RenderingBuffer;


class AccelerantHWInterface : public HWInterface {
public:
								AccelerantHWInterface();
									// scans /dev/graphics/ and binds to the
									// first device with a working accelerant,
									// falling back to vesa/framebuffer -
									// unchanged legacy single-GPU behavior
								AccelerantHWInterface(
									const BString& devicePath);
									// binds to exactly this device path, no
									// scanning and no vesa/framebuffer
									// fallback - used when the caller (i.e.
									// ScreenManager) already enumerated the
									// real graphics devices itself
	virtual						~AccelerantHWInterface();

				const BString&	DevicePath() const
									{ return fPinnedDevicePath; }

	// Collects every real graphics device path under /dev/graphics/,
	// excluding the vesa and framebuffer fallback drivers. Used by
	// ScreenManager to enumerate all GPUs instead of opening just one.
	static		void			CollectDevicePaths(BStringList& paths);

	virtual bool HasSetCursorBitmap() const;
	virtual bool IsHardwareCursorUserEnabled() const;
	virtual bool HasAnimatedCursorSupport() const;
	virtual bool Has2DAcceleration() const;
	virtual	status_t			Initialize();
	virtual	status_t			Shutdown();

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);

	virtual status_t			GetDeviceInfo(accelerant_device_info* info);
	virtual status_t			GetFrameBufferConfig(
									frame_buffer_config& config);

	virtual status_t			GetModeList(display_mode** _modeList,
									uint32* _count);
	virtual status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high);
	virtual status_t			GetTimingConstraints(display_timing_constraints*
									constraints);
	virtual status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high);
	virtual	status_t			GetPreferredMode(display_mode* mode);
	virtual status_t			GetMonitorInfo(monitor_info* info);

	virtual sem_id				RetraceSemaphore();
	virtual status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT);

	virtual status_t			SetDPMSMode(uint32 state);
	virtual uint32				DPMSMode();
	virtual uint32				DPMSCapabilities();

	virtual status_t			SetBrightness(float);
	virtual status_t			GetBrightness(float*);

	virtual status_t			GetEDID(void* info, uint32 size, uint32* version);
	virtual status_t			SetEDID(const void* info, uint32 size, uint32 version);
	virtual bool				SupportsGetEDID() const;

	// Multi-GPU: B_UNSUPPORTED if this accelerant doesn't implement the
	// optional B_IS_BOOT_PRIMARY_PIRATI hook at all (see
	// boot_primary_hook.h), B_OK + *isPrimary otherwise.
	virtual status_t			IsBootPrimary(bool* isPrimary);
	virtual bool				SupportsSetEDID() const;

	virtual status_t			GetAccelerantPath(BString& path);
	virtual status_t			GetDriverPath(BString& path);

	// Best-effort PCI bus/device/function of the open card, parsed from
	// its /dev/graphics/* device path (the naming convention used by
	// every driver except virtio). Returns B_NOT_SUPPORTED if the path
	// doesn't end in the expected 6 hex digit BDF suffix.
	virtual status_t			GetPciLocation(uint8* bus, uint8* device,
										uint8* function);

	// query for available hardware acceleration
	virtual	uint32				AvailableHWAcceleration() const;

	// accelerated drawing
	virtual	void				CopyRegion(const clipping_rect* sortedRectList,
									uint32 count, int32 xOffset, int32 yOffset);
	virtual	void				FillRegion(const BRegion& region,
									const rgb_color& color);

	virtual	void				Sync();

	// overlay support
	virtual overlay_token		AcquireOverlayChannel();
	virtual void				ReleaseOverlayChannel(overlay_token token);

	virtual status_t			GetOverlayRestrictions(const Overlay* overlay,
									overlay_restrictions* restrictions);
	virtual bool				CheckOverlayRestrictions(int32 width,
									int32 height, color_space colorSpace);
	virtual const overlay_buffer* AllocateOverlayBuffer(int32 width,
									int32 height, color_space space);
	virtual void				FreeOverlayBuffer(const overlay_buffer* buffer);

	virtual void				ConfigureOverlay(Overlay* overlay);
	virtual void				HideOverlay(Overlay* overlay);

	// cursor handling
	virtual	void				SetCursor(ServerCursor* cursor);
	virtual	void				SetDragBitmap(const ServerBitmap* bitmap,
									const BPoint& offsetFromCursor);
	virtual	void				SetCursorVisible(bool visible);
	virtual	void				MoveCursorTo(float x, float y);

	// frame buffer access
	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;
	virtual void 				SetUserHardwareCursor(bool enable);
	virtual void 				SetUserCursorAnimationSettings(bool enable,
									float speedFactor, uint32 idleDelayMs);
	virtual void 				SetUser2DAcceleration(bool enable);
	virtual void				SetUserDebugLed(bool enable);
	bool						IsVisual2DDebugEnabled() const { return fVisual2DDebug; }

protected:
	virtual	void				_CopyBackToFront(/*const*/ BRegion& region);

	virtual	void				_DrawCursor(IntRect area) const;

private:
			int					_OpenGraphicsDevice(int deviceNumber);
			bool				_RecursiveScan(const char* directory, int deviceNumber,
									int& count, char* _path);
			status_t			_OpenAccelerant(int device);
			status_t			_SetupDefaultHooks();
			void				_UpdateHooksAfterModeChange();
			status_t			_UpdateModeList();
			status_t			_UpdateFrameBufferConfig();
			void				_RegionToRectParams(/*const*/ BRegion* region,
									uint32* count) const;
			void				_CopyRegion(const clipping_rect* sortedRectList,
									uint32 count, int32 xOffset, int32 yOffset);
			uint32				_NativeColor(const rgb_color& color) const;
			status_t			_FindBestMode(const display_mode& compareMode,
									float compareAspectRatio,
									display_mode& modeFound,
									int32 *_diff = NULL) const;
			status_t			_SetFallbackMode(display_mode& mode) const;
			void				_SetSystemPalette();
			void				_SetGrayscalePalette();
			void				_UpdateHardwareCursor(bool wasHardwareCursorEnabled);
			void				_UpdateCursorAnimationLocked();
			void				_ResetCursorAnimationLocked();
			void				_StopCursorAnimationLocked();
			status_t			_ApplyCursorAnimationFrameLocked(uint32 frameIndex);
			static	status_t		_CursorAnimationThreadEntry(void* cookie);
			status_t			_CursorAnimationThread();
			bigtime_t			_RetraceTimeout() const;

private:
			BString				fPinnedDevicePath;
			int					fCardFD;
			image_id			fAccelerantImage;
			GetAccelerantHook	fAccelerantHook;
			engine_token*		fEngineToken;
			sync_token			fSyncToken;

			// required hooks - guaranteed to be valid
			accelerant_mode_count	fAccGetModeCount;
			get_mode_list			fAccGetModeList;
			get_frame_buffer_config	fAccGetFrameBufferConfig;
			set_display_mode		fAccSetDisplayMode;
			get_display_mode		fAccGetDisplayMode;
			get_pixel_clock_limits	fAccGetPixelClockLimits;

			// optional accelerant hooks
			acquire_engine		fAccAcquireEngine;
			release_engine		fAccReleaseEngine;
			sync_to_token		fAccSyncToToken;
			get_timing_constraints	fAccGetTimingConstraints;
			propose_display_mode	fAccProposeDisplayMode;
			get_preferred_display_mode fAccGetPreferredDisplayMode;
			get_monitor_info		fAccGetMonitorInfo;
			get_edid_info			fAccGetEDIDInfo;
			is_boot_primary			fAccIsBootPrimary;
			screen_to_screen_blit	fAccScreenBlit;
			fill_rectangle			fAccFillRect;
			set_cursor_shape		fAccSetCursorShape;
			set_cursor_bitmap		fAccSetCursorBitmap;
			get_cursor_bits			fAccGetCursorBits;
			move_cursor				fAccMoveCursor;
			show_cursor				fAccShowCursor;
			supports_cursor_ani		fAccSupportsCursorAni;
			cursor_supported_frames	fAccCursorSupportedFrames;
			start_cursor_ani			fAccStartCursorAni;
			stop_cursor_ani			fAccStopCursorAni;
			set_cursor_ani_speed		fAccSetCursorAniSpeed;
			set_cursor_ani_start_delay	fAccSetCursorAniStartDelay;

			uint32					fCursorBits;

			// dpms hooks
			dpms_capabilities	fAccDPMSCapabilities;
			dpms_mode			fAccDPMSMode;
			set_dpms_mode		fAccSetDPMSMode;

			// brightness hooks
			set_brightness		fAccSetBrightness;
			get_brightness		fAccGetBrightness;
			set_edid_info		fAccSetEDIDInfo;

			// overlay hooks
			overlay_count				fAccOverlayCount;
			overlay_supported_spaces	fAccOverlaySupportedSpaces;
			overlay_supported_features	fAccOverlaySupportedFeatures;
			allocate_overlay_buffer		fAccAllocateOverlayBuffer;
			release_overlay_buffer		fAccReleaseOverlayBuffer;
			get_overlay_constraints		fAccGetOverlayConstraints;
			allocate_overlay			fAccAllocateOverlay;
			release_overlay				fAccReleaseOverlay;
			configure_overlay			fAccConfigureOverlay;

			frame_buffer_config	fFrameBufferConfig;
			int					fModeCount;
			display_mode*		fModeList;

			ObjectDeleter<RenderingBuffer>
								fBackBuffer;
			ObjectDeleter<AccelerantBuffer>
								fFrontBuffer;

			display_mode		fDisplayMode;
			bool				fInitialModeSwitch;

			sem_id				fRetraceSemaphore;

	mutable	fill_rect_params*	fRectParams;
	mutable	uint32				fRectParamsCount;
	mutable	blit_params*		fBlitParams;
	mutable	uint32				fBlitParamsCount;

			// user preference: if false, avoid calling accelerant bitmap cursor hook
			bool			fUserEnableHardwareCursor;
			bool			fUserEnableCursorAnimation;
			// user preference: if false, disable 2D hardware acceleration (pure AGG)
			bool			fUserEnable2DAcceleration;
			// user preference: if false, disable small colored square on the bottom right corner for debugging purposes
			bool			fVisual2DDebug;
			thread_id		fCursorAnimationThread;
			sem_id			fCursorAnimationSem;
			volatile bool	fCursorAnimationTerminate;
			volatile bool	fCursorAnimationActive;
			bool			fCursorAnimationRunning;
			uint32			fCursorAnimationFrameCount;
			uint32			fCursorAnimationCurrentFrame;
			uint32			fCursorAnimationGeneration;
			bigtime_t		fCursorAnimationNextFrameAt;
			bigtime_t		fCursorAnimationStartAt;
			bigtime_t		fCursorAnimationLastMoveAt;
			bigtime_t		fCursorAnimationIdleDelay;
			bigtime_t		fCursorAnimationFrameDelay;
			uint32			fCursorAnimationStartDelay;
			uint32			fCursorAnimationTrigger;
			uint32			fCursorAnimationSupportedFrames;
			float			fCursorAnimationSpeedFactor;
			float			fUserCursorAnimationSpeedFactor;
			uint32			fUserCursorAnimationIdleDelayMs;
};

#endif // ACCELERANT_HW_INTERFACE_H
