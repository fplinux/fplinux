/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_KNI_COMMON_H
#define TEST_KNI_COMMON_H

#include <stdbool.h>
#include <stdint.h>

typedef int jboolean;
typedef int jint;
typedef void *jobject;

typedef int midpSignalType;

struct test_reentry {
	int waitingFor;
	jint descriptor;
	int status;
	intptr_t pResult;
};
typedef struct test_reentry MidpReentryData;

extern struct test_reentry *test_reentry_data;
extern jint test_int_params[16];
extern jboolean test_bool_params[16];
extern jobject test_object_handles[16];
extern unsigned char *test_array_data;
extern int test_array_length;

extern char test_string_value[32];
extern char test_exception_class[128];
extern char test_exception_message[256];
extern int test_exception_count;

void test_kni_throw(const char *class_name, const char *message);
jobject test_kni_new_string(const char *text);

#define KNIEXPORT
#define KNI_RETURNTYPE_INT int
#define KNI_RETURNTYPE_BOOLEAN int
#define KNI_RETURNTYPE_OBJECT jobject
#define KNI_RETURNTYPE_VOID void
#define KNI_ReturnInt(value) return (value)
#define KNI_ReturnBoolean(value) return (value)
#define KNI_ReturnVoid() return
#define KNI_NewStringUTF(text, handle) ((handle) = test_kni_new_string(text))
#define KNI_EndHandlesAndReturnObject(handle) return (handle)
#define KNI_ThrowNew(class_name, message) \
	test_kni_throw((class_name), (message))
#define KNI_GetParameterAsInt(index) (test_int_params[(index)])
#define KNI_GetParameterAsBoolean(index) (test_bool_params[(index)])
#define KNI_StartHandles(count) ((void)(count))
#define KNI_EndHandles() ((void)0)
#define KNI_DeclareHandle(name) jobject name = (jobject)0
#define KNI_GetParameterAsObject(index, handle) \
	((handle) = test_object_handles[(index)])
#define KNI_GetArrayLength(handle) ((void)(handle), test_array_length)
#define JavaByteArray(handle) ((void)(handle), test_array_data)
#define KNI_TRUE 1
#define KNI_FALSE 0

#define SNI_BEGIN_RAW_POINTERS ((void)0)
#define SNI_END_RAW_POINTERS ((void)0)

#endif /* TEST_KNI_COMMON_H */
