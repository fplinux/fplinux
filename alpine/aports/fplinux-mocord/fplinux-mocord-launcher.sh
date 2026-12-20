#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Start the stock MOCOR modem images as a Linux process.
set -eu

# Diagnostic delay: let the USB network and management SSH come up before
# starting the stock modem image, so a startup hang does not cut the only
# console. Remove after the startup hang is diagnosed.
sleep 120

dir=/lib/firmware/fplinux-mocord
modem=/sys/class/fplinux_modem/modem

# Preload the GSM DSP image into the shared RAM; stock CP startup powers the
# DSP and starts it itself. The load only copies bytes (it does not ring the
# mailbox or release the DSP). The attribute lives on the platform device
# (the class device's "device" symlink), not on the class device itself.
dev=$(readlink -f "$modem/device" 2>/dev/null || true)
load_gsm=
for p in "$modem/load_gsm" "$dev/load_gsm" \
	/sys/devices/platform/soc/80100000.modem/load_gsm; do
	if [ -e "$p" ]; then
		load_gsm=$p
		break
	fi
done
if [ -n "$load_gsm" ]; then
	if ! echo 1 > "$load_gsm"; then
		echo "fplinux-mocord: could not preload GSM firmware via $load_gsm" >&2
	fi
else
	echo "fplinux-mocord: load_gsm attribute not found" >&2
fi

# /dev/mocirq is created by the ums9117-irqfwd driver; give it a moment.
i=0
while [ ! -e /dev/mocirq ] && [ "$i" -lt 20 ]; do
	i=$((i + 1))
	sleep 0.1
done
if [ ! -e /dev/mocirq ]; then
	echo "fplinux-mocord: /dev/mocirq missing, continuing without forwarded IRQs" >&2
fi

export MOCORD_LOCK=core
export MOCORD_SYSFS=1
export MOCORD_TRACE=none
exec /usr/bin/fplinux-mocord -d "$dir" \
	native:alloc native:sci_alloc native:free \
	call:0x80bc6948 \
	txinit \
	irqfwd \
	timeout:0 \
	call:0x80ae1b56 \
	serve:4750 \
	txrun:0
