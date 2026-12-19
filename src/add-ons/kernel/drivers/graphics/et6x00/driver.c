/*****************************************************************************\
 * Tseng Labs ET6000, ET6100 and ET6300 graphics driver for BeOS 5.
 * Copyright (c) 2003-2004, Evgeniy Vladimirovich Bobkov.
\*****************************************************************************/

/* standard kernel driver stuff */
#include <KernelExport.h>
#include <PCI.h>
#include <OS.h>
#include <malloc.h>
#include <driver_settings.h>

/* this is for the standardized portion of the driver API */
/* currently only one operation is defined: B_GET_ACCELERANT_SIGNATURE */
#include <graphic_driver.h>

/* this is for sprintf() */
#include <stdio.h>

/* this is for string compares */
#include <string.h>

#include <boot_item.h>
#include <frame_buffer_console.h>
#include <boot_primary_ownership.h>
#include <edid_override.h>
#include <vga_rom_post.h>
#ifdef __HAIKU__
#include <drivers/bios.h>
#endif

/* The private interface between the accelerant and the kernel driver. */
#include "DriverInterface.h"

#include "setmode.h"
#include "acl.h"
#include "bits.h"

#ifdef IS_PIRATI_BUILD
#include <draw_logo.h>
#endif

#define VESA_EDID_BOOT_INFO "vesa_edid/v1"

/*****************************************************************************/
#if DEBUG > 0
#define ddprintf(a)     dprintf a
#else
#define ddprintf(a)
#endif

#define MAX_DEVICES     8

/* Tell the kernel what revision of the driver API we support */
int32   api_version = 2;

/*****************************************************************************/
/* This structure is private to the kernel driver */
typedef struct {
    uint32 isOpen; /* a count of how many times the devices has been opened */
    area_id sharedArea; /* the area shared between the driver and all of the accelerants */
    ET6000SharedInfo *si; /* a pointer to the shared area, for convenience */
#if DEBUG > 0
    uint32 interrupt_count; /* if we're debugging, a count of how many times
                       the interrupt handler has been called for this device */
#endif
    pci_info pcii; /* a convenience copy of the pci info for this device */
    char name[B_OS_NAME_LENGTH]; /* where we keep the name of the device for publishing and comparing */
} ET6000DeviceInfo;
/*****************************************************************************/
typedef struct {
#if DEBUG > 0
    uint32 total_interrupts; /* total number of interrupts seen by our handler */
#endif
    uint32 count; /* number of devices actually found */
    benaphore kernel; /* for serializing opens/closes */
    char *deviceNames[MAX_DEVICES+1]; /* device name pointer storage */
    ET6000DeviceInfo di[MAX_DEVICES]; /* device specific stuff */
} DeviceData;
/*****************************************************************************/
static DeviceData *pd;
/*****************************************************************************/
/* prototypes for our private functions */
static status_t et6000OpenHook(const char* name, uint32 flags, void** cookie);
static status_t et6000CloseHook(void* dev);
static status_t et6000FreeHook(void* dev);
static status_t et6000ReadHook(void* dev, off_t pos, void* buf, size_t* len);
static status_t et6000WriteHook(void* dev, off_t pos, const void* buf, size_t* len);
static status_t et6000ControlHook(void* dev, uint32 msg, void *buf, size_t len);
static status_t et6000MapDevice(ET6000DeviceInfo *di);
static void et6000UnmapDevice(ET6000DeviceInfo *di);
static void et6000ProbeDevices(void);
static int32 et6000Interrupt(void *data);

#if DEBUG > 0
static int et6000dump(int argc, char **argv);
#endif
/*****************************************************************************/
static pci_module_info *pci_bus;

#define get_pci(o, s) (*pci_bus->read_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s))

#define set_pci(o, s, v) (*pci_bus->write_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s), (v))
/*****************************************************************************/
static device_hooks et6000DeviceHooks = {
    et6000OpenHook,
    et6000CloseHook,
    et6000FreeHook,
    et6000ControlHook,
    et6000ReadHook,
    et6000WriteHook,
    NULL,
    NULL,
    NULL,
    NULL
};
/*****************************************************************************/
#define TSENG_VENDOR_ID 0x100C /* Tseng Labs Inc */

static uint16 et6000DeviceList[] = {
    0x3208, /* ET6000/ET6100 */
    0x4702, /* ET6300 */
    0
};

static struct {
    uint16  vendor;
    uint16  *devices;
} supportedDevices[] = {
    {TSENG_VENDOR_ID, et6000DeviceList},
    {0x0000, NULL}
};
/*****************************************************************************/
static ET6000Settings currentSettings = {
    true, /* hardcursor: use the on-chip hardware cursor by default */
    false /* tryVgaRomPost: opt-in per card, see et6x00.settings */
};

static void loadSettings(void) {
    void *handle = load_driver_settings("et6x00.settings");
    if (handle != NULL) {
        currentSettings.hardcursor = get_driver_boolean_parameter(handle,
            "hardcursor", currentSettings.hardcursor, currentSettings.hardcursor);
        currentSettings.tryVgaRomPost = get_driver_boolean_parameter(handle,
            "tryVgaRomPost", currentSettings.tryVgaRomPost,
            currentSettings.tryVgaRomPost);
        unload_driver_settings(handle);
    }
}
/*****************************************************************************/
/*
 * Returns B_OK if one is found, otherwise returns
 * B_ERROR so the driver will be unloaded.
 */
