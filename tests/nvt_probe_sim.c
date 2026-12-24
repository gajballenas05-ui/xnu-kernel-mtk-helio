/*
 * Host simulation of the read-only Novatek probe 3 (loader/nvt_probe.h).
 *
 * Compile and run:
 *   cc -std=gnu11 -O2 -Wall -Wextra -I. tests/nvt_probe_sim.c -o /tmp/opencode/nvt_probe_sim
 *   /tmp/opencode/nvt_probe_sim
 *
 * The fake phone has SPI0 controller registers, GPIO/iocfg_rm registers, fake Novatek
 * RAM (report, state, firmware and the 0x22c00..0x22dff snapshot window) and the six
 * GPIO input registers.  It checks that the probe never sends a write, never touches
 * GPIO92, configures only GPIO1's pad bits, reads all three clock settings, and handles
 * shifted/aligned/clock-dependent replies and changing/static chip state.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HAKIOS_SOC_SPI0         0x1100a000ull
#define HAKIOS_SOC_GPIO         0x10005000ull
#define HAKIOS_SOC_INFRACFG_AO  0x10001000ull
#define HAKIOS_SOC_TOPCKGEN     0x10000000ull

static uint32_t rd32(uint64_t a);
static void wr32(uint64_t a, uint32_t v);
static void out_putc(char c);
static void out(const char *s);
static void dbg_delay_us(uint32_t us);

#include "../loader/nvt_probe.h"

enum scenario {
	SC_DEW_ACTIVE,
	SC_ALIGNED_STATIC,
	SC_CLOCK_MIX
};

#define CHIP_MEM_SIZE 0x23000u
#define OUTPUT_SIZE   (1u << 20)

static uint8_t chip[CHIP_MEM_SIZE];
static uint8_t spi_regs[0x40];
static uint8_t gpio_regs[0x400];
static uint8_t iocfg_rm_regs[0x140];
static uint8_t topckgen_regs[0x100];
static uint8_t infracfg_regs[0x100];
static uint32_t gpio_raw[6];

static int sim_scenario;
static int slip_by_ticks[64];
static uint32_t sim_ms, sim_us_rem;

static uint32_t chip_page;
static uint8_t txbuf[32], rxbuf[32];
static uint32_t tx_count, rx_count, rx_pos;
static int spi_done;

static uint32_t chip_reads, chip_writes, unexpected_xfers;
static uint32_t gpio92_writes, gpio_writes;
static uint32_t min_read_ticks, max_read_ticks;
static uint32_t ticks_seen_mask;
static uint32_t sweep_ticks_mask;

static char sim_out[OUTPUT_SIZE];
static size_t sim_out_len;
static int sim_out_overflow;

static uint32_t reg_get(const uint8_t *regs, uint32_t off)
{
	uint32_t v;

	memcpy(&v, regs + off, sizeof(v));
	return v;
}

static void reg_set(uint8_t *regs, uint32_t off, uint32_t v)
{
	memcpy(regs + off, &v, sizeof(v));
}

static uint8_t chip_byte(uint32_t addr)
{
	return addr < CHIP_MEM_SIZE ? chip[addr] : 0xff;
}

static void chip_fill_report(uint8_t value)
{
	memset(chip + 0x22d00, value, 65);
}

static void chip_set_report_finger(uint8_t pressure)
{
	static const uint8_t rec[6] = {
		0x09,       /* id 1, status 1 */
		0x06,       /* x high: x = 100 */
		0x0c,       /* y high: y = 200 */
		0x48,       /* x low nibble 4, y low nibble 8 */
		0x0a,       /* width 10 */
		0           /* pressure filled in below */
	};

	chip_fill_report(0xff);
	memcpy(chip + 0x22d00, rec, 5);
	chip[0x22d05] = pressure;
}

static void chip_set_report_counter(uint8_t value)
{
	chip_fill_report(0xff);
	chip[0x22d00 + 63] = value;
}

