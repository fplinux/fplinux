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
logs=/mnt/card/fplinux-logs
dsp=/lib/firmware/ums9117
mkdir -p /mnt/card
# freefw unmounts /lib/firmware once the images are loaded, so a respawned
# launcher finds no source to copy from.  Reuse what the first run staged
# instead of deleting it (the old code rm -rf'ed the only copy).
if [ -d "$dir" ]; then
	src=$dir
else
	src=
fi
if (grep -q ' /mnt/card ' /proc/mounts ||
	mount -t vfat -o rw /dev/mmcblk0p1 /mnt/card 2>/dev/null) &&
	mkdir -p "$logs"; then
	if [ -n "$src" ]; then
		rm -rf "$data"
		mkdir -p "$data"
		cp -a "$src" "$data/" &&
		mkdir -p "$data/ums9117" &&
		cp "$dsp/inoi244-cm4.bin" "$dsp/gsm_dsp.bin" \
			"$dsp/lte_dsp.bin" "$data/ums9117/" &&
		staged=1
	elif [ -f "$data/fplinux-mocord/code.bin" ]; then
		echo "fplinux-mocord: reusing staged images in $data" >&2
		staged=1
	fi
fi
if [ "$staged" = 1 ]; then
	dir=$data/fplinux-mocord
	dsp=$data/ums9117
else
	echo "fplinux-mocord: SD staging failed, using $dir" >&2
fi

# Kernel freeze diagnostics: report an uninterruptible-sleep task after 20 s
# with its stack, and a CPU that stops scheduling after 10 s (softlockup
# detector, watchdog_thresh=5 in bootargs). Both print to the ttyGS0 console,
# which reaches the host even when guest userspace or the SD card is stuck.
echo 10 > /proc/sys/kernel/hung_task_check_interval_secs 2>/dev/null || :
echo 20 > /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || :
echo 1 > /proc/sys/kernel/hung_task_all_cpu_backtrace 2>/dev/null || :
echo 1 > /proc/sys/kernel/softlockup_all_cpu_backtrace 2>/dev/null || :

export MOCORD_LOCK=0
export MOCORD_RT=0
export MOCORD_LATER_PRIO=1
export MOCORD_SYSFS=1
export MOCORD_TRACE=none
export MOCORD_SAMPLE=2000
# Keep stock's modem init from resetting the MUSB controller and USB PHY
# that carry this console (see install_usb_fake in fplinux-mocord.c).
export MOCORD_FAKE="${MOCORD_FAKE:-0x20200000-0x20202000,0x40430000-0x40433000,0x40608c1c-0x40608cd8,0x40608ce0-0x40609000,0x40310000-0x40311000}"
# Keep stock's SDIO0 bring-up (run-41) from gating, resetting or re-clocking
# the SDHCI controller Linux boots its root filesystem from: preserve the
# SDIO0 gate bit (0x20e00000 bit 7), reset bit (0x20e00004 bit 11) and the
# SDIO0 clock selector fields (0x2150006c/0x21500074 bits 2:0), and drop any
# stock write into the SDHCI host register window itself.
export MOCORD_GUARD="${MOCORD_GUARD:-0x20e00000:0x80,0x20e00004:0x800,0x2150006c:0x7,0x21500074:0x7}"
export MOCORD_NOWRITE="${MOCORD_NOWRITE:-0x20300000-0x20301000}"

# Freeze diagnostic (run-29): stream the stock CP's output straight to the
# gadget serial line (read by gist/usb_gser_log.py on the host) and keep the
# small state files in tmpfs.  No log writes touch the SD card and the stock
# output is not sent through printk, so a guest that stops streaming while the
# kernel is alive tells us the stall is inside the hosted CP / its own
# scheduler rather than the SD writeback or console paths.  The SD card is
# still used to stage the modem images, as before.
log=/dev/ttyGS0
state=/tmp/state.log
kmsg=/tmp/kmsg.log
diag=/tmp/diag.log
wdlog=/tmp/mocord-wd.log
: > "$state"
: > "$kmsg"
: > "$diag"
: > "$wdlog"

