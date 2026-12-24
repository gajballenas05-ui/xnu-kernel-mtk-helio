/*
 * NT36528A report -> finger down / move / up.  No hardware access, so it builds in the kernel
 * and on a PC.  Report: 65 bytes at 0x22d00, ten 6-byte finger records.
 */
#ifndef NVT_TOUCH_CORE_H
#define NVT_TOUCH_CORE_H

#include <stdint.h>

#define NVT_FINGERS     10
#define NVT_WIDTH       720
#define NVT_HEIGHT      1600

enum nvt_phase { NVT_DOWN, NVT_MOVE, NVT_UP };

struct nvt_contact { uint16_t x, y; uint8_t down; };
struct nvt_state { struct nvt_contact c[NVT_FINGERS]; };

typedef void (*nvt_emit_fn)(void *ctx, int finger, enum nvt_phase phase, int x, int y);

/* Call once per report read.  A finger missing from the report has been lifted. */
static inline void nvt_feed(struct nvt_state *s, const uint8_t *report, nvt_emit_fn emit, void *ctx)
{
	struct nvt_contact now[NVT_FINGERS] = { { 0, 0, 0 } };

	for (int i = 0; i < NVT_FINGERS; i++) {
		const uint8_t *f = report + 6 * i;
		int id = f[0] >> 3, status = f[0] & 7;
		int x = (f[1] << 4) | (f[3] >> 4), y = (f[2] << 4) | (f[3] & 15);

		if (id < 1 || id > NVT_FINGERS || (status != 1 && status != 2) ||
		    x >= NVT_WIDTH || y >= NVT_HEIGHT) {
			continue;
		}
		now[id - 1].x = (uint16_t)x;
		now[id - 1].y = (uint16_t)y;
		now[id - 1].down = 1;
	}
	for (int i = 0; i < NVT_FINGERS; i++) {
		struct nvt_contact *old = &s->c[i];

		if (now[i].down && !old->down) {
			emit(ctx, i, NVT_DOWN, now[i].x, now[i].y);
		} else if (now[i].down && (now[i].x != old->x || now[i].y != old->y)) {
			emit(ctx, i, NVT_MOVE, now[i].x, now[i].y);
		} else if (!now[i].down && old->down) {
			emit(ctx, i, NVT_UP, old->x, old->y);
		}
		*old = now[i];
	}
}

#endif /* NVT_TOUCH_CORE_H */
