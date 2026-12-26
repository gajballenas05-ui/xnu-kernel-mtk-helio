/* Made by camframe_dew.py from mtkcam_dew.h. Receiver code: mtkcam.h; tables: build/loader/camrx.h, camjns.h. */
#ifndef MTKCAM_DEWRX_H
#define MTKCAM_DEWRX_H

#undef CAM_POWER
#define CAM_POWER 1
#undef CAM_RX
#define CAM_RX 1
#define CAM_RX_MAIN 1
#define cam_probe cam_probe_first_phone
#include "mtkcam.h"
#undef cam_probe
#ifndef CAM_HAVE_RX
#error "build/loader/camrx.h is missing: run tools/camrx.py"
#endif
#include "camjns.h"

#define CD_VCAMA2_EN    0x1c88
#define CD_VCAMD_EN     0x1c9c
#define CD_VCAMIO_EN    0x1cb0
#define CD_VCAMA2_SEL   0x1e0c          /* Android: 0x0a00 (2.8 V) */
#define CD_VCAMD_SEL    0x1eae          /* Android: 0x0500 (1.1 V) */
#define CD_RST          102
#define CD_MCLK         100
#define CD_SCL          103
#define CD_SDA          104
#define CD_CFG1         0x50
#define CD_CFG1_SET     0x54
#define CD_CFG1_CLR     0x58
#define CD_CAMTG_BITS   0x80800000u     /* camtg_sel and camtg1_sel power-down */
#define CD_ADDR         0x10

static void cd_say(const char *what, uint32_t value)
{
	out(what);
	out(" ");
	out_hex(value);
	out("\n");
}

static uint32_t cd_mode(uint32_t pin)
{
	return (rd32(GPIO_BASE + 0x300 + 0x10 * (pin / 8)) >> (4 * (pin % 8))) & 0xfu;
}

static void cd_set_mode(uint32_t pin, uint32_t mode)
{
	uint64_t a = GPIO_BASE + 0x300 + 0x10 * (uint64_t)(pin / 8);
	uint32_t shift = 4 * (pin % 8);

	wr32(a, (rd32(a) & ~(0xfu << shift)) | (mode << shift));
}

static uint32_t cd_bit(uint32_t block, uint32_t pin)
{
	return (rd32(GPIO_BASE + block + 0x10 * (pin / 32)) >> (pin % 32)) & 1u;
}

/* level first, then direction, so a pin never drives the wrong way round */
static void cd_drive(uint32_t pin, int level)
{
	wr32(GPIO_BASE + (level ? 0x104 : 0x108) + 0x10 * (pin / 32), 1u << (pin % 32));
	wr32(GPIO_BASE + 0x004 + 0x10 * (pin / 32), 1u << (pin % 32));
}

static void cd_release(uint32_t pin)
{
	wr32(GPIO_BASE + 0x008 + 0x10 * (pin / 32), 1u << (pin % 32));
}

struct cd_pin { uint32_t pin, mode, dir, level; };

static struct cd_pin cd_save(uint32_t pin)
{
	struct cd_pin s = { pin, cd_mode(pin), cd_bit(0x000, pin), cd_bit(0x100, pin) };
	return s;
}

static void cd_restore(struct cd_pin s)
{
	uint32_t bank = 0x10 * (s.pin / 32), bit = 1u << (s.pin % 32);

	wr32(GPIO_BASE + (s.level ? 0x104 : 0x108) + bank, bit);
	wr32(GPIO_BASE + (s.dir ? 0x004 : 0x008) + bank, bit);
	cd_set_mode(s.pin, s.mode);
}

/* I2C by hand: a line is released (the pull-up raises it) or driven low */
static void cd_line(uint32_t pin, int high)
{
	if (high) {
		cd_release(pin);
		for (int i = 0; pin == CD_SCL && i < 200 && !cd_bit(0x200, pin); i++) {
			dbg_delay_us(5);
		}
	} else {
		cd_drive(pin, 0);
	}
	dbg_delay_us(5);
}

static void cd_start(void)
{
	cd_line(CD_SDA, 1);
	cd_line(CD_SCL, 1);
	cd_line(CD_SDA, 0);
	cd_line(CD_SCL, 0);
}

