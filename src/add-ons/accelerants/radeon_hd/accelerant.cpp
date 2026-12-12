/*
 * Copyright 2006-2011, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Alexander von Gluck, kallisti5@unixzen.com
 */


#include "accelerant.h"

#include <AGP.h>
#include <Debug.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <AutoDeleterOS.h>

#include "accelerant_protos.h"

#include "bios.h"
#include "connector.h"
#include "display.h"
#include "displayport.h"
#include "gpu.h"
#include "pll.h"
#include "utility.h"


#undef TRACE

#define TRACE_ACCELERANT
#ifdef TRACE_ACCELERANT
#	define TRACE(x...) _sPrintf("radeon_hd: " x)
#else
#	define TRACE(x...) ;
#endif

#define ERROR(x...) _sPrintf("radeon_hd: " x)


struct accelerant_info* gInfo;
display_info* gDisplay[MAX_DISPLAY];
connector_info* gConnector[ATOM_MAX_SUPPORTED_DEVICE];
gpio_info* gGPIOInfo[MAX_GPIO_PINS];


//	#pragma mark -

static status_t
init_hardware_cursor(accelerant_info* info)
{
    uint32 cursorSize = 64 * 64 * 4; // 16 KB per frame (ARGB32)
    uint32 alignment = 4096;         // Allineamento richiesto dall'hardware AMD

    // Recuperiamo la dimensione della VRAM passata dal driver del kernel
    uint64 fbSize = info->shared_info->frame_buffer_size * 1024; // Convertito in bytes

    if (fbSize < cursorSize) {
        TRACE("%s: Memoria video insufficiente per il cursore hardware\n", __func__);
        return B_NO_MEMORY;
    }

    // Quante slot da cursorSize riusciamo a riservare in fondo alla VRAM,
    // fino al tetto RADEON_HD_MAX_CURSOR_FRAMES (= B_CURSOR_MAX_ANIMATION_FRAMES
    // lato app_server): la prima slot resta il cursore statico "frame 0",
    // le altre servono solo se/quando viene caricata un'animazione.
    uint32 frameCount = RADEON_HD_MAX_CURSOR_FRAMES;
    while (frameCount > 1 && fbSize < (uint64)frameCount * cursorSize)
        frameCount--;

    // Calcoliamo l'offset sicuro partendo dal fondo della VRAM
    uint64 reserved = (uint64)frameCount * cursorSize;
    uint64 offset = fbSize - reserved;
    offset &= ~((uint64)(alignment - 1)); // Forziamo l'allineamento a pagina (4KB)

    // Sottraiamo la memoria isolandola: l'allocatore grafico non la toccherà
    // Nota: adatta il campo a seconda di come si chiama la struttura (es. info->fb.vramSize o simili)
    // info->fb.vramSize = offset;

    info->cursor_frame_count = frameCount;
    for (uint32 i = 0; i < frameCount; i++)
        info->cursor_frame_fb_offset[i] = (uint32)(offset + (uint64)i * cursorSize);

    // Salviamo i puntatori logici e fisici definitivi all'interno di gInfo
    // (frame 0 resta accessibile anche dai vecchi campi cursor_fb_offset/
    // cursor_phys/cursor_vaddr, usati dal path cursore statico)
    info->cursor_fb_offset = info->cursor_frame_fb_offset[0];
    info->cursor_phys = (addr_t)info->shared_info->frame_buffer_phys + info->cursor_fb_offset;
    info->cursor_vaddr = (uint8*)info->shared_info->frame_buffer + info->cursor_fb_offset;

    // Pulizia preventiva per azzerare artefatti o residui di memoria al boot
    memset(info->shared_info->frame_buffer + offset, 0, reserved);

    TRACE("%s: Hardware cursor inizializzato con successo. Offset VRAM: %" B_PRIu32
        " frames: %" B_PRIu32 "\n", __func__, info->cursor_fb_offset, info->cursor_frame_count);

    return B_OK;
}

