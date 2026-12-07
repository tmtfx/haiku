/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _GRAPHICS_COMMON_DRAW_LOGO_H
#define _GRAPHICS_COMMON_DRAW_LOGO_H


#include <OS.h>
#include <PCI.h>

#include <frame_buffer_console.h>

#include "boot_primary_ownership.h"
#include "Orthros-logo.h"


/*!	Shared by every graphics kernel driver's IS_PIRATI_BUILD boot-logo code:
	draws the 5-frame animated Orthros chimera exactly where the boot
	loader's own splash_logo.png (372x223, centered -- see
	compute_splash_logo_placement() in
	headers/private/kernel/boot/platform/generic/video_splash.h) left off,
	so the hand-off from boot loader to driver is seamless, then plays the
	rest of the animation: frames 0-3 at 100ms each, 700ms hold on the
	last frame. Blocks for the whole ~1.1s, matching the snooze(2000000)
	every driver already did after drawing its own static logo.

	fb: the caller's already-mapped framebuffer pointer, however that
	driver obtains it (own PCI BAR mapping, a pre-existing shared VRAM
	pointer, or FRAME_BUFFER_BOOT_INFO's own frame_buffer as a fallback --
	this helper doesn't care which).

	fbCapacityBytes: size in bytes of the mapped region behind fb, or 0 if
	fb is already known to be sized exactly to the boot framebuffer's own
	geometry (a fresh mapping sized from bi->bytes_per_row * bi->height,
	or the driver's own live display-mode framebuffer in the common
	single-GPU case). Pass the real size whenever fb comes from mapping
	the device's own PCI BAR independently of the boot geometry -- same
	hazard boot_primary_ownership.h documents: on a multi-GPU boot,
	bi->width/height/bytes_per_row describe whichever card the boot
	loader actually used, which can be larger than this card's own VRAM.
	0 skips the extra clamp.

	pciInfo: NULL if this driver has no PCI concept at all (the generic
	EFI/passthrough framebuffer driver) -- skips the ownership gate in
	that case. Otherwise, drawing is skipped unless
	boot_framebuffer_belongs_to_this_device(pciInfo) is true, so a
	non-primary card on a multi-GPU boot never touches a framebuffer that
	isn't its own.

	Takes a pointer, not a C++ reference: several graphics drivers (e.g.
	matrox, sm750) are plain C (.c, not .cpp).
*/
static inline void
draw_logo(const pci_info* pciInfo, uint8* fb, size_t fbCapacityBytes)
{
	if (fb == NULL)
		return;
	if (pciInfo != NULL && !boot_framebuffer_belongs_to_this_device(pciInfo))
		return;

	struct frame_buffer_boot_info* bi = (struct frame_buffer_boot_info*)
		get_boot_item(FRAME_BUFFER_BOOT_INFO, NULL);
	if (bi == NULL || bi->depth != 32)
		return;

	uint32 screenWidth = bi->width;
	uint32 screenHeight = bi->height;
	uint32 bytesPerRow = bi->bytes_per_row != 0
		? (uint32)bi->bytes_per_row : screenWidth * 4;
	uint32 fbPitch = bytesPerRow / 4;

	if (kOrthrosLogoWidth > screenWidth || kOrthrosLogoHeight > screenHeight)
		return;

	// Same centering formula as compute_splash_logo_placement() in
	// video_splash.h with placement 50/50 -- keeps frame 0 exactly where
	// the boot loader's splash_logo.png left off. Vertically, the boot
	// loader doesn't center the logo alone: it reserves room below it
	// for the icon strip (kSplashIconsHeight/2 = 40px, from
	// headers/private/kernel/boot/images.h -- kSplashIconsHeight is 80)
	// as part of the block being centered, which puts the logo itself
	// kBootIconsReservedHeight/2 = 20px above pure (screenHeight -
	// kOrthrosLogoHeight)/2. Skipping this reservation is exactly what
	// caused the visible jump between the boot loader's splash and the
	// first animation frame.
	const uint32 kBootIconsReservedHeight = 40;
	int32 startX = (int32)((screenWidth - kOrthrosLogoWidth) / 2);
	if (startX < 0)
		startX = 0;
	int32 startY = (int32)((screenHeight - kOrthrosLogoHeight
		- kBootIconsReservedHeight) / 2);
	// Provisional 1px nudge on top of the formula above, pending visual
	// confirmation against the boot loader's actual splash_logo.png
	// placement on real hardware.
	startY -= 1;
	if (startY < 0)
		startY = 0;

	if (fbCapacityBytes != 0) {
		size_t needed = (size_t)(startY + kOrthrosLogoHeight - 1) * bytesPerRow
			+ (size_t)(startX + kOrthrosLogoWidth) * 4;
		if (needed > fbCapacityBytes)
			return;
	}

	// Frame 0 is identical to the boot loader's own splash_logo.png, so
	// holding it any longer than the other frames would just be wasted
	// time -- only the final frame gets a longer hold, since driver init
	// is about to resume right after it.
	static const bigtime_t kFrameDelay[5] =
		{ 100000, 100000, 100000, 100000, 700000 };

	for (uint32 frame = 0; frame < kOrthrosLogoFrameCount; frame++) {
		const uint32* logo = kOrthrosLogoFrames[frame];

		for (uint32 y = 0; y < kOrthrosLogoHeight
				&& (startY + y) < screenHeight; y++) {
			uint32 fbOffset = (uint32)(startY + y) * fbPitch * 4
				+ (uint32)startX * 4;
			uint32 logoRowOffset = y * kOrthrosLogoWidth;
			uint32 remainingWidth = screenWidth - startX;
			uint32 copyPixels = (kOrthrosLogoWidth < remainingWidth)
				? kOrthrosLogoWidth : remainingWidth;

			user_memcpy(fb + fbOffset, (void*)&logo[logoRowOffset],
				copyPixels * sizeof(uint32));
		}

		snooze(kFrameDelay[frame]);
	}
}


#endif	/* _GRAPHICS_COMMON_DRAW_LOGO_H */
