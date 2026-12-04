// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "display-heap.h"

int main(void)
{
	size_t bytes = 0;

	/* The last allocator chunk ends at, not inside, the 48 MiB framebuffer. */
	assert(ums9117_bootstrap_display_heap_size(0x80000000U, 0x03000000U,
						   0x81000000U, 0x82f00000U,
						   0x00100000U, &bytes));
	assert(bytes == 0x01f00000U);
	assert(0x81000000U + bytes == 0x82f00000U);

	/* Additional detected RAM does not put the framebuffer back in the heap. */
	assert(ums9117_bootstrap_display_heap_size(0x80000000U, 0x04000000U,
						   0x81000000U, 0x82f00000U,
						   0x00100000U, &bytes));
	assert(bytes == 0x01f00000U);

	/* A missing framebuffer or too little heap must fail before malloc init. */
	assert(!ums9117_bootstrap_display_heap_size(0x80000000U, 0x02000000U,
						    0x81000000U, 0x82f00000U,
						    0x00100000U, &bytes));
	assert(!ums9117_bootstrap_display_heap_size(0x80000000U, 0x03000000U,
						    0x82f00000U, 0x82f00000U,
						    0x00100000U, &bytes));
	assert(!ums9117_bootstrap_display_heap_size(0x80000000U, 0x03000000U,
						    0x82efffe4U, 0x82f00000U,
						    0x00100000U, &bytes));
	assert(ums9117_bootstrap_display_heap_size(0x80000000U, 0x03000000U,
						   0x82efffe0U, 0x82f00000U,
						   0x00100000U, &bytes));
	assert(bytes == 32U);
	return 0;
}
