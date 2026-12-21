#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

PATH=/bin
export PATH

ramroot_log() {
	if [ -e /dev/kmsg ]; then
		printf '<6>fplinux-ramroot: %s\n' "$1" >/dev/kmsg 2>/dev/null ||
			true
	fi
}

ramroot_reset_bootrom() {
	if [ -e /sys/kernel/sprd_adi/bootrom ]; then
		ramroot_log "resetting to BootROM"
		printf '1' >/sys/kernel/sprd_adi/bootrom 2>/dev/null || true
	fi
}

ramroot_fail() {
	ramroot_log "failed: $1"
	printf 'fplinux-ramroot: %s\n' "$1" >&2
	i=0
	while [ "$i" -lt 10 ]; do
		i=$((i + 1))
		/bin/busybox sleep 1
	done
	ramroot_reset_bootrom
	while :; do
		/bin/busybox sleep 3600
	done
}

/bin/busybox mount -t devtmpfs -o nosuid,noexec,mode=0755 dev /dev ||
	ramroot_fail "cannot mount /dev"
/bin/busybox mount -t proc -o nosuid,nodev,noexec proc /proc ||
	ramroot_fail "cannot mount /proc"
/bin/busybox mount -t sysfs -o nosuid,nodev,noexec sysfs /sys ||
	ramroot_fail "cannot mount /sys"
/bin/busybox mount -t tmpfs \
	-o mode=0755,nosuid,nodev,nr_inodes=800k,size=20%,strictatime tmpfs /run ||
	ramroot_fail "cannot mount /run"
/bin/busybox mkdir -m 0700 /run/fplinux-root ||
	ramroot_fail "cannot create root mount directory"
/bin/busybox mkdir /run/fplinux-root/lower /run/fplinux-root/state ||
	ramroot_fail "cannot create root mount points"

# Bounded self-recovery: if the handoff below stalls, reset into BootROM so
# the host can reload a fixed image without a physical power cycle.
(
	/bin/busybox sleep 45
	[ -e /run/fplinux-ramroot-done ] && exit 0
	ramroot_log "watchdog timeout"
	ramroot_reset_bootrom
) >/run/fplinux-ramroot-watchdog.log 2>&1 &
ramroot_watchdog=$!

ramroot_log "mounting root image"
/bin/busybox mount -t squashfs -o ro,loop /root.squashfs /run/fplinux-root/lower ||
	ramroot_fail "cannot mount compressed root"
ramroot_lowers=/run/fplinux-root/lower
if [ -f /board.squashfs ]; then
	/bin/busybox mkdir /run/fplinux-root/board ||
		ramroot_fail "cannot create board mount point"
	# The temporary board filesystem needs its own identity for OverlayFS indexing.
	/bin/busybox mount -t squashfs \
		-o ro,loop,fplinux_uuid=7e621cd3-c6bf-4dea-8c07-46e968c7bdff \
		/board.squashfs /run/fplinux-root/board ||
		ramroot_fail "cannot mount compressed board files"
	ramroot_lowers=/run/fplinux-root/board:$ramroot_lowers
fi
ramroot_log "root mounted"
/bin/busybox mount -t tmpfs -o mode=0700,size=40M tmpfs /run/fplinux-root/state ||
	ramroot_fail "cannot mount writable root state"
/bin/busybox mkdir -m 0755 /run/fplinux-root/state/upper ||
	ramroot_fail "cannot create writable root"
/bin/busybox mkdir -m 0700 /run/fplinux-root/state/work ||
	ramroot_fail "cannot create root work directory"
/bin/busybox mount -t overlay overlay \
	-o "lowerdir=$ramroot_lowers,upperdir=/run/fplinux-root/state/upper,workdir=/run/fplinux-root/state/work,index=on,redirect_dir=on,xino=auto,metacopy=off" \
	/newroot || ramroot_fail "cannot mount writable root"
ramroot_log "overlay mounted"

while read -r _ramroot_device ramroot_path _ramroot_type ramroot_options _ramroot_rest; do
	[ "$ramroot_path" = /newroot ] || continue
	case ",$ramroot_options," in
	*,index=on,*) ;;
	*) ramroot_fail "root does not preserve copied hard links" ;;
	esac
	case ",$ramroot_options," in
	*,redirect_dir=on,*) ;;
	*) ramroot_fail "root does not support directory rename" ;;
	esac
done </proc/mounts

[ -x /newroot/sbin/init ] || ramroot_fail "system init is missing"
if [ -f /firmware.squashfs ]; then
	/bin/busybox mkdir -p /newroot/lib/firmware ||
		ramroot_fail "cannot create firmware mount point"
	/bin/busybox mount -t squashfs -o ro,loop /firmware.squashfs /newroot/lib/firmware ||
		ramroot_fail "cannot mount firmware image"
	ramroot_log "firmware mounted"
elif [ -d /lib/firmware ]; then
	/bin/busybox mkdir -p /newroot/lib/firmware ||
		ramroot_fail "cannot create firmware directory"
	/bin/busybox cp -a /lib/firmware/. /newroot/lib/firmware/ ||
		ramroot_fail "cannot transfer device firmware"
fi
for ramroot_configuration in usb-transport preparation; do
	[ -f "/etc/fplinux/$ramroot_configuration" ] || continue
	/bin/busybox mkdir -p /newroot/etc/fplinux ||
		ramroot_fail "cannot create runtime configuration directory"
	/bin/busybox cp -p "/etc/fplinux/$ramroot_configuration" "/newroot/etc/fplinux/$ramroot_configuration" ||
		ramroot_fail "cannot transfer runtime configuration: $ramroot_configuration"
done
ramroot_log "moving mounts"
for ramroot_mount in run dev proc sys; do
	/bin/busybox mount --move "/$ramroot_mount" "/newroot/$ramroot_mount" ||
		ramroot_fail "cannot transfer /$ramroot_mount"
done

# Loop devices retain the compressed files after switch_root removes the
# bootstrap runtime and the rest of the initial RAM filesystem.
ramroot_log "switching root"
: >/run/fplinux-ramroot-done || true
kill "$ramroot_watchdog" 2>/dev/null || true
exec /bin/busybox switch_root -c /dev/console /newroot /sbin/init "$@"
