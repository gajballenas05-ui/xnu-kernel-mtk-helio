#!/bin/bash
# One XNU run on the first phone: build mtkloader (extra args go to the compiler, e.g.
# -DXNU_CHECKPOINT=17), pack it with Android and the XNU payload, write boot_a, let XNU run and
# Android come back, then print what XNU left in pstore. Slot b is never touched.
#
# By default boot_a goes in through Android's own root shell: push it to /data/local/tmp, check its
# hash there, dd it to /dev/block/by-name/boot_a, and read it back. Then the XNU request is written
# and the phone is rebooted once, never again, so a USB link that flaps cannot add extra reboots.
# HAKIOS_FLASH=fastboot takes the bootloader route for the flash; the run itself still asks for XNU
# once through Android.
set -e
S="${HAKIOS_SERIAL:?set HAKIOS_SERIAL to your phone adb serial}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT=${XNU_LOG_OUT:-$ROOT/logs/xnu-last.log}
IMAGE="$ROOT/build/boot_a.img"
REMOTE=/data/local/tmp/hakios-boot_a.img
# test settings: XNU picked by default, watchdog and watcher on, XNU comes back by itself
# XNU_SECS: how long the kernel runs before it hands the log back (the watcher waits a bit longer)
# (a plain run, without XNU_SECS or XNU_ARGS, is the board file's [boot]: its seconds, cpus and bootargs)
BOARD=${HAKIOS_BOARD:-$("$ROOT/tools/boards.py" which)}
SECS=${XNU_SECS:-$("$ROOT/tools/boards.py" get "$BOARD" boot.seconds || echo 45)}
# XNU_ARGS: the kernel's own command line (cores and so on); the clock comes from this machine
if [ -z "${XNU_ARGS:-}" ]; then
	XNU_ARGS="cpus=$("$ROOT/tools/boards.py" get "$BOARD" boot.cpus || echo 1) $("$ROOT/tools/boards.py" get "$BOARD" boot.bootargs || true)"
fi
# the device tree offers the kernel exactly this many cores; "cpus=" in XNU_ARGS should match
CORES=${XNU_CORES:-$(expr "$XNU_ARGS" : '.*cpus=\([0-9]*\)' || echo 1)}
[ -n "$CORES" ] || CORES=1
WATCH=${XNU_WATCH:-$((SECS + 240))}
# No MENU_DEFAULT_XNU: the image boots Android, and XNU is asked for once (tools/boot-xnu.sh), so
# a kernel that hangs costs a power cycle and not a rescue through BROM.
TEST_FLAGS=(-DXNU_WDT_SECONDS=0 -DXNU_CORES=$CORES -DXNU_WATCH_SECONDS=$WATCH
	"-DXNU_RETURN_AFTER=\"$SECS\"" "-DXNU_EXTRA_ARGS=\"$XNU_ARGS epoch=$(date +%s)\"")
for tool in adb python3; do
	command -v $tool >/dev/null || { echo "xnu-cycle.sh: $tool is not in PATH"; exit 1; }
done
if [ "${HAKIOS_FLASH:-adb}" = fastboot ]; then
	command -v fastboot >/dev/null || { echo "xnu-cycle.sh: fastboot is not in PATH"; exit 1; }
fi
[ -f "$ROOT/build/payload.bin" ] || { echo "xnu-cycle.sh: no build/payload.bin: make it with tools/mkpayload.sh"; exit 1; }
mkdir -p "$(dirname "$OUT")"

adb_() { adb -s "$S" "$@"; }
root() { adb_ shell "su -c '$*'" 2>/dev/null | tr -d '\r'; }
root_wait() {
	local i out
	for i in $(seq 1 180); do
		out=$(root "$*") || out=
		[ -n "$out" ] && { printf '%s\n' "$out"; return 0; }
		sleep 1
	done
	return 1
}

# the phone must be the one the board file describes (its [boot] android_device)
WANT=$("$ROOT/tools/boards.py" get "$BOARD" boot.android_device || true)
if [ -n "$WANT" ]; then
	GOT=$(root_wait getprop ro.product.device) || GOT=
	[ "$GOT" = "$WANT" ] || { echo "xnu-cycle.sh: the phone says it is \"$GOT\", the board $BOARD is \"$WANT\": not flashing it"; exit 1; }
fi
"$ROOT/loader/build.sh" "${TEST_FLAGS[@]}" "$@" >/dev/null
python3 "$ROOT/loader/build_flashed.py" >/dev/null
# HAKIOS_PAYLOAD=flash: the payload goes into the system partition's tail (Android is up now), not into boot_a
if [ "${HAKIOS_PAYLOAD:-}" = flash ]; then
	[ "$(adb_ get-state 2>/dev/null)" = device ] || { echo "xnu-cycle.sh: HAKIOS_PAYLOAD=flash needs Android up"; exit 1; }
	"$ROOT/tools/payload-flash.sh"