status_t init_hardware(void) {
long pciIndex = 0;
pci_info pcii;
bool foundOne = FALSE;

    /* choke if we can't find the PCI bus */
    if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK)
        return B_ERROR;

    /* while there are more pci devices */
    while ((*pci_bus->get_nth_pci_info)(pciIndex, &pcii) == B_NO_ERROR) {
        int vendor = 0;

        ddprintf(("ET6000 init_hardware(): checking pci index %ld, device 0x%04x/0x%04x\n", pciIndex, pcii.vendor_id, pcii.device_id));
        /* if we match a supported vendor */
        while (supportedDevices[vendor].vendor) {
            if (supportedDevices[vendor].vendor == pcii.vendor_id) {
                uint16 *devices = supportedDevices[vendor].devices;
                /* while there are more supported devices */
                while (*devices) {
                    /* if we match a supported device */
                    if (*devices == pcii.device_id) {
                        ddprintf(("ET6000: we support this device\n"));
                        foundOne = TRUE;
                        goto done;
                    }
                    /* next supported device */
                    devices++;
                }
            }
            vendor++;
        }
        /* next pci_info struct, please */
        pciIndex++;
    }
    ddprintf(("ET6000: init_hardware - no supported devices\n"));

done:
    /* put away the module manager */
    put_module(B_PCI_MODULE_NAME);
    return (foundOne ? B_OK : B_ERROR);
}
/*****************************************************************************/
static void et6000ProbeDevices(void) {
uint32 pciIndex = 0;
uint32 count = 0;
ET6000DeviceInfo *di = pd->di;

    /* while there are more pci devices */
    while ((count < MAX_DEVICES) &&
        ((*pci_bus->get_nth_pci_info)(pciIndex, &(di->pcii)) == B_NO_ERROR))
    {
        int vendor = 0;

        ddprintf(("ET6000: checking pci index %ld, device 0x%04x/0x%04x\n", pciIndex, di->pcii.vendor_id, di->pcii.device_id));
        /* if we match a supported vendor */
        while (supportedDevices[vendor].vendor) {
            if (supportedDevices[vendor].vendor == di->pcii.vendor_id) {
                uint16 *devices = supportedDevices[vendor].devices;
                /* while there are more supported devices */
                while (*devices) {
                    /* if we match a supported device */
                    if (*devices == di->pcii.device_id) {
                        /* publish the device name */
                        sprintf(di->name, "graphics/%04X_%04X_%02X%02X%02X",
                                di->pcii.vendor_id, di->pcii.device_id,
                                di->pcii.bus, di->pcii.device, di->pcii.function);
                        ddprintf(("ET6000: making /dev/%s\n", di->name));
                        /* remember the name */
                        pd->deviceNames[count] = di->name;
                        /* mark the driver as available for R/W open */
                        di->isOpen = 0;
                        /* mark areas as not yet created */
                        di->sharedArea = -1;
                        /* mark pointer to shared data as invalid */
                        di->si = NULL;
                        /* inc pointer to device info */
                        di++;
                        /* inc count */
                        count++;
                        /* break out of these while loops */
                        goto next_device;
                    }
                    /* next supported device */
                    devices++;
                }
            }
            vendor++;
        }
next_device:
        /* next pci_info struct, please */
        pciIndex++;
    }
    /* propagate count */
    pd->count = count;
    /* terminate list of device names with a null pointer */
    pd->deviceNames[pd->count] = NULL;
    ddprintf(("SKD et6000ProbeDevices: %ld supported devices\n", pd->count));
}
/*****************************************************************************/
status_t init_driver(void) {
    /* get a handle for the pci bus */
    if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK)
        return B_ERROR;

    loadSettings();

    /* driver private data */
    pd = (DeviceData *)calloc(1, sizeof(DeviceData));
    if (!pd) {
        put_module(B_PCI_MODULE_NAME);
        return B_ERROR;
    }
    /* initialize the benaphore */
    INIT_BEN(pd->kernel);

    /* find all of our supported devices */
    et6000ProbeDevices();

#if DEBUG > 0
    add_debugger_command("et6000dump", et6000dump, "dump ET6000 kernel driver persistant data");
