/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "pci_video.h"

#include <string.h>

#include <boot/platform.h>
#include <boot/stage2.h>

#include "efi_platform.h"
#include <efi/protocol/edid.h>
#include <efi/protocol/pci-io.h>


// Matches PCI_display (headers/os/drivers/PCI.h, class_base value 0x03)
// and the config-space offset of class_base (same header, 0x0b). Not
// including PCI.h here to avoid pulling bus_manager.h/module.h into the
// boot loader build.
static const uint8 kPciClassDisplay = 0x03;
static const uint32 kPciConfigOffsetClassBase = 0x0b;

// boot_edid::source values, see headers/private/kernel/boot/kernel_args.h
static const uint8 kBootEdidSourceGopDiscovered = 0;
static const uint8 kBootEdidSourceGopActive = 1;

// PCI Expansion ROM structures (PCI Firmware Specification). Defined here
// rather than pulled from an EDK2-style header, since we only need to walk
// the image chain looking for a usable image, not implement a full PCI
// option ROM loader.
static const uint16 kPciExpansionRomSignature = 0xAA55;
static const uint32 kPciDataStructureSignature = 0x52494350; // "PCIR", LE
static const uint8 kPciCodeTypePcAt = 0x00;
static const uint8 kPciCodeTypeEfi = 0x03;
static const uint8 kPciDataIndicatorLastImage = 0x80;

struct pci_expansion_rom_header {
	uint16	signature;
	uint8	reserved[0x16];
	uint16	pcir_offset;
} _PACKED;

struct pci_data_structure {
	uint32	signature;
	uint16	vendor_id;
	uint16	device_id;
	uint16	reserved0;
	uint16	length;
	uint8	revision;
	uint8	class_code[3];
	uint16	image_length;	// in 512-byte units
	uint16	code_revision;
	uint8	code_type;
	uint8	indicator;		// bit 7 = last image in the chain
	uint16	reserved1;
} _PACKED;

struct efi_pci_expansion_rom_header {
	uint16	signature;
	uint16	initialization_size;
	uint32	efi_signature;		// 0x0EF1
	uint16	efi_subsystem;
	uint16	efi_machine_type;
	uint16	compression_type;	// 0 = uncompressed, 1 = compressed
	uint8	reserved[8];
	uint16	efi_image_header_offset;
	uint16	pcir_offset;
} _PACKED;

static efi_guid sPciIoGuid = EFI_PCI_IO_PROTOCOL_GUID;
static efi_guid sEdidDiscoveredGuid = EFI_EDID_DISCOVERED_PROTOCOL_GUID;
static efi_guid sEdidActiveGuid = EFI_EDID_ACTIVE_PROTOCOL_GUID;

// Collected here first (fixed cap, matches MAX_BOOT_EDIDS) and only copied
// into a single kernel_args_malloc'd array once the whole PCI scan is
// done, so we don't need to know the final count up front.
static boot_edid sCollectedEdids[MAX_BOOT_EDIDS];
static uint32 sCollectedEdidCount = 0;

// Same idea for legacy expansion ROMs collected from GPUs with no usable
// EFI/GOP path at all (see efi_copy_legacy_rom()).
static legacy_vga_rom sCollectedLegacyRoms[MAX_LEGACY_VGA_ROMS];
static uint32 sCollectedLegacyRomCount = 0;


