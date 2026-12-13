#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Compile the real KNI -> network pump -> KNI test against prepared headers.
# Arguments: phoneME port, upstream source, generated MIDP/ROM headers,
# CLDC dist headers, package support headers and a new output directory.
set -eu
[ "$#" -eq 6 ] || {
	echo "usage: $0 PORT PHONE_ME GENERATED CLDC_INCLUDE SUPPORT OUT" >&2
	exit 2
}
port=$1
upstream=$2
rom=$3
cldc_include=$4
support=$5
out=$6
core="$port/port/bluetooth"
transport="$port/port/bluetooth-transport"
unset CDPATH
here=$(cd -- "$(dirname -- "$0")" && pwd)
mkdir "$out"
find "$upstream/midp/src" "$upstream/cldc/src/vm" -type d -name include |
	sed 's/^/-I/' >"$out/includes"
find "$upstream/pcsl" -type d | sed 's/^/-I/' >>"$out/includes"
cc=${CC:-cc}
common="-std=gnu99 -Wall -Wextra -Werror -ffunction-sections -fdata-sections"
"$cc" $common -Dclock_gettime=test_clock_gettime \
	-Dgetsockopt=test_getsockopt -Dsetsockopt=test_setsockopt \
	-I "$port" -I "$transport" -I "$core" -I "$port/port/network" \
	-I "$here/compat" -I "$port/midp/port" \
	-c "$transport/fplinux-pm-l2cap.c" -o "$out/l2cap.o"
"$cc" $common -Dclock_gettime=test_clock_gettime \
	-Dgetsockopt=test_getsockopt -DFPLINUX_PM_L2CAP_TEST \
	-I "$port" -I "$transport" -I "$core" -I "$port/port/network" \
	-I "$here/compat" -I "$port/midp/port" \
	-c "$core/fplinux-pm-live-security.c" -o "$out/live.o"
"$cc" $common -Dclock_gettime=test_clock_gettime \
	-I "$rom" -I "$cldc_include" -I "$port" -I "$port/port/network" \
	-I "$transport" -I "$core" -I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$port/port/network/fplinux-pm-network.c" -o "$out/network.o"
"$cc" $common -Dclock_gettime=test_clock_gettime \
	-Dgetsockopt=test_getsockopt -DFPLINUX_PM_L2CAP_TEST \
	-I "$port" -I "$transport" -I "$core" -I "$port/port/network" \
	-I "$here/compat" -I "$port/midp/port" \
	-c "$here/l2cap_pump_test.c" -o "$out/test.o"
"$cc" $common -DFPLINUX_PM_L2CAP_TEST \
	-Dclock_gettime=test_clock_gettime -Dsocket=test_socket \
	-Dconnect=test_connect -Dbind=test_bind -Dlisten=test_listen \
	-Daccept4=test_accept4 -Dgetsockopt=test_getsockopt \
	-Dsetsockopt=test_setsockopt -Dgetsockname=test_getsockname \
	-Dgetpeername=test_getpeername -I "$port" -I "$transport" \
	-I "$core" -I "$port/port/network" -I "$here/compat" \
	-I "$port/midp/port" \
	-c "$transport/fplinux-pm-rfcomm.c" -o "$out/rfcomm.o"
"$cc" $common -DFPLINUX_PM_L2CAP_TEST -Dclock_gettime=test_clock_gettime \
	-I "$port" -I "$transport" -I "$core" -I "$port/port/network" \
	-I "$here/compat" -I "$port/midp/port" \
	-c "$here/rfcomm_live_security_test.c" -o "$out/rfcomm-test.o"
"$cc" $common -I "$rom" -I "$cldc_include" -I "$support" -I "$port" \
	-I "$transport" -I "$core" -I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$core/fplinux-pm-bluetooth.c" -o "$out/bluetooth.o"
"$cc" $common -I "$rom" -I "$cldc_include" -I "$support" -I "$port" \
	-I "$transport" -I "$core" -I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$here/adapter-reentry-test.c" -o "$out/adapter-test.o"
