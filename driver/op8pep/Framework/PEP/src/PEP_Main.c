/*
 * PEP_Main.c — registration with PoFx (qcpep: inside EvtDevicePrepareHardware at 0x215594–0x215674).
 *
 * qcpep: PEP_INFORMATION Version 2 / Size 32, DPM handler sub_14006C310, PPM handler sub_14007FAB0 only when
 * feature 8 (EnableProcessorManagement) is set — it is 0 on the phone — and AcceptAcpiNotification = NULL.
 * PoFxRegisterPluginEx(info, Flags = 1 (PEP_FLAG_WORKER_CONCURRENCY), kernel V2 / 0x58); then it checks the
 * callbacks PoFx filled in (any NULL -> 0x14E 'qpe0' 5). We log instead of bugchecking.
 */
#include "../../../inc/op8pep.h"

#include "PEP_Ppm.inc"
#if defined(OP8_EPSS_TRANSPORT)
#include "PEP_Epss.inc"
#endif
#ifdef OP8_CPU_PPM
#include "PEP_CpuPpm.inc"
#endif
PEP_KERNEL_INFORMATION g_Op8Kernel;
C_ASSERT(sizeof(PEP_INFORMATION) == OP8PEP_INFORMATION_SIZE);
C_ASSERT(sizeof(PEP_KERNEL_INFORMATION) >= OP8PEP_KERNEL_INFORMATION_SIZE);
C_ASSERT(FIELD_OFFSET(PEP_KERNEL_INFORMATION, RequestCommon) == OP8PEP_KERNEL_INFORMATION_SIZE);
volatile LONG g_Op8Registered;
/* 2026-12-13: Registration and callback
 * capability are separate. A successful registration is never retried. */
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
    info.AcceptProcessorNotification = NULL;   /* stage 1: no PPM (CPU DVFS stays with op8gov) */
    /* 2026-12-13: The default has no
     * bound CPU provider and therefore never takes over op8gov's domains. */
    if(g_Op8Features.AcceptDevices && CpuActive())
        info.AcceptProcessorNotification = Op8PpmNotify;
#ifdef OP8_CPU_PPM
    /* 2026-12-15: Stage 4a: only when \_SB.PEP0.OPPM = 1 (PEP_CpuPpm.inc). */
    if(!info.AcceptProcessorNotification && Op8CpuPpmMode())
        info.AcceptProcessorNotification = Op8CpuPpmNotify;
#endif
    info.AcceptAcpiNotification = NULL;        /* same as qcpep */

    RtlZeroMemory(&g_Op8Kernel, sizeof(g_Op8Kernel));
    g_Op8Kernel.Version = OP8PEP_KERNEL_INFORMATION_VERSION;
    g_Op8Kernel.Size = OP8PEP_KERNEL_INFORMATION_SIZE;

    st = PoFxRegisterPluginEx(&info, PEP_FLAG_WORKER_CONCURRENCY, &g_Op8Kernel);
    Op8Log(OP8EV_REGISTER, st, 0, 0);
    if (!NT_SUCCESS(st)){
        Op8PpmStop();
        return st;
    }
    InterlockedExchange(&g_Op8Registered, 1);

    /* Fields inside the 0x58-byte V2 part that PoFx fills in. Only Plugin and RequestWorker are used later. */
    if (!g_Op8Kernel.Plugin)                      missing |= 1 << 0;
    if (!g_Op8Kernel.RequestWorker)               missing |= 1 << 1;
    if (!g_Op8Kernel.EnumerateUnmaskedInterrupts) missing |= 1 << 2;
    if (!g_Op8Kernel.ProcessorHalt)               missing |= 1 << 3;
    if (!g_Op8Kernel.RequestInterrupt)            missing |= 1 << 4;
    if (!g_Op8Kernel.TransitionCriticalResource)  missing |= 1 << 5;
    if(missing)Op8PpmStop();
    InterlockedExchange(&g_Op8KernelMissing,(LONG)missing);
    Op8Log(OP8EV_KERNEL_INFO, STATUS_SUCCESS, missing, (ULONG64)g_Op8Kernel.Plugin);
    return STATUS_SUCCESS;
}
