/* 2026-12-15: PEP stage 3: the GPU starts without the UEFI GMU clock hold.
 *
 * Why here: PoFx sends PEP_DPM_PREPARE_DEVICE at PASSIVE_LEVEL before the device's driver stack is started for the first
 * time; a PEP that accepts the device must turn it on and ungate its clocks
 * (learn.microsoft.com/windows-hardware/drivers/kernel/dpm-notifications). qcdx touches the GMU CX registers inside
 * DxgkDdiStartDevice, before PoFx registers GPU0's components (GpuPowerHold.c: boots 969/1000 NOC without the hold), so
 * no F-state comes in time. GPU0's PREPARE does.
 *
 * What: the same end state as the UEFI hold (GpuPowerHold.c OP8_KEEP_GMU_CLOCK): gpu_cc_cx_gmu_clk on, its RCG at
 * CFG 0x602 = GPLL0_OUT_MAIN_DIV / 1.5 = 200 MHz (measured at hand-off with the hold, #2355). Fixed SoC addresses, the
 * same on every SM8250: GCC 0x00100000, GPUCC 0x03d90000; offsets and order from Linux gcc-sm8250.c / gpucc-sm8250.c /
 * clk-rcg2.c / clk-branch.c (vote the source, configure the RCG, enable the branch; 500 us RCG and 200 us branch polls).
 *
 * Limits: nothing is written when the clock is already running (boot_a's UEFI hold) or when GmuPrepare = 0 (registry,
 * read-only record). GPUCC is read only while GCC's GPU CFG AHB branch runs, and written only while the GPU CX GDSC
 * is on (the UEFI hold keeps both; this stage takes over the GMU clock alone). A branch that does not start is
 * switched back off. The source vote and the RCG setting are left as they are on failure (harmless with the branch
 * off; removing the vote under a pending RCG update would wedge it). Nothing is turned off later: the hold never did.
 *
 * OP8_GMU_HOST builds GmuPrepareCore alone against a register model (project notes). */

#define GMU_CBCR_EN      0x00000001u
#define GMU_CBCR_OFF     0x80000000u
#define GMU_GDSC_ON      0x80000000u
#define GMU_VOTE_DIV     0x00010000u   /* GCC 0x52000 bit 16: gcc_gpu_gpll0_div_clk_src */
#define GMU_RCG_UPDATE   0x00000001u
#define GMU_RCG_MASK     0x0000371fu   /* MODE 13:12, SRC_SEL 10:8, SRC_DIV 4:0 */
#define GMU_RCG_200      0x00000602u   /* SRC_SEL 6 (GPLL0_OUT_MAIN_DIV), SRC_DIV 2 (/1.5) */

enum { GmuAhb, GmuVote, GmuCx, GmuCxHw, GmuGx, GmuCmd, GmuCfg, GmuCbcr, GmuRegs };
/* Record states (Status_GmuPrepareV1 word 1). */
enum { GmuNotRun, GmuWasOn, GmuTurnedOn, GmuNoMap, GmuNoAhb, GmuNoCx, GmuRcgStuck, GmuBranchStuck, GmuReadOnly };

typedef struct { volatile ULONG *reg[GmuRegs]; } OP8_GMU_IO;
#ifndef OP8_GMU_HOST
#define GmuRd(io, r)    READ_REGISTER_ULONG((volatile ULONG *)(io)->reg[r])
#define GmuWr(io, r, v) WRITE_REGISTER_ULONG((volatile ULONG *)(io)->reg[r], (v))
#define GmuStall(us)    KeStallExecutionProcessor(us)
#endif

/* rec[4..15] as in Status_GmuPrepareV1: AHB, CX, CX HW, GX, vote/cmd/cfg/cbcr before, vote/cfg/cbcr after,
 * RCG poll us | branch poll us << 12 | writes << 24 (bit 0 vote, 1 RCG, 2 branch, 3 branch undone). */
