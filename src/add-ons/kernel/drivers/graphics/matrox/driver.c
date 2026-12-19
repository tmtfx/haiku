/*
	Copyright 1999, Be Incorporated.   All Rights Reserved.
	This file may be used under the terms of the Be Sample Code License.

	Other authors:
	Mark Watson;
	Rudolf Cornelissen 3/2002-1/2006;
	Fabio Tomat 2026.
*/

/* standard kernel driver stuff */
#include <KernelExport.h>
#include <PCI.h>
#include <OS.h>
#include <directories.h>
#include <driver_settings.h>
#include <malloc.h>
#include <stdlib.h> // for strtoXX

#include <boot_item.h>
#include <frame_buffer_console.h>
#include <boot_primary_ownership.h>
#include <edid_override.h>
#include <vga_rom_post.h>
#ifdef __HAIKU__
// <drivers/bios.h> refers to "bios_regs" without the "struct" keyword in
// its own bios_module_info::interrupt member (fine in C++, where s3.cpp
// includes this same header, but not valid plain C) -- pre-declare it so
// the header's own internal use resolves before this (.c, not .cpp) file
// goes on to use the type itself.
typedef struct bios_regs bios_regs;
#include <drivers/bios.h>
#endif

/* this is for the standardized portion of the driver API */
/* currently only one operation is defined: B_GET_ACCELERANT_SIGNATURE */
#include <graphic_driver.h>

/* this is for sprintf() */
#include <stdio.h>

/* this is for string compares */
#include <string.h>

/* The private interface between the accelerant and the kernel driver. */
#include "DriverInterface.h"
#include "mga_macros.h"

#ifdef IS_PIRATI_BUILD
#include <draw_logo.h>
#endif

#define VESA_EDID_BOOT_INFO "vesa_edid/v1"

#define get_pci(o, s) (*pci_bus->read_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s))
#define set_pci(o, s, v) (*pci_bus->write_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s), (v))

#define MAX_DEVICES	  8

/* Tell the kernel what revision of the driver API we support */
int32	api_version = B_CUR_DRIVER_API_VERSION; // apsed, was 2, is 2 in R5

/* these structures are private to the kernel driver */
typedef struct device_info device_info;

typedef struct {
	timer		te;				/* timer entry for add_timer() */
	device_info	*di;			/* pointer to the owning device */
	bigtime_t	when_target;	/* when we're supposed to wake up */
} timer_info;

struct device_info {
	uint32		is_open;			/* a count of how many times the devices has been opened */
	area_id		shared_area;		/* the area shared between the driver and all of the accelerants */
	shared_info	*si;				/* a pointer to the shared area, for convenience */
	vuint32		*regs;				/* kernel's pointer to memory mapped registers */
	pci_info	pcii;					/* a convenience copy of the pci info for this device */
	char		name[B_OS_NAME_LENGTH];	/* where we keep the name of the device for publishing and comparing */
	uint8 		rom_mirror[32768];	/* mirror of the ROM (is needed for MMS cards) */
};

typedef struct {
	uint32		count;				/* number of devices actually found */
	benaphore	kernel;				/* for serializing opens/closes */
	char		*device_names[MAX_DEVICES+1];	/* device name pointer storage */
	device_info	di[MAX_DEVICES];	/* device specific stuff */
} DeviceData;

/* prototypes for our private functions */
static status_t open_hook (const char* name, uint32 flags, void** cookie);
static status_t close_hook (void* dev);
static status_t free_hook (void* dev);
static status_t read_hook (void* dev, off_t pos, void* buf, size_t* len);
static status_t write_hook (void* dev, off_t pos, const void* buf, size_t* len);
static status_t control_hook (void* dev, uint32 msg, void *buf, size_t len);
static status_t map_device(device_info *di);
static void unmap_device(device_info *di);
static void copy_rom(device_info *di);
static void probe_devices(void);
static int32 gx00_interrupt(void *data);

static DeviceData		*pd;
static pci_module_info	*pci_bus;
static device_hooks graphics_device_hooks = {
	open_hook,
	close_hook,
	free_hook,
	control_hook,
	read_hook,
	write_hook,
	NULL,
	NULL,
	NULL,
	NULL
};

#define VENDOR_ID			0x102b	/* Matrox graphics inc. */

static uint16 gx00_device_list[] = {
	0x2527, /* G450AGP, G550AGP */
	0x0525, /* G400AGP */
	0x0520, /* G200PCI */
	0x0521, /* G200AGP */
	0x1000, /* G100PCI */
	0x1001, /* G100AGP */
	0x051B, /* MGA-2164 PCI Millennium 2 */
	0x051F, /* MGA-2164 AGP Millennium 2 */
	0x0519, /* MGA-2064 PCI Millennium 1 */
//fixme? only support Mystique once we are sure we actually support it...
//	0x051A, /* MGA-1064 PCI Mystique 170/220 */
	0
};

static struct {
	uint16	vendor;
	uint16	*devices;
} SupportedDevices[] = {
	{VENDOR_ID, gx00_device_list},
	{0x0000, NULL}
};

/* see comments in mga.settings */
static settings current_settings =
{
	/* for kerneldriver */
	DRIVER_PREFIX ".accelerant",
	"none",					// primary
	false,      			// dumprom
	/* for accelerant */
	0x00000000, 			// logmask
	0,          			// memory
	false,      			// usebios
	true,      				// hardcursor
	false,					// greensync
};

static void dumprom (void *rom, size_t size, pci_info pcii)
{
	int fd;
	char fname[64];

	/* determine the romfile name: we need split-up per card in the system */
	sprintf (fname, kUserDirectory "/" DRIVER_PREFIX "." DEVICE_FORMAT ".rom",
		pcii.vendor_id, pcii.device_id, pcii.bus, pcii.device, pcii.function);

	fd = open (fname, O_WRONLY | O_CREAT, 0666);
	if (fd < 0) return;
	write (fd, rom, size);
	close (fd);
}

/*return 1, is interrupt has occured*/
static int caused_vbi(vuint32 * regs)
{
	return (ACCR(STATUS)&0x20);
}

/*clear the interrupt*/
static void clear_vbi(vuint32 * regs)
{
	ACCW(ICLEAR,0x20);
}

static void enable_vbi(vuint32 * regs)
{
	ACCW(IEN,ACCR(IEN)|0x20);
}

