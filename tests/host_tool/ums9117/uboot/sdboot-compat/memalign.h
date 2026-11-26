/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_SDBOOT_MEMALIGN_H
#define FPLINUX_TEST_SDBOOT_MEMALIGN_H

#define ALLOC_CACHE_ALIGN_BUFFER(type, name, size) _Alignas(32) type name[size]

#endif
