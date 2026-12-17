/* SPDX-License-Identifier: MIT */
/* op8wd.sys -- OnePlus 8 (IN2010) Windows: turn a CPU that stops running into a bugcheck, so a hard hang becomes a
   900E capture (the phone then waits in 900E until the USB cable is back).
   Every CPU gets its own 250 ms timer DPC (targeted, high importance) that stamps Last[cpu]; whichever DPC runs also
   checks the others. A CPU whose stamp is older than ThresholdMs (registry, default 8000) -> KeBugCheckEx(0xE2
   MANUALLY_INITIATED_CRASH, 'OP8W' 0x4f503857, stalled cpu, stalled ms, detecting cpu). Written 2026-12-02 for the hard
   hangs seen with the USB host (12:25, 12:47, 13:15) and suspected GPU hangs: neither gave a 900E by itself.
   A hang that stops every CPU at once is not caught. Legacy driver: sc start op8wd (started by C:\op8\slpi-start.cmd).
   Storm catcher (2026-12-02, the CPU0 interrupt storms that end in 0x133): a thread on CPU 7 reads every CPU's interrupt
   count (SystemProcessorPerformanceInformation) every 100 ms. When CPU0 takes more than StormPer100ms (default 20000)
   in StormSamples (default 3) samples in a row, it records 5 samples of GICD ISPENDR/ISACTIVER (SPI 32..1023), CPU0's
   GICR ISPENDR0/ISACTIVER0 and MDSS HW_INTR_STATUS (only when the MDSS GDSC is on) as text appended to op8usb's marker
   log (+0xF000 'OP8USB01' -> STK_OP8USB.txt in the 900E capture) and to the registry, then KeBugCheckEx(0xE2,
   'OP8S' 0x4f503853, first active SPI, CPU0 interrupts in the last 100 ms, MDSS HW_INTR_STATUS). StormPer100ms 0 = off. */
#include <ntddk.h>
#include <ntstrsafe.h>
#define MAXC 16
static KTIMER T[MAXC]; static KDPC D[MAXC];
static volatile LONG64 Last[MAXC];
static ULONG N, ThresholdMs = 8000;
static volatile LONG Fired, Stopping;
static VOID Tick(PKDPC d, PVOID ctx, PVOID a, PVOID b)
{
    UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
    ULONG i = (ULONG)(ULONG_PTR)ctx; LONG64 now = (LONG64)KeQueryInterruptTime();
    InterlockedExchange64(&Last[i], now);
    if (Stopping) return;
    for (ULONG j = 0; j < N; j++) {
        LONG64 l = Last[j];
        if (l && now - l > (LONG64)ThresholdMs * 10000 && !InterlockedExchange(&Fired, 1))
            KeBugCheckEx(MANUALLY_INITIATED_CRASH, 0x4f503857, j, (ULONG_PTR)((now - l) / 10000), i);
    }
}
/* ---- storm catcher ---- */
typedef struct { LARGE_INTEGER Idle, Kernel, User, Dpc, Interrupt; ULONG InterruptCount; ULONG Pad; } OP8_PPI;
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);
static PETHREAD StormThread; static KEVENT StormStop; static ULONG StormPer100ms = 20000, StormSamples = 3;
static UNICODE_STRING KeyCopy;
static volatile UCHAR *Gicd, *Gicr0, *Mdss, *DispCc, *Mark;
static VOID PutV(PCWSTR n, ULONG v) { RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, KeyCopy.Buffer, n, REG_DWORD, &v, sizeof(v)); }
static volatile UCHAR *MapPa(ULONGLONG pa, SIZE_T n) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa; return MmMapIoSpaceEx(a, n, PAGE_READWRITE | PAGE_NOCACHE); }
static ULONG R32(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID MarkerAttach(VOID)   /* op8usb's marker page +0xF000 ('OP8USB01'); text is appended after what is there */
{
    UCHAR table[44] = {0}; ULONG length = 0; UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) || length != sizeof(table) ||
        table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H') return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095)) return;
    Mark = MapPa(address + 0xf000, 0x1000);
}
static CHAR Text[3072]; static SIZE_T TextAt;
static VOID Note(PCSTR f, ...)
{
    va_list a; size_t left; va_start(a, f); RtlStringCbVPrintfExA(Text + TextAt, sizeof(Text) - TextAt, NULL, &left, 0, f, a); va_end(a);
    TextAt = sizeof(Text) - left;
}
static VOID MarkerAppend(VOID)
{
    if (!Mark) return;
    if (READ_REGISTER_ULONG64((volatile ULONG64 *)Mark) != 0x313042535538504fULL) {   /* nothing there yet: claim it */
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)Mark, 0x313042535538504fULL); WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), 0);
    }
    ULONG64 used = READ_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8));
    for (SIZE_T i = 0; i < TextAt && used < 0x1000 - 0x10; i++) WRITE_REGISTER_UCHAR(Mark + 0x10 + used++, (UCHAR)Text[i]);
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), used);
    __asm__ volatile("dsb sy" ::: "memory");
}
/* MMU1 (GPU SMMU 0x3DA0000) context bank 0 fault log: FAR keeps the last fault address after qcsmmu clears FSR, so a change of
   FAR/FSYNR0 (read only while GPU_CC CX GDSC 0x3D9106C bit 31 is on) means a new fault. Logged with time and TTBR0 to
   C:\op8\op8wd-mmu1.log (and registry Mmu1Faults / Mmu1LastFar*). Mmu1Watch 0 = off. */
