/* SPDX-License-Identifier: MIT */
/*
 * The SoC watchdog.
 *
 * Test firmware can leave the watchdog running so that a hung phone resets by itself. If it is on when op8pep loads,
 * op8pep joins op8slpi and op8adsp in petting it, through ../common/op8wd.h. It joins only a watchdog that is already
 * on.
 *
 * It pets every 5 s for at most 12 minutes, and not while the system's work queue has been stuck for 30 s. A hung boot
 * therefore still ends in a reset.
 *
 * Each pet writes a line to \SystemRoot\Temp\op8pep-wd.log with the start times of the DSP drivers, so a boot that
 * ended in a reset can be read afterwards.
 *
 * Registry value WdSkip says why op8pep did not join: 1 WdJoin is 0, 2 mapping failed, 3 the watchdog is off, 4 the
 * thread did not start.
 */
#include "op8pep.h"
#include <ntstrsafe.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function" /* op8wd.h's Op8WdStop: op8pep never unloads */
#include "op8wd.h"
#pragma clang diagnostic pop

static OP8_WD g_Wd;
static WDFKEY g_WdKey;           /* Parameters, opened once; the driver never unloads */
static volatile LONG g_WdStop;   /* never set: no unload */
static ULONG g_WdStage, g_WdErr; /* beat line: op8pep's log entries, PoFx registered */
static CHAR g_WdSay[700];        /* messages from before the thread ran; written with its first pet */
static volatile LONG g_WdSayDone;
static HANDLE g_KeyQrtr, g_KeySlpi, g_KeyAdsp;

static ULONG PepWdMs(VOID)
{
    return (ULONG)(KeQueryInterruptTime() / 10000);
}

static VOID PepWdSay(PCSTR fmt, ...)
{
    CHAR line[256];
    va_list a;
    va_start(a, fmt);
    RtlStringCbVPrintfA(line, sizeof(line), fmt, a);
    va_end(a);
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "op8pep %s", line);
    RtlStringCbCatA(g_WdSay, sizeof(g_WdSay), line);
}

static VOID PepWdPut(PCWSTR name, ULONG v)
{
    UNICODE_STRING n;
    if (!g_WdKey)
        return;
    RtlInitUnicodeString(&n, name);
    (void)WdfRegistryAssignULong(g_WdKey, &n, v);
}

static HANDLE PepWdOpenService(PCWSTR path)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_QUERY_VALUE, &oa)))
        h = NULL;
    return h;
}

/* a REG_QWORD or REG_DWORD value; -1 when the key or value is missing */
static LONGLONG PepWdValue(HANDLE key, PCWSTR name)
{
    UNICODE_STRING n;
    UCHAR buf[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 8];
    PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG got = 0;
    ULONG64 q = 0;
    if (!key)
        return -1;
    RtlInitUnicodeString(&n, name);
    if (!NT_SUCCESS(ZwQueryValueKey(key, &n, KeyValuePartialInformation, v, sizeof(buf), &got)))
        return -1;
    if (v->Type == REG_QWORD && v->DataLength == 8) {
        RtlCopyMemory(&q, v->Data, 8);
        return (LONGLONG)q;
    }
    if (v->Type == REG_DWORD && v->DataLength == 4) {
        ULONG d;
        RtlCopyMemory(&d, v->Data, 4);
        return d;
    }
    return -1;
}

/* Start times that op8qrtr, op8slpi and op8adsp keep in the registry. At op8pep's start they can still be those of
 * the boot before. */
static VOID PepWdStamps(PCHAR text, size_t cb)
{
    RtlStringCbPrintfA(text, cb,
                       "qrtr Router %lld SmmuReady %lld SlpiStart %lld SlpiHandoff %lld AdspStart %lld | slpi WdOwner "
                       "%lld WdBeat %lld | "
                       "adsp WdOwner %lld WdBeat %lld",
                       PepWdValue(g_KeyQrtr, L"RouterStartMs"), PepWdValue(g_KeyQrtr, L"SmmuReadyMs"),
                       PepWdValue(g_KeyQrtr, L"SlpiStartMs"), PepWdValue(g_KeyQrtr, L"SlpiHandoffMs"),
                       PepWdValue(g_KeyQrtr, L"AdspStartMs"), PepWdValue(g_KeySlpi, L"WdOwner"),
                       PepWdValue(g_KeySlpi, L"WdBeat"), PepWdValue(g_KeyAdsp, L"WdOwner"),
                       PepWdValue(g_KeyAdsp, L"WdBeat"));
}

