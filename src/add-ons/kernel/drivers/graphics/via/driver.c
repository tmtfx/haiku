/*
	Copyright 1999, Be Incorporated.   All Rights Reserved.
	This file may be used under the terms of the Be Sample Code License.

	Other authors:
	Mark Watson;
	Rudolf Cornelissen 3/2002-1/2016;
	Fabio Tomat 2026.

	Portions based on the OpenChrome Project (https://www.freedesktop.org/wiki/Openchrome):
	Copyright 2005-2016 The OpenChrome Project
	Copyright 2004-2005 The Unichrome Project
	Copyright 1998-2003 VIA Technologies, Inc.
	Copyright 2001-2003 S3 Graphics, Inc.
	Authors: Kevin Brace, James Simmons, Xavier Bachelot, Thomas Hellström, Luc Verhaegen
*/

/* standard kernel driver stuff */
#include <KernelExport.h>
#include <ISA.h>
#include <PCI.h>
#include <OS.h>
#include <directories.h>
#include <driver_settings.h>
#include <malloc.h>
#include <stdlib.h> // for strtoXX
#include "AGP.h"

#include <boot_item.h>
#include <frame_buffer_console.h>
#include <boot_primary_ownership.h>
#include <edid_override.h>
#include <vga_rom_post.h>
#ifdef __HAIKU__
// <drivers/bios.h> refers to "bios_regs" without the "struct" keyword in
// its own bios_module_info::interrupt member (fine in C++, invalid in
// this plain C file) -- pre-declare it so the header's own internal use
// resolves before this file goes on to use the type itself. Same
// workaround already applied in matrox/driver.c.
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
#include "macros.h"

#define get_pci(o, s) (*pci_bus->read_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s))
#define set_pci(o, s, v) (*pci_bus->write_pci_config)(pcii->bus, pcii->device, pcii->function, (o), (s), (v))

#define MAX_DEVICES	  8

#define DEVICE_FORMAT "%04x_%04x_%02x%02x%02x" // apsed

#define VESA_EDID_BOOT_INFO "vesa_edid/v1"

#define LOG_PREFIX "[VIA Graphics] "
bool enableDebug = false;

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
static void probe_devices(void);
static int32 eng_interrupt(void *data);

static DeviceData		*pd;
static isa_module_info	*isa_bus = NULL;
static pci_module_info	*pci_bus = NULL;
static agp_gart_module_info *agp_bus = NULL;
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

#define VENDOR_ID_VIA	0x1106 /* Via */

static uint16 via_device_list[] = {
	0x3022, /* CLE266 (CLE3022) */
	0x3122, /* CLE266 (CLE3122) */
	0x3205, /* KM400 / KN400 (VT3205) */
	0x7205, /* KM400 / KN400 / P4M800 (VT7205) */
	0x3108, /* K8M800 / K8N800 (VT3204) */
	0x3118, /* PM800 / PN800 / PM880 (VT3259) */
	0x3344, /* P4M800 Pro / VN800 / CN700 (VT3314) */
	0x3157, /* CX700 / VX700 (VT3324) */
	0x3225, /* CN750 (VT3293) */
	0x3343, /* P4M890 / VN890 / CN800 (VT3327) */
	0x3230, /* K8M890 / K8N890 (VT3336) */
	0x3371, /* P4M900 / VN896 / CN896 (VT3364) */
	0x1122, /* VX800 / VX820 Chrome9 HC3 (VT3353) */
	0x5122, /* VX855 / VX875 Chrome9 HCM (VT3409) */
	0x7122, /* VX900 Chrome9 HD (VT3410) */
	0
};

static struct {
	uint16	vendor;
	uint16	*devices;
} SupportedDevices[] = {
	{VENDOR_ID_VIA, via_device_list},
	{0x0000, NULL}
};

static settings current_settings = { // see comments in skel.settings
	// for driver
	DRIVER_PREFIX ".accelerant",
	false,	  // dumprom
	// for accelerant
	0x00000000, // logmask
	0,		  // memory
	true,	   // usebios
	true,	   // hardcursor
	false,		// switchhead
	false,		// force_pci
	false,		// unhide_fw
	true,		// pgm_panel
};

static void dumprom (void *rom, uint32 size)
{
	int fd;
	uint32 cnt;

	fd = open (kUserDirectory "/" DRIVER_PREFIX ".rom",
		O_WRONLY | O_CREAT, 0666);
	if (fd < 0) return;

	/* apparantly max. 32kb may be written at once;
	 * the ROM size is a multiple of that anyway. */
	for (cnt = 0; (cnt < size); cnt += 32768)
		write (fd, ((void *)(((uint8 *)rom) + cnt)), 32768);
	close (fd);
}

/* return 1 if vblank interrupt has occured */
static int caused_vbi(vuint32 * regs)
{
//	return (ENG_REG32(RG32_CRTC_INTS) & 0x00000001);
return 0;
}

/* clear the vblank interrupt */
static void clear_vbi(vuint32 * regs)
{
//	ENG_REG32(RG32_CRTC_INTS) = 0x00000001;
}

static void enable_vbi(vuint32 * regs)
{
	/* clear the vblank interrupt */
//	ENG_REG32(RG32_CRTC_INTS) = 0x00000001;
	/* enable interrupt source vblank */
//	ENG_REG32(RG32_CRTC_INTE) |= 0x00000001;
	/* enable interrupt system hardware (b0-1) */
//	ENG_REG32(RG32_MAIN_INTE) = 0x00000001;
}

static void disable_vbi(vuint32 * regs)
{
	/* disable interrupt source vblank */
//	ENG_REG32(RG32_CRTC_INTE) &= 0xfffffffe;
	/* clear the vblank interrupt */
//	ENG_REG32(RG32_CRTC_INTS) = 0x00000001;
	/* disable interrupt system hardware (b0-1) */
//	ENG_REG32(RG32_MAIN_INTE) = 0x00000000;
}

