/* SPDX-License-Identifier: MIT */
/* op8audiodma.h -- constants and types of op8audiodma.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>

typedef struct {
    volatile LONG Online;
    volatile LONG Removed;
    volatile LONG Open;
} REQUESTER;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQUESTER, GetRequester)

typedef struct {
    BOOLEAN HoldsLease;
} REQUESTER_FILE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQUESTER_FILE, GetRequesterFile)
