/* SPDX-License-Identifier: MIT */
/* The part of ntddk.h that guard.c needs. */
#pragma once

#include <stdint.h>
#include <string.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int64_t LONG64;
typedef uint64_t ULONG64;
typedef int16_t SHORT;
#define VOID                           void
#define RtlZeroMemory(address, length) memset(address, 0, length)