static void disable_vbi(vuint32 * regs)
{
	ACCW(IEN,(ACCR(IEN)&~0x20));
	ACCW(ICLEAR,0x20);
}


/*
	init_hardware() - Returns B_OK if one is
	found, otherwise returns B_ERROR so the driver will be unloaded.
*/
status_t
init_hardware(void) {
	long		pci_index = 0;
	pci_info	pcii;
	bool		found_one = false;//FALSE;

	/* choke if we can't find the PCI bus */
	if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK){
		dprintf("MATROX: init_hardware get_module cannot find PCI bus\n");
		return B_ERROR;
	}

	/* while there are more pci devices */
	while ((*pci_bus->get_nth_pci_info)(pci_index, &pcii) == B_NO_ERROR) {
		int vendor = 0;

		/* if we match a supported vendor */
		while (SupportedDevices[vendor].vendor) {
			if (SupportedDevices[vendor].vendor == pcii.vendor_id) {
				uint16 *devices = SupportedDevices[vendor].devices;
				/* while there are more supported devices */
				while (*devices) {
					/* if we match a supported device */
					if (*devices == pcii.device_id ) {

						found_one = true;//TRUE;
						goto done;
					}
					/* next supported device */
					devices++;
				}
			}
			vendor++;
		}
		/* next pci_info struct, please */
		pci_index++;
	}

done:
	/* put away the module manager */
	put_module(B_PCI_MODULE_NAME);
	if (found_one) {
		dprintf("MATROX: init_hardware OK\n");
		return B_OK;
	} else {
		dprintf("MATROX: init_hardware FAILED\n");
		return B_ERROR;
	}
	//return (found_one ? B_OK : B_ERROR);
}

status_t
init_driver(void) {
	void *settings_handle;

	// get driver/accelerant settings, apsed
	settings_handle  = load_driver_settings (DRIVER_PREFIX ".settings");
	if (settings_handle != NULL) {
		const char *item;
		char       *end;
		uint32      value;

		// for driver
		item = get_driver_parameter (settings_handle, "accelerant", "", "");
		if ((strlen (item) > 0) && (strlen (item) < sizeof (current_settings.accelerant) - 1)) {
			strcpy (current_settings.accelerant, item);
		}
		item = get_driver_parameter (settings_handle, "primary", "", "");
		if ((strlen (item) > 0) && (strlen (item) < sizeof (current_settings.primary) - 1)) {
			strcpy (current_settings.primary, item);
		}
		current_settings.dumprom = get_driver_boolean_parameter (settings_handle, "dumprom", false, false);

		// for accelerant
		item = get_driver_parameter (settings_handle, "logmask", "0x00000000", "0x00000000");
		value = strtoul (item, &end, 0);
		if (*end == '\0') current_settings.logmask = value;

		item = get_driver_parameter (settings_handle, "memory", "0", "0");
		value = strtoul (item, &end, 0);
		if (*end == '\0') current_settings.memory = value;

		current_settings.hardcursor = get_driver_boolean_parameter (settings_handle, "hardcursor", false, false);
		current_settings.usebios = get_driver_boolean_parameter (settings_handle, "usebios", false, false);
		current_settings.greensync = get_driver_boolean_parameter (settings_handle, "greensync", false, false);

		unload_driver_settings (settings_handle);
	}

	/* get a handle for the pci bus */
	if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK){
		dprintf("MATROX: init_driver get_module cannot get a handle for the PCI bus\n");
		return B_ERROR;
	}

	/* driver private data */
	pd = (DeviceData *)calloc(1, sizeof(DeviceData));
	if (!pd) {
		put_module(B_PCI_MODULE_NAME);
		dprintf("MATROX: cannot get private data\n");
		return B_ERROR;
	}
	/* initialize the benaphore */
	INIT_BEN(pd->kernel);
	/* find all of our supported devices */
	probe_devices();
	return B_OK;
}

const char **
publish_devices(void) {
	/* return the list of supported devices */
	return (const char **)pd->device_names;
}

device_hooks *
find_device(const char *name) {
	int index = 0;
	while (pd->device_names[index]) {
		if (strcmp(name, pd->device_names[index]) == 0)
			return &graphics_device_hooks;
		index++;
	}
	return NULL;

}

void uninit_driver(void) {

	/* free the driver data */
	DELETE_BEN(pd->kernel);
	free(pd);
	pd = NULL;

	/* put the pci module away */
	put_module(B_PCI_MODULE_NAME);
}

#ifdef IS_PIRATI_BUILD
static void draw_matrox_logo_safe(device_info *di, struct frame_buffer_boot_info *bi)
{
    if (!di || !bi) return;

    // Multi-GPU: only draw if this device actually owns the boot loader's
    // framebuffer -- checked here, before touching any PCI config or
    // mapping any physical memory, not left for draw_logo() to discover
    // afterward. Same guard/comment as every other driver's call site
    // (s3, ati, etc.) -- bi describes whichever card the boot loader
    // actually used, and doing anything with this card's own PCI
    // resources for a card that isn't that one has no onscreen benefit
    // anyway (a non-primary card has no splash to show here).
    if (!boot_framebuffer_belongs_to_this_device(&di->pcii))
        return;

    void* fb_virt = NULL;
    area_id fb_area = -1;

    // set correct index for framebuffer BAR
    int frame_buffer_bar = 0;

    // If Millennium I (MIL1), framebuffer stays on BAR 1
    if (di->pcii.device_id == 0x0519)
    {
        frame_buffer_bar = 1;
    }

    uint32 fb_size = di->pcii.u.h0.base_register_sizes[frame_buffer_bar];
    // Same guard as copy_rom()/map_device(): base_register_sizes[] alone
    // isn't enough -- a BAR can report a non-zero size (how big it would
    // be) while base_registers[] (where it's actually mapped) is still 0
    // because this card was never assigned a real physical address (seen
    // in practice for a non-boot-primary card on some chipsets). Mapping
    // that "address" maps physical address 0 and can hang the system --
    // the leading suspect for the secondary-Matrox freeze, since the
    // corrupted syslog tail from that freeze looked like a panic dump
    // sitting right on top of Orthros-logo.h's pixel data (0xff000000 /
    // -16777216), i.e. inside draw_logo() itself.
    if (fb_size == 0 || di->pcii.u.h0.base_registers[frame_buffer_bar] == 0) {
        dprintf("MATROX: draw_matrox_logo_safe: device " DEVICE_FORMAT
            " has no framebuffer BAR assigned (base=0x%" B_PRIx32
            " size=0x%" B_PRIx32 ") -- skipping logo\n",
            di->pcii.vendor_id, di->pcii.device_id,
            di->pcii.bus, di->pcii.device, di->pcii.function,
            di->pcii.u.h0.base_registers[frame_buffer_bar], fb_size);
        return;
    }

    // Alignment to Haiku's hardware page
    fb_size = (fb_size + B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1);

    fb_area = map_physical_memory("matrox_fb_init_logo",
        di->pcii.u.h0.base_registers[frame_buffer_bar], fb_size, B_ANY_KERNEL_ADDRESS,
        B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &fb_virt);

    if (fb_area < B_OK || fb_virt == NULL) {
        dprintf("matrox: Error on map_physical_memory for logo: %" B_PRId32 "\n", fb_area);
        return;
    }
    dprintf("MATROX: draw_matrox_logo_safe ok before draw_logo\n");

    // draw_logo() (headers/private/graphics/common/draw_logo.h) handles
    // the multi-GPU ownership check, the capacity clamp against fb_size
    // (this card's own BAR may be smaller than bi's borrowed geometry),
    // and the animation itself.
    draw_logo(&di->pcii, (uint8*)fb_virt, fb_size);
    dprintf("MATROX: draw_matrox_logo_safe ok after draw_logo\n");

    delete_area(fb_area);
}
#endif

