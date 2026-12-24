/*
 * Novatek NT36528A on SPI0: probe 6, reset, firmware load, touch.
 *
 * Replays the bring-up in Android's SPI trace (nvt-spi-trace.txt) at 3.25 MHz, mode 0, waiting out
 * each transfer before reading the "done" flag (probe 5).  Writes go to the touch chip only; its
 * firmware lives in RAM and Android loads it again.  No pad and not GPIO92 is written.
 * nvt_fw.h is made from nvt_touchfw.bin and holds nvt_fw_image[].
 */
#ifndef NVT_PROBE_H
#define NVT_PROBE_H

#include <stdint.h>
#include "nvt_fw.h"

#ifndef HAKIOS_SOC_SPI0
#define HAKIOS_SOC_SPI0         0x1100a000ull
#endif
#ifndef HAKIOS_SOC_INFRACFG_AO
#define HAKIOS_SOC_INFRACFG_AO  0x10001000ull
#endif
#ifndef HAKIOS_SOC_TOPCKGEN
#define HAKIOS_SOC_TOPCKGEN     0x10000000ull
#endif

#define NVT_SPI     HAKIOS_SOC_SPI0
#define NVT_CFG0    0x00
#define NVT_CFG1    0x04
#define NVT_TXD     0x10
#define NVT_RXD     0x14
#define NVT_CMD     0x18
#define NVT_ST0     0x1c
#define NVT_ST1     0x20
#define NVT_PAD     0x24
#define NVT_CFG2    0x28

#define NVT_TICKS   4u          /* 26 MHz / 8 = 3.25 MHz: replies on time */
#define NVT_WATCH_MS 45000u

static uint32_t nvt_fail;       /* transfers that did not finish */

static void nvt_hex(uint32_t v, int digits)
{
	for (int i = digits - 1; i >= 0; i--) {
		out_putc("0123456789abcdef"[(v >> (4 * i)) & 15]);
	}
}

