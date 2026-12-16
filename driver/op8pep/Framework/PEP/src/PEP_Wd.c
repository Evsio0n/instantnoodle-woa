/*
 * PEP_Wd.c — 12-11 (stage 1, after phone runs 1–4): keep the EL2 test boot alive long enough to read it.
 *
 * Why. The stage-1 phone runs boot the EL2 test image (project notes: --el2-wdog=31
 * --el2-pon-bootloader). Its firmware arms the APSS watchdog at ExitBootServices (31 s, bark masked) and relies on
 * op8slpi and op8adsp joining and petting it (common/op8wd.h). With PEP0 renamed to
 * OP8P2519, runs 1–4 were all bitten 31 s after ExitBootServices, and nothing from those boots
 * reached the disk, not even an AutoLogger file (run 4). The main suspect: op8qrtr, which starts SLPI and then ADSP,
 * has DependOnService = qcsmmu, qcpep, and in these boots qcpep has no device.
 *
 * What. op8pep JOINS the watchdog the same way the DSP drivers do, through common/op8wd.h unchanged:
 *   - only when WDT_EN already reads 1 (checked here first; this driver never arms a watchdog that is off);
 *   - it pets every 5 s for at most 12 minutes from DriverEntry;
 *   - it stops petting once the system's DelayedWorkQueue has not run its work item for 30 s.
 * So a hung test boot still ends in the bite, and every test boot ends in it at the latest about 12.5 minutes after
 * op8pep started. Petting ends without turning the watchdog off (op8wd.h: a joined driver never does).
 * The beat log, \SystemRoot\Temp\op8pep-wd.log (C:\Windows\Temp), is written through to disk. Each line carries
 * op8qrtr's and the DSP drivers' registry stamps (reads only), so the timeline survives even a bitten boot.
 * \SystemRoot is used instead of \??\C: because op8pep loads with PEP0, early in PnP enumeration.
 *
 * Where it runs. op8pep binds only to ACPI\OP8P2519, which exists only in the RAM test images. The daily boot keeps
 * PEP0 = QCOM2519 (qcpep), so this code never runs there.
 *
 * Registry, Parameters key:
 *   WdJoin   default 1; 0 = never touch the watchdog.
 *   WdSkip   why it did not join: 1 WdJoin 0, 2 the map failed, 3 WDT_EN was 0, 4 Op8WdStart returned FALSE.
 *   op8wd.h's own values (WdArmed, WdOwner, WdBeat, WdPets, WdStale, WdWhy, WdOffMs).
 */
#include "../../../inc/op8pep.h"
#include <ntstrsafe.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"   /* op8wd.h's Op8WdStop: op8pep never unloads */
#include "op8wd.h"                                     /* build.sh: -I common */
#pragma clang diagnostic pop

static OP8_WD g_Wd;
static WDFKEY g_WdKey;                 /* Parameters, opened once; the driver never unloads */
static volatile LONG g_WdStop;         /* never set: no unload */
static ULONG g_WdStage, g_WdErr;       /* beat line: op8pep's log entries, PoFx registered */
static CHAR g_WdSay[700];              /* Say lines before the thread starts; written as the first beat-log line */
static volatile LONG g_WdSayDone;
static HANDLE g_KeyQrtr, g_KeySlpi, g_KeyAdsp;

static ULONG PepWdMs(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }   /* same clock as op8qrtr's stamps */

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
    (VOID)WdfRegistryAssignULong(g_WdKey, &n, v);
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
    if (v->Type == REG_QWORD && v->DataLength == 8) { RtlCopyMemory(&q, v->Data, 8); return (LONGLONG)q; }
    if (v->Type == REG_DWORD && v->DataLength == 4) { ULONG d; RtlCopyMemory(&d, v->Data, 4); return d; }
    return -1;
}

/* op8qrtr / op8slpi / op8adsp stamps (registry reads only). The values found at op8pep's start can be left from
 * the boot before; the first line written at DriverEntry says what they were then. */
