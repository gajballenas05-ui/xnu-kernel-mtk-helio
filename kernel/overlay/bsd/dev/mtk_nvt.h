/*
 * Novatek NT36528A on SPI0 (dew's touch screen) as a source of touches for /dev/hakios-touch.
 * Boot-arg nvt=1.  The boot loader has already loaded the chip's firmware; this only reads reports.
 * Included at the end of hakios_input.c, so that no build list changes.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/hakios_input.h>
#include <sys/systm.h>
#include "nvt_touch_core.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static vm_offset_t nvt_spi;

static inline uint32_t
nvt_rd(uint32_t at)
{
	return *(volatile uint32_t *)(nvt_spi + at);
}

static inline void
nvt_wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(nvt_spi + at) = value;
}

/* Mode 0, MSB first, 3.25 MHz.  STATUS0 clears when read: leave it alone until the transfer is over. */
static bool
nvt_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t words = (len + 3) / 4, i;

	nvt_wr(0x18, 1u << 2);
	nvt_wr(0x18, 0);
	nvt_wr(0x28, 3u | (3u << 16));          /* CFG2: clock */
	nvt_wr(0x00, 3u | (3u << 16));          /* CFG0: chip select */
	nvt_wr(0x24, 0);
	nvt_wr(0x18, (1u << 12) | (1u << 13));
	nvt_wr(0x04, ((len - 1) << 16) | 3u);
	for (uint32_t w = 0; w < words; w++) {
		uint32_t v = 0;

		for (uint32_t b = 0; b < 4; b++) {
			i = w * 4 + b;
			v |= (uint32_t)(i < len ? tx[i] : 0) << (8 * b);
		}
		nvt_wr(0x10, v);
	}
	nvt_wr(0x18, nvt_rd(0x18) | 1u);
	__asm__ volatile ("dsb sy");
	delay(len * 64 / 26 + 20);
	for (i = 0; i < 1000 && !(nvt_rd(0x1c) & 1u); i++) {
		delay(1);
	}
	for (uint32_t w = 0; w < words; w++) {
		uint32_t v = nvt_rd(0x14);

		for (uint32_t b = 0; b < 4; b++) {
			if (rx != NULL && w * 4 + b < len) {
				rx[w * 4 + b] = (uint8_t)(v >> (8 * b));
			}
		}
	}
	return i < 1000;
}

/* n bytes of chip memory, in pieces that fit the 32-byte FIFO and stay inside a 128-byte page. */
static bool
nvt_read(uint32_t addr, uint8_t *d, uint32_t n)
{
	while (n != 0) {
		uint8_t page[3] = { 0xff, (uint8_t)(addr >> 15), (uint8_t)(addr >> 7) };
		uint8_t tx[32] = { (uint8_t)(addr & 0x7f) }, rx[32];
		uint32_t k = 0x80u - (addr & 0x7fu);

		k = k > 30u ? 30u : k;
		k = k > n ? n : k;
		if (!nvt_xfer(page, NULL, 3) || !nvt_xfer(tx, rx, k + 2)) {
			return false;
		}
		for (uint32_t i = 0; i < k; i++) {
			d[i] = rx[2 + i];
		}
		addr += k;
		d += k;
		n -= k;
	}
	return true;
}

static void
nvt_post(__unused void *ctx, int finger, enum nvt_phase phase, int x, int y)
{
	static const uint32_t type[] = { HAKIOS_TOUCH_DOWN, HAKIOS_TOUCH_MOVE, HAKIOS_TOUCH_UP };

	static uint32_t touchlog = 2, moves[NVT_FINGERS];

	if (touchlog == 2) {
		uint32_t on = 0;

		touchlog = PE_parse_boot_argn("touchlog", &on, sizeof(on)) && on;
	}
	if (touchlog && phase == NVT_MOVE) {
		moves[finger]++;
	} else if (touchlog) {
		uint64_t ns;

		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		printf("nvtlog: f%d %s %d,%d at %llu ms, %u moves\n", finger, phase == NVT_DOWN ? "down" : "up",
		    x, y, ns / 1000000, phase == NVT_UP ? moves[finger] : 0);
		moves[finger] = 0;
	}
	hakios_touch_post(type[phase], (uint32_t)finger,
	    (uint32_t)x * 65535u / (NVT_WIDTH - 1), (uint32_t)y * 65535u / (NVT_HEIGHT - 1));
}

static void
nvt_thread(__unused void *parameter, __unused wait_result_t result)
{
	static const uint32_t gates[4] = { 0x8c, 0xa8, 0xc4, 0x84 };
	vm_offset_t infra = ml_io_map(0x10001000, 0x1000), top = ml_io_map(0x10000000, 0x1000);
	struct nvt_state state = { };
	uint8_t info[2] = { 0, 0 }, report[65];

	nvt_spi = ml_io_map(0x1100a000, 0x1000);
	for (int i = 0; i < 4; i++) {
		*(volatile uint32_t *)(infra + gates[i]) = 0xffffffffu;
	}
	*(volatile uint32_t *)(top + 0x68) = (3u << 24) | (1u << 31);   /* SPI clock from 26 MHz */

	if (!nvt_read(0x22d78, info, 2) || info[0] == 0 || (uint8_t)(info[0] + info[1]) != 0xff) {
		printf("mtknvt: no touch firmware answers (%#x %#x); was the loader built with NVT_TOUCH=1?\n",
		    info[0], info[1]);
		return;
	}
	printf("mtknvt: touch firmware %u; reading reports every 10 ms\n", info[0]);
	for (;;) {
		if (nvt_read(0x22d00, report, sizeof(report))) {
			nvt_feed(&state, report, nvt_post, NULL);
		}
		delay(10000);
	}
}

void
mtk_nvt_init(void)
{
	uint32_t on = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("nvt", &on, sizeof(on)) || on != 1) {
		return;
	}
	if (kernel_thread_start(nvt_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
