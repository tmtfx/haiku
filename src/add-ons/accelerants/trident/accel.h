/*
 * Copyright 1992-2003, Alan Hourihane. All rights reserved.
 * Copyright 2026, Fabio Tomat. All rights reserved.
 * Copyright 2026, Gemini CLI. All rights reserved.
 *
 * SPDX-License-Identifier: HPND
 *
 * TridentRegRec mirrors the field layout of TRIDENTRegRec, xf86-video-
 * trident's trident.h:77-83 (tridentRegs3x4/3CE/3C4/DAC/Clock arrays;
 * https://gitlab.freedesktop.org/xorg/driver/xf86-video-trident; not
 * vendored in this tree). (An earlier commit in this module's history
 * declared the whole module MIT-licensed; it is not.)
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
#ifndef TRIDENT_ACCEL_H
#define TRIDENT_ACCEL_H


#include "DriverInterface.h"
#include <video_overlay.h>


#undef TRACE

#ifdef ENABLE_DEBUG_TRACE
extern "C" void  _sPrintf(const char* format, ...);
#	define TRACE(x...) _sPrintf("Trident: " x)
#else
#	define TRACE(x...) ;
#endif


struct AccelerantInfo {
	int			 deviceFileDesc;

	SharedInfo*	 sharedInfo;
	area_id		 sharedInfoArea;

	uint8*		 regs;
	area_id		 regsArea;

	display_mode* modeList;
	area_id		 modeListArea;

	bool	bAccelerantIsClone;
};

extern AccelerantInfo gInfo;


// VGA MMIO offset and helper definitions
#define TRIDENT_MMIO_VGA 0x00000

#define INREG8(addr)        *((volatile uint8*)(gInfo.regs + (uint32)(addr)))
#define INREG16(addr)       *((volatile uint16*)(gInfo.regs + (uint32)(addr)))
#define INREG32(addr)       *((volatile uint32*)(gInfo.regs + (uint32)(addr)))

#define OUTREG8(addr, val)   *((volatile uint8*)(gInfo.regs + (uint32)(addr))) = (uint8)(val)
#define OUTREG16(addr, val)  *((volatile uint16*)(gInfo.regs + (uint32)(addr))) = (uint16)(val)
#define OUTREG32(addr, val)  *((volatile uint32*)(gInfo.regs + (uint32)(addr))) = (uint32)(val)

inline uint8 read_reg8(uint32 offset) { return INREG8(offset); }
inline void write_reg8(uint32 offset, uint8 value) { OUTREG8(offset, value); }

inline uint8 read_vga_reg(uint32 port) { return read_reg8(TRIDENT_MMIO_VGA + port); }
inline void write_vga_reg(uint32 port, uint8 value) { write_reg8(TRIDENT_MMIO_VGA + port, value); }

inline uint8 read_crtc_reg(uint8 index) {
	write_vga_reg(0x3D4, index);
	return read_vga_reg(0x3D5);
}

inline void write_crtc_reg(uint8 index, uint8 value) {
	write_vga_reg(0x3D4, index);
	write_vga_reg(0x3D5, value);
}

inline uint8 read_seq_reg(uint8 index) {
	write_vga_reg(0x3C4, index);
	return read_vga_reg(0x3C5);
}

inline void write_seq_reg(uint8 index, uint8 value) {
	write_vga_reg(0x3C4, index);
	write_vga_reg(0x3C5, value);
}

inline uint8 read_gfx_reg(uint8 index) {
	write_vga_reg(0x3CE, index);
	return read_vga_reg(0x3CF);
}

inline void write_gfx_reg(uint8 index, uint8 value) {
	write_vga_reg(0x3CE, index);
	write_vga_reg(0x3CF, value);
}


#include "trident_regs.h"

// Redefine standard X.org macros to use Haiku accelerant MMIO
/*
#undef OUTB
#undef INB
#undef OUTW
#undef OUTW_3C4
#undef OUTW_3CE
#undef OUTW_3x4
#undef INB_3x4
#undef INB_3C4
#undef INB_3CE
*/

