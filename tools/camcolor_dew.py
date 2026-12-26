#!/usr/bin/env python3
"""
From ~/hakios-dew:
  camcolor_dew.py                 patch the capture probe to log a 160x120 colour copy of the frame
  camcolor_dew.py LOG OUT.png     make the picture from the probe's log (add "swap" if red and blue are swapped)
"""
import re
import struct
import sys
import zlib

W, H = 160, 120
P = "loader/mtkcam_dewrx.h"

C_CODE = r'''/* 160x120, each pixel the four sites of the 2x2 colour cell, averaged; to the log only, not the screen */
static void cd_colour(void)
{
	static const char hex[] = "0123456789abcdef";
	const volatile uint8_t *img = (const volatile uint8_t *)(CAM_RX_BUF + CAM_RX_IMG_OFF0);
	static char line[W_CHARS + 1];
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

'''.replace("W_CHARS", str(W * 8))


def patch():
    s = open(P).read()
    if "cd_colour" in s:
        sys.exit("already patched")
    for a in ('static void cd_capture(void)', '\tcd_thumb();\n'):
        if s.count(a) != 1:
            sys.exit("%s is not what was expected (%r), nothing changed" % (P, a))
    s = s.replace('static void cd_capture(void)', C_CODE + '/* the capture */\nstatic void cd_capture(void)')
    s = s.replace('\tcd_thumb();\n', '\tcd_thumb();\n\tcd_colour();\n')
    open(P, "w").write(s)
    print("patched", P)


def picture(log, out, swap):
    rows = {}
    for line in open(log, errors="replace"):
        m = re.search(r"RGGB (\d{3}): ([0-9a-f]{%d})" % (W * 8), line)
        if m:
            rows[int(m[1])] = bytes.fromhex(m[2])
    if len(rows) != H:
        sys.exit("the log has %d of %d rows" % (len(rows), H))
    cells = [[[max(v - 16, 0) for v in rows[y][4 * x:4 * x + 4]] for x in range(W)] for y in range(H)]
    flat = [c for r in cells for c in r]
    # the two green sites are the diagonal pair that agrees best
    d0 = sum(abs(c[0] - c[3]) for c in flat)
    d1 = sum(abs(c[1] - c[2]) for c in flat)
    g, rb = ((0, 3), (1, 2)) if d0 < d1 else ((1, 2), (0, 3))
    r, b = (rb[1], rb[0]) if swap else rb
    ok = [c for c in flat if max(c) < 235] or flat
    green = sum(c[g[0]] + c[g[1]] for c in ok) / 2
    gain_r = green / max(1, sum(c[r] for c in ok))
    gain_b = green / max(1, sum(c[b] for c in ok))
    raw = b""
    for row in cells:
        px = bytearray()
        for c in row:
            for v in (c[r] * gain_r, (c[g[0]] + c[g[1]]) / 2, c[b] * gain_b):
                px.append(int(min(v / 239, 1.0) ** (1 / 2.2) * 255))
        big = b"".join(bytes(px[i:i + 3]) * 4 for i in range(0, len(px), 3))
        raw += (b"\0" + big) * 4

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(out, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W * 4, H * 4, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
    print("wrote", out, "- green sites", g, "red site", r)


if len(sys.argv) == 1:
    patch()
elif len(sys.argv) >= 3:
    picture(sys.argv[1], sys.argv[2], "swap" in sys.argv[3:])
else:
    sys.exit(__doc__)
