/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* op8adsp: ADSP start (op8slpi boot.inc with the ADSP's numbers). Stage values (REG_DWORD Stage): 10 firmware,
   11 votes, 13 init_image, 14 mem_setup, 15 copied, 16 SMP2P published, 18 auth_and_reset ok, 19 READY.
   Err = the failing stage's code (0x19: the ADSP reported a fatal error, 0x18: no READY in 10 s).
   12-11 (iteration 35, EL2 only): Err 0xE2 = a clock of the hypervisor's post-authentication ADSP
   start (El2Start below) did not come on; PAS shutdown was sent as QHEE does. New REG_DWORD values: El2Path (1 = the
   ACPI table QHE2 says our firmware owns EL2, so this driver does QHEE's start), QheCurrentEl (QHE2 +32, 0 = no
   usable table), El2BootAddr, El2Step (last step done, 1..22 = iter34 A1..A22), El2Fail (failing step), El2Q6Ready
   (0x03555020 after its poll), El2BootStatus (0x03000408 after its poll), El2BootUs, El2ShutdownX0.
   12-11 (iteration 36, EL2 only): before the first LPASS write El2Start arms the APSS watchdog and starts its petting
   thread (WdStart below; the start is not done without it, nor without the firmware's SMMU entry for SID 0x1800).
   New REG_DWORD values: WdArmed (1 armed, 0 not), WdBank (bank of the firmware's SID 0x1800 entry), WdBeat (beats so
   far), WdSgfsr (sGFSR at the last beat), WdPets, WdStale (beats with no pet because the liveness check failed),
   WdWhy (why the thread turned the watchdog off: 1 its 12 minutes were over, 2 driver unload), WdOffMs (when).
   Beat log C:\op8\op8adsp-wd.log (one line per beat, written through to disk).
   12-11 (iteration 38, EL2 only): the watchdog code (arm, petting thread, off) moved to ../common/op8wd.h, shared with
   op8slpi's EL2 start. Whichever driver releases its DSP first arms the watchdog (only when WDT_EN reads 0); a driver
   that finds it enabled joins: it pets it as well and never turns it off; only the arming driver turns it off at the
   end of its 12-minute window. With op8qrtr starting op8adsp after op8slpi's stage 21, op8adsp normally joins.
   New REG_DWORD WdOwner (1 armed by op8adsp, 2 joined); WdArmed is 1 while op8adsp pets an enabled watchdog; each beat
   line ends with "| wd EN <WDT_EN>". Everything else in this file is as in iteration 37. */

static volatile UCHAR *Aoss, *Ipcc, *Rsc, *Mutex;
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

/* ---- firmware: C:\op8\adsp\adsp.mdt + adsp.bNN ---- */
typedef struct { PUCHAR data; ULONG size; } BLOB;
static BOOLEAN ReadAll(PCWSTR path, BLOB *b)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; FILE_STANDARD_INFORMATION fi;
    b->data = NULL; b->size = 0;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) return FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)ADSP_MEM_SIZE &&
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
    if (!ReadAll(L"\\??\\C:\\op8\\adsp\\adsp.mdt", &Mdt)) { Say("adsp.mdt not readable\n"); return FALSE; }
    const UCHAR *h = Mdt.data;
    count = Mdt.size >= 116 ? (ULONG)(h[44] | h[45] << 8) : 0;
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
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
            WCHAR path[64];
            RtlStringCbPrintfW(path, sizeof(path), L"\\??\\C:\\op8\\adsp\\adsp.b%02lu", i);
            if (!ReadAll(path, &Seg[i]) || Seg[i].size != ph[4]) {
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

/* ---- EL2 only: the hypervisor's post-authentication ADSP start (iteration 35, 12-11) ----
   On this phone TrustZone's PAS auth_and_reset only AUTHENTICATES the ADSP image: PAS 1 has no TZ bring-up hook
   . Under the Qualcomm hypervisor (QHEE 5.8-00274 = the phone's hyp_a)
   the SMC is trapped, TZ authenticates, and then QHEE's lpass_bring_up (0x8004F200) takes the Q6 out of reset with
   plain register writes (steps A1-A22). When our UEFI owns EL2 there is no QHEE,
   nobody does that step, and the ADSP stays in reset (iterations 27/32: stage 18, err 0x18, no SMMU traffic).
   El2Start replaces ONLY that post-authentication step, and only when the ACPI table QHE2 (installed by our firmware,
   Mu-Silicium Op8Pkg Op8El2Dxe/Qhe2.c) says the firmware ran at EL2. TrustZone still authenticates the unmodified
   vendor image first: El2Start runs only after auth_and_reset returned x0 = 0 and x1 = 0, and no TZ step is skipped,
   changed or faked. The Q6 part (XO/SLEEP/CORE CBCRs, RST_EVB = boot >> 4 in [27:4], EVB_SEL bit 0 cleared,
   CORE_START, BOOT_CMD, BOOT_STATUS bit 0) is what Linux drivers/remoteproc/qcom_q6v5_adsp.c adsp_start() does itself
   for the non-PAS LPASS (sc7280 adsp-pil, same 0x03000000 / 0x0355B000 addresses). QHEE's memory hand-offs
   (VMIDs 3 -> 4 -> 6/0x16), its state machine and the SHM bridge are hypervisor bookkeeping (there is no stage 2
   here) and are not repeated (iter34 notes section 5). Order, masks, polls and timeouts follow the iter34 table;
   QHEE's delay(n) (n us on the 19.2 MHz counter) is KeStallExecutionProcessor(n). Extra reads are only readbacks of
   registers the sequence itself reads (for the log); CORE_START is read once as QHEE does, BOOT_CMD never.
   At EL1 (no QHE2, a QHE2 that does not say EL2, or any read problem) nothing here runs: the hypervisor does it. */
#define QHE2_EL2        0x8u      /* QHE2 +32 = CurrentEL as read by the firmware: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
static ULONG El2Path, QheEl;
static ULONG64 El2Boot;

static ULONG QheCurrentEl(VOID)
{
    UCHAR small[64]; PUCHAR t = small; ULONG length = 0, el = 0;
    NTSTATUS s = ExGetSystemFirmwareTable('ACPI', '2EHQ', small, sizeof(small), &length);
    if (s == STATUS_BUFFER_TOO_SMALL && length > sizeof(small) && length <= 0x10000) {
        t = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, 'psda');
        if (!t) { Say("QHE2: no memory for %lu bytes -> EL1 path\n", length); return 0; }
        s = ExGetSystemFirmwareTable('ACPI', '2EHQ', t, length, &length);
    }
    if (!NT_SUCCESS(s) || length < 36) {
        Say("QHE2: not present (status %#lx, %lu bytes) -> EL1 path (the hypervisor starts the ADSP)\n", (ULONG)s, length);
    } else {
        UCHAR sum = 0; ULONG declared, creator, cel;
        for (ULONG i = 0; i < length; i++) sum = (UCHAR)(sum + t[i]);
        RtlCopyMemory(&declared, t + 4, 4); RtlCopyMemory(&creator, t + 28, 4); RtlCopyMemory(&cel, t + 32, 4);
        BOOLEAN ours = t[0] == 'Q' && t[1] == 'H' && t[2] == 'E' && t[3] == '2' && declared == length && !sum &&
                       RtlCompareMemory(t + 16, "QHEEEL2D", 8) == 8 && creator == 0x45454851u;   /* 'QHEE' */
        Say("QHE2: %lu bytes, length field %lu, checksum %s, table id %s, CurrentEL field %#lx -> %s\n", length, declared,
            sum ? "BAD" : "ok", ours ? "QHEEEL2D/QHEE" : "unexpected", cel,
            ours && cel == QHE2_EL2 ? "EL2 path (no hypervisor: this driver does its post-auth ADSP start)" : "EL1 path");
        if (ours) el = cel;
    }
    if (t != small) ExFreePool(t);
    return el;
}