static void sim_reset(int scenario)
{
	static const uint8_t fw[8] = { 0x0a, 0xf5, 0x12, 0x20, 0x02, 0xd0, 0x06, 0x40 };

	sim_scenario = scenario;
	sim_ms = 0;
	sim_us_rem = 0;
	chip_page = 0;
	tx_count = rx_count = rx_pos = 0;
	spi_done = 0;
	chip_reads = chip_writes = unexpected_xfers = 0;
	gpio92_writes = gpio_writes = 0;
	min_read_ticks = 1000;
	max_read_ticks = 0;
	ticks_seen_mask = 0;
	sweep_ticks_mask = 0;
	sim_out_len = 0;
	sim_out_overflow = 0;
	sim_out[0] = '\0';

	memset(chip, 0xff, sizeof(chip));
	memset(spi_regs, 0, sizeof(spi_regs));
	memset(gpio_regs, 0, sizeof(gpio_regs));
	memset(iocfg_rm_regs, 0, sizeof(iocfg_rm_regs));
	memset(topckgen_regs, 0, sizeof(topckgen_regs));
	memset(infracfg_regs, 0, sizeof(infracfg_regs));
	memset(gpio_raw, 0, sizeof(gpio_raw));
	memset(slip_by_ticks, 0, sizeof(slip_by_ticks));

	/* Deliberately wrong GPIO1 pad state before the probe: mode 5, output, IES off,
	 * pull-down on, pull-up/Schmitt off. Unrelated bits must be preserved. */
	reg_set(gpio_regs, 0x000, 0x00000422u);       /* DIR0: pin1 output plus unrelated bits */
	reg_set(gpio_regs, 0x300, 0x12345650u);       /* MODE0: pin1 nibble = 5 */
	reg_set(gpio_regs, 0x3b0, 0x00040000u);       /* MODE11: pin 92 is left alone */
	reg_set(iocfg_rm_regs, 0x060, 0xa5a50000u);   /* IES off */
	reg_set(iocfg_rm_regs, 0x080, 0xa5a50100u);   /* PD on */
	reg_set(iocfg_rm_regs, 0x0a0, 0xa5a50000u);   /* PU off */
	reg_set(iocfg_rm_regs, 0x100, 0xa5a50000u);   /* SMT off */

	/* A deterministic RAM window for the snapshot dump/diff. */
	for (uint32_t i = 0; i < 512; i++) {
		chip[0x22c00 + i] = (uint8_t)(0x21u + i * 3u);
	}
	for (uint32_t i = 0; i < 32; i++) {
		chip[0x22d50 + i] = (uint8_t)(0xa0u + i);
	}
	memcpy(chip + 0x22d78, fw, sizeof(fw));

	if (scenario == SC_ALIGNED_STATIC) {
		static const uint8_t rec[6] = { 0x11, 0x12, 0x2b, 0xcc, 0x0c, 0x37 };
		uint8_t filler[65];

		memset(filler, 0xff, sizeof(filler));
		memcpy(chip + 0x22d00, filler, sizeof(filler));
		memcpy(chip + 0x22d00, rec, sizeof(rec));
		gpio_raw[0] = 1u << 7;                /* static, GPIO1 stays low */
		gpio_raw[1] = 0x12345678u;
		gpio_raw[5] = (1u << 5) | (1u << 19);
	} else {
		chip_fill_report(0xff);
	}

	switch (scenario) {
	case SC_DEW_ACTIVE:
		for (uint32_t i = 0; i < 64; i++) {
			slip_by_ticks[i] = 1;
		}
		break;
	case SC_ALIGNED_STATIC:
		break;
	case SC_CLOCK_MIX:
		slip_by_ticks[2] = -1;            /* no valid header at 6.5 MHz */
		slip_by_ticks[4] = 1;             /* shifted at 3.25 MHz */
		slip_by_ticks[8] = 0;             /* aligned at 1.625 MHz */
		break;
	}
}

