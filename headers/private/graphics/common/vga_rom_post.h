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

	modify_legacy_register() is a smaller, chip-agnostic sibling: it does
	the same temporary "route legacy VGA resources (0x3C0-0x3DF, the
	0xA0000-0xBFFFF window) to this card via its ancestor PCI-to-PCI
	bridges" dance get_edid() uses, but instead of running the card's
	VBIOS through x86emu, it just does one register read-modify-write
	itself -- for any driver whose secondary-GPU bring-up needs a legacy
	VGA port poke that only works while this card legitimately owns
	those shared ports (confirmed need: enabling a chip's "new MMIO
	register block" switch, and the handful of other VGA-standard
	bootstrap registers a given chip's own accelerant normally pokes
	before MMIO is live -- all of them *only* reachable via the legacy
	ports in the first place, so they have to happen inside this same
	routed window, not later from the accelerant once routing has been
	restored to whichever card normally owns it). Available to every
	driver this module can route VGA resources for, not tied to any
	specific chip family.

	Covers both indexed registers (set indexPort != 0: writes `index` to
	indexPort first, same convention as a VGA CRTC/Sequencer register)
	and plain, non-indexed ports (indexPort == 0: `index` is ignored).
	readPort/writePort are usually the same port (read-modify-write a
	single register); pass different values for a port pair with split
	read/write addresses (e.g. the standard VGA Miscellaneous Output
	Register, read at 0x3CC but written at 0x3C2). To write an exact
	value rather than set/clear a few bits, pass clearBits=0xFF and
	setBits=the desired byte.
*/
typedef struct vga_rom_post_module_info {
	module_info	info;

	status_t	(*get_edid)(uint8 bus, uint8 device, uint8 function,
					edid1_raw* _edid);
	status_t	(*modify_legacy_register)(uint8 bus, uint8 device,
					uint8 function, uint16 indexPort, uint8 index,
					uint16 readPort, uint16 writePort, uint8 setBits,
					uint8 clearBits);
} vga_rom_post_module_info;


#define B_VGA_ROM_POST_MODULE_NAME "generic/vga_rom_post/v1"


#endif	/* _VGA_ROM_POST_H */
