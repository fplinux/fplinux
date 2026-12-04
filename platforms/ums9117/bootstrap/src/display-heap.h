/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_UMS9117_BOOTSTRAP_DISPLAY_HEAP_H
#define FPLINUX_UMS9117_BOOTSTRAP_DISPLAY_HEAP_H

#include <stddef.h>
#include <stdint.h>

/*
 * The allocator places its final chunk immediately before the heap end.
 * Keep the complete framebuffer outside the heap, including that chunk.
 */
static inline int ums9117_bootstrap_display_heap_size(
	uint32_t ram_base, uint32_t ram_bytes, uint32_t heap_start,
	uint32_t framebuffer, uint32_t framebuffer_bytes, size_t *heap_bytes)
{
	uint64_t ram_end = (uint64_t)ram_base + ram_bytes;
	uint64_t framebuffer_end = (uint64_t)framebuffer + framebuffer_bytes;
	uint32_t available;

	if (!heap_bytes || !framebuffer_bytes || heap_start < ram_base ||
	    heap_start >= framebuffer || framebuffer_end > ram_end ||
	    framebuffer_end > UINT32_MAX)
		return 0;
	available = framebuffer - heap_start;
	/* Dummy, free and final chunk headers plus the free-list node. */
	if ((heap_start & 3U) || (available & 3U) || available < 32U)
		return 0;
	*heap_bytes = available;
	return 1;
}

#endif
