// SPDX-License-Identifier: GPL-2.0-only
/* Private OBEX authentication primitive core. */
#include "obex_auth_core.h"

#include <errno.h>
#include <mbedtls/md.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

int obex_auth_random(unsigned char *out, size_t length)
{
	size_t done = 0;

	if (!out && length) {
		errno = EINVAL;
		return -1;
	}
	while (done < length) {
		ssize_t count = getrandom(out + done, length - done, 0);

		if (count < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (count == 0) {
			errno = EIO;
			return -1;
		}
		done += (size_t)count;
	}
	return 0;
}

int obex_auth_md5(const unsigned char *data, size_t length,
		  unsigned char out[OBEX_AUTH_NONCE_LENGTH])
{
	const mbedtls_md_info_t *info =
		mbedtls_md_info_from_type(MBEDTLS_MD_MD5);

	if (!info)
		return -1;
	if (!data && length) {
		errno = EINVAL;
		return -1;
	}
	if (mbedtls_md(info, data, length, out) != 0)
		return -1;
	return 0;
}

int obex_auth_nonce(uint64_t timestamp_millis, uint64_t sequence,
		    const unsigned char private_key[16],
		    unsigned char out[OBEX_AUTH_NONCE_LENGTH])
{
	unsigned char message[33];
	size_t i;

	if (!private_key) {
		errno = EINVAL;
		return -1;
	}
	for (i = 0; i < 8; i++)
		message[i] = (unsigned char)(timestamp_millis >> (56 - i * 8));
	for (i = 0; i < 8; i++)
		message[8 + i] = (unsigned char)(sequence >> (56 - i * 8));
	message[16] = (unsigned char)':';
	memcpy(message + 17, private_key, 16);
	return obex_auth_md5(message, sizeof(message), out);
}

int obex_auth_digest(const unsigned char nonce[16],
		     const unsigned char *password, size_t password_length,
		     unsigned char out[OBEX_AUTH_NONCE_LENGTH])
{
	unsigned char *message;
	size_t length;
	int result;

	if (!nonce || (!password && password_length)) {
		errno = EINVAL;
		return -1;
	}
	length = OBEX_AUTH_NONCE_LENGTH + 1 + password_length;
	message = malloc(length);
	if (!message) {
		errno = ENOMEM;
		return -1;
	}
	memcpy(message, nonce, OBEX_AUTH_NONCE_LENGTH);
	message[OBEX_AUTH_NONCE_LENGTH] = (unsigned char)':';
	if (password_length)
		memcpy(message + OBEX_AUTH_NONCE_LENGTH + 1, password,
		       password_length);
	result = obex_auth_md5(message, length, out);
	memset(message, 0, length);
	free(message);
	return result;
}
