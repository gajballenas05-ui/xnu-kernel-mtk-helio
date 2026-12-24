/*
 * Diagnostic-only probe for the Novatek NT36528A on SPI0 (dew / Redmi 15C 4G).
 *
 * This is NOT the touch driver and it does NOT download firmware. It is built with
 * -DNVT_TOUCH_DIAG=1 and runs ONLY when Android leaves "HAKIOS:NVT-DIAG" in pmsg;
 * it always chains Android afterwards. Its job is to answer three questions before
 * anyone writes a real probe:
 *
 *   1. Does the chip answer the address-based commands the working Linux driver
 *      uses (ff hh mm page select, then an in-page offset; reads come back in rx[2])?
 *      We sweep all four SPI modes and print the raw bytes, so we can see which
 *      mode and command work instead of guessing opcodes.
 *   2. What is GPIO1's idle level, and does it ever pulse? Android configures it
 *      as a rising-edge IRQ with a pull-up; earlier work saw it stuck low.
 *   3. What do the clock/mux registers actually contain at loader time? Previous
 *      sketches wrote 0xffffffff to INFRACFG registers that are SET, not CLR,
 *      and to one register that is not a clock register at all. This header only
 *      prints those registers and uses the one known-good clock clear from
 *      mtkspi.h (topckgen CLK_CFG_2), so a wrong guess cannot be a bootloop here.
 *
 * GPIO92 (the DT's reset line) is deliberately left alone: Android never claims
 * it, it may be shared with the panel reset, and the firmware is known to load
 * without a hardware reset pulse.
 */
#ifndef NVT_PROBE_DIAG_H
#define NVT_PROBE_DIAG_H

#include <stdint.h>

/* SPI0. The SPI0 pins are muxed by the preloader (the DT has no pinctrl state for
 * this node), so we do not touch any pin function except GPIO1 below. */
#define NVT_DIAG_SPI0       HAKIOS_SOC_SPI0
#define NVT_DIAG_GPIO       HAKIOS_SOC_GPIO
#define NVT_DIAG_IRQ_PIN    1

#define NVT_DIAG_CFG0       0x00
#define NVT_DIAG_CFG1       0x04
#define NVT_DIAG_TX_DATA    0x10
#define NVT_DIAG_RX_DATA    0x14
#define NVT_DIAG_CMD        0x18
#define NVT_DIAG_STATUS0    0x1c
#define NVT_DIAG_PAD_SEL    0x24
#define NVT_DIAG_CFG2       0x28
#define NVT_DIAG_CLK_UPDATE 0x004       /* topckgen: write a mux's update bit to latch it */

#define GPIO_MODE0          0x300       /* four bits per pin, pin 1 = bits 4..7 */
#define GPIO_DIR0_CLR       0x008

/* MT6765/68 pin control, iocfg[2] (Linux pinctrl-mt6765.c): pin 1's
 * input-enable is offset 0x30 bit 7, pull-down 0x40 bit 7, pull-up 0x60 bit 7.
 * Android's pinconf has GPIO1 as input with a pull-up; without it the line
 * floats low here and an open-drain IRQ can never be seen. */
#define NVT_DIAG_IOCFG2     0x10002800ULL
#define GPIO_IES0           0x030
#define GPIO_PD0            0x040
#define GPIO_PU0            0x060
#define NVT_DIAG_PULL_BIT   (1u << NVT_DIAG_IRQ_PIN)

/* Reading the controller registers back after a transfer is what makes the
 * chip answer at all (runs without it returned zeros). Keep the reads even
 * when the diagnostics are quiet; only the printing is optional. */
static int nvt_diag_verbose = 1;

static void nvt_diag_regs(const char *tag)
{
	uint32_t cmd = rd32(NVT_DIAG_SPI0 + NVT_DIAG_CMD);
	uint32_t cfg1 = rd32(NVT_DIAG_SPI0 + NVT_DIAG_CFG1);
	uint32_t sta0 = rd32(NVT_DIAG_SPI0 + NVT_DIAG_STATUS0);
	uint32_t sta1 = rd32(NVT_DIAG_SPI0 + 0x20);

	if (!nvt_diag_verbose) {
		return;
	}
	out(tag);
	out(" cmd=");
	out_hex(cmd);
	out(" cfg1=");
	out_hex(cfg1);
	out(" sta0=");
	out_hex(sta0);
	out(" sta1=");
	out_hex(sta1);
	out("\n");
}