#endif

    return B_OK;
}
/*****************************************************************************/
const char **publish_devices(void) {
    /* return the list of supported devices */
    return (const char **)pd->deviceNames;
}
/*****************************************************************************/
device_hooks *find_device(const char *name) {
int index = 0;
    while (pd->deviceNames[index]) {
        if (strcmp(name, pd->deviceNames[index]) == 0)
            return &et6000DeviceHooks;
        index++;
    }
    return NULL;
}
/*****************************************************************************/
void uninit_driver(void) {

#if DEBUG > 0
    remove_debugger_command("et6000dump", et6000dump);
#endif

    /* free the driver data */
    DELETE_BEN(pd->kernel);
    free(pd);
    pd = NULL;

    /* put the pci module away */
    put_module(B_PCI_MODULE_NAME);
}
/*****************************************************************************/
static int32 et6000Interrupt(void *data) {
int32 handled = B_UNHANDLED_INTERRUPT;
ET6000DeviceInfo *di = (ET6000DeviceInfo *)data;
ET6000SharedInfo *si = di->si;
int32 *flags = &(si->flags);

#if DEBUG > 0
    pd->total_interrupts++;
#endif

    /* is someone already handling an interrupt for this device? */
    if (atomic_or(flags, ET6000_HANDLER_INSTALLED) & ET6000_HANDLER_INSTALLED) {
#if DEBUG > 0
        kprintf("ET6000: Already in handler!\n");
#endif
        goto exit0;
    }

    switch (et6000aclInterruptCause(si->mmRegs)) {
    case ET6000_ACL_INT_CAUSE_NONE:
        handled = B_UNHANDLED_INTERRUPT;
        break;
    case ET6000_ACL_INT_CAUSE_READ:
        et6000aclReadInterruptClear(si->mmRegs);
        handled = B_HANDLED_INTERRUPT;
        break;
    case ET6000_ACL_INT_CAUSE_WRITE:
        et6000aclWriteInterruptClear(si->mmRegs);
        handled = B_HANDLED_INTERRUPT;
        break;
    case ET6000_ACL_INT_CAUSE_BOTH: /* Can it be at all? */
        et6000aclReadInterruptClear(si->mmRegs);
        et6000aclWriteInterruptClear(si->mmRegs);
        handled = B_HANDLED_INTERRUPT;
        break;
    }

#if DEBUG > 0
    /* increment the counter for this device */
    if (handled == B_HANDLED_INTERRUPT)
        di->interrupt_count++;
#endif

    /* note that we're not in the handler any more */
    atomic_and(flags, ~ET6000_HANDLER_INSTALLED);

exit0:
    return handled;
}
/*****************************************************************************/
static uint32 et6000GetOnboardMemorySize(uint16 pciConfigSpace,
                                  volatile void *memory)
{
uint32 memSize = 0;

    ioSet8(0x3d8, 0x00, 0xa0); /* Set the KEY for color modes */
    ioSet8(0x3b8, 0x00, 0xa0); /* Set the KEY for monochrome modes */

    switch (ioGet8(0x3C2) & 0x03) {
    case 0x00: /* onboard memory is of DRAM type */
        memSize = 1024*1024 * ((ioGet8(pciConfigSpace + 0x45) & 0x03) + 1);
        break;
    case 0x03: /* onboard memory is of MDRAM type */
        memSize = /* number*8 of 32kb banks per channel */
            ((ioGet8(pciConfigSpace + 0x47) & 0x07) + 1) * 8 * 32*1024;
        if (ioGet8(pciConfigSpace + 0x45) & 0x04) /* If 2 channels */
            memSize *= 2;
        break;
    default:  /* onboard memory is of unknown type */
        memSize = 4196*1024; /* Let it be of maximum possible size */
    }

    /*
     * This algorithm would fail to recongize 2.25Mb of onboard
     * memory - it would detect 2.5Mb instead. It needs to be fixed.
     */
    if (memSize == 2621440) { /* If 2.5Mb detected */
        uint8 pci40 = ioGet8(pciConfigSpace+0x40);
        et6000EnableLinearMemoryMapping(pciConfigSpace);

        /* Check whether the memory beyond 2.25Mb really exists */
        *(volatile uint32 *)((volatile uint8 *)memory + 2359296) = 0xaa55aa55;
        if (*(volatile uint32 *)((volatile uint8 *)memory + 2359296) != 0xaa55aa55)
            memSize = 2359296; /* It's 2.25Mb */

        ioSet8(pciConfigSpace+0x40, 0x00, pci40); /* Restore */
    }

    return memSize;
}
/*****************************************************************************/
/*
 * Multi-GPU: et6000GetOnboardMemorySize() above reads the shared, legacy
 * VGA Miscellaneous Output Register (0x3C2) to pick the memory-type branch
 * -- a card that isn't the boot-primary doesn't own that port at all once
 * vga_rom_post's own temporary routing (see the get_edid() call in
 * et6000MapDevice()) has already come and gone, so calling this function
 * normally reads whatever the real primary's register shows (or a floating
 * bus), not this card's own. Wrapped in vga_rom_post's run_while_routed()
 * instead for a secondary card, so the *entire*, unmodified detection
 * sequence -- including its own private-I/O-BAR reads and the raw
 * framebuffer probe, neither of which needs this, but both of which are
 * harmless to run inside the window too -- executes while this card
 * legitimately owns those shared ports. Confirmed real-hardware symptom
 * this fixes: a card reporting 256KB (the minimum possible MDRAM-branch
 * result once its own private bank-count registers are read as their
 * post-reset default of 0, something only a real POST -- which this
 * window's get_edid() call triggers first -- would otherwise configure)
 * instead of the card's real, larger size.
 */
struct et6000_memsize_cookie {
    uint16 pciConfigSpace;
    volatile void* memory;
    uint32 memSize;
};

static void
et6000_memsize_callback(void* cookie)
{
    struct et6000_memsize_cookie* c = (struct et6000_memsize_cookie*)cookie;
    c->memSize = et6000GetOnboardMemorySize(c->pciConfigSpace, c->memory);
}
/*****************************************************************************/
#ifdef __HAIKU__
/*
 * GetEdidFromBIOS() - Get the EDID info from the video BIOS, and return
 * B_OK if successful. Generic VBE/VESA DDC-via-BIOS service (int 10h,
 * function 4f15h) -- nothing ET6000-specific in here, same approach as
 * matrox's/s3's GetEdidFromBIOS(). This is the terminal EDID fallback
 * tier for this driver: grepping xf86-video-tseng (the only available
 * open-source reference for this hardware) turned up no chip-level
 * DDC/I2C register code at all, so there is no known register map to
 * bit-bang DDC directly on this card.
 */