# Freeze diagnostics: log where the main process is, plus /proc/stat,
# /proc/interrupts and process states every second, both on the card and as a
# compact line in the mirrored log so the host sees it until the guest stops.
export MOCORD_WATCHDOG=1
export MOCORD_WD_KEEP=1
export MOCORD_WD_LOG="$wdlog"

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
mirror_pid=
if [ -c "$log" ]; then
	mirror &
	mirror_pid=$!
fi

diag() {
	{
		printf '=== diag up=%s T=%s\n' \
			"$(cut -d' ' -f1 /proc/uptime 2>/dev/null || :)" \
			"$(date +%s 2>/dev/null || :)"
		grep -E '^(cpu |cpu0 |intr |ctxt |processes|procs_running|procs_blocked|softirq )' \
			/proc/stat 2>/dev/null || :
		echo '-- interrupts'
		cat /proc/interrupts 2>/dev/null || :
		echo '-- softirqs'
		cat /proc/softirqs 2>/dev/null || :
		echo '-- loadavg'
		cat /proc/loadavg 2>/dev/null || :
		echo '-- ps'
		ps -o pid,ppid,stat,time,comm 2>/dev/null || :
		echo '-- mocord-wd'
		tail -n 2 "$wdlog" 2>/dev/null || :
	} >> "$diag"
	up=$(cut -d' ' -f1 /proc/uptime 2>/dev/null || :)
	cpu=$(grep '^cpu ' /proc/stat 2>/dev/null || :)
	intr=$(awk '/^intr /{print $2}' /proc/stat 2>/dev/null || :)
	ctxt=$(awk '/^ctxt /{print $2}' /proc/stat 2>/dev/null || :)
	run=$(awk '/^procs_running /{print $2}' /proc/stat 2>/dev/null || :)
	blk=$(awk '/^procs_blocked /{print $2}' /proc/stat 2>/dev/null || :)
	irq=$(awk '/^[[:space:]]*[0-9]+:/{printf "%s=%s ", $1, $2}' \
		/proc/interrupts 2>/dev/null || :)
	printf -- '--- diag up=%s %s intr=%s ctxt=%s run=%s blk=%s irq=%s\n' \
		"$up" "$cpu" "$intr" "$ctxt" "$run" "$blk" "$irq" >> "$log"
}

snapshot() {
	n=0
	while :; do
		n=$((n + 1))
		{
			echo "--- uptime $(cut -d' ' -f1 /proc/uptime)"
			grep -E '^(MemTotal|MemFree|MemAvailable|SwapTotal|SwapFree|Cached):' /proc/meminfo 2>/dev/null || :
			for a in signal_level operator_name; do
				printf '%s=' "$a"
				cat "$modem/$a" 2>/dev/null || echo '?'
			done
			/sbin/ifconfig usb0 2>/dev/null || :
		} >> "$state"
		printf -- '--- heartbeat uptime=%s mem=%s free=%s swapfree=%s procs=%s\n' \
			"$(cut -d' ' -f1 /proc/uptime 2>/dev/null)" \
			"$(awk '/^MemAvailable:/{print $2}' /proc/meminfo 2>/dev/null)" \
			"$(awk '/^MemFree:/{print $2}' /proc/meminfo 2>/dev/null)" \
			"$(awk '/^SwapFree:/{print $2}' /proc/meminfo 2>/dev/null)" \
			"$(ls /proc | grep -c '^[0-9]' 2>/dev/null)" >> "$log"
		diag
		dmesg 2>/dev/null | tail -n 40 >> "$kmsg" || :
		sleep 2
	done
}
snapshot &
snapshot_pid=$!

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
"$@" >> "$log" 2>&1 &
modem_pid=$!
cleanup() {
	kill "$modem_pid" $mirror_pid "$snapshot_pid" 2>/dev/null || :
	wait "$modem_pid" 2>/dev/null || :
}
trap cleanup TERM INT HUP
wait "$modem_pid"
rc=$?
trap - TERM INT HUP
kill $mirror_pid "$snapshot_pid" 2>/dev/null || :
wait 2>/dev/null || :
exit "$rc"