/* boot address exactly as QHEE computes it (iter34 section 2): e_entry + (mem_setup start - lowest p_paddr, 4K down),
   over PT_LOAD headers that are not 0x100000-flagged, not the hash segment ((flags & 0x7000000) == 0x2000000) and
   whose (flags >> 21) & 7 is not 3 or 4. For the Mac copies of adsp.mdt that is the carveout base 0x91B00000. */
static VOID El2BootAddress(VOID)
{
    const UCHAR *h = Mdt.data; ULONG entry, phoff, lowest = ~0u, count = (ULONG)(h[44] | h[45] << 8);
    RtlCopyMemory(&entry, h + 24, 4); RtlCopyMemory(&phoff, h + 28, 4);
    El2Boot = 0;
    if (phoff != 52 || 52 + 32 * count > Mdt.size) { Say("el2: adsp.mdt program headers at %lu: no boot address\n", phoff); return; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i), f = ph[6], seg = f >> 21 & 7;
        if (ph[0] != 1 || (f & 0x100000) || (f & 0x7000000) == 0x2000000 || seg == 3 || seg == 4) continue;
        if (ph[3] < lowest) lowest = ph[3];
    }
    if (lowest == ~0u) { Say("el2: no loadable segment: no boot address\n"); return; }
    lowest &= ~0xfffu;
    ULONG64 boot = (ULONG64)entry + ADSP_MEM - lowest;
    Say("el2: boot address = e_entry %#lx + (mem_setup %#llx - lowest paddr %#lx) = %#llx (carveout %#llx + %#llx)%s\n",
        entry, ADSP_MEM, lowest, boot, ADSP_MEM, ADSP_MEM_SIZE, boot == ADSP_MEM ? ", the carveout base" : "");
    if (boot < ADSP_MEM || boot >= ADSP_MEM + ADSP_MEM_SIZE) { Say("el2: boot address outside the carveout: not used\n"); return; }
    El2Boot = boot;
}