#ifdef __HAIKU__

static status_t
GetEdidFromBIOS(edid1_raw* edidRaw)
{
	// Get the EDID info from the video BIOS, and return B_OK if successful.
	// Generic VBE/VESA DDC-via-BIOS service (int 10h, function 4f15h) --
	// nothing Matrox-specific in here, same approach as s3's
	// GetEdidFromBIOS().

#define ADDRESS_SEGMENT(address) ((addr_t)(address) >> 4)
#define ADDRESS_OFFSET(address) ((addr_t)(address) & 0xf)

	struct bios_module_info* biosModule;
	status_t status = get_module(B_BIOS_MODULE_NAME, (module_info**)&biosModule);
	if (status != B_OK){
		dprintf("MATROX: cannot get biosModule\n");
		return status;
	}

	bios_state* state;
	status = biosModule->prepare(&state);
	if (status != B_OK) {
		dprintf("MATROX: cannot prepare biosModule\n");
		put_module(B_BIOS_MODULE_NAME);
		return status;
	}

	struct bios_regs regs = {0};
	regs.eax = 0x4f15;
	regs.ebx = 0;			// 0 = report DDC service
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
		edid1_raw* edid = (edid1_raw*)biosModule->allocate_mem(state,
			sizeof(edid1_raw));
		if (edid == NULL) {
			status = B_NO_MEMORY;
			goto out;
		}

		regs.eax = 0x4f15;
		regs.ebx = 1;		// 1 = read EDID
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
				uint8* dest = (uint8*)edidRaw;
				uint8* src = (uint8*)edid;

				for (uint32 j = 0; j < sizeof(*edidRaw); j++) {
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
}

#endif	// __HAIKU__

static status_t map_device(device_info *di)
{
	char buffer[B_OS_NAME_LENGTH]; //memory for device name
	shared_info *si = di->si;
	uint32	tmpUlong;
	pci_info *pcii = &(di->pcii);
	system_info sysinfo;
	
	//storage for the physical to virtual table (used for dma buffer)
//	physical_entry physical_memory[2];
//	#define G400_DMA_BUFFER_SIZE 1024*1024

	// variables for making copy of ROM
	uint8 *rom_temp;
	area_id rom_area;

	// MIL1 has frame_buffer in [1], control_regs in [0], and nothing in [2], while
	// MIL2 and later have frame_buffer in [0], control_regs in [1], pseudo_dma in [2]
	int frame_buffer = 0;
	int registers = 1;
	int pseudo_dma = 2;

	// correct layout for MIL1
	//fixme: checkout Mystique 170 and 220...
	if (di->pcii.device_id == 0x0519)
	{
		frame_buffer = 1;
		registers = 0;
	}

	// enable memory mapped IO, disable VGA I/O - this is standard
	tmpUlong = get_pci(PCI_command, 4);
	tmpUlong |= 0x00000002;
	tmpUlong &= 0xfffffffe;
	set_pci(PCI_command, 4, tmpUlong);

 	//work out which version of BeOS is running
 	get_system_info(&sysinfo);
 	if (0)//sysinfo.kernel_build_date[0]=='J') // FIXME - better ID version
 	{
 		si->use_clone_bugfix = 1;
 	}
 	else
 	{
 		si->use_clone_bugfix = 0;
 	}

	// work out a name for the register mapping
	sprintf(buffer, DEVICE_FORMAT " regs",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);

	// get a virtual memory address for the registers
	si->regs_area = map_physical_memory(
		buffer,
		di->pcii.u.h0.base_registers[registers],
		di->pcii.u.h0.base_register_sizes[registers],
		B_ANY_KERNEL_ADDRESS,
 		//B_CLONEABLE_AREA | (si->use_clone_bugfix ? B_READ_AREA|B_WRITE_AREA : 0),
 		B_CLONEABLE_AREA | (si->use_clone_bugfix ? B_READ_AREA|B_WRITE_AREA : B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA),
		(void **)&(di->regs));
 	si->clone_bugfix_regs = (uint32 *) di->regs;

	// if mapping registers to vmem failed then pass on error
	if (si->regs_area < 0) return si->regs_area;

	// Same guard as copy_rom(): never alias the expansion ROM over a
	// framebuffer BAR that was never assigned a real physical address
	// (base_registers[]==0 or base_register_sizes[]==0) -- mapping that
	// "address" is mapping physical address 0 or garbage and can hang the
	// system. If this BAR is missing, reuse whatever copy_rom() already
	// captured (or the zeroed default) instead of touching PCI_rom_base
	// or calling map_physical_memory() at all.
	if (di->pcii.u.h0.base_registers[frame_buffer] == 0
			|| di->pcii.u.h0.base_register_sizes[frame_buffer] == 0) {
		dprintf("MATROX: map_device: device " DEVICE_FORMAT " has no "
			"framebuffer BAR assigned -- skipping ROM re-read, reusing "
			"copy_rom()'s mirror\n",
			di->pcii.vendor_id, di->pcii.device_id,
			di->pcii.bus, di->pcii.device, di->pcii.function);
		memcpy(si->rom_mirror, di->rom_mirror, 32768);
	} else {
		// work out a name for the ROM mapping
		sprintf(buffer, DEVICE_FORMAT " rom",
			di->pcii.vendor_id, di->pcii.device_id,
			di->pcii.bus, di->pcii.device, di->pcii.function);

		//place ROM over the fbspace (this is definately safe)
		tmpUlong = di->pcii.u.h0.base_registers[frame_buffer];
		tmpUlong |= 0x00000001;
		set_pci(PCI_rom_base, 4, tmpUlong);

		rom_area = map_physical_memory(
			buffer,
			di->pcii.u.h0.base_registers[frame_buffer],
			32768,
			B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA,
			(void **)&(rom_temp)
		);

		// if mapping ROM to vmem failed then clean up and pass on error
		if (rom_area < 0) {
			delete_area(si->regs_area);
			si->regs_area = -1;
			return rom_area;
		}

		// if we have a MMS card which only has a BIOS on the primary card, copy the
		// primary card's BIOS for our reference too if we aren't primary ourselves.
		// (confirmed OK on 'quad' G200MMS.)
		if ((di->pcii.class_base == PCI_display) &&
			(di->pcii.class_sub == PCI_display_other) &&
			((rom_temp[0] != 0x55) || (rom_temp[1] != 0xaa)) && di->pcii.device)
		{
			// locate the main VGA adaptor on our bus, should sit on device #0
			// (MMS cards have a own bridge: so there are only graphics cards on it's bus).
			uint8 index = 0;
			bool found = false;
			for (index = 0; index < pd->count; index++)
			{
				if ((pd->di[index].pcii.bus == di->pcii.bus) &&
					(pd->di[index].pcii.device == 0x00))
				{
					found = true;
					break;
				}
			}
			if (found)
			{
				// make the copy from the primary VGA card on our bus
				memcpy (si->rom_mirror, pd->di[index].rom_mirror, 32768);
			}
			else
			{
				// make a copy of 'non-ok' ROM area for future reference just in case
				memcpy (si->rom_mirror, rom_temp, 32768);
			}
		}
		else
		{
			// make a copy of ROM for future reference
			memcpy (si->rom_mirror, rom_temp, 32768);
		}

		if (current_settings.dumprom) dumprom (si->rom_mirror, 32768, di->pcii);

		// disable ROM and delete the area
		set_pci(PCI_rom_base,4,0);
		delete_area(rom_area);
	}

	// (pseudo)DMA does not exist on MIL1
	//fixme: checkout Mystique 170 and 220...
	if (di->pcii.device_id != 0x0519)
	{
		// work out a name for the pseudo dma mapping
		sprintf(buffer, DEVICE_FORMAT " pseudodma",
			di->pcii.vendor_id, di->pcii.device_id,
			di->pcii.bus, di->pcii.device, di->pcii.function);

		// map the pseudo dma into vmem (write-only)
		si->pseudo_dma_area = map_physical_memory(
			buffer,
			di->pcii.u.h0.base_registers[pseudo_dma],
			di->pcii.u.h0.base_register_sizes[pseudo_dma],
			B_ANY_KERNEL_ADDRESS,
			//B_WRITE_AREA,
			B_KERNEL_WRITE_AREA,
			&(si->pseudo_dma));

		// if there was an error, delete our other areas and pass on error
		if (si->pseudo_dma_area < 0) {
			delete_area(si->regs_area);
			si->regs_area = -1;
			return si->pseudo_dma_area;
		}

		// work out a name for the a dma buffer
//		sprintf(buffer, DEVICE_FORMAT " dmabuffer",
//			di->pcii.vendor_id, di->pcii.device_id,
//			di->pcii.bus, di->pcii.device, di->pcii.function);

		// create an area for the dma buffer
//		si->dma_buffer_area = create_area(
//			buffer,
//			&si->dma_buffer,
//			B_ANY_ADDRESS,
//			G400_DMA_BUFFER_SIZE,
//			B_CONTIGUOUS,
//			B_READ_AREA|B_WRITE_AREA);

		// if there was an error, delete our other areas and pass on error
//		if (si->dma_buffer_area < 0) {
//			delete_area(si->pseudo_dma_area);
//			si->pseudo_dma_area = -1;
//			delete_area(si->regs_area);
//			si->regs_area = -1;
//			return si->dma_buffer_area;
//		}

		//find where it is in real memory
//		get_memory_map(si->dma_buffer,4,physical_memory,1);
//		si->dma_buffer_pci = physical_memory[0].address; //addr from PCI space
	}

	// work out a name for the framebuffer mapping
	sprintf(buffer, DEVICE_FORMAT " framebuffer",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);

	// map the framebuffer into vmem, using Write Combining
	si->fb_area = map_physical_memory(
		buffer,
		di->pcii.u.h0.base_registers[frame_buffer],
		di->pcii.u.h0.base_register_sizes[frame_buffer],
		B_ANY_KERNEL_BLOCK_ADDRESS | B_WRITE_COMBINING_MEMORY,
		//B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
		&(si->framebuffer));

	// if failed with write combining try again without
	if (si->fb_area < 0) {
		si->fb_area = map_physical_memory(
			buffer,
			di->pcii.u.h0.base_registers[frame_buffer],
			di->pcii.u.h0.base_register_sizes[frame_buffer],
			B_ANY_KERNEL_BLOCK_ADDRESS,
			//B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
			&(si->framebuffer));
	}

	// if there was an error, delete our other areas and pass on error
	if (si->fb_area < 0)
	{
		// (pseudo)DMA does not exist on MIL1
		//fixme: checkout Mystique 170 and 220...
		if (di->pcii.device_id != 0x0519)
		{
			delete_area(si->dma_buffer_area);
			si->dma_buffer_area = -1;
			delete_area(si->pseudo_dma_area);
			si->pseudo_dma_area = -1;
		}
		delete_area(si->regs_area);
		si->regs_area = -1;
		return si->fb_area;
	}
	// remember the DMA address of the frame buffer for BDirectWindow?? purposes
	si->framebuffer_pci = (void *)(addr_t)di->pcii.u.h0.base_registers_pci[frame_buffer];

	// remember settings for use here and in accelerant
	si->settings = current_settings;
	
	// in any case, return the result
	return si->fb_area;
}

static void unmap_device(device_info *di) {
	shared_info *si = di->si;
	uint32	tmpUlong;
	pci_info *pcii = &(di->pcii);

	/* disable memory mapped IO */
	tmpUlong = get_pci(PCI_command, 4);
	tmpUlong &= 0xfffffffc;
	set_pci(PCI_command, 4, tmpUlong);
	/* delete the areas */
	if (si->regs_area >= 0) delete_area(si->regs_area);
	if (si->fb_area >= 0) delete_area(si->fb_area);
	si->regs_area = si->fb_area = -1;

	/* (pseudo)DMA does not exist on MIL1 */
	//fixme: checkout Mystique 170 and 220...
	if (di->pcii.device_id != 0x0519)
	{
		delete_area(si->dma_buffer_area);
		si->dma_buffer_area = -1;
		delete_area(si->pseudo_dma_area);
		si->pseudo_dma_area = -1;
	}

	si->framebuffer = NULL;
	di->regs = NULL;
}

static void copy_rom(device_info *di)
{
	char buffer[B_OS_NAME_LENGTH];
	uint8 *rom_temp;
	area_id rom_area;
	uint32 tmpUlong;
	pci_info *pcii = &(di->pcii);

	/* MIL1 has frame_buffer in [1], while MIL2 and later have frame_buffer in [0] */
	int frame_buffer = 0;
	/* correct layout for MIL1 */
	//fixme: checkout Mystique 170 and 220...
	if (di->pcii.device_id == 0x0519) frame_buffer = 1;

	/* This runs unconditionally for every matched PCI device as soon as the
	 * driver module loads (probe_devices(), called from init_driver()) --
	 * before open_hook(), before any primary/secondary check, before
	 * anything else ever touches this card. If this device's framebuffer
	 * BAR was never assigned a real physical address (base_registers[]==0
	 * or base_register_sizes[]==0 -- seen in practice on some chipsets for
	 * a non-boot-primary card), aliasing the ROM over it and mapping that
	 * "address" is mapping physical address 0 or garbage, which can hang
	 * the system outright. Bail out before touching any PCI config or
	 * calling map_physical_memory() at all. */
	if (di->pcii.u.h0.base_registers[frame_buffer] == 0
			|| di->pcii.u.h0.base_register_sizes[frame_buffer] == 0) {
		dprintf("MATROX: copy_rom: device " DEVICE_FORMAT " has no "
			"framebuffer BAR assigned (base=0x%" B_PRIx32 " size=0x%"
			B_PRIx32 ") -- skipping ROM read\n",
			di->pcii.vendor_id, di->pcii.device_id,
			di->pcii.bus, di->pcii.device, di->pcii.function,
			di->pcii.u.h0.base_registers[frame_buffer],
			di->pcii.u.h0.base_register_sizes[frame_buffer]);
		return;
	}

	/* enable memory mapped IO, disable VGA I/O - this is standard*/
	tmpUlong = get_pci(PCI_command, 4);
	tmpUlong |= 0x00000002;
	tmpUlong &= 0xfffffffe;
	set_pci(PCI_command, 4, tmpUlong);

	/* work out a name for the ROM mapping*/
	sprintf(buffer, DEVICE_FORMAT " rom",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);

	/*place ROM over the fbspace (this is definately safe)*/
	tmpUlong = di->pcii.u.h0.base_registers[frame_buffer];
	tmpUlong |= 0x00000001;
	set_pci(PCI_rom_base, 4, tmpUlong);

	rom_area = map_physical_memory(
		buffer,
		di->pcii.u.h0.base_registers[frame_buffer],
		32768,
		B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA,
		(void **)&(rom_temp)
	);

	/* if mapping ROM to vmem was successfull copy it */
	if (rom_area >= 0)
	{
		/* copy ROM for future reference (MMS cards) */
		memcpy (di->rom_mirror, rom_temp, 32768);

		/* disable ROM and delete the area */
		set_pci(PCI_rom_base, 4, 0);
		delete_area(rom_area);
	}

	/* disable memory mapped IO */
	tmpUlong = get_pci(PCI_command, 4);
	tmpUlong &= 0xfffffffc;
	set_pci(PCI_command, 4, tmpUlong);
}

static void probe_devices(void)
{
	uint32 pci_index = 0;
	uint32 count = 0;
	device_info *di = pd->di;
	char tmp_name[B_OS_NAME_LENGTH];

	/* while there are more pci devices */
	while ((count < MAX_DEVICES) && ((*pci_bus->get_nth_pci_info)(pci_index, &(di->pcii)) == B_NO_ERROR))
	{
		int vendor = 0;

		/* if we match a supported vendor */
		while (SupportedDevices[vendor].vendor)
		{
			if (SupportedDevices[vendor].vendor == di->pcii.vendor_id)
			{
				uint16 *devices = SupportedDevices[vendor].devices;
				/* while there are more supported devices */
				while (*devices)
				{
					/* if we match a supported device */
					if (*devices == di->pcii.device_id )
					{
						/* publish the device name */
						sprintf(tmp_name, DEVICE_FORMAT,
							di->pcii.vendor_id, di->pcii.device_id,
							di->pcii.bus, di->pcii.device, di->pcii.function);
						/* tweak the exported name to show first in the alphabetically ordered /dev/
						 * hierarchy folder, so the system will use it as primary adaptor if requested
						 * via mga.settings. */
						if (strcmp(tmp_name, current_settings.primary) == 0)
							sprintf(tmp_name, "-%s", current_settings.primary);
						/* add /dev/ hierarchy path */
						sprintf(di->name, "graphics/%s", tmp_name);
						/* remember the name */
						pd->device_names[count] = di->name;
						/* mark the driver as available for R/W open */
						di->is_open = 0;
						/* mark areas as not yet created */
						di->shared_area = -1;
						/* mark pointer to shared data as invalid */
						di->si = NULL;
						/* copy ROM for MMS (multihead with multiple GPU) cards:
						 * they might only have a ROM on the primary adaptor.
						 * (Confirmed G200MMS.) */
						copy_rom(di);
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
		pci_index++;
	}

	/* propagate count */
	pd->count = count;
	/* terminate list of device names with a null pointer */
	pd->device_names[pd->count] = NULL;
}

static uint32 thread_interrupt_work(int32 *flags, vuint32 *regs, shared_info *si) {
	uint32 handled = B_HANDLED_INTERRUPT;
	/* release the vblank semaphore */
	if (si->vblank >= 0) {
		int32 blocked;
		if ((get_sem_count(si->vblank, &blocked) == B_OK) && (blocked < 0)) {
			release_sem_etc(si->vblank, -blocked, B_DO_NOT_RESCHEDULE);
			handled = B_INVOKE_SCHEDULER;
		}
	}
	return handled;
}

static int32
gx00_interrupt(void *data)
{
	int32 handled = B_UNHANDLED_INTERRUPT;
	device_info *di = (device_info *)data;
	shared_info *si = di->si;
	int32 *flags = (int32*)&(si->flags);
	vuint32 *regs;

	/* is someone already handling an interrupt for this device? */
	if (atomic_or(flags, SKD_HANDLER_INSTALLED) & SKD_HANDLER_INSTALLED) {
		goto exit0;
	}
	/* get regs */
	regs = di->regs;

	/* was it a VBI? */
	if (caused_vbi(regs)) {
		/*clear the interrupt*/
		clear_vbi(regs);
		/*release the semaphore*/
		handled = thread_interrupt_work(flags, regs, si);
	}

	/* note that we're not in the handler any more */
	atomic_and(flags, ~SKD_HANDLER_INSTALLED);

exit0:
	return handled;
}

static status_t open_hook (const char* name, uint32 flags, void** cookie) {
	int32 index = 0;
	device_info *di;
	shared_info *si;
	thread_id	thid;
	thread_info	thinfo;
	status_t	result = B_OK;
	char shared_name[B_OS_NAME_LENGTH];

	dprintf("matrox: TRACE: open_hook(\"%s\") enter\n", name);

	// Shared by the Orthros logo code below and the EDID cascade further
	// down -- EDID is a real, always-built feature (not Pirati-gated),
	// so this fetch itself must not be under #ifdef IS_PIRATI_BUILD even
	// though only the logo code used to need it.
	struct frame_buffer_boot_info *bi = (struct frame_buffer_boot_info *)get_boot_item(
        FRAME_BUFFER_BOOT_INFO, NULL);
	dprintf("matrox: TRACE: get_boot_item(FRAME_BUFFER_BOOT_INFO) -> %p\n", bi);

#ifdef IS_PIRATI_BUILD
	bool enable_logo = true;
	// Se il bootloader non ha passato informazioni o la modalità non è a 32-bit (RGBA), usciamo
	if (bi == NULL) {
		enable_logo = false;
	}
#endif

	/* find the device name in the list of devices */
	char kname[B_OS_NAME_LENGTH];
	if (user_strlcpy(kname, name, sizeof(kname)) < B_OK)
		strlcpy(kname, name, sizeof(kname));
	//	return B_BAD_ADDRESS;
	/* we're never passed a name we didn't publish */
	while (pd->device_names[index] && (strcmp(kname, pd->device_names[index]) != 0)) index++;
	//while (pd->device_names[index] && (strcmp(name, pd->device_names[index]) != 0)) index++;

	/* check that we actually found a device */
	if (pd->device_names[index] == NULL) {
		dprintf("MATROX: open_hook no devices found\n");
		result = B_ENTRY_NOT_FOUND;
		goto done;
	}

	/* for convienience */
	di = &(pd->di[index]);
	
	/* make sure no one else has write access to the common data */
	AQUIRE_BEN(pd->kernel);

	/* if it's already open for writing */
	if (di->is_open) {
		/* mark it open another time */
		goto mark_as_open;
	}
	/* create the shared area */
	sprintf(shared_name, DEVICE_FORMAT " shared",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);
	/* create this area with NO user-space read or write permissions, to prevent accidental dammage */
	di->shared_area = create_area(shared_name, (void **)&(di->si), B_ANY_KERNEL_ADDRESS,
		((sizeof(shared_info) + (B_PAGE_SIZE - 1)) & ~(B_PAGE_SIZE - 1)), B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA);
	if (di->shared_area < 0) {
		/* return the error */
		result = di->shared_area;
		goto done;
	}
	
	/* save a few dereferences */
	si = di->si;

	/* save the vendor and device IDs */
	si->vendor_id = di->pcii.vendor_id;
	si->device_id = di->pcii.device_id;
	si->revision = di->pcii.revision;
	si->bus = di->pcii.bus;
	si->device = di->pcii.device;
	si->function = di->pcii.function;

	/* ensure that the accelerant's INIT_ACCELERANT function can be executed */
	si->accelerant_in_use = false;

	/* EDID override from matrox.settings ("edid <path>") */
	dprintf("matrox: TRACE: before load_edid_override()\n");
	si->bypass_edid = load_edid_override("matrox.settings", &si->edid_info) == B_OK;
	si->has_edid = si->bypass_edid;
	dprintf("matrox: TRACE: after load_edid_override() -> bypass_edid=%d\n",
		si->bypass_edid);

	dprintf("matrox: TRACE: before boot_framebuffer_belongs_to_this_device()\n");
	if (!si->bypass_edid && bi != NULL
			&& boot_framebuffer_belongs_to_this_device(&di->pcii)) {
		// This card is the actual boot-primary display: the bootloader
		// may already have a decoded EDID from VESA/VBE. Prefer it over
		// the DDC/BIOS probing done later in the accelerant. Multi-GPU:
		// on a secondary card this boot item belongs to whichever card
		// the boot loader actually used, not this one -- the ownership
		// check above is what keeps this from stealing that other
		// card's monitor's EDID (same pattern as s3/ati/etc).
		dprintf("matrox: TRACE: this device owns the boot framebuffer, "
			"before get_boot_item(VESA_EDID_BOOT_INFO)\n");
		edid1_info* bootEdid = (edid1_info*)get_boot_item(VESA_EDID_BOOT_INFO, NULL);
		dprintf("matrox: TRACE: get_boot_item(VESA_EDID_BOOT_INFO) -> %p\n",
			bootEdid);
		if (bootEdid != NULL) {
			si->edid_info = *bootEdid;
			si->bypass_edid = true;
			si->has_edid = true;
		}
	}
	dprintf("matrox: TRACE: after EDID cascade -> has_edid=%d bypass_edid=%d\n",
		si->has_edid, si->bypass_edid);

	// Multi-GPU: as a last resort for a secondary card with no EDID yet,
	// try waking it via an emulated VBIOS POST (vga_rom_post) -- gated by
	// both this driver's own opt-in (matrox.settings "tryVgaRomPost",
	// default false: not every machine needs this) and the module's own
	// global "enable" switch (vga_rom_post.settings). Run for the entry
	// point's hardware side effects regardless of whether it also reports
	// a usable EDID; the DDC/BIOS cascade in the accelerant remains the
	// normal path.
	if (!si->has_edid && !boot_framebuffer_belongs_to_this_device(&di->pcii)) {
		bool tryVgaRomPost = false;
		void* settingsHandle = load_driver_settings("matrox.settings");
		if (settingsHandle != NULL) {
			tryVgaRomPost = get_driver_boolean_parameter(settingsHandle,
				"tryVgaRomPost", false, false);
			unload_driver_settings(settingsHandle);
		}

		if (tryVgaRomPost) {
			vga_rom_post_module_info* vgaRomPost;
			status_t vgaRomPostStatus = get_module(B_VGA_ROM_POST_MODULE_NAME,
				(module_info**)&vgaRomPost);
			if (vgaRomPostStatus != B_OK) {
				dprintf("matrox: vga_rom_post module not available "
					"(status=0x%" B_PRIx32 "), skipping emulated VBIOS "
					"POST\n", vgaRomPostStatus);
			} else {
				edid1_raw emulatedEdid;
				status_t edidStatus = vgaRomPost->get_edid(di->pcii.bus,
					di->pcii.device, di->pcii.function, &emulatedEdid);
				dprintf("matrox: vga_rom_post entry point ran (EDID query "
					"status=0x%" B_PRIx32 ")\n", edidStatus);
				if (edidStatus == B_OK) {
					// vga_rom_post_get_edid() already validates the
					// header itself before ever returning B_OK. Only
					// block 0 is available, so don't let edid_decode()
					// read past it.
					emulatedEdid.num_sections = 0;
					edid_decode(&si->edid_info, &emulatedEdid);
					si->has_edid = true;
				}
				put_module(B_VGA_ROM_POST_MODULE_NAME);
			}
		}
	}

	/* map the device */
	dprintf("matrox: TRACE: before map_device()\n");
	result = map_device(di);
	dprintf("matrox: TRACE: after map_device() -> result=%" B_PRId32 "\n",
		result);
	if (result < 0) {
		goto free_shared;
	}

	/* we will be returning OK status for sure now */
	result = B_OK;

	/* disable and clear any pending interrupts */
	dprintf("matrox: TRACE: before disable_vbi()\n");
	disable_vbi(di->regs);
	dprintf("matrox: TRACE: after disable_vbi()\n");

	/* preset we can't use INT related functions */
	si->ps.int_assigned = false;

	/* create a semaphore for vertical blank management */
	dprintf("matrox: TRACE: before create_sem(vblank)\n");
	si->vblank = create_sem(0, di->name);
	dprintf("matrox: TRACE: after create_sem(vblank) -> %" B_PRId32 "\n",
		si->vblank);
	if (si->vblank < 0) {
		goto mark_as_open;
	}

	/* change the owner of the semaphores to the opener's team */
	/* this is required because apps can't aquire kernel semaphores */
	thid = find_thread(NULL);
	get_thread_info(thid, &thinfo);
	set_sem_owner(si->vblank, thinfo.team);

	/* If there is a valid interrupt line assigned then set up interrupts */
	if ((di->pcii.u.h0.interrupt_pin == 0x00) ||
	    (di->pcii.u.h0.interrupt_line == 0xff) || /* no IRQ assigned */
	    (di->pcii.u.h0.interrupt_line <= 0x02))   /* system IRQ assigned */
	{
		/* delete the semaphore as it won't be used */
		si->vblank = -1;
	}
	else
	{
		/* otherwise install our interrupt handler */
		dprintf("matrox: TRACE: before install_io_interrupt_handler()\n");
		result = install_io_interrupt_handler(di->pcii.u.h0.interrupt_line, gx00_interrupt, (void *)di, 0);
		dprintf("matrox: TRACE: after install_io_interrupt_handler() -> result=%"
			B_PRId32 "\n", result);
		/* bail if we couldn't install the handler */
		if (result != B_OK)
		{
			/* delete the semaphore as it won't be used */
			delete_sem(si->vblank);
			si->vblank = -1;
		}
		else
		{
			/* inform accelerant(s) we can use INT related functions */
			si->ps.int_assigned = true;
		}
	}

mark_as_open:
	dprintf("matrox: TRACE: mark_as_open\n");
	/* mark the device open */
	di->is_open++;

	/* send the cookie to the opener (safe copy to user space) */
	{
		void *kdi = di;
		status_t um = user_memcpy(cookie, &kdi, sizeof(kdi));
		if (um != B_OK) {
			/* fallback: if user_memcpy failed, assume cookie is kernel pointer and store directly */
			*(void **)cookie = kdi;
		}
	}

	goto done;


free_shared:
	/* clean up our shared area */
	delete_area(di->shared_area);
	di->shared_area = -1;
	di->si = NULL;

done:
	/* end of critical section */
	dprintf("matrox: TRACE: done label, result=%" B_PRId32 "\n", result);

#ifdef IS_PIRATI_BUILD
	/* draw_matrox_logo_safe() calls the shared draw_logo()
	 * (headers/private/graphics/common/draw_logo.h), which handles the
	 * multi-GPU ownership check and animation itself.
	 */
	if (enable_logo && result == B_OK && bi != NULL) {
		dprintf("matrox: TRACE: before draw_matrox_logo_safe()\n");
		draw_matrox_logo_safe(di, bi);
		dprintf("matrox: TRACE: after draw_matrox_logo_safe()\n");
	}
#endif

	RELEASE_BEN(pd->kernel);

	dprintf("matrox: TRACE: open_hook() leave, result=%" B_PRId32 "\n", result);
	/* all done, return the status */
	return result;
}

/* ----------
	read_hook - does nothing, gracefully
----- */
static status_t
read_hook (void* dev, off_t pos, void* buf, size_t* len)
{
	*len = 0;
	return B_NOT_ALLOWED;
}


/* ----------
	write_hook - does nothing, gracefully
----- */
static status_t
write_hook (void* dev, off_t pos, const void* buf, size_t* len)
{
	*len = 0;
	return B_NOT_ALLOWED;
}

/* ----------
	close_hook - does nothing, gracefully
----- */
static status_t
close_hook (void* dev)
{
	/* we don't do anything on close: there might be dup'd fd */
	return B_NO_ERROR;
}

/* -----------
	free_hook - close down the device
----------- */
static status_t
free_hook (void* dev) {
	device_info *di = (device_info *)dev;
	shared_info	*si = di->si;
	vuint32 *regs = di->regs;

	/* lock the driver */
	AQUIRE_BEN(pd->kernel);

	/* if opened multiple times, decrement the open count and exit */
	if (di->is_open > 1)
		goto unlock_and_exit;

	/* disable and clear any pending interrupts */
	disable_vbi(regs);

	if (si->ps.int_assigned)
	{
		/* remove interrupt handler */
		remove_io_interrupt_handler(di->pcii.u.h0.interrupt_line, gx00_interrupt, di);

		/* delete the semaphores, ignoring any errors ('cause the owning team may have died on us) */
		delete_sem(si->vblank);
		si->vblank = -1;
	}

	/* free regs and framebuffer areas */
	unmap_device(di);

	/* clean up our shared area */
	delete_area(di->shared_area);
	di->shared_area = -1;
	di->si = NULL;

unlock_and_exit:
	/* mark the device available */
	di->is_open--;
	/* unlock the driver */
	RELEASE_BEN(pd->kernel);
	/* all done */
	return B_OK;
}

/* -----------
	control_hook - where the real work is done
----------- */
static status_t
control_hook (void* dev, uint32 msg, void *buf, size_t len) {
	device_info *di = (device_info *)dev;
	status_t result = B_DEV_INVALID_IOCTL;

	switch (msg) {
		/* the only PUBLIC ioctl */
		case B_GET_ACCELERANT_SIGNATURE: {
			if (user_strlcpy((char*)buf, current_settings.accelerant,
				B_FILE_NAME_LENGTH) < B_OK) {
				return B_BAD_ADDRESS;
			}
			result = B_OK;
		} break;

		/* PRIVATE ioctl from here on */
		case GX00_GET_PRIVATE_DATA: {
			gx00_get_private_data gpd;
			if (user_memcpy(&gpd, buf, sizeof(gx00_get_private_data)) < B_OK)
				return B_BAD_ADDRESS;
			if (gpd.magic == GX00_PRIVATE_DATA_MAGIC) {
				gpd.shared_info_area = di->shared_area;
				result = user_memcpy(buf, &gpd, sizeof(gx00_get_private_data));
			}
		} break;
		case GX00_GET_PCI: {
			gx00_get_set_pci gsp;
			if (user_memcpy(&gsp, buf, sizeof(gx00_get_set_pci)) < B_OK)
				return B_BAD_ADDRESS;
			if (gsp.magic == GX00_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);
				gsp.value = get_pci(gsp.offset, gsp.size);
				result = user_memcpy(buf, &gsp, sizeof(gx00_get_set_pci));
			}
		} break;
		case GX00_SET_PCI: {
			gx00_get_set_pci gsp;
			if (user_memcpy(&gsp, buf, sizeof(gx00_get_set_pci)) < B_OK)
				return B_BAD_ADDRESS;
			if (gsp.magic == GX00_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);
				set_pci(gsp.offset, gsp.size, gsp.value);
				result = B_OK;
			}
		} break;
		case GX00_DEVICE_NAME: { // apsed
			gx00_device_name dn;
			if (user_memcpy(&dn, buf, sizeof(gx00_device_name)) < B_OK)
				return B_BAD_ADDRESS;
			if (dn.magic == GX00_PRIVATE_DATA_MAGIC) {
				if (user_strlcpy(dn.name, di->name, B_OS_NAME_LENGTH) < B_OK)
					return B_BAD_ADDRESS;
				result = B_OK;
			}
		} break;
		case GX00_RUN_INTERRUPTS: {
			gx00_set_bool_state ri;
			if (user_memcpy(&ri, buf, sizeof(gx00_set_bool_state)) < B_OK)
				return B_BAD_ADDRESS;
			if (ri.magic == GX00_PRIVATE_DATA_MAGIC) {
				vuint32 *regs = di->regs;
				if (ri.do_it) {
					enable_vbi(regs);
				} else {
					disable_vbi(regs);
				}
				result = B_OK;
			}
		} break;
#ifdef __HAIKU__
		case GX00_GET_EDID: {
			gx00_get_edid ged;
			if (user_memcpy(&ged, buf, sizeof(gx00_get_edid)) < B_OK)
				return B_BAD_ADDRESS;
			if (ged.magic == GX00_PRIVATE_DATA_MAGIC) {
				/* Multi-GPU: GetEdidFromBIOS() issues a real int10h BIOS
				 * call through the kernel's BIOS module/emulator. That is
				 * only ever safe for the card the boot loader/firmware
				 * actually POSTed in real mode -- the same ownership gate
				 * already used for the VESA_EDID_BOOT_INFO fallback in
				 * open_hook(), just missing here. A secondary card that
				 * was never POSTed has no valid real-mode BIOS environment
				 * to call into; doing so anyway hung boot on real hardware
				 * (confirmed: card works standalone/primary, hangs right
				 * after this ioctl fires when used as a secondary). */
				if (!boot_framebuffer_belongs_to_this_device(&di->pcii)) {
					result = B_NOT_SUPPORTED;
					break;
				}

				edid1_raw rawEdid;
				status_t status = GetEdidFromBIOS(&rawEdid);
				if (status == B_OK) {
					memcpy(&ged.raw_edid, &rawEdid, sizeof(rawEdid));
					if (user_memcpy(buf, &ged, sizeof(gx00_get_edid)) < B_OK)
						return B_BAD_ADDRESS;
				}
				result = status;
			}
		} break;
#endif

		/* Multi-GPU: whether this device owns the boot loader's
		 * FRAME_BUFFER_BOOT_INFO (see boot_primary_ownership.h). Only the
		 * kernel driver can call get_boot_item(), so the accelerant asks
		 * via this ioctl. Returns a single bool, no magic-wrapped struct
		 * (same wire shape as every other driver's *_IS_BOOT_PRIMARY). */
		case GX00_IS_BOOT_PRIMARY: {
			bool isPrimary;
			if (len != sizeof(bool))
				return B_BAD_DATA;
			isPrimary = boot_framebuffer_belongs_to_this_device(&di->pcii);
			result = user_memcpy(buf, &isPrimary, sizeof(bool));
		} break;
	}
	return result;
}