// Connects the GOP driver(s) for one display-class PCI handle (a no-op if
// already connected) and collects the raw EDID of every child output
// handle it creates into sCollectedEdids[]. Returns how many entries were
// added for this handle in this call (0 means the caller should try
// harder -- manual OpROM load, then legacy ROM collection).
static uint32
efi_collect_display_edids(efi_handle gpuHandle, uint16 segment, uint8 bus,
	uint8 device, uint8 function)
{
	uint32 addedCount = 0;

	efi_status status = kBootServices->ConnectController(gpuHandle, NULL,
		NULL, true);
	dprintf("efi:   ConnectController status %#lx\n", status);

	efi_open_protocol_information_entry* entries = NULL;
	size_t entryCount = 0;
	status = kBootServices->OpenProtocolInformation(gpuHandle, &sPciIoGuid,
		&entries, &entryCount);
	if (status != EFI_SUCCESS || entries == NULL) {
		dprintf("efi:   no open-protocol information (status %#lx)\n",
			status);
		return 0;
	}

	uint32 outputIndex = 0;
	for (size_t i = 0; i < entryCount; i++) {
		if ((entries[i].attributes & EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER)
				== 0) {
			// Not a child controller relationship -- e.g. the GOP driver
			// itself opening PCI I/O BY_DRIVER. The child device handle we
			// want is controller_handle, never agent_handle (the driver's
			// own image handle).
			continue;
		}

		efi_handle child = entries[i].controller_handle;

		efi_edid_protocol* edid = NULL;
		const char* sourceName = NULL;
		uint8 source = 0;
		status = kBootServices->HandleProtocol(child, &sEdidDiscoveredGuid,
			(void**)&edid);
		if (status == EFI_SUCCESS && edid != NULL) {
			sourceName = "discovered";
			source = kBootEdidSourceGopDiscovered;
		} else {
			status = kBootServices->HandleProtocol(child, &sEdidActiveGuid,
				(void**)&edid);
			if (status == EFI_SUCCESS && edid != NULL) {
				sourceName = "active";
				source = kBootEdidSourceGopActive;
			} else {
				edid = NULL;
			}
		}

		if (edid == NULL || edid->SizeOfEdid == 0) {
			dprintf("efi:   output %u: no EDID\n", outputIndex);
			outputIndex++;
			continue;
		}

		dprintf("efi:   output %u: source=%s size=%u manufacturer=%02x%02x\n",
			outputIndex, sourceName, edid->SizeOfEdid, edid->Edid[8],
			edid->Edid[9]);

		if (sCollectedEdidCount >= MAX_BOOT_EDIDS) {
			dprintf("efi:   boot EDID list full (%u), dropping this one\n",
				MAX_BOOT_EDIDS);
			outputIndex++;
			continue;
		}

		uint8* raw = (uint8*)kernel_args_malloc(edid->SizeOfEdid);
		if (raw != NULL) {
			memcpy(raw, edid->Edid, edid->SizeOfEdid);

			boot_edid& entry = sCollectedEdids[sCollectedEdidCount++];
			entry.pci_segment = segment;
			entry.pci_bus = bus;
			entry.pci_device = device;
			entry.pci_function = function;
			entry.output_index = (uint8)outputIndex;
			entry.source = source;
			entry.size = (uint16)edid->SizeOfEdid;
			entry.data = raw;
			addedCount++;
		}

		outputIndex++;
	}

	kBootServices->FreePool(entries);
	return addedCount;
}


// Walks a PCI expansion ROM's image chain (PCI Firmware Specification)
// looking for the first image of the given code type. On success, fills
// _imageOffset (the offset of that image's own header within `rom`) and
// _pcir (pointer to its PCI Data Structure) and returns true.
static bool
efi_find_code_type_image(const uint8* rom, size_t romSize, uint8 codeType,
	size_t* _imageOffset, const pci_data_structure** _pcir)
{
	size_t offset = 0;
	while (offset + sizeof(pci_expansion_rom_header) <= romSize) {
		const pci_expansion_rom_header* header
			= (const pci_expansion_rom_header*)(rom + offset);
		if (header->signature != kPciExpansionRomSignature)
			break;

		size_t pcirOffset = offset + header->pcir_offset;
		if (pcirOffset + sizeof(pci_data_structure) > romSize)
			break;

		const pci_data_structure* pcir
			= (const pci_data_structure*)(rom + pcirOffset);
		if (pcir->signature != kPciDataStructureSignature)
			break;

		if (pcir->code_type == codeType) {
			*_imageOffset = offset;
			*_pcir = pcir;
			return true;
		}

		if ((pcir->indicator & kPciDataIndicatorLastImage) != 0)
			break;

		size_t imageLength = (size_t)pcir->image_length * 512;
		if (imageLength == 0)
			break;
		offset += imageLength;
	}

	return false;
}


