/*
 * DDC2/EDID read-out for the Matrox primary head.
 *
 * Bit-bangs the DDC clock/data lines through GENIOCTRL/GENIODATA, the same
 * register pair mga_i2c.c's MAVEN i2c code already uses for the TV-out I2C
 * bus -- but independently of it: this file does not call or share any
 * static function with mga_i2c.c, it only reuses the same two registers
 * with a different bit pair. GENIOCTRL is the per-bit "drive enable" (1 =
 * actively driven low, 0 = tri-stated/pulled high by the bus); GENIODATA
 * is always written 0x00, so a driven bit always reads back low -- classic
 * open-drain emulation, reverse-engineered from i2c_set_lines()/
 * i2c_get_data() in mga_i2c.c.
 *
 * Authors:
 * Fabio Tomat 2026
 */

#include "mga_std.h"

#include <ddc.h>
#include <edid.h>

/* primary head DDC: Mystique, G100, G200, G400, G400MAX, G450, G550 */
#define DDC1_CLK	0x08
#define DDC1_DATA	0x02
/* primary head DDC: Millennium, Millennium II */
#define DDC1B_CLK	0x10
#define DDC1B_DATA	0x04

typedef struct {
	uint8 clk;
	uint8 data;
} ddc_pins;


static status_t
get_i2c_signals(void* cookie, int* clock, int* data)
{
	ddc_pins* pins = (ddc_pins*)cookie;
	uint8 value = DXIR(GENIODATA);

	*clock = (value & pins->clk) != 0;
	*data = (value & pins->data) != 0;
	return B_OK;
}


static status_t
set_i2c_signals(void* cookie, int clock, int data)
{
	ddc_pins* pins = (ddc_pins*)cookie;
	uint8 ctrl = (clock ? 0 : pins->clk) | (data ? 0 : pins->data);

	DXIW(GENIOCTRL, ctrl);
	DXIW(GENIODATA, 0x00);
	return B_OK;
}


bool
Matrox_GetEdidInfo(edid1_info* edidInfo)
{
	i2c_bus bus;
	ddc_pins pins;

	if (si->ps.card_type == MIL1 || si->ps.card_type == MIL2) {
		pins.clk = DDC1B_CLK;
		pins.data = DDC1B_DATA;
	} else {
		pins.clk = DDC1_CLK;
		pins.data = DDC1_DATA;
	}

	bus.cookie = &pins;
	bus.set_signals = set_i2c_signals;
	bus.get_signals = get_i2c_signals;
	ddc2_init_timing(&bus);

	return ddc2_read_edid1(&bus, edidInfo, NULL, NULL) == B_OK;
}
