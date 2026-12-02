/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 adaptation. Derived from instantnoodle-xnu hk_adsp.c.
 * Modified 2026-12-02 for board-bounded firmware, translated DMA and the synchronous endpoint contract.
 * See NOTICE.md and LICENSE-APSL-2.0.txt.
 */
/* op8adsp: ADSP start (op8slpi boot.inc with the ADSP's numbers). Stage values (REG_DWORD Stage): 10 firmware,
   11 votes, 13 init_image, 14 mem_setup, 15 copied, 16 SMP2P published, 18 auth_and_reset ok, 19 READY.
   Err = the failing stage's code (0x19: the ADSP reported a fatal error, 0x18: no READY in 10 s). */

static volatile UCHAR *Aoss, *Ipcc, *Rsc, *Mutex;
static PVOID PasMetadata;
static SIZE_T PasMetadataBytes;
static BOOLEAN OwnPas;
static VOID ReleaseDeviceMemory(VOID);
static HANDLE Worker; static volatile LONG Stop;
static ULONG Stage, Err, Mode, LoadState;

static VOID StageIs(ULONG s) { Stage = s; Put(L"Stage", s); Say("[%6lu ms] stage %lu\n", Ms(), s); LogFlush(); }
static VOID Fail(ULONG e) { Err = e; Put(L"Err", e); Say("[%6lu ms] FAILED err %#lx\n", Ms(), e); LogFlush(); }
static VOID IpccSend(ULONG client, ULONG sig) { Wr(Ipcc, 0x0c, client << 16 | sig); }

/* ---- SCM (op8pil's calling sequence, qcom_scm-smc.c) ---- */
typedef struct { UINT64 a0, a1, a2, a3; } SCM_RES;
static __declspec(noinline) SCM_RES ScmRaw(UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 *x6io)
{
    register UINT64 r0 __asm__("x0") = x0;
    register UINT64 r1 __asm__("x1") = x1;
    register UINT64 r2 __asm__("x2") = x2;
    register UINT64 r3 __asm__("x3") = x3;
    register UINT64 r4 __asm__("x4") = x4;
    register UINT64 r5 __asm__("x5") = 0;
    register UINT64 r6 __asm__("x6") = *x6io;
    register UINT64 r7 __asm__("x7") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    *x6io = r6;
    SCM_RES r = {r0, r1, r2, r3};
    return r;
}
static SCM_RES ScmCall(UINT32 svc, UINT32 cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2)
{
    const UINT64 fn = 0x42000000ULL | ((UINT64)(svc & 0xff) << 8) | (cmd & 0xff);
    SCM_RES r;
    for (ULONG busy = 0;; ++busy) {
        UINT64 id = fn, x6 = 0;
        for (ULONG spins = 0;; ++spins) {
            r = ScmRaw(id, arginfo, a0, a1, a2, &x6);
            if (r.a0 != 1 || spins > 100000) break;   /* QCOM_SCM_INTERRUPTED: resume with x0 = 1 and TZ's x6 */
            id = 1;
        }
        if ((INT64)r.a0 != -12 || busy >= 20) break;   /* QCOM_SCM_V2_EBUSY */
        LARGE_INTEGER delay; delay.QuadPart = -30 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return r;
}
static SCM_RES Pas(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what)
{
    Say("[%6lu ms] PAS %s: calling\n", Ms(), what);
    SCM_RES r = ScmCall(2, cmd, arginfo, a0, a1, a2);
    Say("[%6lu ms] PAS %s: x0 %#llx x1 %#llx\n", Ms(), what, r.a0, r.a1);
    return r;
}

/* ---- firmware: system drivers / op8adsp\adsp.mdt + adsp.bNN ---- */
typedef struct { PUCHAR data; ULONG size; } BLOB;
static BOOLEAN ReadAll(PCWSTR path, BLOB *b, ULONG limit)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; FILE_STANDARD_INFORMATION fi;
    b->data = NULL; b->size = 0;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) return FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)limit &&
        (b->data = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'psda')) != NULL) {
        b->size = (ULONG)fi.EndOfFile.QuadPart;
        if (!NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &io, b->data, b->size, NULL, NULL)) || io.Information != b->size) {
            ExFreePool(b->data); b->data = NULL; b->size = 0;
        }
    }
    ZwClose(h);
    return b->data != NULL;
}

