#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Start the stock MOCOR modem images as a Linux process.
set -eu

dir=/lib/firmware/fplinux-mocord
modem=/sys/class/fplinux_modem/modem

# Starting a second mocord in the same boot freezes the guest around
# Brightness_value = 15 (run-38/39/74); /run is a fresh tmpfs every boot, so
# keep a marker and refuse a same-boot restart.  A clean BootROM cycle clears
# it.  This is the last line of defence after a failed first start.
started_marker=/run/fplinux-mocord.started
if [ -e "$started_marker" ]; then
	echo "fplinux-mocord: stock MOCOR already ran in this boot; refusing a second start (use a BootROM cycle)" >&2
	exit 1
fi
: > "$started_marker"

# Give the USB network and management SSH a moment to settle before the
# stock modem image starts, so a startup problem does not cut the console.
sleep 120

# Free the render/audio/OBEX/desktop services before stock's memory pools start
# growing: run-41 died in kswapd0 with only ~8 MB available.  These services
# are not needed for the modem and stay stopped (run-42 stopped them by hand).
# Run-80 also stops the idle input/jack/brightness/bluetooth/dbus stack: each
# service adds supervise-daemon + kmsg reader processes and periodic wakeups,
# which compete with the modem on this single-core PREEMPT_NONE kernel.
for svc in fplinux-session fplinux-audiod fplinux-obexd \
	fplinux-brightness fplinux-input fplinux-jack bluetooth dbus; do
	if [ -x "/etc/init.d/$svc" ]; then
		rc-service "$svc" stop >/dev/null 2>&1 || :
	fi
done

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
		# Run-70: the staged code.bin on the SD card had one 1024-byte
		# range of 0xff while the source was intact, and mocord then hit
		# an illegal instruction there.  Flush the copy to the card,
		# evict its page cache, and compare every staged image against
		# the source so a stale/unwritten SD block cannot reach mocord.
		rm -rf "$data"
		mkdir -p "$data"
		if cp -a "$src" "$data/" &&
		   mkdir -p "$data/ums9117" &&
		   cp "$dsp/inoi244-cm4.bin" "$dsp/gsm_dsp.bin" \
		      "$dsp/lte_dsp.bin" "$data/ums9117/"; then
			sync || :
			echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || :
			ok=1
			for f in code.bin rw.bin iram.bin nv.bin user.bin \
				hooks.txt; do
				cmp -s "$src/$f" "$data/fplinux-mocord/$f" ||
					ok=0
			done
			for f in inoi244-cm4.bin gsm_dsp.bin lte_dsp.bin; do
				cmp -s "$dsp/$f" "$data/ums9117/$f" || ok=0
			done
			if [ "$ok" = 1 ]; then
				staged=1
			else
				echo "fplinux-mocord: staged images failed verification" >&2
				rm -rf "$data"
			fi
		fi
	elif [ -f "$data/fplinux-mocord/code.bin" ]; then
		echo "fplinux-mocord: reusing staged images in $data" >&2
		staged=1
	fi
fi
if [ "$staged" = 1 ]; then
	dir=$data/fplinux-mocord
	dsp=$data/ums9117
	sync || :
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