// Phase 5: for a GPU with no EDID-bearing child handle yet, check whether
// its own expansion ROM contains an EFI driver image that the firmware
// simply never connected (some firmwares only auto-connect the console
// GPU's driver). If found and uncompressed, load and start it, then let
// the caller retry efi_collect_display_edids(). Returns false (not an
// error, just "nothing changed") if there's no EFI image, it's
// compressed (decompression not implemented), or loading it fails.
static bool
efi_try_load_oprom(efi_pci_io_protocol* pciIo)
{
	if (pciIo->RomImage == NULL || pciIo->RomSize == 0)
		return false;

	const uint8* rom = (const uint8*)pciIo->RomImage;
	size_t romSize = (size_t)pciIo->RomSize;

	size_t imageOffset;
	const pci_data_structure* pcir;
	if (!efi_find_code_type_image(rom, romSize, kPciCodeTypeEfi,
			&imageOffset, &pcir)) {
		dprintf("efi:   no EFI image in expansion ROM\n");
		return false;
	}

	const efi_pci_expansion_rom_header* efiHeader
		= (const efi_pci_expansion_rom_header*)(rom + imageOffset);
	if (efiHeader->compression_type != 0) {
		dprintf("efi:   EFI image in expansion ROM is compressed, "
			"decompression not implemented, skipping\n");
		return false;
	}

	size_t fullImageLength = (size_t)pcir->image_length * 512;
	size_t peOffset = imageOffset + efiHeader->efi_image_header_offset;
	if (efiHeader->efi_image_header_offset >= fullImageLength
		|| peOffset >= romSize) {
		dprintf("efi:   malformed EFI expansion ROM header, skipping\n");
		return false;
	}
	size_t peSize = (imageOffset + fullImageLength) - peOffset;
	if (peOffset + peSize > romSize)
		peSize = romSize - peOffset;

	dprintf("efi:   found EFI image in expansion ROM (%lu bytes), "
		"loading\n", peSize);

	efi_handle imageHandle = NULL;
	efi_status status = kBootServices->LoadImage(false, kImage, NULL,
		(void*)(rom + peOffset), peSize, &imageHandle);
	if (status != EFI_SUCCESS || imageHandle == NULL) {
		dprintf("efi:   LoadImage failed (status %#lx)\n", status);
		return false;
	}

	size_t exitDataSize = 0;
	char16_t* exitData = NULL;
	status = kBootServices->StartImage(imageHandle, &exitDataSize,
		&exitData);
	dprintf("efi:   StartImage status %#lx\n", status);

	return status == EFI_SUCCESS;
}


// Phase 7: for a GPU with no usable EFI/GOP path at all (no connected
// driver, no EFI image to load manually either), save its raw legacy x86
// expansion ROM for the kernel's emulated VBIOS POST to try later. Just a
// signature sanity check here -- the real parsing (locating the PC-AT
// image's own init entry point) happens in the kernel, since that's
// where the x86 emulation to actually run it lives.
static void
efi_copy_legacy_rom(efi_pci_io_protocol* pciIo, uint16 segment, uint8 bus,
	uint8 device, uint8 function)
{
	if (pciIo->RomImage == NULL || pciIo->RomSize == 0) {
		dprintf("efi:   no expansion ROM available to copy\n");
		return;
	}

	const uint8* rom = (const uint8*)pciIo->RomImage;
	size_t romSize = (size_t)pciIo->RomSize;
	if (romSize < 2 || rom[0] != 0x55 || rom[1] != 0xAA) {
		dprintf("efi:   expansion ROM has no valid signature, not "
			"copying\n");
		return;
	}

	if (sCollectedLegacyRomCount >= MAX_LEGACY_VGA_ROMS) {
		dprintf("efi:   legacy VGA ROM list full (%u), dropping this "
			"one\n", MAX_LEGACY_VGA_ROMS);
		return;
	}

	uint8* copy = (uint8*)kernel_args_malloc(romSize);
	if (copy == NULL)
		return;
	memcpy(copy, rom, romSize);

	legacy_vga_rom& entry = sCollectedLegacyRoms[sCollectedLegacyRomCount++];
	entry.pci_segment = segment;
	entry.pci_bus = bus;
	entry.pci_device = device;
	entry.pci_function = function;
	entry.size = (uint32)romSize;
	entry.data = copy;

	dprintf("efi:   copied legacy expansion ROM (%lu bytes) for later "
		"VBIOS emulation\n", romSize);
}