static void sim_advance_ms(void)
{
	sim_ms++;
	if (sim_scenario != SC_DEW_ACTIVE) {
		return;
	}

	switch (sim_ms) {
	case 100:
		gpio_raw[0] |= (1u << 1) | (1u << 23);
		gpio_raw[5] |= (1u << 19) | (1u << 31);    /* pin 191 is unreadable and must be masked */
		chip_set_report_finger(40);
		break;
	case 120:
		gpio_raw[0] &= ~((1u << 1) | (1u << 23));
		chip_set_report_finger(41);
		break;
	case 140:
		gpio_raw[0] |= 1u << 1;
		gpio_raw[5] &= ~((1u << 19) | (1u << 31));
		chip_fill_report(0xff);
		break;
	case 160:
		gpio_raw[0] &= ~(1u << 1);
		break;
	default:
		break;
	}

	if (sim_ms >= 300 && sim_ms <= 7200 && (sim_ms % 100u) == 0) {
		chip_set_report_counter((uint8_t)((sim_ms - 300u) / 100u + 1u));
	}
	if (sim_ms == 1500) {
		for (uint32_t i = 0; i < 40; i++) {
			chip[0x22c20 + i] ^= 0x55;
		}
	}
	if (sim_ms == 2500) {
		chip[0x22d51] ^= 0x01;
		chip[0x22d62] ^= 0x01;
	}
	if (sim_ms == 9000) {
		chip[0x22c10] ^= 0xff;
	}
}

static void sim_chip_read(uint32_t addr, uint32_t len, uint32_t ticks)
{
	int slip = ticks < 64 ? slip_by_ticks[ticks] : 0;
	uint32_t data_len;

	chip_reads++;
	if (ticks < min_read_ticks) {
		min_read_ticks = ticks;
	}
	if (ticks > max_read_ticks) {
		max_read_ticks = ticks;
	}
	ticks_seen_mask |= 1u << (ticks & 31u);
	if (addr >= 0x22d78 && addr < 0x22d80) {
		sweep_ticks_mask |= 1u << (ticks & 31u);
	}

	memset(rxbuf, 0, sizeof(rxbuf));
	if (slip < 0) {
		for (uint32_t i = 0; i < len && i < sizeof(rxbuf); i++) {
			rxbuf[i] = 0xff;
		}
		return;
	}

	data_len = len - 2 - (slip ? 1u : 0u);
	if (slip == 0) {
		for (uint32_t j = 0; j < data_len; j++) {
			rxbuf[2 + j] = chip_byte(addr + j);
		}
		return;
	}

	/* One bit late: the raw MISO stream is the desired byte stream shifted right one
	 * bit, with a leading 1 (as seen on dew: 0a f5 12 ... -> 85 7a 89 ...).  This is
	 * independent of how many bytes the controller clocks: raw[j] is the low half of
	 * data byte j plus the LSB of data byte j-1 in its top bit. */
	for (uint32_t j = 0; j < len - 2; j++) {
		uint8_t cur = chip_byte(addr + j);
		uint8_t raw = (uint8_t)(cur >> 1);

		if (j == 0) {
			raw |= 0x80u;
		} else {
			raw |= (uint8_t)((chip_byte(addr + j - 1) & 1u) << 7);
		}
		rxbuf[2 + j] = raw;
	}
}

static void sim_spi_perform(void)
{
	uint32_t cfg1 = reg_get(spi_regs, NVT_CFG1);
	uint32_t cfg2 = reg_get(spi_regs, NVT_CFG2);
	uint32_t len = ((cfg1 >> 16) & 0x1fu) + 1u;
	uint32_t ticks = (cfg2 & 0xffffu) + 1u;

	spi_done = 1;
	rx_count = 0;
	rx_pos = 0;
	memset(rxbuf, 0, sizeof(rxbuf));
	if (len > 32 || tx_count < len) {
		unexpected_xfers++;
		return;
	}

	if (len == 3 && txbuf[0] == 0xff) {
		chip_page = ((uint32_t)txbuf[1] << 15) | ((uint32_t)txbuf[2] << 7);
		rx_count = len;
		return;
	}
	if ((txbuf[0] & 0x80u) == 0 && len >= 3) {
		sim_chip_read(chip_page + (txbuf[0] & 0x7fu), len, ticks);
		rx_count = len;
		return;
	}

	/* Anything else would be a chip write or a bootloader opcode: the probe must not. */
	chip_writes++;
}

