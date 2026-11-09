/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <vga_rom_post.h>

#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <PCI.h>
#include <SupportDefs.h>
#include <boot_edid.h>
#include <boot_item.h>
#include <driver_settings.h>

#include <arch/x86/arch_cpu.h>

#include "x86emu.h"


//#define TRACE_VGA_ROM_POST
#ifdef TRACE_VGA_ROM_POST
#	define TRACE(x...) dprintf("vga_rom_post: " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...) dprintf("vga_rom_post: " x)


// Fake 1 MB real-mode address space layout. Unlike generic/bios/v1 (which
// copies the system's *real* low memory, since it only ever services the
// adapter the real BIOS already POSTed), none of this is real -- the
// whole point here is to run a *different* card's VBIOS, one the real
// BIOS never touched.
static const uint32 kTotalSize = 0x100000;
static const uint32 kIvtSize = 0x0400;
static const uint16 kHaltAddress = 0x0500;	// one HLT (0xF4) byte
static const uint16 kStackTop = 0x9000;
static const uint16 kScratchBase = 0x9100;	// EDID/capability result buffer
static const uint32 kRomBase = 0xC0000;

static const uint8 kPciHeaderTypeBridge = 0x01;


struct bridge_snapshot {
	uint8	bus, device, function;
	uint16	bridge_control;
};


static sem_id sLock = -1;
static pci_module_info* sPci;
static bool sEnabled;

// Per-call state, valid only while sLock is held.
static uint8* sMemory;
static uint8* sBar0;
static area_id sBar0Area = -1;
static uint64 sBar0PhysicalBase;
static uint64 sBar0Size;
static uint8 sTargetBus, sTargetDevice, sTargetFunction;
static uint16 sTargetVendorId, sTargetDeviceId;

static bridge_snapshot sBridgeSnapshot[16];
static int sBridgeSnapshotCount;

// Safety net: X86EMU_exec() has no instruction-count limit of its own --
// it runs until something calls X86EMU_halt_sys(), which is otherwise
// only reached via a genuine HLT or an illegal-opcode trap (confirmed by
// reading x86emu's own source). A VBIOS spinning on a port/memory poll
// that never sees the value it wants (plausible once real hardware
// access is involved, e.g. an I2C busy/ready bit this environment can't
// satisfy the way real hardware would) has neither, and would otherwise
// hang the boot forever -- confirmed the hard way on real hardware.
// Every single instruction fetch goes through vga_rom_post_mem_rdb
// (that's how x86emu reads opcode bytes), so counting there bounds any
// loop, including a bare `jmp $` with no explicit memory/port access at
// all. Reset before each X86EMU_exec() call; decremented to zero forces
// a clean halt (checked at the top of x86emu's own loop, so whatever
// instruction tripped it still finishes first -- no partial execution).
static const uint64 kInstructionBudgetDefault = 100000000;
static uint64 sInstructionBudget;


//	#pragma mark - x86emu PIO hooks -- real passthrough, same as
//	generic/bios/v1 uses for the primary adapter. The VBIOS needs to
//	reach its own chip's real ports/registers for anything it does to be
//	meaningful; nothing here is fake.


static x86emuu8
vga_rom_post_pio_inb(X86EMU_pioAddr port) { return in8(port); }

static x86emuu16
vga_rom_post_pio_inw(X86EMU_pioAddr port) { return in16(port); }

static x86emuu32
vga_rom_post_pio_inl(X86EMU_pioAddr port) { return in32(port); }

static void
vga_rom_post_pio_outb(X86EMU_pioAddr port, x86emuu8 data) { out8(data, port); }

static void
vga_rom_post_pio_outw(X86EMU_pioAddr port, x86emuu16 data)
{
	out16(data, port);
}

static void
vga_rom_post_pio_outl(X86EMU_pioAddr port, x86emuu32 data)
{
	out32(data, port);
}

static X86EMU_pioFuncs sPioFuncs = {
	vga_rom_post_pio_inb,
	vga_rom_post_pio_inw,
	vga_rom_post_pio_inl,
	vga_rom_post_pio_outb,
	vga_rom_post_pio_outw,
	vga_rom_post_pio_outl,
};


//	#pragma mark - x86emu memory hooks