static void cd_stop(void)
{
	cd_line(CD_SDA, 0);
	cd_line(CD_SCL, 1);
	cd_line(CD_SDA, 1);
}

static int cd_put(uint32_t byte)        /* 1: acknowledged */
{
	int ack;

	for (int i = 7; i >= 0; i--) {
		cd_line(CD_SDA, (byte >> i) & 1);
		cd_line(CD_SCL, 1);
		cd_line(CD_SCL, 0);
	}
	cd_line(CD_SDA, 1);
	cd_line(CD_SCL, 1);
	ack = !cd_bit(0x200, CD_SDA);
	cd_line(CD_SCL, 0);
	return ack;
}

static uint32_t cd_get(void)            /* one byte, then no acknowledge */
{
	uint32_t byte = 0;

	cd_line(CD_SDA, 1);
	for (int i = 0; i < 9; i++) {
		cd_line(CD_SCL, 1);
		if (i < 8) {
			byte = (byte << 1) | cd_bit(0x200, CD_SDA);
		}
		cd_line(CD_SCL, 0);
	}
	return byte;
}

static int cd_read(uint32_t reg, uint32_t *value)
{
	int ok;

	cd_start();
	ok = cd_put(CD_ADDR << 1) && cd_put(reg >> 8) && cd_put(reg & 0xff);
	if (ok) {
		cd_start();
		ok = cd_put((CD_ADDR << 1) | 1);
	}
	*value = ok ? cd_get() : 0;
	cd_stop();
	return ok;
}

static int cd_rail(const char *name, uint32_t reg, int on)
{
	uint16_t v = 0;
	int ok = 0;

	if (pwrap_read(reg, &v)) {
		pwrap_write(reg, on ? (v | 1u) : (v & ~1u));
		dbg_delay_us(200);
		ok = pwrap_read(reg, &v) && (v & 1u) == (on ? 1u : 0u);
	}
	out(name);
	out(on ? " on: " : " off: ");
	out(ok ? "ok\n" : "FAILED\n");
	return ok;
}

static int cd_write(uint32_t reg, uint32_t val, int width)
{
	int ok;

	cd_start();
	ok = cd_put(CD_ADDR << 1) && cd_put(reg >> 8) && cd_put(reg & 0xff);
	if (ok && width == 2) {
		ok = cd_put((val >> 8) & 0xff);
	}
	ok = ok && cd_put(val & 0xff);
	cd_stop();
	return ok;
}

/* 64x48 grey thumbnail of the first buffer, in the form tools/camthumb.py reads */
static void cd_thumb(void)
{
	static const char hex[] = "0123456789abcdef";
	const volatile uint8_t *img = (const volatile uint8_t *)(CAM_RX_BUF + CAM_RX_IMG_OFF0);
	char line[129];

	uint32_t full = 0;

	for (uint32_t y = 0; y < 3072; y++) {
		for (uint32_t x = 0; x < 4080; x += 16) {
			if (img[(uint64_t)y * 4080 + x]) {
				full++;
				break;
			}
		}
	}
	out("8-bit lines written: ");
	out_dec(full);
	out(" of 3072\n");
	for (uint32_t ty = 0; ty < 48; ty++) {
		for (uint32_t tx = 0; tx < 64; tx++) {
			uint32_t sum = 0;

			/* 8 x 8 whole 2x2 colour cells in each block of about 63 x 64 pixels */
			for (uint32_t j = 0; j < 8; j++) {
				for (uint32_t i = 0; i < 8; i++) {
					uint32_t x = (tx * 4080 / 64 + i * 6) & ~1u, y = ty * 64 + j * 8;

					for (uint32_t k = 0; k < 4; k++) {
						uint32_t px = x + (k & 1), py = y + (k >> 1);

						sum += img[(uint64_t)py * 4080 + px];
					}
				}
			}
			sum /= 256;
			line[2 * tx] = hex[(sum >> 4) & 0xf];
			line[2 * tx + 1] = hex[sum & 0xf];
		}
		line[128] = 0;
		out("THUMB ");
		out_dec(ty / 10);
		out_dec(ty % 10);
		out(": ");
		out(line);
		out("\n");
	}
}

