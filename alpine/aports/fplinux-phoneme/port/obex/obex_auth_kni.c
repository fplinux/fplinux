// SPDX-License-Identifier: GPL-2.0-only
/* fplinux-check: package-embedded */
/*
 * phoneME KNI wrapper for org.fplinux.phoneme.obex.ObexAuthNative.
 *
 * This file and obex_auth_core.c are built into the phoneME image. The KNI
 * symbols are resolved from the VM image, the existing fplinux-mbedtls-static
 * archives provide MD5, and no Java-side library loading is used.
 */
#include <errno.h>
#include <kni.h>
#include <stdlib.h>
#include <string.h>

#include "obex_auth_core.h"

static void throw_io(const char *message)
{
	KNI_ThrowNew("java/io/IOException", message);
}

static void throw_runtime(const char *class_name, const char *message)
{
	KNI_ThrowNew(class_name, message);
}

KNIEXPORT KNI_RETURNTYPE_VOID
KNIDECL(org_fplinux_phoneme_obex_ObexAuthNative_nativeFillRandom)
{
	KNI_StartHandles(1);
	KNI_DeclareHandle(target);
	KNI_GetParameterAsObject(1, target);
	if (KNI_IsNullHandle(target)) {
		throw_runtime("java/lang/NullPointerException", "target");
	} else {
		jsize length = KNI_GetArrayLength(target);
		unsigned char *bytes = NULL;

		if (length > 0)
			bytes = malloc((size_t)length);
		if (length > 0 && !bytes) {
			throw_runtime("java/lang/OutOfMemoryError", NULL);
		} else if (length > 0 &&
			   obex_auth_random(bytes, (size_t)length) != 0) {
			throw_io(strerror(errno));
		} else if (length > 0) {
			KNI_SetRawArrayRegion(target, 0, length,
					      (const jbyte *)bytes);
		}
		if (bytes) {
			memset(bytes, 0, (size_t)length);
			free(bytes);
		}
	}
	KNI_EndHandles();
	KNI_ReturnVoid();
}

KNIEXPORT KNI_RETURNTYPE_VOID
KNIDECL(org_fplinux_phoneme_obex_ObexAuthNative_nativeDigest)
{
	KNI_StartHandles(2);
	KNI_DeclareHandle(data);
	KNI_DeclareHandle(target);
	KNI_GetParameterAsObject(1, data);
	KNI_GetParameterAsObject(2, target);
	if (KNI_IsNullHandle(data) || KNI_IsNullHandle(target)) {
		throw_runtime("java/lang/NullPointerException", "argument");
	} else if (KNI_GetArrayLength(target) != OBEX_AUTH_NONCE_LENGTH) {
		throw_runtime("java/lang/IllegalArgumentException",
			      "digest target must contain 16 bytes");
	} else {
		jsize length = KNI_GetArrayLength(data);
		unsigned char *bytes = NULL;
		unsigned char digest[OBEX_AUTH_NONCE_LENGTH];

		if (length < 0) {
			throw_runtime("java/lang/IllegalArgumentException",
				      "negative digest input");
		} else {
			if (length > 0)
				bytes = malloc((size_t)length);
			if (length > 0 && !bytes) {
				throw_runtime("java/lang/OutOfMemoryError",
					      NULL);
			} else {
				if (length > 0)
					KNI_GetRawArrayRegion(data, 0, length,
							      (jbyte *)bytes);
				if (obex_auth_md5(bytes, (size_t)length,
						  digest) != 0) {
					throw_io("MD5 digest failed");
				} else {
					KNI_SetRawArrayRegion(
						target, 0,
						OBEX_AUTH_NONCE_LENGTH,
						(const jbyte *)digest);
				}
			}
		}
		memset(digest, 0, sizeof(digest));
		if (bytes) {
			memset(bytes, 0, (size_t)length);
			free(bytes);
		}
	}
	KNI_EndHandles();
	KNI_ReturnVoid();
}