static int in_bank(uint64_t a, uint64_t base, size_t size, uint32_t *off)
{
	if (a < base || a - base >= size) {
		return 0;
	}
	*off = (uint32_t)(a - base);
	return 1;
}

static uint32_t rd32(uint64_t a)
{
	uint32_t off;

	if (in_bank(a, HAKIOS_SOC_SPI0, sizeof(spi_regs), &off)) {
		if (off == NVT_ST0) {
			return spi_done ? 1u : 0u;
		}
		if (off == NVT_RXD) {
			uint32_t v = 0;

			for (uint32_t b = 0; b < 4; b++) {
				uint32_t i = rx_pos + b;

				if (i < sizeof(rxbuf)) {
					v |= (uint32_t)rxbuf[i] << (8 * b);
				}
			}
			rx_pos += 4;
			return v;
		}
		return reg_get(spi_regs, off);
	}
	if (in_bank(a, HAKIOS_SOC_GPIO, sizeof(gpio_regs), &off)) {
		if (off >= 0x200 && off < 0x200 + 6 * 0x10 && ((off - 0x200) % 0x10) == 0) {
			return gpio_raw[(off - 0x200) / 0x10];
		}
		return reg_get(gpio_regs, off);
	}
	if (in_bank(a, NVT_IOCFG_RM_BASE, sizeof(iocfg_rm_regs), &off)) {
		return reg_get(iocfg_rm_regs, off);
	}
	if (in_bank(a, HAKIOS_SOC_TOPCKGEN, sizeof(topckgen_regs), &off)) {
		return reg_get(topckgen_regs, off);
	}
	if (in_bank(a, HAKIOS_SOC_INFRACFG_AO, sizeof(infracfg_regs), &off)) {
		return reg_get(infracfg_regs, off);
	}
	return 0;
}

static void wr32(uint64_t a, uint32_t v)
{
	uint32_t off;

	if (in_bank(a, HAKIOS_SOC_SPI0, sizeof(spi_regs), &off)) {
		if (off == NVT_CMD) {
			if (v & (1u << 2)) {               /* controller reset */
				tx_count = 0;
				rx_count = 0;
				rx_pos = 0;
				spi_done = 0;
			} else if (v == 0) {
				tx_count = 0;
				rx_count = 0;
				rx_pos = 0;
				spi_done = 0;
			}
			reg_set(spi_regs, off, v);
			if (v & 1u) {
				sim_spi_perform();
				reg_set(spi_regs, off, v & ~1u);
			}
			return;
		}
		if (off == NVT_TXD) {
			for (uint32_t b = 0; b < 4 && tx_count < sizeof(txbuf); b++) {
				txbuf[tx_count++] = (uint8_t)(v >> (8 * b));
			}
			return;
		}
		reg_set(spi_regs, off, v);
		return;
	}
	if (in_bank(a, HAKIOS_SOC_GPIO, sizeof(gpio_regs), &off)) {
		if (off == 0x008) {                     /* DIR0_CLR */
			reg_set(gpio_regs, 0x000, reg_get(gpio_regs, 0x000) & ~v);
		} else if (off == 0x004) {              /* DIR0_SET */
			reg_set(gpio_regs, 0x000, reg_get(gpio_regs, 0x000) | v);
		} else {
			reg_set(gpio_regs, off, v);
		}
		if (off == 0x3b0) {
			gpio92_writes++;
		}
		gpio_writes++;
		return;
	}
	if (in_bank(a, NVT_IOCFG_RM_BASE, sizeof(iocfg_rm_regs), &off)) {
		reg_set(iocfg_rm_regs, off, v);
		return;
	}
	if (in_bank(a, HAKIOS_SOC_TOPCKGEN, sizeof(topckgen_regs), &off)) {
		reg_set(topckgen_regs, off, v);
		return;
	}
	if (in_bank(a, HAKIOS_SOC_INFRACFG_AO, sizeof(infracfg_regs), &off)) {
		reg_set(infracfg_regs, off, v);
		return;
	}
}