/*
	init_hardware() - Returns B_OK if one is
	found, otherwise returns B_ERROR so the driver will be unloaded.
*/
status_t
init_hardware(void) {
	if (enableDebug) dprintf(LOG_PREFIX "init_hardware: starting VIA Graphics hardware check...\n");
	long		pci_index = 0;
	pci_info	pcii;
	bool		found_one = false;

	/* choke if we can't find the PCI bus */
	if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK){
		if (enableDebug) dprintf(LOG_PREFIX "init_hardware: ERROR - unable to access PCI bus module!\n");
		return B_ERROR;
	}

	/* choke if we can't find the ISA bus */
	if (get_module(B_ISA_MODULE_NAME, (module_info **)&isa_bus) != B_OK)
	{
		if (enableDebug) dprintf(LOG_PREFIX "init_hardware: ERROR - unable to access ISA bus module!\n");
		put_module(B_PCI_MODULE_NAME);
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
						if (enableDebug) dprintf(LOG_PREFIX "init_hardware: FOUND compatible VIA GPU! Vendor=0x%04x, Device=0x%04x [Bus %d, Dev %d, Func %d]\n",
								pcii.vendor_id, pcii.device_id, pcii.bus, pcii.device, pcii.function);
						found_one = true;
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
	// AGGIUNTO QUESTO:
	put_module(B_ISA_MODULE_NAME);
	
	if (!found_one)
		if (enableDebug) dprintf(LOG_PREFIX "init_hardware: NO compatible VIA graphics hardware detected on system.\n");
	return (found_one ? B_OK : B_ERROR);
}

status_t
init_driver(void) {
	void *settings_handle;
	if (enableDebug) dprintf(LOG_PREFIX "init_driver: initializing kernel driver...\n");

	// get driver/accelerant settings, apsed
	settings_handle  = load_driver_settings (DRIVER_PREFIX ".settings");
	if (settings_handle != NULL) {
		const char *item;
		char	   *end;
		uint32	  value;
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: loading driver settings file...\n");

		// for driver
		item = get_driver_parameter (settings_handle, "accelerant", "", "");
		if ((strlen (item) > 0) && (strlen (item) < sizeof (current_settings.accelerant) - 1)) {
			strcpy (current_settings.accelerant, item);
			if (enableDebug) dprintf(LOG_PREFIX "settings: override accelerant = %s\n", current_settings.accelerant);
		}
		current_settings.dumprom = get_driver_boolean_parameter (settings_handle, "dumprom", false, false);
		if (enableDebug) dprintf(LOG_PREFIX "settings: dumprom = %s\n", current_settings.dumprom ? "true" : "false");

		// for accelerant
		item = get_driver_parameter (settings_handle, "logmask", "0x00000000", "0x00000000");
		value = strtoul (item, &end, 0);
		if (*end == '\0') current_settings.logmask = value;

		item = get_driver_parameter (settings_handle, "memory", "0", "0");
		value = strtoul (item, &end, 0);
		if (*end == '\0') current_settings.memory = value;

		current_settings.hardcursor = get_driver_boolean_parameter (settings_handle, "hardcursor", true, true);
		current_settings.usebios = get_driver_boolean_parameter (settings_handle, "usebios", false, false);
		current_settings.switchhead = get_driver_boolean_parameter (settings_handle, "switchhead", false, false);
		current_settings.force_pci = get_driver_boolean_parameter (settings_handle, "force_pci", false, false);
		current_settings.unhide_fw = get_driver_boolean_parameter (settings_handle, "unhide_fw", false, false);
		current_settings.pgm_panel = get_driver_boolean_parameter (settings_handle, "pgm_panel", false, false);

		unload_driver_settings (settings_handle);
	}

	/* get a handle for the pci bus */
	if (get_module(B_PCI_MODULE_NAME, (module_info **)&pci_bus) != B_OK){
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: ERROR - failed to acquire PCI bus module handle!\n");
		return B_ERROR;
	}

	/* get a handle for the isa bus */
	if (get_module(B_ISA_MODULE_NAME, (module_info **)&isa_bus) != B_OK)
	{
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: ERROR - failed to acquire ISA bus module handle!\n");
		put_module(B_PCI_MODULE_NAME);
		return B_ERROR;
	}

	/* get a handle for the agp bus if it exists */
	//get_module(B_AGP_GART_MODULE_NAME, (module_info **)&agp_bus);
	if (get_module(B_AGP_GART_MODULE_NAME, (module_info **)&agp_bus) == B_OK){
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: AGP GART bus module successfully loaded.\n");
	} else {
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: AGP GART bus module unavailable (PCI/PCIe mode fallback).\n");
	}

	/* driver private data */
	pd = (DeviceData *)calloc(1, sizeof(DeviceData));
	if (!pd) {
		if (enableDebug) dprintf(LOG_PREFIX "init_driver: ERROR - failed to allocate memory for DeviceData!\n");
		if (agp_bus)
			put_module(B_AGP_GART_MODULE_NAME);
		put_module(B_ISA_MODULE_NAME);
		put_module(B_PCI_MODULE_NAME);
		return B_ERROR;
	}
	/* initialize the benaphore */
	INIT_BEN(pd->kernel);
	/* find all of our supported devices */
	probe_devices();
	if (enableDebug) dprintf(LOG_PREFIX "init_driver: completed successfully. %" B_PRIu32 " device(s) ready.\n", pd->count);
	return B_OK;
}

const char **
publish_devices(void) {
	/* return the list of supported devices */
	if (enableDebug) dprintf(LOG_PREFIX "publish_devices: publishing devfs paths...\n");
	return (const char **)pd->device_names;
}

device_hooks *
find_device(const char *name) {
	int index = 0;
	if (enableDebug) dprintf(LOG_PREFIX "find_device: searching hook for device name = %s\n", name);
	while (pd->device_names[index]) {
		if (strcmp(name, pd->device_names[index]) == 0)
			return &graphics_device_hooks;
		index++;
	}
	if (enableDebug) dprintf(LOG_PREFIX "find_device: device %s not managed by this driver.\n", name);
	return NULL;

}

