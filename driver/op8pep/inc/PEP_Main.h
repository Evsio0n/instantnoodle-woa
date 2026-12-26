/* SPDX-License-Identifier: MIT */
/* PEP_Main.h -- registration with PoFx */
#pragma once
#include "op8pep.h"

/* Version 2 of the PEP_INFORMATION pair, as qcpep registers. The 26100 header only names version 3. */
#define OP8PEP_INFORMATION_VERSION        2
#define OP8PEP_INFORMATION_SIZE           32
#define OP8PEP_KERNEL_INFORMATION_VERSION 2
#define OP8PEP_KERNEL_INFORMATION_SIZE    0x58
extern PEP_KERNEL_INFORMATION g_Op8Kernel;
extern volatile LONG g_Op8Registered;
extern volatile LONG g_Op8KernelMissing; /* mask of kernel callbacks that are NULL; 0 = usable */
NTSTATUS Op8RegisterPlugin(VOID);
