/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "pci_video.h"

#include <boot/platform.h>

#include "efi_platform.h"
#include <efi/protocol/pci-io.h>


// Matches PCI_display (headers/os/drivers/PCI.h, class_base value 0x03)
// and the config-space offset of class_base (same header, 0x0b). Not
// including PCI.h here to avoid pulling bus_manager.h/module.h into the
// boot loader build.
static const uint8 kPciClassDisplay = 0x03;
static const uint32 kPciConfigOffsetClassBase = 0x0b;

static efi_guid sPciIoGuid = EFI_PCI_IO_PROTOCOL_GUID;


extern "C" void
efi_enumerate_display_devices(void)
{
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
	}

	kBootServices->FreePool(handles);
}
