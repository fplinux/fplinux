/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Private OBEX authentication primitive core.
 *
 * This file contains no KNI or Java dependency and can be built and tested on
 * the host with mbedTLS.
 */
#ifndef OBEX_AUTH_CORE_H
#define OBEX_AUTH_CORE_H

#include <stddef.h>
#include <stdint.h>

#define OBEX_AUTH_NONCE_LENGTH 16

/* Returns 0 on success, -1 with errno set on failure. */
int obex_auth_random(unsigned char *out, size_t length);

/* Returns 0 on success, -1 when MD5 is unavailable. */
int obex_auth_md5(const unsigned char *data, size_t length,
		  unsigned char out[OBEX_AUTH_NONCE_LENGTH]);

/*
 * IrOBEX nonce: MD5(8-byte big-endian milliseconds || 1-byte sequence ||
 * ':' || 16-byte private key). Returns 0 on success, -1 on failure.
 */
int obex_auth_nonce(uint64_t timestamp_millis, uint64_t sequence,
		    const unsigned char private_key[16],
		    unsigned char out[OBEX_AUTH_NONCE_LENGTH]);

/*
 * Request digest: MD5(nonce || ':' || password). The password bytes are used
 * unchanged. Returns 0 on success, -1 on failure (including a missing MD5
 * implementation or allocation failure).
 */
int obex_auth_digest(const unsigned char nonce[16],
		     const unsigned char *password, size_t password_length,
		     unsigned char out[OBEX_AUTH_NONCE_LENGTH]);

#endif
