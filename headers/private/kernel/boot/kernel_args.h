/*
 * Copyright 2002-2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */
#ifndef KERNEL_BOOT_KERNEL_ARGS_H
#define KERNEL_BOOT_KERNEL_ARGS_H


#include <SupportDefs.h>

#include <boot/elf.h>
#include <boot/disk_identifier.h>
#include <boot/driver_settings.h>

#include <platform_kernel_args.h>
#include <arch_kernel_args.h>

#include <util/FixedWidthPointer.h>


#define CURRENT_KERNEL_ARGS_VERSION	1
#define MAX_KERNEL_ARGS_RANGE		20
#define MAX_BOOT_EDIDS				16
#define MAX_LEGACY_VGA_ROMS			8

// names of efi boot_volume fields
#define BOOT_EFI_SMBIOS_V2_ROOT		"_boot_efi smbiosv2root"
#define BOOT_EFI_SMBIOS_V3_ROOT		"_boot_efi smbiosv3root"

// names of common boot_volume fields
#define BOOT_METHOD						"boot method"
#define BOOT_VOLUME_USER_SELECTED		"user selected"
#define BOOT_VOLUME_BOOTED_FROM_IMAGE	"booted from image"
#define BOOT_VOLUME_PACKAGED			"packaged"
#define BOOT_VOLUME_PACKAGES_STATE		"packages state"
#define BOOT_VOLUME_PARTITION_OFFSET	"partition offset"
#define BOOT_VOLUME_PARTITION_SIZE		"partition size"
#define BOOT_VOLUME_DISK_IDENTIFIER		"disk identifier"
// True if the loader booted a nested "boot from file" image instead of
// the host partition's own volume (see bootman.S/FileMapDisk). When set,
// BOOT_VOLUME_PARTITION_OFFSET/_SIZE describe the HOST partition on the
// real disk, not the image's own inner partition -- the kernel must look
// for the same nested image inside that host partition itself, the same
// way the loader did, not mount the host partition's own filesystem.
#define BOOT_VOLUME_FILE_BOOT_IMAGE		"file boot image"

// boot methods
enum {
	BOOT_METHOD_HARD_DISK	= 0,
	BOOT_METHOD_CD			= 1,
	BOOT_METHOD_NET			= 2,

	BOOT_METHOD_DEFAULT		= BOOT_METHOD_HARD_DISK
};

// One raw EDID block collected at boot time from a GPU's own firmware
// (EFI GOP child output, or -- in later work -- VBE/emulated VBIOS),
// keyed by PCI location. Kept raw (undecoded) so extension blocks aren't
// lost; see src/system/boot/platform/efi/pci_video.cpp.
struct boot_edid {
	uint16	pci_segment;
	uint8	pci_bus;
	uint8	pci_device;
	uint8	pci_function;
	uint8	output_index;
		// Position among the GPU's child output handles. Not guaranteed to
		// correspond to any particular driver's own connector numbering.
	uint8	source;
		// 0 = GOP EFI_EDID_DISCOVERED_PROTOCOL, 1 = GOP
		// EFI_EDID_ACTIVE_PROTOCOL, 2 = VBE (primary adapter only),
		// 3 = emulated VBIOS (future work).
	uint16	size;
		// Valid bytes in data: 128 * (1 + extension block count).
	FixedWidthPointer<uint8> data;
} _PACKED;


// Raw copy of a PCI display-class device's legacy x86 expansion ROM
// (PCI_CODE_TYPE_PCAT_IMAGE, "55 AA" signature), collected at boot time
// for GPUs with no usable EFI/GOP image -- the EFI/GOP path cannot get
// an EDID for these at all, since no child output handle is ever
// created. Consumed by the kernel's emulated VBIOS POST (x86emu), which
// runs the image's init routine in a fake environment to recover its
// EDID the same way real BIOS firmware would during a legacy boot. See
// src/system/boot/platform/efi/pci_video.cpp.
struct legacy_vga_rom {
	uint16	pci_segment;
	uint8	pci_bus;
	uint8	pci_device;
	uint8	pci_function;
	uint32	size;
		// Bytes in data: the whole expansion ROM image as read by the
		// firmware (PciIo->RomImage/RomSize), header included.
	FixedWidthPointer<uint8> data;
} _PACKED;


