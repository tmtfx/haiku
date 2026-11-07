/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _VGA_ROM_POST_H
#define _VGA_ROM_POST_H


#include <OS.h>
#include <module.h>

#include <edid_raw.h>


/*!	Emulated VBIOS POST for secondary GPUs with no usable EFI/GOP path.

	Some older or embedded graphics chips (confirmed case: Silicon Motion
	SM750) carry only a legacy x86 expansion ROM, with no EFI driver image
	at all -- the EFI/GOP boot-time EDID path (see boot_edid.h) cannot get
	anything from them, since no child output handle is ever created for
	them. This module runs that legacy VBIOS's own init routine through
	an x86 real-mode emulator (x86emu) in a synthetic, mostly-fake
	environment -- not a copy of real low memory like generic/bios/v1
	uses for the *primary* adapter -- then calls the VBIOS's own,
	now-installed INT 10h handler with AX=4F15h (VESA BIOS Extensions /
	DDC) to recover the raw EDID, the same way a real BIOS would during a
	legacy boot.

	Disabled by default (see vga_rom_post.settings, "enable" parameter):
	this executes arbitrary, unaudited third-party firmware code, albeit
	sandboxed inside the emulator's own fake address space plus whatever
	real hardware access (PCI config space, the target device's own BAR0)
	it's explicitly given.

	Usage: get_module(B_VGA_ROM_POST_MODULE_NAME, ...), then get_edid()
	for the specific card whose legacy_vga_rom_info entry (boot_edid.h,
	LEGACY_VGA_ROM_LIST_BOOT_INFO) you want to try.
*/
typedef struct vga_rom_post_module_info {
	module_info	info;

	status_t	(*get_edid)(uint8 bus, uint8 device, uint8 function,
					edid1_raw* _edid);
} vga_rom_post_module_info;


#define B_VGA_ROM_POST_MODULE_NAME "generic/vga_rom_post/v1"


#endif	/* _VGA_ROM_POST_H */
