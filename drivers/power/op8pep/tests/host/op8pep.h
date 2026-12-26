/* SPDX-License-Identifier: MIT */
/* The few Windows names the hardware-independent files use, for tests on a development machine. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR, BOOLEAN;
#define VOID void
typedef void *PVOID;
#define TRUE                1
#define FALSE               0
#define RtlZeroMemory(p, n) memset((p), 0, (n))