# Keep the stock code/data and user-image pages resident on fault: SD-card or
# zram major faults took milliseconds and made the GSM DSP assert
# dspintisr.c:0x24b / 0x1c20/0x1c61 (run-81 still had 454 major faults with
# code.bin mlocked but CP data and user.bin pageable).  With MOCORD_LOCK=self
# code.bin is verified and mlocked in setup and lock_memory() adds
# MLOCK_ONFAULT for CP data and touched user-image pages; "core" leaves
# user.bin pageable; "all" uses mlockall.
# Run-94 OOM-killed mocord during early mode-14 CP init with self/prefault:
# the 11.5 MB mlocked code.bin plus CP data locked on fault left only ~15 MB
# MemAvailable (run-93 mode 21 survived similar pressure by luck).  The
# run-95 diagnostic turns MOCORD_LOCK=0 (which also skips the code.bin mlock
# in setup and prefault) to keep run-66's ~25 MB headroom while tracing
# WCDMA mode 14.  Restore "self"/"1" for normal boots.
export MOCORD_LOCK=${MOCORD_LOCK:-0}
export MOCORD_PREFAULT=${MOCORD_PREFAULT:-0}
export MOCORD_RTPROF=${MOCORD_RTPROF:-1}
# Run-80: the sibling's SCHED_FIFO 50 fixed DSP deadline asserts on its
# PREEMPT_RT kernel (docs/lte.md, handoff.md); INOI had forced this to 0.
# The stock GSM DSP expects its frame every 4.6 ms and run-79 still showed
# 7-19 ms off-CPU stalls around the launcher's shell/dmesg heartbeat loop.
export MOCORD_RT=${MOCORD_RT:-50}
export MOCORD_LATER_PRIO=1
export MOCORD_SYSFS=1
export MOCORD_TRACE=none
export MOCORD_SAMPLE=2000
# Keep stock's modem init from resetting the MUSB controller and USB PHY
# that carry this console (see install_usb_fake in fplinux-mocord.c).
# ADI accesses in these ranges read 0 / drop writes, except that the stock
# LDO driver's ANA reads/writes for the SIM, RF/PA and DCDC rails (plus the
# shared aux registers it read-modify-writes) are passed through under the
# ADI user lock.  The whole PMIC/ANA page 0x40608000..0x40609000 is emulated
# so no stock direct access can bypass that lock or touch Linux-owned rails.
export MOCORD_FAKE="${MOCORD_FAKE:-0x20200000-0x20202000,0x40430000-0x40433000,0x40608000-0x40609000,0x40310000-0x40311000}"
# Linux owns the SDHCI clock/reset controls.  Stock writes the AHB gate state
# at 0x20e00000/0x20e00004 directly, which the GUARD merge protects, but it
# also writes the write-one SET/CLEAR aliases at 0x20e01000/0x20e02000 (run-45:
# stock's failed Card_SD teardown gated SDIO0 through there and Linux's next
# SDHCI register read took a synchronous external abort).  Drop the alias
# writes as well; the state registers stay guarded.
export MOCORD_GUARD="${MOCORD_GUARD:-0x20e00000:0x80,0x20e00004:0x800,0x2150006c:0x7,0x21500074:0x7}"
export MOCORD_NOWRITE="${MOCORD_NOWRITE:-0x20300000-0x20301000,0x20e01000-0x20e01008,0x20e02000-0x20e02008}"
# Run-54: SIM LDO rails now really power up, but there is still no ATR.
# Trace the SIM clock/gate registers (0x71300000/0x2150007c) and the SIM0/1
# controller windows (0x70f00000/0x71000000) through the emulated I/O path so
# the next run shows whether the card clock is enabled during init.
export MOCORD_SIMDBG="${MOCORD_SIMDBG:-0}"
if [ "$MOCORD_SIMDBG" != 0 ]; then
	export MOCORD_IOTRAP="${MOCORD_IOTRAP:-0x71300000-0x71303000,0x21500000-0x21501000,0x70f00000-0x70f01000,0x71000000-0x71001000}"
fi
export MOCORD_SIMTRACE="${MOCORD_SIMTRACE:-0}"
# Run-66 diagnostic: trace GPTA/Comanche busy-check inputs and GPTA/WCDMA I/O.
# Enabled for the run-94 diagnostic boot so the boot log captures why the
# WCDMA GPTA request stays busy and whether lines 113/115 wake.
export MOCORD_GPTADBG="${MOCORD_GPTADBG:-1}"
# The stock AP resource loader reads its 25 MB sres0001 container through the
# BML hook (bml_read).  The image does not fit in the device-data capsule (that
# capsule is already at the ~14 MB boot-RAM limit), so keep it on the SD card
# outside $data, which the launcher rewrites on every boot.  Upload the
# BCH12-corrected image with
# `ssh ... 'cat > /mnt/card/fplinux-sres.bin' < corrected/sres.bin`.
export MOCORD_SRES="${MOCORD_SRES:-/mnt/card/fplinux-sres.bin}"