#define MAXSEG 48
static BLOB Mdt, Seg[MAXSEG];
static struct { ULONG at, file, mem; LONG blob; } Load[MAXSEG];
static ULONG Loads;

static BOOLEAN Firmware(VOID)
{
    ULONG lowest = ~0u, highest = 0, base = (ULONG)ADSP_MEM, hashes = 0, count;
    if (!ReadAll(L"\\SystemRoot\\System32\\drivers\\op8adsp\\adsp.mdt", &Mdt, PAGE_SIZE * 4)) { Say("adsp.mdt not readable\n"); return FALSE; }
    const UCHAR *h = Mdt.data;
    count = Mdt.size >= 116 ? (ULONG)(h[44] | h[45] << 8) : 0;
    if (Mdt.size < 116 || h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
        52 + 32 * count > Mdt.size || Mdt.size > PAGE_SIZE * 4) { Say("adsp.mdt: not an ELF32 header (%lu segments)\n", count); return FALSE; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);   /* type offset vaddr paddr filesz memsz flags align */
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (ph[0] == 1 && !hash && ph[5] && (ph[6] >> 27 & 1) && ph[3] < lowest) lowest = ph[3];
    }
    if (lowest != ~0u) { Say("relocatable, linked at %#lx, placed at %#llx\n", lowest, ADSP_MEM); base = lowest; lowest = ~0u; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (hash) hashes = ph[4];
        if (ph[0] != 1 || hash || !ph[5]) continue;
        if (ph[3] < base || ph[4] > ph[5] || (ULONGLONG)ph[3] + ph[5] > (ULONGLONG)base + ADSP_MEM_SIZE) {
            Say("segment %lu (%#lx + %#lx) outside the region\n", i, ph[3], ph[5]); return FALSE;
        }
        Load[Loads].at = ph[3] - base; Load[Loads].file = ph[4]; Load[Loads].mem = ph[5]; Load[Loads].blob = -1;
        if (ph[4]) {
            WCHAR path[128];
            RtlStringCbPrintfW(path, sizeof(path), L"\\SystemRoot\\System32\\drivers\\op8adsp\\adsp.b%02lu", i);
            if (!ReadAll(path, &Seg[i], ph[4]) || Seg[i].size != ph[4]) {
                Say("adsp.b%02lu: missing or %lu bytes, the header says %lu\n", i, Seg[i].size, ph[4]); return FALSE;
            }
            Load[Loads].blob = (LONG)i;
        }
        if (ph[3] < lowest) lowest = ph[3];
        if (ph[3] + ph[5] > highest) highest = ph[3] + ph[5];
        Loads++;
    }
    ULONG size = ((highest + 0xfff) & ~0xfffu) - base;
    Say("image: %lu segments to load, header %lu bytes (%lu of hashes), spans %#lx of %#llx\n", Loads, Mdt.size, hashes, size,
        ADSP_MEM_SIZE);
    if (!Loads || lowest != base || 52 + 32 * count + hashes != Mdt.size || size != ADSP_MEM_SIZE) {
        Say("not what TrustZone takes\n"); return FALSE;
    }
    return TRUE;
}
static VOID FirmwareFree(VOID)
{
    if (Mdt.data) ExFreePool(Mdt.data);
    for (ULONG i = 0; i < MAXSEG; i++) if (Seg[i].data) ExFreePool(Seg[i].data);
    RtlZeroMemory(&Mdt, sizeof(Mdt)); RtlZeroMemory(Seg, sizeof(Seg));
}

