#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build-time self-test of the ARM VM under qemu-arm: the CLDC vectors on the
# bare VM and as a MIDlet, and the headless hello MIDlet. The vectors' oracle
# is OpenJDK 8 HotSpot (vectors-hotspot.expected); vectors-cldc.diff lists the
# known CLDC-HI differences (tan rounding, "0.0010", NaN/Infinity parsing).
#
# usage: run.sh WORK_DIR
# environment: FPLINUX_PM_JDK, FPLINUX_PM_PREVERIFY, FPLINUX_PM_QEMU_ARM,
#              FPLINUX_PM_CLASSES (system classes.zip), FPLINUX_PM_CLDC_VM,
#              FPLINUX_PM_HEADLESS, FPLINUX_PM_SYSROOT (target libraries)
set -eu

here=$(cd "$(dirname "$0")" && pwd)
work=${1:?usage: run.sh WORK_DIR}
jdk=${FPLINUX_PM_JDK:?}
preverify=${FPLINUX_PM_PREVERIFY:?}
qemu_arm=${FPLINUX_PM_QEMU_ARM:?}
classes=${FPLINUX_PM_CLASSES:?}
cldc_vm=${FPLINUX_PM_CLDC_VM:?}
headless=${FPLINUX_PM_HEADLESS:?}
sysroot=${FPLINUX_PM_SYSROOT:?}

# Compiles one fixture package against the system classes into a JAR.
build_jar() {
	name=$1
	manifest=$2
	mkdir -p "${work}/${name}/classes" "${work}/${name}/preverified/META-INF"
	find "${here}/fplinux/fixtures/${name}" -name '*.java' | LC_ALL=C sort \
		>"${work}/${name}/sources.txt"
	"${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
		-encoding UTF-8 -bootclasspath "${classes}" \
		-d "${work}/${name}/classes" "@${work}/${name}/sources.txt" ||
		fail "${name} fixture does not compile"
	"${preverify}" -classpath "${classes}" -d "${work}/${name}/preverified" \
		"${work}/${name}/classes" ||
		fail "${name} fixture does not preverify"
	cp "${manifest}" "${work}/${name}/preverified/META-INF/MANIFEST.MF"
	"${jdk}/bin/jar" cfm "${work}/${name}.jar" "${manifest}" \
		-C "${work}/${name}/preverified" fplinux ||
		fail "${name} fixture does not package"
}

fail() {
	echo "phoneME self-test: FAIL: $1"
	echo "phoneME self-test: FAIL: $1" >&2
	exit 1
}

run_jit_fixture() (
	jit_mode=$1
	jit_trace=$2
	log=$3
	shift 3
	if ! FPLINUX_PHONEME_JIT=${jit_mode} FPLINUX_PHONEME_JIT_TRACE=${jit_trace} \
		"${qemu_arm}" -L "${sysroot}" "${headless}" \
		--timeout-ms 30000 "${work}/jit.jar" "$@" >"${log}" 2>&1; then
		cat "${log}" >&2
		fail "JIT fixture failed with JIT=${jit_mode} trace=${jit_trace}"
	fi
)

mkdir -p "${work}"
build_jar network "${here}/network.mf"
python3 "${here}/run-network.py" "${work}/network.jar"

build_jar httpempty "${here}/httpempty.mf"
python3 "${here}/run-http-empty.py" "${work}/httpempty.jar"

build_jar loader "${here}/loader.mf"
python3 "${here}/run-loader.py" "${work}/loader.jar"

build_jar jit "${here}/jit.mf"
# Classes with hand-made stack maps for the verifier check below.
python3 "${here}/make-verify-classes.py" "${work}/jit/preverified/fplinux/fixtures/jit"
"${jdk}/bin/jar" uf "${work}/jit.jar" -C "${work}/jit/preverified" fplinux/fixtures/jit
run_jit_fixture '' 1 "${work}/jit-interpreted.txt"
run_jit_fixture 1 0 "${work}/jit-compiled.txt"
for output in "${work}/jit-interpreted.txt" "${work}/jit-compiled.txt"; do
	grep -qx 'PM-JIT result=-1156218545' "${output}" || {
		cat "${output}" >&2
		fail "JIT fixture checksum differs"
	}
	grep -qx 'PM-JIT wrong-remainders=0' "${output}" || {
		cat "${output}" >&2
		fail "JIT fixture produced an incorrect floating-point remainder"
	}
	# 104448 calls, each returning the width 3.
	grep -qx 'PM-JIT region-widths=313344' "${output}" || {
		cat "${output}" >&2
		fail "JIT fixture reused a folded multiply-add expression"
	}
	grep '^PM-JIT ' "${output}"
done
if grep -q 'Compiling ' "${work}/jit-interpreted.txt"; then
	fail "a method compiled in interpreted mode"
fi
# Compiler trace can interrupt MIDlet output, so inspect it separately.
run_jit_fixture 1 1 "${work}/jit-trace.txt"
awk '
    /Compiling / {
        method = /JitMIDlet\.(hotLoop|countWrongRemainders|regionWidth)/ ? $0 : ""
    }
    method && /<done [1-9][0-9]*>/ {
        print method; print
        if (method ~ /\.hotLoop/) integer = 1
        if (method ~ /\.countWrongRemainders/) remainder = 1
        if (method ~ /\.regionWidth/) region = 1
        method = ""
    }
    END { exit !(integer && remainder && region) }
' "${work}/jit-trace.txt" || {
	cat "${work}/jit-trace.txt" >&2
	fail "JIT did not compile all arithmetic methods"
}

for kind in LongMath FloatBits Regression; do
	regression=0
	counts=''
	copy_marker=''
	case ${kind} in
	LongMath)
		expected='PM-JIT-LONG hash=5564715207957261824'
		methods='multiply divideByPowersOfTwo divideByOthers'
		;;
	FloatBits)
		expected='PM-JIT-FLOATBITS hash=-976795926404499192'
		methods='floatFlows doubleFlows'
		;;
	Regression)
		regression=1
		expected='PM-JIT-REGRESSION bad=0'
		counts='PM-JIT-REGRESSION copies=2500 valid=625 invalid=1875'
		copy_marker='PM-JIT-REGRESSION copy-tail'
		# magnitude and zeroOrOneAndAHalf are inlined into startApp; the
		# arraycopy-in-try check is in its loop because a short separate
		# method can finish without a compiler tick sampling it. The loop
		# alternates valid and out-of-bounds destination lengths. Alias
		# must compile before the loop's store branch ever runs.
		methods='startApp step update pick remainder mixed isString storeIsString alias'
		;;
	esac
	fixture="fplinux.fixtures.jit.Jit${kind}MIDlet"
	for mode in '' 1; do
		output="${work}/jit-${kind}-${mode:-0}.txt"
		run_jit_fixture "${mode}" 0 "${output}" "${fixture}"
		grep -Fqx "${expected}" "${output}" || {
			cat "${output}" >&2
			fail "${kind} result differs with JIT=${mode:-0}"
		}
		if [ -n "${counts}" ]; then
			grep -Fqx "${counts}" "${output}" || {
				cat "${output}" >&2
				fail "${kind} copy counts differ with JIT=${mode:-0}"
			}
		fi
	done
	trace="${work}/jit-${kind}-trace.txt"
	run_jit_fixture 1 1 "${trace}" "${fixture}"
	awk -v prefix="fplinux/fixtures/jit/Jit${kind}MIDlet" \
		-v methods="${methods}" -v bad_line="${expected}" \
		-v counts="${counts}" -v copy_marker="${copy_marker}" \
		-v regression="${regression}" '
		BEGIN {
			regression = (regression == 1)
			n = split(methods, names, " ")
			for (i = 1; i <= n; i++) {
				full = (names[i] == "alias") ? (prefix "$Derived.alias") : (prefix "." names[i])
				pending[full] = 1
			}
		}
		regression && index($0, copy_marker) {
			if (!startapp_done) copy_marker_before_start = 1
			if (loop_done) copy_marker_after_loop = 1
			copy_marker_seen = 1
			next
		}
		regression && index($0, "PM-JIT-REGRESSION loop-done") {
			if (!alias_done) alias_after_loop = 1
			loop_done = 1
			next
		}
		regression && index($0, counts) {
			if (!loop_done) counts_before_loop = 1
			counts_seen = 1
			next
		}
		regression && index($0, bad_line) {
			if (!loop_done) bad_before_loop = 1
			bad_seen = 1
			next
		}
		/Compiling / {
			full = $(NF)
			method = full in pending ? full : ""
		}
		method && /<done [1-9][0-9]*>/ {
			if (method == prefix ".startApp") {
				if (copy_marker_seen) startapp_after_copy = 1
				startapp_done = 1
			}
			if (method == prefix "$Derived.alias") {
				if (loop_done) alias_after_loop = 1
				alias_done = 1
			}
			delete pending[method]
			method = ""
		}
		END {
			fail = 0
			for (full in pending) fail = 1
			if (regression) {
				if (!startapp_done || startapp_after_copy) fail = 1
				if (!copy_marker_seen || copy_marker_before_start ||
				    copy_marker_after_loop) fail = 1
				if (!alias_done || alias_after_loop) fail = 1
				if (!loop_done) fail = 1
				if (!counts_seen || counts_before_loop) fail = 1
				if (!bad_seen || bad_before_loop) fail = 1
			}
			exit fail
		}
	' "${trace}" || {
		cat "${trace}" >&2
		fail "JIT did not compile the ${kind} methods before their checks"
	}