/* sensor powered and answering, CAM domain up: table, receiver, stream on, look, stream off */
/* 160x120, each pixel the four sites of the 2x2 colour cell, averaged; to the log only, not the screen */
static void cd_colour(void)
{
	static const char hex[] = "0123456789abcdef";
	const volatile uint8_t *img = (const volatile uint8_t *)(CAM_RX_BUF + CAM_RX_IMG_OFF0);
	static char line[1280 + 1];
	uint64_t screen = fbc.base;

	out("logging the colour copy\n");
	fbc.base = 0;
	for (uint32_t ty = 0; ty < 120; ty++) {
		char head[] = "RGGB 000: ";
		uint32_t n = 0;

		head[5] = (char)('0' + ty / 100);
		head[6] = (char)('0' + ty / 10 % 10);
		head[7] = (char)('0' + ty % 10);
		for (uint32_t tx = 0; tx < 160; tx++) {
			uint32_t sum[4] = { 0, 0, 0, 0 };

			for (uint32_t j = 0; j < 4; j++) {
				for (uint32_t i = 0; i < 4; i++) {
					uint32_t x = (tx * 4080 / 160 + i * 6) & ~1u, y = (ty * 3072 / 120 + j * 6) & ~1u;

					for (uint32_t k = 0; k < 4; k++) {
						sum[k] += img[(uint64_t)(y + (k >> 1)) * 4080 + x + (k & 1)];
					}
				}
			}
			for (uint32_t k = 0; k < 4; k++) {
				line[n++] = hex[(sum[k] >> 8) & 0xf];
				line[n++] = hex[(sum[k] >> 4) & 0xf];
			}
		}
		line[n] = 0;
		dbg_puts(head);
		dbg_puts(line);
		dbg_puts("\n");
	}
	fbc.base = screen;
}

/* the capture */
static void cd_capture(void)
{
	uint32_t c1 = 0, c2 = 0;

	cd_say("writing the sensor table, entries", CAM_JNS_OPS);
	for (int i = 0; i < CAM_JNS_OPS; i++) {
		if (!cd_write(cam_jns_table[i].reg, cam_jns_table[i].val, cam_jns_table[i].width)) {
			cd_say("write not acknowledged, entry", i);
			return;
		}
		if (cam_jns_table[i].pause_us) {
			dbg_delay_us(cam_jns_table[i].pause_us);
		}
	}
	cam_rx_program();
	/* 8 bits a pixel: 4080-byte lines */
	wr32(CAM_RXSV_BASE + 0x230, 4080 - 1);
	wr32(CAM_RXSV_BASE + 0x238, (rd32(CAM_RXSV_BASE + 0x238) & 0xffff0000u) | 4080u);
	__asm__ volatile("dsb sy");
	wr32(CAM_RXSV_BASE + 0x240, 0x00800080);
	wr32(CAM_RXSV_BASE + 0x244, 0x00800080);
	out("stream on\n");
	cd_write(0x0100, 1, 1);
	dbg_delay_ms(40);
	cd_read(0x0005, &c1);
	dbg_delay_ms(50);
	cd_read(0x0005, &c2);
	cd_say("frame counter", c1);
	cd_say("frame counter", c2);
	dbg_delay_ms(200);
	cam_rx_report();
	cd_write(0x0100, 0, 1);
	dbg_delay_ms(100);
	out("stream off\n");
	cd_thumb();
	cd_colour();
}

