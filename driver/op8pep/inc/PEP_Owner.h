/* SPDX-License-Identifier: MIT */
/* PEP_Owner.h -- the devices op8pep owns, their handles and the idle state each component is in */
#pragma once
#include "op8pep.h"

#define OP8_OWN_MAGIC 'nwO8'
typedef struct _OP8_OWNED {
    ULONG Magic; /* OP8_OWN_MAGIC once registered */
    ULONG Index;
    POHANDLE KernelHandle;
    ULONG Components;
    volatile LONG Registered, Registrations, Unhandled, PowerControls;
    volatile LONG DState; /* last DEVICE_POWER_STATE: D | 0x100 complete | 0x200 system transition */
    volatile LONG FState[OP8_MAX_COMPONENTS];   /* filled in from the demand word when the status is saved */
    volatile LONG PerfSets[OP8_MAX_COMPONENTS]; /* performance state sets registered per component */
    volatile LONG PerfLast[OP8_MAX_COMPONENTS];
    GUID PowerControlGuid[8];   /* first power control requests, in order */
    volatile LONG ByCode[0x30]; /* notifications for this device */
} OP8_OWNED;

extern OP8_OWNED g_Op8Own[OP8_OWN_DEVICES];
extern volatile LONG64 g_Lifetime[OP8_OWN_DEVICES];
PEPHANDLE ReserveOwner(ULONG Index);
VOID PublishOwner(OP8_OWNED *Owner, PEPHANDLE Handle);
OP8_OWNED *Op8Own(PEPHANDLE Handle);
VOID CloseOwner(OP8_OWNED *Owner);
VOID ReleaseOwner(OP8_OWNED *Owner);
VOID SetDemandOwner(ULONG index, BOOLEAN live);
BOOLEAN RecordDemand(OP8_OWNED *owner, ULONG component, ULONG idle);
ULONG64 Op8DemandSnapshot(VOID);