done

# Deoptimization at the timer check of a backward conditional branch; only
# compiled code has that check.
run_jit_fixture 1 0 "${work}/jit-deopt.txt" fplinux.fixtures.jit.JitDeoptMIDlet
grep -qx 'PM-JIT-DEOPT override=2 sum ok' "${work}/jit-deopt.txt" || {
	cat "${work}/jit-deopt.txt" >&2
	fail "a deoptimized loop ran its branch again"
}

# Stack maps past the 512 bytes of a method that the verifier keeps in its
# cache (make-verify-classes.py): one class is accepted; a class with no map
# for the instruction after a return, and classes whose maps are out of order
# or repeated, are rejected. The number in the message is the check that
# rejected the class: 10 is a missing map after a transfer of control, 33 a map
# out of order.
run_jit_fixture '' 0 "${work}/verify-maps.txt" fplinux.fixtures.jit.VerifyMapsMIDlet
for expected in \
	'PM-VERIFY VerifyLong accepted 1 2 3' \
	'PM-VERIFY VerifyNoMap rejected java.lang.Error: ClassFormatError:  10' \
	'PM-VERIFY VerifyUnordered rejected java.lang.Error: ClassFormatError:  33' \
	'PM-VERIFY VerifyDuplicate rejected java.lang.Error: ClassFormatError:  33'; do
	grep -Fqx "${expected}" "${work}/verify-maps.txt" || {
		cat "${work}/verify-maps.txt" >&2
		fail "the verifier did not give '${expected}'"
	}
done

# An exception from the inlined array access reaches the caller's handler.
for mode in '' 1; do
	output="${work}/jit-inline-${mode:-0}.txt"
	run_jit_fixture "${mode}" 0 "${output}" fplinux.fixtures.jit.JitInlineMIDlet
	grep -Fqx 'PM-JIT-INLINE handler caught=8571 null=2858 sum=132861' "${output}" || {
		cat "${output}" >&2
		fail "inlined exceptions did not reach the handler with JIT=${mode:-0}"
	}
done
run_jit_fixture 1 1 "${work}/jit-inline-trace.txt" fplinux.fixtures.jit.JitInlineMIDlet
awk '
	/Compiling / { handler = $NF ~ /\/JitInlineMIDlet\.handler$/ }
	handler && /<done [1-9][0-9]*>/ { seen = 1 }
	END { exit !seen }
' "${work}/jit-inline-trace.txt" || {
	cat "${work}/jit-inline-trace.txt" >&2
	fail "JIT did not compile the caller with an inlined exception"
}

# Hot calls from a class initializer must not recompile after each trap.
init_result="${work}/jit-class-init-result.txt"
run_jit_fixture 1 0 "${init_result}" fplinux.fixtures.jit.JitClassInitLoopMIDlet
grep -Fqx 'PM-JIT-CLINIT-LOOP total=123259685' "${init_result}" || {
	cat "${init_result}" >&2
	fail "JIT class initialization checksum differs"
}

# Compiler trace shares the output stream with System.out.
init_trace="${work}/jit-class-init.txt"
run_jit_fixture 1 1 "${init_trace}" fplinux.fixtures.jit.JitClassInitLoopMIDlet
awk '
	match($0, /Compiling fplinux\/fixtures\/jit\/ClassInitLoop\$Spin\.[^[:space:]]+/) {
		method = substr($0, RSTART + 10, RLENGTH - 10)
		if (++attempts[method] > 500) repeated = 1
		seen = 1
	}
	END { exit !(seen && !repeated) }
' "${init_trace}" || {
	cat "${init_trace}" >&2
	fail "JIT class initialization did not compile its hot calls or recompiled repeatedly"
}

build_jar hello "${here}/hello.mf"
build_jar vectors "${here}/vectors.mf"
cp "${here}/vectors-hotspot.expected" "${work}/vectors-expected.txt"
patch -s "${work}/vectors-expected.txt" "${here}/vectors-cldc.diff"

if ! timeout -k 5 60 "${qemu_arm}" "${cldc_vm}" -cp "${classes}:${work}/vectors.jar" \
	fplinux.fixtures.vectors.Vectors >"${work}/vectors-vm.txt"; then
	cat "${work}/vectors-vm.txt" >&2
	fail "CLDC vectors on the bare VM failed (${work}/vectors-vm.txt)"
fi
cmp -s "${work}/vectors-expected.txt" "${work}/vectors-vm.txt" ||
	fail "CLDC vectors on the bare VM differ (${work}/vectors-vm.txt)"

"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 60000 "${work}/vectors.jar" >"${work}/vectors-midlet-log.txt"
# The LCDUI stub logs the MIDlet's screen changes to System.out.
grep -v '^\[lcdui\] ' "${work}/vectors-midlet-log.txt" \
	>"${work}/vectors-midlet.txt" || true
cmp -s "${work}/vectors-expected.txt" "${work}/vectors-midlet.txt" ||
	fail "CLDC vectors as a MIDlet differ (${work}/vectors-midlet.txt)"

"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/hello.jar" >"${work}/hello.txt"
grep -qx 'PM-HELLO start' "${work}/hello.txt" &&
	grep -qx 'PM-HELLO done' "${work}/hello.txt" ||
	fail "hello MIDlet output is incomplete (${work}/hello.txt)"

# Query the actual MIDlet API before and after supplying a local descriptor.
build_jar jad "${here}/jad.mf"
cp "${work}/jad.jar" "${work}/jad-standalone.jar"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/jad-standalone.jar" >"${work}/jad-standalone.txt"
grep -qx 'PM-JAD custom=null' "${work}/jad-standalone.txt" &&
	grep -qx 'PM-JAD override=manifest' "${work}/jad-standalone.txt" ||
	fail "standalone JAR properties differ (${work}/jad-standalone.txt)"

jar_size=$(stat -c %s "${work}/jad.jar")
{
	printf '\357\273\277%s\r\n' 'MIDlet-Name: Descriptor fixture'
	printf '%s\r\n' 'MIDlet-Vendor: FPLinux' 'MIDlet-Version: 1.0' \
		'MIDlet-Jar-URL: jad.jar' "MIDlet-Jar-Size: ${jar_size}" '' \
		'Fixture-Custom: 1:2' 'Fixture-Override: descriptor'
	printf 'Fixture-UTF8: \320\226\r\n'
} >"${work}/jad.jad"
for selection in jad jar; do
	output="${work}/jad-from-${selection}.txt"
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
		--timeout-ms 30000 "${work}/jad.${selection}" >"${output}"
	grep -qx 'PM-JAD custom=1:2' "${output}" &&
		grep -qx 'PM-JAD override=descriptor' "${output}" &&
		grep -qx 'PM-JAD manifest=fallback' "${output}" &&
		grep -qx 'PM-JAD system=MIDP-2.0' "${output}" &&
		grep -qx 'PM-JAD utf8=true' "${output}" ||
		fail "local descriptor properties differ (${output})"
done

# The same file-backed store must survive a complete VM process exit.
build_jar rms "${here}/rms.mf"
rms_storage=$(mktemp -d "${work}/rms-storage.XXXXXX")
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--storage-dir "${rms_storage}" --timeout-ms 30000 \
	"${work}/rms.jar" >"${work}/rms-write.txt"
grep -qx 'PM-RMS write 1 2' "${work}/rms-write.txt" &&
	! grep -q '^PM-RMS error ' "${work}/rms-write.txt" ||
	fail "RMS first run differs (${work}/rms-write.txt)"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--storage-dir "${rms_storage}" --timeout-ms 30000 \
	"${work}/rms.jar" >"${work}/rms-read.txt"
grep -qx 'PM-RMS read 1 2 next 3' "${work}/rms-read.txt" &&
	! grep -q '^PM-RMS error ' "${work}/rms-read.txt" ||
	fail "RMS second run differs (${work}/rms-read.txt)"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--storage-dir /dev/null/blocked --timeout-ms 30000 \
	"${work}/rms.jar" fplinux.fixtures.rms.RmsErrorMIDlet >"${work}/rms-error.txt"
grep -qx 'PM-RMS storage-error' "${work}/rms-error.txt" ||
	fail "RMS storage error not reported (${work}/rms-error.txt)"