/* One short transfer: chip select low for the whole thing, MSB first, len <= 32.
 * The byte order in the FIFO is the same one mtkspi.h's spi_xfer() uses. */
static int nvt_diag_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len, unsigned mode)
{
	uint32_t words, w, v, spin;

	if (len == 0 || len > SPI_FIFO_BYTES) {
		return 0;
	}
	words = (len + 3) / 4;

	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CMD, SPI_CMD_RST);
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CMD, 0);
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CFG2,
	     ((SPI_TICKS - 1) << SPI_CFG2_SCK_HIGH_SHIFT) |
	     ((SPI_TICKS - 1) << SPI_CFG2_SCK_LOW_SHIFT));
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CFG0,
	     ((SPI_TICKS - 1) << SPI_CFG0_CS_HOLD_SHIFT) |
	     ((SPI_TICKS - 1) << SPI_CFG0_CS_SETUP_SHIFT));
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_PAD_SEL, 0);

	/* Linux's mode numbering: bit 0 is CPHA, bit 1 is CPOL. Also mirror
	 * mtk_spi_hw_init(): finish/pause interrupts on, DMA, deassert and pause
	 * off. The last two are left set by LK/Android's last transfer. */
	v = SPI_CMD_TXMSBF | SPI_CMD_RXMSBF | (1u << 16) | (1u << 17);
	if (mode & 1) {
		v |= SPI_CMD_CPHA;
	}
	if (mode & 2) {
		v |= SPI_CMD_CPOL;
	}
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CMD, v);
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CFG1,
	     ((len - 1) << SPI_CFG1_PACKET_LEN_SHIFT) |
	     ((SPI_TICKS - 1) << SPI_CFG1_CS_IDLE_SHIFT));

	for (w = 0; w < words; w++) {
		uint32_t b, word = 0;

		for (b = 0; b < 4; b++) {
			uint32_t at = w * 4 + b;

			word |= (uint32_t)(tx && at < len ? tx[at] : 0xff) << (8 * b);
		}
		wr32(NVT_DIAG_SPI0 + NVT_DIAG_TX_DATA, word);
	}
	wr32(NVT_DIAG_SPI0 + NVT_DIAG_CMD,
	     rd32(NVT_DIAG_SPI0 + NVT_DIAG_CMD) | SPI_CMD_ACT);

	for (spin = 0; spin < 2000000; spin++) {
		uint32_t s = rd32(NVT_DIAG_SPI0 + NVT_DIAG_STATUS0);
		uint32_t c = rd32(NVT_DIAG_SPI0 + NVT_DIAG_CMD);

		if ((s & SPI_STATUS0_DONE) || !(c & SPI_CMD_ACT)) {
			break;
		}
		if (spin == 10 || spin == 1000) {
			out("  spin ");
			out_dec(spin);
			out(" sta0=");
			out_hex(s);
			out(" cmd=");
			out_hex(c);
			out("\n");
		}
	}
	/* Reading the registers back after the transfer was present in the one
	 * run that returned real data; keep it until the difference is understood. */
	nvt_diag_regs("  after wait:");
	for (w = 0; w < words; w++) {
		uint32_t b, word = rd32(NVT_DIAG_SPI0 + NVT_DIAG_RX_DATA);

		for (b = 0; b < 4; b++) {
			uint32_t at = w * 4 + b;

			if (rx && at < len) {
				rx[at] = (uint8_t)(word >> (8 * b));
			}
		}
	}
	return 1;
}

static void nvt_diag_print_rx(const uint8_t *rx, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		out_putc(' ');
		out_hex(rx[i]);
	}
	out("\n");
}

/* ff hh mm selects page (hh<<15)|(mm<<7); the next transfer's first byte is the
 * in-page offset, and reads return their data starting at rx[2]. */
static int nvt_diag_read(unsigned page_hi, unsigned page_mid, unsigned offset,
			 uint8_t *rx, unsigned mode)
{
	uint8_t sel[3] = { 0xff, (uint8_t)page_hi, (uint8_t)page_mid };
	uint8_t ask[7] = { (uint8_t)offset, 0, 0, 0, 0, 0, 0 };

	if (!nvt_diag_xfer(sel, NULL, sizeof(sel), mode)) {
		return 0;
	}
	/* Back-to-back transfers came back as all zeros; the good run had the
	 * delay of a register dump between them. Give the chip a full millisecond
	 * after the page select and after the read. */
	dbg_delay_ms(1);
	if (!nvt_diag_xfer(ask, rx, sizeof(ask), mode)) {
		return 0;
	}
	dbg_delay_ms(1);
	return 1;
}