static status_t
et6000GetEdidFromBIOS(edid1_raw *edidRaw)
{
#define ADDRESS_SEGMENT(address) ((addr_t)(address) >> 4)
#define ADDRESS_OFFSET(address) ((addr_t)(address) & 0xf)

    struct bios_module_info *biosModule;
    bios_state *state;
    struct bios_regs regs = {};
    status_t status;

    status = get_module(B_BIOS_MODULE_NAME, (module_info **)&biosModule);
    if (status != B_OK)
        return status;

    status = biosModule->prepare(&state);
    if (status != B_OK) {
        put_module(B_BIOS_MODULE_NAME);
        return status;
    }

    regs.eax = 0x4f15;
    regs.ebx = 0; /* 0 = report DDC service */
    regs.ecx = 0;
    regs.es = 0;
    regs.edi = 0;

    status = biosModule->interrupt(state, 0x10, &regs);
    if (status == B_OK) {
        if (regs.eax != 0x4f)
            status = B_NOT_SUPPORTED;
        if ((regs.ebx & 3) == 0)
            status = B_NOT_SUPPORTED;
    }

    if (status == B_OK) {
        edid1_raw *edid = (edid1_raw *)biosModule->allocate_mem(state, sizeof(edid1_raw));
        if (edid == NULL) {
            status = B_NO_MEMORY;
            goto out;
        }

        regs.eax = 0x4f15;
        regs.ebx = 1; /* 1 = read EDID */
        regs.ecx = 0;
        regs.edx = 0;
        regs.es  = ADDRESS_SEGMENT(edid);
        regs.edi = ADDRESS_OFFSET(edid);

        status = biosModule->interrupt(state, 0x10, &regs);
        if (status == B_OK) {
            if (regs.eax != 0x4f) {
                status = B_NOT_SUPPORTED;
            } else {
                uint8 sum = 0;
                uint8 allOr = 0;
                uint8 *dest = (uint8 *)edidRaw;
                uint8 *src = (uint8 *)edid;
                uint32 j;

                for (j = 0; j < sizeof(*edidRaw); j++) {
                    sum += *src;
                    allOr |= *src;
                    *dest++ = *src++;
                }

                if (allOr == 0 || sum != 0)
                    status = B_ERROR;
            }
        }
    }

out:
    biosModule->finish(state);
    put_module(B_BIOS_MODULE_NAME);

    return status;

#undef ADDRESS_SEGMENT
#undef ADDRESS_OFFSET
}
#endif /* __HAIKU__ */
/*****************************************************************************/
/*
 * Hardware cursor register pokes. Register map translated from
 * xf86-video-tseng's tseng_cursor.c (TsengShowCursor, TsengHideCursor,
 * TsengSetCursorPosition, TsengSetCursorColors, TsengLoadCursorImage --
 * ET6000 branch only):
 *   Copyright 2000 Rainer Keller, <Rainer.Keller@studmail.uni-stuttgart.de>
 *   Copyright 1990,91 Thomas Roell, Dinkelscherben, Germany.
 * See /boot/home/Progjets/xf86-video-tseng/COPYING for the full license.
 * These are plain I/O-space pokes, same base ("pciConfigSpace") this
 * driver already uses for the onboard-memory-size probe above.
 */