static void cd_sensor(void)
{
	uint16_t chip = 0, io = 0, d = 0, a = 0, asel = 0, dsel = 0, dsel_now = 0;
	uint32_t cfg1, hi = 0, lo = 0;
	struct cd_pin rst, mclk, scl, sda;

	out("dew main camera: ID read\n");
	if (!pwrap_read(0x0008, &chip) || chip < 0x5830 || chip > 0x5832) {
		cd_say("unexpected power chip, stopping:", chip);
		goto done;
	}
	if (!pwrap_read(CD_VCAMIO_EN, &io) || !pwrap_read(CD_VCAMD_EN, &d) || !pwrap_read(CD_VCAMA2_EN, &a) ||
	    !pwrap_read(CD_VCAMA2_SEL, &asel) || !pwrap_read(CD_VCAMD_SEL, &dsel)) {
		out("cannot read the supplies, stopping\n");
		goto done;
	}
	cd_say("enables io", io);
	cd_say("enables d", d);
	cd_say("enables a", a);
	cd_say("voltage select a", asel);
	cd_say("voltage select d", dsel);
	cd_say("mode SCL", cd_mode(CD_SCL));
	cd_say("mode SDA", cd_mode(CD_SDA));
	cd_say("mode RST", cd_mode(CD_RST));
	cd_say("mode MCLK", cd_mode(CD_MCLK));
	if ((io & 1) || (d & 1) || (a & 1)) {
		out("a camera supply is already on, stopping\n");
		goto done;
	}
	if (asel != 0x0a00) {
		out("analog voltage is not Android's, stopping\n");
		goto done;
	}
	if (cd_mode(CD_SCL) != 1 || cd_mode(CD_SDA) != 1) {
		out("GPIO103/104 are not set up as the I2C bus, stopping\n");
		goto done;
	}

	rst = cd_save(CD_RST);
	mclk = cd_save(CD_MCLK);
	scl = cd_save(CD_SCL);
	sda = cd_save(CD_SDA);
	cfg1 = rd32(TOPCKGEN_BASE + CD_CFG1);

	cd_drive(CD_RST, 0);
	cd_set_mode(CD_RST, 0);
	cd_set_mode(CD_MCLK, 0);
	cd_drive(CD_MCLK, 0);
	wr32(TOPCKGEN_BASE + CD_CFG1_CLR, CD_CAMTG_BITS);
	dbg_delay_ms(1);

	if (!cd_rail("I/O 1.8 V", CD_VCAMIO_EN, 1)) {
		goto down;
	}
	dbg_delay_ms(2);
	pwrap_write(CD_VCAMD_SEL, 0x0500);
	dbg_delay_us(200);
	if (!pwrap_read(CD_VCAMD_SEL, &dsel_now) || dsel_now != 0x0500) {
		cd_say("digital voltage reads back wrong, stopping:", dsel_now);
		goto down;
	}
	if (!cd_rail("digital 1.1 V", CD_VCAMD_EN, 1)) {
		goto down;
	}
	dbg_delay_ms(3);
	if (!cd_rail("analog 2.8 V", CD_VCAMA2_EN, 1)) {
		goto down;
	}
	dbg_delay_ms(3);
	cd_drive(CD_RST, 1);
	dbg_delay_ms(1);
	cd_set_mode(CD_MCLK, 1);
	dbg_delay_ms(20);

	cd_set_mode(CD_SCL, 0);
	cd_set_mode(CD_SDA, 0);
	cd_release(CD_SCL);
	cd_release(CD_SDA);
	dbg_delay_us(50);
	cd_say("idle SCL", cd_bit(0x200, CD_SCL));
	cd_say("idle SDA", cd_bit(0x200, CD_SDA));
	if (cd_bit(0x200, CD_SCL) && cd_bit(0x200, CD_SDA)) {
		if (cd_read(0x0000, &hi) && cd_read(0x0001, &lo)) {
			cd_say("SENSOR ID", (hi << 8) | lo);
			if (((hi << 8) | lo) == 0x38ee) {
				cd_capture();
			}
		} else {
			out("no acknowledge at address 0x10\n");
		}
	}

down:
	cd_set_mode(CD_MCLK, 0);
	cd_drive(CD_RST, 0);
	dbg_delay_ms(1);
	cd_rail("analog 2.8 V", CD_VCAMA2_EN, 0);
	cd_rail("digital 1.1 V", CD_VCAMD_EN, 0);
	cd_rail("I/O 1.8 V", CD_VCAMIO_EN, 0);
	pwrap_write(CD_VCAMD_SEL, dsel);
	wr32(TOPCKGEN_BASE + CD_CFG1_SET, cfg1 & CD_CAMTG_BITS);
	cd_restore(sda);
	cd_restore(scl);
	cd_restore(mclk);
	cd_restore(rst);
done:
	(void)0;
}

static void cam_probe(void)
{
	struct cam_sysst st;

	if (cam_sys_up(&st)) {
		cd_sensor();
		cam_sys_down(&st);
	}
	out("CAM probe done\n");
}

#endif