static void nvt_dec(uint32_t v)
{
	char b[11];
	int n = 0;

	do {
		b[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	while (n) {
		out_putc(b[--n]);
	}
}

static void nvt_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t words = (len + 3) / 4, t = NVT_TICKS - 1, i;

	wr32(NVT_SPI + NVT_CMD, 1u << 2);
	wr32(NVT_SPI + NVT_CMD, 0);
	wr32(NVT_SPI + NVT_CFG2, t | (t << 16));
	wr32(NVT_SPI + NVT_CFG0, t | (t << 16));
	wr32(NVT_SPI + NVT_PAD, 0);
	wr32(NVT_SPI + NVT_CMD, (1u << 12) | (1u << 13));
	wr32(NVT_SPI + NVT_CFG1, ((len - 1) << 16) | t);
	for (uint32_t w = 0; w < words; w++) {
		uint32_t v = 0;

		for (uint32_t b = 0; b < 4; b++) {
			i = w * 4 + b;
			v |= (uint32_t)(i < len ? tx[i] : 0) << (8 * b);
		}
		wr32(NVT_SPI + NVT_TXD, v);
	}
	wr32(NVT_SPI + NVT_CMD, rd32(NVT_SPI + NVT_CMD) | 1u);
#if defined(__aarch64__)
	__asm__ volatile("dsb sy");
#endif
	dbg_delay_us(len * 16 * NVT_TICKS / 26 + 20);
	for (i = 0; i < 5000 && !(rd32(NVT_SPI + NVT_ST0) & 1u); i++) {
		dbg_delay_us(1);
	}
	if (i == 5000) {
		nvt_fail++;
	}
	for (uint32_t w = 0; w < words; w++) {
		uint32_t v = rd32(NVT_SPI + NVT_RXD);

		for (uint32_t b = 0; b < 4; b++) {
			if (rx && w * 4 + b < len) {
				rx[w * 4 + b] = (uint8_t)(v >> (8 * b));
			}
		}
	}
}

/* Both directions in pieces that stay inside one 128-byte page. */
static void nvt_move(uint32_t addr, const uint8_t *src, uint8_t *dst, uint32_t n)
{
	while (n) {
		uint8_t page[3] = { 0xff, (uint8_t)(addr >> 15), (uint8_t)(addr >> 7) };
		uint8_t tx[32], rx[32];
		uint32_t k = 0x80u - (addr & 0x7fu), most = src ? 31u : 30u;

		k = k > most ? most : k;
		k = k > n ? n : k;
		nvt_xfer(page, 0, 3);
		for (int i = 0; i < 32; i++) {
			tx[i] = 0;
			rx[i] = 0;
		}
		tx[0] = (uint8_t)((addr & 0x7f) | (src ? 0x80 : 0));
		for (uint32_t i = 0; src && i < k; i++) {
			tx[1 + i] = src[i];
		}
		nvt_xfer(tx, rx, src ? k + 1 : k + 2);
		for (uint32_t i = 0; dst && i < k; i++) {
			dst[i] = rx[2 + i];
		}
		addr += k;
		n -= k;
		if (src) {
			src += k;
		} else {
			dst += k;
		}
	}
}

static void nvt_show(const char *tag, uint32_t addr, uint32_t n)
{
	uint8_t d[16];

	nvt_move(addr, 0, d, n);
	out(tag);
	for (uint32_t i = 0; i < n; i++) {
		out_putc(' ');
		nvt_hex(d[i], 2);
	}
	out("\n");
}

struct nvt_seg { uint32_t addr, off, len; uint8_t first[8]; };

/* first[] is what Android sent, from the trace: it catches a wrong image before the chip is touched. */
static const struct nvt_seg nvt_segs[5] = {
	{ 0x00000, 0x00100, 68892, { 0x48, 0x00, 0x01, 0xea, 0x40, 0x00, 0x00, 0x09 } },
	{ 0x252d0, 0x180d0, 12824, { 0x1c, 0x0d, 0x01, 0x00, 0x7f, 0x0e, 0x00, 0x00 } },
	{ 0x251d0, 0x00000, 256, { 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
	{ 0x10d1c, 0x10e1c, 3712, { 0x3c, 0x0f, 0xfc, 0x6e, 0xdd, 0x9e, 0x3c, 0x0f } },
	{ 0x20000, 0x11c9c, 3724, { 0xfe, 0x5c, 0x42, 0x10, 0x08, 0x73, 0x98, 0x13 } },
};

static int nvt_bring_up(void)
{
	static const struct { uint32_t addr, len; uint8_t d[4]; } set[6] = {
		{ 0x3f128, 3, { 0x00, 0x00, 0x00 } },       { 0x3f118, 3, { 0x1b, 0x0d, 0x01 } },
		{ 0x3f100, 4, { 0xa0, 0x7a, 0xee, 0x2c } }, { 0x3f12c, 3, { 0xd0, 0x52, 0x02 } },
		{ 0x3f130, 3, { 0x17, 0x32, 0x00 } },       { 0x3f104, 4, { 0x20, 0x05, 0x79, 0x1e } },
	};
	static const uint8_t reset = 0x69, zero[6] = { 0 }, ae[2] = { 0xae, 0x00 }, boot = 0x01, host = 0x85;
	uint8_t state = 0, back[16];

	for (int s = 0; s < 5; s++) {
		for (int i = 0; i < 8; i++) {
			if (nvt_fw_image[nvt_segs[s].off + i] != nvt_segs[s].first[i]) {
				out("nvt_fw.h does not match Android's trace: chip not touched\n");
				return 0;
			}
		}
	}
	nvt_show("before: state", 0x22d60, 2);
	nvt_move(0x3f0fe, &reset, 0, 1);
	dbg_delay_us(5000);
	for (int i = 0; i < 6; i++) {
		nvt_move(set[i].addr, set[i].d, 0, set[i].len);
	}
	for (int s = 0; s < 5; s++) {
		const struct nvt_seg *g = &nvt_segs[s];
		uint32_t bad = 0;

		nvt_move(g->addr, nvt_fw_image + g->off, 0, g->len);
		nvt_move(g->addr, 0, back, 16);
		for (int i = 0; i < 16; i++) {
			bad += back[i] != nvt_fw_image[g->off + i];
		}
		out("segment at 0x"); nvt_hex(g->addr, 5);
		out(": sent "); nvt_dec(g->len);
		out(", first 16 read back with "); nvt_dec(bad); out(" differences\n");
	}
	nvt_move(0x22d60, zero, 0, 6);
	nvt_move(0x22d50, ae, 0, 2);
	nvt_move(0x3f10d, &boot, 0, 1);
	for (int i = 0; i < 100 && (state < 0xa1 || state > 0xaf); i++) {
		dbg_delay_us(5000);
		nvt_move(0x22d60, 0, &state, 1);
	}
	out("state after boot: "); nvt_hex(state, 2);
	out(", unfinished transfers: "); nvt_dec(nvt_fail); out("\n");
	nvt_show("firmware info:", 0x22d78, 8);
	if (state < 0xa1 || state > 0xaf) {
		return 0;
	}
	dbg_delay_us(40000);
	nvt_move(0x22d50, &host, 0, 1);         /* Android's last step */
	dbg_delay_us(20000);
	return 1;
}

__attribute__((unused)) static void nvt_touch_probe(void)
{
	static const uint32_t gates[4] = { 0x8c, 0xa8, 0xc4, 0x84 };
	uint8_t rep[65], prev[65];
	uint32_t edges = 0, changes = 0, lines = 0, level;

	out("\n=== Novatek NT36528A on SPI0: probe 6, firmware load and touch ===\n");
	for (int i = 0; i < 4; i++) {
		wr32(HAKIOS_SOC_INFRACFG_AO + gates[i], 0xffffffffu);
	}
	wr32(HAKIOS_SOC_TOPCKGEN + 0x68, (3u << 24) | (1u << 31));
	nvt_fail = 0;
	if (!nvt_bring_up()) {
		out("probe 6 stopped: the firmware is not running\n");
		return;
	}
	nvt_move(0x22d00, 0, prev, 65);
	level = (rd32(0x10005200ull) >> 1) & 1u;
	out("GPIO1 is "); nvt_dec(level);
	out("\n>>> TOUCH THE SCREEN NOW: drag, then the four corners, 45 s <<<\n");
	for (uint32_t ms = 0; ms < NVT_WATCH_MS; ms += 10) {
		uint32_t now = (rd32(0x10005200ull) >> 1) & 1u, changed = 0;

		edges += now != level;
		level = now;
		dbg_delay_us(10000);
		nvt_move(0x22d00, 0, rep, 65);
		for (int i = 0; i < 65; i++) {
			changed |= rep[i] != prev[i];
			prev[i] = rep[i];
		}
		if (!changed) {
			continue;
		}
		changes++;
		if (changes <= 3) {
			out("raw report:");
			for (int i = 0; i < 12; i++) {
				out_putc(' ');
				nvt_hex(rep[i], 2);
			}
			out("\n");
		}
		for (int i = 0; i < 10 && lines < 200 && changes % 4 == 1; i++) {
			const uint8_t *f = rep + 6 * i;
			uint32_t id = f[0] >> 3, st = f[0] & 7;

			if (id < 1 || id > 10 || (st != 1 && st != 2)) {
				continue;
			}
			lines++;
			out("finger "); nvt_dec(id);
			out(" x "); nvt_dec(((uint32_t)f[1] << 4) | (f[3] >> 4));
			out(" y "); nvt_dec(((uint32_t)f[2] << 4) | (f[3] & 15u));
			out("\n");
		}
	}
	out("probe 6 done: report changes "); nvt_dec(changes);
	out(", GPIO1 changes seen "); nvt_dec(edges);
	out(", unfinished transfers "); nvt_dec(nvt_fail); out("\n");
}

/* What the normal XNU boot needs: clocks, then the firmware. */
static void nvt_load(void)
{
	static const uint32_t gates[4] = { 0x8c, 0xa8, 0xc4, 0x84 };

	for (int i = 0; i < 4; i++) {
		wr32(HAKIOS_SOC_INFRACFG_AO + gates[i], 0xffffffffu);
	}
	wr32(HAKIOS_SOC_TOPCKGEN + 0x68, (3u << 24) | (1u << 31));
	if (!nvt_bring_up()) {
		out("touch: firmware not running\n");
	}
}

#endif /* NVT_PROBE_H */