static void et6000CursorSetEnable(uint16 pciConfigSpace, bool enable) {
    if (enable)
        ioSet8(pciConfigSpace + 0x46, 0xfe, 0x01);
    else
        ioSet8(pciConfigSpace + 0x46, 0xfe, 0x00);
}
/*****************************************************************************/
static void et6000CursorSetPosition(uint16 pciConfigSpace, int16 x, int16 y) {
int16 xorigin = 0, yorigin = 0;

    /* If the cursor is partly off the top/left edge, the origin regs
     * absorb the negative part and the position regs get clamped to 0 --
     * same as TsengSetCursorPosition(). */
    if (x < 0) { xorigin = (int16)-x; x = 0; }
    if (y < 0) { yorigin = (int16)-y; y = 0; }

    ioSet8(pciConfigSpace + 0x82, 0x00, (uint8)xorigin);
    ioSet8(pciConfigSpace + 0x83, 0x00, (uint8)yorigin);
    ioSet8(pciConfigSpace + 0x84, 0x00, (uint8)(x & 0xff));
    ioSet8(pciConfigSpace + 0x85, 0x00, (uint8)((x >> 8) & 0x0f));
    ioSet8(pciConfigSpace + 0x86, 0x00, (uint8)(y & 0xff));
    ioSet8(pciConfigSpace + 0x87, 0x00, (uint8)((y >> 8) & 0x0f));
}
/*****************************************************************************/
static void et6000CursorSetColors(uint16 pciConfigSpace, uint8 fg, uint8 bg) {
    ioSet8(pciConfigSpace + 0x67, 0x00, 0x09); /* select "colour data" target */
    ioSet8(pciConfigSpace + 0x69, 0x00, bg);
    ioSet8(pciConfigSpace + 0x69, 0x00, fg);
}
/*****************************************************************************/
static void et6000CursorSetAddress(uint32 offset) {
uint8 tmp;
uint32 addr = offset / 4; /* bits 7:0 of (offset/4) are hardwired 0 on ET6000 */

    ioSet8(0x3d4, 0xc0, 0x0e);
    tmp = ioGet8(0x3d5) & 0xf0; /* preserve the upper nibble */
    ioSet8(0x3d5, 0x00, tmp | ((addr >> 16) & 0x0f));

    ioSet8(0x3d4, 0xc0, 0x0f);
    ioSet8(0x3d5, 0x00, (addr >> 8) & 0xff);
}
/*****************************************************************************/
static status_t et6000MapDevice(ET6000DeviceInfo *di) {
char buffer[B_OS_NAME_LENGTH];
ET6000SharedInfo *si = di->si;
uint32  tmpUlong;
pci_info *pcii = &(di->pcii);

    /* Enable memory space access and I/O space access */
    tmpUlong = get_pci(PCI_command, 4);
    tmpUlong |= 0x00000003;
    set_pci(PCI_command, 4, tmpUlong);

    /* Enable ROM decoding */
    tmpUlong = get_pci(PCI_rom_base, 4);
    tmpUlong |= 0x00000001;
    set_pci(PCI_rom_base, 4, tmpUlong);

    /* PCI header base address in I/O space */
    si->pciConfigSpace = (uint16)di->pcii.u.h0.base_registers[1];

    sprintf(buffer, "%04X_%04X_%02X%02X%02X videomemory",
        di->pcii.vendor_id, di->pcii.device_id,
        di->pcii.bus, di->pcii.device, di->pcii.function);

    /* Multi-GPU: a BAR can report a non-zero size (how big it would be)
     * while base_registers[] (where it's actually mapped) is still 0,
     * because this card was never assigned a real physical address --
     * seen in practice for a non-boot-primary card on some chipsets.
     * Mapping that "address" maps physical address 0, which can hang the
     * system outright. Same guard already applied to matrox's
     * map_device()/copy_rom() for the identical bug class. */
    if (di->pcii.u.h0.base_registers[0] == 0
            || di->pcii.u.h0.base_register_sizes[0] == 0) {
        ddprintf(("ET6000: et6000MapDevice: device %04X_%04X_%02X%02X%02X "
            "has no framebuffer BAR assigned (base=0x%08lx size=0x%08lx) "
            "-- not mapping\n",
            di->pcii.vendor_id, di->pcii.device_id,
            di->pcii.bus, di->pcii.device, di->pcii.function,
            (uint32)di->pcii.u.h0.base_registers[0],
            (uint32)di->pcii.u.h0.base_register_sizes[0]));
        return B_ERROR;
    }

    /* original comment:
     * We map the whole graphics card memory area (which consist of RAM memory
     * and memory mapped registers) at once. Memory mapped registers must not
	 * be cacheble, so the whole area is mapped with B_UNCACHED_MEMORY.
     * We certainly could map separately the RAM memory with write combining
	 * and the memory mapped registers with B_UNCACHED_MEMORY.
     *
     * PDF:
     * but if I map with B_UNCACHED_MEMORY I get memory overlapping, thus I
     * remove it. In this way the driver seems to work correctly and boots
     * without panics
     */
    si->memoryArea = map_physical_memory(buffer,
        (phys_addr_t)di->pcii.u.h0.base_registers[0],
        (size_t)di->pcii.u.h0.base_register_sizes[0],
        B_ANY_KERNEL_ADDRESS,
        B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA,
        &(si->memory));

    if (si->memoryArea < 0)
        return si->memoryArea;

    si->framebuffer = si->memory;
    si->mmRegs = (void *)((uint8 *)si->memory + 0x003fff00);
    si->emRegs = (void *)((uint8 *)si->memory + 0x003fe000);

    /* remember the physical addresses */
    si->physMemory = si->physFramebuffer =
        (void *)(addr_t)di->pcii.u.h0.base_registers_pci[0];

    /* Wake this card via an emulated VBIOS POST (vga_rom_post, disabled
     * by default -- see vga_rom_post.settings) when it is NOT the boot
     * primary, before probing its onboard memory size: a secondary GPU
     * is never really POSTed by firmware, which leaves its own
     * private extended registers (read by et6000GetOnboardMemorySize()
     * below) at their post-reset default rather than what a real POST
     * would have configured from the board's actual strapping. Run for
     * the entry point's hardware side effects regardless of whether it
     * also manages to report a usable EDID -- this driver's existing
     * EDID fallback chain (settings override -> boot loader EDID if
     * primary -> GetEdidFromBIOS()) already covers EDID on its own and
     * doesn't need this module's help, EDID here is purely a bonus.
     * Gated on si->settings.tryVgaRomPost (et6x00.settings, default
     * false) on top of the boot-primary check: not every machine needs
     * this, so it's an opt-in per card, same reasoning as sm750/s3. */
    if (!boot_framebuffer_belongs_to_this_device(&di->pcii)
            && si->settings.tryVgaRomPost) {
        vga_rom_post_module_info* vgaRomPost;
        status_t vgaRomPostStatus = get_module(B_VGA_ROM_POST_MODULE_NAME,
            (module_info**)&vgaRomPost);
        if (vgaRomPostStatus != B_OK) {
            dprintf("ET6000: vga_rom_post module not available "
                "(status=0x%x), skipping emulated VBIOS POST\n",
                (uint32)vgaRomPostStatus);
            si->memSize = et6000GetOnboardMemorySize(si->pciConfigSpace,
                si->memory);
        } else {
            edid1_raw emulatedEdid;
            status_t edidStatus = vgaRomPost->get_edid(di->pcii.bus,
                di->pcii.device, di->pcii.function, &emulatedEdid);
            dprintf("ET6000: vga_rom_post entry point ran (EDID query "
                "status=0x%x)\n", (uint32)edidStatus);

            struct et6000_memsize_cookie cookie;
            cookie.pciConfigSpace = si->pciConfigSpace;
            cookie.memory = si->memory;
            cookie.memSize = 0;
            status_t routedStatus = vgaRomPost->run_while_routed(di->pcii.bus,
                di->pcii.device, di->pcii.function,
                et6000_memsize_callback, &cookie);
            if (routedStatus == B_OK) {
                si->memSize = cookie.memSize;
            } else {
                dprintf("ET6000: run_while_routed failed (0x%x), "
                    "falling back to an unrouted memory-size probe\n",
                    (uint32)routedStatus);
                si->memSize = et6000GetOnboardMemorySize(si->pciConfigSpace,
                    si->memory);
            }

            put_module(B_VGA_ROM_POST_MODULE_NAME);
        }
    } else {
        si->memSize = et6000GetOnboardMemorySize(si->pciConfigSpace, si->memory);
    }

    /* in any case, return the result */
    return B_OK;
}
/*****************************************************************************/
static void et6000UnmapDevice(ET6000DeviceInfo *di) {
ET6000SharedInfo *si = di->si;

    ddprintf(("et6000UnmapDevice(%08lx) begins...\n", (uint32)di));
    ddprintf((" memoryArea: %ld\n", si->memoryArea));

    if (si->memoryArea >= 0)
        delete_area(si->memoryArea);
    si->memoryArea = -1;
    si->framebuffer = NULL;
    si->physFramebuffer = NULL;
    si->memory = NULL;
    si->physMemory = NULL;

    ddprintf(("et6000UnmapDevice() ends.\n"));
}
/*****************************************************************************/
static status_t et6000OpenHook(const char* name, uint32 flags, void** cookie) {
int32 index = 0;
ET6000DeviceInfo *di;
ET6000SharedInfo *si;
status_t        result = B_OK;
char shared_name[B_OS_NAME_LENGTH];
/* Shared by the EDID cascade below and the boot logo further down --
 * EDID is a real always-on feature, so this fetch must not be gated by
 * IS_PIRATI_BUILD even though only the logo code used to need it. */
struct frame_buffer_boot_info *bi = (struct frame_buffer_boot_info *)get_boot_item(
    FRAME_BUFFER_BOOT_INFO, NULL);

    ddprintf(("SKD et6000OpenHook(%s, %ld, 0x%08lx)\n", name, flags, (uint32)cookie));

    /* find the device name in the list of devices */
    /* we're never passed a name we didn't publish */
    while(pd->deviceNames[index] &&
         (strcmp(name, pd->deviceNames[index]) != 0))
    {
        index++;
    }

    /* for convienience */
    di = &(pd->di[index]);

    /* make sure no one else has write access to the common data */
    AQUIRE_BEN(pd->kernel);

    /* if it's already open for writing */
    if (di->isOpen) {
        /* mark it open another time */
        goto mark_as_open;
    }
    /* create the shared area */
    sprintf(shared_name, "%04X_%04X_%02X%02X%02X shared",
        di->pcii.vendor_id, di->pcii.device_id,
        di->pcii.bus, di->pcii.device, di->pcii.function);
    /* create this area with NO user-space read or write permissions, to prevent accidental dammage */
    di->sharedArea = create_area(shared_name, (void **)&(di->si), B_ANY_KERNEL_ADDRESS, ((sizeof(ET6000SharedInfo) + (B_PAGE_SIZE - 1)) & ~(B_PAGE_SIZE - 1)), B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA);
    if (di->sharedArea < 0) {
        /* return the error */
        result = di->sharedArea;
        goto done;
    }

    /* save a few dereferences */
    si = di->si;

    /* save the vendor and device IDs */
    si->vendor_id = di->pcii.vendor_id;
    si->device_id = di->pcii.device_id;
    si->revision = di->pcii.revision;

    /* propagate settings loaded by init_driver() */
    si->settings = currentSettings;

    /* EDID: settings override -> boot loader's own EDID (if this card is
     * boot-primary) -> video BIOS replay. Identification only -- see
     * ET6000SharedInfo's edid_info comment in DriverInterface.h. */
    si->bypass_edid = load_edid_override("et6x00.settings", &si->edid_info) == B_OK;
    si->has_edid = si->bypass_edid;

    if (!si->bypass_edid && bi != NULL
            && boot_framebuffer_belongs_to_this_device(&di->pcii)) {
        edid1_info *bootEdid = (edid1_info *)get_boot_item(VESA_EDID_BOOT_INFO, NULL);
        if (bootEdid != NULL) {
            si->edid_info = *bootEdid;
            si->bypass_edid = true;
            si->has_edid = true;
        }
    }

    si->pixelClockMax16 = 135000;
    si->pixelClockMax24 = 135000;
    if (si->vendor_id == 0x100C) { /* Tseng Labs, Inc. */
        switch (si->device_id) {
        case 0x3208:/* ET6000/ET6100 */
            if (si->revision < 0x70) { /* ET6000 */
                si->pixelClockMax16 = 135000;
                si->pixelClockMax24 = 135000;
            }
            else { /* ET6100 */
                si->pixelClockMax16 = 175000;
                si->pixelClockMax24 = 175000;
            }
            break;
        case 0x4702: /* ET6300 */
            si->pixelClockMax16 = 220000;
            si->pixelClockMax24 = 220000;
            break;
        }
    }

    /* map the device */
    result = et6000MapDevice(di);
    if (result < 0)
        goto free_shared;
    result = B_OK;

    /* Fixed VRAM slot for the hardware cursor frames, just below the
     * memory-mapped-register mirror -- see ET6000_CURSOR_* in
     * DriverInterface.h. Computed once here; et6000ProposeMode() already
     * clamps the usable framebuffer size below this same reservation. */
    si->cursorBaseOffset = 0x3fe000 - ET6000_CURSOR_RESERVED_BYTES;
    si->cursorFrameCount = 0;
    si->cursorActiveFrame = 0;

#ifdef IS_PIRATI_BUILD
    /* draw_logo() (headers/private/graphics/common/draw_logo.h) handles
     * the multi-GPU ownership check and the VRAM-capacity clamp itself. */
    draw_logo(&di->pcii, (uint8 *)si->framebuffer, si->memSize);
#endif

    /*
     * Clear any pending interrupts and disable interrupts. Driver
     * currently does not use interrupts and unlikely will in future.
     */
    et6000aclReadInterruptClear(si->mmRegs);
    et6000aclWriteInterruptClear(si->mmRegs);
    et6000aclMasterInterruptDisable(si->mmRegs);

    /* Install the interrupt handler */
    result = install_io_interrupt_handler(di->pcii.u.h0.interrupt_line,
                                       et6000Interrupt, (void *)di, 0);
    /* bail if we couldn't install the handler */
    if (result != B_OK)
        goto unmap;

mark_as_open:
    /* mark the device open */
    di->isOpen++;

    /* send the cookie to the opener */
    *cookie = di;

    goto done;

unmap:
    et6000UnmapDevice(di);

free_shared:
    /* clean up our shared area */
    delete_area(di->sharedArea);
    di->sharedArea = -1;
    di->si = NULL;

done:
    /* end of critical section */
    RELEASE_BEN(pd->kernel);

    /* all done, return the status */
    ddprintf(("et6000OpenHook returning 0x%08lx\n", result));

    return result;
}
/*****************************************************************************/
/*
 * et6000ReadHook - does nothing, gracefully
 */
