#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Start the stock MOCOR modem images as a Linux process.
set -eu

dir=/lib/firmware/fplinux-mocord
modem=/sys/class/fplinux_modem/modem

# Give the USB network and management SSH a moment to settle before the
# stock modem image starts, so a startup problem does not cut the console.
sleep 120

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

# The initramfs unpacks firmware.squashfs into ramfs, where its 14 MB can
# never be reclaimed.  Stage the modem images on the SD card (zero RAM
# cost), unmount the squashfs to hand its RAM to the CP's memory pools, and
# let the stock image pages fault from the card instead of squashfs (which
# can SIGBUS under pressure).  A tmpfs copy is not an option: 22 MB of
# shmem plus the still-mounted squashfs does not fit in the 47 MB guest.
staged=0
data=/mnt/card/fplinux-mocord-data
dsp=/lib/firmware/ums9117
mkdir -p /mnt/card
if (grep -q ' /mnt/card ' /proc/mounts ||
	mount -t vfat -o rw /dev/mmcblk0p1 /mnt/card 2>/dev/null) &&
	rm -rf "$data" &&
	mkdir -p "$data" &&
	cp -a "$dir" "$data/" &&
	mkdir -p "$data/ums9117" &&
	cp "$dsp/inoi244-cm4.bin" "$dsp/gsm_dsp.bin" "$dsp/lte_dsp.bin" \
		"$data/ums9117/"; then
	dir=$data/fplinux-mocord
	dsp=$data/ums9117
	staged=1
else
	echo "fplinux-mocord: SD staging failed, using $dir" >&2
fi

export MOCORD_LOCK=0
export MOCORD_RT=0
export MOCORD_LATER_PRIO=1
export MOCORD_SYSFS=1
export MOCORD_TRACE=none
export MOCORD_SAMPLE=2000
# Keep stock's modem init from resetting the MUSB controller and USB PHY
# that carry this console (see install_usb_fake in fplinux-mocord.c).
export MOCORD_FAKE="${MOCORD_FAKE:-0x20200000-0x20202000,0x40430000-0x40433000,0x40608c1c-0x40608cd8,0x40608ce0-0x40609000,0x40310000-0x40311000}"

# Bring-up diagnostics: keep the startup log on the SD card when the images
# are staged there, so it survives a guest freeze and can be read offline;
# otherwise keep it in tmpfs.  Mirror it to the gadget serial line (read by
# gist/usb_gser_log.py on the host) with a byte offset so a host detach does
# not lose the stream, and snapshot the published attributes to the card.
if [ "$staged" = 1 ]; then
	log=$data/mocord.log
	state=$data/state.log
else
	log=/tmp/mocord.log
	state=/tmp/state.log
fi
: > "$log"
: > "$state"

mirror() {
	off=0
	while :; do
		if [ -c /dev/ttyGS0 ]; then
			size=$(wc -c < "$log" 2>/dev/null || echo 0)
			if [ "$size" -gt "$off" ]; then
				if timeout 3 tail -c +$((off + 1)) "$log" \
					> /dev/ttyGS0 2>/dev/null; then
					off=$size
				fi
			fi
		fi
		sleep 1
	done
}
mirror &

snapshot() {
	while :; do
		{
			echo "--- uptime $(cut -d' ' -f1 /proc/uptime)"
			for a in signal_level operator_name; do
				printf '%s=' "$a"
				cat "$modem/$a" 2>/dev/null || echo '?'
			done
			/sbin/ifconfig usb0 2>/dev/null || :
		} >> "$state"
		printf -- '--- heartbeat uptime=%s mem=%s procs=%s\n' \
			"$(cut -d' ' -f1 /proc/uptime 2>/dev/null)" \
			"$(awk '/^MemAvailable:/{print $2}' /proc/meminfo 2>/dev/null)" \
			"$(ls /proc | grep -c '^[0-9]' 2>/dev/null)" >> "$log"
		sync
		sleep 5
	done
}
snapshot &

# Stock's CP image loader (sub_80AE14EA) reads the CM4, GSM and LTE images
# from BML partitions through the AP-side BML service, which is absent under
# Linux. Preload the same partition bytes into CP/DSP SRAM (stock loads the
# exact partition contents, 0xff-padded to the load sizes) and stub the
# loader so CP init proceeds.
set -- \
	/usr/bin/fplinux-mocord -d "$dir" \
	native:alloc native:sci_alloc native:free \
	call:0x80bc6948 \
	call:0x80ac4b4c \
	"loadpad:$dsp/inoi244-cm4.bin:0x80020000:0xc0000" \
	"loadpad:$dsp/gsm_dsp.bin:0x80100000:0x300000" \
	"loadpad:$dsp/lte_dsp.bin:0x80448000:0x2e4000"
if [ "$staged" = 1 ]; then
	set -- "$@" freefw
fi
# At run-21 the MTA (SDI/test) reader spun on the absent serial peer, leaking
# OSA pool blocks until the charge timer's fixed-pool allocation fell back to
# a blocking ThreadX byte-heap alloc on the System Timer Thread and asserted.
# Park the MTA tasks (not the ATC/AT path) as the sibling does for T_CM/T_DIAG.
set -- "$@" \
	park:MS_MTA_RECV park:MTA+Task+ park:MTA_READER+Task+ \
	hook:0x80ae14ea:zero \
	hook:0x80aa2e14:zero \
	hook:0x80cdb1d6:cm_diag \
	txinit \
	irqfwd \
	timeout:0 \
	later:1000:0x80ae1b56 \
	serve:4750 \
	txrun:0
exec "$@" 2>&1 | tee -a "$log"