/* LPASS register windows (physical; QHEE maps 0x20000-0x1D000000 VA = PA, so its addresses are physical) */
static const struct { ULONG64 pa; ULONG size; } El2Win[5] = {
    { 0x03C04000ULL, 0x5000 },   /* LPASS TOP_CC: 0x03C04000 Q6 AXIM CBCR, 0x03C08000 HW_CTL register */
    { 0x03383000ULL, 0x8000 },   /* LPASS AON CC: 0x03383090, 0x0338901C/20 Q6SS AHBM/AHBS, 0x0338A00C/14 */
    { 0x03000000ULL, 0x1000 },   /* QDSP6SS: RST_EVB 0x10, +0x18, CBCRs 0x20/0x38/0x3C, CORE_START 0x400, BOOT_CMD 0x404,
                                    BOOT_STATUS 0x408 */
    { 0x03555000ULL, 0x1000 },   /* 0x03555014/18/20 */
    { 0x0355B000ULL, 0x1000 },   /* LPASS_EFUSE_Q6SS_EVB_SEL */
};
static volatile UCHAR *El2Va[5];
static volatile ULONG *El2Reg(ULONG64 pa)
{
    for (ULONG i = 0; i < 5; i++)
        if (El2Va[i] && pa >= El2Win[i].pa && pa < El2Win[i].pa + El2Win[i].size) return (volatile ULONG *)(El2Va[i] + (pa - El2Win[i].pa));
    return NULL;
}
static ULONG R32(ULONG64 pa) { return READ_REGISTER_ULONG(El2Reg(pa)); }
static VOID W32(ULONG64 pa, ULONG v) { WRITE_REGISTER_ULONG(El2Reg(pa), v); }
static ULONG El2Step;
static VOID El2Done(ULONG step) { El2Step = step; }
/* RMW(&keep)|set, log before / written / readback */
static VOID El2Rmw(ULONG step, ULONG64 pa, ULONG keep, ULONG set)
{
    ULONG before = R32(pa), w = (before & keep) | set;
    W32(pa, w);
    Say("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx\n", Ms(), step, pa, before, w, R32(pa));
    El2Done(step);
}
/* QHEE's CBCR enable: W = (R & keep) | 1; if HW_CTL (bit 1) reads back set, no poll; else up to 500 x {CLK_OFF (bit 31)
   clear? stop; delay(1)}; still off = failure. hwskip FALSE = the "-nohw" form used for 0x03C04000 (always polls). */
static BOOLEAN El2Cbcr(ULONG step, ULONG64 pa, ULONG keep, BOOLEAN hwskip)
{
    ULONG before = R32(pa), w = (before & keep) | 1, v, polls = 0; BOOLEAN on = FALSE;
    W32(pa, w);
    v = R32(pa);
    if (hwskip && (v & 2)) {
        Say("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (HW_CTL set: no poll)\n", Ms(), step, pa, before, w, v);
        El2Done(step); return TRUE;
    }
    for (; polls < 500; polls++) { if (!(R32(pa) & 0x80000000u)) { on = TRUE; break; } KeStallExecutionProcessor(1); }
    v = R32(pa);
    Say("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (%s after %lu polls)\n", Ms(), step, pa, before, w, v,
        on ? "clock on" : "CLK_OFF STILL SET", polls);
    if (on) El2Done(step);
    return on;
}
static VOID LogSync(VOID)
{
    /* LogFlush with FILE_WRITE_THROUGH: used before the first LPASS access, so the log up to here is on disk even
       if that access hangs the bus */
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();   /* iteration 36: EL2 path only, C:\op8\op8adsp-el2.log (op8adsp.c) */
}

