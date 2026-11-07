// Copyright 2026 Haiku, Inc. All rights reserved.
// Distributed under the terms of the MIT License.

#pragma once

#include <efi/boot-services.h>
#include <efi/types.h>

#define EFI_PCI_IO_PROTOCOL_GUID \
    {0x4cf5b200, 0x68b8, 0x4ca5, {0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a}}
extern efi_guid PciIoProtocol;

typedef enum {
    EfiPciIoWidthUint8,
    EfiPciIoWidthUint16,
    EfiPciIoWidthUint32,
    EfiPciIoWidthUint64,
    EfiPciIoWidthFifoUint8,
    EfiPciIoWidthFifoUint16,
    EfiPciIoWidthFifoUint32,
    EfiPciIoWidthFifoUint64,
    EfiPciIoWidthFillUint8,
    EfiPciIoWidthFillUint16,
    EfiPciIoWidthFillUint32,
    EfiPciIoWidthFillUint64,
    EfiPciIoWidthMaximum,
} efi_pci_io_protocol_width;

typedef enum {
    EfiPciIoOperationBusMasterRead,
    EfiPciIoOperationBusMasterWrite,
    EfiPciIoOperationBusMasterCommonBuffer,
    EfiPciIoOperationMaximum,
} efi_pci_io_protocol_operation;

typedef enum {
    EfiPciIoAttributeOperationGet,
    EfiPciIoAttributeOperationSet,
    EfiPciIoAttributeOperationEnable,
    EfiPciIoAttributeOperationDisable,
    EfiPciIoAttributeOperationSupported,
    EfiPciIoAttributeOperationMaximum,
} efi_pci_io_protocol_attribute_operation;

struct efi_pci_io_protocol;

// Mem/Io space access: BAR-relative, 64-bit offset.
typedef struct {
    efi_status (*Read) (struct efi_pci_io_protocol* self,
                        efi_pci_io_protocol_width width, uint8_t barIndex,
                        uint64_t offset, size_t count, void* buffer) EFIAPI;
    efi_status (*Write) (struct efi_pci_io_protocol* self,
                         efi_pci_io_protocol_width width, uint8_t barIndex,
                         uint64_t offset, size_t count, void* buffer) EFIAPI;
} efi_pci_io_access;

// PCI config space access: no BAR, 32-bit offset.
typedef struct {
    efi_status (*Read) (struct efi_pci_io_protocol* self,
                        efi_pci_io_protocol_width width, uint32_t offset,
                        size_t count, void* buffer) EFIAPI;
    efi_status (*Write) (struct efi_pci_io_protocol* self,
                         efi_pci_io_protocol_width width, uint32_t offset,
                         size_t count, void* buffer) EFIAPI;
} efi_pci_io_config_access;

typedef struct efi_pci_io_protocol {
    efi_status (*PollMem) (struct efi_pci_io_protocol* self,
                           efi_pci_io_protocol_width width, uint8_t barIndex,
                           uint64_t offset, uint64_t mask, uint64_t value,
                           uint64_t delay, uint64_t* result) EFIAPI;

    efi_status (*PollIo) (struct efi_pci_io_protocol* self,
                          efi_pci_io_protocol_width width, uint8_t barIndex,
                          uint64_t offset, uint64_t mask, uint64_t value,
                          uint64_t delay, uint64_t* result) EFIAPI;

    efi_pci_io_access Mem;
    efi_pci_io_access Io;
    efi_pci_io_config_access Pci;

    efi_status (*CopyMem) (struct efi_pci_io_protocol* self,
                           efi_pci_io_protocol_width width,
                           uint8_t destBarIndex, uint64_t destOffset,
                           uint8_t srcBarIndex, uint64_t srcOffset,
                           size_t count) EFIAPI;

    efi_status (*Map) (struct efi_pci_io_protocol* self,
                       efi_pci_io_protocol_operation operation,
                       void* hostAddress, size_t* numberOfBytes,
                       efi_physical_addr* deviceAddress, void** mapping) EFIAPI;

    efi_status (*Unmap) (struct efi_pci_io_protocol* self,
                         void* mapping) EFIAPI;

    efi_status (*AllocateBuffer) (struct efi_pci_io_protocol* self,
                                  efi_allocate_type type,
                                  efi_memory_type memoryType, size_t pages,
                                  void** hostAddress, uint64_t attributes) EFIAPI;

    efi_status (*FreeBuffer) (struct efi_pci_io_protocol* self, size_t pages,
                              void* hostAddress) EFIAPI;

    efi_status (*Flush) (struct efi_pci_io_protocol* self) EFIAPI;

    efi_status (*GetLocation) (struct efi_pci_io_protocol* self,
                               size_t* segmentNumber, size_t* busNumber,
                               size_t* deviceNumber, size_t* functionNumber) EFIAPI;

    efi_status (*Attributes) (struct efi_pci_io_protocol* self,
                              efi_pci_io_protocol_attribute_operation operation,
                              uint64_t attributes, uint64_t* result) EFIAPI;

    efi_status (*GetBarAttributes) (struct efi_pci_io_protocol* self,
                                    uint8_t barIndex, uint64_t* supports,
                                    void** resources) EFIAPI;

    efi_status (*SetBarAttributes) (struct efi_pci_io_protocol* self,
                                    uint64_t attributes, uint8_t barIndex,
                                    uint64_t* offset, uint64_t* length) EFIAPI;

    uint64_t RomSize;
    void* RomImage;
} efi_pci_io_protocol;
