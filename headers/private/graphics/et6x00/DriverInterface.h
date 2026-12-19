/*****************************************************************************\
 * Tseng Labs ET6000, ET6100 and ET6300 graphics driver for BeOS 5.
 * Copyright (c) 2003-2004, Evgeniy Vladimirovich Bobkov.
\*****************************************************************************/

#ifndef _DRIVERINTERFACE_H_
#define _DRIVERINTERFACE_H_

#include <Accelerant.h>
#include <Drivers.h>
#include <PCI.h>
#include <OS.h>
#include <edid.h>


#if defined(__cplusplus)
extern "C" {
#endif

/*
 * This is the info that needs to be shared between the kernel driver and
 * the accelerant for the et6000 driver.
 */

/*****************************************************************************/
typedef struct {
    sem_id  sem;
    int32   ben;
} benaphore;

#define INIT_BEN(x) x.sem = create_sem(0, "ET6000 "#x" benaphore");  x.ben = 0;
#define AQUIRE_BEN(x) if((atomic_add(&(x.ben), 1)) >= 1) acquire_sem(x.sem);
#define RELEASE_BEN(x) if((atomic_add(&(x.ben), -1)) > 1) release_sem(x.sem);
#define DELETE_BEN(x) delete_sem(x.sem);
/*****************************************************************************/
#define ET6000_PRIVATE_DATA_MAGIC 0x100CC001
/*****************************************************************************/
#define ET6000_HANDLER_INSTALLED 0x80000000
/*****************************************************************************/
/*
 * How many bytes of memory the accelerator (ACL) takes from the off-screen
 * part of the adapter onboard memory to perform some of its operations.
 */
#define ET6000_ACL_NEEDS_MEMORY 4
/*****************************************************************************/
/*
 * Hardware cursor (see accelerants/et6x00/Cursor.c). The ET6000/ET6100/
 * ET6300 cursor is a fixed 64x64, 2-bits-per-pixel interleaved mask+color
 * image; each frame occupies exactly 1024 bytes and must sit at a
 * 1024-byte-aligned VRAM offset (hardware requirement: the low 8 bits of
 * (offset / 4) are hardwired to 0). We reserve a small fixed-size tail of
 * VRAM, just below the memory-mapped-register mirror, for up to
 * ET6000_CURSOR_MAX_FRAMES frames -- negligible even on a 1MB card.
 */
#define ET6000_CURSOR_FRAME_SIZE 1024
#define ET6000_CURSOR_MAX_FRAMES 8
#define ET6000_CURSOR_RESERVED_BYTES (ET6000_CURSOR_MAX_FRAMES * ET6000_CURSOR_FRAME_SIZE)
/*****************************************************************************/
enum {
    ET6000_GET_PRIVATE_DATA = B_DEVICE_OP_CODES_END + 1,
    ET6000_GET_PCI,
    ET6000_SET_PCI,
    ET6000_DEVICE_NAME,
    ET6000_PROPOSE_DISPLAY_MODE,
    ET6000_SET_DISPLAY_MODE,
    ET6000_GET_EDID,
    /*
     * Hardware cursor register access. The cursor control/position/color
     * registers (pciConfigSpace + 0x46/0x67/0x69/0x82-0x87) and the cursor
     * buffer address (CRTC-indexed 0x0E/0x0F, port 0x3d4/0x3d5) are legacy
     * I/O-space ports, same as every other register this driver already
     * pokes exclusively from the kernel side (setmode.c) -- the accelerant
     * has no port-I/O privilege, so these must be ioctls, not direct
     * pokes from accelerants/et6x00/Cursor.c. Only the cursor pixel data
     * itself is written directly by the accelerant, straight into VRAM
     * (that's a plain memory write, not a port access).
     */
    ET6000_CURSOR_SET_ENABLE,
    ET6000_CURSOR_SET_POSITION,
    ET6000_CURSOR_SET_COLORS,
    ET6000_CURSOR_SET_ADDRESS,
    /* Multi-GPU: whether this device owns the boot loader's
     * FRAME_BUFFER_BOOT_INFO (see boot_primary_ownership.h). Only the
     * kernel driver can call get_boot_item(), so the accelerant asks via
     * this ioctl. Returns a single bool. */
    ET6000_IS_BOOT_PRIMARY
};
/*****************************************************************************/
/* settings loaded from et6x00.settings, shared so the accelerant can see them */
typedef struct {
    bool hardcursor; /* if true, use the on-chip hardware cursor */
    bool tryVgaRomPost; /* per-driver opt-in, see et6x00.settings; the
        vga_rom_post.settings "enable" flag is a separate, global kill
        switch on top of this */
} ET6000Settings;
/*****************************************************************************/
typedef struct {
    uint16  vendor_id; /* PCI vendor ID, from pci_info */
    uint16  device_id; /* PCI device ID, from pci_info */
    uint8   revision;  /* PCI device revsion, from pci_info */
    area_id memoryArea;    /* Onboard memory's area_id. The addresses
                            * are shared with all teams. */
    void *framebuffer;     /* Start of the mapped framebuffer */
    void *physFramebuffer; /* Physical address of start of framebuffer */
    void *memory;          /* Start of the mapped adapter onboard memory */
    void *physMemory;      /* Physical address of start of onboard memory */
    uint32 memSize;        /* Size of available onboard memory, bytes. */
    uint16 pciConfigSpace; /* PCI header base I/O address */
    void *mmRegs; /* memory mapped registers */
    void *emRegs; /* external mapped registers */
    area_id modesArea; /* Contains the list of display modes the driver supports */
    uint32  modesNum; /* Number of display modes in the list */
    int32   flags;

    display_mode dm; /* current display mode configuration */
    uint8 bytesPerPixel; /* bytes(!) per pixel at current display mode */
    frame_buffer_config fbc; /* bytes_per_row and start of frame buffer */

    struct {
        uint64 count;     /* last fifo slot used */
        uint64 lastIdle; /* last fifo slot we *know* the engine was idle after */
        benaphore lock;   /* for serializing access to the acceleration engine */
    } engine;

    uint32 pixelClockMax16; /* The maximum speed the pixel clock should run */
    uint32 pixelClockMax24; /* at for a given pixel width. Usually a function */
                            /* of memory and DAC bandwidths. */

    ET6000Settings settings; /* loaded from et6x00.settings by the kernel driver */

    /* EDID info: "edid" setting override -> boot loader's own decoded EDID
     * (if this card is boot-primary) -> video BIOS replay (GetEdidFromBIOS(),
     * driver.c). Identification only: this hardware's mode list is a fixed
     * table (see setmode.c), so EDID never feeds mode-list generation. */
    edid1_info edid_info;
    bool has_edid;     /* true = edid_info is populated */
    bool bypass_edid;  /* edid_info is an override (settings "edid" or
                           B_SET_EDID_INFO): don't probe the BIOS */

    /* Hardware cursor (see ET6000_CURSOR_* above and accelerants/et6x00/
     * Cursor.c). cursorBaseOffset is the fixed VRAM offset of frame 0,
     * computed once at device-open time; frame N lives at
     * cursorBaseOffset + N * ET6000_CURSOR_FRAME_SIZE. */
    uint32 cursorBaseOffset;
    uint32 cursorFrameCount;   /* number of frames actually uploaded (0 = none) */
    uint32 cursorActiveFrame;  /* index of the currently displayed frame */
    struct {
        uint16 width, height;
        uint16 hot_x, hot_y;
        uint16 x, y;        /* current on-screen position (pre hot-spot adjust) */
        bool   is_visible;
    } cursor;
} ET6000SharedInfo;
/*****************************************************************************/
/* Read or write a value in PCI configuration space */
typedef struct {
    uint32  magic;      /* magic number to make sure the caller groks us */
    uint32  offset;     /* Offset to read/write */
    uint32  size;       /* Number of bytes to transfer */
    uint32  value;      /* The value read or written */
} ET6000GetSetPCI;
/*****************************************************************************/
/* Retrieve the area_id of the kernel/accelerant shared info */
typedef struct {
    uint32  magic; /* magic number to make sure the caller groks us */
    area_id sharedInfoArea; /* area_id containing the shared information */
} ET6000GetPrivateData;
/*****************************************************************************/
/*
 * Retrieve the device name. Usefull for when we have a file handle, but
 * want to know the device name (like when we are cloning the accelerant).
 */
typedef struct {
    uint32  magic;     /* magic number to make sure the caller groks us */
    char    *name;     /* The name of the device, less the /dev root */
} ET6000DeviceName;
/*****************************************************************************/
typedef struct {
    uint32  magic;     /* magic number to make sure the caller groks us */
    display_mode mode; /* Proposed mode or mode to set */
    uint16 pciConfigSpace; /* For setting the mode */
    uint32 memSize; /* For proposing the mode */
} ET6000DisplayMode;
/*****************************************************************************/
/*
 * Retrieve the raw EDID as last-resort replayed from the video BIOS (see
 * GetEdidFromBIOS() in driver.c). Only used when neither a settings
 * override, the boot loader's own EDID, nor an accelerant-set EDID is
 * already available.
 */
typedef struct {
    uint32      magic;    /* magic number to make sure the caller groks us */
    edid1_raw   rawEdid;  /* raw EDID info to obtain */
} ET6000GetEDID;
/*****************************************************************************/
/* Hardware cursor register ioctls -- see ET6000_CURSOR_SET_* above. */
typedef struct {
    uint32  magic;
    bool    enable;
} ET6000CursorEnable;

typedef struct {
    uint32  magic;
    int16   x, y; /* physical position, already hot-spot-adjusted */
} ET6000CursorPosition;

typedef struct {
    uint32  magic;
    uint8   fg; /* 6-bit packed, 2 bits per R/G/B component */
    uint8   bg;
} ET6000CursorColors;

typedef struct {
    uint32  magic;
    uint32  offset; /* VRAM byte offset of the frame to display */
} ET6000CursorAddress;
/*****************************************************************************/

#if defined(__cplusplus)
}
#endif


#endif /* _DRIVERINTERFACE_H_ */
