/* SPDX-License-Identifier: MIT */
/* what the Wi-Fi adapter itself says of its connection. */
#pragma once
#include <ntddk.h>

/* The access point the adapter (its interface GUID) is associated with, asked of the adapter's own driver.
   PASSIVE_LEVEL.
   The address is for the modem only: never logged, never given to a program. */
NTSTATUS Op8WlanAccessPoint(const GUID *adapter, UCHAR ap[6]);