# Check a completed write while the store remains open, across process exit.
for signal in TERM KILL; do
	rms_storage=$(mktemp -d "${work}/rms-stop.XXXXXX")
	output="${work}/rms-stop-${signal}.txt"
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
		--storage-dir "${rms_storage}" \
		"${work}/rms.jar" fplinux.fixtures.rms.RmsStopMIDlet \
		>"${output}" 2>&1 &
	rms_pid=$!
	attempt=0
	until grep -qx 'PM-RMS-STOP saved' "${output}"; do
		if ! kill -0 "${rms_pid}" 2>/dev/null || [ "${attempt}" -ge 200 ]; then
			kill -s KILL "${rms_pid}" 2>/dev/null || true
			wait "${rms_pid}" || true
			fail "RMS stop fixture did not save (${output})"
		fi
		attempt=$((attempt + 1))
		sleep 0.1
	done
	kill -s "${signal}" "${rms_pid}" ||
		fail "RMS stop fixture exited before SIG${signal} (${output})"
	attempt=0
	while kill -0 "${rms_pid}" 2>/dev/null; do
		if [ "${attempt}" -ge 200 ]; then
			kill -s KILL "${rms_pid}" 2>/dev/null || true
			wait "${rms_pid}" || true
			fail "RMS stop fixture did not exit after SIG${signal} (${output})"
		fi
		attempt=$((attempt + 1))
		sleep 0.1
	done
	if wait "${rms_pid}"; then
		status=0
	else
		status=$?
	fi
	if [ "${signal}" = TERM ]; then
		[ "${status}" -eq 0 ] ||
			fail "RMS stop fixture failed to exit after SIGTERM (${output})"
		grep -qx 'PM-RMS-STOP destroyed' "${output}" ||
			fail "SIGTERM did not destroy the MIDlet (${output})"
	else
		[ "${status}" -eq 137 ] ||
			fail "RMS stop fixture did not exit from SIGKILL (${output})"
	fi
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
		--storage-dir "${rms_storage}" --timeout-ms 30000 \
		"${work}/rms.jar" fplinux.fixtures.rms.RmsStopMIDlet \
		>"${output}.read"
	grep -qx 'PM-RMS-STOP found level-7' "${output}.read" ||
		fail "RMS record was lost after SIG${signal} (${output}.read)"
done

# The file protocol walks from "/". Load the ARM libraries explicitly so
# QEMU does not redirect that open to the read-only library sysroot.
build_jar files "${here}/files.mf"
files_home=$(mktemp -d "${work}/files-home.XXXXXX")
files_card=$(mktemp -d "${work}/files-card.XXXXXX")
HOME="${files_home}" "${qemu_arm}" -L / "${sysroot}/lib/ld-musl-armhf.so.1" \
	--library-path "${sysroot}/lib:${sysroot}/usr/lib" "${headless}" \
	--timeout-ms 30000 \
	"${work}/files.jar" >"${work}/files.txt" 2>&1
if ! grep -qx 'PM-FILES c:/ create list read rewrite rename truncate delete' \
	"${work}/files.txt" || ! grep -qx 'PM-FILES e:/ absent' "${work}/files.txt"; then
	cat "${work}/files.txt" >&2
	fail "FileConnection behavior differs"
fi
HOME="${files_home}" "${qemu_arm}" -L / "${sysroot}/lib/ld-musl-armhf.so.1" \
	--library-path "${sysroot}/lib:${sysroot}/usr/lib" "${headless}" \
	--timeout-ms 30000 --card-dir "${files_card}" \
	"${work}/files.jar" >"${work}/files-card.txt" 2>&1
if ! grep -qx 'PM-FILES c:/ create list read rewrite rename truncate delete' \
	"${work}/files-card.txt" || ! grep -qx 'PM-FILES e:/ create list read rewrite rename truncate delete' \
	"${work}/files-card.txt"; then
	cat "${work}/files-card.txt" >&2
	fail "FileConnection mounted-card behavior differs"
fi

HOME="${files_home}" "${qemu_arm}" -L / "${sysroot}/lib/ld-musl-armhf.so.1" \
	--library-path "${sysroot}/lib:${sysroot}/usr/lib" "${headless}" \
	--timeout-ms 15000 --card-dir "${files_card}" \
	"${work}/files.jar" fplinux.fixtures.files.FileListenerMIDlet \
	>"${work}/files-listener.txt" 2>&1 &
listener_pid=$!
for expected in ready removed; do
	attempt=0
	until grep -qx "PM-FILE-LISTENER ${expected}" "${work}/files-listener.txt"; do
		if ! kill -0 "${listener_pid}" 2>/dev/null || [ "${attempt}" -ge 100 ]; then
			kill "${listener_pid}" 2>/dev/null || true
			wait "${listener_pid}" || true
			cat "${work}/files-listener.txt" >&2
			fail "File system listener did not report ${expected}"
		fi
		attempt=$((attempt + 1))
		sleep 0.05
	done
	case "${expected}" in
	ready) mv "${files_card}" "${files_card}.removed" ;;
	removed) mv "${files_card}.removed" "${files_card}" ;;
	esac
done
wait "${listener_pid}" &&
	grep -qx 'PM-FILE-LISTENER pass' "${work}/files-listener.txt" || {
	cat "${work}/files-listener.txt" >&2
	fail "File system listener did not report the restored root"
}
rmdir "${files_card}" "${files_home}/Files" "${files_home}"

# Canvas port headless: sizes of the modes, sizeChanged after a mode change,
# game actions, key names and codes, GameCanvas draw-call smoke, font metrics.
build_jar canvas "${here}/canvas.mf"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 60000 "${work}/canvas.jar" >"${work}/canvas-log.txt"
grep '^PM-CANVAS ' "${work}/canvas-log.txt" >"${work}/canvas.txt" || true
if ! cmp -s "${here}/canvas.expected" "${work}/canvas.txt"; then
	diff -u "${here}/canvas.expected" "${work}/canvas.txt" >&2 || true
	fail "canvas probe output differs"
fi

"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/canvas.jar" \
	fplinux.fixtures.canvas.ImageAlphaMIDlet >"${work}/image-alpha.txt"
grep -qx 'PM-IMAGE failures=0' "${work}/image-alpha.txt" || {
	cat "${work}/image-alpha.txt" >&2
	fail "image alpha probe output differs"
}

"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/canvas.jar" \
	fplinux.fixtures.canvas.M3gAnimationMIDlet >"${work}/m3g-animation.txt"
grep -qx 'PM-M3G-ANIMATION failures=0' "${work}/m3g-animation.txt" || {
	cat "${work}/m3g-animation.txt" >&2
	fail "M3G animation or loading differs"
}

# The arrow releases before its numeric alias, then a quick fire tap
# switches to a plain Canvas and back.
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 10000 --keys '1800:-1:260,1910:50:380,2400:53:40' \
	"${work}/canvas.jar" fplinux.fixtures.canvas.GameCanvasKeysMIDlet \
	>"${work}/canvas-keys.txt"
for check in alias released tap hidden reshown; do
	if ! grep -qx "PM-GAMEKEYS ${check}=true" "${work}/canvas-keys.txt"; then
		cat "${work}/canvas-keys.txt" >&2
		fail "GameCanvas key state differs for ${check}"
	fi
done

# Each selected virtual size is stable across fullscreen mode changes.
for size in 128x128 128x160 176x208 176x220 240x320 320x240; do
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
		--canvas-size "${size}" --timeout-ms 30000 "${work}/canvas.jar" \
		fplinux.fixtures.canvas.CanvasSizeMIDlet >"${work}/canvas-size-${size}.txt"
	grep -qx "PM-SIZE shown ${size}" "${work}/canvas-size-${size}.txt" &&
		grep -qx "PM-SIZE full ${size} changed ${size}" "${work}/canvas-size-${size}.txt" &&
		grep -qx "PM-SIZE normal ${size} changed ${size}" "${work}/canvas-size-${size}.txt" ||
		fail "Canvas size ${size} differs (${work}/canvas-size-${size}.txt)"
done

# Form look and feel headless: the MIDP model of every Form item and TextBox
# through the real LF classes (no native peers without a runtime).
build_jar lfform "${here}/lfform.mf"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 60000 "${work}/lfform.jar" >"${work}/lfform-log.txt"
grep '^PM-LFFORM ' "${work}/lfform-log.txt" >"${work}/lfform.txt" || true
if ! cmp -s "${here}/lfform.expected" "${work}/lfform.txt"; then
	diff "${here}/lfform.expected" "${work}/lfform.txt" | head -20 >&2 || true
	fail "Form LF check output differs (${work}/lfform.txt)"
fi

