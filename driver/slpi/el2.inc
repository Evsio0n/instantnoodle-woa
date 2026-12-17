/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi el2.inc -- EL2 only: the hypervisor's post-authentication SLPI start (iteration 38, 12-11:
   "routes are built by firmware from generated data; drivers only verify at EL2; EL1 unchanged").

   On this phone TrustZone's PAS auth_and_reset only AUTHENTICATES the SLPI image: PAS 12 has no TZ bring-up hook
   .  Under the Qualcomm hypervisor (QHEE 5.8-00274 = the phone's hyp_a)
   the SMC is trapped, TZ authenticates, and then QHEE's ssc_bring_up (0x800512B4) powers and clocks the sensor
   subsystem (ClockSetup(6), 0x80063EB8 case 6), sets the boot address, asks TZ to restore the SSC's security
   configuration (SCM 0x02000C02 restore_sec_cfg(0x1C, 0)) and takes the Q6 out of reset (ClockEnable(6), 0x80064B7C
   case 6), with plain register writes (steps S1-S27; the order, masks, dummy reads,
   polls and delays were read again from the asm for this file).  When our UEFI owns EL2 there is no QHEE, nobody does
   that step, and the SLPI stays in reset (iterations 27/31: stage 18, err 0x18, no SMP2P item 481, no SMMU traffic).
   The ADSP counterpart (op8adsp adsp.inc El2Start, iterations 35-37) brought the ADSP up at EL2.

   El2Start replaces ONLY that post-authentication step, and only when the ACPI table QHE2 (installed by our firmware,
   Mu-Silicium Op8Pkg Op8El2Dxe/Qhe2.c) says the firmware ran at EL2 (CurrentEL 0x8).  TrustZone still authenticates
   the unmodified vendor image first: El2Start runs only after init_image, mem_setup and auth_and_reset all returned
   x0 = 0 and x1 = 0 (boot.inc Boot returns before stage 18 otherwise), and no TZ step is skipped, changed or faked.
   The one TZ call it makes is the one QHEE makes at this point: restore_sec_cfg for device 0x1C (TZ re-applies its own
   boot-time xPU / QUP access-control records for the SSC; iter34 section 4), after the SSC is powered and clocked
   (S1-S20) and before the Q6 starts (S25).  QHEE's memory hand-offs (VMIDs 3 -> 4 -> 5), its state machine and the SHM
   bridge are hypervisor bookkeeping (no stage 2 here) and are not repeated (iter34 section 5).  QHEE's delay(n) (n us
   on the 19.2 MHz counter) is KeStallExecutionProcessor(n).  Extra reads are only readbacks of registers the sequence
   itself reads (for the log); registers QHEE only writes (0x0C240008, 0x0C2D1000, BOOT_CMD) are not read, and the
   ones it dummy-reads (0x00163020 before each write, 0x02B1F000, CORE_START) are read once there as it does (the
   value of that read is what the log shows) and not read again after the write.
   S10 (the first-start pulses) runs inside QHEE's "SSC brought up once since hyp boot" test (dword_801E4B80 == 0);
   here El2SscOnce plays that flag: 0 at load, and this driver starts the SLPI at most once per boot (boot.inc's
   preflight refuses a partition that is not the empty cold one), so the pulses always run.
   On a failure QHEE returns error 0x30000F after a TZ PAS shutdown 0x02000206 (no tear_down: state 5 is never
   reached; clocks it enabled are not undone): here the same, PAS shutdown(12), Err 0xE2 (a clock of S1-S12 did not
   come on) or 0xE3 (restore_sec_cfg returned x0 != 0, QHEE's "SLPI xPU setup failed"), and the driver stops.
   A BOOT_STATUS timeout is not an error for QHEE (ClockEnable returns 1): logged, and the READY wait goes on as before.

   Before the first SSC write the start needs, as op8adsp's: (a) the firmware's SMMU routes for the SLPI's own streams
   (Op8El2Dxe StreamRoutes.c bit 0, from QHEE's recorded table: SMR 0x540 mask 0x20 (0x540, 0x560) and 0x56B), checked
   read-only with ../common/op8route.h; (b) the APSS watchdog armed (or joined, when op8adsp armed it first) and petted
   by ../common/op8wd.h for at most 12 minutes, so a hang bites into 900E instead of needing a manual power-cycle
   (iteration 35's "do not repeat").  Without either the start is not done and the wait runs as before (err 0x18).

   Logs: C:\op8\op8slpi.log as always, and on the EL2 path also C:\op8\op8slpi-el2.log (op8slpi.c LogCopy, written
   through; the next EL1 boot overwrites op8slpi.log but never this copy) and the beat log C:\op8\op8slpi-wd.log.
   New REG_DWORD values (service key): QheCurrentEl (QHE2 +32, 0 = no usable table), El2Path (1 = EL2 path),
   El2BootAddr, El2Step (last step done, 1..27 = iter34 S1..S27), El2Fail (failing step), El2SscReady (0x02B05020 after
   its poll), El2RestoreX0 (restore_sec_cfg x0), El2BootStatus (0x02400408 after its poll), El2BootUs, El2ShutdownX0,
   WdBank (bank of the firmware's 0x540 route), Wd* (op8wd.h), SdspRouteWhy (route.inc, EL2: Op8RouteEl2Verify reason).
   At EL1 (no QHE2, a QHE2 that does not say EL2, or any read problem) nothing here runs but QheCurrentEl's read of
   the table: the hypervisor does the start. */
#define QHE2_EL2        0x8u      /* QHE2 +32 = CurrentEL as read by the firmware: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
#define SLPI_OWN_SID_A  0x540u    /* QHEE's SMR 0x80200540: 0x540 mask 0x20 (0x540 and 0x560) */
#define SLPI_OWN_SID_B  0x560u
#define SLPI_OWN_SID_C  0x56Bu    /* QHEE's SMR 0x8000056B */
static ULONG El2Path, QheEl, El2SscOnce;
static ULONG64 El2Boot;
static PDRIVER_OBJECT DrvObj;

/* op8adsp adsp.inc QheCurrentEl (iteration 35), the same test with op8slpi's words */
static ULONG QheCurrentEl(VOID)
{
    UCHAR small[64]; PUCHAR t = small; ULONG length = 0, el = 0;
    NTSTATUS s = ExGetSystemFirmwareTable('ACPI', '2EHQ', small, sizeof(small), &length);
    if (s == STATUS_BUFFER_TOO_SMALL && length > sizeof(small) && length <= 0x10000) {
        t = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, 'ipls');
        if (!t) { Say("QHE2: no memory for %lu bytes -> EL1 path\n", length); return 0; }
        s = ExGetSystemFirmwareTable('ACPI', '2EHQ', t, length, &length);
    }
    if (!NT_SUCCESS(s) || length < 36) {
        Say("QHE2: not present (status %#lx, %lu bytes) -> EL1 path (the hypervisor starts the SLPI)\n", (ULONG)s, length);
    } else {
        UCHAR sum = 0; ULONG declared, creator, cel;
        for (ULONG i = 0; i < length; i++) sum = (UCHAR)(sum + t[i]);
        RtlCopyMemory(&declared, t + 4, 4); RtlCopyMemory(&creator, t + 28, 4); RtlCopyMemory(&cel, t + 32, 4);
        BOOLEAN ours = t[0] == 'Q' && t[1] == 'H' && t[2] == 'E' && t[3] == '2' && declared == length && !sum &&
                       RtlCompareMemory(t + 16, "QHEEEL2D", 8) == 8 && creator == 0x45454851u;   /* 'QHEE' */
        Say("QHE2: %lu bytes, length field %lu, checksum %s, table id %s, CurrentEL field %#lx -> %s\n", length, declared,
            sum ? "BAD" : "ok", ours ? "QHEEEL2D/QHEE" : "unexpected", cel,
            ours && cel == QHE2_EL2 ? "EL2 path (no hypervisor: this driver does its post-auth SLPI start)" : "EL1 path");
        if (ours) el = cel;
    }
    if (t != small) ExFreePool(t);
    return el;
}

/* boot address exactly as QHEE computes it (iter34 section 2; ssc_bring_up: e_entry + (mem_setup start - lowest
   p_paddr, 4K down)), over PT_LOAD headers that are not 0x100000-flagged, not the hash segment ((flags & 0x7000000) ==
   0x2000000) and whose (flags >> 21) & 7 is not 3 or 4.  For the Mac copies of slpi.mdt (e_entry 0x88000000 = lowest
   paddr) that is the carveout base 0x90600000. */
static VOID El2BootAddress(VOID)
{
    const UCHAR *h = Mdt.data; ULONG entry, phoff, lowest = ~0u, count = (ULONG)(h[44] | h[45] << 8);
    RtlCopyMemory(&entry, h + 24, 4); RtlCopyMemory(&phoff, h + 28, 4);
    El2Boot = 0;
    if (phoff != 52 || 52 + 32 * count > Mdt.size) { Say("el2: slpi.mdt program headers at %lu: no boot address\n", phoff); return; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i), f = ph[6], seg = f >> 21 & 7;
        if (ph[0] != 1 || (f & 0x100000) || (f & 0x7000000) == 0x2000000 || seg == 3 || seg == 4) continue;
        if (ph[3] < lowest) lowest = ph[3];
    }
    if (lowest == ~0u) { Say("el2: no loadable segment: no boot address\n"); return; }
    lowest &= ~0xfffu;
    ULONG64 boot = (ULONG64)entry + SLPI_MEM - lowest;
    Say("el2: boot address = e_entry %#lx + (mem_setup %#llx - lowest paddr %#lx) = %#llx (carveout %#llx + %#llx)%s\n",
        entry, SLPI_MEM, lowest, boot, SLPI_MEM, SLPI_MEM_SIZE, boot == SLPI_MEM ? ", the carveout base" : "");
    if (boot < SLPI_MEM || boot >= SLPI_MEM + SLPI_MEM_SIZE) { Say("el2: boot address outside the carveout: not used\n"); return; }
    El2Boot = boot;
}

/* SSC register windows (physical; QHEE maps 0x20000-0x1D000000 VA = PA, so its addresses are physical) */
static const struct { ULONG64 pa; ULONG size; } El2Win[8] = {
    { 0x00163000ULL, 0x1000 },   /* GCC SSC block: 0x00163004/08/0C/10 branches, 0x00163020 block reset (inferred) */
    { 0x02400000ULL, 0x1000 },   /* SSC QDSP6SS: RST_EVB 0x10, +0x18, RET_CFG 0x1C, CBCRs 0x20/0x38/0x3C, CORE_START 0x400,
                                    BOOT_CMD 0x404, BOOT_STATUS 0x408 */
    { 0x02B05000ULL, 0x1000 },   /* 0x02B05014/18/20 (SSC counterpart of LPASS 0x03555014..20) */
    { 0x02B0B000ULL, 0x1000 },   /* SSC EVB_SEL */
    { 0x02B19000ULL, 0x2000 },   /* SSC CC 0x02B19018/1C, 0x02B1A004/0C */
    { 0x02B1F000ULL, 0x1000 },   /* SSC CC 0x02B1F000/1C/20 */
    { 0x0C240000ULL, 0x1000 },   /* AOSS 0x0C240008 */
    { 0x0C2D1000ULL, 0x1000 },   /* AOSS_CC 0x0C2D1000 (SSC restart, next to LPASS_RESTART) */
};
static volatile UCHAR *El2Va[8];
static volatile ULONG *El2Reg(ULONG64 pa)
{
    for (ULONG i = 0; i < 8; i++)
        if (El2Va[i] && pa >= El2Win[i].pa && pa < El2Win[i].pa + El2Win[i].size) return (volatile ULONG *)(El2Va[i] + (pa - El2Win[i].pa));
    return NULL;
}
static ULONG R32(ULONG64 pa)
{
    volatile ULONG *r = El2Reg(pa);
    if (!r) { Say("el2: %#llx is in no window (not read)\n", pa); return 0xffffffffu; }
    return READ_REGISTER_ULONG(r);
}
static VOID W32(ULONG64 pa, ULONG v)
{
    volatile ULONG *r = El2Reg(pa);
    if (!r) { Say("el2: %#llx is in no window (not written)\n", pa); return; }
    WRITE_REGISTER_ULONG(r, v);
}
static ULONG El2Step;
static VOID El2Done(ULONG step) { El2Step = step; }
/* RMW(&keep)|set, log before / written / readback */
static VOID El2Rmw(ULONG step, ULONG64 pa, ULONG keep, ULONG set)
{
    ULONG before = R32(pa), w = (before & keep) | set;
    W32(pa, w);
    Say("[%6lu ms] el2 S%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx\n", Ms(), step, pa, before, w, R32(pa));
    El2Done(step);
}
/* QHEE's CBCR enable: W = (R & keep) | 1; v = R; if HW_CTL (bit 1) is set in v, no poll; else up to 500 x {CLK_OFF
   (bit 31) clear? stop; delay(1)}; still off = failure.  hwskip FALSE = the "-nohw" form of S2-S4 (W, a dummy read,
   then always polled): the read into v is that dummy read. */
static BOOLEAN El2Cbcr(ULONG step, ULONG64 pa, ULONG keep, BOOLEAN hwskip)
{
    ULONG before = R32(pa), w = (before & keep) | 1, v, polls = 0; BOOLEAN on = FALSE;
    W32(pa, w);
    v = R32(pa);
    if (hwskip && (v & 2)) {
        Say("[%6lu ms] el2 S%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (HW_CTL set: no poll)\n", Ms(), step, pa, before, w, v);
        El2Done(step); return TRUE;
    }
    for (; polls < 500; polls++) { if (!(R32(pa) & 0x80000000u)) { on = TRUE; break; } KeStallExecutionProcessor(1); }
    v = R32(pa);
    Say("[%6lu ms] el2 S%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (%s after %lu polls)\n", Ms(), step, pa, before, w, v,
        on ? "clock on" : "CLK_OFF STILL SET", polls);
    if (on) El2Done(step);
    return on;
}
static VOID LogSync(VOID)
{
    /* LogFlush with FILE_WRITE_THROUGH (op8adsp adsp.inc LogSync): used before the first SSC access, so the log up to
       here is on disk even if that access hangs the bus */
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();   /* EL2 path only: C:\op8\op8slpi-el2.log (op8slpi.c) */
}

/* ---- the firmware's routes for the SLPI's own streams (precondition (a)) and the SMMU part of the beat lines ---- */
static volatile UCHAR *El2SmmuG, *El2SmmuCb;
static ULONG El2Bank = ~0u;
static VOID El2SmmuNow(PCHAR out, size_t cb)
{
    if (!El2SmmuG) { RtlStringCbCopyA(out, cb, "smmu -"); return; }
    ULONG fsr = El2SmmuCb ? Rd(El2SmmuCb, 0x58) : 0;
    ULONG64 far = El2SmmuCb ? ((ULONG64)Rd(El2SmmuCb, 0x64) << 32 | Rd(El2SmmuCb, 0x60)) : 0, gfar = (ULONG64)Rd(El2SmmuG, 0x44) << 32 | Rd(El2SmmuG, 0x40);
    RtlStringCbPrintfA(out, cb, "sGFSR %#lx sGFSYNR0 %#lx sGFSYNR1 %#lx sGFSYNR2 %#lx sGFAR %#llx | b%lu FSR %#lx FAR %#llx "
                       "FSYNR0 %#lx CBFRSYNRA %#lx", Rd(El2SmmuG, 0x48), Rd(El2SmmuG, 0x50), Rd(El2SmmuG, 0x54), Rd(El2SmmuG, 0x58),
                       gfar, El2Bank, fsr, far, El2SmmuCb ? Rd(El2SmmuCb, 0x68) : 0,
                       El2Bank < 128 ? Rd(El2SmmuG, 0x1000 + 0x400 + 4 * El2Bank) : 0);   /* GR1 is the second 4 KB page */
}
static BOOLEAN El2SlpiRoutes(VOID)
{
    static const ULONG sid[3] = { SLPI_OWN_SID_A, SLPI_OWN_SID_B, SLPI_OWN_SID_C };
    OP8_ROUTE_INFO r[3]; BOOLEAN ok = TRUE;
    for (ULONG k = 0; k < 3; k++) {
        BOOLEAN one = Op8RouteEl2Verify(sid[k], &r[k]);
        Say("[%6lu ms] smmu (EL2, verify only): SLPI stream %#lx: %s (why %lu): SMR[%ld] %#lx S2CR %#lx type %ld bank %ld; %lu matching, "
            "%lu groups, %lu banks, sCR0 %#lx\n", Ms(), sid[k], Op8RouteWhy(r[k].Why), r[k].Why, (LONG)r[k].Slot, r[k].Smr, r[k].S2cr,
            (LONG)r[k].Type, (LONG)r[k].Bank, r[k].Matches, r[k].Groups, r[k].Banks, r[k].Scr0);
        ok &= one;
    }
    El2SmmuG = Map(SMMU_PHYS, 0x2000);   /* GR0 + GR1, reads only */
    if (El2SmmuG) {
        ULONG idr0 = Rd(El2SmmuG, 0x20), idr1 = Rd(El2SmmuG, 0x24), groups = idr0 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
        ULONG cbase = page * (2u << (idr1 >> 28 & 7));
        for (ULONG i = 0; i < groups && page == 0x1000; i++) {   /* every valid SMR that matches a stream in 0x540..0x57F */
            ULONG smr = Rd(El2SmmuG, 0x800 + 4 * i), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
            if (!(smr & 1u << 31) || (id & ~mask) > 0x57f || (id | mask) < 0x540) continue;
            Say("  SMR[%lu] %#010lx (id %#lx mask %#lx) S2CR %#010lx\n", i, smr, id, mask, Rd(El2SmmuG, 0xc00 + 4 * i));
        }
        if (ok && r[0].Type == 0 && r[0].Bank < 128 && page == 0x1000) {
            PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)(SMMU_PHYS + cbase + (ULONG64)page * r[0].Bank);
            El2Bank = r[0].Bank;
            El2SmmuCb = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
            Say("[%6lu ms] smmu: SLPI bank %lu: CBAR %#lx SCTLR %#lx FSR %#lx\n", Ms(), El2Bank, Rd(El2SmmuG, page + 4 * El2Bank),
                El2SmmuCb ? Rd(El2SmmuCb, 0) : 0, El2SmmuCb ? Rd(El2SmmuCb, 0x58) : 0);
            Put(L"WdBank", El2Bank);
        }
    }
    if (!ok) Say("[%6lu ms] smmu (EL2): the firmware's routes for the SLPI's own streams are absent (Op8El2Dxe --el2-dsp-streams bit 0)\n", Ms());
    return ok;
}

/* ---- the watchdog (precondition (b)), ../common/op8wd.h ---- */
static OP8_WD Wd;
static CHAR WdCrash[64];
/* this driver's part of a beat line: SMMU registers, the SLPI's SMP2P item 481 and its slave-kernel value, and the
   SLPI crash text (global SMEM item 424) once, on a line of its own; reads only */
static VOID SlpiWdBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    CHAR smmu[320]; ULONG b = 0, at = 0, sk = ~0u;
    El2SmmuNow(smmu, sizeof(smmu));
    if (Part && (at = ItemFind(Part, PartSize, 481, &b)) != 0 && S32(at) == 0x504d5324) sk = EntryValue(at, "slave-kernel");
    if (!WdCrash[0]) {
        ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), ccb = 0, ct = g ? ItemFind(g, gsize, 424, &ccb) : 0;
        for (ULONG i = 0; ct && i < sizeof(WdCrash) - 1 && i < ccb; i++) WdCrash[i] = (CHAR)(S32((ct + i) & ~3u) >> (((ct + i) & 3) * 8));
        if (WdCrash[0]) Op8WdLine(wd, "[%6lu ms] wd: SLPI crash reason (item 424): \"%s\"\n", Ms(), WdCrash);
    }
    RtlStringCbPrintfA(text, cb, "%s | 481 %s %#lx slave-kernel %#lx", smmu, at ? "at" : "-", at, sk);
}
static ULONG SlpiWdSgfsr(VOID) { return El2SmmuG ? Rd(El2SmmuG, 0x48) : 0; }
static BOOLEAN WdStart(VOID)
{
    if (!El2SlpiRoutes()) return FALSE;
    Wd.Driver = DrvObj; Wd.LogPath = L"\\??\\C:\\op8\\op8slpi-wd.log"; Wd.Tag = 'ipls';
    Wd.Ms = Ms; Wd.Say = Say; Wd.Put = Put; Wd.Beat = SlpiWdBeat; Wd.Sgfsr = SlpiWdSgfsr;
    Wd.Stop = &Stop; Wd.Stage = &Stage; Wd.Err = &Err;
    return Op8WdStart(&Wd);
}

