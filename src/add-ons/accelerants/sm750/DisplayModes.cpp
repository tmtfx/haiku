/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include <Accelerant.h>
#include <Debug.h>
#include <edid.h>
#include <string.h>
#include "DriverInterface.h"
#include "protos.h"
#include "sm750_macros.h"
#include <create_display_modes.h>

extern accelerant_info *gInfo;

bool EnableLogs = false;

status_t 
sm750_get_edid_info(void* info, size_t size, uint32* _version) 
{
    if (size < sizeof(struct edid1_info))
        return B_BUFFER_OVERFLOW;
    
    shared_info *si = gInfo->si;
    //uint8* raw_data;
    edid1_info* target = (edid1_info*)info;
    bool found = false;
    
    if (si->card_info.is_panel && gInfo->has_edid_panel) {
        *target = gInfo->edid_panel_info;
        found = true;
    } else if (!si->card_info.is_panel && gInfo->has_edid_crt) {
        *target = gInfo->edid_crt_info;
        found = true;
    }
    
    // EDID override from sm750.settings: used when no EDID has been read
    // (or set at runtime through B_SET_EDID_INFO) for the active head.
    if (!found && si->bypassEdid) {
        if (EnableLogs) debug_printf("SM750_ACC: providing the EDID override from sm750.settings.\n");
        *target = si->bypassedEdid;
        found = true;
    }

    if (!found && si->card_info.has_edid_vesa) {
        if (EnableLogs) debug_printf("SM750_ACC: I2C failed, providing a backup VESA EDID.\n");
        *target = si->vesa_edid_info;	// already decoded by the driver
        found = true;
    }

    if (!found) {
        if (EnableLogs) debug_printf("SM750_ACC: No EDIDs found (I2C failed and no VESA EDID).\n");
        return B_ERROR;
    }

    // 2. DECODIFICA (Qui avviene la magia)
    // Trasformiamo i 128 byte grezzi nella struttura che Haiku capisce
    // edid_decode((edid1_info*)info, (edid1_raw*)raw_data);

    if (_version != NULL)
        *_version = EDID_VERSION_1;

    //debug_printf("SM750_ACC: EDID info fornito correttamente al sistema.\n");
    return B_OK;
}

status_t
sm750_set_edid_info(void* info, size_t size, uint32 _version)
{
    if (_version != EDID_VERSION_1)
        return B_NOT_SUPPORTED;
    if (info == NULL || size < sizeof(struct edid1_info))
        return B_BAD_VALUE;

    shared_info *si = gInfo->si;
    edid1_info* edid = (edid1_info*)info;
    if (si->card_info.is_panel) {
        gInfo->edid_panel_info = *edid;
        gInfo->has_edid_panel = true;
    } else {
        gInfo->edid_crt_info = *edid;
        gInfo->has_edid_crt = true;
    }

    if (si->mode_list_area >= 0)
        delete_area(si->mode_list_area);

    static const color_space kSpaces[] = { B_RGB32, B_RGB16, B_CMAP8 };
    static const uint32 kSpaceCount = sizeof(kSpaces) / sizeof(kSpaces[0]);

    display_mode* list = NULL;
    uint32 count = 0;

    area_id new_area = create_display_modes("sm750 modes", edid, 
        NULL, 0,
        kSpaces, kSpaceCount,
        NULL,
        &list, &count);

    if (new_area >= 0) {
        si->mode_list_area = new_area;
        si->mode_count = count;
        gInfo->mode_list = list;

        if (count > 0) {
            if (si->card_info.is_panel) si->preferred_mode = list[0];
            else si->preferred_mode2 = list[0];
        }

        return B_OK;
    }

    return B_ERROR;
}

