/* SPDX-License-Identifier: MIT */
/* PEP_ResourceInterface.h -- the interface qcsmmu registers its resources through (PEP_ResourceInterface.c,
 * Acpi_SmmuResources.c) */
#pragma once
#include "op8pep.h"

#define OP8_SMMC_BYTES    618            /* size of the SMMU resource description */
#define OP8_SMMC_WAITING  0x100000001ULL /* Op8SmmcState: first opening, no description yet */
#define OP8_SMMC_ACCEPTED 0x100000002ULL /* Op8SmmcState: the description was accepted */
ULONG64 Op8SmmcState(VOID);
BOOLEAN Op8SmmcBegin(VOID);
VOID Op8SmmcEnd(VOID);
NTSTATUS Op8ValidateSmmc(const VOID *Data, ULONG Length);
NTSTATUS Op8AddResourceInterface(WDFDEVICE Device);
NTSTATUS Op8TraceInit(PWDFDEVICE_INIT init);
