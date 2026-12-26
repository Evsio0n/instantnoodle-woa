/* SPDX-License-Identifier: MIT */
/* acpi.h -- GPU0 hotplug notifications */
#pragma once
#include "op8pd.h"

NTSTATUS GpuNotify(ULONG event, ULONG cc, ULONG pin);
VOID GpuRelease(VOID);