/* ---- EL2 only: the APSS watchdog as the automatic way out of the ADSP release (iteration 36, 12-11) ----
   Iteration 35 released the ADSP at EL2 with no watchdog: no SMEM handshake followed, the system degraded and about
   2.3 minutes later hung with no ssh and no USB, and only a manual power-cycle ended it. So from iteration 36
   El2Start (EL2 path only, never at EL1, where the watchdog belongs to the hypervisor) arms the APSS watchdog right
   before its first LPASS write, programmed as Mu-Silicium Op8Pkg Op8El2Dxe/Wdog.c does at ExitBootServices (kpss layout
   at 0x17C10000: EN +0x08 = 0, RST +0x04 = 1 (count from 0), BARK_TIME +0x10 = BITE_TIME +0x14 = 31 s of the 32768 Hz
   sleep clock = 0xF8000, EN = 1 without the bark interrupt (bit 1 clear)), and a system thread (WdLoop) pets it
   (RST = 1) every 5 s for at most 12 minutes, then turns it off (EN = 0) and logs that. If the thread stops for 31 s
   the watchdog bites: with the download-mode cookie the firmware leaves set (iteration 23) the phone goes
   to 900E, where the records can be read before the reset; without it, a plain reset into the daily
   system. The thread also leaves out the pet (and so lets the bite come) when a work item it queues on the system's
   DelayedWorkQueue has not run for 30 s: a system that still schedules this thread but no longer its worker threads is
   taken as hung. Its beat-log write is synchronous and written through, so a stuck file system stops the pets too.
   The start is not done at all if the watchdog does not read back armed or the thread cannot be created, and not
   without the firmware's SMMU entry for the ADSP's stream 0x1800 (Op8El2Dxe/DspStreams.c, --el2-dsp-streams=2; the
   iteration-35 "do not repeat" (b)). One line per beat in C:\op8\op8adsp-wd.log: whether it petted, the APPS SMMU
   global fault registers (sGFAR +0x40, sGFSR +0x48, sGFSYNR0/1/2 +0x50/54/58), the bank of the SID 0x1800 entry (FSR
   +0x58, FAR +0x60, FSYNR0 +0x68, GR1 CBFRSYNRA +0x400), the ADSP's SMP2P item 443 and its slave-kernel value, and the
   ADSP crash text (SMEM item 423) once it appears. All of these are reads only.
   Iteration 38 (12-11): the arm / pet / off code (WdWork, WdLine, WdLoop and WdStart's arm sequence, with their
   comments) moved to ../common/op8wd.h (Op8WdWork, Op8WdLine, Op8WdLoop, Op8WdStart, Op8WdStop) so that op8slpi's EL2
   start uses the same code; WDT_PHYS .. WD_STALE_MS below are that header's OP8_WD_* now (kept here for reference).
   What stays here is op8adsp's own part: SmmuLook (the precondition: the firmware's SID 0x1800 entry), SmmuNow and
   AdspWdBeat (this driver's part of each beat line: SMMU fault registers, item 443, crash text 423). New in the
   header: when the watchdog is enabled already (op8slpi armed it first), op8adsp joins it (pets, never turns it off;
   WdOwner 2) instead of arming it (WdOwner 1). */
#define WDT_PHYS        0x17C10000ULL
#define WDT_TICKS       (31u * 32768u)          /* 0xF8000: 31 s of the 32768 Hz sleep clock (Wdog.c's units) */
#define WD_PET_MS       5000u
#define WD_LIMIT_MS     (12u * 60u * 1000u)
#define WD_STALE_MS     30000u
#define ADSP_SID        0x1800u
static volatile UCHAR *SmmuG, *SmmuCb;   /* iteration 38: Wdt (the watchdog mapping) is OP8_WD.Wdt now */
static ULONG SmmuBank = ~0u;
static PDRIVER_OBJECT DrvObj;
static OP8_WD Wd;                        /* iteration 38: was WdThread, WdQuit, WdItem, WdItemBusy, WdItemRuns */
static CHAR WdCrash[64];                 /* iteration 38: was WdLoop's local crash[64] (the crash text, logged once) */