static void out_putc(char c)
{
	if (sim_out_len + 1u < sizeof(sim_out)) {
		sim_out[sim_out_len++] = c;
		sim_out[sim_out_len] = '\0';
	} else {
		sim_out_overflow = 1;
	}
}

static void out(const char *s)
{
	while (*s) {
		out_putc(*s++);
	}
}

static void dbg_delay_us(uint32_t us)
{
	sim_us_rem += us;
	while (sim_us_rem >= 1000u) {
		sim_us_rem -= 1000u;
		sim_advance_ms();
	}
}

static int has(const char *needle)
{
	return strstr(sim_out, needle) != NULL;
}

static int count_of(const char *needle)
{
	int n = 0;
	size_t l = strlen(needle);
	const char *p = sim_out;

	while ((p = strstr(p, needle)) != NULL) {
		n++;
		p += l;
	}
	return n;
}

static void fail(const char *scenario, const char *what)
{
	fprintf(stderr, "FAIL [%s]: %s\n", scenario, what);
	fprintf(stderr, "output length %zu (overflow=%d)\n", sim_out_len, sim_out_overflow);
	exit(1);
}

static void check(const char *scenario, int ok, const char *what)
{
	if (!ok) {
		fail(scenario, what);
	}
}

static void dump_if_asked(const char *name)
{
	const char *dir = getenv("NVT_SIM_DUMP");

	if (dir && *dir) {
		char path[512];
		FILE *f;

		snprintf(path, sizeof(path), "%s/nvt_probe_sim_%s.log", dir, name);
		f = fopen(path, "w");
		if (f) {
			fwrite(sim_out, 1, sim_out_len, f);
			fclose(f);
		}
	}
}

static void run_probe(int scenario)
{
	sim_reset(scenario);
	nvt_touch_probe();
}

static void check_common(const char *name)
{
	uint32_t expected = (1u << 2) | (1u << 4) | (1u << 8);

	check(name, !sim_out_overflow && sim_out_len < 200000u, "output bounded under 200 KiB");
	check(name, has("pad before: MODE0=12345650 DIR0=00000422 DIN0="), "raw pad state before printed");
	check(name, has("MODE11(92)=00040000"), "GPIO92 mode printed in raw pad state");
	check(name, has("pad after: MODE0=12345600 DIR0=00000420 DIN0="), "pad state after has GPIO1 mode 0/input");
	check(name, has("pin1: mode=0 dir=0 din="), "GPIO1 decoded mode/direction");
	check(name, has("IES=1 PD=0 PU=1 SMT=1"), "GPIO1 input buffer/pull-up/Schmitt enabled");
	check(name, has("GPIO1 IES readback: 1 (enabled)"), "IES readback says enabled");
	check(name, reg_get(iocfg_rm_regs, 0x060) == 0xa5a50100u, "IES bit set, unrelated bits kept");
	check(name, reg_get(iocfg_rm_regs, 0x080) == 0xa5a50000u, "PD bit cleared, unrelated bits kept");
	check(name, reg_get(iocfg_rm_regs, 0x0a0) == 0xa5a50100u, "PU bit set, unrelated bits kept");
	check(name, reg_get(iocfg_rm_regs, 0x100) == 0xa5a50020u, "SMT bit set, unrelated bits kept");
	check(name, reg_get(gpio_regs, 0x300) == 0x12345600u, "MODE0 pin1 nibble cleared, others kept");
	check(name, reg_get(gpio_regs, 0x000) == 0x00000420u, "DIR0 pin1 cleared, others kept");
	check(name, reg_get(gpio_regs, 0x3b0) == 0x00040000u && gpio92_writes == 0, "GPIO92 register never written");
	check(name, chip_writes == 0 && unexpected_xfers == 0, "no chip/firmware writes or bad transfers");
	check(name, min_read_ticks >= 2, "no read faster than 9.6 MHz (ticks >= 2)");
	check(name, (ticks_seen_mask & expected) == expected, "ticks 2, 4 and 8 were read");
	check(name, (sweep_ticks_mask & expected) == expected, "clock sweep tested ticks 2, 4 and 8");
	check(name, has("reply shift across clocks: "), "shift change summary printed");
	check(name, has("selected: ticks "), "working clock/slip selected");
	check(name, count_of("\nstate @") == 45, "state printed once per second for 45 s");
	check(name, has("state @45s (0x22d50..0x22d6f):"), "state at 45 s printed");
	check(name, has("0x22d60:"), "state line at 0x22d60 printed");
	check(name, !has("state @46s"), "state did not run past 45 s");
	check(name, count_of("\nram @") == 45, "RAM snapshot status printed once per second");
	check(name, has("ram: snapshots=45 failures=0 "), "45 RAM snapshots succeeded");
	check(name, has("read-only: no chip/firmware writes; GPIO92 untouched (MODE11=00040000)"),
	      "read-only/GPIO92 final summary");
}