// Real x86 VGA BIOSes routinely reach memory above 1 MB from real mode via
// "unreal mode" (a flat-limit descriptor loaded into a segment register
// while staying in real mode) specifically to hit their own MMIO
// registers/framebuffer -- the reason x86emu's memory hooks take a plain
// 32-bit address rather than a 16-bit one. Below 1 MB: the fake buffer.
// Within the target device's own BAR0: the real, mapped hardware.
// Anything else: no real hardware backs it and no sensible fake content
// exists either.
static inline uint8*
vga_rom_post_translate(x86emuu32 addr)
{
	if (addr < kTotalSize)
		return sMemory + addr;

	if (sBar0 != NULL && addr >= sBar0PhysicalBase
			&& addr < sBar0PhysicalBase + sBar0Size) {
		return sBar0 + (addr - sBar0PhysicalBase);
	}

	return NULL;
}


static x86emuu8
vga_rom_post_mem_rdb(x86emuu32 addr)
{
	if (sInstructionBudget > 0 && --sInstructionBudget == 0)
		X86EMU_halt_sys();

	uint8* p = vga_rom_post_translate(addr);
	return p != NULL ? *p : 0xFF;
}


static x86emuu16
vga_rom_post_mem_rdw(x86emuu32 addr)
{
	uint8* p = vga_rom_post_translate(addr);
	return p != NULL ? *(x86emuu16*)p : 0xFFFF;
}


static x86emuu32
vga_rom_post_mem_rdl(x86emuu32 addr)
{
	uint8* p = vga_rom_post_translate(addr);
	return p != NULL ? *(x86emuu32*)p : 0xFFFFFFFF;
}


static void
vga_rom_post_mem_wrb(x86emuu32 addr, x86emuu8 val)
{
	uint8* p = vga_rom_post_translate(addr);
	if (p != NULL)
		*p = val;
}


static void
vga_rom_post_mem_wrw(x86emuu32 addr, x86emuu16 val)
{
	uint8* p = vga_rom_post_translate(addr);
	if (p != NULL)
		*(x86emuu16*)p = val;
}


static void
vga_rom_post_mem_wrl(x86emuu32 addr, x86emuu32 val)
{
	uint8* p = vga_rom_post_translate(addr);
	if (p != NULL)
		*(x86emuu32*)p = val;
}


static X86EMU_memFuncs sMemFuncs = {
	vga_rom_post_mem_rdb,
	vga_rom_post_mem_rdw,
	vga_rom_post_mem_rdl,
	vga_rom_post_mem_wrb,
	vga_rom_post_mem_wrw,
	vga_rom_post_mem_wrl,
};


//	#pragma mark - native interrupt handlers


// INT 1Ah: only the AH=B1h "PCI BIOS" subset is implemented -- the subset
// a VBIOS init routine plausibly uses to find/configure itself (PCI
// Firmware Specification). Real-time-clock calls (AH<0x80) and anything
// else we don't implement answer as if no such service existed (CF=1),
// same as INT 15h below. There is no fake IVT content to fall back to
// here (unlike INT 10h): this interrupt is serviced natively so the
// emulation never has to jump through a synthesized ISR for it.
static void
vga_rom_post_int_1a(int num)
{
	if (M.x86.R_AH != 0xB1) {
		SET_FLAG(F_CF);
		return;
	}

	switch (M.x86.R_AL) {
		case 0x01:	// PCI_FUNCTION_ID -- installation check
			M.x86.R_AH = 0x00;
			M.x86.R_EDX = 0x20494350;	// "PCI " as a little-endian dword
			M.x86.R_BX = 0x0210;		// interface level 2.10
			M.x86.R_CL = sTargetBus;	// best-effort "last PCI bus"
			CLEAR_FLAG(F_CF);
			break;

		case 0x02:	// FIND_PCI_DEVICE
			if (M.x86.R_CX == sTargetDeviceId
					&& M.x86.R_DX == sTargetVendorId && M.x86.R_SI == 0) {
				M.x86.R_AH = 0x00;
				M.x86.R_BH = sTargetBus;
				M.x86.R_BL = (sTargetDevice << 3) | sTargetFunction;
				CLEAR_FLAG(F_CF);
			} else {
				M.x86.R_AH = 0x86;	// DEVICE_NOT_FOUND
				SET_FLAG(F_CF);
			}
			break;

		case 0x08:	// READ_CONFIG_BYTE
		case 0x09:	// READ_CONFIG_WORD
		case 0x0A:	// READ_CONFIG_DWORD
		{
			uint8 bus = M.x86.R_BH;
			uint8 device = (uint8)(M.x86.R_BL >> 3);
			uint8 function = M.x86.R_BL & 0x7;
			uint8 size = M.x86.R_AL == 0x08 ? 1 : M.x86.R_AL == 0x09 ? 2 : 4;
			uint32 value = sPci->read_pci_config(bus, device, function,
				M.x86.R_DI, size);
			if (size == 1)
				M.x86.R_CL = (uint8)value;
			else if (size == 2)
				M.x86.R_CX = (uint16)value;
			else
				M.x86.R_ECX = value;
			M.x86.R_AH = 0x00;
			CLEAR_FLAG(F_CF);
			break;
		}

		case 0x0B:	// WRITE_CONFIG_BYTE
		case 0x0C:	// WRITE_CONFIG_WORD
		case 0x0D:	// WRITE_CONFIG_DWORD
		{
			uint8 bus = M.x86.R_BH;
			uint8 device = (uint8)(M.x86.R_BL >> 3);
			uint8 function = M.x86.R_BL & 0x7;
			uint8 size = M.x86.R_AL == 0x0B ? 1 : M.x86.R_AL == 0x0C ? 2 : 4;
			uint32 value = size == 1 ? M.x86.R_CL
				: size == 2 ? M.x86.R_CX : M.x86.R_ECX;
			sPci->write_pci_config(bus, device, function, M.x86.R_DI, size,
				value);
			M.x86.R_AH = 0x00;
			CLEAR_FLAG(F_CF);
			break;
		}

		default:
			M.x86.R_AH = 0x81;	// FUNC_NOT_SUPPORTED
			SET_FLAG(F_CF);
			break;
	}
}