/* the APPS SMMU registers the beat lines show, as one text piece (reads only) */
static VOID SmmuNow(PCHAR out, size_t cb)
{
    if (!SmmuG) { RtlStringCbCopyA(out, cb, "smmu -"); return; }
    ULONG fsr = SmmuCb ? Rd(SmmuCb, 0x58) : 0;
    ULONG64 far = SmmuCb ? ((ULONG64)Rd(SmmuCb, 0x64) << 32 | Rd(SmmuCb, 0x60)) : 0, gfar = (ULONG64)Rd(SmmuG, 0x44) << 32 | Rd(SmmuG, 0x40);
    RtlStringCbPrintfA(out, cb, "sGFSR %#lx sGFSYNR0 %#lx sGFSYNR1 %#lx sGFSYNR2 %#lx sGFAR %#llx | b%lu FSR %#lx FAR %#llx "
                       "FSYNR0 %#lx CBFRSYNRA %#lx", Rd(SmmuG, 0x48), Rd(SmmuG, 0x50), Rd(SmmuG, 0x54), Rd(SmmuG, 0x58),
                       gfar, SmmuBank, fsr, far, SmmuCb ? Rd(SmmuCb, 0x68) : 0,
                       SmmuBank < 128 ? Rd(SmmuG, 0x1000 + 0x400 + 4 * SmmuBank) : 0);   /* GR1 is the second 4 KB page (SmmuLook) */
}

/* the firmware's entries in the ADSP's stream range 0x1800-0x1BFF, and the bank of the one that matches SID 0x1800 */
static BOOLEAN SmmuLook(VOID)
{
    SmmuG = Map(SMMU_PHYS, 0x2000);   /* GR0 + GR1 */
    if (!SmmuG) { Say("[%6lu ms] wd: SMMU map failed\n", Ms()); return FALSE; }
    ULONG idr0 = Rd(SmmuG, 0x20), idr1 = Rd(SmmuG, 0x24), groups = idr0 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG cbase = page * (2u << (idr1 >> 28 & 7)), slot = ~0u, smr0 = 0, n = 0;
    Say("[%6lu ms] wd: SMMU sCR0 %#lx IDR0 %#lx IDR1 %#lx: %lu groups, banks from %#lx\n", Ms(), Rd(SmmuG, 0), idr0, idr1, groups, cbase);
    if (idr0 == 0xffffffff || page != 0x1000 || groups > 256) { Say("[%6lu ms] wd: unexpected SMMU layout\n", Ms()); return FALSE; }
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = Rd(SmmuG, 0x800 + 4 * i), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (!(smr & 1u << 31) || (id & ~mask) > 0x1bff || (id | mask) < 0x1800) continue;
        Say("  SMR[%lu] %#010lx (id %#lx mask %#lx) S2CR %#010lx\n", i, smr, id, mask, Rd(SmmuG, 0xc00 + 4 * i)); n++;
        if (slot == ~0u && ((id ^ ADSP_SID) & ~mask & 0x7fff) == 0) { slot = i; smr0 = smr; }
    }
    if (slot == ~0u) { Say("[%6lu ms] wd: %lu entries in 0x1800-0x1bff, none matches SID %#x: the firmware's ADSP routes are absent\n", Ms(), n, ADSP_SID); return FALSE; }
    ULONG s2cr = Rd(SmmuG, 0xc00 + 4 * slot);
    SmmuBank = s2cr & 0xff;
    if ((s2cr >> 16 & 3) != 0 || SmmuBank >= (idr1 & 0xff)) { Say("[%6lu ms] wd: SID %#x entry SMR[%lu] %#lx S2CR %#lx is not a bank route\n", Ms(), ADSP_SID, slot, smr0, s2cr); return FALSE; }
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)(SMMU_PHYS + cbase + (ULONG64)page * SmmuBank);
    SmmuCb = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
    Say("[%6lu ms] wd: SID %#x -> SMR[%lu] %#lx -> bank %lu: CBAR %#lx SCTLR %#lx FSR %#lx (%lu entries in the ADSP range)\n", Ms(),
        ADSP_SID, slot, smr0, SmmuBank, Rd(SmmuG, page + 4 * SmmuBank), SmmuCb ? Rd(SmmuCb, 0) : 0, SmmuCb ? Rd(SmmuCb, 0x58) : 0, n);
    Put(L"WdBank", SmmuBank);
    return TRUE;
}

/* iteration 38: this driver's part of a beat line (../common/op8wd.h Op8WdLoop writes "[ms] wd N: pet | <this> | work
   items .. | stage .. err .. | wd EN .."), exactly what WdLoop wrote there in iterations 36/37: the SMMU registers, the
   ADSP's SMP2P item 443 and its slave-kernel value, and the ADSP crash text (item 423) once, on a line of its own */
