#!/bin/bash
# Build camdump.c, run it on the phone while Android's back camera is on screen, and fetch the dumps
# into logs/camera/regs_auto_rear. Run from ~/hakios-dew with the camera already open.
set -e
S="${HAKIOS_SERIAL:?set HAKIOS_SERIAL to your phone adb serial}"
SRC="$(cd "$(dirname "$0")" && pwd)/camdump.c"
OUT=logs/camera/regs_auto_rear
T=/data/local/tmp/camdump
if [ -x build/zig/zig ]; then LLD=(build/zig/zig ld.lld); else LLD=(ld.lld); fi
mkdir -p build "$OUT"
clang --target=aarch64-linux-gnu -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
	-mgeneral-regs-only -O2 -c "$SRC" -o build/camdump.o
"${LLD[@]}" -static -e _start build/camdump.o -o build/camdump
adb -s $S shell "mkdir -p $T"
adb -s $S push build/camdump $T/camdump >/dev/null
echo "last streaming message (should end in 1):"
adb -s $S shell 'su -c "dmesg | grep streaming_enable | tail -1"'
adb -s $S shell "su -c 'cd $T && chmod 755 camdump && ./camdump; chmod 644 *.bin'"
for f in 1a040000_8000.bin 1a051000_1000.bin 11c10000_6000.bin; do
	adb -s $S pull $T/$f "$OUT/$f" >/dev/null 2>&1 && echo "got $f" || echo "missing $f"
done
