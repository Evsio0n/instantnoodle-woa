/* SPDX-License-Identifier: MIT */
/* A stall on every CPU at once leaves no DPC to detect it. Each CPU checks its peers
   every 250 ms. A separate thread counts CPU0 interrupts and samples GIC and MDSS on
   a storm. Both paths request bugcheck 0xE2. Thresholds and status live in the service
   key. Storm details also go to the OP8H marker page shared with op8usb. */
#include <ntifs.h>
#include <ntstrsafe.h>

#define MAXC 16
static KTIMER T[MAXC];
static KDPC D[MAXC];
static volatile LONG64 Last[MAXC];
static ULONG N, ThresholdMs = 8000;
static volatile LONG Fired, Stopping;

static VOID OnTimer(PKDPC d, PVOID ctx, PVOID a, PVOID b)
{
    UNREFERENCED_PARAMETER(d);
    UNREFERENCED_PARAMETER(a);
    UNREFERENCED_PARAMETER(b);
    ULONG i = (ULONG)(ULONG_PTR)ctx;
    LONG64 now = (LONG64)KeQueryInterruptTime();
    InterlockedExchange64(&Last[i], now);
    if (Stopping)
        return;
    for (ULONG j = 0; j < N; j++) {
        LONG64 l = Last[j];
        if (l && now - l > (LONG64)ThresholdMs * 10000 && !InterlockedExchange(&Fired, 1))
            KeBugCheckEx(MANUALLY_INITIATED_CRASH, 0x4f503857, j, (ULONG_PTR)((now - l) / 10000), i);
    }
}

/* ---- storm catcher ---- */
typedef struct {
    LARGE_INTEGER Idle, Kernel, User, Dpc, Interrupt;
    ULONG InterruptCount;
    ULONG Pad;
} OP8_PPI;

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);
static HANDLE StormThread;
static KEVENT StormStop;
static ULONG StormPer100ms = 20000, StormSamples = 3;
static UNICODE_STRING KeyCopy;
static volatile UCHAR *Gicd, *Gicr0, *Mdss, *DispCc, *Mark;

static VOID SaveValue(PCWSTR n, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, KeyCopy.Buffer, n, REG_DWORD, &v, sizeof(v));
}

static volatile UCHAR *MapRegisters(ULONGLONG pa, SIZE_T n)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(a, n, PAGE_READWRITE | PAGE_NOCACHE);
}

static ULONG ReadReg(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

static VOID MarkerAttach(VOID) /* op8usb's marker page +0xF000 ('OP8USB01'); text is appended after what is there */
{
    UCHAR table[44] = {0};
    ULONG length = 0;
    UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) ||
        length != sizeof(table) || table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H')
        return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095))
        return;
    Mark = MapRegisters(address + 0xf000, 0x1000);
}

static CHAR Text[3072];
static SIZE_T TextAt;

static VOID LogPrint(PCSTR f, ...)
{
    va_list a;
    size_t left;
    va_start(a, f);
    RtlStringCbVPrintfExA(Text + TextAt, sizeof(Text) - TextAt, NULL, &left, 0, f, a);
    va_end(a);
    TextAt = sizeof(Text) - left;
}

static VOID MarkerAppend(VOID)
{
    if (!Mark)
        return;
    if (READ_REGISTER_ULONG64((volatile ULONG64 *)Mark) !=
        0x313042535538504fULL) { /* Initialize the page if the signature differs. */
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)Mark, 0x313042535538504fULL);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), 0);
    }
    ULONG64 used = READ_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8));
    for (SIZE_T i = 0; i < TextAt && used < 0x1000 - 0x10; i++)
        WRITE_REGISTER_UCHAR(Mark + 0x10 + used++, (UCHAR)Text[i]);
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), used);
    __asm__ volatile("dsb sy" ::: "memory");
}