static volatile UCHAR *GpuCc, *Mmu1Cb0, *GccGpu; static ULONG Mmu1Faults, Mmu1Watch = 0; static ULONG64 LastFar = ~0ULL; static ULONG LastSyn = ~0u;
static CHAR WLog[4096]; static SIZE_T WAt;
static VOID WSay(PCSTR f, ...) { va_list a; size_t left; va_start(a, f); RtlStringCbVPrintfExA(WLog + WAt, sizeof(WLog) - WAt, NULL, &left, 0, f, a); va_end(a); WAt = sizeof(WLog) - left; }
static VOID WFlush(VOID)
{
    if (!WAt) return;
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8wd-mmu1.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) { ZwWriteFile(h, NULL, NULL, NULL, &io, WLog, (ULONG)WAt, NULL, NULL); ZwClose(h); }
    WAt = 0;
}
static VOID Mmu1Check(VOID)
{
    /* 16:46 900E: with the screen off the PEP gates gcc_gpu_cfg_ahb and a GPU_CC read hung the NoC. GCC is always reachable:
       go on only while GCC GPU_CFG_AHB (0x71004), GPU_MEMNOC_GFX (0x7100c) and GPU_SNOC_DVM_GFX (0x71018) report CLK_OFF 0. */
    if (!GccGpu || (R32(GccGpu, 0x004) >> 31) || (R32(GccGpu, 0x00c) >> 31) || (R32(GccGpu, 0x018) >> 31)) return;
    if (!GpuCc || !Mmu1Cb0 || !(R32(GpuCc, 0x6c) >> 31 & 1)) return;   /* CX GDSC off: SMMU registers not reachable */
    if (R32(GpuCc, 0x78) >> 31) return;                                  /* gpu_cc_ahb_clk (the SMMU's register clock) off */
    ULONG fsr = R32(Mmu1Cb0, 0x58), syn0 = R32(Mmu1Cb0, 0x68), syn1 = R32(Mmu1Cb0, 0x6c);
    ULONG64 far = (ULONG64)R32(Mmu1Cb0, 0x64) << 32 | R32(Mmu1Cb0, 0x60);
    if (LastFar == ~0ULL) { LastFar = far; LastSyn = syn0; return; }   /* first look: whatever is there is history */
    if (far == LastFar && syn0 == LastSyn && !(fsr & 0x1fe)) return;
    LastFar = far; LastSyn = syn0; Mmu1Faults++;
    LARGE_INTEGER st, lt; TIME_FIELDS tf; KeQuerySystemTimePrecise(&st); ExSystemTimeToLocalTime(&st, &lt); RtlTimeToTimeFields(&lt, &tf);
    ULONG64 ttbr0 = (ULONG64)R32(Mmu1Cb0, 0x24) << 32 | R32(Mmu1Cb0, 0x20);
    WSay("%02u:%02u:%02u.%03u fault %lu: FAR %llx FSR %lx FSYNR0 %lx (%s, level %lu) FSYNR1 %lx TTBR0 %llx SCTLR %lx\r\n", tf.Hour, tf.Minute, tf.Second,
         tf.Milliseconds, Mmu1Faults, far, fsr, syn0, syn0 >> 4 & 1 ? "write" : "read", syn0 & 3, syn1, ttbr0, R32(Mmu1Cb0, 0));
    PutV(L"Mmu1Faults", Mmu1Faults); PutV(L"Mmu1LastFarHi", (ULONG)(far >> 32)); PutV(L"Mmu1LastFarLo", (ULONG)far);
    WFlush();
}
static VOID StormMain(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetSystemAffinityThreadEx((KAFFINITY)1 << (N - 1));
    OP8_PPI prev[MAXC], cur[MAXC]; ULONG len = 0, hot = 0, peak = 0;
    RtlZeroMemory(prev, sizeof(prev));
    ZwQuerySystemInformation(8, prev, sizeof(OP8_PPI) * N, &len);
    for (ULONG tick = 0;; tick++) {
        LARGE_INTEGER d; d.QuadPart = -200000;   /* 20 ms */
        if (KeWaitForSingleObject(&StormStop, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) break;
        if (Mmu1Watch) Mmu1Check();
        if (tick % 5) continue;                  /* the storm check every 100 ms */
        if (!NT_SUCCESS(ZwQuerySystemInformation(8, cur, sizeof(OP8_PPI) * N, &len))) continue;
        ULONG c0 = cur[0].InterruptCount - prev[0].InterruptCount;
        if (c0 > peak) { peak = c0; PutV(L"StormPeakPer100ms", peak); }
        hot = c0 > StormPer100ms ? hot + 1 : 0;
        RtlCopyMemory(prev, cur, sizeof(OP8_PPI) * N);
        if (hot < StormSamples || Fired) continue;
        /* a storm on CPU0: what is pending / active right now */
        ULONG firstActive = 0, mdssStatus = 0xffffffff, gdsc = DispCc ? R32(DispCc, 0x3000) : 0;
        Note("\nop8wd STORM: CPU0 %lu interrupts in 100 ms (%lu samples over %lu); other CPUs:", c0, hot, StormPer100ms);
        for (ULONG i = 1; i < N; i++) Note(" %lu", cur[i].InterruptCount);
        Note("\n  dispcc MDSS GDSC %08lx\n", gdsc);
        for (ULONG k = 0; k < 5; k++) {
            Note("  sample %lu:", k);
            if (Gicr0) Note(" gicr0 pend %08lx act %08lx |", R32(Gicr0, 0x200), R32(Gicr0, 0x300));
            for (ULONG w = 1; w < 32 && Gicd; w++) {
                ULONG pe = R32(Gicd, 0x200 + 4 * w), ac = R32(Gicd, 0x300 + 4 * w);
                if (pe | ac) Note(" spi%lu-%lu pend %08lx act %08lx;", 32 * w, 32 * w + 31, pe, ac);
                if (ac && !firstActive) for (ULONG b = 0; b < 32; b++) if (ac >> b & 1) { firstActive = 32 * w + b; break; }
            }
            if (Mdss && (gdsc >> 31 & 1)) { mdssStatus = R32(Mdss, 0x10); Note(" | mdss intr %08lx", mdssStatus); }
            Note("\n");
            KeStallExecutionProcessor(1000);
        }
        MarkerAppend();
        PutV(L"StormCpu0Per100ms", c0); PutV(L"StormFirstActiveSpi", firstActive); PutV(L"StormMdss", mdssStatus);
        if (!InterlockedExchange(&Fired, 1))
            KeBugCheckEx(MANUALLY_INITIATED_CRASH, 0x4f503853, firstActive, c0, mdssStatus);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID Unload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (StormThread) { KeSetEvent(&StormStop, 0, FALSE); KeWaitForSingleObject(StormThread, Executive, KernelMode, FALSE, NULL); ObDereferenceObject(StormThread); }
    if (Gicd) MmUnmapIoSpace((PVOID)Gicd, 0x1000);
    if (Gicr0) MmUnmapIoSpace((PVOID)Gicr0, 0x1000);
    if (Mdss) MmUnmapIoSpace((PVOID)Mdss, 0x1000);
    if (DispCc) MmUnmapIoSpace((PVOID)DispCc, 0x4000);
    if (GpuCc) MmUnmapIoSpace((PVOID)GpuCc, 0x1000);
    if (Mmu1Cb0) MmUnmapIoSpace((PVOID)Mmu1Cb0, 0x1000);
    if (GccGpu) MmUnmapIoSpace((PVOID)GccGpu, 0x1000);
    if (Mark) MmUnmapIoSpace((PVOID)Mark, 0x1000);
    if (KeyCopy.Buffer) ExFreePoolWithTag(KeyCopy.Buffer, 'dw8o');
    InterlockedExchange(&Stopping, 1);
    for (ULONG i = 0; i < N; i++) KeCancelTimer(&T[i]);
    KeFlushQueuedDpcs();
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    ULONG v = 0, z = 0; RTL_QUERY_REGISTRY_TABLE q[2]; RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"ThresholdMs"; q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &z; q[0].DefaultLength = sizeof(z);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, reg->Buffer, q, NULL, NULL);
    if (v >= 2000 && v <= 60000) ThresholdMs = v;
    drv->DriverUnload = Unload;
    N = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS); if (N > MAXC) N = MAXC;
    LONG64 now = (LONG64)KeQueryInterruptTime();
    for (ULONG i = 0; i < N; i++) {
        PROCESSOR_NUMBER pn; KeGetProcessorNumberFromIndex(i, &pn);
        KeInitializeDpc(&D[i], Tick, (PVOID)(ULONG_PTR)i);
        KeSetTargetProcessorDpcEx(&D[i], &pn);
        KeSetImportanceDpc(&D[i], HighImportance);
        KeInitializeTimerEx(&T[i], SynchronizationTimer);
        Last[i] = now;
    }
    LARGE_INTEGER due; due.QuadPart = -2500000;
    for (ULONG i = 0; i < N; i++) KeSetTimerEx(&T[i], due, 250, &D[i]);
    /* storm catcher setup */
    KeyCopy.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, reg->Length + sizeof(WCHAR), 'dw8o');
    if (KeyCopy.Buffer) {
        RtlCopyMemory(KeyCopy.Buffer, reg->Buffer, reg->Length); KeyCopy.Buffer[reg->Length / sizeof(WCHAR)] = 0;
        KeyCopy.Length = reg->Length; KeyCopy.MaximumLength = reg->Length + sizeof(WCHAR);
        ULONG sp = 20000, ss = 3, zz = 0xffffffff; RTL_QUERY_REGISTRY_TABLE q2[3]; RtlZeroMemory(q2, sizeof(q2));
        ULONG v1 = zz, v2 = zz;
        q2[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q2[0].Name = L"StormPer100ms"; q2[0].EntryContext = &v1;
        q2[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q2[0].DefaultData = &zz; q2[0].DefaultLength = 4;
        q2[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q2[1].Name = L"StormSamples"; q2[1].EntryContext = &v2;
        q2[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q2[1].DefaultData = &zz; q2[1].DefaultLength = 4;
        RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, reg->Buffer, q2, NULL, NULL);
        if (v1 != zz) sp = v1; if (v2 != zz && v2 >= 1 && v2 <= 50) ss = v2;
        StormPer100ms = sp; StormSamples = ss;
        if (StormPer100ms) {
            Gicd = MapPa(0x17a00000ULL, 0x1000); Gicr0 = MapPa(0x17a70000ULL, 0x1000);   /* GICR0 SGI frame = RD 0x17a60000 + 0x10000 */
            Mdss = MapPa(0x0ae00000ULL, 0x1000); DispCc = MapPa(0x0af00000ULL, 0x4000);
            GpuCc = MapPa(0x03d91000ULL, 0x1000); Mmu1Cb0 = MapPa(0x03da8000ULL, 0x1000);   /* GPU_CC +0x1000 page; MMU1 CB0 */
            GccGpu = MapPa(0x00171000ULL, 0x1000);                                           /* GCC 0x100000 + 0x71000 */
            { ULONG mw = 0, mz = 0; RTL_QUERY_REGISTRY_TABLE q3[2]; RtlZeroMemory(q3, sizeof(q3));
              q3[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q3[0].Name = L"Mmu1Watch"; q3[0].EntryContext = &mw;
              q3[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q3[0].DefaultData = &mz; q3[0].DefaultLength = 4;
              RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, reg->Buffer, q3, NULL, NULL); Mmu1Watch = mw; }
            MarkerAttach();
            KeInitializeEvent(&StormStop, NotificationEvent, FALSE);
            HANDLE h; if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, StormMain, NULL))) {
                ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&StormThread, NULL); ZwClose(h); }
        }
        ULONG armed = StormThread ? StormPer100ms : 0;
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"StormArmedPer100ms", REG_DWORD, &armed, sizeof(armed));
        ULONG mk = Mark != NULL; RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"StormMarker", REG_DWORD, &mk, sizeof(mk));
    }
    ULONG cpus = N; RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"Cpus", REG_DWORD, &cpus, sizeof(cpus));
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, reg->Buffer, L"ArmedThresholdMs", REG_DWORD, &ThresholdMs, sizeof(ThresholdMs));
    return STATUS_SUCCESS;
}