static VOID AdspWdBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    CHAR smmu[320]; ULONG b = 0, at = 0, sk = ~0u;
    SmmuNow(smmu, sizeof(smmu));
    if (Part && (at = ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) != 0 && S32(at) == 0x504d5324) sk = EntryValue(at, "slave-kernel");
    if (!WdCrash[0]) {
        ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), ccb = 0, ct = g ? ItemFind(g, gsize, CRASH_ITEM, &ccb) : 0;
        for (ULONG i = 0; ct && i < sizeof(WdCrash) - 1 && i < ccb; i++) WdCrash[i] = (CHAR)(S32((ct + i) & ~3u) >> (((ct + i) & 3) * 8));
        if (WdCrash[0]) Op8WdLine(wd, "[%6lu ms] wd: ADSP crash reason (item %u): \"%s\"\n", Ms(), CRASH_ITEM, WdCrash);
    }
    RtlStringCbPrintfA(text, cb, "%s | 443 %s %#lx slave-kernel %#lx", smmu, at ? "at" : "-", at, sk);
}
static ULONG AdspWdSgfsr(VOID) { return SmmuG ? Rd(SmmuG, 0x48) : 0; }
/* arm the watchdog and start its thread; FALSE = not armed (and the ADSP start is not done)
   Iteration 38: arm, or join when it is enabled already; FALSE = not petting it (and the ADSP start is not done). The
   arm sequence and the thread are ../common/op8wd.h's (its comments "WDT_EN off", "WDT_RST: count from 0",
   "WDT_BARK_TIME", "WDT_BITE_TIME", "enable, bark interrupt masked", "watchdog off" went with the code); the SID 0x1800
   check stays first. */
static BOOLEAN WdStart(VOID)
{
    if (!SmmuLook()) return FALSE;
    Wd.Driver = DrvObj; Wd.LogPath = L"\\??\\C:\\op8\\op8adsp-wd.log"; Wd.Tag = 'psda';
    Wd.Ms = Ms; Wd.Say = Say; Wd.Put = Put; Wd.Beat = AdspWdBeat; Wd.Sgfsr = AdspWdSgfsr;
    Wd.Stop = &Stop; Wd.Stage = &Stage; Wd.Err = &Err;
    return Op8WdStart(&Wd);
}