static VOID StormMain(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetSystemAffinityThreadEx((KAFFINITY)1 << (N - 1));
    OP8_PPI prev[MAXC], cur[MAXC];
    ULONG len = 0, hot = 0, peak = 0;
    RtlZeroMemory(prev, sizeof(prev));
    ZwQuerySystemInformation(8, prev, sizeof(OP8_PPI) * N, &len);
    for (ULONG tick = 0;; tick++) {
        LARGE_INTEGER d;
        d.QuadPart = -200000; /* 20 ms */
        if (KeWaitForSingleObject(&StormStop, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS)
            break;
        if (tick % 5)
            continue; /* Baseline at start; first delta after 20 ms, then every fifth wait. */
        if (!NT_SUCCESS(ZwQuerySystemInformation(8, cur, sizeof(OP8_PPI) * N, &len)))
            continue;
        ULONG c0 = cur[0].InterruptCount - prev[0].InterruptCount;
        if (c0 > peak) {
            peak = c0;
            SaveValue(L"StormPeakPer100ms", peak);
        }
        hot = c0 > StormPer100ms ? hot + 1 : 0;
        RtlCopyMemory(prev, cur, sizeof(OP8_PPI) * N);
        if (hot < StormSamples || Fired)
            continue;
        /* a storm on CPU0: what is pending / active right now */
        ULONG firstActive = 0, mdssStatus = 0xffffffff, gdsc = DispCc ? ReadReg(DispCc, 0x3000) : 0;
        LogPrint("\nop8wd STORM: CPU0 %lu interrupts in 100 ms (%lu samples over %lu); other CPUs:", c0, hot,
                 StormPer100ms);
        for (ULONG i = 1; i < N; i++)
            LogPrint(" %lu", cur[i].InterruptCount);
        LogPrint("\n  dispcc MDSS GDSC %08lx\n", gdsc);
        for (ULONG k = 0; k < 5; k++) {
            LogPrint("  sample %lu:", k);
            if (Gicr0)
                LogPrint(" gicr0 pend %08lx act %08lx |", ReadReg(Gicr0, 0x200), ReadReg(Gicr0, 0x300));
            for (ULONG w = 1; w < 32 && Gicd; w++) {
                ULONG pe = ReadReg(Gicd, 0x200 + 4 * w), ac = ReadReg(Gicd, 0x300 + 4 * w);
                if (pe | ac)
                    LogPrint(" spi%lu-%lu pend %08lx act %08lx;", 32 * w, 32 * w + 31, pe, ac);
                if (ac && !firstActive)
                    for (ULONG b = 0; b < 32; b++)
                        if (ac >> b & 1) {
                            firstActive = 32 * w + b;
                            break;
                        }
            }
            if (Mdss && (gdsc >> 31 & 1)) {
                mdssStatus = ReadReg(Mdss, 0x10);
                LogPrint(" | mdss intr %08lx", mdssStatus);
            }
            LogPrint("\n");
            KeStallExecutionProcessor(1000);
        }
        MarkerAppend();
        SaveValue(L"StormCpu0Per100ms", c0);
        SaveValue(L"StormFirstActiveSpi", firstActive);
        SaveValue(L"StormMdss", mdssStatus);
        if (!InterlockedExchange(&Fired, 1))
            KeBugCheckEx(MANUALLY_INITIATED_CRASH, 0x4f503853, firstActive, c0, mdssStatus);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (StormThread) {
        KeSetEvent(&StormStop, 0, FALSE);
        ZwWaitForSingleObject(StormThread, FALSE, NULL);
        ZwClose(StormThread);
    }
    if (Gicd)
        MmUnmapIoSpace((PVOID)Gicd, 0x1000);
    if (Gicr0)
        MmUnmapIoSpace((PVOID)Gicr0, 0x1000);
    if (Mdss)
        MmUnmapIoSpace((PVOID)Mdss, 0x1000);
    if (DispCc)
        MmUnmapIoSpace((PVOID)DispCc, 0x4000);
    if (Mark)
        MmUnmapIoSpace((PVOID)Mark, 0x1000);
    if (KeyCopy.Buffer)
        ExFreePoolWithTag(KeyCopy.Buffer, 'dw8o');
    InterlockedExchange(&Stopping, 1);
    for (ULONG i = 0; i < N; i++)
        KeCancelTimer(&T[i]);
    KeFlushQueuedDpcs();
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    ULONG v = 0, z = 0;
    RTL_QUERY_REGISTRY_TABLE q[2];
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"ThresholdMs";
    q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &z;
    q[0].DefaultLength = sizeof(z);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, reg->Buffer, q, NULL, NULL);
    if (v >= 2000 && v <= 60000)
        ThresholdMs = v;
    drv->DriverUnload = Unload;
    N = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (N > MAXC)
        N = MAXC;
    LONG64 now = (LONG64)KeQueryInterruptTime();
    for (ULONG i = 0; i < N; i++) {
        PROCESSOR_NUMBER pn;
        KeGetProcessorNumberFromIndex(i, &pn);
        KeInitializeDpc(&D[i], OnTimer, (PVOID)(ULONG_PTR)i);
        KeSetTargetProcessorDpcEx(&D[i], &pn);
        KeSetImportanceDpc(&D[i], HighImportance);
        KeInitializeTimerEx(&T[i], SynchronizationTimer);
        Last[i] = now;
    }
    LARGE_INTEGER due;
    due.QuadPart = -2500000;
    for (ULONG i = 0; i < N; i++)
        KeSetTimerEx(&T[i], due, 250, &D[i]);
    /* storm catcher setup */
    KeyCopy.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, reg->Length + sizeof(WCHAR), 'dw8o');
    if (KeyCopy.Buffer) {
        RtlCopyMemory(KeyCopy.Buffer, reg->Buffer, reg->Length);
        KeyCopy.Buffer[reg->Length / sizeof(WCHAR)] = 0;
        KeyCopy.Length = reg->Length;
        KeyCopy.MaximumLength = reg->Length + sizeof(WCHAR);
        ULONG sp = 20000, ss = 3, zz = 0xffffffff;
        RTL_QUERY_REGISTRY_TABLE q2[3];
        RtlZeroMemory(q2, sizeof(q2));
        ULONG v1 = zz, v2 = zz;
        q2[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
        q2[0].Name = L"StormPer100ms";
        q2[0].EntryContext = &v1;
        q2[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
        q2[0].DefaultData = &zz;
        q2[0].DefaultLength = 4;
        q2[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
        q2[1].Name = L"StormSamples";
        q2[1].EntryContext = &v2;
        q2[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
        q2[1].DefaultData = &zz;
        q2[1].DefaultLength = 4;
        RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, reg->Buffer, q2, NULL, NULL);
        if (v1 != zz)
            sp = v1;
        if (v2 != zz && v2 >= 1 && v2 <= 50)
            ss = v2;
        StormPer100ms = sp;
        StormSamples = ss;
        if (StormPer100ms) {
            Gicd = MapRegisters(0x17a00000ULL, 0x1000);
            Gicr0 = MapRegisters(0x17a70000ULL, 0x1000); /* GICR0 SGI frame = RD 0x17a60000 + 0x10000 */
            Mdss = MapRegisters(0x0ae00000ULL, 0x1000);
            DispCc = MapRegisters(0x0af00000ULL, 0x4000);
            MarkerAttach();
            KeInitializeEvent(&StormStop, NotificationEvent, FALSE);
            OBJECT_ATTRIBUTES oa;
            InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
            NTSTATUS st = PsCreateSystemThread(&StormThread, SYNCHRONIZE, &oa, NULL, NULL, StormMain, NULL);
            if (!NT_SUCCESS(st)) {
                StormThread = NULL;
                DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "op8wd: storm thread creation failed %08lx\n",
                           (ULONG)st);
            }
        }
        ULONG armed = StormThread ? StormPer100ms : 0;
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"StormArmedPer100ms", REG_DWORD, &armed,
                              sizeof(armed));
        ULONG mk = Mark != NULL;
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"StormMarker", REG_DWORD, &mk, sizeof(mk));
    }
    ULONG cpus = N;
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"Cpus", REG_DWORD, &cpus, sizeof(cpus));
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"ArmedThresholdMs", REG_DWORD, &ThresholdMs,
                          sizeof(ThresholdMs));
    return STATUS_SUCCESS;
}