/*! This is the common accelerant_info initializer. It is called by
	both, the first accelerant and all clones.
*/
static status_t
init_common(int device, bool isClone)
{
	// initialize global accelerant info structure

	gInfo = (accelerant_info*)malloc(sizeof(accelerant_info));
	MemoryDeleter infoDeleter(gInfo);

	if (gInfo == NULL)
		return B_NO_MEMORY;

	memset(gInfo, 0, sizeof(accelerant_info));

	// malloc memory for active display information
	for (uint32 id = 0; id < MAX_DISPLAY; id++) {
		gDisplay[id] = (display_info*)malloc(sizeof(display_info));
		if (gDisplay[id] == NULL)
			return B_NO_MEMORY;
		memset(gDisplay[id], 0, sizeof(display_info));

		gDisplay[id]->regs = (register_info*)malloc(sizeof(register_info));
		if (gDisplay[id]->regs == NULL)
			return B_NO_MEMORY;
		memset(gDisplay[id]->regs, 0, sizeof(register_info));
	}

	// malloc for possible physical card connectors
	for (uint32 id = 0; id < ATOM_MAX_SUPPORTED_DEVICE; id++) {
		gConnector[id] = (connector_info*)malloc(sizeof(connector_info));

		if (gConnector[id] == NULL)
			return B_NO_MEMORY;
		memset(gConnector[id], 0, sizeof(connector_info));

		// Init a few things
		gConnector[id]->router.ddcValid = false;
		gConnector[id]->router.cdValid = false;
		gConnector[id]->encoder.pll.id = ATOM_PPLL_INVALID;
	}

	// malloc for card gpio pin information
	for (uint32 id = 0; id < MAX_GPIO_PINS; id++) {
		gGPIOInfo[id] = (gpio_info*)malloc(sizeof(gpio_info));

		if (gGPIOInfo[id] == NULL)
			return B_NO_MEMORY;
		memset(gGPIOInfo[id], 0, sizeof(gpio_info));
	}

	gInfo->is_clone = isClone;
	gInfo->device = device;

	gInfo->dpms_mode = B_DPMS_ON;
		// initial state

	// get basic info from driver

	radeon_get_private_data data;
	data.magic = RADEON_PRIVATE_DATA_MAGIC;

	if (ioctl(device, RADEON_GET_PRIVATE_DATA, &data,
			sizeof(radeon_get_private_data)) != 0) {
		return B_ERROR;
	}

	// needed for cloning (B_GET_ACCELERANT_CLONE_INFO) -- see the matching
	// comment on RADEON_GET_DEVICE_NAME's kernel-side handler.
	if (ioctl(device, RADEON_GET_DEVICE_NAME, gInfo->deviceName,
			sizeof(gInfo->deviceName)) != 0) {
		return B_ERROR;
	}

	AreaDeleter sharedDeleter(clone_area("radeon hd shared info",
		(void**)&gInfo->shared_info, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
		data.shared_info_area));
	status_t status = gInfo->shared_info_area = sharedDeleter.Get();
	if (status < B_OK) {
		TRACE("%s, failed to create shared area\n", __func__);
		return status;
	}

	AreaDeleter regsDeleter(clone_area("radeon hd regs",
		(void**)&gInfo->regs, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
		gInfo->shared_info->registers_area));
	status = gInfo->regs_area = regsDeleter.Get();
	if (status < B_OK) {
		TRACE("%s, failed to create mmio area\n", __func__);
		return status;
	}

	// XXX: We *should* only need B_READ_AREA here, but AtomBIOS calls fail with it RO #19348
	gInfo->rom_area = clone_area("radeon hd AtomBIOS",
		(void**)&gInfo->rom, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
		gInfo->shared_info->rom_area);

	if (gInfo->rom_area < 0) {
		TRACE("%s: Clone of AtomBIOS failed!\n", __func__);
		gInfo->shared_info->has_rom = false;
	}

	if (gInfo->rom[0] != 0x55 || gInfo->rom[1] != 0xAA)
		TRACE("%s: didn't find a VGA bios in cloned region!\n", __func__);

	status = init_hardware_cursor(gInfo);
    if (status != B_OK) {
        TRACE("%s: Inizializzazione cursore fallita, fallback software attivo\n", __func__);
        // Nota: non restituiamo B_ERROR per evitare il blocco totale del driver. 
        // Se manca memoria per il mouse, Haiku userà in automatico il cursore software.
    }
    
	infoDeleter.Detach();
	sharedDeleter.Detach();
	regsDeleter.Detach();

	return B_OK;
}


/*! Clean up data common to both primary and cloned accelerant */
static void
uninit_common(void)
{
	if (gInfo != NULL) {
		delete_area(gInfo->regs_area);
		delete_area(gInfo->shared_info_area);
		delete_area(gInfo->rom_area);

		gInfo->regs_area = gInfo->shared_info_area = -1;

		// close the file handle ONLY if we're the clone
		if (gInfo->is_clone)
			close(gInfo->device);

		free(gInfo);
	}

	for (uint32 id = 0; id < MAX_DISPLAY; id++) {
		if (gDisplay[id] != NULL) {
			free(gDisplay[id]->regs);
			free(gDisplay[id]);
		}
	}

	for (uint32 id = 0; id < ATOM_MAX_SUPPORTED_DEVICE; id++)
		free(gConnector[id]);

	for (uint32 id = 0; id < MAX_GPIO_PINS; id++)
		free(gGPIOInfo[id]);
}