struct TridentRegRec {
	uint8 tridentRegs3C4[32];
	uint8 tridentRegs3CE[128];
	uint8 tridentRegs3x4[128];
	uint8 tridentRegsDAC[16];
	uint8 tridentRegsClock[8];
};

typedef TridentRegRec* TridentRegPtr;


#if defined(__cplusplus)
extern "C" {
#endif

// General Hook Declarations
status_t InitAccelerant(int fd);
ssize_t  AccelerantCloneInfoSize(void);
void	 GetAccelerantCloneInfo(void* data);
status_t CloneAccelerant(void* data);
void	 UninitAccelerant(void);
status_t GetAccelerantDeviceInfo(accelerant_device_info* adi);
sem_id	 AccelerantRetraceSemaphore(void);
bool	 IsBootPrimary(void);

// Mode Hook Declarations
uint32	 AccelerantModeCount(void);
status_t GetModeList(display_mode* dm);
status_t ProposeDisplayMode(display_mode* target, const display_mode* low, const display_mode* high);
status_t SetDisplayMode(display_mode* mode_to_set);
status_t GetDisplayMode(display_mode* current_mode);
status_t GetFrameBufferConfig(frame_buffer_config* a_frame_buffer);
status_t GetPixelClockLimits(display_mode* dm, uint32* low, uint32* high);
status_t MoveDisplay(uint16 h_display_start, uint16 v_display_start);
status_t GetTimingConstraints(display_timing_constraints* dtc);
status_t GetPreferredDisplayMode(display_mode* preferredMode);
status_t GetEdidInfo(void* info, size_t size, uint32* _version);
status_t SetEdidInfo(void* info, size_t size, uint32 _version);

// Engine Hook Declarations
uint32   AccelerantEngineCount(void);
status_t AcquireEngine(uint32 capabilities, uint32 max_wait, sync_token* st, engine_token** et);
status_t ReleaseEngine(engine_token* et, sync_token* st);
void	 WaitEngineIdle(void);
status_t GetSyncToken(engine_token* et, sync_token* st);
status_t SyncToToken(sync_token* st);

// Cursor Hook Declarations
status_t SetCursorShape(uint16 width, uint16 height, uint16 hot_x, uint16 hot_y,
						uint8* andMask, uint8* xorMask);
status_t SetCursorBitmap(uint16 width, uint16 height, uint16 hot_x, uint16 hot_y,
						color_space colorSpace, uint16 bytesPerRow, const uint8* bitmapData);
uint32   GetCursorBits(void);
void	 MoveCursor(uint16 x, uint16 y);
void	 ShowCursor(bool bShow);
bool	 SupportsCursorAnimation(void);
uint32	 CursorSupportedFrames(void);
status_t StartCursorAnimation(void);
status_t StopCursorAnimation(void);
status_t SetCursorAnimationSpeed(float speedFactor);
status_t SetCursorAnimationStartDelay(uint32 startDelayMs);
void	 CursorAnimationUninit(void);

// Overlay Hook Declarations
uint32 trident_overlay_count(const display_mode* dm);
const uint32* trident_overlay_supported_spaces(const display_mode* dm);
uint32 trident_overlay_supported_features(uint32 a_color_space);
const overlay_buffer* trident_allocate_overlay_buffer(color_space cs, uint16 width, uint16 height);
status_t trident_release_overlay_buffer(const overlay_buffer* ob);
status_t trident_get_overlay_constraints(const display_mode* dm, const overlay_buffer* ob, overlay_constraints* oc);
overlay_token trident_allocate_overlay(void);
status_t trident_release_overlay(overlay_token ot);
status_t trident_configure_overlay(overlay_token ot, const overlay_buffer* ob, const overlay_window* ow, const overlay_view* ov);

// DPMS Hook Declarations
uint32 trident_dpms_mode(void);
uint32 trident_dpms_capabilities(void);
status_t trident_set_dpms_mode(uint32 mode);

// Palette Hook Declarations
void trident_set_indexed_colors(uint count, uint8 first, uint8* color_data, uint32 flags);

#if defined(__cplusplus)
}
#endif

#if defined(__cplusplus)
struct edid1_info;
bool GetEdidInfoI2C(struct edid1_info* edid);
#endif

#endif	// TRIDENT_ACCEL_H