static VOID PepWdStamps(PCHAR text, size_t cb)
{
    RtlStringCbPrintfA(text, cb,
        "qrtr Router %lld SmmuReady %lld SlpiStart %lld SlpiHandoff %lld AdspStart %lld | slpi WdOwner %lld WdBeat %lld | "
        "adsp WdOwner %lld WdBeat %lld",
        PepWdValue(g_KeyQrtr, L"RouterStartMs"), PepWdValue(g_KeyQrtr, L"SmmuReadyMs"), PepWdValue(g_KeyQrtr, L"SlpiStartMs"),
        PepWdValue(g_KeyQrtr, L"SlpiHandoffMs"), PepWdValue(g_KeyQrtr, L"AdspStartMs"),
        PepWdValue(g_KeySlpi, L"WdOwner"), PepWdValue(g_KeySlpi, L"WdBeat"),
        PepWdValue(g_KeyAdsp, L"WdOwner"), PepWdValue(g_KeyAdsp, L"WdBeat"));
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
    /* stage 2: own = AcceptDevices; acc = PREPARE/REGISTER accepted; gpu = GPU0 slot (registered, last D-state word,
     * component 1 (GRAPHICS) idle state, perf registrations of component 1, power control requests) */
    RtlStringCbPrintfA(text, cb, "pep log %lu registered %lu dpm prepare %ld register %ld own %lu acc %ld/%ld gpu %ld D%lx F%ld P%ld pc %ld | %s",
                       g_WdStage, g_WdErr, g_Op8Dpm.Prepare, g_Op8Dpm.Register, g_Op8Features.AcceptDevices,
                       g_Op8Dpm.PrepareAccepted, g_Op8Dpm.RegisterAccepted, g_Op8Own[0].Registered, g_Op8Own[0].DState,
                       ((LONG)Op8DemandCode((ULONG)Op8DemandSnapshot(), 0, 1) - 1), g_Op8Own[0].PerfSets[1], g_Op8Own[0].PowerControls, stamps);
}

VOID Op8WdJoin(WDFDRIVER Driver)
{
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *m;
    ULONG en, bite, join = 1;
    CHAR stamps[384];
    UNICODE_STRING n;

    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &g_WdKey))) {
        RtlInitUnicodeString(&n, L"WdJoin");
        if (!NT_SUCCESS(WdfRegistryQueryULong(g_WdKey, &n, &join)))
            join = 1;
    } else {
        g_WdKey = NULL;
    }
    if (!join) { Op8Log(OP8EV_WD, STATUS_SUCCESS, 1, 0); PepWdPut(L"WdSkip", 1); return; }

    /* never arm: only join a watchdog that is on already */
    pa.QuadPart = (LONGLONG)OP8_WD_PHYS;
    m = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m) { Op8Log(OP8EV_WD, STATUS_INSUFFICIENT_RESOURCES, 2, 0); PepWdPut(L"WdSkip", 2); return; }
    en = READ_REGISTER_ULONG((volatile ULONG *)(m + 0x08));
    bite = READ_REGISTER_ULONG((volatile ULONG *)(m + 0x14));
    MmUnmapIoSpace((PVOID)m, 0x1000);
    if (!(en & 1)) { Op8Log(OP8EV_WD, STATUS_SUCCESS, 3, en); PepWdPut(L"WdSkip", 3); return; }

    g_KeyQrtr = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8qrtr");
    g_KeySlpi = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8slpi");
    g_KeyAdsp = PepWdOpenService(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8adsp");
    PepWdStamps(stamps, sizeof(stamps));
    PepWdSay("[%6lu ms] op8pep DriverEntry: WDT_EN %#lx BITE %#lx; stamps found now (may be from the boot before): %s\n",
             PepWdMs(), en, bite, stamps);

    g_Wd.Driver = WdfDriverWdmGetDriverObject(Driver);
    g_Wd.LogPath = L"\\SystemRoot\\Temp\\op8pep-wd.log";
    g_Wd.Tag = OP8PEP_TAG;
    g_Wd.Ms = PepWdMs; g_Wd.Say = PepWdSay; g_Wd.Put = PepWdPut; g_Wd.Beat = PepWdBeat; g_Wd.Sgfsr = NULL;
    g_Wd.Stop = &g_WdStop; g_Wd.Stage = &g_WdStage; g_Wd.Err = &g_WdErr;
    if (!Op8WdStart(&g_Wd)) { Op8Log(OP8EV_WD, STATUS_UNSUCCESSFUL, 4, en); PepWdPut(L"WdSkip", 4); return; }
    PepWdPut(L"WdSkip", 0);
    Op8Log(OP8EV_WD, STATUS_SUCCESS, 0, g_Wd.Owner);
}