static void test_dew_active(void)
{
	const char *n = "dew-active";

	run_probe(SC_DEW_ACTIVE);
	dump_if_asked(n);
	check_common(n);

	check(n, count_of("-> shifted (one bit late)") == 3, "all three clocks classify as shifted");
	check(n, has("ticks 2 (6.5 MHz): raw 85 7a 89 10 01 68 03 20 | shifted 0a f5 12 20 02 d0 06 40"),
	      "raw one-bit-late reply matches dew probe 2");
	check(n, has("reply shift across clocks: unchanged (ticks 2=shifted, ticks 4=shifted, ticks 8=shifted)"),
	      "shift unchanged across clocks");
	check(n, has("selected: ticks 2 (6.5 MHz), shifted"), "selected ticks 2 shifted");
	check(n, has("report start: 65 bytes at 0x22d00"), "initial report dumped");
	check(n, has("0x22d00: ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff"), "initial raw report bytes");
	check(n, has("report change #1: 65 bytes at 0x22d00"), "first report change dumped raw");
	check(n, has("finger 1 status 1 x 100 y 200 w 10 p 40"), "finger from change 1 decoded");
	check(n, has("finger 1 status 1 x 100 y 200 w 10 p 41"), "finger from change 2 decoded");
	check(n, has("report change #64:"), "64th report change dumped raw");
	check(n, !has("report change #65:"), "65th report change raw dump capped");
	check(n, has("report raw dumps capped at 64 changes; still counting changes"), "report cap notice");
	check(n, has("report: polls=4500 ok=4500 failed=0 changes=73 with_fingers=2 finger_records=2 initial_fingers=0 dumps_shown=64 (cap 64)"),
	      "report counters after cap");
	check(n, has("GPIO1 edges: 4"), "four GPIO1 edges counted");
	check(n, has("GPIO1 edge 1 at 100 ms: low->high"), "first GPIO1 edge printed");
	check(n, has("GPIO1 edge 2 at 120 ms: high->low"), "second GPIO1 edge printed");
	check(n, has("GPIO1 edge 3 at 140 ms: low->high"), "third GPIO1 edge printed");
	check(n, has("GPIO1 edge 4 at 160 ms: high->low"), "fourth GPIO1 edge printed");
	check(n, has("GPIO toggled pins: pin 1 x 4, pin 23 x 2, pin 179 x 2"), "toggled pins listed");
	check(n, !has("pin 191"), "masked pin beyond 179 is not listed");
	check(n, has("0x22c20: 81 -> d4"), "changed RAM byte old->new printed");
	check(n, has("ram @2s: 41 byte(s) changed:"), "RAM diff counts 41 changed bytes");
	check(n, has("... 25 more changed byte(s) not shown"), "RAM diff line cap per snapshot");
	check(n, has("0x22d51: a1 -> a0"), "state byte diff at 0x22d51 printed");
	check(n, has("0x22d62: b2 -> b3"), "state byte diff at 0x22d62 printed");
	check(n, has("0x22c10: 51 -> ae"), "single RAM byte diff at 0x22c10 printed");
	check(n, has("ram @10s: no change"), "RAM reports no change in quiet seconds");
	check(n, has("ram: snapshots=45 failures=0 diff_snapshots=9 changed_byte_events=51 distinct_changed_bytes=44 of 512"),
	      "RAM diff counters");

	printf("ok %s (%zu bytes)\n", n, sim_out_len);
}