/* op8pep's part of each beat line (runs on the watchdog thread) */
static VOID PepWdBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    CHAR stamps[384];
    if (InterlockedExchange(&g_WdSayDone, 1) == 0)
        Op8WdLine(wd, "%s", g_WdSay);
    g_WdStage = (ULONG)g_Op8Log.Next;
    g_WdErr = (ULONG)g_Op8Registered;
    PepWdStamps(stamps, sizeof(stamps));

    RtlStringCbPrintfA(text, cb,
                       "pep log %lu registered %lu dpm prepare %ld register %ld own %lu acc %ld/%ld gpu %ld D%lx F%ld "
                       "P%ld pc %ld | %s",
                       g_WdStage, g_WdErr, g_Op8Dpm.Prepare, g_Op8Dpm.Register, g_Op8Features.AcceptDevices,
                       g_Op8Dpm.PrepareAccepted, g_Op8Dpm.RegisterAccepted, g_Op8Own[0].Registered, g_Op8Own[0].DState,
                       ((LONG)Op8DemandCode((ULONG)Op8DemandSnapshot(), 0, 1) - 1), g_Op8Own[0].PerfSets[1],
                       g_Op8Own[0].PowerControls, stamps);
}

VOID Op8WdJoin(WDFDRIVER Driver)
{
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *m;
    ULONG en, bite, join = 1;
    CHAR stamps[384];
    UNICODE_STRING n;

    if (NT_SUCCESS(
            WdfDriverOpenParametersRegistryKey(Driver, KEY_READ | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &g_WdKey))) {
        RtlInitUnicodeString(&n, L"WdJoin");
        if (!NT_SUCCESS(WdfRegistryQueryULong(g_WdKey, &n, &join)))
            join = 1;
    } else {
        g_WdKey = NULL;
    }
    if (!join) {
        Op8Log(OP8EV_WD, STATUS_SUCCESS, 1, 0);
        PepWdPut(L"WdSkip", 1);
        return;
    }

    /* never arm: only join a watchdog that is on already */
    pa.QuadPart = (LONGLONG)OP8_WD_PHYS;
    m = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m) {
        Op8Log(OP8EV_WD, STATUS_INSUFFICIENT_RESOURCES, 2, 0);
        PepWdPut(L"WdSkip", 2);
        return;
    }
    en = READ_REGISTER_ULONG((volatile ULONG *)(m + 0x08));
    bite = READ_REGISTER_ULONG((volatile ULONG *)(m + 0x14));
    MmUnmapIoSpace((PVOID)m, 0x1000);
    if (!(en & 1)) {
        Op8Log(OP8EV_WD, STATUS_SUCCESS, 3, en);
        PepWdPut(L"WdSkip", 3);
        return;
    }

    g_KeyQrtr = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8qrtr");
    g_KeySlpi = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8slpi");
    g_KeyAdsp = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8adsp");
    PepWdStamps(stamps, sizeof(stamps));
    PepWdSay(
        "[%6lu ms] op8pep DriverEntry: WDT_EN %#lx BITE %#lx; stamps found now (may be from the boot before): %s\n",
        PepWdMs(), en, bite, stamps);

    g_Wd.Driver = WdfDriverWdmGetDriverObject(Driver);
    g_Wd.LogPath = L"\\SystemRoot\\Temp\\op8pep-wd.log";
    g_Wd.Tag = OP8PEP_TAG;
    g_Wd.Ms = PepWdMs;
    g_Wd.Say = PepWdSay;
    g_Wd.Put = PepWdPut;
    g_Wd.Beat = PepWdBeat;
    g_Wd.Sgfsr = NULL;
    g_Wd.Stop = &g_WdStop;
    g_Wd.Stage = &g_WdStage;
    g_Wd.Err = &g_WdErr;
    if (!Op8WdStart(&g_Wd)) {
        Op8Log(OP8EV_WD, STATUS_UNSUCCESSFUL, 4, en);
        PepWdPut(L"WdSkip", 4);
        return;
    }
    PepWdPut(L"WdSkip", 0);
    Op8Log(OP8EV_WD, STATUS_SUCCESS, 0, g_Wd.Owner);
}