/* returns FALSE only after a clock failure (PAS shutdown sent, Err 0xE2): the caller then stops */
static BOOLEAN El2Start(VOID)
{
    BOOLEAN ok = TRUE; ULONG fail = 0, save = 0, cs = 0;
    Say("[%6lu ms] el2: auth_and_reset x0 0 x1 0 -> the hypervisor's post-auth ADSP start (iter34 A1-A22), boot %#llx\n",
        Ms(), El2Boot);
    if (!El2Boot) { Say("[%6lu ms] el2: no boot address: start not done, waiting as before\n", Ms()); LogFlush(); return TRUE; }
    for (ULONG i = 0; i < 5; i++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)El2Win[i].pa;
        El2Va[i] = MmMapIoSpaceEx(pa, El2Win[i].size, PAGE_READWRITE | PAGE_NOCACHE);
        if (!El2Va[i]) { Say("[%6lu ms] el2: map %#llx failed: start not done, waiting as before\n", Ms(), El2Win[i].pa); LogFlush(); return TRUE; }
    }
    Put(L"El2BootAddr", (ULONG)El2Boot);
    /* iteration 36: no release without the watchdog armed and the firmware's ADSP stream entries (header above WdStart) */
    if (!WdStart()) { Say("[%6lu ms] el2: watchdog not armed or ADSP routes absent: start not done, waiting as before\n", Ms()); LogSync(); return TRUE; }
    LogSync();
    /* ClockSetup(0), QHEE sub_80063EB8 case 0 */
    El2Rmw(1, 0x03C08000ULL, 0x80000001u, 0);                                   /* A1  HW_CTL off */
    if (!El2Cbcr(2, 0x0338901CULL, 0x80000006u, TRUE)) { fail = 2; goto out; }  /* A2  Q6SS AHBM */
    if (!El2Cbcr(3, 0x03389020ULL, 0x80000006u, TRUE)) { fail = 3; goto out; }  /* A3  Q6SS AHBS */
    save = R32(0x03000018ULL) & 0xFFFF0002u;                                     /* A4  keep QDSP6SS+0x18 */
    Say("[%6lu ms] el2 A4  03000018: saved %#010lx\n", Ms(), save); El2Done(4);
    El2Rmw(5, 0x03383090ULL, 0xF8FFFFFFu, 0xF000u);                            /* A5 */
    if (!El2Cbcr(6, 0x03C04000ULL, 0x80000000u, FALSE)) { fail = 6; goto out; } /* A6  Q6 AXIM, always polled */
    if (!El2Cbcr(7, 0x0338901CULL, 0x80000006u, TRUE)) { fail = 7; goto out; }  /* A7  = A2 again */
    if (!El2Cbcr(8, 0x03389020ULL, 0x80000006u, TRUE)) { fail = 8; goto out; }  /* A8  = A3 again */
    El2Rmw(9, 0x03000038ULL, 0x80000000u, 1);                                   /* A9  QDSP6SS_XO_CBCR */
    El2Rmw(10, 0x0300003CULL, 0x80000000u, 1);                                  /* A10 QDSP6SS_SLEEP_CBCR */
    El2Rmw(11, 0x03000020ULL, 0x80000000u, 1);                                  /* A11 QDSP6SS_CORE_CBCR */
    W32(0x03000018ULL, save);                                                   /* A12 restore */
    Say("[%6lu ms] el2 A12 03000018: wrote %#010lx -> %#010lx\n", Ms(), save, R32(0x03000018ULL)); El2Done(12);
    if (save) { El2Rmw(13, 0x0338A00CULL, 0x80007FF4u, 1); El2Rmw(14, 0x0338A014ULL, 0x80000004u, 1); }  /* A13/A14 */
    else { Say("[%6lu ms] el2 A13/A14: saved value 0, skipped as QHEE does\n", Ms()); El2Done(14); }
    El2Rmw(15, 0x03555014ULL, 0x3u, 0x4u); El2Rmw(15, 0x03555018ULL, 0x3u, 0x4u); El2Rmw(15, 0x03555020ULL, 0x3u, 0x4u);  /* A15 */
    {
        ULONG polls = 0, v;
        for (; polls < 1000 && !(R32(0x03555020ULL) & 1); polls++) KeStallExecutionProcessor(1);
        v = R32(0x03555020ULL); Put(L"El2Q6Ready", v);
        Say("[%6lu ms] el2 A15 03555020 bit 0 %s after %lu polls (%#010lx; a timeout is not an error for QHEE)\n", Ms(),
            (v & 1) ? "set" : "NOT set", polls, v);
    }
    El2Rmw(16, 0x03C08000ULL, 0x80000001u, 0x2u);                              /* A16 HW_CTL back on */
    /* sub_8004F610 */
    {
        ULONG before = R32(0x03000010ULL), w = (before & 0xF000000Fu) | ((ULONG)(El2Boot >> 8) & 0xFFFFFFu) << 4;
        W32(0x03000010ULL, w);                                                  /* A17 RST_EVB [27:4] = boot[31:8] */
        Say("[%6lu ms] el2 A17 03000010 RST_EVB: %#010lx -> wrote %#010lx -> %#010lx (boot %#llx)\n", Ms(), before, w,
            R32(0x03000010ULL), El2Boot); El2Done(17);
    }
    El2Rmw(18, 0x0355B000ULL, ~1u, 0);                                          /* A18 EVB_SEL bit 0 cleared */
    __asm__ volatile("dsb sy" ::: "memory"); El2Done(19);                       /* A19 */
    /* ClockEnable(0), QHEE sub_80064B7C */
    cs = R32(0x03000400ULL);                                                    /* A20 dummy read, then CORE_START */
    W32(0x03000400ULL, 1); El2Done(20);
    W32(0x03000404ULL, 1); El2Done(21);                                         /* A21 BOOT_CMD */
    {
        LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f), t1; ULONG polls = 0, v = R32(0x03000408ULL), us;
        while (!(v & 1) && polls < 200000) {                                    /* A22 BOOT_STATUS, ~1 s */
            KeStallExecutionProcessor(5); v = R32(0x03000408ULL); polls++;
            t1 = KeQueryPerformanceCounter(NULL);
            if ((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart >= 1000000) break;
        }
        t1 = KeQueryPerformanceCounter(NULL); us = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
        KeStallExecutionProcessor(5); El2Done(22);
        Put(L"El2BootStatus", v); Put(L"El2BootUs", us);
        Say("[%6lu ms] el2 A20-A22 CORE_START (read %#lx) = 1, BOOT_CMD = 1 -> BOOT_STATUS %#010lx bit 0 %s after %lu us (%lu polls)\n",
            Ms(), cs, v, (v & 1) ? "SET" : "not set", us, polls);
    }
