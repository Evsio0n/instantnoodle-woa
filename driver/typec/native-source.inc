/* SPDX-License-Identifier: MIT */
// Port zero of the IN2010. The PD worker is the only publisher of live state.
#include "portbus.h"
static BOOLEAN NativeKeeper;
static BOOLEAN NativeConfigured;
static OP8_DP_BUS_LEASE NativeState, NativeResync;
static PVOID NativeResyncRegistration;
static volatile LONG NativeReplay;

static VOID NativeRequestReplay(PVOID context, PVOID arg1, PVOID arg2)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(arg1);
    UNREFERENCED_PARAMETER(arg2);
    InterlockedExchange(&NativeReplay,1);
}

static VOID NativeCloseSource(VOID)
{
    if (NativeResyncRegistration) {
        ExUnregisterCallback(NativeResyncRegistration);
        NativeResyncRegistration=NULL;
    }
    Op8DpBusClose(&NativeResync);
    Op8DpBusClose(&NativeState);
}

static NTSTATUS NativeOpenSource(VOID)
{
    NTSTATUS status=Op8DpBusOpen(L"\\Callback\\Op8DpPort0StateV1",&NativeState);
    if (NT_SUCCESS(status))
        status=Op8DpBusOpen(L"\\Callback\\Op8DpPort0ResyncV1",&NativeResync);
    if (NT_SUCCESS(status)) {
        NativeResyncRegistration=ExRegisterCallback(NativeResync.Object,NativeRequestReplay,NULL);
        if (!NativeResyncRegistration) status=STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!NT_SUCCESS(status)) NativeCloseSource();
    return status;
}

static VOID NativePublish(BOOLEAN irq)
{
    if (!NativeKeeper || !NativeState.Object) return;
    ULONG word=0;
    if (NativeConfigured && KCc<=1 && KPin>=3 && KPin<=5) {
        word=1u | ((KCc+1u)<<8) | (KPin<<16);
        if (KHpd) word|=2u | (irq ? 4u:0u);
    }
    ExNotifyCallback(NativeState.Object,(PVOID)(ULONG_PTR)word,(PVOID)(ULONG_PTR)0x38504431);
    Put(L"NativeLastState",word);  // telemetry only; never read as a source of HPD
}
