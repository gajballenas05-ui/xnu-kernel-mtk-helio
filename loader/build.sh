#!/bin/bash
# Build the loader for one board: build/loader/mtkloader.bin. MMU off means device memory: no SIMD,
# strict alignment, no builtins. Extra arguments go to the compiler (e.g. -DXNU_WDT_SECONDS=0).
#
#   HAKIOS_BOARD=NAME   the board (a device package in devices/); not needed when one phone is there
#   TOUCH_FW=FILE       the touch controller's firmware image from your own phone (default
#                       fw-touch/hdl_firmware.img); without it the loader carries none
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT=$ROOT/build/loader
BOARD=${HAKIOS_BOARD:-$("$ROOT/tools/boards.py" which)}
"$ROOT/tools/boards.py" gen > /dev/null
PLATFORM=$ROOT/build/boards/$BOARD
[ -f "$PLATFORM/hakios_platform.h" ] || { echo "build.sh: no board \"$BOARD\" with a [loader] section" >&2; exit 1; }
mkdir -p "$OUT"

# an ELF linker: zig's (tools/get-zig.sh; macOS has none of its own), or ld.lld of this machine
if [ -x "$ROOT/build/zig/zig" ]; then LLD=("$ROOT/build/zig/zig" ld.lld)
elif command -v ld.lld >/dev/null; then LLD=(ld.lld)
else echo "build.sh: no ld.lld: run tools/get-zig.sh" >&2; exit 1; fi

# What is the phone's or this machine's and never the repository's: made here, each time it is missing.
FW=${TOUCH_FW:-$ROOT/fw-touch/hdl_firmware.img}
if [ -f "$FW" ]; then
	[ "$OUT/touchfw.h" -nt "$FW" ] || python3 "$ROOT/tools/mktouchfw.py" "$FW" ROMBOOT_APP_CODE "$OUT/touchfw.h" > /dev/null
else
	echo "build.sh: no $FW: the loader is built without the touch controller's firmware"
	printf '%s\n' '#ifndef TOUCHFW_H' '#define TOUCHFW_H' '#include <stdint.h>' '#define TOUCH_FW_SIZE 0u' \
		'#define TOUCH_FW_FLAG 0x0000u' 'static const uint8_t touch_fw[1] = { 0 };' '#endif' > "$OUT/touchfw.h"
fi

# Novatek touch firmware for dew (Redmi 15C 4G) on SPI0
NVT_FW=$ROOT/loader/nvt_touchfw.bin
if [ -f "$NVT_FW" ]; then
	[ "$OUT/nvt_touchfw.h" -nt "$NVT_FW" ] || python3 -c "
import sys
data = open(sys.argv[1], 'rb').read()
with open(sys.argv[2], 'w') as f:
    f.write('/* Generated from ' + sys.argv[1].split('/')[-1] + ' */\n')
    f.write('#ifndef NVT_TOUCHFW_H\n#define NVT_TOUCHFW_H\n\n')
    f.write('#include <stdint.h>\n\n')
    f.write('#define NVT_FW_SIZE ' + str(len(data)) + 'u\n\n')
    f.write('static const uint8_t nvt_fw[NVT_FW_SIZE] = {\n')
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        f.write('\t' + ' '.join('0x%02x,' % b for b in chunk) + '\n')
    f.write('};\n\n#endif\n')
" "$NVT_FW" "$OUT/nvt_touchfw.h" > /dev/null
else
	echo "build.sh: no $NVT_FW: Novatek touch firmware missing"
	printf '%s\n' '#ifndef NVT_TOUCHFW_H' '#define NVT_TOUCHFW_H' '#include <stdint.h>' '#define NVT_FW_SIZE 0u' \
		'static const uint8_t nvt_fw[1] = { 0 };' '#endif' > "$OUT/nvt_touchfw.h"
fi
if [ ! -f "$OUT/font8x16.h" ] || grep -q '{ { 0 } }' "$OUT/font8x16.h" ||
   [ "$ROOT/tools/mkfont8x16.swift" -nt "$OUT/font8x16.h" ] || [ "$ROOT/tools/mkfont8x16.py" -nt "$OUT/font8x16.h" ]; then
	made=
	if [ "$(uname -s)" = Darwin ] && swift "$ROOT/tools/mkfont8x16.swift" > "$OUT/font8x16.h.new" 2>/dev/null; then
		made=1
	elif command -v python3 >/dev/null 2>&1 && python3 "$ROOT/tools/mkfont8x16.py" > "$OUT/font8x16.h.new" 2>/dev/null; then
		made=1
	fi
	if [ -n "$made" ]; then
		mv "$OUT/font8x16.h.new" "$OUT/font8x16.h"
	else
		rm -f "$OUT/font8x16.h.new"
		echo "build.sh: no font could be made on this machine: the loader's text on the panel is blank (its log is whole)"
		echo 'static const unsigned char font8x16[95][16] = { { 0 } };' > "$OUT/font8x16.h"
	fi
fi

# -fno-stack-protector: this machine's clang enables it by default; the freestanding loader has no
# __stack_chk_guard/__stack_chk_fail to link against (the project's CI clang did not enable it).
CFLAGS=(--target=aarch64-linux-gnu -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra
	-I"$PLATFORM" -I"$OUT")
LOAD=$(sed -n 's/^#define HAKIOS_LOADER_KERNEL_LOAD *\(0x[0-9a-f]*\)ULL$/\1/p' "$PLATFORM/hakios_platform.h")
clang "${CFLAGS[@]}" "$@" -c "$HERE/start.S" -o "$OUT/start.o"
clang "${CFLAGS[@]}" "$@" -c "$HERE/mtkloader.c" -o "$OUT/mtkloader.o"
"${LLD[@]}" --defsym=KERNEL_LOAD="$LOAD" -T "$HERE/link.ld" --oformat binary "$OUT/start.o" "$OUT/mtkloader.o" -o "$OUT/mtkloader.bin"
echo "build.sh: $BOARD: $(wc -c < "$OUT/mtkloader.bin" | tr -d ' ') bytes in build/loader/mtkloader.bin"