fi

if [ "${HAKIOS_FLASH:-adb}" = fastboot ]; then
	adb_ reboot bootloader >/dev/null 2>&1 || true
	for i in $(seq 1 120); do fastboot devices | grep -q $S && break; sleep 1; done
	# (fastboot -s waits for ever for a phone that is not there: a run would hang for hours)
	fastboot devices | grep -q $S || { echo "the phone did not come up in fastboot"; exit 1; }
	[ "$(fastboot -s $S getvar current-slot 2>&1 | sed -n 's/^current-slot: //p')" = a ] || { echo "current slot is not a"; exit 1; }
	fastboot -s $S flash boot_a "$IMAGE" >/dev/null 2>&1
	fastboot -s $S reboot >/dev/null 2>&1
	echo "waiting for Android, to ask it for one XNU boot..."
	for i in $(seq 1 200); do [ "$(adb_ get-state 2>/dev/null)" = device ] && break; sleep 3; done
else
	[ "$(root_wait getprop ro.boot.slot_suffix)" = _a ] || { echo "the current slot is not a"; exit 1; }
	[ "$(root_wait id -u)" = 0 ] || { echo "the phone has no root shell"; exit 1; }
	want=$(sha256sum "$IMAGE" | cut -d' ' -f1)
	bytes=$(stat -c %s "$IMAGE")
	blocks=$(( (bytes + 4095) / 4096 ))
	for attempt in 1 2 3 4 5; do
		got=
		for i in $(seq 1 40); do
			if adb_ push "$IMAGE" "$REMOTE" >/dev/null 2>&1; then
				got=$(root "sha256sum $REMOTE" | cut -d' ' -f1) || got=
				[ "$got" = "$want" ] && break
			fi
			sleep 2
		done
		[ "$got" = "$want" ] || { echo "the image did not reach the phone intact"; exit 1; }
		root "dd if=$REMOTE of=/dev/block/by-name/boot_a bs=4096 conv=fsync 2>/dev/null; sync" >/dev/null || true
		got=$(root "dd if=/dev/block/by-name/boot_a bs=4096 count=$blocks 2>/dev/null | head -c $bytes | sha256sum" | cut -d' ' -f1) || got=
		[ "$got" = "$want" ] && break
		echo "boot_a read back as '$got', wanted $want; writing again (attempt $attempt)"
		sleep 2
	done
	[ "$got" = "$want" ] || { echo "boot_a does not hold the image"; exit 1; }
	root "rm -f $REMOTE" >/dev/null 2>&1 || true
	echo "boot_a <- $IMAGE ($bytes bytes, $want)"
fi

ready=
for i in $(seq 1 240); do
	ready=$(root getprop sys.boot_completed) || ready=
	[ "$ready" = 1 ] && break
	sleep 2
done
[ "$ready" = 1 ] || { echo "xnu-cycle.sh: Android is not up"; exit 1; }

old=$(root_wait cat /proc/sys/kernel/random/boot_id) || old=
[ -n "$old" ] || { echo "could not read the current boot id"; exit 1; }
"$ROOT/tools/boot-xnu.sh"

echo "XNU is running; Android comes back by itself (no second reboot will be sent)"
new=
WAIT_ITERS=$(( (WATCH + 600) / 3 ))
for i in $(seq 1 $WAIT_ITERS); do
	now=$(root cat /proc/sys/kernel/random/boot_id) || now=
	if [ -n "$now" ] && [ "$now" != "$old" ]; then
		ready=$(root getprop sys.boot_completed) || ready=
		if [ "$ready" = 1 ]; then new=$now; break; fi
	fi
	sleep 3
done
[ -n "$new" ] || { echo "xnu-cycle.sh: did not see the new Android boot; the phone may still be booting -- check it before retrying"; exit 1; }
sleep 3
for i in $(seq 1 60); do
	if adb_ shell 'su -c "cat /sys/fs/pstore/console-ramoops-0"' > "$OUT" 2>/dev/null && [ -s "$OUT" ]; then break; fi
	sleep 2
done
[ -s "$OUT" ] || { echo "xnu-cycle.sh: could not read the console log"; exit 1; }
# what the kernel kept for the host (kern.hakios.host_keep: the pipeline recipes, whole however long the run was),
# which mtkloader put into the pmsg zone: appended to the log, when it is this run's and not Android's own
adb_ shell 'su -c "cat /sys/fs/pstore/pmsg-ramoops-0"' > "$OUT.keep" 2>/dev/null || true
if head -c 64 "$OUT.keep" | grep -q 'kept for the host by the kernel'; then
	{ echo; cat "$OUT.keep"; } >> "$OUT"
	echo "kept for the host: $(head -1 "$OUT.keep" | sed 's/^=== kept for the host by the kernel: //; s/ ===$//')"
fi
rm -f "$OUT.keep"
echo "log: $OUT ($(wc -c < "$OUT") bytes)"