"$cc" $common -I "$core" \
	-c "$core/fplinux-name-operation.c" -o "$out/name-operation.o"
"$cc" $common -I "$core" \
	-c "$core/fplinux-remote-name.c" -o "$out/remote-name.o"
"$cc" ${LDFLAGS:-} -DFPLINUX_PM_L2CAP_TEST -ffunction-sections -fdata-sections \
	-Wl,--gc-sections "$out/l2cap.o" "$out/live.o" "$out/network.o" \
	"$out/test.o" "$transport/fplinux-pm-l2cap-close.c" \
	-I "$transport" -o "$out/pump-test"
"$cc" $common -I "$core" \
	-c "$core/fplinux-pm-address.c" -o "$out/address.o"
"$cc" ${LDFLAGS:-} -DFPLINUX_PM_L2CAP_TEST -ffunction-sections -fdata-sections \
	-Wl,--gc-sections "$out/rfcomm.o" "$out/live.o" "$out/network.o" \
	"$out/rfcomm-test.o" "$out/address.o" \
	"$transport/fplinux-pm-l2cap-close.c" \
	-I "$transport" -o "$out/rfcomm-test"
"$cc" ${LDFLAGS:-} -Wl,--gc-sections "$out/bluetooth.o" \
	"$out/adapter-test.o" "$out/name-operation.o" "$out/remote-name.o" \
	"$out/network.o" "$out/live.o" "$transport/fplinux-pm-l2cap-close.c" \
	-I "$transport" \
	-o "$out/adapter-test"
sdp="$port/port/bluetooth-sdp"
bluez_cflags=$(pkg-config --cflags bluez)
bluez_libs=$(pkg-config --libs bluez)
"$cc" $common $bluez_cflags -I "$rom" -I "$cldc_include" -I "$support" \
	-I "$port" -I "$sdp" -I "$transport" -I "$core" \
	-I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$sdp/fplinux-pm-sdp-client.c" -o "$out/sdp-client.o"
"$cc" $common $bluez_cflags -I "$sdp" -c "$here/sdp-select-test.c" \
	-o "$out/sdp-select-test.o"
"$cc" ${LDFLAGS:-} -Wl,--gc-sections "$out/sdp-client.o" \
	"$out/sdp-select-test.o" $bluez_libs -o "$out/sdp-select-test"
"$cc" $common $bluez_cflags -Dsocket=test_socket -Dconnect=test_connect \
	-I "$rom" -I "$cldc_include" -I "$support" -I "$port" -I "$sdp" \
	-I "$transport" -I "$core" -I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$sdp/fplinux-pm-sdp-client.c" -o "$out/sdp-client-inquiry.o"
"$cc" $common -I "$rom" -I "$cldc_include" -I "$support" -I "$port" \
	-I "$sdp" -I "$transport" -I "$core" -I "$port/midp/port" \
	-I "$upstream/cldc/src/vm/share/runtime" \
	-I "$upstream/cldc/src/vm/share/natives" \
	-I "$upstream/cldc/src/vm/cpu/arm" @"$out/includes" \
	-c "$here/inquiry-isolation-test.c" -o "$out/inquiry-isolation-test.o"
"$cc" ${LDFLAGS:-} -Wl,--gc-sections "$out/bluetooth.o" \
	"$out/inquiry-isolation-test.o" "$out/sdp-client-inquiry.o" \
	"$out/name-operation.o" "$out/remote-name.o" "$out/network.o" \
	"$out/live.o" "$transport/fplinux-pm-l2cap-close.c" \
	-I "$transport" $bluez_libs -o "$out/inquiry-isolation-test"
tests="$out/pump-test $out/rfcomm-test $out/adapter-test
	$out/sdp-select-test $out/inquiry-isolation-test"
if [ -n "${RUNNER:-}" ]; then
	for test in $tests; do
		"$RUNNER" "$test"
	done
else
	for test in $tests; do
		"$test"
	done
fi
