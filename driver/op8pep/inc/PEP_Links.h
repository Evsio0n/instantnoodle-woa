/* SPDX-License-Identifier: MIT */
/* PEP_Links.h -- the device interfaces qcdx and qcsmmu look for */
#pragma once
#include "op8pep.h"

typedef struct {
    PWSTR allocation;
    UNICODE_STRING name;
} OP8_EXISTING_LINK;

typedef struct {
    volatile LONG Prepared;
    OP8_EXISTING_LINK Existing; /* Op8PepInterface */
    OP8_EXISTING_LINK BcmLink;  /* Op8BcmClass */
} OP8_PEP_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OP8_PEP_CONTEXT, Op8PepContext)
extern const GUID Op8PepInterface;
NTSTATUS Op8ClaimLink(OP8_EXISTING_LINK *state, const GUID *type, PDEVICE_OBJECT pdo, BOOLEAN authorized,
                      BOOLEAN probeOnly);
NTSTATUS Op8DropLink(OP8_EXISTING_LINK *state, BOOLEAN removed);