extern "C" status_t 
create_mode_list_from_edid(uint8* raw_buffer) 
{
    shared_info *si = gInfo->si;
    edid1_info info;
    
    // 1. Decodifica (override da sm750.settings, I2C o VESA)
    if (raw_buffer == NULL && si->bypassEdid) {
        // EDID override: already decoded, no need for edid_decode()
        info = si->bypassedEdid;
        if (si->card_info.is_panel) { gInfo->edid_panel_info = info; gInfo->has_edid_panel = true; }
        else { gInfo->edid_crt_info = info; gInfo->has_edid_crt = true; }
    } else if (raw_buffer == NULL) {
        if (si->card_info.has_edid_vesa) {
            info = si->vesa_edid_info;	// already decoded by the driver
        } else return B_ERROR;
    } else {
        // raw_buffer holds the 128 byte block 0 read through I2C only: the
        // extension blocks are not read, so don't let edid_decode() go past it
        edid1_raw raw;
        memcpy(&raw, raw_buffer, sizeof(raw));
        raw.num_sections = 0;
        edid_decode(&info, &raw);
        // Salvataggio per uso futuro
        if (si->card_info.is_panel) { gInfo->edid_panel_info = info; gInfo->has_edid_panel = true; }
        else { gInfo->edid_crt_info = info; gInfo->has_edid_crt = true; }
    }

    // 2. GENERAZIONE AUTOMATICA (Consigliato!)
    // Questa funzione di Haiku crea un'area, popola i modi per 8, 16 e 32 bit,
    // e gestisce i limiti di banda del chip se passati correttamente.
    
    static const color_space kSpaces[] = { B_RGB32, B_RGB16, B_CMAP8 };
   
    static const uint32 kSpaceCount = sizeof(kSpaces) / sizeof(kSpaces[0]);
    
    display_mode* list = NULL;
    uint32 count = 0;
    
   
    area_id new_area = create_display_modes("sm750 modes", &info, 
        NULL, 0, // Nessun modo extra
        kSpaces, kSpaceCount, // Usa tutti i modi standard Haiku compatibili con EDID
        NULL,    // Nessun filtro di callback
        &list, &count);

    if (new_area >= 0) {
        // Aggiorniamo la shared info con la nuova area "dinamica"
        si->mode_list_area = new_area;
        si->mode_count = count;
        gInfo->mode_list = list;
        
        // Aggiorniamo il preferred mode per il driver
        if (count > 0) {
            if (si->card_info.is_panel) si->preferred_mode = list[0];
            else si->preferred_mode2 = list[0];
        }
        
        return B_OK;
    }

    return B_ERROR;
}

static void
sm750_set_pitch(uint32 pitch, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
    // pitch è in BYTES (es. 4096 per 1024x768x32)
    uint32 aligned_val = (pitch / 16) & 0x3FF; 

    // Costruiamo il registro come da datasheet:
    // Window Width (29:20) = aligned_val
    // FB Offset    (13:4)  = aligned_val
    // I bit 19:16 e 3:0 sono Hardwired a 0, quindi lo shift deve essere preciso.
    
    uint32 reg_val = (aligned_val << 20) | (aligned_val << 4);
    uint32 reg_offset = is_panel ? SM750_DISP_PANEL_FB_OFFSET_WWIDTH : SM750_DISP_CRT_FB_OFFSET_WWIDTH ;
    SM750_WREG32(reg_offset, reg_val);
    
    if (EnableLogs) {
    	debug_printf("SM750_ACC: Pitch Bytes %u -> Valore Allineato 0x%X\n", pitch, aligned_val);
    	debug_printf("SM750_ACC: Scrittura Registro 0x80208: 0x%08X\n", reg_val);
    }
}

