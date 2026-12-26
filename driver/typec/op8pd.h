/* SPDX-License-Identifier: MIT */
/* Internal interfaces of the op8pdk keeper. The KMDF connector is independent. */
#pragma once
#include <ntifs.h>

/* op8pd.c: service status and buffered log. Times are in milliseconds. */
extern SIZE_T At;
extern ULONG T0, KLastFlush;
VOID SaveValue(PCWSTR n, ULONG v);
VOID LogPrint(PCSTR f, ...);
ULONG NowMs(VOID);
VOID LogFlush(VOID);