static ULONG GmuPrepareCore(OP8_GMU_IO *io, ULONG allowWrite, ULONG *rec)
{
    ULONG wrote = 0, rp = 0, bp = 0, st;
    rec[4] = GmuRd(io, GmuAhb);
    rec[8] = GmuRd(io, GmuVote);
    if (rec[4] & GMU_CBCR_OFF) {          /* GPUCC is not reachable: do not touch it at all */
        rec[12] = rec[8];
        st = GmuNoAhb;
        goto out;
    }
    rec[5] = GmuRd(io, GmuCx);
    rec[6] = GmuRd(io, GmuCxHw);
    rec[7] = GmuRd(io, GmuGx);
    rec[9] = GmuRd(io, GmuCmd);
    rec[10] = GmuRd(io, GmuCfg);
    rec[11] = GmuRd(io, GmuCbcr);
    if (!((rec[5] | rec[6]) & GMU_GDSC_ON)) {
        st = GmuNoCx;
        goto done;
    }
    if ((rec[11] & GMU_CBCR_EN) && !(rec[11] & GMU_CBCR_OFF)) {
        st = GmuWasOn;
        goto done;
    }
    if (!allowWrite) {
        st = GmuReadOnly;
        goto done;
    }
    if (!(rec[8] & GMU_VOTE_DIV)) {
        GmuWr(io, GmuVote, GmuRd(io, GmuVote) | GMU_VOTE_DIV);
        wrote |= 1;
        GmuStall(10);                       /* BRANCH_HALT_DELAY */
    }
    if ((rec[10] & GMU_RCG_MASK) != GMU_RCG_200) {
        GmuWr(io, GmuCfg, (rec[10] & ~GMU_RCG_MASK) | GMU_RCG_200);
        GmuWr(io, GmuCmd, GmuRd(io, GmuCmd) | GMU_RCG_UPDATE);
        wrote |= 2;
        for (rp = 0; rp < 500 && (GmuRd(io, GmuCmd) & GMU_RCG_UPDATE); rp++)
            GmuStall(1);
        if (GmuRd(io, GmuCmd) & GMU_RCG_UPDATE) {
            st = GmuRcgStuck;
            goto done;
        }
    }
    GmuWr(io, GmuCbcr, GmuRd(io, GmuCbcr) | GMU_CBCR_EN);
    wrote |= 4;
    for (bp = 0; bp < 200 && (GmuRd(io, GmuCbcr) & GMU_CBCR_OFF); bp++)
        GmuStall(1);
    if (GmuRd(io, GmuCbcr) & GMU_CBCR_OFF) {
        GmuWr(io, GmuCbcr, GmuRd(io, GmuCbcr) & ~GMU_CBCR_EN);
        wrote |= 8;
        st = GmuBranchStuck;
        goto done;
    }
    st = GmuTurnedOn;
done:
    rec[12] = GmuRd(io, GmuVote);
    rec[13] = GmuRd(io, GmuCfg);
    rec[14] = GmuRd(io, GmuCbcr);
out:
    rec[15] = (rp & 0xfffu) | (bp & 0xfffu) << 12 | wrote << 24;
    return st;
}

#ifndef OP8_GMU_HOST
static volatile LONG g_GmuBusy, g_GmuSeq, g_GmuRuns;
static ULONG g_GmuRec[OP8_GMU_STATUS_WORDS];

/* PEP_DPM_PREPARE_DEVICE for an accepted \_SB.GPU0 only (PASSIVE_LEVEL by contract). */
static VOID Op8GmuPrepare(VOID)
{
    static const ULONG page[3] = { 0x00171000, 0x00152000, 0x03d91000 };   /* GCC 0x71004, GCC 0x52000, GPUCC 0x1000 */
    PUCHAR map[3] = { NULL, NULL, NULL };
    ULONG rec[OP8_GMU_STATUS_WORDS] = { 0 };
    ULONG st = GmuNoMap, i;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedCompareExchange(&g_GmuBusy, 1, 0))
        return;
    for (i = 0; i < 3; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = page[i];
        map[i] = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (map[0] && map[1] && map[2]) {
        OP8_GMU_IO io;
        io.reg[GmuAhb]  = (volatile ULONG *)(map[0] + 0x004);
        io.reg[GmuVote] = (volatile ULONG *)(map[1] + 0x000);
        io.reg[GmuCx]   = (volatile ULONG *)(map[2] + 0x06c);
        io.reg[GmuCxHw] = (volatile ULONG *)(map[2] + 0x540);
        io.reg[GmuGx]   = (volatile ULONG *)(map[2] + 0x00c);
        io.reg[GmuCmd]  = (volatile ULONG *)(map[2] + 0x120);
        io.reg[GmuCfg]  = (volatile ULONG *)(map[2] + 0x124);
        io.reg[GmuCbcr] = (volatile ULONG *)(map[2] + 0x098);
        st = GmuPrepareCore(&io, g_Op8Features.GmuPrepare != 0, rec);
    }
    for (i = 0; i < 3; i++)
        if (map[i])
            MmUnmapIoSpace(map[i], PAGE_SIZE);
    rec[0] = 1;
    rec[1] = st;
    rec[2] = (ULONG)InterlockedIncrement(&g_GmuRuns);
    rec[3] = (ULONG)(KeQueryInterruptTime() / 10000);
    InterlockedIncrement(&g_GmuSeq);                     /* odd: being written */
    for (i = 0; i < OP8_GMU_STATUS_WORDS; i++)
        InterlockedExchange((volatile LONG *)&g_GmuRec[i], (LONG)rec[i]);
    InterlockedIncrement(&g_GmuSeq);
    Op8Log(OP8EV_GMU_PREPARE, (NTSTATUS)st, (ULONG64)rec[11] << 32 | rec[14], (ULONG64)rec[10] << 32 | rec[13]);
    InterlockedExchange(&g_GmuBusy, 0);
}

VOID Op8GmuPrepareStatus(ULONG *Out)
{
    ULONG i, tries;
    for (tries = 0; tries < 8; tries++) {
        LONG seq = InterlockedCompareExchange(&g_GmuSeq, 0, 0);
        if (seq & 1)
            continue;
        for (i = 0; i < OP8_GMU_STATUS_WORDS; i++)
            Out[i] = (ULONG)InterlockedCompareExchange((volatile LONG *)&g_GmuRec[i], 0, 0);
        if (InterlockedCompareExchange(&g_GmuSeq, 0, 0) == seq)
            return;
    }
    RtlZeroMemory(Out, OP8_GMU_STATUS_WORDS * sizeof(ULONG));
}
#endif