status_t
sm750_set_fb_addr(uint32 offset, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
	
	// Struttura registro:
	// S (Bit 31): Read-only status (Flip pending). Lo scriviamo a 0.
    // Ext (Bit 27): Memory Selection. Deve essere 0 per Local Memory.
    // Address (Bit 25:4): Indirizzo fisico allineato a 128-bit.
    // Bit 3:0: Hardwired a 0, allineamento a 16 byte
        
    // 1. Controllo allineamento (128-bit / 16 byte)
    if (offset & 0xF) {
        if (EnableLogs) debug_printf("SM750_ACC: ERROR - FB Address 0x%08x is not 128-bit aligned!\n", offset);
        offset &= ~0xF; // Forza l'allineamento arrotondando per difetto
    }
    
    uint32 ramSize = gInfo->si->card_info.mem_size;

    // 2. Controllo Limiti (Safe Guard per 16MB)
    if (offset >= ramSize) {
        if (EnableLogs) debug_printf("SM750_ACC: ERROR - FB Address 0x%08x beyond graphics memory size of %d!\n", offset, ramSize);
        return B_BAD_VALUE;
    }

    // 3. Costruzione registro 0x080204
    // Maschera 0x03FFFFF0: 
    // - Bit 31 (S) = 0
    // - Bit 30:28 (Res) = 0
    // - Bit 27 (Ext) = 0 (Local Memory)
    // - Bit 26 (Res) = 0
    // - Bit 25:4 (Address) = Il nostro valore
    // - Bit 3:0 = 0 (Hardwired)
    uint32 reg_val = (offset & 0x03FFFFF0);

    uint32 reg_offset = is_panel ? SM750_DISP_PANEL_FB_ADDR : SM750_DISP_CRT_FB_ADDR ;
    SM750_WREG32(reg_offset, reg_val);
    
    if (EnableLogs) debug_printf("SM750_ACC: %s FB Address impostato a: 0x%08x (Reg: 0x%08x)\n", is_panel ? "PANEL": "CRT" ,offset, reg_val);
    return B_OK;
}
static void sm750_set_h_timing(uint32 total, uint32 active, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
	// Struttura registro:
	// HT  (Bit 27:16): Total pixels - 1
    // HDE (Bit 11:0):  Active pixels - 1
    // I bit 31:28 e 15:12 devono rimanere 0 (Reserved)
    uint32 val = (( (total - 1)  & 0x0FFF) << 16) | 
                 (( (active - 1) & 0x0FFF));
    uint32 reg_offset = is_panel ? SM750_PANEL_H_TOTAL_ACTIVE : SM750_CRT_H_TOTAL_ACTIVE ;
    SM750_WREG32(reg_offset, val);
}

static void sm750_set_h_sync(uint32 start, uint32 end, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
	// Struttura registro:
	// HSW (Bit 23:16): Sync width (pixels) - 8 bit
    // HS  (Bit 11:0):  Sync start (pixel number - 1) - 12 bit
    // Bit 31:24 e 15:12 devono rimanere 0 (Reserved)
    uint32 width = (end - start) & 0x00FF;
    uint32 val = (width << 16) | ((start - 1) & 0x0FFF);
    uint32 reg_offset = is_panel ? SM750_PANEL_H_SYNC : SM750_CRT_H_SYNC ;
    SM750_WREG32(reg_offset, val);
}


static void sm750_set_v_timing(uint32 total, uint32 active, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
	// Struttura registro
	// VT  (Bit 26:16): Vertical total lines - 1 (11 bit)
    // VDE (Bit 10:0):  Vertical display end lines - 1 (11 bit)
    // Bit 31:27 e 15:11 devono rimanere 0 (Reserved)
    uint32 val = (( (total - 1)  & 0x07FF) << 16) | 
                 (( (active - 1) & 0x07FF));
    uint32 reg_offset = is_panel ? SM750_PANEL_V_TOTAL_ACTIVE : SM750_CRT_V_TOTAL_ACTIVE ;
    SM750_WREG32(reg_offset, val);
}

static void sm750_set_v_sync(uint32 start, uint32 end, bool is_panel)
{
	vuint32 *regs = gInfo->regs;
	// Struttura registro
	// VSH (Bit 21:16): Vertical sync height (lines) - 6 bit
    // VS  (Bit 10:0):  Vertical sync start (line number - 1) - 11 bit
    // Bit 31:22 e 15:11 devono rimanere 0 (Reserved)
    uint32 height = (end - start) & 0x003F;
    uint32 val = (height << 16) | ((start - 1) & 0x07FF);
    uint32 reg_offset = is_panel ? SM750_PANEL_V_SYNC : SM750_CRT_V_SYNC ;
    SM750_WREG32(reg_offset, val);
}

status_t
sm750_get_preferred_mode(display_mode* mode)
{
    shared_info *si = gInfo->si;
    display_mode *preferred = si->card_info.is_panel ? &si->preferred_mode : &si->preferred_mode2;

    // Se abbiamo una modalità preferita dall'EDID, la diamo con orgoglio
    if (preferred->timing.pixel_clock > 0 && preferred->timing.h_display > 10) {
        *mode = *preferred;
        if (mode->space == 0) mode->space = B_RGB32;
        return B_OK;
    }

    return B_ERROR; 
}