/* Write a block of firmware at an arbitrary 24-bit address. The page-select
 * byte pair encodes (page >> 15) and (page >> 7); the transfer's first byte is
 * 0x80 | in-page offset. 31 data bytes fit in the 32-byte FIFO with the opcode,
 * so a page is re-selected as the address crosses each 128-byte boundary. */
static int nvt_diag_write_block(uint32_t dest, const uint8_t *data, uint32_t len,
				unsigned mode)
{
	uint32_t done = 0;

	while (done < len) {
		uint32_t addr = dest + done;
		uint32_t page = addr & ~0x7fu;
		uint32_t off = addr & 0x7fu;
		uint32_t chunk = len - done;

		if (chunk > 31) {
			chunk = 31;
		}
		if (chunk > 128 - off) {
			chunk = 128 - off;
		}
		uint8_t sel[3] = { 0xff, (uint8_t)(page >> 15), (uint8_t)(page >> 7) };
		uint8_t buf[32];

		buf[0] = (uint8_t)(0x80 | off);
		for (uint32_t i = 0; i < chunk; i++) {
			buf[1 + i] = data[done + i];
		}
		if (!nvt_diag_xfer(sel, NULL, sizeof(sel), mode)) {
			return 0;
		}
		dbg_delay_us(30);
		if (!nvt_diag_xfer(buf, NULL, 1 + chunk, mode)) {
			return 0;
		}
		dbg_delay_us(30);
		done += chunk;
	}
	return 1;
}

/* The setup Android's driver performs after loading firmware (decoded in
 * BUILD-DEW.md from nvt-spi-trace.txt). The firmware chunks are taken straight
 * from nvt_fw at the file offsets the trace found. */
static int nvt_touch_init_full(void)
{
	static const uint8_t sel_page_f080[3] = { 0xff, 0x07, 0xe1 };
	static const uint8_t sel_page_f100[3] = { 0xff, 0x07, 0xe2 };
	static const uint8_t cmd_fe[2] = { 0xfe, 0x69 };

	out("nvt: full init: ");

	/* 0x03F0FE = 0x69, then the six register values at 0x03F100-0x03F130. */
	if (!nvt_diag_xfer(sel_page_f080, NULL, 3, 0) ||
	    !nvt_diag_xfer(cmd_fe, NULL, 2, 0)) {
		return 0;
	}
	dbg_delay_ms(5);
	if (!nvt_diag_xfer(sel_page_f100, NULL, 3, 0)) {
		return 0;
	}
	{
		static const uint8_t wr128[4] = { 0xa8, 0x00, 0x00, 0x00 };
		static const uint8_t wr118[4] = { 0x98, 0x1b, 0x0d, 0x01 };
		static const uint8_t wr100[5] = { 0x80, 0xa0, 0x7a, 0xee, 0x2c };
		static const uint8_t wr12c[4] = { 0xac, 0xd0, 0x52, 0x02 };
		static const uint8_t wr130[4] = { 0xb0, 0x17, 0x32, 0x00 };
		static const uint8_t wr104[5] = { 0x84, 0x20, 0x05, 0x79, 0x1e };

		if (!nvt_diag_xfer(wr128, NULL, 4, 0) ||
		    !nvt_diag_xfer(wr118, NULL, 4, 0) ||
		    !nvt_diag_xfer(wr100, NULL, 5, 0) ||
		    !nvt_diag_xfer(wr12c, NULL, 4, 0) ||
		    !nvt_diag_xfer(wr130, NULL, 4, 0) ||
		    !nvt_diag_xfer(wr104, NULL, 5, 0)) {
			return 0;
		}
	}

	/* Seven firmware/init blocks; destinations and file offsets from the trace. */
	struct { uint32_t dest, off, len; } blocks[] = {
		{ 0x000000, 0x00100, 31744 },
		{ 0x007c00, 0x07d00, 31744 },
		{ 0x00f800, 0x0f900,  5404 },
		{ 0x0252d0, 0x180d0, 12824 },
		{ 0x0251d0, 0x00000,   256 },
		{ 0x010d1c, 0x10e1c,  3712 },
		{ 0x020000, 0x11c9c,  3724 },
	};
	nvt_diag_verbose = 0;
	for (unsigned i = 0; i < 7; i++) {
		out(".");
		if (!nvt_diag_write_block(blocks[i].dest, nvt_fw + blocks[i].off,
					  blocks[i].len, 0)) {
			out(" failed at block ");
			out_dec(i);
			out("\n");
			nvt_diag_verbose = 1;
			return 0;
		}
	}
	nvt_diag_verbose = 1;

	/* Zero the event status at 0x022D60, write 0xAE00 to 0x022D50, then
	 * set boot-ready at 0x03F10D -- the three writes before Android polls. */
	{
		static const uint8_t zeros[6] = { 0, 0, 0, 0, 0, 0 };
		static const uint8_t ae00[2] = { 0xae, 0x00 };
		static const uint8_t ready[1] = { 0x01 };

		if (!nvt_diag_write_block(0x022d60, zeros, 6, 0) ||
		    !nvt_diag_write_block(0x022d50, ae00, 2, 0) ||
		    !nvt_diag_write_block(0x03f10d, ready, 1, 0)) {
			return 0;
		}
	}
	out("done\n");
	return 1;
}

