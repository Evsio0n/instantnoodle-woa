/* 2026-12-15: PEP stage 6a: AOSS sleep statistics, read only (op8pep 1.2.15.0).
 *
 * Why: Windows' Modern Standby record (Kernel-Power 507) on this phone has HwDripsResidencyInUs = ~0 (unknown) because
 * neither the PEP nor the DSDT's platform _LPI state (SYSM "platform.DRIPS", residency counter register 0) reports it.
 * Software DRIPS was 0.26 % of the 12-15 morning session. Before changing anything for S0ix we need the hardware's own
 * count of real sleeps: AOSS deep sleep ("aosd") and CX shutdown ("cxsd").
 *
 * Source (nothing guessed):
 *  - phone DTS (work/r10-board.dts): qcom,rpm-stats reg = <0xc300000 0x1000 0xc3f0004 0x04>
 *    ("phys_addr_base", "offset_addr"), qcom,num-records = <3>; qcom,ddr-stats reg = <0xc300000 0x1000 0xc3f001c 0x04>.
 *  - Linux msm-4.19 drivers/soc/qcom/rpm_stats.c: records start at phys_addr_base + readl(offset_addr). On RPMh targets
 *    (no CONFIG_MSM_RPM_SMD) a record is u32 stat_type (four ASCII bytes), u32 count, u64 last_entered_at,
 *    u64 last_exited_at, u64 accumulated; times in 19.2 MHz ticks. Upstream drivers/soc/qcom/qcom_stats.c
 *    ("qcom,rpmh-stats", reg 0xc3f0000, stats_offset 0x48, 3 records) reads the same thing.
 * Only reads: the page holding the two offset words and the page holding the three records. No write anywhere,
 * no message to AOSS (aoss QMP is not touched).
 *
 * Status_SleepV1 (OP8_SLEEP_STATUS_WORDS = 40 ULONG):
 *   0 version (1)              1 state (OP8_SLEEP_*)      2 rpm offset word as read   3 ddr offset word as read
 *   4 reads                    5 last read ms (KeQueryInterruptTime / 10000)
 *   6,7 performance counter at the last read (lo, hi)    8 performance counter frequency (Hz)
 *   9 first read ms           10 torn reads retried       11 record page offset (0..0xfff)
 *  12..15 reserved (0)
 *  16..39 three records of 8 ULONG as the hardware holds them:
 *         type, count, last_entered lo, hi, last_exited lo, hi, accumulated lo, hi
 */
#if !defined(OP8_SLEEP_STATS)
#error PEP_SleepStats.inc needs OP8_SLEEP_STATS
#endif

enum {
    OP8_SLEEP_NOT_READ = 0, OP8_SLEEP_OK = 1, OP8_SLEEP_MAP_OFFSET = 2, OP8_SLEEP_OFFSET_RANGE = 3,
    OP8_SLEEP_MAP_RECORDS = 4, OP8_SLEEP_NOT_PASSIVE = 5
};
#define OP8_SLEEP_OFFSET_PAGE  0x0c3f0000ULL   /* holds offset_addr 0xc3f0004 (rpm) and 0xc3f001c (ddr) */
#define OP8_SLEEP_BASE         0x0c300000ULL   /* phys_addr_base */
#define OP8_SLEEP_REGION_END   0x0c400000ULL   /* records must stay in AOSS message RAM */
#define OP8_SLEEP_RECORDS      3
#define OP8_SLEEP_RECORD_WORDS 8

static volatile LONG g_SleepInit;               /* 0 = not tried, 1 = mapping, 2 = done (state says how) */
static volatile ULONG *g_SleepRecords;          /* first record, read-only mapping */
static volatile LONG g_SleepRec[OP8_SLEEP_STATUS_WORDS];

static ULONG SleepNowMs(VOID)
{
    return (ULONG)(KeQueryInterruptTime() / 10000);
}

