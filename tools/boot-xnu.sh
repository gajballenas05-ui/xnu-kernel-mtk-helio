#!/bin/bash
# Reboot the first phone into Darwin/XNU once: mtkloader starts Android unless it finds this request
# (kept across the reboot by ramoops' pmsg zone); the boot after XNU is Android again.
#
# The request is retried if the USB link drops while it is being written (writing it twice is
# harmless). The reboot itself is sent once and never resent: if adb does not answer the reboot
# request the phone may still have taken it, and a second request would reboot it again later.
set -e
S="${HAKIOS_SERIAL:?set HAKIOS_SERIAL to your phone adb serial}"

root() { adb -s "$S" shell "su -c '$*'" 2>/dev/null | tr -d '\r'; }

[ "$(adb -s "$S" get-state 2>/dev/null)" = device ] || { echo "boot-xnu.sh: adb does not see the phone"; exit 1; }
[ "$(root id -u)" = 0 ] || { echo "boot-xnu.sh: no root shell"; exit 1; }

ok=
for i in $(seq 1 60); do
	if [ "$(root "printf HAKIOS:BOOT-XNU > /dev/pmsg0 && echo wrote")" = wrote ]; then
		ok=1
		break
	fi
	sleep 1
done
[ "$ok" = 1 ] || { echo "boot-xnu.sh: could not write the XNU request; nothing rebooted"; exit 1; }

if ! adb -s "$S" reboot >/dev/null 2>&1; then
	echo "boot-xnu.sh: the reboot request did not answer; not sending a second one -- check the phone"
	exit 1
fi
echo "boot-xnu.sh: XNU requested; one reboot sent"