typedef struct kernel_args {
	uint32		kernel_args_size;
	uint32		version;

	FixedWidthPointer<struct preloaded_image> kernel_image;
	FixedWidthPointer<struct preloaded_image> preloaded_images;

	uint32		num_physical_memory_ranges;
	addr_range	physical_memory_range[MAX_PHYSICAL_MEMORY_RANGE];
	uint32		num_physical_allocated_ranges;
	addr_range	physical_allocated_range[MAX_PHYSICAL_ALLOCATED_RANGE];
	uint32		num_virtual_allocated_ranges;
	addr_range	virtual_allocated_range[MAX_VIRTUAL_ALLOCATED_RANGE];
	uint32		num_kernel_args_ranges;
	addr_range	kernel_args_range[MAX_KERNEL_ARGS_RANGE];
	uint64		ignored_physical_memory;

	uint32		num_cpus;
	addr_range	cpu_kstack[SMP_MAX_CPUS];

	// boot volume KMessage data
	FixedWidthPointer<void> boot_volume;
	int32		boot_volume_size;

	FixedWidthPointer<struct driver_settings_file> driver_settings;

	struct {
		addr_range	physical_buffer;
		uint32	bytes_per_row;
		uint16	width;
		uint16	height;
		uint8	depth;
		bool	enabled;
	} frame_buffer;

	FixedWidthPointer<void> vesa_modes;
	uint16		vesa_modes_size;
	uint8		vesa_capabilities;
	FixedWidthPointer<void> edid_info;

	FixedWidthPointer<void> debug_output;
		// If keep_debug_output_buffer, points to a ring_buffer, else to a
		// simple flat buffer. In either case it stores the debug output from
		// the boot loader.
	FixedWidthPointer<void> previous_debug_output;
		// A flat pointer to a buffer containing the debug output from the
		// previous session. May be NULL.
	uint32		debug_size;
		// If keep_debug_output_buffer, the size of the ring buffer, otherwise
		// the size of the flat buffer debug_output points to.
	uint32		previous_debug_size;
		// The size of the buffer previous_debug_output points to. Used as a
		// boolean indicator whether to save the previous session's debug output
		// until initialized for the kernel.
	bool		keep_debug_output_buffer;
		// If true, debug_output is a ring buffer, otherwise a flat buffer.

	platform_kernel_args platform_args;
	arch_kernel_args arch_args;

	// bootsplash data
	FixedWidthPointer<uint8> boot_splash;

	// optional microcode
	FixedWidthPointer<void> ucode_data;
	uint32	ucode_data_size;

	// boot-time EDID list collected from all GPUs' own firmware, not just
	// the primary adapter (gKernelArgs.edid_info, above, stays as-is for
	// back compat with vesa/framebuffer/intel_extreme/etc).
	uint32		boot_edid_count;
	FixedWidthPointer<struct boot_edid> boot_edids;

	// Legacy expansion ROMs collected from GPUs with no usable EFI/GOP
	// image, for the kernel's emulated VBIOS POST to consume.
	uint32		legacy_vga_rom_count;
	FixedWidthPointer<struct legacy_vga_rom> legacy_vga_roms;

} _PACKED kernel_args;


// NOTE: each sentinel below must be defined relative to the one before it
// (not re-derived from sizeof(kernel_args) directly), or appending a new
// tier silently changes what the older sentinels mean. See
// kernel_args_size_v2's comment for why this matters.

const size_t kernel_args_size_v3 = sizeof(kernel_args)
	- sizeof(FixedWidthPointer<struct legacy_vga_rom>) - sizeof(uint32);
	// Size of kernel_args before legacy_vga_rom_count/legacy_vga_roms were
	// added.

const size_t kernel_args_size_v2 = kernel_args_size_v3
	- sizeof(FixedWidthPointer<struct boot_edid>) - sizeof(uint32);
	// Size of kernel_args before boot_edid_count/boot_edids were added.
	// A boot loader built before this change produces exactly this many
	// bytes; main.cpp zero-fills the two new fields for it.

const size_t kernel_args_size_v1 = kernel_args_size_v2
	- sizeof(FixedWidthPointer<void>) - sizeof(uint32);
	// Size of kernel_args before ucode_data/ucode_data_size were added.

static_assert(kernel_args_size_v1 < kernel_args_size_v2,
	"kernel_args size sentinels out of order -- a new tier must be chained "
	"off the previous sentinel, not re-derived from sizeof(kernel_args)");
static_assert(kernel_args_size_v2 < kernel_args_size_v3,
	"kernel_args size sentinels out of order -- a new tier must be chained "
	"off the previous sentinel, not re-derived from sizeof(kernel_args)");
static_assert(kernel_args_size_v3 < sizeof(kernel_args),
	"kernel_args size sentinels out of order -- a new tier must be chained "
	"off the previous sentinel, not re-derived from sizeof(kernel_args)");


#endif	/* KERNEL_BOOT_KERNEL_ARGS_H */
