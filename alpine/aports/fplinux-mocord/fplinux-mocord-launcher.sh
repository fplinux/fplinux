#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Start the stock MOCOR modem images as a Linux process.
set -eu

dir=/lib/firmware/fplinux-mocord
modem=/sys/class/fplinux_modem/modem

# Preload the GSM DSP image into the shared RAM; stock CP startup powers the
# DSP and starts it itself. The load only copies bytes (it does not ring the
# mailbox or release the DSP).
if [ -w "$modem/load_gsm" ]; then
	echo 1 > "$modem/load_gsm" || true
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
	txinit \
	call:0x80ae1b56 \
	irqfwd \
	serve:4750 \
	txrun:0