void uninit_driver(void) {
	if (enableDebug) dprintf(LOG_PREFIX "uninit_driver: shutting down kernel driver...\n");
	/* free the driver data */
	DELETE_BEN(pd->kernel);
	free(pd);
	pd = NULL;

	/* put the pci module away */
	put_module(B_PCI_MODULE_NAME);
	put_module(B_ISA_MODULE_NAME);

	/* put the agp module away if it's there */
	if (agp_bus)
		put_module(B_AGP_GART_MODULE_NAME);
	if (enableDebug) dprintf(LOG_PREFIX "uninit_driver: driver modules released successfully.\n");
}

/* Probe video RAM from VIA host bridge / DRAM controller PCI registers (OpenChrome logic) */
static uint32 probe_vram(device_info *di)
{
	uint32 detectedVideoRAM = 0;
	uint16 hostBridgeVendorID, hostBridgeDeviceID;
	uint8 videoRAM = 0;
	
	if (enableDebug) dprintf(LOG_PREFIX "probe_vram: querying Host Bridge / DRAM Controller PCI configuration...\n");

	hostBridgeVendorID = (*pci_bus->read_pci_config)(0, 0, 0, PCI_vendor_id, 2);
	if (hostBridgeVendorID != VENDOR_ID_VIA){
		if (enableDebug) dprintf(LOG_PREFIX "probe_vram: Host Bridge Vendor ID 0x%04x is NOT VIA (0x1106)!\n", hostBridgeVendorID);
		return 0;
	}

	hostBridgeDeviceID = (*pci_bus->read_pci_config)(0, 0, 0, PCI_device_id, 2);
	if (enableDebug) dprintf(LOG_PREFIX "probe_vram: Host Bridge Device ID = 0x%04x\n", hostBridgeDeviceID);

	switch (hostBridgeDeviceID) {
	case 0x3123: /* CLE266 */
	case 0x3205: /* KM400 */
		videoRAM = (*pci_bus->read_pci_config)(0, 0, 0, 0xE1, 1);
		detectedVideoRAM = (1 << ((videoRAM & 0x70) >> 4)) * 1024 * 1024;
		if (enableDebug) dprintf(LOG_PREFIX "probe_vram: CLE266/KM400 Host Bridge reg 0xE1=0x%02x -> Detected VRAM = %" B_PRIu32 " MB\n",
			videoRAM, detectedVideoRAM / (1024 * 1024));
		break;
	case 0x0296: /* P4M800 */
	case 0x0314: /* P4M800 Pro */
	case 0x0259: /* PM800 */
	case 0x0204: /* K8M800 */
		videoRAM = (*pci_bus->read_pci_config)(0, 0, 3, 0xA1, 1);
		detectedVideoRAM = (1 << ((videoRAM & 0x70) >> 4)) * 1024 * 1024;
		if (enableDebug) dprintf(LOG_PREFIX "probe_vram: K8M800/PM800/P4M800 Host Bridge [0,0,3] reg 0xA1=0x%02x -> Detected VRAM = %" B_PRIu32 " MB\n",
			videoRAM, detectedVideoRAM / (1024 * 1024));
		break;
	case 0x0324: /* CX700 */
	case 0x0327: /* P4M890 */
	case 0x0336: /* K8M890 */
	case 0x0364: /* P4M900 */
	case 0x0353: /* VX800 */
	case 0x0409: /* VX855 */
	case 0x0410: /* VX900 */
		videoRAM = (*pci_bus->read_pci_config)(0, 0, 3, 0xA1, 1);
		detectedVideoRAM = (1 << ((videoRAM & 0x70) >> 4)) * 4 * 1024 * 1024;
		if (enableDebug) dprintf(LOG_PREFIX "probe_vram: Modern VIA Host Bridge [0,0,3] reg 0xA1=0x%02x -> Detected VRAM = %" B_PRIu32 " MB\n",
			videoRAM, detectedVideoRAM / (1024 * 1024));
		break;
	default:
		/* Fallback for VX900 / VX855 / VX800 if host bridge device ID differs: check DRAM controller directly */
		if (enableDebug) dprintf(LOG_PREFIX "probe_vram: Unknown Host Bridge ID 0x%04x. Trying direct DRAM controller fallback...\n", hostBridgeDeviceID);
		if (di->pcii.device_id == 0x7122 || di->pcii.device_id == 0x5122 || di->pcii.device_id == 0x1122) {
			videoRAM = (*pci_bus->read_pci_config)(0, 0, 3, 0xA1, 1);
			if (videoRAM != 0 && videoRAM != 0xFF) {
				detectedVideoRAM = (1 << ((videoRAM & 0x70) >> 4)) * 4 * 1024 * 1024;
				if (enableDebug) dprintf(LOG_PREFIX "probe_vram: Fallback read reg 0xA1=0x%02x -> Detected VRAM = %" B_PRIu32 " MB\n", videoRAM, detectedVideoRAM / (1024 * 1024));
			}
		}
		break;
	}
	return detectedVideoRAM;
}

#ifdef __HAIKU__