/* ---- RPMh: one AMC request on DRV2 TCS 2 (qcpep owns TCS 0/1) ---- */
#define TCS_FREE        2u
static BOOLEAN RpmhVote(const ULONG *addr, const ULONG *val, ULONG n)
{
    const ULONG b = 0xd00 + 0x2a0 * TCS_FREE, mask = (1u << n) - 1;
    for (ULONG wait = 0; wait < 200 && (Rd(Rsc, b + 0x18) != 1 || Rd(Rsc, b + 0x1c) != 0); wait++) Sleep(1000);
    if (Rd(Rsc, b + 0x18) != 1 || Rd(Rsc, b + 0x1c) != 0 || (Rd(Rsc, 0xd00) >> TCS_FREE & 1)) {
        Say("tcs %lu not idle (status %#lx enable %#lx irq_en %#lx)\n", TCS_FREE, Rd(Rsc, b + 0x18), Rd(Rsc, b + 0x1c), Rd(Rsc, 0xd00));
        return FALSE;
    }
    for (ULONG i = 0; i < n; i++) {
        Wr(Rsc, b + 0x30 + 20 * i, 8 | 1u << 8 | 1u << 16);   /* length 8, response required, write */
        Wr(Rsc, b + 0x34 + 20 * i, addr[i]);
        Wr(Rsc, b + 0x38 + 20 * i, val[i]);
    }
    Wr(Rsc, b + 0x10, mask);
    Wr(Rsc, b + 0x1c, mask);
    ULONG c = Rd(Rsc, b + 0x14);
    c &= ~(1u << 24); Wr(Rsc, b + 0x14, c);
    c &= ~(1u << 16); Wr(Rsc, b + 0x14, c);
    Wr(Rsc, b + 0x14, 1u << 16);
    Wr(Rsc, b + 0x14, 1u << 16 | 1u << 24);
    BOOLEAN done = FALSE;
    for (ULONG t = 0; t < 2000 && !done; t++) {
        done = TRUE;
        for (ULONG i = 0; i < n; i++) done &= (Rd(Rsc, b + 0x3c + 20 * i) >> 16 & 1) != 0;
        if (!done) KeStallExecutionProcessor(50);
    }
    for (ULONG i = 0; i < n; i++)
        Say("  vote %05lx = %lu: cmd status %#lx\n", addr[i], val[i], Rd(Rsc, b + 0x3c + 20 * i));
    if (Rd(Rsc, 0xd04) >> TCS_FREE & 1) Wr(Rsc, 0xd08, 1u << TCS_FREE);
    if (done) {
        Wr(Rsc, b + 0x1c, 0);
        c = Rd(Rsc, b + 0x14) & ~(1u << 24); Wr(Rsc, b + 0x14, c);
        c &= ~(1u << 16); Wr(Rsc, b + 0x14, c);
    }
    return done;
}
static BOOLEAN HoldCxMx(VOID)
{
    PVOID dbm = (PVOID)Map(CMDDB_PHYS, CMDDB_SIZE); ULONG lv = 0, a[2] = {0}, v[2] = {0};
    if (!dbm) return FALSE;
    static const PCSTR nm[2] = { "cx.lvl", "mx.lvl" };
    for (ULONG k = 0; k < 2; k++) {
        RtlZeroMemory(ArcLv, sizeof(ArcLv));
        a[k] = CmdDbAddr((volatile UCHAR *)dbm, nm[k], &lv);
        for (ULONG j = 0; j < lv && j < 16; j++) if (ArcLv[j] && ArcLv[j] <= 256) v[k] = j;
        if (!a[k] || !v[k] || ArcLv[v[k]] < 128) { MmUnmapIoSpace(dbm, CMDDB_SIZE); return FALSE; }
    }
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    Say("[%6lu ms] RPMh: holding cx %lu mx %lu on TCS %lu\n", Ms(), v[0], v[1], TCS_FREE);
    return RpmhVote(a, v, 2);
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->ADSP partition) ---- */
static ULONG Part, PartSize;
static BOOLEAN ItemMake(USHORT item, ULONG bytes)
{
    const ULONG isz = (bytes + 7) & ~7u, need = 16 + isz;
    ULONG owner = ~0u; BOOLEAN made = FALSE;
    for (ULONG until = Ms() + 1000; Ms() < until;) { Wr(Mutex, 0, 1); if ((owner = Rd(Mutex, 0)) == 1) break; Sleep(500); }
    if (owner != 1) { Say("smem lock held by %lu\n", owner); return FALSE; }
    ULONG freeU = S32(Part + 12), freeC = S32(Part + 16), at = 32;
    while (at < freeU) {
        if (S16(Part + at) != 0xa5a5 || S16(Part + at + 2) == item) break;
        at += 16 + S16(Part + at + 10) + S32(Part + at + 4);
    }
    if (at == freeU && at + need <= freeC) {
        for (ULONG o = 0; o < isz; o += 4) SW(Part + at + 16 + o, 0);
        SW(Part + at, 0xa5a5 | (ULONG)item << 16); SW(Part + at + 4, isz); SW(Part + at + 8, isz - bytes); SW(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        SW(Part + 12, at + need);
        made = TRUE;
    } else Say("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P: ours 429 (master-kernel), the ADSP's 443 (slave-kernel) ---- */
static ULONG Ours, Theirs;
static BOOLEAN Agreed, AckFeature, Acked;
static ULONG EntryValue(ULONG at, PCSTR name)
{
    for (ULONG i = 0; i < S16(at + 14) && i < 16; i++) {
        ULONG e = at + 20 + 20 * i, k = 0;
        for (; k < 16 && name[k]; k++) if ((CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8)) != name[k]) break;
        if (k < 16 && !name[k] && !(CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8))) return S32(e + 16);
    }
    return ~0u;
}
static BOOLEAN Smp2pPublish(VOID)
{
    ULONG b = 0;
    if (ItemFind(Part, PartSize, SMP2P_OURS, &b) || !ItemMake(SMP2P_OURS, 340)) return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, SMP2P_OURS, &b)) || b < 340) return FALSE;
    for (ULONG o = 0; o < 340; o += 4) SW(Ours + o, 0);
    SW(Ours, 0x504d5324);
    SW(Ours + 8, 0 | (ULONG)HOST_ADSP << 16);
    SW(Ours + 20, 'tsam'); SW(Ours + 24, 'k-re'); SW(Ours + 28, 'enre'); SW(Ours + 32, 'l');   /* "master-kernel" */
    SW(Ours + 12, 16 | 1u << 16);
    SW(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    SW(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    Say("our SMP2P item %u at %#lx: master-kernel = %#lx\n", SMP2P_OURS, Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}
static VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) != 0) Say("[%6lu ms] ADSP's SMP2P item %u appeared\n", Ms(), SMP2P_THEIRS);
    if (!Theirs || S32(Theirs) != 0x504d5324) return;
    ULONG tv = S32(Theirs + 4), ov = S32(Ours + 4);
    if (!Agreed) {
        if ((tv & 0xff) != (ov & 0xff)) return;
        ULONG f = (ov >> 8) & (tv >> 8);
        if (f != ov >> 8) SW(Ours + 4, f << 8 | (ov & 0xff));
        AckFeature = (f & 1) != 0; Agreed = TRUE;
        Say("[%6lu ms] SMP2P agreed: version %lu features %#lx\n", Ms(), ov & 0xff, f);
    }
    if (AckFeature && ((S32(Theirs + 16) & 1) != 0) != Acked) {
        Acked = !Acked;
        SW(Ours + 16, (S32(Ours + 16) & ~2u) | (Acked ? 2u : 0));
        __asm__ volatile("dsb sy" ::: "memory");
        IpccSend(IPCC_LPASS, SIG_SMP2P);
        Say("[%6lu ms] ADSP restart flag %#lx answered\n", Ms(), S32(Theirs + 16));
    }
}
static VOID CrashReason(VOID)
{
    ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), b = 0, at = g ? ItemFind(g, gsize, CRASH_ITEM, &b) : 0;
    if (!at || !b) return;
    CHAR txt[121] = {0};
    for (ULONG i = 0; i < 120 && i < b; i++) txt[i] = (CHAR)(S32((at + i) & ~3u) >> (((at + i) & 3) * 8));
    if (txt[0]) Say("  ADSP crash reason (item %u): \"%s\"\n", CRASH_ITEM, txt);
}