/* returns FALSE only after a failure (PAS shutdown sent, Err 0xE2 / 0xE3): the caller then stops */
static BOOLEAN El2Start(VOID)
{
    ULONG fail = 0, save = 0, cs = 0, err = 0;
    Say("[%6lu ms] el2: init_image, mem_setup, auth_and_reset x0 0 x1 0 -> the hypervisor's post-auth SLPI start (iter34 S1-S27), boot %#llx\n",
        Ms(), El2Boot);
    if (!El2Boot) { Say("[%6lu ms] el2: no boot address: start not done, waiting as before\n", Ms()); LogFlush(); return TRUE; }
    for (ULONG i = 0; i < 8; i++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)El2Win[i].pa;
        El2Va[i] = MmMapIoSpaceEx(pa, El2Win[i].size, PAGE_READWRITE | PAGE_NOCACHE);
        if (!El2Va[i]) { Say("[%6lu ms] el2: map %#llx failed: start not done, waiting as before\n", Ms(), El2Win[i].pa); LogFlush(); return TRUE; }
    }
    Put(L"El2BootAddr", (ULONG)El2Boot);
    /* no release without the firmware's SLPI stream routes and the watchdog armed or joined (header above) */
    if (!WdStart()) { Say("[%6lu ms] el2: watchdog not petted or SLPI routes absent: start not done, waiting as before\n", Ms()); LogSync(); return TRUE; }
    LogSync();
    /* ClockSetup(6), QHEE sub_80063EB8 case 6 */
    if (!El2Cbcr(1, 0x00163008ULL, 0x80107FF6u, TRUE)) { fail = 1; goto out; }   /* S1  GCC SSC */
    if (!El2Cbcr(2, 0x00163004ULL, 0x80100004u, FALSE)) { fail = 2; goto out; }  /* S2  (W, dummy read, poll) */
    if (!El2Cbcr(3, 0x0016300CULL, 0x80100004u, FALSE)) { fail = 3; goto out; }  /* S3 */
    if (!El2Cbcr(4, 0x00163010ULL, 0x80100004u, FALSE)) { fail = 4; goto out; }  /* S4 */
    El2Rmw(5, 0x00163008ULL, 0x80107FF5u, 0);                                    /* S5  HW_CTL (bit 1) and bit 3 off */
    if (!El2Cbcr(6, 0x02B19018ULL, 0x80000006u, TRUE)) { fail = 6; goto out; }   /* S6  SSC CC */
    if (!El2Cbcr(7, 0x02B1901CULL, 0x80000006u, TRUE)) { fail = 7; goto out; }   /* S7  SSC CC */
    __asm__ volatile("dsb sy" ::: "memory");                                    /* S8  DSB, then keep QDSP6SS+0x18 */
    save = R32(0x02400018ULL) & 0xFFFF0002u;
    Say("[%6lu ms] el2 S8  02400018: saved %#010lx\n", Ms(), save); El2Done(8);
    W32(0x0C240008ULL, 0x0018007Du);                                            /* S9  AOSS, written only */
    Say("[%6lu ms] el2 S9  0c240008: wrote 0x0018007d (not read)\n", Ms()); El2Done(9);
    if (!El2SscOnce) {                                                           /* S10 first start since this boot */
        if (!save) {
            (void)R32(0x00163020ULL); W32(0x00163020ULL, 1); KeStallExecutionProcessor(200);
            (void)R32(0x00163020ULL); W32(0x00163020ULL, 0); KeStallExecutionProcessor(200);
        }
        W32(0x0C2D1000ULL, 1); KeStallExecutionProcessor(200);
        W32(0x0C2D1000ULL, 0); KeStallExecutionProcessor(200);
        Say("[%6lu ms] el2 S10 first start: %s0c2d1000 pulse 1 / 200 us / 0 / 200 us\n", Ms(),
            save ? "(saved value not 0: no 00163020 pulse) " : "00163020 pulse 1 / 200 us / 0 / 200 us, ");
    } else Say("[%6lu ms] el2 S10 not the first start: no pulses\n", Ms());
    El2Done(10);
    if (!El2Cbcr(11, 0x02B19018ULL, 0x80000006u, TRUE)) { fail = 11; goto out; } /* S11 = S6 again */
    if (!El2Cbcr(12, 0x02B1901CULL, 0x80000006u, TRUE)) { fail = 12; goto out; } /* S12 = S7 again */
    El2Rmw(13, 0x02400038ULL, 0x80000000u, 1);                                  /* S13 QDSP6SS_XO_CBCR */
    El2Rmw(13, 0x0240003CULL, 0x80000000u, 1);                                  /*     QDSP6SS_SLEEP_CBCR */
    El2Rmw(13, 0x02400020ULL, 0x80000000u, 1);                                  /*     QDSP6SS_CORE_CBCR */
    W32(0x02400018ULL, save);                                                   /*     restore of S8 */
    Say("[%6lu ms] el2 S13 02400018: wrote %#010lx -> %#010lx\n", Ms(), save, R32(0x02400018ULL));
    __asm__ volatile("dsb sy" ::: "memory"); KeStallExecutionProcessor(10); El2Done(14);   /* S14 */
    if (save) { El2Rmw(15, 0x02B1A004ULL, 0x80007FF4u, 1); El2Rmw(15, 0x02B1A00CULL, 0x80000004u, 1); }   /* S15 */
    else { Say("[%6lu ms] el2 S15: saved value 0, skipped as QHEE does\n", Ms()); El2Done(15); }
    El2Rmw(16, 0x02B05014ULL, 0x3u, 0x4u); El2Rmw(16, 0x02B05018ULL, 0x3u, 0x4u); El2Rmw(16, 0x02B05020ULL, 0x3u, 0x4u);  /* S16 */
    {
        ULONG polls = 0, v;
        for (; polls < 1000 && !(R32(0x02B05020ULL) & 1); polls++) KeStallExecutionProcessor(1);
        v = R32(0x02B05020ULL); Put(L"El2SscReady", v);
        Say("[%6lu ms] el2 S16 02b05020 bit 0 %s after %lu polls (%#010lx; a timeout is not an error for QHEE)\n", Ms(),
            (v & 1) ? "set" : "NOT set", polls, v);
    }
    {
        ULONG a = R32(0x0240001CULL), b, c;                                     /* S17 RET_CFG: W (R & 2), W (R & 1) */
        W32(0x0240001CULL, a & 2); b = R32(0x0240001CULL); W32(0x0240001CULL, b & 1); c = R32(0x0240001CULL);
        Say("[%6lu ms] el2 S17 0240001c: %#010lx -> wrote %#010lx -> %#010lx -> wrote %#010lx -> %#010lx\n", Ms(), a, a & 2, b, b & 1, c);
        El2Done(17);
    }
    __asm__ volatile("dsb sy" ::: "memory");                                    /* S18 */
    El2Rmw(18, 0x02B1F01CULL, 0x80000001u, 4);
    El2Rmw(18, 0x02B1F020ULL, 0x80000003u, 4);
    {
        ULONG d = R32(0x02B1F000ULL); W32(0x02B1F000ULL, 0);                    /*     dummy read, then 0 (not read again) */
        Say("[%6lu ms] el2 S18 02b1f000: dummy read %#010lx, wrote 0\n", Ms(), d);
    }
    El2Rmw(19, 0x00163008ULL, 0x80107FF5u, 0x2u);                               /* S19 HW_CTL back on */
    El2SscOnce = 1; El2Done(20);                                                 /* S20 */
    /* ssc_bring_up 0x800512B4 */
    {
        ULONG before = R32(0x02400010ULL), w = (before & 0xF000000Fu) | ((ULONG)(El2Boot >> 8) & 0xFFFFFFu) << 4;
        W32(0x02400010ULL, w);                                                  /* S21 RST_EVB [27:4] = boot[31:8] */
        Say("[%6lu ms] el2 S21 02400010 RST_EVB: %#010lx -> wrote %#010lx -> %#010lx (boot %#llx)\n", Ms(), before, w,
            R32(0x02400010ULL), El2Boot); El2Done(21);
    }
    El2Rmw(22, 0x02B0B000ULL, ~1u, 0);                                          /* S22 EVB_SEL bit 0 cleared */
    __asm__ volatile("dsb sy" ::: "memory"); El2Done(23);                       /* S23 */
    {
        /* S24: TZ restore_sec_cfg(device 0x1C = SSC, spare 0): x0 0x42000C02, x1 0x2 (two value arguments), x2 0x1C, x3 0 */
        Say("[%6lu ms] el2 S24 SCM restore_sec_cfg(0x1c, 0): calling (x0 0x42000c02 x1 0x2 x2 0x1c x3 0)\n", Ms());
        LogSync();
        SCM_RES r = ScmCall(0x0C, 0x02, 0x2, 0x1C, 0, 0);
        Put(L"El2RestoreX0", (ULONG)r.a0);
        Say("[%6lu ms] el2 S24 SCM restore_sec_cfg: x0 %#llx x1 %#llx x2 %#llx x3 %#llx\n", Ms(), r.a0, r.a1, r.a2, r.a3);
        if (r.a0) { fail = 24; err = 0xE3; goto out; }                          /* QHEE: "SLPI xPU setup failed" */
        El2Done(24);
    }
    /* ClockEnable(6), QHEE sub_80064B7C case 6 */
    cs = R32(0x02400400ULL);                                                    /* S25 dummy read, then CORE_START */
    W32(0x02400400ULL, 1); El2Done(25);
    W32(0x02400404ULL, 1); El2Done(26);                                         /* S26 BOOT_CMD */
    {
        LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f), t1; ULONG polls = 0, v = R32(0x02400408ULL), us;
        while (!(v & 1) && polls < 200000) {                                    /* S27 BOOT_STATUS, ~1 s */
            KeStallExecutionProcessor(5); v = R32(0x02400408ULL); polls++;
            t1 = KeQueryPerformanceCounter(NULL);
            if ((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart >= 1000000) break;
        }
        t1 = KeQueryPerformanceCounter(NULL); us = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
        KeStallExecutionProcessor(5); El2Done(27);
        Put(L"El2BootStatus", v); Put(L"El2BootUs", us);
        Say("[%6lu ms] el2 S25-S27 CORE_START (read %#lx) = 1, BOOT_CMD = 1 -> BOOT_STATUS %#010lx bit 0 %s after %lu us (%lu polls)\n",
            Ms(), cs, v, (v & 1) ? "SET" : "not set", us, polls);
    }
out:
    Put(L"El2Step", El2Step);
    if (fail) {
        Put(L"El2Fail", fail);
        if (!err) {
            err = 0xE2;
            Say("[%6lu ms] el2: clock of step S%lu did not come on: stop, PAS shutdown as QHEE does (clocks left as they are)\n", Ms(), fail);
        } else Say("[%6lu ms] el2: restore_sec_cfg failed (QHEE: \"SLPI xPU setup failed\"): stop, PAS shutdown as QHEE does\n", Ms());
        SCM_RES r = Pas(6, 1, PAS_SLPI, 0, 0, "shutdown");
        Put(L"El2ShutdownX0", (ULONG)r.a0);
        Fail(err);
        LogSync();
        return FALSE;
    }
    LogSync();
    return TRUE;
}