# Optional extra mocord command-line arguments for controlled hardware tests,
# one argv token per line, appended after the fixed CP-init call so their
# later:/at: timestamps are measured from txrun start and run after CP init has
# returned.  This lets a test write e.g. `later:25000:0x810706ea:0` or
# `at:30000:AT+CSQ` to /mnt/card/fplinux-mocord.extra during the startup delay
# without rebuilding the image for each boot.
extra_args_file=/mnt/card/fplinux-mocord.extra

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
# Run-79 rtprof's remaining 7-11 ms late events lined up with this loop:
# every 2 s it forked ps/dmesg/awk/grep/cut/ls and wrote to ttyGS0.  Keep the
# loop available for a diagnostic boot, but off by default while the modem
# runs; the host-side watcher and rtprof still monitor progress.
snapshot_pid=
if [ "${MOCORD_SNAPSHOT:-0}" = 1 ]; then
	snapshot &
	snapshot_pid=$!
fi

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
# The image setup itself unmounts /lib/firmware as soon as it knows the
# images were staged on the card (freeing ~14 MB before copying them to
# anonymous memory); keep the token for the non-staged fallback.  lockmem
# then locks only mocord's own image/libraries.
if [ "$staged" = 1 ]; then
	set -- "$@" freefw
fi
set -- "$@" lockmem warmuser
# At run-21 the MTA (SDI/test) reader spun on the absent serial peer, leaking
# OSA pool blocks until the charge timer's fixed-pool allocation fell back to
# a blocking ThreadX byte-heap alloc on the System Timer Thread and asserted.
# Park the MTA tasks (not the ATC/AT path) as the sibling does for T_CM/T_DIAG.
set -- "$@" \
	park:MS_MTA_RECV park:MTA+Task+ park:MTA_READER+Task+ \
	hook:0x80ae14ea:zero \
	hook:0x80aa2e14:zero \
	hook:0x80cdb1d6:cm_diag
if [ "$MOCORD_SIMTRACE" != 0 ]; then
	set -- "$@" \
		hook:0x80a0ccd2:simtr_ccd2 \
		hook:0x80a0aafc:simtr_aafc \
		hook:0x80a0aa72:simtr_aa72 \
		hook:0x80a0df7e:simtr_df7e \
		hook:0x80a10130:simtr_dir
fi
set -- "$@" \
	txinit \
	irqfwd \
	timeout:0 \
	later:1000:0x80ae1b56
# Extra tokens must follow later:1000: CP init returns after creating the
# protocol tasks, and later_entry processes its list in argv order.  Tokens
# placed before the fixed call would run first (they would sleep and issue
# calls/AT before CP init even started).
if [ -r "$extra_args_file" ]; then
	while IFS= read -r arg; do
		[ -n "$arg" ] && set -- "$@" "$arg"
	done < "$extra_args_file"
fi
set -- "$@" \
	serve:4750 \
	txrun:0
"$@" >> "$log" 2>&1 &
modem_pid=$!
cleanup() {
	# Always stop the snapshot loop, including the set -e path where the
	# modem exits nonzero (run-74 left PID 1084 orphaned writing to ttyGS0).
	# Reap only our direct children: the OpenRC output_logger kmsg processes
	# are also children and wait for our stdout to close, so an unqualified
	# `wait` here deadlocks the launcher (run-75).
	trap - EXIT
	if [ -n "${snapshot_pid:-}" ]; then
		kill "$snapshot_pid" 2>/dev/null || :
		wait "$snapshot_pid" 2>/dev/null || :
	fi
	if [ -n "${modem_pid:-}" ]; then
		kill "$modem_pid" 2>/dev/null || :
		wait "$modem_pid" 2>/dev/null || :
	fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
rc=0
wait "$modem_pid" || rc=$?
exit "$rc"