status_t
sm750_set_display_mode(display_mode *mode)
{
	//debug_printf("SM750_ACC: Avvio impostazione display mode\n");
    shared_info *si = gInfo->si;
    vuint32 *regs = gInfo->regs;
    
    uint32 bpp = 0;
    uint32 fmt_reg = 0;
    switch (mode->space) {
        case B_RGB32:
            bpp = 32;
            fmt_reg = 2; // 32bpp
            break;
        case B_RGB16:
            bpp = 16;
            fmt_reg = 1; // 16bpp
            break;
        case B_CMAP8:
            bpp = 8;
            fmt_reg = 0; // 8bpp (Indexed)
            break;
        default:
            return B_BAD_VALUE;
    }
    
    uint32 pitch = mode->virtual_width * (bpp / 8);
    uint32 desktop_size = pitch * mode->virtual_height;
    si->real_framebuffer_size = desktop_size;
    
    si->framebuffer_size = si->card_info.max_desktop_mem;
    
    // Se l'overlay era attivo, qui dovremmo resettarlo o notificare il cambio
    // Per ora lo spegniamo per evitare che punti a zone di memoria vecchie
    uint32 video_ctrl = SM750_REG32(SM750_DISP_PANEL_VIDEO_DISP_CTRL);
    if (video_ctrl & (1 << 2)) {
        SM750_WREG32(SM750_DISP_PANEL_VIDEO_DISP_CTRL, video_ctrl & ~(1 << 2));
    }
        
    // 1. Programmiamo il Clock (PLL)
    sm750_program_pll(mode->timing.pixel_clock, si->card_info.is_panel);
    
    bool isPanel = si->card_info.is_panel;
    
    bool h_pos = (mode->timing.flags & B_POSITIVE_HSYNC);
    bool v_pos = (mode->timing.flags & B_POSITIVE_VSYNC);
    
    sm750_set_h_timing(mode->timing.h_total, mode->timing.h_display, isPanel);
    sm750_set_h_sync(mode->timing.h_sync_start, mode->timing.h_sync_end, isPanel);
    sm750_set_v_timing(mode->timing.v_total, mode->timing.v_display, isPanel);
    sm750_set_v_sync(mode->timing.v_sync_start, mode->timing.v_sync_end, isPanel);
    
    // Puntiamo allo 0 fisico (inizio memoria video)
    // S (Bit 31): Read-only status (Flip pending). Lo scriviamo a 0.
    // Ext (Bit 27): Memory Selection. Deve essere 0 per Local Memory.
    // Address (Bit 25:4): Indirizzo fisico allineato a 128-bit.
    // Bit 3:0: Hardwired a 0.
    // usiamo la funzione helper
    sm750_set_fb_addr(0, isPanel);
    // Pitch e Window Width (Registro 0x080208) - USA L'HELPER!
    sm750_set_pitch(pitch, isPanel);
    // Il ramo non selezionato resta configurato dal boot. Su SM750, quando
    // il CRT usa il secondary data path instradato verso il primary branch,
    // una geometria stale qui taglia il desktop pur con il timing corretto.
    //sm750_set_fb_addr(0, !isPanel);
    //sm750_set_pitch(pitch, !isPanel);
    if (isPanel) {
    	uint32 width = mode->virtual_width;
        uint32 height = mode->virtual_height;
        if (EnableLogs) {
        	debug_printf("original fb_width %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_FB_WIDTH));
        	debug_printf("original fb_height %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_FB_HEIGHT));
        }
    	// PANEL has 2 more regs to set up:
    	// Reg 0x080014 / 0x080214:
        // Bits 27:16 = FB Global Width (in pixel)
        // Bits 11:0  = WX (Start X = 0)
        uint32 fb_width_reg = (width & 0x0FFF) << 16;

        // Reg 0x080018 / 0x080218:
        // Bits 27:16 = FB Global Height (in linee)
        // Bits 11:0  = WY (Start Y = 0)
        uint32 fb_height_reg = (height & 0x0FFF) << 16;

        SM750_WREG32(SM750_DISP_PANEL_FB_WIDTH, fb_width_reg);
        SM750_WREG32(SM750_DISP_PANEL_FB_HEIGHT, fb_height_reg);
        //snooze(10);
        if (EnableLogs) {
        	debug_printf("ora imposto fb_width a %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_FB_WIDTH));
        	debug_printf("ora imposto fb_height a %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_FB_HEIGHT));
                
        	debug_printf("original primary display plane TL Location %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_PLANE_TL_LOC));
        	debug_printf("original primary display plane BR Location %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_PLANE_BR_LOC));
    	}
        uint32 plane_tl = 0;
        SM750_WREG32(SM750_DISP_PANEL_PLANE_TL_LOC, plane_tl);
        uint32 plane_br = (((height - 1) & 0x07FF) << 16) | ((width - 1) & 0x07FF);
        SM750_WREG32(SM750_DISP_PANEL_PLANE_BR_LOC, plane_br);
        snooze(10);
        if (EnableLogs) {
        	debug_printf("nuovo valore di primary display plane TL Location: %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_PLANE_TL_LOC));
        	debug_printf("nuovo valore primary display plane BR Location: %" B_PRIx32 "\n",SM750_REG32(SM750_DISP_PANEL_PLANE_BR_LOC));
        }
    }
    
    uint32 ctrl = 0;
    // Formato (Bit 1:0) -> 10 per 32bpp, 01 per 16bpp
    ctrl |= (fmt_reg & 0x3); // Imposta il formato (Bit 1:0)
    
    //Abilita il piano grafico (Bit 2)
    ctrl |= (1 << 2);
    //Abilita i Timings (Bit 8) -> FONDAMENTALE per non avere schermo nero
    ctrl |= (1 << 8);
    // 4. Blanking (Bit 10) -> Deve essere 0 per mostrare i pixel. Lo è già.
    // 5. Polarità Sync (Bit 12 HSP, Bit 13 VSP)
    // Nota: Il datasheet dice 0=High, 1=Low. 
    // Haiku B_POSITIVE_HSYNC significa che vogliamo High (quindi bit a 0).
    if (!h_pos) ctrl |= (1 << 12);
    if (!v_pos) ctrl |= (1 << 13);

    if (isPanel) {
    	// Registro di Controllo PANEL (0x080000)
        // Bit di alimentazione LCD
        ctrl |= (1 << 24) | (1 << 25) | (1 << 26) | (1 << 27); 
        SM750_WREG32(SM750_PANEL_CONTROL, ctrl);
    } else {
        // Registro di Controllo CRT (0x080200)
        // Data Select (Bit 19:18) -> Vogliamo CRT Data (10)
        ctrl |= (2 << 18);
        // 7. VGA Data Shift (Bit 26) -> Di solito 0 (Enable)
        // ctrl |= (0 << 26);
        SM750_WREG32(SM750_CRT_CONTROL, ctrl);
    }

    si->fbc.frame_buffer = si->framebuffer;
    si->fbc.bytes_per_row = pitch;
    si->fbc.frame_buffer_dma = (void *)si->framebuffer_pci;
    si->fbc2.frame_buffer = si->framebuffer;
    si->fbc2.bytes_per_row = pitch;
    si->fbc2.frame_buffer_dma = (void *)si->framebuffer_pci;
    

    si->dm = *mode;
    sm750_init_2d_engine(&(si->dm));
    if (EnableLogs) {
    	debug_printf("SM750_DEBUG: SPACE=0x%x, BPP=%d\n", mode->space, bpp);
    	debug_printf("SM750_DEBUG: H_DISPLAY=%d, V_DISPLAY=%d\n", mode->timing.h_display, mode->timing.v_display);
    	debug_printf("SM750_DEBUG: VIRT_W=%d, VIRT_H=%d\n", mode->virtual_width, mode->virtual_height);
    	debug_printf("SM750_DEBUG: CALC_PITCH=%d, SI_FBC_PITCH=%d\n", pitch, (int)si->fbc.bytes_per_row);
    }
    return B_OK;
}

status_t
sm750_get_frame_buffer_config(frame_buffer_config *config)
{
	//debug_printf("SM750_ACC: chiamata a sm750_get_frame_buffer_config\n");
	if (!config) return B_BAD_VALUE;
	
    shared_info *si = gInfo->si;
        
    if (si->card_info.is_panel) {

        *config = si->fbc;
    } else {

        *config = si->fbc2;
    }
    if (EnableLogs) 
    debug_printf("SM750_ACC: dw_config ptr=%p, dma=%p, row_bytes=%" B_PRIu32 " (IsPanel: %d)\n",
        config->frame_buffer, config->frame_buffer_dma, config->bytes_per_row, si->card_info.is_panel);
    
    
    return B_OK;
}


status_t
sm750_get_display_mode(display_mode *current_mode)
{
    shared_info *si = gInfo->si;
    *current_mode = si->dm; // Restituiamo l'ultima modalità salvata
    return B_OK;
}

uint32 sm750_accelerant_mode_count(void) {
    return gInfo->si->mode_count;
}

status_t 
sm750_get_mode_list(display_mode* dm) 
{
    shared_info *si = gInfo->si;
    
    if (si->mode_count == 0 || gInfo->mode_list == NULL) {
        if (EnableLogs) debug_printf("SM750_ACC: ERROR - No modes found!\n");
        return B_ERROR;
    }

    memcpy(dm, gInfo->mode_list, si->mode_count * sizeof(display_mode));
    //debug_printf("SM750_ACC: Memcpy effettuata con successo.\n");
    return B_OK;
}

status_t
sm750_propose_display_mode(display_mode *target, const display_mode *low, const display_mode *high)
{
	//debug_printf("SM750: Propose Mode: %dx%d @ Space 0x%x\n", target->timing.h_display, target->timing.v_display, target->space);

    // 0. Se il target corrisponde a uno dei modi che abbiamo già costruito
    // dall'EDID (gInfo->mode_list), usiamo direttamente quel timing validato
    // invece di accettare alla cieca quello passato dal chiamante. Senza
    // questo controllo, un target "indovinato" (es. la prima proposta che
    // app_server fa al boot, quando non ci sono ancora preferenze salvate)
    // passa comunque tutti i controlli sottostanti anche se il suo timing
    // non corrisponde a nessuna risoluzione che il monitor dichiara di
    // supportare: il risultato è una modalità minuscola o fuori specifica,
    // che alcuni monitor rifiutano andando in standby.
    if (gInfo->mode_list != NULL) {
        for (uint32 i = 0; i < gInfo->si->mode_count; i++) {
            display_mode *candidate = &gInfo->mode_list[i];
            if (candidate->virtual_width == target->virtual_width
                && candidate->virtual_height == target->virtual_height
                && candidate->space == target->space) {
                *target = *candidate;
                return B_OK;
            }
        }
    }

    // 1. Forza uno spazio colore supportato

    if (target->space != B_RGB32 && target->space != B_RGB16 && target->space != B_CMAP8)
        target->space = B_RGB32;
    
    // 2. Allineamento larghezza (SM750 richiede 8 o 16 pixel per il pitch)
    target->virtual_width = (target->virtual_width + 15) & ~15;
    uint32 min_width = (target->timing.h_display + 15) & ~15;
    
    if (target->virtual_width < min_width)
        target->virtual_width = min_width;
    if (target->virtual_height < target->timing.v_display)
        target->virtual_height = target->timing.v_display;
        
    // 2.1 Verifica rispetto ai limiti low/high
    uint32 low_width = (low->virtual_width + 15) & ~15;
    uint32 high_width = (high->virtual_width) & ~15;
    
    if (target->virtual_width < low_width)
        target->virtual_width = low_width;
    if (target->virtual_width > high_width)
        target->virtual_width = high_width;
        
    if (target->virtual_height < low->virtual_height)
        target->virtual_height = low->virtual_height;
    if (target->virtual_height > high->virtual_height)
        target->virtual_height = high->virtual_height;
        
    // Ri-verifica l'allineamento dopo il clamping (potrebbe essere necessario)
    target->virtual_width &= ~15;
    
    // Se dopo il clamping la larghezza è diventata inferiore al minimo richiesto dall'hardware
    // o dalla riga di scansione (timing.h_display), allora la modalità è impossibile.
    if (target->virtual_width < target->timing.h_display)
         return B_BAD_VALUE;

    // 3. Controllo memoria video
    uint32 bytesPerPixel = 0;
    switch (target->space) {
        case B_RGB32: bytesPerPixel = 4; break;
        case B_RGB16: bytesPerPixel = 2; break;
        case B_CMAP8: bytesPerPixel = 1; break;
        default: 
            if (EnableLogs) debug_printf("SM750: colorspace 0x%x not recognized!\n", target->space);
            return B_BAD_VALUE;
    }
    
    uint32 memNeeded = target->virtual_width * target->virtual_height * bytesPerPixel;
    // Il Desktop NON deve invadere l'area dell'heap (gli ultimi 4MB)
    // Usiamo 12MB come limite invalicabile per il frame buffer primario

    if (memNeeded > gInfo->si->card_info.max_desktop_mem) {
        if (EnableLogs) debug_printf("SM750: Mode rejected - you need %u bytes, desktop limit is %u\n", 
                  memNeeded, gInfo->si->card_info.max_desktop_mem);
        return B_BAD_VALUE;
    }

    // 4. Limite Pixel Clock (SM750: circa 300MHz per il DAC)
    // pixel_clock è in kHz, quindi 300000 kHz = 300 MHz
    if (target->timing.pixel_clock > 300000)
        return B_BAD_VALUE;

    // 5. Controllo finale: se il target è fuori dai limiti assoluti passati
    // (A volte utile come check di sicurezza finale)
    if (target->timing.pixel_clock < low->timing.pixel_clock 
        || target->timing.pixel_clock > high->timing.pixel_clock)
        return B_BAD_VALUE;

    return B_OK;
}

void 
sm750_set_indexed_colors(uint32 count, uint8 first, uint8 *color_data, uint32 flags)
{
    // Sicurezza: gInfo e regs devono essere validi
    if (gInfo == NULL || gInfo->regs == NULL || color_data == NULL)
        return;

    volatile uint8* regs = (volatile uint8*)gInfo->regs;
    
    //debug_printf("SM750_ACC: Aggiornamento palette: %u colori a partire da %u\n", count, first);
    
    // Iteriamo sui colori passati da Haiku
    for (uint32 i = 0; i < count; i++) {
        uint8 index = first + i;
        
        // Protezione contro overflow della palette (0-255)
        if (index > 255)
            break;

        // Haiku passa i dati come R, G, B (8 bit per canale)
        uint8 r = color_data[i * 3 + 0];
        uint8 g = color_data[i * 3 + 1];
        uint8 b = color_data[i * 3 + 2];

        // Costruiamo il valore a 32 bit: 0x00RRGGBB
        // Bit 23:16 = Red, 15:8 = Green, 7:0 = Blue
        uint32 colorValue = (uint32(r) << 16) | (uint32(g) << 8) | uint32(b);

        // Scriviamo nella Primary Palette (PANEL)
        *(volatile uint32*)(regs + SM750_DISP_PALETTE_RAM + (index * 4)) = colorValue;

        // Scriviamo nella Secondary Palette (CRT)
        *(volatile uint32*)(regs + SM750_DISP_PALETTE_RAM2 + (index * 4)) = colorValue;
    }
}

// da rivedere questi valori
status_t
sm750_get_timing_constraints(display_timing_constraints *dtc)
{
    // Allineamento orizzontale: SMI richiede multipli di 8 pixel
    dtc->h_res = 8;
    
    // Sync orizzontale (in pixel)
    dtc->h_sync_min = 8;
    dtc->h_sync_max = 4096; // Valore arbitrario alto
    
    // Blanking orizzontale (in pixel)
    dtc->h_blank_min = 8;
    dtc->h_blank_max = 4096;
    
    // Allineamento verticale: di riga in riga
    dtc->v_res = 1;
    
    // Sync verticale (in linee)
    dtc->v_sync_min = 1;
    dtc->v_sync_max = 2048;
    
    // Blanking verticale (in linee)
    dtc->v_blank_min = 1;
    dtc->v_blank_max = 2048;

    return B_OK;
}