static void
vga_rom_post_int_15h(int num)
{
	SET_FLAG(F_CF);
}


static X86EMU_intrFuncs sIntrFuncs[256];


//	#pragma mark - VGA legacy resource routing


// PCI-to-PCI bridges whose downstream bus range contains the target get
// VGA Enable turned on; every other bridge gets it turned off, matching
// the spec's "only one bridge per level" rule by brute force rather than
// trying to infer the single correct prior owner. The original state of
// every bridge is snapshotted first and restored verbatim afterward,
// regardless of how many levels of nesting are involved.
static void
vga_rom_post_save_and_route_vga(uint8 targetBus)
{
	sBridgeSnapshotCount = 0;

	pci_info info;
	long index = 0;
	while (sPci->get_nth_pci_info(index++, &info) == B_OK) {
		if ((info.header_type & 0x7F) != kPciHeaderTypeBridge)
			continue;

		uint16 bridgeControl = (uint16)sPci->read_pci_config(info.bus,
			info.device, info.function, PCI_bridge_control, 2);

		if (sBridgeSnapshotCount
				< (int)(sizeof(sBridgeSnapshot) / sizeof(sBridgeSnapshot[0]))) {
			bridge_snapshot& snap = sBridgeSnapshot[sBridgeSnapshotCount++];
			snap.bus = info.bus;
			snap.device = info.device;
			snap.function = info.function;
			snap.bridge_control = bridgeControl;
		}

		bool isAncestor = targetBus >= info.u.h1.secondary_bus
			&& targetBus <= info.u.h1.subordinate_bus;
		uint16 newControl = isAncestor
			? (uint16)(bridgeControl | PCI_bridge_vga)
			: (uint16)(bridgeControl & ~PCI_bridge_vga);

		if (newControl != bridgeControl) {
			sPci->write_pci_config(info.bus, info.device, info.function,
				PCI_bridge_control, 2, newControl);
		}
	}
}


static void
vga_rom_post_restore_vga(void)
{
	for (int i = 0; i < sBridgeSnapshotCount; i++) {
		bridge_snapshot& snap = sBridgeSnapshot[i];
		sPci->write_pci_config(snap.bus, snap.device, snap.function,
			PCI_bridge_control, 2, snap.bridge_control);
	}
}