/* PASSIVE. Map once. Returns the state. */
static ULONG SleepMap(VOID)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *offsets;
    ULONG rpm, ddr, state;
    ULONG64 records;
    if (InterlockedCompareExchange(&g_SleepInit, 1, 0) != 0)
        return (ULONG)InterlockedCompareExchange(&g_SleepRec[1], 0, 0);
    pa.QuadPart = (LONGLONG)OP8_SLEEP_OFFSET_PAGE;
    offsets = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!offsets) {
        state = OP8_SLEEP_MAP_OFFSET;
        goto done;
    }
    rpm = READ_REGISTER_ULONG(&offsets[0x4 >> 2]);
    ddr = READ_REGISTER_ULONG(&offsets[0x1c >> 2]);
    MmUnmapIoSpace((PVOID)offsets, PAGE_SIZE);
    InterlockedExchange(&g_SleepRec[2], (LONG)rpm);
    InterlockedExchange(&g_SleepRec[3], (LONG)ddr);
    records = OP8_SLEEP_BASE + rpm;
    /* The three records must lie in AOSS message RAM, be 4-byte aligned and not cross a page. */
    if ((rpm & 3) || records >= OP8_SLEEP_REGION_END ||
        (records & (PAGE_SIZE - 1)) + OP8_SLEEP_RECORDS * OP8_SLEEP_RECORD_WORDS * sizeof(ULONG) > PAGE_SIZE) {
        state = OP8_SLEEP_OFFSET_RANGE;
        goto done;
    }
    pa.QuadPart = (LONGLONG)(records & ~(ULONG64)(PAGE_SIZE - 1));
    offsets = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!offsets) {
        state = OP8_SLEEP_MAP_RECORDS;
        goto done;
    }
    InterlockedExchange(&g_SleepRec[11], (LONG)(records & (PAGE_SIZE - 1)));
    g_SleepRecords = (volatile ULONG *)((volatile UCHAR *)offsets + (records & (PAGE_SIZE - 1)));
    state = OP8_SLEEP_OK;
done:
    InterlockedExchange(&g_SleepRec[1], (LONG)state);
    InterlockedExchange(&g_SleepInit, 2);
    return state;
}

/* PASSIVE. Copy the three records; a record whose count moved during the copy is read again (at most 3 times). */
static VOID SleepRead(VOID)
{
    ULONG r, w, tries;
    LARGE_INTEGER freq, pc;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        InterlockedCompareExchange(&g_SleepRec[1], OP8_SLEEP_NOT_PASSIVE, OP8_SLEEP_NOT_READ);
        return;
    }
    InterlockedExchange(&g_SleepRec[0], 1);
    if (SleepMap() != OP8_SLEEP_OK || InterlockedCompareExchange(&g_SleepInit, 2, 2) != 2 || !g_SleepRecords)
        return;
    for (r = 0; r < OP8_SLEEP_RECORDS; r++) {
        volatile ULONG *src = g_SleepRecords + r * OP8_SLEEP_RECORD_WORDS;
        ULONG copy[OP8_SLEEP_RECORD_WORDS];
        for (tries = 0; tries < 3; tries++) {
            ULONG before = READ_REGISTER_ULONG(&src[1]);
            for (w = 0; w < OP8_SLEEP_RECORD_WORDS; w++)
                copy[w] = READ_REGISTER_ULONG(&src[w]);
            if (READ_REGISTER_ULONG(&src[1]) == before && copy[1] == before)
                break;
            InterlockedIncrement(&g_SleepRec[10]);
        }
        for (w = 0; w < OP8_SLEEP_RECORD_WORDS; w++)
            InterlockedExchange(&g_SleepRec[16 + r * OP8_SLEEP_RECORD_WORDS + w], (LONG)copy[w]);
    }
    pc = KeQueryPerformanceCounter(&freq);
    InterlockedExchange(&g_SleepRec[6], (LONG)pc.LowPart);
    InterlockedExchange(&g_SleepRec[7], (LONG)pc.HighPart);
    InterlockedExchange(&g_SleepRec[8], (LONG)freq.LowPart);
    InterlockedExchange(&g_SleepRec[5], (LONG)SleepNowMs());
    InterlockedCompareExchange(&g_SleepRec[9], (LONG)SleepNowMs(), 0);
    InterlockedIncrement(&g_SleepRec[4]);
}

/* PASSIVE (Op8SaveStatus). */
static VOID Op8SleepStatus(ULONG *Out)
{
    ULONG i;
    SleepRead();
    for (i = 0; i < OP8_SLEEP_STATUS_WORDS; i++)
        Out[i] = (ULONG)InterlockedCompareExchange(&g_SleepRec[i], 0, 0);
}

/* PASSIVE. After the first 30 minutes Op8LaterSave keeps calling this once a minute: only Status_SleepV1 changes. */
VOID Op8SleepSave(WDFDRIVER Driver)
{
    WDFKEY key;
    ULONG rec[OP8_SLEEP_STATUS_WORDS];
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    Op8SleepStatus(rec);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    PutBinary(key, L"Status_SleepV1", rec, sizeof(rec));
    WdfRegistryClose(key);
}
