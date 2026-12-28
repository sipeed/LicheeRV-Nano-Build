/* MaixCAM Pro SG2002 + AXP2101 0x4a only. Runs once in SRAM.
 * PWR_WAKEUP0 and PWR_BUTTON1 share IIC4 with the camera. Use only
 * open-drain GPIO before the peripheral clocks have been configured.
 * All inputs, masks and mux settings are restored before load_ddr().
 */
#ifndef AXP2101_DDR_H
#define AXP2101_DDR_H

#include <mmio.h>

#define AXP_SCL (1u << 6)
#define AXP_SDA (1u << 8)
#define AXP_BUS (AXP_SCL | AXP_SDA)
#define AXP_MUX_SCL 0x03001090u
#define AXP_MUX_SDA 0x03001098u
#define AXP_DATA 0x05021000u
#define AXP_DIR  0x05021004u
#define AXP_IN   0x05021050u
#define AXP_ADDR 0x34
#define AXP_DCDC4_VOLTAGE 0x85
#define AXP_DCDC4_1400MV 0x50 /* Same setting as the stock Linux PMU service. */

static void axp2101_set(uintptr_t addr, uint32_t value)
{
	mmio_write_32(addr, value);
	(void)mmio_read_32(addr);
}

/* A set direction bit drives a zero. Release the line for a logic one. */
static void axp2101_drive(uint32_t low)
{
	axp2101_set(AXP_DIR, (mmio_read_32(AXP_DIR) & ~AXP_BUS) | low);
	udelay(6);
}

static int axp2101_clock(uint32_t low)
{
	unsigned int i;
	axp2101_drive(low);
	for (i = 0; i < 100; ++i) {
		if (mmio_read_32(AXP_IN) & AXP_SCL)
			return 0;
		udelay(2);
	}
	return -1;
}

static int axp2101_start(void)
{
	if (axp2101_clock(0) || !(mmio_read_32(AXP_IN) & AXP_SDA))
		return -1;
	axp2101_drive(AXP_SDA);
	axp2101_drive(AXP_BUS);
	return 0;
}

static int axp2101_stop(void)
{
	int err;
	axp2101_drive(AXP_BUS);
	err = axp2101_clock(AXP_SDA);
	axp2101_drive(0);
	return err || (mmio_read_32(AXP_IN) & AXP_BUS) != AXP_BUS;
}

/* Send eight bits and sample the slave ACK, or receive and send NACK. */
static int axp2101_byte(unsigned int val, int receive)
{
	unsigned int i, data = 0;
	for (i = 0; i < 9; ++i) {
		uint32_t low = !receive && i < 8 && !(val & (0x80u >> i)) ? AXP_SDA : 0;
		axp2101_drive(AXP_SCL | low);
		if (axp2101_clock(low))
			return -1;
		int bit = !!(mmio_read_32(AXP_IN) & AXP_SDA);
		axp2101_drive(AXP_SCL | low);
		if (i < 8) {
			if (!receive && bit != !low)
				return -1;
			data = data * 2 + bit;
		} else if (bit != receive) {
			return -1;
		}
	}
	axp2101_drive(AXP_SCL);
	return receive ? (int)data : 0;
}

static int axp2101_transfer(unsigned int reg, int value)
{
	int result = -1;
	if (axp2101_start())
		return -1;
	if (axp2101_byte(AXP_ADDR << 1, 0) || axp2101_byte(reg, 0))
		goto end;
	if (value < 0) {
		if (axp2101_start() || axp2101_byte((AXP_ADDR << 1) | 1, 0))
			goto end;
		result = axp2101_byte(0xff, 1);
	} else if (reg == AXP_DCDC4_VOLTAGE && value == AXP_DCDC4_1400MV) {
		result = axp2101_byte(AXP_DCDC4_1400MV, 0);
	}
end:
	return axp2101_stop() ? -1 : result;
}

static int axp2101_read(unsigned int reg)
{
	int v = axp2101_transfer(reg, -1);
	if (v < 0) {
		udelay(100);
		v = axp2101_transfer(reg, -1);
	}
	return v;
}

static __attribute__((noinline)) void axp2101_ddr_supply(void)
{
	uint32_t scl = mmio_read_32(AXP_MUX_SCL);
	uint32_t sda = mmio_read_32(AXP_MUX_SDA);
	uint32_t dir = mmio_read_32(AXP_DIR);
	uint32_t out = mmio_read_32(AXP_DATA);
	int id = -1, en = -1, cpu = -1, pre = -1, post = -1, write_failed = 0;
	const char *error = "skipped";

	axp2101_drive(0);
	axp2101_set(AXP_DATA, out & ~AXP_BUS);
	axp2101_set(AXP_MUX_SCL, (scl & ~7u) | 3u);
	axp2101_set(AXP_MUX_SDA, (sda & ~7u) | 3u);
	udelay(50);
	/* Only adjust known MaixCAM Pro PMU states. Leave other devices untouched. */
	id = axp2101_read(3);
	if (id != 0x4a)
		goto done;
	en = axp2101_read(0x80);
	cpu = axp2101_read(0x84);
	pre = axp2101_read(AXP_DCDC4_VOLTAGE);
	/* Accept only known DCDC4 settings (1.10, 1.36 and 1.40 V). */
	if ((en != 0x0f && en != 0x0d) || (cpu != 0x28 && cpu != 0x32) ||
	    (pre != 0x3c && pre != 0x4e && pre != AXP_DCDC4_1400MV) ||
	    axp2101_read(AXP_DCDC4_VOLTAGE) != pre)
		goto done;
	error = "failed";
	if (pre != AXP_DCDC4_1400MV) {
		write_failed = axp2101_transfer(AXP_DCDC4_VOLTAGE, AXP_DCDC4_1400MV);
	}
	/* Allow settling even if the final ACK/STOP was lost. */
	udelay(5000);
	post = axp2101_read(AXP_DCDC4_VOLTAGE);
	udelay(500);
	if (!write_failed && post == AXP_DCDC4_1400MV && axp2101_read(AXP_DCDC4_VOLTAGE) == post &&
	    axp2101_read(0x84) == cpu && axp2101_read(0x80) == en)
		error = 0;
done:
	axp2101_drive(0);
	axp2101_set(AXP_MUX_SDA, sda);
	axp2101_set(AXP_MUX_SCL, scl);
	axp2101_set(AXP_DATA, out);
	axp2101_set(AXP_DIR, dir);
	if (error)
		NOTICE("AXP2101: DCDC4 (DDR) setup %s (id=%x en=%x cpu=%x before=%x after=%x)\n",
		       error, id, en, cpu, pre, post);
	else
		NOTICE("AXP2101: DCDC4 (DDR) configured for 1400 mV\n");
}

#endif /* AXP2101_DDR_H */