# List and Alert look and feel headless: a traced run, in which the trace
# backend of port/lf-screens models the runtime's screen stack and plays
# the scripted key presses below; "wait:" steps hold until Java has shown
# the named screen.
build_jar lfscreens "${here}/lfscreens.mf"
lfscreens_script="0:wait:Menu;0:dump;0:ok;0:wait:Pick;0:dump;0:focus:0;0:ok"
lfscreens_script="${lfscreens_script};0:left;0:wait:Picked;0:dump;0:cmd:Close"
lfscreens_script="${lfscreens_script};0:wait:Menu;0:dump;0:focus:1;0:ok;0:wait:Multi"
lfscreens_script="${lfscreens_script};0:focus:2;0:ok;0:dump;0:left;0:wait:Picked"
lfscreens_script="${lfscreens_script};0:cmd:Close;0:wait:Menu;0:focus:2;0:ok"
lfscreens_script="${lfscreens_script};0:wait:Gauge;0:dump;0:cmd:Close;0:wait:Menu"
lfscreens_script="${lfscreens_script};0:cmd:Info;0:wait:Info;0:dump;0:left"
lfscreens_script="${lfscreens_script};0:wait:Info 2;0:dump;0:cmd:OK;0:wait:Menu"
lfscreens_script="${lfscreens_script};0:cmd:Edit;0:rows:4;0:dump;0:cmd:Drop;0:rows:3"
lfscreens_script="${lfscreens_script};0:dump;0:cmd:Exit"
FPLINUX_PM_LF_TRACE=1 FPLINUX_PM_LF_SCRIPT="${lfscreens_script}" \
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 60000 "${work}/lfscreens.jar" >"${work}/lfscreens-log.txt"
awk -f "${here}/lfscreens-trace.awk" "${work}/lfscreens-log.txt" >"${work}/lfscreens.txt"
if ! cmp -s "${here}/lfscreens.expected" "${work}/lfscreens.txt"; then
	diff "${here}/lfscreens.expected" "${work}/lfscreens.txt" | head -20 >&2 || true
	fail "List and Alert LF check output differs (${work}/lfscreens.txt)"
fi

# The native playback path must fail honestly without a UI audio provider.
# The same JAR's default AudioMIDlet requires a UI and is run separately.
build_jar media "${here}/media.mf"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/media.jar" \
	fplinux.fixtures.media.HeadlessMediaMIDlet >"${work}/media-headless.txt"
grep -qx 'PM-MEDIA headless failure honest' "${work}/media-headless.txt" &&
	! grep -q '^PM-MEDIA FAIL ' "${work}/media-headless.txt" ||
	fail "headless media error state differs (${work}/media-headless.txt)"