// Every compliant EDID starts with this fixed 8-byte header, regardless
// of anything else in it -- the cheapest possible sanity check that the
// VBIOS's AX=0x4F "success" code actually corresponds to a real EDID
// rather than an empty/garbage buffer (confirmed necessary on real
// hardware with a different EDID source entirely, generic/bios/v1's
// direct INT 10h call, which reported success while returning all
// zeroes). get_edid() only ever returns B_OK when this passes, so
// callers don't each need to re-implement this check themselves.
static bool
vga_rom_post_is_valid_edid(const edid1_raw* edid)
{
	static const uint8 kHeader[8]
		= {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
	return memcmp(edid, kHeader, sizeof(kHeader)) == 0;
}


// Dependency-free hex dump (no snprintf/stdio assumed available here) --
// used to inspect the actual bytes around wherever X86EMU_exec() stopped,
// since x86emu's HALT_SYS() is called both by a genuine HLT opcode *and*
// by its illegal/unimplemented-opcode handlers (confirmed by reading
// decode.c/ops.c), and the two cases need genuinely different bytes to
// tell apart.
static void
vga_rom_post_dump_bytes(uint8 bus, uint8 device, uint8 function,
	const char* label, const uint8* data, size_t count)
{
	static const char kHexDigits[] = "0123456789abcdef";
	char line[160];
	size_t pos = 0;
	for (size_t i = 0; i < count && pos + 3 < sizeof(line); i++) {
		uint8 b = data[i];
		line[pos++] = kHexDigits[b >> 4];
		line[pos++] = kHexDigits[b & 0xF];
		line[pos++] = ' ';
	}
	line[pos] = '\0';
	dprintf("vga_rom_post: card %u:%u.%u: %s: %s\n", bus, device, function,
		label, line);
}


//	#pragma mark - module interface


static status_t
vga_rom_post_get_edid(uint8 bus, uint8 device, uint8 function,
	edid1_raw* _edid)
{
	if (!sEnabled) {
		ERROR("get_edid(%u:%u.%u): disabled (vga_rom_post.settings: "
			"\"enable true\" to turn on)\n", bus, device, function);
		return B_NOT_SUPPORTED;
	}

	size_t romListSize = 0;
	legacy_vga_rom_info* romList = (legacy_vga_rom_info*)get_boot_item(
		LEGACY_VGA_ROM_LIST_BOOT_INFO, &romListSize);
	if (romList == NULL) {
		ERROR("get_edid(%u:%u.%u): no " LEGACY_VGA_ROM_LIST_BOOT_INFO
			" boot item published\n", bus, device, function);
		return B_NOT_SUPPORTED;
	}

	const legacy_vga_rom_info* rom = NULL;
	uint32 romCount = romListSize / sizeof(legacy_vga_rom_info);
	for (uint32 i = 0; i < romCount; i++) {
		if (romList[i].pci_bus == bus && romList[i].pci_device == device
				&& romList[i].pci_function == function) {
			rom = &romList[i];
			break;
		}
	}
	if (rom == NULL || rom->data == NULL || rom->size < 4) {
		ERROR("get_edid(%u:%u.%u): no matching entry in the %" B_PRIu32
			"-entry legacy VGA ROM list\n", bus, device, function,
			romCount);
		return B_NOT_SUPPORTED;
	}

	acquire_sem(sLock);

	status_t result = B_ERROR;

	do {
		sMemory = (uint8*)malloc(kTotalSize);
		if (sMemory == NULL) {
			result = B_NO_MEMORY;
			break;
		}
		memset(sMemory, 0, kTotalSize);

		// Fake IVT: every vector points at the HLT byte, until the
		// VBIOS's own init code installs a real INT 10h handler over it.
		for (uint32 i = 0; i < kIvtSize / 4; i++) {
			*(uint16*)(sMemory + i * 4) = kHaltAddress;	// IP
			*(uint16*)(sMemory + i * 4 + 2) = 0;			// CS
		}
		sMemory[kHaltAddress] = 0xF4;	// HLT

		size_t romSize = rom->size;
		if (kRomBase + romSize > kTotalSize) {
			ERROR("ROM for %u:%u.%u (%" B_PRIu32 " bytes) does not fit the "
				"fake address space, truncating\n", bus, device, function,
				rom->size);
			romSize = kTotalSize - kRomBase;
		}
		memcpy(sMemory + kRomBase, rom->data, romSize);

		sTargetBus = bus;
		sTargetDevice = device;
		sTargetFunction = function;
		sTargetVendorId = (uint16)sPci->read_pci_config(bus, device,
			function, PCI_vendor_id, 2);
		sTargetDeviceId = (uint16)sPci->read_pci_config(bus, device,
			function, PCI_device_id, 2);

		sBar0 = NULL;
		sBar0Area = -1;
		uint32 bar0Flags = sPci->read_pci_config(bus, device, function,
			PCI_base_registers, 4);
		if ((bar0Flags & PCI_address_space) == 0 && bar0Flags != 0) {
			// A memory BAR0. Size is unknown without probing it (writing
			// all-1s and reading back would disturb a device we haven't
			// POSTed) -- a generous fixed window is good enough for
			// register access, all a VBIOS init routine plausibly needs.
			uint64 bar0 = bar0Flags & PCI_address_memory_32_mask;
			if ((bar0Flags & PCI_address_type) == PCI_address_type_64) {
				uint32 upper = sPci->read_pci_config(bus, device, function,
					PCI_base_registers + 4, 4);
				bar0 |= (uint64)upper << 32;
			}
			sBar0PhysicalBase = bar0;
			sBar0Size = 0x200000;	// 2 MB
			if (bar0 != 0) {
				sBar0Area = map_physical_memory("vga_rom_post bar0", bar0,
					sBar0Size, B_ANY_KERNEL_ADDRESS,
					B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
					(void**)&sBar0);
				if (sBar0Area < 0) {
					sBar0 = NULL;
					ERROR("could not map BAR0 (%#" B_PRIx64 "), MMIO "
						"register access by the VBIOS will be discarded\n",
						bar0);
				}
			}
		}

		memset(sIntrFuncs, 0, sizeof(sIntrFuncs));
		sIntrFuncs[0x1A] = vga_rom_post_int_1a;
		sIntrFuncs[0x15] = vga_rom_post_int_15h;
		X86EMU_setupIntrFuncs(sIntrFuncs);
		X86EMU_setupPioFuncs(&sPioFuncs);
		X86EMU_setupMemFuncs(&sMemFuncs);

		vga_rom_post_save_and_route_vga(bus);

		// Far call to the VBIOS's own init entry point (PCI Firmware
		// Specification convention: offset 3 into the image, AH=bus,
		// AL=(device<<3)|function). Not an INT, so we push the return
		// address ourselves: SP is set to point exactly at the 4 bytes
		// we just wrote, so the VBIOS's eventual RETF pops IP then CS
		// from them and lands on the HLT byte, ending the emulation.
		uint16 returnAddr = (uint16)(kStackTop - 4);
		*(uint16*)(sMemory + returnAddr) = kHaltAddress;
		*(uint16*)(sMemory + returnAddr + 2) = 0;
		uint16 ivt10IpBefore = *(uint16*)(sMemory + 0x40);
		uint16 ivt10CsBefore = *(uint16*)(sMemory + 0x42);
		memset(&M, 0, sizeof(M));
		M.x86.R_SS = 0;
		M.x86.R_SP = returnAddr;
		M.x86.R_CS = (uint16)(kRomBase >> 4);
		M.x86.R_IP = 0x0003;
		M.x86.R_AH = bus;
		M.x86.R_AL = (device << 3) | function;
		M.x86.R_EFLG = X86_EFLAGS_INTERRUPT | X86_EFLAGS_RESERVED1;
		sInstructionBudget = kInstructionBudgetDefault;
		X86EMU_exec();
		if (sInstructionBudget == 0) {
			ERROR("card %u:%u.%u: entry point call hit the %" B_PRIu64
				"-instruction safety cap -- forced to stop, probably "
				"stuck polling something this environment never "
				"satisfies\n", bus, device, function,
				kInstructionBudgetDefault);
		}

		{
			uint16 ivt10IpAfter = *(uint16*)(sMemory + 0x40);
			uint16 ivt10CsAfter = *(uint16*)(sMemory + 0x42);
			bool unchanged = ivt10IpAfter == ivt10IpBefore
				&& ivt10CsAfter == ivt10CsBefore;
			dprintf("vga_rom_post: card %u:%u.%u: entry point call ended "
				"at CS:IP=%04x:%04x SP=%04x AX=%04x; INT 10h vector was "
				"%04x:%04x, now %04x:%04x%s\n", bus, device, function,
				M.x86.R_CS, M.x86.R_IP, M.x86.R_SP, M.x86.R_AX,
				ivt10CsBefore, ivt10IpBefore, ivt10CsAfter, ivt10IpAfter,
				unchanged
					? " (unchanged -- the VBIOS never installed its own "
						"INT 10h handler)"
					: "");

			uint32 stopAddr = ((uint32)M.x86.R_CS << 4) + M.x86.R_IP;
			uint32 dumpStart = stopAddr >= 16 ? stopAddr - 16 : 0;
			size_t dumpCount = 32;
			if (dumpStart + dumpCount > kTotalSize)
				dumpCount = kTotalSize - dumpStart;
			vga_rom_post_dump_bytes(bus, device, function,
				"bytes around the stop point (offset 16 in this dump, "
				"or less if near the start, is where R_IP points now; "
				"the opcode that triggered the halt is the byte just "
				"before that)", sMemory + dumpStart, dumpCount);
		}

		// INT 10h AX=4F15h BL=0: report DDC capabilities. Same idiom
		// generic/bios/v1 uses for INT-style calls: set the *current*
		// CS:IP to the HLT byte before X86EMU_prepareForInt(), which
		// pushes that as the return address and jumps to the vector --
		// now the VBIOS's own handler, just installed by the call above.
		memset(&M, 0, sizeof(M));
		M.x86.R_SS = 0;
		M.x86.R_SP = kStackTop;
		M.x86.R_CS = 0;
		M.x86.R_IP = kHaltAddress;
		M.x86.R_EFLG = X86_EFLAGS_INTERRUPT | X86_EFLAGS_RESERVED1;
		M.x86.R_AX = 0x4F15;
		M.x86.R_BX = 0x00;
		M.x86.R_CX = 0x00;
		X86EMU_prepareForInt(0x10);
		sInstructionBudget = kInstructionBudgetDefault;
		X86EMU_exec();
		if (sInstructionBudget == 0) {
			ERROR("card %u:%u.%u: VBE/DDC capability call hit the "
				"instruction safety cap -- forced to stop\n", bus, device,
				function);
			break;
		}

		if ((M.x86.R_AX & 0xFF) != 0x4F) {
			ERROR("card %u:%u.%u: VBIOS does not support VBE/DDC "
				"(AX=%#x)\n", bus, device, function, M.x86.R_AX);
			break;
		}

		// INT 10h AX=4F15h BL=1: read EDID block 0 into our scratch area.
		memset(&M, 0, sizeof(M));
		M.x86.R_SS = 0;
		M.x86.R_SP = kStackTop;
		M.x86.R_CS = 0;
		M.x86.R_IP = kHaltAddress;
		M.x86.R_EFLG = X86_EFLAGS_INTERRUPT | X86_EFLAGS_RESERVED1;
		M.x86.R_AX = 0x4F15;
		M.x86.R_BX = 0x01;
		M.x86.R_CX = 0x00;
		M.x86.R_DX = 0x00;
		M.x86.R_ES = 0x0000;
		M.x86.R_DI = kScratchBase;
		X86EMU_prepareForInt(0x10);
		sInstructionBudget = kInstructionBudgetDefault;
		X86EMU_exec();
		if (sInstructionBudget == 0) {
			ERROR("card %u:%u.%u: EDID read call hit the instruction "
				"safety cap -- forced to stop\n", bus, device, function);
			break;
		}

		if ((M.x86.R_AX & 0xFF) != 0x4F) {
			ERROR("card %u:%u.%u: VBIOS failed to read EDID (AX=%#x)\n",
				bus, device, function, M.x86.R_AX);
			break;
		}

		if (!vga_rom_post_is_valid_edid(
				(const edid1_raw*)(sMemory + kScratchBase))) {
			ERROR("card %u:%u.%u: VBIOS reported success reading the "
				"EDID but the result does not look like a real one "
				"(header check failed)\n", bus, device, function);
			break;
		}

		memcpy(_edid, sMemory + kScratchBase, sizeof(edid1_raw));
		result = B_OK;
	} while (false);

	vga_rom_post_restore_vga();
	if (sBar0Area >= 0)
		delete_area(sBar0Area);
	free(sMemory);
	sMemory = NULL;
	sBar0 = NULL;
	sBar0Area = -1;

	release_sem(sLock);
	return result;
}


static status_t
std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		{
			status_t status = get_module(B_PCI_MODULE_NAME,
				(module_info**)&sPci);
			if (status != B_OK)
				return status;

			sLock = create_sem(1, "vga_rom_post lock");
			if (sLock < B_OK) {
				put_module(B_PCI_MODULE_NAME);
				return sLock;
			}

			void* handle = load_driver_settings("vga_rom_post.settings");
			sEnabled = handle != NULL
				&& get_driver_boolean_parameter(handle, "enable", false,
					false);
			if (handle != NULL)
				unload_driver_settings(handle);

			if (!sEnabled) {
				TRACE("disabled (vga_rom_post.settings: \"enable true\" "
					"to turn on)\n");
			}

			return B_OK;
		}

		case B_MODULE_UNINIT:
			delete_sem(sLock);
			put_module(B_PCI_MODULE_NAME);
			return B_OK;

		default:
			return B_ERROR;
	}
}


static vga_rom_post_module_info sModule = {
	{
		B_VGA_ROM_POST_MODULE_NAME,
		0,
		std_ops
	},

	vga_rom_post_get_edid
};


module_info* modules[] = {
	(module_info*)&sModule,
	NULL
};
