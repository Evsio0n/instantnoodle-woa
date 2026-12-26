/* SPDX-License-Identifier: MIT */
/* op8dpp.h -- constants and types of op8dpp.c */
#pragma once
#include <ntddk.h>
#include <ntdddisk.h>
#include <ntddstor.h>

/* Device type 0xECAF, functions 0xCB0 and 0xCB1, METHOD_OUT_DIRECT, FILE_ANY_ACCESS. */
#define IOCTL_SOCP_READ 0xECAF32C2u
#define IOCTL_SOCP_SIZE 0xECAF32C6u
#define REQ_LEN         296u
#define TAG             'pdp8'

typedef struct {
    HANDLE h;
    ULONGLONG base;
    PUCHAR win;
} RD;