static status_t et6000ReadHook(void* dev, off_t pos, void* buf, size_t* len)
{
    *len = 0;
    return B_NOT_ALLOWED;
}

/*****************************************************************************/
/*
 * et6000WriteHook - does nothing, gracefully
 */
static status_t et6000WriteHook(void* dev, off_t pos, const void* buf, size_t* len)
{
    *len = 0;
    return B_NOT_ALLOWED;
}
/*****************************************************************************/
/*
 * et6000CloseHook - does nothing, gracefully
 */
static status_t et6000CloseHook(void* dev)
{
    ddprintf(("SKD et6000CloseHook(%08lx)\n", (uint32)dev));
    /* we don't do anything on close: there might be dup'd fd */
    return B_NO_ERROR;
}
/*****************************************************************************/
/*
 * et6000FreeHook - close down the device
 */
static status_t et6000FreeHook(void* dev) {
ET6000DeviceInfo *di = (ET6000DeviceInfo *)dev;
ET6000SharedInfo *si = di->si;

    ddprintf(("SKD et6000FreeHook() begins...\n"));
    /* lock the driver */
    AQUIRE_BEN(pd->kernel);

    /* if opened multiple times, decrement the open count and exit */
    if (di->isOpen > 1)
        goto unlock_and_exit;

    /* Clear any pending interrupts and disable interrupts. */
    et6000aclReadInterruptClear(si->mmRegs);
    et6000aclWriteInterruptClear(si->mmRegs);
    et6000aclMasterInterruptDisable(si->mmRegs);

    /* Remove the interrupt handler */
    remove_io_interrupt_handler(di->pcii.u.h0.interrupt_line, et6000Interrupt, di);

    /* free framebuffer area */
    et6000UnmapDevice(di);

    /* clean up our shared area */
    delete_area(di->sharedArea);
    di->sharedArea = -1;
    di->si = NULL;

unlock_and_exit:
    /* mark the device available */
    di->isOpen--;
    /* unlock the driver */
    RELEASE_BEN(pd->kernel);
    ddprintf(("SKD et6000FreeHook() ends.\n"));
    /* all done */
    return B_OK;
}
/*****************************************************************************/
/*
 * et6000ControlHook - where the real work is done
 */