static status_t
GetEdidFromBIOS(edid1_raw* edidRaw)
{
	// Get the EDID info from the video BIOS, and return B_OK if successful.
	// Generic VBE/VESA DDC-via-BIOS service (int 10h, function 4f15h) --
	// nothing VIA-specific in here, same approach as s3/matrox's own
	// GetEdidFromBIOS().

#define ADDRESS_SEGMENT(address) ((addr_t)(address) >> 4)
#define ADDRESS_OFFSET(address) ((addr_t)(address) & 0xf)

	struct bios_module_info* biosModule;
	status_t status = get_module(B_BIOS_MODULE_NAME, (module_info**)&biosModule);
	if (status != B_OK)
		return status;

	bios_state* state;
	status = biosModule->prepare(&state);
	if (status != B_OK) {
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

#undef ADDRESS_SEGMENT
#undef ADDRESS_OFFSET
}

#endif	// __HAIKU__

static status_t map_device(device_info *di)
{
	char buffer[B_OS_NAME_LENGTH]; /*memory for device name*/
	shared_info *si = di->si;
	uint32	tmpUlong;
	pci_info *pcii = &(di->pcii);
	system_info sysinfo;

	/*storage for the physical to virtual table (used for dma buffer)*/
//	physical_entry physical_memory[2];
//	#define G400_DMA_BUFFER_SIZE 1024*1024

	/* variables for making copy of ROM */
	uint8* rom_temp;
	area_id rom_area;

	/* On VIA VX900 (0x7122), framebuffer is BAR 2; on earlier chips it is BAR 0. Registers are BAR 1. */
	int registers = 1;
	int frame_buffer = (di->pcii.device_id == 0x7122) ? 2 : 0;
//	int pseudo_dma = 2;

	if (enableDebug) dprintf(LOG_PREFIX "map_device: mapping PCI resources for Device 0x%04x...\n", di->pcii.device_id);
	if (enableDebug) dprintf(LOG_PREFIX "map_device: selected BAR assignments -> Framebuffer BAR=%d, Registers BAR=%d\n", frame_buffer, registers);

	/* enable memory mapped IO, disable VGA I/O - this is defined in the PCI standard */
	tmpUlong = get_pci(PCI_command, 2);
	if (enableDebug) dprintf(LOG_PREFIX "map_device: current PCI_command register = 0x%04" B_PRIx32 "\n", tmpUlong);
	/* enable PCI access */
	tmpUlong |= PCI_command_memory;
	/* enable busmastering */
	tmpUlong |= PCI_command_master;
	/* disable ISA I/O access */
	tmpUlong &= ~PCI_command_io;
	set_pci(PCI_command, 2, tmpUlong);
	if (enableDebug) dprintf(LOG_PREFIX "map_device: updated PCI_command register = 0x%04" B_PRIx32 "\n", get_pci(PCI_command, 2));

 	/*work out which version of BeOS is running*/
 	get_system_info(&sysinfo);
 	if (0)//sysinfo.kernel_build_date[0]=='J')/*FIXME - better ID version*/
 	{
 		si->use_clone_bugfix = 1;
 	}
 	else
 	{
 		si->use_clone_bugfix = 0;
 	}

	/* work out a name for the register mapping */
	sprintf(buffer, DEVICE_FORMAT " regs",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);
		
	/* remove this after debug */
	phys_addr_t regs_pci = di->pcii.u.h0.base_registers_pci[registers];
	size_t regs_size = di->pcii.u.h0.base_register_sizes[registers];
	if (enableDebug) dprintf(LOG_PREFIX "map_device: Registers BAR physical address = 0x%" B_PRIx64 ", Size = %" B_PRIuSIZE " bytes\n",
		(uint64)regs_pci, regs_size);
	/* *********************** */
	
	/* get a virtual memory address for the registers*/
	si->regs_area = map_physical_memory(
		buffer,
		di->pcii.u.h0.base_registers_pci[registers],
		di->pcii.u.h0.base_register_sizes[registers],
		B_ANY_KERNEL_ADDRESS,
		B_CLONEABLE_AREA | (si->use_clone_bugfix ? B_READ_AREA|B_WRITE_AREA : B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA),
		(void **)&(di->regs));
 	si->clone_bugfix_regs = (uint32 *) di->regs;

	/* if mapping registers to vmem failed then pass on error */
	if (si->regs_area < 0) {
		if (enableDebug) dprintf(LOG_PREFIX "map_device: ERROR - failed to map registers physical memory! Area error = %" B_PRId32 "\n", si->regs_area);
		return si->regs_area;
	}
	if (enableDebug) dprintf(LOG_PREFIX "map_device: Registers mapped successfully to kernel virt addr %p (Area ID = %" B_PRId32 ")\n",
		di->regs, si->regs_area);

	/* work out a name for the ROM mapping*/
	sprintf(buffer, DEVICE_FORMAT " rom",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);

	/* get ROM memory mapped base adress - this is defined in the PCI standard */
	tmpUlong = get_pci(PCI_rom_base, 4);
	if (enableDebug) dprintf(LOG_PREFIX "map_device: PCI ROM Base Config Register = 0x%08" B_PRIx32 "\n", tmpUlong);
	
	if (tmpUlong)
	{
		/* ROM was assigned an adress, so enable ROM decoding - see PCI standard */
		tmpUlong |= 0x00000001;
		set_pci(PCI_rom_base, 4, tmpUlong);
		
		if (enableDebug) dprintf(LOG_PREFIX "map_device: ROM address mapped in PCI space = 0x%08" B_PRIx32 " (Size = %" B_PRIu32 " bytes)\n",
			di->pcii.u.h0.rom_base_pci, di->pcii.u.h0.rom_size);

		rom_area = map_physical_memory(
			buffer,
			di->pcii.u.h0.rom_base_pci,
			di->pcii.u.h0.rom_size,
			B_ANY_KERNEL_ADDRESS,
			B_READ_AREA,
			(void **)&(rom_temp)
		);

		/* check if we got the BIOS signature (might fail on laptops..) */
		if (rom_temp[0]!=0x55 || rom_temp[1]!=0xaa)
		{
			if (enableDebug) dprintf(LOG_PREFIX "map_device: WARNING - ROM signature check failed (0x%02x 0x%02x != 0x55 0xAA)\n", rom_temp[0], rom_temp[1]);
			/* apparantly no ROM is mapped here */
			delete_area(rom_area);
			rom_area = -1;
			/* force using ISA legacy map as fall-back */
			tmpUlong = 0x00000000;
		} else {
			if (enableDebug) dprintf(LOG_PREFIX "map_device: Valid Video BIOS ROM signature detected at PCI address.\n");
		}
	}

	if (!tmpUlong)
	{
		/* ROM was not assigned an adress, fetch it from ISA legacy memory map! */
		if (enableDebug) dprintf(LOG_PREFIX "map_device: ROM address missing or unaligned, attempting legacy ISA C0000h fallback...\n");
		rom_area = map_physical_memory(
			buffer,
			0x000c0000,
			65536,
			B_ANY_KERNEL_ADDRESS,
			B_READ_AREA,
			(void **)&(rom_temp)
		);
	}
	
	if (rom_area >= 0) {
		if (enableDebug) dprintf(LOG_PREFIX "map_device: ROM mirror mapped at virt addr %p\n", rom_temp);
		if (current_settings.dumprom) dumprom (rom_temp, 65536);
		memcpy (si->rom_mirror, rom_temp, 65536);

		tmpUlong = get_pci(PCI_rom_base, 4);
		tmpUlong &= 0xfffffffe;
		set_pci(PCI_rom_base, 4, tmpUlong);
		delete_area(rom_area);
	} else {
		if (enableDebug) dprintf(LOG_PREFIX "map_device: WARNING - failed to read VBIOS ROM! Continuing initialization...\n");
	}

	/* if mapping ROM to vmem failed then clean up and pass on error *
	if (rom_area < 0) {
		delete_area(si->regs_area);
		si->regs_area = -1;
		return rom_area;
	}

	 * dump ROM to file if selected in skel.settings
	 * (ROM always fits in 64Kb: checked TNT1 - FX5950) *
	if (current_settings.dumprom) dumprom (rom_temp, 65536);
	 * make a copy of ROM for future reference *
	memcpy (si->rom_mirror, rom_temp, 65536);

	 * disable ROM decoding - this is defined in the PCI standard, and delete the area *
	tmpUlong = get_pci(PCI_rom_base, 4);
	tmpUlong &= 0xfffffffe;
	set_pci(PCI_rom_base, 4, tmpUlong);
	delete_area(rom_area); */

	/* work out a name for the framebuffer mapping*/
	sprintf(buffer, DEVICE_FORMAT " framebuffer",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);

	/* determine physical framebuffer address and aperture size (support 64-bit BARs) */
	phys_addr_t fb_pci = di->pcii.u.h0.base_registers_pci[frame_buffer];
	size_t fb_size = di->pcii.u.h0.base_register_sizes[frame_buffer];
	if ((di->pcii.u.h0.base_register_flags[frame_buffer] & PCI_address_type) == PCI_address_type_64) {
		if (enableDebug) dprintf(LOG_PREFIX "map_device: Framebuffer uses a 64-bit BAR aperture!\n");
		fb_pci |= ((uint64)di->pcii.u.h0.base_registers_pci[frame_buffer + 1] << 32);
		fb_size |= ((uint64)di->pcii.u.h0.base_register_sizes[frame_buffer + 1] << 32);
	}
	
	if (enableDebug) dprintf(LOG_PREFIX "map_device: Framebuffer BAR physical aperture = 0x%" B_PRIx64 " (Aperture Size = %" B_PRIuSIZE " MB)\n",
		(uint64)fb_pci, fb_size / (1024 * 1024));

	/* map the framebuffer into vmem, using Write Combining*/
	si->fb_area = map_physical_memory(
		buffer,
		fb_pci,
		fb_size,
		B_ANY_KERNEL_BLOCK_ADDRESS | B_WRITE_COMBINING_MEMORY,
		B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
		&(si->framebuffer));

	/*if failed with write combining try again without*/
	if (si->fb_area < 0) {
		if (enableDebug) dprintf(LOG_PREFIX "map_device: Write Combining mapping failed! Retrying without Write Combining...\n");
		si->fb_area = map_physical_memory(
			buffer,
			fb_pci,
			fb_size,
			B_ANY_KERNEL_BLOCK_ADDRESS,
			B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA,
			&(si->framebuffer));
	}

	/* if there was an error, delete our other areas and pass on error*/
	if (si->fb_area < 0)
	{
		if (enableDebug) dprintf(LOG_PREFIX "map_device: ERROR - failed to map framebuffer! Area error = %" B_PRId32 "\n", si->fb_area);
		delete_area(si->regs_area);
		si->regs_area = -1;
		return si->fb_area;
	}
	
	if (enableDebug) dprintf(LOG_PREFIX "map_device: Framebuffer mapped successfully at kernel virt addr %p (Area ID = %" B_PRId32 ")\n",
		si->framebuffer, si->fb_area);
		
//fixme: retest for card coldstart and PCI/virt_mem mapping!!
	/* remember the DMA address of the frame buffer for BDirectWindow?? purposes */
	si->framebuffer_pci = (void *)(addr_t) fb_pci;

	/* probe and store detected video RAM size */
	{
		uint32 vram = probe_vram(di);
		if (vram > 0)
			si->ps.memory_size = vram;
		else if (fb_size > 0 && fb_size <= 512 * 1024 * 1024){
			if (enableDebug) dprintf(LOG_PREFIX "map_device: VRAM register detection failed, falling back to BAR aperture size.\n");
			si->ps.memory_size = fb_size;
		}
	}
	
	if (enableDebug) dprintf(LOG_PREFIX "map_device: Final detected VRAM size assigned to accelerant = %" B_PRIu32 " MB\n",
		si->ps.memory_size / (1024 * 1024));

	// remember settings for use here and in accelerant
	si->settings = current_settings;

	/* in any case, return the result */
	return si->fb_area;
}

static void unmap_device(device_info *di) {
	shared_info *si = di->si;
	uint32	tmpUlong;
	
	if (enableDebug) dprintf(LOG_PREFIX "unmap_device: unmapping physical memory areas for device %s...\n", di->name);
	
	pci_info *pcii = &(di->pcii);

	/* disable memory mapped IO */
	tmpUlong = get_pci(PCI_command, 4);
	tmpUlong &= 0xfffffffc;
	set_pci(PCI_command, 4, tmpUlong);
	/* delete the areas */
	if (si->regs_area >= 0) {
		delete_area(si->regs_area);
		if (enableDebug) dprintf(LOG_PREFIX "unmap_device: deleted registers area %" B_PRId32 "\n", si->regs_area);
	}
	if (si->fb_area >= 0) {
		delete_area(si->fb_area);
		if (enableDebug) dprintf(LOG_PREFIX "unmap_device: deleted framebuffer area %" B_PRId32 "\n", si->fb_area);
	}
	si->regs_area = si->fb_area = -1;
	si->framebuffer = NULL;
	di->regs = NULL;
}

static void probe_devices(void) {
	uint32 pci_index = 0;
	uint32 count = 0;
	device_info *di = pd->di;
	
	if (enableDebug) dprintf(LOG_PREFIX "probe_devices: scanning PCI bus for supported devices...\n");

	/* while there are more pci devices */
	while ((count < MAX_DEVICES) && ((*pci_bus->get_nth_pci_info)(pci_index, &(di->pcii)) == B_NO_ERROR)) {
		int vendor = 0;

		/* if we match a supported vendor */
		while (SupportedDevices[vendor].vendor) {
			if (SupportedDevices[vendor].vendor == di->pcii.vendor_id) {
				uint16 *devices = SupportedDevices[vendor].devices;
				/* while there are more supported devices */
				while (*devices) {
					/* if we match a supported device */
					if (*devices == di->pcii.device_id ) {
						/* publish the device name */
						sprintf(di->name, "graphics/" DEVICE_FORMAT,
							di->pcii.vendor_id, di->pcii.device_id,
							di->pcii.bus, di->pcii.device, di->pcii.function);
						
						if (enableDebug) dprintf(LOG_PREFIX "probe_devices: Found GPU [%" B_PRIu32 "] -> Path = %s (Subsystem Vendor=0x%04x, Subsystem Device=0x%04x)\n",
								count, di->name, di->pcii.u.h0.subsystem_vendor_id, di->pcii.u.h0.subsystem_id);

						/* remember the name */
						pd->device_names[count] = di->name;
						/* mark the driver as available for R/W open */
						di->is_open = 0;
						/* mark areas as not yet created */
						di->shared_area = -1;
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
		pci_index++;
	}
	/* propagate count */
	pd->count = count;
	/* terminate list of device names with a null pointer */
	pd->device_names[pd->count] = NULL;
	if (enableDebug) dprintf(LOG_PREFIX "probe_devices: total matching devices registered = %" B_PRIu32 "\n", pd->count);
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
eng_interrupt(void *data)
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
	vuint32		*regs;
	char shared_name[B_OS_NAME_LENGTH];
	
	if (enableDebug) dprintf(LOG_PREFIX "open_hook: open request received for devfs node = %s\n", name);

	/* find the device name in the list of devices */
	/* we're never passed a name we didn't publish */
	while (pd->device_names[index] && (strcmp(name, pd->device_names[index]) != 0)) index++;

	/* for convienience */
	di = &(pd->di[index]);

	/* make sure no one else has write access to the common data */
	AQUIRE_BEN(pd->kernel);

	/* if it's already open for writing */
	if (di->is_open) {
		/* mark it open another time */
		if (enableDebug) dprintf(LOG_PREFIX "open_hook: device already open (count = %" B_PRIu32 "), incrementing open count.\n", di->is_open);
		goto mark_as_open;
	}
	/* create the shared area */
	sprintf(shared_name, DEVICE_FORMAT " shared",
		di->pcii.vendor_id, di->pcii.device_id,
		di->pcii.bus, di->pcii.device, di->pcii.function);
	if (enableDebug) dprintf(LOG_PREFIX "open_hook: creating shared area '%s' (size = %" B_PRIuSIZE " bytes)...\n",
		shared_name, (sizeof(shared_info) + (B_PAGE_SIZE - 1)) & ~(B_PAGE_SIZE - 1));
	/* create this area with NO user-space read or write permissions, to prevent accidental dammage */
	di->shared_area = create_area(shared_name, (void **)&(di->si), B_ANY_KERNEL_ADDRESS, ((sizeof(shared_info) + (B_PAGE_SIZE - 1)) & ~(B_PAGE_SIZE - 1)), B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA);
	if (di->shared_area < 0) {
		/* return the error */
		if (enableDebug) dprintf(LOG_PREFIX "open_hook: ERROR - create_area failed for shared info! Error = %" B_PRId32 "\n", di->shared_area);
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

	/* device at bus #0, device #0, function #0 holds byte value at byte-index 0xf6 */
	si->ps.chip_rev = ((*pci_bus->read_pci_config)(0, 0, 0, 0xf6, 1));
	if (enableDebug) dprintf(LOG_PREFIX "open_hook: Chip Revision reg 0xF6 = 0x%02x\n", si->ps.chip_rev);

	/* EDID override from via.settings ("edid <path>") */
	si->bypass_edid = load_edid_override("via.settings", &si->edid_info) == B_OK;
	si->has_edid = si->bypass_edid;

	if (!si->bypass_edid && boot_framebuffer_belongs_to_this_device(&di->pcii)) {
		// This card is the actual boot-primary display: the bootloader
		// may already have a decoded EDID from VESA/VBE (frame_buffer_
		// console.cpp). Multi-GPU: on a secondary card this boot item
		// belongs to whichever card the boot loader actually used, not
		// this one -- inheriting it unconditionally steals that other
		// card's monitor's EDID (confirmed on real hardware for this
		// same pattern in the ati driver). Falls through to this card's
		// own GetEdidFromBIOS() path instead.
		edid1_info* bootEdid = (edid1_info*)get_boot_item(VESA_EDID_BOOT_INFO,
			NULL);
		if (bootEdid != NULL) {
			si->edid_info = *bootEdid;
			si->bypass_edid = true;
			si->has_edid = true;
		}
	}

	// Multi-GPU: as a last resort for a secondary card with no EDID yet,
	// try waking it via an emulated VBIOS POST (vga_rom_post) -- gated by
	// both this driver's own opt-in (via.settings "tryVgaRomPost",
	// default false: not every machine needs this) and the module's own
	// global "enable" switch (vga_rom_post.settings). Run for the entry
	// point's hardware side effects regardless of whether it also
	// reports a usable EDID; GetEdidFromBIOS() (below, on demand) remains
	// the normal path.
	if (!si->has_edid && !boot_framebuffer_belongs_to_this_device(&di->pcii)) {
		bool tryVgaRomPost = false;
		void* settingsHandle = load_driver_settings("via.settings");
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
				if (enableDebug) dprintf(LOG_PREFIX "open_hook: "
					"vga_rom_post module not available (status=0x%" B_PRIx32
					"), skipping emulated VBIOS POST\n", vgaRomPostStatus);
			} else {
				edid1_raw emulatedEdid;
				status_t edidStatus = vgaRomPost->get_edid(di->pcii.bus,
					di->pcii.device, di->pcii.function, &emulatedEdid);
				if (enableDebug) dprintf(LOG_PREFIX "open_hook: "
					"vga_rom_post entry point ran (EDID query status=0x%"
					B_PRIx32 ")\n", edidStatus);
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
	result = map_device(di);
	if (result < 0){
		if (enableDebug) dprintf(LOG_PREFIX "open_hook: ERROR - map_device failed with status = %" B_PRId32 "\n", result);
		goto free_shared;
	}
	result = B_OK;

	/* create a semaphore for vertical blank management */
	si->vblank = create_sem(0, di->name);
	if (si->vblank < 0) {
		result = si->vblank;
		goto unmap;
	}

	/* change the owner of the semaphores to the opener's team */
	/* this is required because apps can't aquire kernel semaphores */
	thid = find_thread(NULL);
	get_thread_info(thid, &thinfo);
	set_sem_owner(si->vblank, thinfo.team);

	/* assign local regs pointer for SAMPLExx() macros */
	regs = di->regs;

	/* disable and clear any pending interrupts */
	disable_vbi(regs);
	
	if (enableDebug) dprintf(LOG_PREFIX "open_hook: checking IRQ configuration -> Pin=%d, Line=%d\n",
		di->pcii.u.h0.interrupt_pin, di->pcii.u.h0.interrupt_line);

	/* If there is a valid interrupt line assigned then set up interrupts */
	if ((di->pcii.u.h0.interrupt_pin == 0x00) ||
		(di->pcii.u.h0.interrupt_line == 0xff) || /* no IRQ assigned */
		(di->pcii.u.h0.interrupt_line <= 0x02))   /* system IRQ assigned */
	{
		/* we are aborting! */
		/* Note: the R4 graphics driver kit lacks this statement!! */
		//result = B_ERROR;
		/* interrupt does not exist so exit without installing our handler */
		//goto delete_the_sem;
		if (enableDebug) dprintf(LOG_PREFIX "open_hook: WARNING - No valid IRQ line assigned to GPU. Proceeding without IRQ interrupt handler.\n");
	}
	else
	{
		/* otherwise install our interrupt handler */
		result = install_io_interrupt_handler(di->pcii.u.h0.interrupt_line, eng_interrupt, (void *)di, 0);
		if (result != B_OK) {
			if (enableDebug) dprintf(LOG_PREFIX "open_hook: ERROR - install_io_interrupt_handler failed for IRQ %d! Error = %" B_PRId32 "\n",
				di->pcii.u.h0.interrupt_line, result);
			goto delete_the_sem;
		}
		if (enableDebug) dprintf(LOG_PREFIX "open_hook: IRQ interrupt handler installed successfully on line %d.\n", di->pcii.u.h0.interrupt_line);
	}

mark_as_open:
	/* mark the device open */
	di->is_open++;

	/* send the cookie to the opener */
	*cookie = di;
	if (enableDebug) dprintf(LOG_PREFIX "open_hook: open_hook completed successfully.\n");
	goto done;


delete_the_sem:
	delete_sem(si->vblank);

unmap:
	unmap_device(di);

free_shared:
	/* clean up our shared area */
	delete_area(di->shared_area);
	di->shared_area = -1;
	di->si = NULL;

done:
	/* end of critical section */
	RELEASE_BEN(pd->kernel);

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
	if (enableDebug) dprintf(LOG_PREFIX "close_hook: closing file descriptor.\n");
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
	if (enableDebug) dprintf(LOG_PREFIX "free_hook: freeing device resources...\n");

	/* lock the driver */
	AQUIRE_BEN(pd->kernel);

	/* if opened multiple times, decrement the open count and exit */
	if (di->is_open > 1){
		if (enableDebug) dprintf(LOG_PREFIX "free_hook: remaining open instances = %" B_PRIu32 "\n", di->is_open - 1);
		goto unlock_and_exit;
	}

	/* disable and clear any pending interrupts */
	disable_vbi(regs);

	/* remove interrupt handler */
	remove_io_interrupt_handler(di->pcii.u.h0.interrupt_line, eng_interrupt, di);

	/* delete the semaphores, ignoring any errors ('cause the owning team may have died on us) */
	delete_sem(si->vblank);
	si->vblank = -1;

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
	if (enableDebug) dprintf(LOG_PREFIX "free_hook: device closed and cleaned up.\n");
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
	uint32 tmpUlong;

	switch (msg) {
		/* the only PUBLIC ioctl */
		case B_GET_ACCELERANT_SIGNATURE: {
			char *sig = (char *)buf;
			if (enableDebug) dprintf(LOG_PREFIX "ioctl: B_GET_ACCELERANT_SIGNATURE -> %s\n", current_settings.accelerant);
			strcpy(sig, current_settings.accelerant);
			result = B_OK;
		} break;

		/* PRIVATE ioctl from here on */
		case ENG_GET_PRIVATE_DATA: {
			eng_get_private_data *gpd = (eng_get_private_data *)buf;
			if (gpd->magic == VIA_PRIVATE_DATA_MAGIC) {
				gpd->shared_info_area = di->shared_area;
				if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_GET_PRIVATE_DATA -> Shared Area ID = %" B_PRId32 "\n", di->shared_area);
				result = B_OK;
			} else {
                if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_GET_PRIVATE_DATA -> MAGIC MISMATCH! (0x%08" B_PRIx32 " != 0x%08x)\n", gpd->magic, VIA_PRIVATE_DATA_MAGIC);
            }
		} break;
		case ENG_GET_PCI: {
			eng_get_set_pci *gsp = (eng_get_set_pci *)buf;
			if (gsp->magic == VIA_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);
				gsp->value = get_pci(gsp->offset, gsp->size);
				result = B_OK;
			}
		} break;
		case ENG_SET_PCI: {
			eng_get_set_pci *gsp = (eng_get_set_pci *)buf;
			if (gsp->magic == VIA_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);
				set_pci(gsp->offset, gsp->size, gsp->value);
				if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_SET_PCI -> Offset 0x%04" B_PRIx32 ", Size %" B_PRIu32 ", Val 0x%08" B_PRIx32 "\n", gsp->offset, gsp->size, gsp->value);
				result = B_OK;
			}
		} break;
		case ENG_DEVICE_NAME: { // apsed
			eng_device_name *dn = (eng_device_name *)buf;
			if (dn->magic == VIA_PRIVATE_DATA_MAGIC) {
				strcpy(dn->name, di->name);
				if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_DEVICE_NAME -> %s\n", di->name);
				result = B_OK;
			}
		} break;
		case ENG_RUN_INTERRUPTS: {
			eng_set_bool_state *ri = (eng_set_bool_state *)buf;
			if (ri->magic == VIA_PRIVATE_DATA_MAGIC) {
				vuint32 *regs = di->regs;
				if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_RUN_INTERRUPTS -> state = %s\n", ri->do_it ? "ENABLE" : "DISABLE");
				if (ri->do_it) {
					enable_vbi(regs);
				} else {
					disable_vbi(regs);
				}
				result = B_OK;
			}
		} break;
		case ENG_GET_NTH_AGP_INFO: {
			eng_nth_agp_info *nai = (eng_nth_agp_info *)buf;
			if (nai->magic == VIA_PRIVATE_DATA_MAGIC) {
				nai->exist = false;
				nai->agp_bus = false;
				if (agp_bus) {
					nai->agp_bus = true;
					if ((*agp_bus->get_nth_agp_info)(nai->index, &(nai->agpi)) == B_NO_ERROR) {
						nai->exist = true;
					}
				}
				if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_GET_NTH_AGP_INFO [Index %" B_PRIu32 "] -> Exist=%s, AGPBus=%s\n",
                    nai->index, nai->exist ? "YES" : "NO", nai->agp_bus ? "YES" : "NO");
                result = B_OK;
			}
		} break;
		case ENG_ENABLE_AGP: {
			eng_cmd_agp *nca = (eng_cmd_agp *)buf;
			if (nca->magic == VIA_PRIVATE_DATA_MAGIC) {
				if (agp_bus) {
					nca->agp_bus = true;
					nca->cmd = agp_bus->set_agp_mode(nca->cmd);
					if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_ENABLE_AGP -> Mode Command = 0x%08" B_PRIx32 "\n", nca->cmd);
				} else {
					nca->agp_bus = false;
					nca->cmd = 0;
					if (enableDebug) dprintf(LOG_PREFIX "ioctl: ENG_ENABLE_AGP -> AGP bus unavailable!\n");
				}
				result = B_OK;
			}
		} break;
		case ENG_ISA_OUT: {
			eng_in_out_isa *io_isa = (eng_in_out_isa *)buf;
			if (io_isa->magic == VIA_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);

				/* lock the driver:
				 * no other graphics card may have ISA I/O enabled when we enter */
				AQUIRE_BEN(pd->kernel);

				/* enable ISA I/O access */
				tmpUlong = get_pci(PCI_command, 2);
				tmpUlong |= PCI_command_io;
				set_pci(PCI_command, 2, tmpUlong);

				if (io_isa->size == 1)
  					isa_bus->write_io_8(io_isa->adress, (uint8)io_isa->data);
   				else
   					isa_bus->write_io_16(io_isa->adress, io_isa->data);
  				result = B_OK;

				/* disable ISA I/O access */
				tmpUlong = get_pci(PCI_command, 2);
				tmpUlong &= ~PCI_command_io;
				set_pci(PCI_command, 2, tmpUlong);

				/* end of critical section */
				RELEASE_BEN(pd->kernel);
   			}
		} break;
		case ENG_ISA_IN: {
			eng_in_out_isa *io_isa = (eng_in_out_isa *)buf;
			if (io_isa->magic == VIA_PRIVATE_DATA_MAGIC) {
				pci_info *pcii = &(di->pcii);

				/* lock the driver:
				 * no other graphics card may have ISA I/O enabled when we enter */
				AQUIRE_BEN(pd->kernel);

				/* enable ISA I/O access */
				tmpUlong = get_pci(PCI_command, 2);
				tmpUlong |= PCI_command_io;
				set_pci(PCI_command, 2, tmpUlong);

				if (io_isa->size == 1)
	   				io_isa->data = isa_bus->read_io_8(io_isa->adress);
	   			else
	   				io_isa->data = isa_bus->read_io_16(io_isa->adress);
   				result = B_OK;

				/* disable ISA I/O access */
				tmpUlong = get_pci(PCI_command, 2);
				tmpUlong &= ~PCI_command_io;
				set_pci(PCI_command, 2, tmpUlong);

				/* end of critical section */
				RELEASE_BEN(pd->kernel);
   			}
		} break;

#ifdef __HAIKU__
		case ENG_GET_EDID: {
			eng_get_edid ged;
			if (user_memcpy(&ged, buf, sizeof(eng_get_edid)) < B_OK)
				return B_BAD_ADDRESS;
			if (ged.magic == VIA_PRIVATE_DATA_MAGIC) {
				edid1_raw rawEdid;
				status_t status = GetEdidFromBIOS(&rawEdid);
				if (status == B_OK) {
					memcpy(&ged.raw_edid, &rawEdid, sizeof(rawEdid));
					if (user_memcpy(buf, &ged, sizeof(eng_get_edid)) < B_OK)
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
		case ENG_IS_BOOT_PRIMARY: {
			bool isPrimary;
			if (len != sizeof(bool))
				return B_BAD_DATA;
			isPrimary = boot_framebuffer_belongs_to_this_device(&di->pcii);
			result = user_memcpy(buf, &isPrimary, sizeof(bool));
		} break;

		default:
            if (enableDebug) dprintf(LOG_PREFIX "ioctl: UNKNOWN IOCTL command received = 0x%08" B_PRIx32 "\n", msg);
            break;
	}
	return result;
}