static void test_aligned_static(void)
{
	const char *n = "aligned-static";

	run_probe(SC_ALIGNED_STATIC);
	dump_if_asked(n);
	check_common(n);

	check(n, count_of("-> aligned") == 3, "all three clocks classify as aligned");
	check(n, has("reply shift across clocks: unchanged (ticks 2=aligned, ticks 4=aligned, ticks 8=aligned)"),
	      "aligned shift unchanged");
	check(n, has("selected: ticks 2 (6.5 MHz), aligned"), "selected aligned at ticks 2");
	check(n, has("report start: 65 bytes at 0x22d00"), "initial report dumped");
	check(n, has("fingers: 1"), "initial report has one finger");
	check(n, has("finger 2 status 1 x 300 y 700 w 12 p 55"), "initial finger decoded");
	check(n, has("report: polls=4500 ok=4500 failed=0 changes=0 with_fingers=0 finger_records=0 initial_fingers=1 dumps_shown=0 (cap 64)"),
	      "static report produces no changes");
	check(n, has("ram @1s: no change"), "static RAM unchanged");
	check(n, has("ram: snapshots=45 failures=0 diff_snapshots=0 changed_byte_events=0 distinct_changed_bytes=0 of 512"),
	      "static RAM counters zero");
	check(n, has("GPIO1 edges: 0"), "no GPIO1 edges");
	check(n, has("GPIO toggled pins: none"), "no toggled pins");

	printf("ok %s (%zu bytes)\n", n, sim_out_len);
}

static void test_clock_mix(void)
{
	const char *n = "clock-mix";

	run_probe(SC_CLOCK_MIX);
	dump_if_asked(n);
	check_common(n);

	check(n, has("ticks 2 (6.5 MHz): raw") && has("-> no valid firmware header"), "ticks 2 rejected");
	check(n, has("ticks 4 (3.25 MHz): raw") && has("-> shifted (one bit late)"), "ticks 4 shifted");
	check(n, has("ticks 8 (1.625 MHz): raw") && has("-> aligned"), "ticks 8 aligned");
	check(n, has("reply shift across clocks: CHANGED (ticks 2=no reply, ticks 4=shifted, ticks 8=aligned)"),
	      "shift change reported");
	check(n, has("selected: ticks 4 (3.25 MHz), shifted"), "selected first working clock");
	check(n, has("report: polls=4500 ok=4500 failed=0 changes=0 with_fingers=0 finger_records=0 initial_fingers=0"),
	      "static chip report unchanged");
	check(n, has("ram: snapshots=45 failures=0 diff_snapshots=0 changed_byte_events=0 distinct_changed_bytes=0 of 512"),
	      "static RAM unchanged");
	check(n, has("GPIO1 edges: 0") && has("GPIO toggled pins: none"), "no GPIO activity");

	printf("ok %s (%zu bytes)\n", n, sim_out_len);
}

int main(void)
{
	test_dew_active();
	test_aligned_static();
	test_clock_mix();
	printf("nvt_probe_sim: all scenarios passed\n");
	return 0;
}