static status_t et6000ControlHook(void* dev, uint32 msg, void *buf, size_t len) {
ET6000DeviceInfo *di = (ET6000DeviceInfo *)dev;
status_t result = B_DEV_INVALID_IOCTL;

    switch (msg) {
        /* the only PUBLIC ioctl */
        case B_GET_ACCELERANT_SIGNATURE: {
            if (user_strlcpy((char *)buf, "et6x00.accelerant", len) < B_OK)
                return B_BAD_ADDRESS;
            result = B_OK;
        } break;

        /* PRIVATE ioctl from here on */
        case ET6000_GET_PRIVATE_DATA: {
            ET6000GetPrivateData gpd;
            if (user_memcpy(&gpd, buf, sizeof(ET6000GetPrivateData)) < B_OK)
                return B_BAD_ADDRESS;
            if (gpd.magic == ET6000_PRIVATE_DATA_MAGIC) {
                gpd.sharedInfoArea = di->sharedArea;
                result = user_memcpy(buf, &gpd, sizeof(ET6000GetPrivateData));
            }
        } break;

        case ET6000_GET_PCI: {
            ET6000GetSetPCI gsp;
            if (user_memcpy(&gsp, buf, sizeof(ET6000GetSetPCI)) < B_OK)
                return B_BAD_ADDRESS;
            if (gsp.magic == ET6000_PRIVATE_DATA_MAGIC) {
                pci_info *pcii = &(di->pcii);
                gsp.value = get_pci(gsp.offset, gsp.size);
                result = user_memcpy(buf, &gsp, sizeof(ET6000GetSetPCI));
            }
        } break;

        case ET6000_SET_PCI: {
            ET6000GetSetPCI gsp;
            if (user_memcpy(&gsp, buf, sizeof(ET6000GetSetPCI)) < B_OK)
                return B_BAD_ADDRESS;
            if (gsp.magic == ET6000_PRIVATE_DATA_MAGIC) {
                pci_info *pcii = &(di->pcii);
                set_pci(gsp.offset, gsp.size, gsp.value);
                result = B_OK;
            }
        } break;

        case ET6000_DEVICE_NAME: {   /* Needed for cloning */
            ET6000DeviceName dn;
            if (user_memcpy(&dn, buf, sizeof(ET6000DeviceName)) < B_OK)
                return B_BAD_ADDRESS;
            if (dn.magic == ET6000_PRIVATE_DATA_MAGIC) {
                if (user_strlcpy(dn.name, di->name, B_OS_NAME_LENGTH) < B_OK)
                    return B_BAD_ADDRESS;
                result = B_OK;
            }
        } break;

        case ET6000_PROPOSE_DISPLAY_MODE: {
            ET6000DisplayMode dm;
            if (user_memcpy(&dm, buf, sizeof(ET6000DisplayMode)) < B_OK)
                return B_BAD_ADDRESS;
            if (dm.magic == ET6000_PRIVATE_DATA_MAGIC) {
                result = et6000ProposeMode(&dm.mode, dm.memSize);
                if (result == B_OK)
                    result = user_memcpy(buf, &dm, sizeof(ET6000DisplayMode));
            }
        } break;

        case ET6000_SET_DISPLAY_MODE: {
            ET6000DisplayMode dm;
            if (user_memcpy(&dm, buf, sizeof(ET6000DisplayMode)) < B_OK)
                return B_BAD_ADDRESS;
            if (dm.magic == ET6000_PRIVATE_DATA_MAGIC) {
                result = et6000SetMode(&dm.mode, dm.pciConfigSpace);
            }
        } break;

#ifdef __HAIKU__
        case ET6000_GET_EDID: {
            ET6000GetEDID ged;
            if (user_memcpy(&ged, buf, sizeof(ET6000GetEDID)) < B_OK)
                return B_BAD_ADDRESS;
            if (ged.magic == ET6000_PRIVATE_DATA_MAGIC) {
                /* Multi-GPU: et6000GetEdidFromBIOS() issues a real int10h
                 * BIOS call through the kernel's BIOS module/emulator --
                 * only ever safe for the card the boot loader/firmware
                 * actually POSTed in real mode. Same gate already applied
                 * to matrox's identical GX00_GET_EDID fallback, after
                 * this exact class of call hung real hardware when
                 * attempted for a non-primary card. */
                if (!boot_framebuffer_belongs_to_this_device(&di->pcii)) {
                    result = B_NOT_SUPPORTED;
                    break;
                }

                edid1_raw rawEdid;
                status_t status = et6000GetEdidFromBIOS(&rawEdid);
                if (status == B_OK) {
                    ged.rawEdid = rawEdid;
                    if (user_memcpy(buf, &ged, sizeof(ET6000GetEDID)) < B_OK)
                        return B_BAD_ADDRESS;
                }
                result = status;
            }
        } break;
#endif

        /* Multi-GPU: whether this device owns the boot loader's
         * FRAME_BUFFER_BOOT_INFO (see boot_primary_ownership.h). Returns
         * a single bool, same wire shape as every other driver's own
         * *_IS_BOOT_PRIMARY ioctl. */
        case ET6000_IS_BOOT_PRIMARY: {
            bool isPrimary;
            if (len != sizeof(bool))
                return B_BAD_DATA;
            isPrimary = boot_framebuffer_belongs_to_this_device(&di->pcii);
            result = user_memcpy(buf, &isPrimary, sizeof(bool));
        } break;

        case ET6000_CURSOR_SET_ENABLE: {
            ET6000CursorEnable ce;
            if (user_memcpy(&ce, buf, sizeof(ET6000CursorEnable)) < B_OK)
                return B_BAD_ADDRESS;
            if (ce.magic == ET6000_PRIVATE_DATA_MAGIC) {
                et6000CursorSetEnable(di->si->pciConfigSpace, ce.enable);
                result = B_OK;
            }
        } break;

        case ET6000_CURSOR_SET_POSITION: {
            ET6000CursorPosition cp;
            if (user_memcpy(&cp, buf, sizeof(ET6000CursorPosition)) < B_OK)
                return B_BAD_ADDRESS;
            if (cp.magic == ET6000_PRIVATE_DATA_MAGIC) {
                et6000CursorSetPosition(di->si->pciConfigSpace, cp.x, cp.y);
                result = B_OK;
            }
        } break;

        case ET6000_CURSOR_SET_COLORS: {
            ET6000CursorColors cc;
            if (user_memcpy(&cc, buf, sizeof(ET6000CursorColors)) < B_OK)
                return B_BAD_ADDRESS;
            if (cc.magic == ET6000_PRIVATE_DATA_MAGIC) {
                et6000CursorSetColors(di->si->pciConfigSpace, cc.fg, cc.bg);
                result = B_OK;
            }
        } break;

        case ET6000_CURSOR_SET_ADDRESS: {
            ET6000CursorAddress ca;
            if (user_memcpy(&ca, buf, sizeof(ET6000CursorAddress)) < B_OK)
                return B_BAD_ADDRESS;
            if (ca.magic == ET6000_PRIVATE_DATA_MAGIC) {
                et6000CursorSetAddress(ca.offset);
                result = B_OK;
            }
        } break;
    }
    return result;
}
/*****************************************************************************/
#if DEBUG > 0
static int et6000dump(int argc, char **argv) {
int i;

    kprintf("ET6000 Kernel Driver Persistant Data\n\nThere are %ld card(s)\n", pd->count);
    kprintf("Driver wide benahpore: %ld/%ld\n", pd->kernel.ben, pd->kernel.sem);

    kprintf("Total seen interrupts: %ld\n", pd->total_interrupts);
    for (i = 0; i < pd->count; i++) {
        ET6000DeviceInfo *di = &(pd->di[i]);
        uint16 device_id = di->pcii.device_id;
        ET6000SharedInfo *si = di->si;
        kprintf("  device_id: 0x%04x\n", device_id);
        kprintf("  interrupt count: %ld\n", di->interrupt_count);
        if (si) {
            kprintf("  flags:");
        }
        kprintf("\n");
    }
    return 1; /* the magic number for success */
}
#endif
/*****************************************************************************/
