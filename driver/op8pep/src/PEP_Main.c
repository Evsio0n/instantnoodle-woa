/* SPDX-License-Identifier: MIT */
/*
 * Registration with PoFx. The processor callback is passed only when the firmware asks for it (PEP_CpuPpm.c). There is
 * no ACPI notification handler.
 */
#include "op8pep.h"
#include "PEP_Utilities.h"
#include "PEP_Main.h"
#include "PEP_DState_Mgmt.h"
#include "PEP_CpuPpm.h"

PEP_KERNEL_INFORMATION g_Op8Kernel;
C_ASSERT(sizeof(PEP_INFORMATION) == OP8PEP_INFORMATION_SIZE);
C_ASSERT(sizeof(PEP_KERNEL_INFORMATION) >= OP8PEP_KERNEL_INFORMATION_SIZE);
C_ASSERT(FIELD_OFFSET(PEP_KERNEL_INFORMATION, RequestCommon) == OP8PEP_KERNEL_INFORMATION_SIZE);
volatile LONG g_Op8Registered;

/* Registration can succeed while PoFx leaves callbacks empty, so the two are tracked separately. A successful
 * registration is never repeated. */
volatile LONG g_Op8KernelMissing = 0x3f;

NTSTATUS Op8RegisterPlugin(VOID)
{
    PEP_INFORMATION info;
    NTSTATUS st;
    ULONG missing = 0;

    RtlZeroMemory(&info, sizeof(info));
    info.Version = OP8PEP_INFORMATION_VERSION;
    info.Size = OP8PEP_INFORMATION_SIZE;
    info.AcceptDeviceNotification = Op8AcceptDeviceNotification;
    info.AcceptProcessorNotification = NULL;

    if (Op8CpuPpmMode())
        info.AcceptProcessorNotification = Op8CpuPpmNotify;
    info.AcceptAcpiNotification = NULL;

    RtlZeroMemory(&g_Op8Kernel, sizeof(g_Op8Kernel));
    g_Op8Kernel.Version = OP8PEP_KERNEL_INFORMATION_VERSION;
    g_Op8Kernel.Size = OP8PEP_KERNEL_INFORMATION_SIZE;

    st = PoFxRegisterPluginEx(&info, PEP_FLAG_WORKER_CONCURRENCY, &g_Op8Kernel);
    Op8Log(OP8EV_REGISTER, st, 0, 0);
    if (!NT_SUCCESS(st))
        return st;
    InterlockedExchange(&g_Op8Registered, 1);

    /* Fields inside the 0x58-byte V2 part that PoFx fills in. Only Plugin and RequestWorker are used later. */
    if (!g_Op8Kernel.Plugin)
        missing |= 1 << 0;
    if (!g_Op8Kernel.RequestWorker)
        missing |= 1 << 1;
    if (!g_Op8Kernel.EnumerateUnmaskedInterrupts)
        missing |= 1 << 2;
    if (!g_Op8Kernel.ProcessorHalt)
        missing |= 1 << 3;
    if (!g_Op8Kernel.RequestInterrupt)
        missing |= 1 << 4;
    if (!g_Op8Kernel.TransitionCriticalResource)
        missing |= 1 << 5;
    InterlockedExchange(&g_Op8KernelMissing, (LONG)missing);
    Op8Log(OP8EV_KERNEL_INFO, STATUS_SUCCESS, missing, (ULONG64)g_Op8Kernel.Plugin);
    return STATUS_SUCCESS;
}