out:
    Put(L"El2Step", El2Step);
    if (fail) {
        ok = FALSE; Put(L"El2Fail", fail);
        Say("[%6lu ms] el2: clock of step A%lu did not come on: stop, PAS shutdown as QHEE does (clocks left as they are)\n", Ms(), fail);
        SCM_RES r = Pas(6, 1, PAS_ADSP, 0, 0, "shutdown");
        Put(L"El2ShutdownX0", (ULONG)r.a0);
        Fail(0xE2);
    }
    LogFlush();
    return ok;
}

static VOID AprLink(VOID);
static VOID Serve(VOID);
static ULONG AdspReady;
static VOID QrEnd(VOID);
static VOID QrWatchTick(VOID);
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
        if (Mode==2 && !Err) QrWatchTick();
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
    QheEl = QheCurrentEl(); El2Path = QheEl == QHE2_EL2;   /* EL2 only when QHE2 says so; anything else: EL1 path */
    Put(L"QheCurrentEl", QheEl); Put(L"El2Path", El2Path);
    LogCopyEl2 = El2Path;   /* iteration 36: EL2 path only, the log also in C:\op8\op8adsp-el2.log (op8adsp.c LogCopy) */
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
    if (El2Path) El2BootAddress();   /* EL2 only: from adsp.mdt, before FirmwareFree */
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
    PVOID meta = MmAllocateContiguousMemorySpecifyCache(Mdt.size, lo, hi, bd, MmNonCached);
    if (!meta) { Fail(13); return; }
    RtlCopyMemory(meta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    ULONG64 metaPa = (ULONG64)MmGetPhysicalAddress(meta).QuadPart;
    SCM_RES r = Pas(1, 0x82, PAS_ADSP, metaPa, 0, "init_image");
    if (r.a0 || r.a1) { Fail(13); return; }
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
    /* EL2 only, after TZ authenticated the image (x0 = x1 = 0 just checked): what QHEE does before it returns this SMC
       at EL1 (El2Start above). A clock failure ends here as in QHEE (PAS shutdown, Err 0xE2); otherwise the wait
       for the handshake below runs as before. */
    if (El2Path && !El2Start()) return;

    ULONG state = ~0u, last = ~0u, beat = Ms();
    for (ULONG until = Ms() + 10000; Ms() < until && !Stop;) {
        if (Ms() >= beat) {
            Say("[%6lu ms] beat: %u %#lx state %#lx ipcc %#lx\n", Ms(), SMP2P_THEIRS, Theirs,
                Theirs ? EntryValue(Theirs, "slave-kernel") : 0, Rd(Ipcc, 0x10));
            CrashReason();
            /* iteration 36, EL2 path with the watchdog armed only: the SMMU fault registers on every beat, and the log
               written through to disk each time, so it survives a hang (WdStart header) */
            if (El2Path && SmmuG) { CHAR sm[320]; SmmuNow(sm, sizeof(sm)); Say("[%6lu ms]   %s\n", Ms(), sm); LogSync(); }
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
static VOID Run(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
#ifdef OP8_QRTR_EDGE
    NTSTATUS status=QrConnect();
    if(!NT_SUCCESS(status)) {
        Put(L"QrtrConnectStatus",(ULONG)status); Fail(0x71); LogFlush(); PsTerminateSystemThread(status); return;
    }
    Put(L"QrtrConnectStatus",0);
#endif
    Boot(); QrEnd();
#ifdef OP8_QRTR_EDGE
    QrDisconnect();
#endif
    LogFlush(); PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    InterlockedExchange(&Stop, 1);
    if (Worker) { ZwWaitForSingleObject(Worker, FALSE, NULL); ZwClose(Worker); }
    /* iteration 36 (EL2 only): the watchdog thread turns the watchdog off before it ends
       (iteration 38: ../common/op8wd.h Op8WdStop; only when op8adsp armed it, WdOwner 1; a joined op8adsp leaves it on) */
    Op8WdStop(&Wd);
    /* the ADSP, its votes and the mappings stay as they are until the next reset */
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
    DrvObj = driver;   /* iteration 36: the watchdog thread's work item (IoInitializeWorkItem) */
    driver->DriverUnload = Unload;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD; q[0].DefaultData = &d0; q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    q[0].Name = L"LoadState"; q[0].EntryContext = &LoadState;
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    Log = ExAllocatePool2(POOL_FLAG_NON_PAGED, LogCap, 'psda');
    MarkerMap();
    Put(L"Stage", 0); Put(L"Err", 0);
    if (mode < 1 || mode > 3) { Say("op8adsp: Mode %lu does nothing (1 boot, 2 boot + APR, 3 boot + APR + commands)\n", mode); LogFlush(); return STATUS_SUCCESS; }
    Mode = mode;
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, Run, NULL);
}
