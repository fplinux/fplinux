# SPDX-License-Identifier: GPL-2.0-only
# shellcheck shell=sh

build_tinycbor_static() (
	source_dir=$1 build_dir=$2 stage_dir=$3
	: "${CC:?missing target CC}" "${CXX:?missing target CXX}" \
		"${CHOST:?missing target CHOST}" "${CBUILDROOT:?missing target sysroot}"
	target_cc="$(command -v "$CC")" || return 1
	target_cxx="$(command -v "$CXX")" || return 1
	target_ar="$(command -v "$CHOST-ar")" || return 1

	cmake -S "$source_dir" -B "$build_dir" -G Ninja \
		-DCMAKE_BUILD_TYPE=MinSizeRel \
		-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=armv7 \
		-DCMAKE_C_COMPILER="$target_cc" -DCMAKE_C_COMPILER_TARGET="$CHOST" \
		-DCMAKE_CXX_COMPILER="$target_cxx" -DCMAKE_CXX_COMPILER_TARGET="$CHOST" \
		-DCMAKE_C_FLAGS="${CPPFLAGS-} ${CFLAGS-}" -DCMAKE_AR="$target_ar" \
		-DCMAKE_SYSROOT="$CBUILDROOT" -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
		-DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
		-DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
		-DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
		-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY \
		-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib \
		-DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
		-DWITH_FLOATING_POINT=OFF
	cmake --build "$build_dir" --target tinycbor --parallel "${JOBS:-1}"
	DESTDIR="$stage_dir" cmake --install "$build_dir"
)
