/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PCI_VIDEO_H
#define PCI_VIDEO_H


// Enumerate PCI display-class (03h) devices visible to EFI boot services
// and log their PCI location. Never fails platform_init_video() -- this
// is additive diagnostic groundwork for later work (ConnectController,
// EDID collection, kernel_args plumbing).
extern "C" void efi_enumerate_display_devices(void);


#endif	// PCI_VIDEO_H
