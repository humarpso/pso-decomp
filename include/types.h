#ifndef TYPES_H
#define TYPES_H

typedef signed char s8;
typedef unsigned char u8;
typedef signed short s16;
typedef unsigned short u16;
typedef signed long s32;
typedef unsigned long u32;
typedef signed long long s64;
typedef unsigned long long u64;

typedef float f32;
typedef double f64;

/* An integer that holds an address, as wide as a pointer: 32 bits on the console. */
typedef u32 uaddr;
typedef s32 saddr;

typedef volatile u8 vu8;
typedef volatile u16 vu16;
typedef volatile u32 vu32;
typedef volatile u64 vu64;
typedef volatile s8 vs8;
typedef volatile s16 vs16;
typedef volatile s32 vs32;
typedef volatile s64 vs64;
typedef volatile f32 vf32;
typedef volatile f64 vf64;

typedef int BOOL;
#define TRUE 1
#define FALSE 0

#ifndef NULL
#ifdef __cplusplus
#define NULL 0
#else
#define NULL ((void*)0)
#endif
#endif

#ifndef _SIZE_T_DEFINED
#define _SIZE_T_DEFINED
#ifndef __SIZE_TYPE__
typedef unsigned long size_t;
#else
typedef __SIZE_TYPE__ size_t;
#endif
#endif

#if !defined(__cplusplus) || __cplusplus < 201103L
#ifndef nullptr
#define nullptr NULL
#endif
#ifndef override
#define override
#endif
#endif

#define AT_ADDRESS(addr) : (addr)
#define ATTRIBUTE_ALIGN(num) __attribute__((aligned(num)))
/* CodeWarrior: an aligned parameter gets an aligned home in the frame; its value and how it is passed are unchanged. */
#ifdef __MWERKS__
#define ATTRIBUTE_ALIGN_PARAM(num) __attribute__((aligned(num)))
#else
#define ATTRIBUTE_ALIGN_PARAM(num)
#endif
#define DECL_WEAK __declspec(weak)

/* Registers a file's static initializer (a hand-written __sinit_*) the way
 * CodeWarrior does: a pointer to it in .ctors, which the runtime calls before
 * main. GCC on the PSP ignores __declspec, so there it is a constructor. */
#ifdef __PSP__
#define STATIC_INITIALIZER(name, fn) \
    __attribute__((constructor)) static void name(void) { fn(); }
#else
#define STATIC_INITIALIZER(name, fn) __declspec(section ".ctors") static void *const name = (void *)fn;
#endif
#define __REGISTER register

/* The game's byte-swap helpers turn the little-endian data it reads (files
 * from the Dreamcast and PC versions, network packets) into the GameCube's big
 * endian. On a little-endian CPU that data is already native and they do
 * nothing. CodeWarrior does not define __BYTE_ORDER__. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define PSO_LITTLE_ENDIAN_HOST 1
#endif

/* Checks the console's layout at compile time. */
#define LAYOUT_ASSERT(name, cond) typedef char name[(cond) ? 1 : -1]

#endif
