/*
 * camdump: read dew's camera receiver registers through /dev/camera-isp, into files in the
 * current directory (the names tools/camrx.py reads). Only reads registers. No libc.
 */
#define O_WRITE_NEW     (01 | 0100 | 01000)     /* write, create, truncate */
#define O_DEV           04010000                /* read only, synchronous */

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	register long x5 __asm__("x5") = f;

	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return x0;
}

static void say(const char *s)
{
	long n = 0;

	while (s[n]) {
		n++;
	}
	sys6(64, 1, (long)s, n, 0, 0, 0);
}

static void say_num(long v)
{
	char b[24];
	int i = 23;

	b[i] = 0;
	do {
		b[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	say(b + i);
}

static unsigned int words[0x8000 / 4];

static int dump(int dev, long addr, long len, const char *name)
{
	long map = sys6(222, 0, len, 1, 1, dev, addr);  /* mmap: read, shared */
	long fd, put;

	say(name);
	if (map < 0 && map > -4096) {
		say(": mmap refused, errno ");
		say_num(-map);
		say("\n");
		return 1;
	}
	for (long i = 0; i < len / 4; i++) {
		words[i] = ((volatile unsigned int *)map)[i];
	}
	sys6(215, map, len, 0, 0, 0, 0);
	fd = sys6(56, -100, (long)name, O_WRITE_NEW, 0644, 0, 0);
	put = fd < 0 ? fd : sys6(64, fd, (long)words, len, 0, 0, 0);
	if (fd >= 0) {
		sys6(57, fd, 0, 0, 0, 0, 0);
	}
	say(put == len ? ": ok\n" : ": could not write the file\n");
	return put != len;
}

void _start(void)
{
	long dev = sys6(56, -100, (long)"/dev/camera-isp", O_DEV, 0, 0, 0);
	int bad = 0;

	if (dev < 0) {
		say("cannot open /dev/camera-isp, errno ");
		say_num(-dev);
		say("\n");
		sys6(93, 1, 0, 0, 0, 0, 0);
	}
	bad |= dump((int)dev, 0x1a040000, 0x8000, "1a040000_8000.bin");     /* SENINF */
	bad |= dump((int)dev, 0x1a051000, 0x1000, "1a051000_1000.bin");     /* CAMSV_1 */
	bad |= dump((int)dev, 0x11c10000, 0x6000, "11c10000_6000.bin");     /* MIPI analog */
	sys6(93, bad, 0, 0, 0, 0, 0);
	__builtin_unreachable();
}