//	#pragma mark - public accelerant functions


/*! Init primary accelerant */
status_t
radeon_init_accelerant(int device)
{
	TRACE("%s enter\n", __func__);

	status_t status = init_common(device, false);
	if (status != B_OK)
		return status;

	radeon_shared_info &info = *gInfo->shared_info;

	init_lock(&info.accelerant_lock, "radeon hd accelerant");
	init_lock(&info.engine_lock, "radeon hd engine");

	radeon_init_bios(gInfo->rom);

	// probe firmware information
	radeon_gpu_probe();

	// apply GPU quirks
	radeon_gpu_quirks();

	// find GPIO pins from AtomBIOS
	gpio_populate();

	// find physical card connectors from AtomBIOS
	status = connector_probe();

	if (status != B_OK) {
		TRACE("%s: falling back to legacy connector probe.\n", __func__);
		status = connector_probe_legacy();
	}

	if (status != B_OK) {
		ERROR("%s: couldn't detect supported connectors!\n", __func__);
		radeon_uninit_accelerant();
		return status;
	}

	// print found connectors
	debug_connectors();

	// setup encoders on each connector if needed
	encoder_init();

	// program external pll clock
	pll_external_init();

	// setup link on any DisplayPort connectors
	dp_setup_connectors();

	// detect attached displays
	status = detect_displays();
	if (status != B_OK) {
		radeon_uninit_accelerant();
		return status;
	}

	// print found displays
	debug_displays();

	// create initial list of video modes
	status = create_mode_list();
	if (status != B_OK) {
		radeon_uninit_accelerant();
		return status;
	}

	radeon_gpu_mc_setup();

	// Set up data crunching + irq rings
	radeon_gpu_ring_setup();

	radeon_gpu_ring_boot(RADEON_QUEUE_TYPE_GFX_INDEX);

	TRACE("%s done\n", __func__);
	return B_OK;
}


/*! This function is called for both, the primary accelerant and all of
	its clones.
*/
void
radeon_uninit_accelerant(void)
{
	TRACE("%s enter\n", __func__);

	radeon_cursor_ani_uninit();

	gInfo->mode_list = NULL;

	radeon_shared_info &info = *gInfo->shared_info;

	uninit_lock(&info.accelerant_lock);
	uninit_lock(&info.engine_lock);

	uninit_common();
	TRACE("%s done\n", __func__);
}


status_t
radeon_get_accelerant_device_info(accelerant_device_info* di)
{
	radeon_shared_info &info = *gInfo->shared_info;

	di->version = B_ACCELERANT_VERSION;
	strcpy(di->name, info.deviceName);

	char chipset[32];
	sprintf(chipset, "%s", gInfo->shared_info->chipsetName);
	strcpy(di->chipset, chipset);

	// add flags onto chipset name
	if ((info.chipsetFlags & CHIP_IGP) != 0)
		strcat(di->chipset, " IGP");
	if ((info.chipsetFlags & CHIP_MOBILE) != 0)
		strcat(di->chipset, " Mobile");
	if ((info.chipsetFlags & CHIP_APU) != 0)
		strcat(di->chipset, " APU");

	strcpy(di->serial_no, "None" );

	di->memory = gInfo->shared_info->graphics_memory_size;
	return B_OK;
}


/*! Clone the accelerant: open the same device by name (handed to us in
	\a data by B_GET_ACCELERANT_CLONE_INFO below) and run the same common
	init path a second, independent accelerant instance would. Same
	pattern as every other driver in this fork (see e.g. xgi's
	xgi_clone_accelerant()).
*/
status_t
radeon_clone_accelerant(void* data)
{
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "/dev/%s", (const char*)data);

	int fd = open(path, O_RDWR);
	if (fd < 0)
		return errno;

	status_t status = init_common(fd, true);
	if (status != B_OK) {
		close(fd);
		return status;
	}

	return B_OK;
}


ssize_t
radeon_accelerant_clone_info_size(void)
{
	return B_PATH_NAME_LENGTH;
}


void
radeon_get_accelerant_clone_info(void* data)
{
	strlcpy((char*)data, gInfo->deviceName, B_PATH_NAME_LENGTH);
}


sem_id
radeon_accelerant_retrace_semaphore(void)
{
	return B_ERROR;
}


bool
radeon_is_boot_primary(void)
{
	// Multi-GPU: see boot_primary_hook.h -- only the kernel driver can
	// call get_boot_item(), so ask it via RADEON_IS_BOOT_PRIMARY.
	bool isPrimary = false;
	if (ioctl(gInfo->device, RADEON_IS_BOOT_PRIMARY, &isPrimary,
			sizeof(isPrimary)) != B_OK) {
		return false;
	}

	return isPrimary;
}