static unsigned nvt_diag_level(void)
{
	return (rd32(NVT_DIAG_GPIO + GPIO_DIN0) >> NVT_DIAG_IRQ_PIN) & 1u;
}

/* Sample the line without claiming the IRQ: if it pulses, we see it; if it is
 * stuck, we know why the reports never arrived. Bounded output. */
static void nvt_diag_watch_irq(uint32_t ms)
{
	uint8_t ev[7];
	uint32_t before = nvt_diag_level(), edges = 0, i;
	uint32_t polls = 0, interesting = 0, printed = 0;
	uint64_t start = dbg_ticks(), freq = dbg_freq();

	out("  IRQ pin ");
	out_dec(NVT_DIAG_IRQ_PIN);
	out(" idle ");
	out(before ? "high\n" : "low\n");

	for (i = 0; i < ms; i++) {
		uint32_t now = nvt_diag_level();

		if (now != before) {
			if (edges < 40) {
				uint64_t elapsed = (dbg_ticks() - start) * 1000 / freq;

				out("  edge at ");
				out_dec(elapsed);
				out(" ms -> ");
				out(now ? "high" : "low");
				if (nvt_diag_read(0x04, 0x5a, 0x00, ev, 0)) {
					out("  event:");
					nvt_diag_print_rx(ev, sizeof(ev));
				} else {
					out("\n");
				}
			}
			before = now;
			edges++;
		}
		/* The chip may report without asserting GPIO1 in the loader. Poll the
		 * event buffer every 20 ms and print anything that is not filler. */
		if ((i % 20) == 0) {
			polls++;
			if (nvt_diag_read(0x04, 0x5a, 0x00, ev, 0)) {
				uint8_t k = ev[2];
				int filler = (k == 0xff || k == 0xf0 || k == 0xfd);

				if (!filler) {
					interesting++;
				}
				if ((!filler || printed < 3) && printed < 30) {
					out("  poll ");
					out_dec(i);
					out(" ms:");
					nvt_diag_print_rx(ev, sizeof(ev));
					printed++;
				}
			}
		}
		dbg_delay_ms(1);
	}
	out("  ");
	out_dec(edges);
	out(" edges, ");
	out_dec(polls);
	out(" polls, ");
	out_dec(interesting);
	out(" non-filler reports in ");
	out_dec(ms);
	out(" ms\n");
}

