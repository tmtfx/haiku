/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _BOOT_EDID_H
#define _BOOT_EDID_H


#include <SupportDefs.h>


#define BOOT_EDID_LIST_BOOT_INFO	"boot_edid_list/v1"
#define MAX_BOOT_EDIDS				16


// Kernel-heap-resident copy of one entry from kernel_args' boot_edid list
// (headers/private/kernel/boot/kernel_args.h), published under the
// BOOT_EDID_LIST_BOOT_INFO boot item by frame_buffer_console.cpp for any
// kernel driver to consume via get_boot_item(). Mirrors kernel_args'
// struct boot_edid field for field, except `data`: a plain kernel
// pointer here, since this copy only ever exists post-boot-handoff --
// no 32-bit-loader/64-bit-kernel compatibility concern applies, unlike
// the FixedWidthPointer used in kernel_args itself.
typedef struct boot_edid_info {
	uint16	pci_segment;
	uint8	pci_bus;
	uint8	pci_device;
	uint8	pci_function;
	uint8	output_index;
		// Position among the GPU's child output handles at boot time.
		// Not guaranteed to correspond to any driver's own connector
		// numbering -- see the driver-side matching code that consumes
		// this list.
	uint8	source;
		// 0 = GOP EFI_EDID_DISCOVERED_PROTOCOL, 1 = GOP
		// EFI_EDID_ACTIVE_PROTOCOL, 2 = VBE (primary adapter only),
		// 3 = emulated VBIOS (future work).
	uint16	size;
		// Valid bytes in data: 128 * (1 + extension block count).
	uint8*	data;
} boot_edid_info;


#define LEGACY_VGA_ROM_LIST_BOOT_INFO	"legacy_vga_rom_list/v1"
#define MAX_LEGACY_VGA_ROMS			8

// Kernel-heap-resident copy of one entry from kernel_args' legacy_vga_rom
// list -- the raw expansion ROM of a GPU with no usable EFI/GOP path,
// for the kernel's emulated VBIOS POST (see vga_rom_post, future work)
// to execute. Mirrors kernel_args' struct legacy_vga_rom field for
// field, `data` a plain pointer for the same reason as boot_edid_info
// above.
typedef struct legacy_vga_rom_info {
	uint16	pci_segment;
	uint8	pci_bus;
	uint8	pci_device;
	uint8	pci_function;
	uint32	size;
	uint8*	data;
} legacy_vga_rom_info;


#endif	/* _BOOT_EDID_H */