extern "C" void
efi_enumerate_display_devices(void)
{
	gKernelArgs.boot_edid_count = 0;
	gKernelArgs.boot_edids = NULL;
	sCollectedEdidCount = 0;

	gKernelArgs.legacy_vga_rom_count = 0;
	gKernelArgs.legacy_vga_roms = NULL;
	sCollectedLegacyRomCount = 0;

	size_t handleCount = 0;
	efi_handle* handles = NULL;

	efi_status status = kBootServices->LocateHandleBuffer(ByProtocol,
		&sPciIoGuid, NULL, &handleCount, &handles);
	if (status != EFI_SUCCESS || handles == NULL) {
		dprintf("efi: no EFI_PCI_IO_PROTOCOL handles found (status %#lx)\n",
			status);
		return;
	}

	for (size_t i = 0; i < handleCount; i++) {
		efi_pci_io_protocol* pciIo = NULL;
		status = kBootServices->HandleProtocol(handles[i], &sPciIoGuid,
			(void**)&pciIo);
		if (status != EFI_SUCCESS || pciIo == NULL)
			continue;

		uint8 classBase = 0;
		status = pciIo->Pci.Read(pciIo, EfiPciIoWidthUint8,
			kPciConfigOffsetClassBase, 1, &classBase);
		if (status != EFI_SUCCESS || classBase != kPciClassDisplay)
			continue;

		size_t segment = 0, bus = 0, device = 0, function = 0;
		status = pciIo->GetLocation(pciIo, &segment, &bus, &device,
			&function);
		if (status != EFI_SUCCESS)
			continue;

		dprintf("efi: PCI display device %04lx:%02lx:%02lx.%lx\n", segment,
			bus, device, function);

		uint32 added = efi_collect_display_edids(handles[i], (uint16)segment,
			(uint8)bus, (uint8)device, (uint8)function);

		if (added == 0) {
			// No EDID via whatever GOP driver is (or isn't) already
			// connected. Some firmwares only auto-connect the console
			// GPU's driver -- try loading this one's own EFI image
			// manually before giving up on the GOP path entirely.
			if (efi_try_load_oprom(pciIo)) {
				added = efi_collect_display_edids(handles[i],
					(uint16)segment, (uint8)bus, (uint8)device,
					(uint8)function);
			}
		}

		if (added == 0) {
			// Still nothing: no EFI/GOP path exists for this card at
			// all (expected for older chips with only a legacy x86
			// VBIOS). Save its ROM for the kernel's emulated VBIOS POST
			// to try instead.
			efi_copy_legacy_rom(pciIo, (uint16)segment, (uint8)bus,
				(uint8)device, (uint8)function);
		}
	}

	kBootServices->FreePool(handles);

	if (sCollectedEdidCount > 0) {
		boot_edid* list = (boot_edid*)kernel_args_malloc(
			sCollectedEdidCount * sizeof(boot_edid));
		if (list != NULL) {
			// Not memcpy(): boot_edid::data is a FixedWidthPointer, a
			// non-trivial type, so copy-assign each entry instead.
			for (uint32 i = 0; i < sCollectedEdidCount; i++)
				list[i] = sCollectedEdids[i];
			gKernelArgs.boot_edids = list;
			gKernelArgs.boot_edid_count = sCollectedEdidCount;
		}
	}

	if (sCollectedLegacyRomCount > 0) {
		legacy_vga_rom* list = (legacy_vga_rom*)kernel_args_malloc(
			sCollectedLegacyRomCount * sizeof(legacy_vga_rom));
		if (list != NULL) {
			for (uint32 i = 0; i < sCollectedLegacyRomCount; i++)
				list[i] = sCollectedLegacyRoms[i];
			gKernelArgs.legacy_vga_roms = list;
			gKernelArgs.legacy_vga_rom_count = sCollectedLegacyRomCount;
		}
	}

	dprintf("efi: collected %u boot-time EDID(s) and %u legacy VGA "
		"ROM(s) from secondary enumeration\n", sCollectedEdidCount,
		sCollectedLegacyRomCount);
}