# A game-owned DataSource is connected lazily, started before the first read
# and stopped/disconnected when the Player closes. The headless audio provider
# still rejects preparation, so only the source lifecycle is checked here.
build_jar mmapi "${here}/mmapi.mf"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/mmapi.jar" >"${work}/mmapi.txt"
grep -qx 'PM-MMAPI-DS constants' "${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS loose connect=0 start=1 stop=1 disconnect=1 bytes=1644' \
		"${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS strict connect=1 start=0 stop=0 disconnect=1' \
		"${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS empty exception=MediaException' \
		"${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS null=IllegalArgumentException' \
		"${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS cancel start=1 stop=1 disconnect=1' \
		"${work}/mmapi.txt" &&
	grep -qx 'PM-MMAPI-DS done' "${work}/mmapi.txt" &&
	! grep -q '^PM-MMAPI-DS FAIL ' "${work}/mmapi.txt" ||
	fail "MMAPI DataSource lifecycle differs (${work}/mmapi.txt)"

# MIDlets probing Bluetooth can catch the initialization failure and continue.
build_jar bluetooth "${here}/bluetooth.mf"
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/bluetooth.jar" >"${work}/bluetooth.txt"
grep -qx 'PM-BLUETOOTH local device unavailable' "${work}/bluetooth.txt" ||
	fail "Bluetooth availability check differs (${work}/bluetooth.txt)"

# JSR-82 callback ordering, cancellation and inquiry reuse run on the host
# JDK with a fake native bridge; the ARM KNI path is exercised separately.
echo "phoneME self-test: host Bluetooth logic"
bluetooth_logic="${work}/bluetooth-logic"
mkdir -p "${bluetooth_logic}/classes"
find "${here}/../java/javax/bluetooth" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/sdp" \
	"${here}/bluetooth-logic" \
	-name '*.java' | LC_ALL=C sort >"${bluetooth_logic}/sources.txt"
find "${here}/../java/org/fplinux/phoneme/bluetooth/SdpRecordEncoder.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/LinkSecurity.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/Bcc.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccAuthority.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccEndpoint.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccService.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccState.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothLink.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothConnections.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothSecurity.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothPeer.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothAddress.java" \
	"${here}/../java/com/sun/midp/io/j2me/btspp/BtsppServiceRecord.java" \
	-name '*.java' | LC_ALL=C sort >>"${bluetooth_logic}/sources.txt"
if ! "${jdk}/bin/javac" -encoding UTF-8 -d "${bluetooth_logic}/classes" \
	@"${bluetooth_logic}/sources.txt" >"${bluetooth_logic}/javac.txt" 2>&1; then
	cat "${bluetooth_logic}/javac.txt" >&2
	fail "Bluetooth callback logic does not compile"
fi
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	fplinux.fixtures.bluetooth.logic.BluetoothLogicTest \
	>"${bluetooth_logic}/out.txt" 2>&1; then
	cat "${bluetooth_logic}/out.txt" >&2
	fail "Bluetooth callback logic failed"
fi
grep -qx 'PM-BLUETOOTH-LOGIC callbacks once, cancellation, reuse' \
	"${bluetooth_logic}/out.txt" || {
	cat "${bluetooth_logic}/out.txt" >&2
	fail "Bluetooth callback logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	fplinux.fixtures.bluetooth.logic.SdpLogicTest \
	>"${bluetooth_logic}/sdp-out.txt" 2>&1; then
	cat "${bluetooth_logic}/sdp-out.txt" >&2
	fail "Bluetooth SDP logic failed"
fi
grep -qx 'PM-BLUETOOTH-SDP-LOGIC arguments, order, cancel, reuse' \
	"${bluetooth_logic}/sdp-out.txt" || {
	cat "${bluetooth_logic}/sdp-out.txt" >&2
	fail "Bluetooth SDP logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	org.fplinux.phoneme.bluetooth.sdp.remote.RemoteRecordLogicTest \
	>"${bluetooth_logic}/sdp-context-out.txt" 2>&1; then
	cat "${bluetooth_logic}/sdp-context-out.txt" >&2
	fail "Bluetooth SDP language context failed"
fi
grep -qx 'PM-BLUETOOTH-SDP-CONTEXT single-owner inherit' \
	"${bluetooth_logic}/sdp-context-out.txt" || {
	cat "${bluetooth_logic}/sdp-context-out.txt" >&2
	fail "Bluetooth SDP language context differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	fplinux.fixtures.bluetooth.logic.SdpTextLogicTest \
	>"${bluetooth_logic}/sdp-text-out.txt" 2>&1; then
	cat "${bluetooth_logic}/sdp-text-out.txt" >&2
	fail "Bluetooth SDP text logic failed"
fi
grep -qx 'PM-BLUETOOTH-SDP-TEXT compact search=yes populate=yes' \
	"${bluetooth_logic}/sdp-text-out.txt" || {
	cat "${bluetooth_logic}/sdp-text-out.txt" >&2
	fail "Bluetooth SDP text logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	com.sun.midp.io.j2me.btspp.TypedLocalSdpTest \
	>"${bluetooth_logic}/typed-sdp-out.txt" 2>&1; then
	cat "${bluetooth_logic}/typed-sdp-out.txt" >&2
	fail "typed local SDP logic failed"
fi
grep -q '^PM-BT-TYPED-SDP pass=' "${bluetooth_logic}/typed-sdp-out.txt" || {
	cat "${bluetooth_logic}/typed-sdp-out.txt" >&2
	fail "typed local SDP logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	com.sun.midp.io.j2me.btspp.TypedSdpDeltaTest \
	>"${bluetooth_logic}/typed-sdp-delta-out.txt" 2>&1; then
	cat "${bluetooth_logic}/typed-sdp-delta-out.txt" >&2
	fail "typed local SDP delta logic failed"
fi
grep -q '^PM-BT-TYPED-SDP-DELTA pass=' \
	"${bluetooth_logic}/typed-sdp-delta-out.txt" || {
	cat "${bluetooth_logic}/typed-sdp-delta-out.txt" >&2
	fail "typed local SDP delta logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceColdAddressTest \
	>"${bluetooth_logic}/cold-address-out.txt" 2>&1; then
	cat "${bluetooth_logic}/cold-address-out.txt" >&2
	fail "RemoteDevice cold local-address logic failed"
fi
grep -q '^PM-BT-MR3-COLD-ADDRESS pass=' \
	"${bluetooth_logic}/cold-address-out.txt" || {
	cat "${bluetooth_logic}/cold-address-out.txt" >&2
	fail "RemoteDevice cold local-address logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceAddressErrorTest \
	>"${bluetooth_logic}/address-error-out.txt" 2>&1; then
	cat "${bluetooth_logic}/address-error-out.txt" >&2
	fail "RemoteDevice address0 error propagation failed"
fi
grep -q '^PM-BT-MR3-ADDRESS-OOM pass=' \
	"${bluetooth_logic}/address-error-out.txt" || {
	cat "${bluetooth_logic}/address-error-out.txt" >&2
	fail "RemoteDevice address0 error propagation differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceAddressAbsentTest \
	>"${bluetooth_logic}/address-absent-out.txt" 2>&1; then
	cat "${bluetooth_logic}/address-absent-out.txt" >&2
	fail "RemoteDevice confirmed-absence logic failed"
fi
grep -q '^PM-BT-ADDRESS-ABSENT pass=' \
	"${bluetooth_logic}/address-absent-out.txt" || {
	cat "${bluetooth_logic}/address-absent-out.txt" >&2
	fail "RemoteDevice confirmed-absence logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceAddressRetryTest \
	>"${bluetooth_logic}/address-retry-out.txt" 2>&1; then
	cat "${bluetooth_logic}/address-retry-out.txt" >&2
	fail "RemoteDevice transient-address logic failed"
fi
grep -q '^PM-BT-ADDRESS-RETRY pass=' \
	"${bluetooth_logic}/address-retry-out.txt" || {
	cat "${bluetooth_logic}/address-retry-out.txt" >&2
	fail "RemoteDevice transient-address logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceLocalTest \
	>"${bluetooth_logic}/local-address-out.txt" 2>&1; then
	cat "${bluetooth_logic}/local-address-out.txt" >&2
	fail "RemoteDevice local-address rejection failed"
fi
grep -q '^PM-BT-MR3-LOCAL-ADDRESS pass=' \
	"${bluetooth_logic}/local-address-out.txt" || {
	cat "${bluetooth_logic}/local-address-out.txt" >&2
	fail "RemoteDevice local-address rejection differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.LocalDeviceUpdateTest \
	>"${bluetooth_logic}/update-close-out.txt" 2>&1; then
	cat "${bluetooth_logic}/update-close-out.txt" >&2
	fail "LocalDevice update-after-close logic failed"
fi
grep -q '^PM-BT-MR3-UPDATE-CLOSE pass=' \
	"${bluetooth_logic}/update-close-out.txt" || {
	cat "${bluetooth_logic}/update-close-out.txt" >&2
	fail "LocalDevice update-after-close logic differs"
}
if ! "${jdk}/bin/java" -cp "${bluetooth_logic}/classes" \
	javax.bluetooth.RemoteDeviceExactTest \
	>"${bluetooth_logic}/exact-link-out.txt" 2>&1; then
	cat "${bluetooth_logic}/exact-link-out.txt" >&2
	fail "RemoteDevice exact link-state logic failed"
fi
grep -q '^REMOTE-DEVICE-EXACT-TESTS pass=.* fail=0' \
	"${bluetooth_logic}/exact-link-out.txt" || {
	cat "${bluetooth_logic}/exact-link-out.txt" >&2
	fail "RemoteDevice exact link-state logic differs"
}

# The Java L2CAP listener does not choose a PSM. It publishes exactly the
# kernel-assigned value from the same adapter-bound native listener.  The
# product Protocol comes from the real MIDP classes.zip with its inlined
# product constants; the NativeL2cap replacement is a runtime-only fake.
echo "phoneME self-test: host L2CAP PSM logic"
l2cap_logic="${work}/l2cap-logic"
mkdir -p "${l2cap_logic}/support" "${l2cap_logic}/test-support" \
	"${l2cap_logic}/fake" "${l2cap_logic}/test"
find "${here}/../java/javax/bluetooth" \
	"${here}/../java/org/fplinux/phoneme/bluetooth" \
	-name '*.java' | LC_ALL=C sort >"${l2cap_logic}/support-sources.txt"
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-d "${l2cap_logic}/support" @"${l2cap_logic}/support-sources.txt" \
	>"${l2cap_logic}/support-javac.txt" 2>&1; then
	cat "${l2cap_logic}/support-javac.txt" >&2
	fail "L2CAP support classes do not compile"
fi
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-classpath "${l2cap_logic}/support" \
	-d "${l2cap_logic}/test-support" \
	"${here}/l2cap-logic/javax/bluetooth/LocalDevice.java" \
	"${here}/l2cap-logic/org/fplinux/phoneme/bluetooth/SdpRecords.java" \
	>"${l2cap_logic}/test-support-javac.txt" 2>&1; then
	cat "${l2cap_logic}/test-support-javac.txt" >&2
	fail "L2CAP test support classes do not compile"
fi
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-d "${l2cap_logic}/fake" \
	"${here}/l2cap-logic/com/sun/midp/io/j2me/btl2cap/NativeL2cap.java" \
	>"${l2cap_logic}/fake-javac.txt" 2>&1; then
	cat "${l2cap_logic}/fake-javac.txt" >&2
	fail "L2CAP native fake does not compile"
fi
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 \
	-bootclasspath "${l2cap_logic}/fake:${l2cap_logic}/test-support:${l2cap_logic}/support:${classes}" \
	-classpath "${l2cap_logic}/fake:${l2cap_logic}/test-support:${l2cap_logic}/support:${classes}" \
	-d "${l2cap_logic}/test" \
	"${here}/l2cap-logic/com/sun/midp/io/j2me/btl2cap/L2capPsmFollowTest.java" \
	"${here}/l2cap-logic/com/sun/midp/io/j2me/btl2cap/L2capRefusalTest.java" \
	>"${l2cap_logic}/test-javac.txt" 2>&1; then
	cat "${l2cap_logic}/test-javac.txt" >&2
	fail "L2CAP PSM follow test does not compile"
fi
if ! "${jdk}/bin/java" \
	-cp "${l2cap_logic}/test:${l2cap_logic}/fake:${l2cap_logic}/test-support:${l2cap_logic}/support:${classes}" \
	com.sun.midp.io.j2me.btl2cap.L2capPsmFollowTest \
	>"${l2cap_logic}/psm-follow.txt" 2>&1; then
	cat "${l2cap_logic}/psm-follow.txt" >&2
	fail "L2CAP PSM follow logic failed"
fi
grep -q '^L2CAP-PSM-FOLLOW-TESTS pass=27 fail=0' \
	"${l2cap_logic}/psm-follow.txt" || {
	cat "${l2cap_logic}/psm-follow.txt" >&2
	fail "L2CAP PSM follow logic differs"
}
if ! "${jdk}/bin/java" \
	-cp "${l2cap_logic}/test:${l2cap_logic}/fake:${l2cap_logic}/test-support:${l2cap_logic}/support:${classes}" \
	com.sun.midp.io.j2me.btl2cap.L2capRefusalTest \
	>"${l2cap_logic}/refusal.txt" 2>&1; then
	cat "${l2cap_logic}/refusal.txt" >&2
	fail "L2CAP refusal logic failed"
fi
grep -q '^L2CAP-REFUSAL-TESTS pass=16 fail=0' \
	"${l2cap_logic}/refusal.txt" || {
	cat "${l2cap_logic}/refusal.txt" >&2
	fail "L2CAP refusal logic differs"
}

# The fake native endpoint models channel ownership; the real Protocol owns
# logical connection and stream lifetime. This does not exercise the kernel.
echo "phoneME self-test: host RFCOMM accepted connection lifetime"
rfcomm_logic="${work}/rfcomm-logic"
mkdir -p "${rfcomm_logic}/classes"
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-d "${rfcomm_logic}/classes" \
	"${here}/../java/com/sun/midp/io/j2me/btspp/Protocol.java" \
	"${here}/../java/com/sun/midp/io/j2me/btspp/BtsppNotifier.java" \
	"${here}/../java/com/sun/midp/io/j2me/btspp/RfcommUrl.java" \
	"${here}/../java/javax/bluetooth/BluetoothConnectionException.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothAddress.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothPeer.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothLink.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothSecurity.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BluetoothConnections.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/Bcc.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccAuthority.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccEndpoint.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccService.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/BccState.java" \
	"${here}/../java/org/fplinux/phoneme/bluetooth/LinkSecurity.java" \
	"${here}/rfcomm-logic/com/sun/midp/io/j2me/btspp/NativeRfcomm.java" \
	"${here}/rfcomm-logic/com/sun/midp/io/j2me/btspp/HandoffNotifier.java" \
	"${here}/rfcomm-logic/com/sun/midp/io/j2me/btspp/AcceptedHoldTest.java" \
	>"${rfcomm_logic}/javac.txt" 2>&1; then
	cat "${rfcomm_logic}/javac.txt" >&2
	fail "RFCOMM lifetime test does not compile"
fi
if ! "${jdk}/bin/java" -cp "${rfcomm_logic}/classes:${classes}" \
	com.sun.midp.io.j2me.btspp.AcceptedHoldTest \
	>"${rfcomm_logic}/accepted-hold.txt" 2>&1; then
	cat "${rfcomm_logic}/accepted-hold.txt" >&2
	fail "RFCOMM accepted connection lifetime failed"
fi
grep -q '^PM-BT-ACCEPTED-HOLD pass=.* fail=0' \
	"${rfcomm_logic}/accepted-hold.txt" || {
	cat "${rfcomm_logic}/accepted-hold.txt" >&2
	fail "RFCOMM accepted connection lifetime differs"
}

# Model the native peer lookup while the real Protocol retains a stream.
mkdir -p "${rfcomm_logic}/retained"
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${rfcomm_logic}/classes:${classes}" \
	-d "${rfcomm_logic}/retained" \
	"${here}/obex-logic/javax/bluetooth/LocalAddressSeed.java" \
	"${here}/obex-logic/org/fplinux/phoneme/bluetooth/LinkSecurity.java" \
	"${here}/rfcomm-logic/com/sun/midp/io/j2me/btspp/RetainedStreamRegression.java" \
	>"${rfcomm_logic}/retained-javac.txt" 2>&1; then
	cat "${rfcomm_logic}/retained-javac.txt" >&2
	fail "RFCOMM retained-stream test does not compile"
fi
if ! "${jdk}/bin/java" \
	-cp "${rfcomm_logic}/retained:${rfcomm_logic}/classes:${classes}" \
	com.sun.midp.io.j2me.btspp.RetainedStreamRegression \
	>"${rfcomm_logic}/retained.txt" 2>&1; then
	cat "${rfcomm_logic}/retained.txt" >&2
	fail "RFCOMM retained-stream security differs"
fi
grep -qx 'RETAINED-STREAM-PENDING pass' "${rfcomm_logic}/retained.txt" ||
	fail "RFCOMM retained-stream result differs"

# OBEX authentication state belongs to one CONNECT/DISCONNECT cycle on a
# single transport. These host-JDK tests use the real session code and an
# in-memory transport; they do not exercise BlueZ, RFCOMM or the radio.
echo "phoneME self-test: host OBEX logic"
obex_logic="${work}/obex-logic"
mkdir -p "${obex_logic}/classes"
find "${here}/../java/javax/obex" \
	"${here}/../java/javax/bluetooth" \
	"${here}/../java/org/fplinux/phoneme/obex" \
	"${here}/../java/org/fplinux/phoneme/bluetooth" \
	"${here}/obex-logic" \
	-name '*.java' ! -name 'GoepServiceRecord.java' \
	! -path "${here}/../java/org/fplinux/phoneme/bluetooth/LinkSecurity.java" | LC_ALL=C sort \
	>"${obex_logic}/sources.txt"
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-d "${obex_logic}/classes" @"${obex_logic}/sources.txt" \
	>"${obex_logic}/javac.txt" 2>&1; then
	cat "${obex_logic}/javac.txt" >&2
	fail "OBEX logic does not compile"
fi
for test in AuthResetTest SetPathResponseSizeTest ClientReadOnlyTest \
	RepeatResetTest ReplayResetTest \
	ObexLinkRegistryTest TargetConnectionIdTest SendHeadersAuthFailureTest \
	HeaderLifetimeTest PutSendHeadersEofTest GetContinuationEofTest \
	GetAbortHandoffTest OperationHeadersTest \
	OperationStreamsTest ServerGetFlushTest \
	OperationStreamCloseInterruptTest; do
	if ! "${jdk}/bin/java" -cp "${obex_logic}/classes:${classes}" \
		"org.fplinux.phoneme.obex.${test}" \
		>"${obex_logic}/${test}.txt" 2>&1; then
		cat "${obex_logic}/${test}.txt" >&2
		fail "OBEX ${test} failed"
	fi
done
grep -q '^OBEX-AUTH-RESET pass=.* fail=0' \
	"${obex_logic}/AuthResetTest.txt" || {
	cat "${obex_logic}/AuthResetTest.txt" >&2
	fail "OBEX CONNECT/DISCONNECT auth reset differs"
}
grep -q '^OBEX-SETPATH-SIZE pass=.* fail=0' \
	"${obex_logic}/SetPathResponseSizeTest.txt" || {
	cat "${obex_logic}/SetPathResponseSizeTest.txt" >&2
	fail "OBEX SETPATH response size behavior differs"
}
grep -q '^OBEX-CLIENT-READONLY pass=.* fail=0' \
	"${obex_logic}/ClientReadOnlyTest.txt" || {
	cat "${obex_logic}/ClientReadOnlyTest.txt" >&2
	fail "OBEX client read-only reset differs"
}
grep -q '^OBEX-REPEAT-RESET pass=.* fail=0' \
	"${obex_logic}/RepeatResetTest.txt" || {
	cat "${obex_logic}/RepeatResetTest.txt" >&2
	fail "OBEX repeat permission reset differs"
}
grep -q '^OBEX-AUTH-REPLAY pass=.* fail=0' \
	"${obex_logic}/ReplayResetTest.txt" || {
	cat "${obex_logic}/ReplayResetTest.txt" >&2
	fail "OBEX replayed auth response reset differs"
}
grep -q '^OBEX-LINK-REGISTRY-TESTS pass=.* fail=0' \
	"${obex_logic}/ObexLinkRegistryTest.txt" || {
	cat "${obex_logic}/ObexLinkRegistryTest.txt" >&2
	fail "OBEX wrapper registration ownership differs"
}
for pair in 'OBEX-TARGET-CID:TargetConnectionIdTest' \
	'OBEX-SENDHEADERS-AUTH:SendHeadersAuthFailureTest' \
	'OBEX-HEADER-LIFETIME:HeaderLifetimeTest' \
	'OBEX-PUT-EOF-HANDOFF:PutSendHeadersEofTest' \
	'OBEX-GET-EOF-HANDOFF:GetContinuationEofTest' \
	'OBEX-GET-ABORT-HANDOFF:GetAbortHandoffTest' \
	'OBEX-OPERATION-HEADERS:OperationHeadersTest' \
	'OBEX-OPERATION-STREAMS:OperationStreamsTest' \
	'OBEX-GET-FLUSH:ServerGetFlushTest' \
	'OBEX-GET-CLOSE-INTERRUPT:OperationStreamCloseInterruptTest'; do
	marker=${pair%%:*}
	test=${pair#*:}
	grep -q "^${marker} pass=.* fail=0" "${obex_logic}/${test}.txt" || {
		cat "${obex_logic}/${test}.txt" >&2
		fail "OBEX ${test} result differs"
	}
done

# The real SPP, L2CAP and GOEP notifiers share the per-accept record and
# connectable contract. Only the device seams are replaced: the existing
# NativeRfcomm/NativeL2cap/SdpRecords/LocalDevice host fakes and the OBEX
# in-memory link fake. The product notifier, service-record and OBEX session
# classes are compiled from the product tree.
echo "phoneME self-test: host notifier repeat accept"
notifier_logic="${work}/notifier-logic"
mkdir -p "${notifier_logic}/classes" "${notifier_logic}/preverified"
{
	find "${here}/../java/javax/bluetooth" -name '*.java' \
		! -name 'LocalDevice.java'
	find "${here}/../java/javax/obex" -name '*.java'
	find "${here}/../java/org/fplinux/phoneme/bluetooth" -name '*.java' \
		! -name 'SdpRecords.java' ! -name 'LinkSecurity.java'
	find "${here}/../java/org/fplinux/phoneme/obex" -name '*.java'
	find "${here}/../java/com/sun/midp/io/j2me/btgoep" -name '*.java'
	find "${here}/../java/com/sun/midp/io/j2me/btspp" -name '*.java' \
		! -name 'NativeRfcomm.java'
	find "${here}/../java/com/sun/midp/io/j2me/btl2cap" -name '*.java' \
		! -name 'NativeL2cap.java'
	echo "${here}/l2cap-logic/javax/bluetooth/LocalDevice.java"
	echo "${here}/l2cap-logic/org/fplinux/phoneme/bluetooth/SdpRecords.java"
	echo "${here}/obex-logic/org/fplinux/phoneme/bluetooth/LinkSecurity.java"
	echo "${here}/rfcomm-logic/com/sun/midp/io/j2me/btspp/NativeRfcomm.java"
	echo "${here}/l2cap-logic/com/sun/midp/io/j2me/btl2cap/NativeL2cap.java"
	echo "${here}/notifier-logic/com/sun/midp/io/j2me/btspp/NotifierReacceptTest.java"
	echo "${here}/notifier-logic/com/sun/midp/io/j2me/btl2cap/NotifierReacceptTest.java"
} | LC_ALL=C sort >"${notifier_logic}/sources.txt"
if ! "${jdk}/bin/javac" -source 1.3 -target 1.3 -g:none -nowarn \
	-encoding UTF-8 -bootclasspath "${classes}" \
	-d "${notifier_logic}/classes" @"${notifier_logic}/sources.txt" \
	>"${notifier_logic}/javac.txt" 2>&1; then
	cat "${notifier_logic}/javac.txt" >&2
	fail "notifier repeat accept classes do not compile"
fi
if ! "${preverify}" -classpath "${classes}" \
	-d "${notifier_logic}/preverified" "${notifier_logic}/classes" \
	>"${notifier_logic}/preverify.txt" 2>&1; then
	cat "${notifier_logic}/preverify.txt" >&2
	fail "notifier repeat accept classes do not preverify"
fi
if ! "${jdk}/bin/java" \
	-cp "${notifier_logic}/preverified:${classes}" \
	com.sun.midp.io.j2me.btspp.NotifierReacceptTest \
	>"${notifier_logic}/btspp.txt" 2>&1; then
	cat "${notifier_logic}/btspp.txt" >&2
	fail "SPP/GOEP repeated accept failed"
fi
grep -q '^PM-BT-NOTIFIER-REACCEPT pass=.* fail=0' \
	"${notifier_logic}/btspp.txt" || {
	cat "${notifier_logic}/btspp.txt" >&2
	fail "SPP/GOEP repeated accept differs"
}
if ! "${jdk}/bin/java" \
	-cp "${notifier_logic}/preverified:${classes}" \
	com.sun.midp.io.j2me.btl2cap.NotifierReacceptTest \
	>"${notifier_logic}/l2cap.txt" 2>&1; then
	cat "${notifier_logic}/l2cap.txt" >&2
	fail "L2CAP repeated accept failed"
fi
grep -q '^PM-BT-L2CAP-REACCEPT pass=.* fail=0' \
	"${notifier_logic}/l2cap.txt" || {
	cat "${notifier_logic}/l2cap.txt" >&2
	fail "L2CAP repeated accept differs"
}

# The discovery bridge against a real private D-Bus with the test-owned
# org.bluez peer. This exercises the ARM KNI code, the shared adapter and
# the Java event thread without a controller.
echo "phoneME self-test: Bluetooth D-Bus cases"
bluetooth_root=$(cd "${here}/../.." && pwd)
bluetooth_fake="${work}/bluez-fake"
host_pkg_config=$(command -v pkg-config) ||
	fail "pkg-config is required for the Bluetooth D-Bus self-test"
host_dbus_cflags=$(env -u PKG_CONFIG_SYSROOT_DIR -u PKG_CONFIG_LIBDIR \
	-u PKG_CONFIG_PATH "${host_pkg_config}" --cflags dbus-1) ||
	fail "host dbus-1 C flags are unavailable"
host_dbus_libs=$(env -u PKG_CONFIG_SYSROOT_DIR -u PKG_CONFIG_LIBDIR \
	-u PKG_CONFIG_PATH "${host_pkg_config}" --libs dbus-1) ||
	fail "host dbus-1 libraries are unavailable"
/usr/bin/gcc -std=c11 -Wall -Wextra -Werror -I"${bluetooth_root}" \
	${host_dbus_cflags} -o "${bluetooth_fake}" \
	"${here}/bluez-fake-main.c" "${bluetooth_root}/bluez-fake.c" \
	${host_dbus_libs} ||
	fail "could not build the Bluetooth D-Bus self-test peer"
dbus_daemon=$(command -v dbus-daemon) ||
	fail "dbus-daemon is required for the Bluetooth D-Bus self-test"

run_bluetooth_case() {
	case_name=$1
	midlet=$2
	shift 2
	case_dir="${work}/bluetooth-${case_name}"
	mkdir -p "${case_dir}"
	# A Unix socket path is limited; the long package work path is too long.
	bus_dir=$(mktemp -d /tmp/fplinux-bus.XXXXXX) ||
		fail "could not create a private D-Bus directory"
	cat >"${bus_dir}/bus.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:dir=${bus_dir}</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow user="*"/>
    <allow own="*"/>
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow receive_sender="*"/>
  </policy>
</busconfig>
EOF
	"${dbus_daemon}" --config-file="${bus_dir}/bus.conf" --nofork \
		--print-address=1 >"${bus_dir}/address" 2>"${bus_dir}/bus.err" &
	bus_pid=$!
	attempt=0
	while [ ! -s "${bus_dir}/address" ] && [ "${attempt}" -lt 50 ]; do
		sleep 0.1
		attempt=$((attempt + 1))
	done
	address=$(head -n 1 "${bus_dir}/address")
	if [ -z "${address}" ]; then
		cat "${bus_dir}/bus.err" >&2
		kill "${bus_pid}" 2>/dev/null || true
		rm -rf "${bus_dir:?}"
		fail "private D-Bus did not start for ${case_name}"
	fi
	DBUS_SYSTEM_BUS_ADDRESS="${address}" "${bluetooth_fake}" "${case_name}" \
		"${case_dir}/ready" >"${case_dir}/fake.txt" 2>&1 &
	fake_pid=$!
	attempt=0
	while [ ! -s "${case_dir}/ready" ] && [ "${attempt}" -lt 50 ]; do
		sleep 0.1
		attempt=$((attempt + 1))
	done
	sleep 0.1
	DBUS_SYSTEM_BUS_ADDRESS="${address}" "${qemu_arm}" -L "${sysroot}" \
		"${headless}" --timeout-ms 20000 "${work}/bluetooth.jar" \
		"${midlet}" >"${case_dir}/out.txt" 2>&1 &
	client_pid=$!
	(
		sleep 30
		kill -9 "${client_pid}" 2>/dev/null
	) &
	watchdog_pid=$!
	status=0
	wait "${client_pid}" || status=$?
	kill "${watchdog_pid}" 2>/dev/null || true
	wait "${watchdog_pid}" 2>/dev/null || true
	kill -9 "${fake_pid}" "${bus_pid}" 2>/dev/null || true
	wait "${fake_pid}" 2>/dev/null || true
	wait "${bus_pid}" 2>/dev/null || true
	rm -rf "${bus_dir:?}"
	if [ "${status}" -ne 0 ]; then
		cat "${case_dir}/out.txt" >&2
		cat "${case_dir}/fake.txt" >&2
		fail "Bluetooth ${case_name} MIDlet failed"
	fi
	for expected in "$@"; do
		if ! grep -qx "${expected}" "${case_dir}/out.txt"; then
			cat "${case_dir}/out.txt" >&2
			cat "${case_dir}/fake.txt" >&2
			fail "Bluetooth ${case_name} output lacks: ${expected}"
		fi
	done
}

run_bluetooth_case discovery \
	fplinux.fixtures.bluetooth.BluetoothDiscoveryMIDlet \
	'PM-BLUETOOTH discovery AABBCCDDEEFF' \
	'PM-BLUETOOTH cached AABBCCDDEEFF' \
	'PM-BLUETOOTH completed 0'
run_bluetooth_case cancel fplinux.fixtures.bluetooth.BluetoothCancelMIDlet \
	'PM-BLUETOOTH cancelled once'
run_bluetooth_case repeat fplinux.fixtures.bluetooth.BluetoothRepeatMIDlet \
	'PM-BLUETOOTH repeat 0' 'PM-BLUETOOTH repeat 1'
run_bluetooth_case off fplinux.fixtures.bluetooth.BluetoothPowerOffMIDlet \
	'PM-BLUETOOTH powered off'
run_bluetooth_case cold fplinux.fixtures.bluetooth.BluetoothColdPowerMIDlet \
	'PM-BLUETOOTH cold on'
run_bluetooth_case cold-off fplinux.fixtures.bluetooth.BluetoothColdOffMIDlet \
	'PM-BLUETOOTH cold off'
run_bluetooth_case cold-name fplinux.fixtures.bluetooth.BluetoothColdNameMIDlet \
	'PM-BLUETOOTH cold name=Nearby phone preempted=yes'
run_bluetooth_case cold-race fplinux.fixtures.bluetooth.BluetoothWaitRaceMIDlet \
	'PM-BT-WAIT-RACE pass'
run_bluetooth_case cold-rfcomm-off \
	fplinux.fixtures.bluetooth.BluetoothColdRfcommMIDlet \
	'PM-BLUETOOTH cold rfcomm=FAILED_NOINFO delayed=yes preempted=yes'
run_bluetooth_case cold-address \
	fplinux.fixtures.bluetooth.BluetoothColdLocalAddressMIDlet \
	'PM-BLUETOOTH cold local address rejected preempted=yes radio=off'
run_bluetooth_case burst64 fplinux.fixtures.bluetooth.BluetoothBurst64MIDlet \
	'PM-BLUETOOTH burst64 devices=64 completed=0'
run_bluetooth_case burst64hold \
	fplinux.fixtures.bluetooth.BluetoothBurst64HoldMIDlet \
	'PM-BLUETOOTH burst64hold devices=65 unique=65 prefix=yes completed=0'
run_bluetooth_case backlog fplinux.fixtures.bluetooth.BluetoothBacklogMIDlet \
	'PM-BLUETOOTH backlog preserved=yes error=7 devices=65 prefix=yes'
run_bluetooth_case drain65 fplinux.fixtures.bluetooth.BluetoothDrain65MIDlet \
	'PM-BLUETOOTH drain65 devices=65 unique=65 completed=0'
run_bluetooth_case slowcancel \
	fplinux.fixtures.bluetooth.BluetoothSlowCancelMIDlet \
	'PM-BLUETOOTH slowcancel cancelled=no devices=3 completed=0'
run_bluetooth_case denied \
	fplinux.fixtures.bluetooth.BluetoothStartDeniedMIDlet \
	'PM-BLUETOOTH denied clean'

# Resources of the application JAR by name, interpreted and compiled: the
# directory entries of a JAR open as empty streams, other names must match
# exactly. The same classes run from a JAR with explicit directory entries
# and from one with files only.
build_jar jardir "${here}/jardir.mf"
mkdir -p "${work}/jardir-resources/empty"
cp -R "${here}/jardir-resources/dir" "${work}/jardir-resources/"
"${jdk}/bin/jar" uf "${work}/jardir.jar" -C "${work}/jardir-resources" dir \
	-C "${work}/jardir-resources" empty
"${jdk}/bin/jar" cfm "${work}/jardir-flat.jar" "${here}/jardir.mf" \
	-C "${work}/jardir/preverified" fplinux/fixtures/jardir/JarDirMIDlet.class \
	-C "${work}/jardir-resources" dir/b.txt -C "${work}/jardir-resources" dir/sub/a.txt
for jar in jardir jardir-flat; do
	for jit in '' 1; do
		log="${work}/${jar}-log-${jit:-0}.txt"
		if ! FPLINUX_PHONEME_JIT=${jit} "${qemu_arm}" -L "${sysroot}" "${headless}" \
			--timeout-ms 30000 "${work}/${jar}.jar" \
			>"${log}" 2>&1; then
			cat "${log}" >&2
			fail "${jar} resource fixture failed (JIT=${jit:-off})"
		fi
		grep '^PM-JARDIR ' "${log}" >"${work}/${jar}-${jit:-0}.txt" || true
		if ! cmp -s "${here}/${jar}.expected" "${work}/${jar}-${jit:-0}.txt"; then
			diff -u "${here}/${jar}.expected" "${work}/${jar}-${jit:-0}.txt" >&2 || true
			fail "${jar} resource lookups differ (JIT=${jit:-off})"
		fi
	done
done

for api in wireless jsr; do
	echo "phoneME self-test: ${api} compatibility"
	build_jar "${api}" "${here}/${api}.mf"
	if ! "${qemu_arm}" -L "${sysroot}" "${headless}" \
		--timeout-ms 60000 "${work}/${api}.jar" >"${work}/${api}-log.txt" 2>&1; then
		cat "${work}/${api}-log.txt" >&2
		fail "${api} compatibility fixture failed"
	fi
	grep '^PM-' "${work}/${api}-log.txt" >"${work}/${api}.txt" || true
	if ! cmp -s "${here}/${api}.expected" "${work}/${api}.txt"; then
		cat "${work}/${api}-log.txt" >&2
		fail "${api} API compatibility check differs"
	fi
done

build_jar vendor "${here}/vendor.mf"
mkdir -p "${work}/vendor-resources"
for asset in pixel.png tone.mid; do
	base64 -d "${here}/vendor-resources/${asset}.base64" >"${work}/vendor-resources/${asset}"
done
"${jdk}/bin/jar" uf "${work}/vendor.jar" -C "${work}/vendor-resources" .
"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/vendor.jar" >"${work}/vendor-log.txt" 2>&1
if ! grep -qx 'PM-VENDOR checks=ok' "${work}/vendor-log.txt"; then
	cat "${work}/vendor-log.txt" >&2
	fail "vendor API compatibility check differs"
fi

# Model a host wake before the existing Java deadline, with no event that
# would make another Java thread runnable.
build_jar scheduler "${here}/scheduler.mf"
FPLINUX_PHONEME_JIT=1 FPLINUX_PM_VM_TEST_EARLY=1 \
	"${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/scheduler.jar" >"${work}/scheduler-log.txt" 2>&1
grep -E '^(PM-VM forced-early |PM-SLEEP )' "${work}/scheduler-log.txt"
awk '
/^PM-VM forced-early / {
	split($4, minimum, "=")
	split($5, maximum, "=")
	split($6, result, "=")
	# Both VM clock reads can occur anywhere within their respective calls.
	if (minimum[2] < 35)
		next
	early++
	if (result[2] < minimum[2] - 2 || result[2] > maximum[2] + 2)
		wrong++
}
/^PM-SLEEP frame=/ { frames++ }
END {
	printf "PM-VM deadline check early=%d wrong=%d frames=%d\n",
		early, wrong, frames
	exit !(early >= 8 && wrong == 0 && frames == 12)
}
' "${work}/scheduler-log.txt" ||
	fail "early VM slice changed the pending Java deadline"

# System.gc(): a weak reference to an unreachable object is cleared whether
# the object is young or old, freeMemory() reflects a collection once the
# heap is nearly full, and a call that cannot free anything a program can
# observe is skipped.
build_jar gc "${here}/gc.mf"
for heap in 4096 8192; do
	for mode in '' 1; do
		output="${work}/gc-${heap}-${mode:-0}.txt"
		if ! FPLINUX_PHONEME_JIT=${mode} "${qemu_arm}" -L "${sysroot}" "${headless}" \
			--heap-kib "${heap}" --timeout-ms 30000 \
			"${work}/gc.jar" >"${output}" 2>&1; then
			cat "${output}" >&2
			fail "System.gc() fixture failed with heap ${heap} KiB and JIT=${mode:-0}"
		fi
		for expected in 'PM-GC weak-young=8/8' 'PM-GC weak-old=8/8' \
			'PM-GC free-after-low-memory=true' 'PM-GC idle-call-skipped=true'; do
			grep -Fqx "${expected}" "${output}" || {
				cat "${output}" >&2
				fail "System.gc() fixture: no '${expected}' with heap ${heap} KiB and JIT=${mode:-0}"
			}
		done
	done
done

# A clock wait keeps its deadline and allows a runnable peer to progress.
build_jar clock "${here}/clock.mf"
FPLINUX_PHONEME_JIT=1 "${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/clock.jar" \
	>"${work}/clock-log.txt" 2>&1
grep -E '^PM-CLOCK ' "${work}/clock-log.txt"
grep -qx 'PM-CLOCK backwards=0' "${work}/clock-log.txt" &&
	grep -qx 'PM-CLOCK counter-progress=true' "${work}/clock-log.txt" &&
	awk '
	/^PM-CLOCK late / {
		for (i = 3; i <= NF; i++) {
			split($i, field, "=")
			late[field[1]] = field[2]
		}
		seen++
	}
	/^PM-CLOCK sleeper-late=/ { split($2, field, "="); sleeper = field[2]; sleeping++ }
	END {
		# Deadlines within 5 ms; with a second thread that has work to do
		# the time slices of the threads show up, as with the previous VM.
		exit !(seen == 1 && late["busy"] <= 5 && late["yield"] <= 5 &&
			late["with-sleeper"] <= 5 && late["with-counter"] <= 25 &&
			sleeping == 1 && sleeper <= 25)
	}
' "${work}/clock-log.txt" || {
	cat "${work}/clock-log.txt" >&2
	fail "clock wait loops missed a deadline, went backwards or starved a thread"
}
FPLINUX_PHONEME_JIT=1 "${qemu_arm}" -L "${sysroot}" "${headless}" \
	--timeout-ms 30000 "${work}/clock.jar" \
	fplinux.fixtures.clock.ClockSpinMIDlet >"${work}/clock-spin.txt" 2>&1
grep -Eq '^PM-CLOCK spin late-max=[0-5] backwards=0$' "${work}/clock-spin.txt" || {
	cat "${work}/clock-spin.txt" >&2
	fail "the single-threaded clock wait loop missed a deadline or went backwards"
}

echo "phoneME self-test: PASS (vectors, hello, local JAD, RMS, files, canvas, Form, List/Alert LF, headless media, Bluetooth availability, callback logic, discovery, cancellation, repeated inquiry, cold name/RFCOMM-off, wait-race, 64 burst, held 64 burst before COMPLETED, backlog error, drained 65 dedupe, slow-callback cancel, powered-off state, JAR directory entries, Java deadlines, System.gc() and clock waits)"
