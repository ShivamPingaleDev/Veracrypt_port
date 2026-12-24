/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Debian/macOS stand-in for <jni.h>. Compile android_jni.cpp with -DVC_HOST_JNI
 so JNI boundary code type-checks without an NDK. Not a JVM.
*/

#ifndef VC_HOST_JNI_H
#define VC_HOST_JNI_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "jni_utf.h"

#define JNIEXPORT
#define JNICALL
#define JNI_FALSE 0
#define JNI_TRUE 1
#define JNI_ABORT 2
#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006

typedef uint8_t jboolean;
typedef int8_t jbyte;
typedef uint16_t jchar;
typedef int32_t jint;
typedef int64_t jlong;
typedef jint jsize;

struct MockJniRef
{
	enum Kind
	{
		STR = 1,
		OBJARR = 2,
		BYTEARR = 3,
		CLAZZ = 4
	} kind;
	std::string utf;
	std::vector<MockJniRef *> items;
	std::vector<jbyte> bytes;
	std::vector<jint> ints;
};

typedef MockJniRef *jobject;
typedef MockJniRef *jstring;
typedef MockJniRef *jclass;
typedef MockJniRef *jobjectArray;
typedef MockJniRef *jbyteArray;
typedef MockJniRef *jintArray;
typedef MockJniRef *jlongArray;
typedef MockJniRef *jarray;
typedef struct _jmethodID *jmethodID;

struct JNIEnv
{
	/* Mock strings hold UTF-8; length and region are in UTF-16 units like
	 * a real JVM. */
	jsize GetStringLength(jstring s)
	{
		if (!s)
			return 0;
		std::vector<uint16_t> u;
		vcjni::utf8_to_utf16(s->utf.c_str(), u);
		return (jsize) u.size();
	}

	void GetStringRegion(jstring s, jsize start, jsize len, jchar *buf)
	{
		if (!s || !buf || start < 0 || len < 0)
			return;
		std::vector<uint16_t> u;
		vcjni::utf8_to_utf16(s->utf.c_str(), u);
		for (jsize i = 0; i < len && (size_t) (start + i) < u.size(); ++i)
			buf[i] = u[(size_t) (start + i)];
	}

	jstring NewString(const jchar *units, jsize len)
	{
		MockJniRef *o = new MockJniRef();
		o->kind = MockJniRef::STR;
		std::vector<uint16_t> u(units, units + (len > 0 ? len : 0));
		if (!vcjni::utf16_to_utf8(u.data(), u.size(), o->utf))
			o->utf.clear();
		return o;
	}

	const char *GetStringUTFChars(jstring s, jboolean *isCopy)
	{
		if (isCopy)
			*isCopy = JNI_TRUE;
		if (!s)
			return nullptr;
		char *p = (char *) malloc(s->utf.size() + 1);
		if (!p)
			return nullptr;
		memcpy(p, s->utf.c_str(), s->utf.size() + 1);
		return p;
	}

	void ReleaseStringUTFChars(jstring, const char *p)
	{
		free((void *) p);
	}

	jsize GetArrayLength(jarray arr)
	{
		if (!arr)
			return 0;
		if (arr->kind == MockJniRef::BYTEARR)
			return (jsize) arr->bytes.size();
		return (jsize) arr->items.size();
	}

	jobject GetObjectArrayElement(jobjectArray arr, jsize i)
	{
		if (!arr || i < 0 || (size_t) i >= arr->items.size())
			return nullptr;
		return arr->items[(size_t) i];
	}

	void DeleteLocalRef(jobject) {}

	jclass FindClass(const char *name)
	{
		MockJniRef *c = new MockJniRef();
		c->kind = MockJniRef::CLAZZ;
		c->utf = name ? name : "";
		return c;
	}

	jobjectArray NewObjectArray(jsize n, jclass, jobject)
	{
		MockJniRef *a = new MockJniRef();
		a->kind = MockJniRef::OBJARR;
		a->items.assign((size_t) n, nullptr);
		return a;
	}

	void SetObjectArrayElement(jobjectArray arr, jsize i, jobject value)
	{
		if (!arr || i < 0 || (size_t) i >= arr->items.size())
			return;
		arr->items[(size_t) i] = value;
	}

	jstring NewStringUTF(const char *s)
	{
		MockJniRef *o = new MockJniRef();
		o->kind = MockJniRef::STR;
		o->utf = s ? s : "";
		return o;
	}

	jbyte *GetByteArrayElements(jbyteArray arr, jboolean *isCopy)
	{
		if (isCopy)
			*isCopy = JNI_FALSE;
		if (!arr || arr->bytes.empty())
			return nullptr;
		return arr->bytes.data();
	}

	void ReleaseByteArrayElements(jbyteArray, jbyte *, jint) {}

	jbyteArray NewByteArray(jsize n)
	{
		MockJniRef *a = new MockJniRef();
		a->kind = MockJniRef::BYTEARR;
		a->bytes.assign((size_t) (n > 0 ? n : 0), 0);
		return a;
	}

	void GetByteArrayRegion(jbyteArray, jsize, jsize, jbyte *) {}
	void SetByteArrayRegion(jbyteArray, jsize, jsize, const jbyte *) {}

	jintArray NewIntArray(jsize n)
	{
		MockJniRef *a = new MockJniRef();
		a->kind = MockJniRef::BYTEARR;
		a->ints.assign((size_t) (n > 0 ? n : 0), 0);
		return a;
	}

	jlongArray NewLongArray(jsize) { return new MockJniRef(); }
	void SetLongArrayRegion(jlongArray, jsize, jsize, const jlong *) {}
	void SetIntArrayRegion(jintArray arr, jsize start, jsize len, const jint *buf)
	{
		if (!arr || start < 0 || len < 0 || (size_t) start + (size_t) len > arr->ints.size())
			return;
		for (jsize i = 0; i < len; ++i)
			arr->ints[(size_t) start + (size_t) i] = buf[i];
	}
	jboolean ExceptionCheck() { return JNI_FALSE; }
	void ExceptionClear() {}

	jobject NewGlobalRef(jobject obj) { return obj; }
	jmethodID GetStaticMethodID(jclass, const char *, const char *) { return nullptr; }

	jint CallStaticIntMethod(jclass, jmethodID, ...) { return 0; }
	jlong CallStaticLongMethod(jclass, jmethodID, ...) { return 0; }
	jboolean CallStaticBooleanMethod(jclass, jmethodID, ...) { return JNI_FALSE; }
};

struct JavaVM
{
	jint GetEnv(void **env, jint)
	{
		if (env)
			*env = nullptr;
		return -1;
	}

	jint AttachCurrentThread(JNIEnv **env, void *)
	{
		if (env)
			*env = nullptr;
		return -1;
	}
	jint DetachCurrentThread()
	{
		return 0;
	}
};

inline jstring host_jni_string(const char *s)
{
	MockJniRef *o = new MockJniRef();
	o->kind = MockJniRef::STR;
	o->utf = s ? s : "";
	return o;
}

inline jstring host_jni_string_n(size_t n, char fill)
{
	MockJniRef *o = new MockJniRef();
	o->kind = MockJniRef::STR;
	o->utf.assign(n, fill);
	return o;
}

#endif
