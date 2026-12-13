/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_PUMP_KNI_H
#define TEST_PUMP_KNI_H
#include "../../compat/test_kni.h"
#include <stddef.h>
typedef int jsize;
typedef uint16_t jchar;
typedef int8_t jbyte;
typedef void *jfieldID;
#define KNI_NewString(chars, length, handle) \
	((void)(chars), (void)(length), (handle) = NULL)
#define KNI_IsNullHandle(handle) ((handle) == NULL)
#define KNI_GetStringLength(handle) ((void)(handle), 0)
void test_pump_string_region(jchar *chars);
#define KNI_GetStringRegion(handle, start, len, chars) \
	((void)(handle), (void)(start), (void)(len),   \
	 test_pump_string_region(chars))
#define KNI_GetObjectClass(object, result) ((result) = (object))
#define KNI_GetFieldID(cls, name, sig) \
	((void)(cls), (void)(name), (void)(sig), (jfieldID)NULL)
#define KNI_SetIntField(obj, field, value) \
	((void)(obj), (void)(field), (void)(value))
#define KNI_SetObjectField(obj, field, value) \
	((void)(obj), (void)(field), (void)(value))
#define KNI_SetObjectArrayElement(array, index, value) \
	((void)(array), (void)(index), (void)(value))
#endif