static VOID AprLink(VOID);
static VOID Serve(VOID);
static ULONG AdspReady;
static VOID Watch(ULONG ms)
{
    ULONG last = ~0u;
    for (ULONG until = Ms() + ms, beat = 0; Ms() < until && !Stop;) {
        ULONG st = Theirs ? EntryValue(Theirs, "slave-kernel") : ~0u;
        if (Ms() >= beat || st != last) {
            Say("[%6lu ms] watch: slave-kernel %#lx flags %#lx free_uncached %#lx\n", Ms(), st, Theirs ? S32(Theirs + 16) : 0, S32(Part + 12));
            CrashReason();
            last = st; beat = Ms() + 5000;
        }
        Smp2pListen();
        Sleep(20000);
    }
    Say("[%6lu ms] watch: done\n", Ms());
    LogFlush();
}

static VOID Boot(VOID)
{
    ULONG b = 0;
    T0 = KeQueryInterruptTime();
    Say("op8adsp boot (mode %lu)\n", Mode);
    BOOLEAN inRam = InRam(ADSP_MEM, ADSP_MEM_SIZE);
    Put(L"AdspInRam", inRam);
    Aoss = MapRw(AOSS_PHYS, 0x1000); Ipcc = MapRw(IPCC_PHYS, 0x1000); Rsc = MapRw(RSC_PHYS, 0x10000);
    Mutex = MapRw(MUTEX_PHYS, 0x1000); Smem = MapRw(SMEM_PHYS, SMEM_SIZE);
    if (!Aoss || !Ipcc || !Rsc || !Mutex || !Smem || inRam || InRam(SMEM_PHYS, SMEM_SIZE)) { Fail(1); return; }
    Part = PartFind(0, HOST_ADSP, &PartSize);
    if (!Part || S32(Part) != 0x54525024 || S32(Part + 12) != 32 || ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) {
        Say("preflight: APSS<->ADSP partition %#lx size %#lx free_uncached %#lx: not the empty cold one\n", Part, PartSize,
            Part ? S32(Part + 12) : 0);
        if (Part) PartList(Part, PartSize, "APSS<->ADSP");
        Fail(2); return;
    }
    Say("APSS<->ADSP partition %#lx size %#lx (empty)\n", Part, PartSize);
    if (!Firmware()) { Fail(10); return; }
    StageIs(10);

    static const ULONG va[2] = { 0x30030, 0x30040 }, vv[2] = { 6, 4 };   /* lcx.lvl, lmx.lvl: highest levels */
    PVOID dbm = (PVOID)Map(CMDDB_PHYS, CMDDB_SIZE); ULONG lv = 0;
    if (!dbm) { Fail(11); return; }
    ULONG la = CmdDbAddr((volatile UCHAR *)dbm, "lcx.lvl", &lv), ma;
    ULONG ll = lv; ma = CmdDbAddr((volatile UCHAR *)dbm, "lmx.lvl", &lv);
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    if (la != va[0] || ma != va[1] || ll != 7 || lv != 5) { Say("cmd-db differs from the survey\n"); Fail(11); return; }
    Say("[%6lu ms] RPMh: voting lcx %lu lmx %lu on TCS %lu\n", Ms(), vv[0], vv[1], TCS_FREE);
    if (!RpmhVote(va, vv, 2)) { Fail(11); return; }
    if (!HoldCxMx()) { Fail(11); return; }
    StageIs(11);
    if (LoadState) Say("LoadState is set, but this driver never sends AOP load_state\n");

    PHYSICAL_ADDRESS lo = {0}, hi, bd = {0}; hi.QuadPart = 0xffffffffLL;
    PasMetadataBytes = Mdt.size;
    PVOID meta = PasMetadata = MmAllocateContiguousMemorySpecifyCache(PasMetadataBytes, lo, hi, bd, MmNonCached);
    if (!meta) { Fail(13); return; }
    RtlCopyMemory(meta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    ULONG64 metaPa = (ULONG64)MmGetPhysicalAddress(meta).QuadPart;
    SCM_RES r = Pas(1, 0x82, PAS_ADSP, metaPa, 0, "init_image");
    if (r.a0 || r.a1) { Fail(13); return; }
    OwnPas = TRUE;
    StageIs(13);
    r = Pas(2, 3, PAS_ADSP, ADSP_MEM, ADSP_MEM_SIZE, "mem_setup");
    if (r.a0 || r.a1) { Fail(14); return; }
    StageIs(14);

    PHYSICAL_ADDRESS rp; rp.QuadPart = (LONGLONG)ADSP_MEM;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)ADSP_MEM_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!dst) { Fail(15); return; }
    ULONG wrong = 0, written = 0;
    for (ULONG s = 0; s < Loads; s++) {
        PUCHAR to = dst + Load[s].at;
        if (Load[s].blob >= 0) RtlCopyMemory(to, Seg[Load[s].blob].data, Load[s].file);
        RtlZeroMemory(to + Load[s].file, Load[s].mem - Load[s].file);
        written += Load[s].file;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    for (ULONG s = 0; s < Loads; s++)
        if (Load[s].blob >= 0 && RtlCompareMemory(dst + Load[s].at, Seg[Load[s].blob].data, Load[s].file) != Load[s].file) wrong++;
    MmUnmapIoSpace(dst, (SIZE_T)ADSP_MEM_SIZE);
    Say("copied %lu bytes in %lu segments, %lu segments read back wrong\n", written, Loads, wrong);
    FirmwareFree();
    if (wrong) { Fail(15); return; }
    StageIs(15);

    if (!Smp2pPublish()) { Fail(16); return; }
    IpccSend(IPCC_LPASS, SIG_SMP2P);
    StageIs(16);

    r = Pas(5, 1, PAS_ADSP, 0, 0, "auth_and_reset");
    if (r.a0 || r.a1) { Fail(18); return; }
    StageIs(18);

    ULONG state = ~0u, last = ~0u, beat = Ms();
    for (ULONG until = Ms() + 10000; Ms() < until && !Stop;) {
        if (Ms() >= beat) {
            Say("[%6lu ms] beat: %u %#lx state %#lx ipcc %#lx\n", Ms(), SMP2P_THEIRS, Theirs,
                Theirs ? EntryValue(Theirs, "slave-kernel") : 0, Rd(Ipcc, 0x10));
            CrashReason();
            beat = Ms() + 250;
        }
        Smp2pListen();
        if (Theirs) {
            state = EntryValue(Theirs, "slave-kernel");
            if (state != last) { Say("[%6lu ms] slave-kernel = %#lx\n", Ms(), state); last = state; }
            if (state != ~0u && (state & 1)) { Fail(0x19); break; }
            if (Agreed && state != ~0u && (state & 2)) { StageIs(19); break; }
        }
        Sleep(200);
    }
    if (Stage != 19 && !Err) Fail(0x18);
    if (Theirs) ShowSmp2p(Theirs, "ADSP's (443)");
    PartList(Part, PartSize, "APSS<->ADSP after");
    CrashReason();
    Put(L"AdspState", state);
    LogFlush();
    if (Mode >= 2 && Stage == 19) AprLink();
    if (Mode == 3 && AdspReady == 1 && !Err) Serve();
    else if (Stage >= 19) Watch(60000);
}

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
static VOID Run(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); Boot(); FirmwareFree(); LogFlush(); PsTerminateSystemThread(STATUS_SUCCESS); }

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    InterlockedExchange(&Stop, 1);
    if (Worker) { ZwWaitForSingleObject(Worker, FALSE, NULL); ZwClose(Worker); }
    /* Quiesce the DSP before returning memory to the OS. On failure a DMA
       buffer may still be live; retain its owner/file reference until reboot. */
    BOOLEAN quiesced = TRUE;
    if (OwnPas) {
        SCM_RES r = Pas(6, 1, PAS_ADSP, 0, 0, "shutdown");
        quiesced = (r.a0 == 0 && r.a1 == 0);
    }
    ReleaseDeviceMemory();
    if (quiesced) {
        if (PasMetadata) {
            MmFreeContiguousMemorySpecifyCache(PasMetadata, PasMetadataBytes, MmNonCached);
            PasMetadata = NULL;
        }
        AudioDmaClose();
    } else {
        Say("op8adsp: shutdown unconfirmed; retention until board reset required\n");
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    ULONG mode = 0, d0 = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    static WCHAR keybuf[256]; static UNICODE_STRING key;   /* the path is freed once DriverEntry returns */
    if (registry->Length >= sizeof(keybuf)) return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(keybuf, registry->Buffer, registry->Length); keybuf[registry->Length / 2] = 0;
    key.Buffer = keybuf; key.Length = registry->Length; key.MaximumLength = sizeof(keybuf);
    ServiceKey = &key;
    driver->DriverUnload = Unload;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD | (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT); q[0].DefaultData = &d0; q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    KeInitializeMutex(&EndpointLock, 0);
    Put(L"Stage", 0); Put(L"Err", 0);
    if (mode < 1 || mode > 3) { Say("op8adsp: Mode %lu does nothing (1 boot, 2 boot + APR, 3 boot + APR + commands)\n", mode); LogFlush(); return STATUS_SUCCESS; }
    /* Identify the project's firmware table, without using its physical pointer. */
    UCHAR boardTable[44]; ULONG boardLength = 0;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', boardTable, sizeof(boardTable), &boardLength)) ||
        boardLength != sizeof(boardTable) || RtlCompareMemory(boardTable, "OP8H", 4) != 4)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (mode == 3) {
        NTSTATUS ds = AudioDmaOpen();
        Put(L"DmaStatus", (ULONG)ds);
        if (!NT_SUCCESS(ds)) return ds;
    }
    Mode = mode;
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, Run, NULL);
    if (!NT_SUCCESS(st)) AudioDmaClose();
    return st;
}
