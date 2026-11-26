/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_SDBOOT_SHA256_H
#define FPLINUX_TEST_SDBOOT_SHA256_H

#define SHA256_SUM_LEN 32
#define CHUNKSZ_SHA256 (64 * 1024)

void sha256_csum_wd(const unsigned char *input, unsigned int bytes,
		    unsigned char *digest, unsigned int chunk_bytes);

#endif
