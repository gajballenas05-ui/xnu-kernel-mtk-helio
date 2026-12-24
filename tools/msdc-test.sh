#!/bin/bash
# Flash the eMMC read test to boot_a, run it, and print what it found (it chains Android after).
#
# By default the image goes in through Android's own root shell: push it to /data/local/tmp,
# check its hash there, dd it to /dev/block/by-name/boot_a, and read it back. Nothing is
# written until the whole image is on the phone, and the phone is not rebooted until the
# partition reads back as the image, so a USB link that drops costs a retry and nothing else.
# HAKIOS_FLASH=fastboot takes the bootloader route instead.
set -e
S="${HAKIOS_SERIAL:?set HAKIOS_SERIAL to your phone adb serial}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE="$ROOT/build/boot_a.img"
REMOTE=/data/local/tmp/hakios-boot_a.img

adb_() { adb -s "$S" "$@"; }

# One root command's output, CRs stripped.
root() { adb_ shell "su -c '$1'" 2>/dev/null | tr -d '\r'; }

# Wait until the link has stayed up for eight seconds: a window the push fits in.
stable() {
    local i up=0
    for i in $(seq 1 120); do
        if [ "$(adb_ get-state 2>/dev/null)" = device ]; then
            up=$((up + 1))
            [ "$up" -ge 8 ] && return 0
        else
            up=0
        fi
        sleep 1
    done
    return 1
}

# A root command that must answer: retry while the link flaps, up to a minute.
root_wait() {
    local i out
    for i in $(seq 1 60); do
        out=$(root "$*") || out=
        [ -n "$out" ] && { printf '%s\n' "$out"; return 0; }
        sleep 1
    done
    return 1
}

"$ROOT/loader/build.sh" -DMSDC_TEST=1 "$@" >/dev/null
python3 "$ROOT/loader/build_flashed.py" >/dev/null

want=$(sha256sum "$IMAGE" | cut -d' ' -f1)
bytes=$(stat -c %s "$IMAGE")
blocks=$(( (bytes + 4095) / 4096 ))

stable || { echo "the phone's adb link did not stay up"; exit 1; }
[ "$(root_wait getprop ro.boot.slot_suffix)" = _a ] || { echo "the current slot is not a"; exit 1; }
[ "$(root_wait id -u)" = 0 ] || { echo "the phone has no root shell"; exit 1; }

if [ "${HAKIOS_FLASH:-adb}" = fastboot ]; then
    adb_ reboot bootloader >/dev/null 2>&1 || true
    for i in $(seq 1 60); do fastboot devices | grep -q "$S" && break; sleep 1; done
    # (fastboot -s waits for ever for a phone that is not there)
    fastboot devices | grep -q "$S" || { echo "the phone did not come up in fastboot"; exit 1; }
    [ "$(fastboot -s "$S" getvar current-slot 2>&1 | sed -n 's/^current-slot: //p')" = a ] || { echo "current slot is not a"; exit 1; }
    fastboot -s "$S" flash boot_a "$IMAGE" >/dev/null 2>&1
    fastboot -s "$S" reboot >/dev/null 2>&1 || true
else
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
    [ "$got" = "$want" ] || { echo "boot_a does not hold the test image"; exit 1; }
    root "rm -f $REMOTE" >/dev/null 2>&1 || true
    echo "boot_a <- $IMAGE ($bytes bytes, $want)"
fi

old=$(root_wait cat /proc/sys/kernel/random/boot_id) || old=
[ -n "$old" ] || { echo "could not read the current boot id"; exit 1; }
# Ask for the reboot once and never again. If the link drops after the request gets through,
# the phone still reboots; a second request later would reboot it after it is already back.
if ! adb_ reboot >/dev/null 2>&1; then
    echo "could not send the reboot request; boot_a holds the test image -- reboot the phone by hand, then rerun to read the log"
    exit 1
fi
echo "reboot requested once; waiting for the test image to run and chain Android (no second reboot will be sent)"

# The test image runs the read test, then chains Android: wait for the new boot to finish.
# The link can be gone for minutes; nothing here resends the reboot.
new=
for i in $(seq 1 300); do
    now=$(root cat /proc/sys/kernel/random/boot_id) || now=
    if [ -n "$now" ] && [ "$now" != "$old" ]; then
        ready=$(root getprop sys.boot_completed) || ready=
        if [ "$ready" = 1 ]; then new=$now; break; fi
    fi
    sleep 2
done
[ -n "$new" ] || { echo "did not see the new Android boot; the phone may still be booting -- check it before retrying"; exit 1; }

# Read the log until the whole test is in it (a dropped link truncates a read).
for i in $(seq 1 60); do
    if adb_ shell "su -c 'cat /sys/fs/pstore/console-ramoops-0'" > "$ROOT/logs/msdc-last.log" 2>/dev/null \
       && grep -q 'eMMC read test' "$ROOT/logs/msdc-last.log" \
       && grep -q 'chaining to Android kernel' "$ROOT/logs/msdc-last.log"; then
        break
    fi
    sleep 2
done
grep -q 'eMMC read test' "$ROOT/logs/msdc-last.log" || { echo "no eMMC read test in the log"; exit 1; }
sed -n '/eMMC read test/,$p' "$ROOT/logs/msdc-last.log"