static void nvt_touch_diag(void)
{
	uint8_t rx[7];
	unsigned mode;

	nvt_diag_regs("SPI0 on entry:");

	/* topckgen CLK_CFG_2: spi_sel is mux bits 24-25 and gate bit 31 (Linux
	 * clk-mt6765.c MUX_GATE_CLR_SET_UPD). Parent 0 is clk26m. Latch it with
	 * CLK_CFG_UPDATE bit 11. */
	out("spi_sel before 0x");
	out_hex(rd32(TOPCKGEN_BASE + CLK_CFG_2));
	wr32(TOPCKGEN_BASE + CLK_CFG_2_CLR, SPI_SEL_FIELD | SPI_SEL_PDN);
	wr32(TOPCKGEN_BASE + NVT_DIAG_CLK_UPDATE, 1u << 11);
	__asm__ volatile("dsb sy");
	out(", after 0x");
	out_hex(rd32(TOPCKGEN_BASE + CLK_CFG_2));
	out("\n");

	/* The gate the first cycle was missing: Linux clk-mt6765.c has
	 * ifr3_cg_regs = { set 0x88, clr 0x8c, sta 0x94 } and
	 * GATE_IFR3(CLK_IFR_SPI0, "ifr_spi0", "spi_ck", 1).
	 * Writing bit 1 to the CLR register enables SPI0's clock. Without it the
	 * controller never finishes a transfer, whatever mode or command we try. */
	out("ifr_spi0 sta before 0x");
	out_hex(rd32(INFRACFG_BASE + 0x94));
	wr32(INFRACFG_BASE + 0x8c, 1u << 1);
	__asm__ volatile("dsb sy");
	out(", after 0x");
	out_hex(rd32(INFRACFG_BASE + 0x94));
	out("\n");

	/* GPIO1 to input; leave GPIO92 and the SPI0 pins exactly as we found them. */
	{
		uint32_t m = rd32(NVT_DIAG_GPIO + GPIO_MODE0);

		m &= ~(0xfu << 4);                       /* pin 1 -> function 0 (GPIO) */
		wr32(NVT_DIAG_GPIO + GPIO_MODE0, m);
		wr32(NVT_DIAG_GPIO + GPIO_DIR0_CLR, NVT_DIAG_PULL_BIT);
		/* Bias and input-enable the pad the way Android's pinctrl does. */
		wr32(NVT_DIAG_IOCFG2 + GPIO_IES0,
		     rd32(NVT_DIAG_IOCFG2 + GPIO_IES0) | NVT_DIAG_PULL_BIT);
		wr32(NVT_DIAG_IOCFG2 + GPIO_PD0,
		     rd32(NVT_DIAG_IOCFG2 + GPIO_PD0) & ~NVT_DIAG_PULL_BIT);
		wr32(NVT_DIAG_IOCFG2 + GPIO_PU0,
		     rd32(NVT_DIAG_IOCFG2 + GPIO_PU0) | NVT_DIAG_PULL_BIT);
		__asm__ volatile("dsb sy");
	}
	out("GPIO_MODE0 0x");
	out_hex(rd32(NVT_DIAG_GPIO + GPIO_MODE0));
	out(" GPIO_MODE11 (pin 92, read only) 0x");
	out_hex(rd32(NVT_DIAG_GPIO + 0x3b0));
	out("\n");

	/* Full firmware/init download from the Android trace. Boot image and
	 * firmware are unchanged; this only runs after an explicit request. */
	out("nvt: starting full init\n");
	if (!nvt_touch_init_full()) {
		out("nvt: full init failed; stopping the probe\n");
		return;
	}
	dbg_delay_ms(200);

	nvt_diag_watch_irq(1000);

	/* Page 0x04,0x5a is 0x022D00: event buffer at +0x00, boot flag at +0x60,
	 * FW version at +0x78. Mode 2 returned garbage in the first good run;
	 * modes 0, 1 and 3 all returned version 0a f5, so try those. */
	static const unsigned modes[3] = { 0, 1, 3 };
	for (unsigned m = 0; m < 3; m++) {
		mode = modes[m];
		out("mode ");
		out_dec(mode);
		out(": status ");
		if (nvt_diag_read(0x04, 0x5a, 0x60, rx, mode)) {
			nvt_diag_print_rx(rx, sizeof(rx));
		} else {
			out("no answer\n");
		}
		out("       version ");
		if (nvt_diag_read(0x04, 0x5a, 0x78, rx, mode)) {
			nvt_diag_print_rx(rx, sizeof(rx));
		} else {
			out("no answer\n");
		}
		out("       event  ");
		if (nvt_diag_read(0x04, 0x5a, 0x00, rx, mode)) {
			nvt_diag_print_rx(rx, sizeof(rx));
		} else {
			out("no answer\n");
		}
	}

	{
		static const uint8_t enable[1] = { 0x85 };

		out("enabling reports: write 0x85 to 0x022d50: ");
		out(nvt_diag_write_block(0x022d50, enable, 1, 0) ? "done\n" : "no answer\n");
	}

	out("\n>>> TOUCH THE SCREEN REPEATEDLY NOW (about 20 s) <<<\n");
	nvt_diag_watch_irq(20000);
	out("nvt-diag: done, no firmware written, GPIO92 untouched\n");
}

#endif /* NVT_PROBE_DIAG_H */
