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

static efi_guid sPciIoGuid = EFI_PCI_IO_PROTOCOL_GUID;
static efi_guid sEdidDiscoveredGuid = EFI_EDID_DISCOVERED_PROTOCOL_GUID;
static efi_guid sEdidActiveGuid = EFI_EDID_ACTIVE_PROTOCOL_GUID;

// Collected here first (fixed cap, matches MAX_BOOT_EDIDS) and only copied
// into a single kernel_args_malloc'd array once the whole PCI scan is
// done, so we don't need to know the final count up front.
static boot_edid sCollectedEdids[MAX_BOOT_EDIDS];
static uint32 sCollectedEdidCount = 0;


// Connects the GOP driver(s) for one display-class PCI handle (a no-op if
// already connected) and collects the raw EDID of every child output
// handle it creates into sCollectedEdids[].
static void
efi_collect_display_edids(efi_handle gpuHandle, uint16 segment, uint8 bus,
	uint8 device, uint8 function)
{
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
		return;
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
		}

		outputIndex++;
	}

	kBootServices->FreePool(entries);
}


extern "C" void
efi_enumerate_display_devices(void)
{
	gKernelArgs.boot_edid_count = 0;
	gKernelArgs.boot_edids = NULL;
	sCollectedEdidCount = 0;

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

		efi_collect_display_edids(handles[i], (uint16)segment, (uint8)bus,
			(uint8)device, (uint8)function);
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

	dprintf("efi: collected %u boot-time EDID(s) from secondary "
		"enumeration\n", sCollectedEdidCount);
}
