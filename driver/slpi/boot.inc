/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi Mode 1: start the SLPI once, the XNU branch's order (hk_slpi_boot.c / slpi_boot_once.h):
     empty-partition preflight -> firmware (C:\op8\slpi\slpi.mdt + bNN) -> RPMh proxy votes LCX/LMX max ->
     QMP link open -> PAS 12 init_image(mdt) -> mem_setup(0x90600000, 0x1500000) -> copy + zero + read back ->
     our SMP2P item 430 (master-kernel) -> IPCC enable SLPI signals -> AOP "load_state slpi on" -> auth_and_reset ->
     wait for SLPI's 481 "slave-kernel" READY (bit 1), answering the SMP2P handshake.
   Windows differences: qcpep owns RSC DRV2 TCS 0/1 (AMC); the votes go out on TCS 2 (idle, never used by Windows),
   AMC mode, completion polled from CMD_STATUS (no IRQ enable, so qcpep's ISR never sees it). XO is already 3 from
   qcpep (TCS 1). Votes and SLPI stay up until the next reset (no PAS shutdown in this mode).
   Stage values (REG_DWORD Stage): 10 firmware, 11 votes, 12 QMP open, 13 init_image, 14 mem_setup, 15 copied,
   16 SMP2P published, 17 load_state on, 18 auth_and_reset ok, 19 READY. Err = the failing stage's code.
   12-11 (iteration 38, EL2 only): when the ACPI table QHE2 says our firmware owns EL2 (El2Path), the
   hypervisor's post-authentication SLPI start is done here right after stage 18 (el2.inc El2Start; never at EL1,
   never before init_image, mem_setup and auth_and_reset all returned x0 0 x1 0). Err 0xE2 = a clock of that start did
   not come on, 0xE3 = TZ restore_sec_cfg(0x1C) returned x0 != 0; both after PAS shutdown, as QHEE does. Without the
   firmware's SLPI stream routes or the APSS watchdog the start is not done and the READY wait ends in err 0x18 as
   before. The EL2 path also keeps C:\op8\op8slpi-el2.log and C:\op8\op8slpi-wd.log (el2.inc header). */

#define PAS_SLPI        12
#define IPCC_AOP        0u
#define IPCC_SLPI       4u
#define SIG_GLINK       0u
#define SIG_SMP2P       2u
#define QMP_UP          0x0000ffffu

static volatile UCHAR *Aoss, *Ipcc, *Rsc, *Mutex;
static HANDLE Worker; static volatile LONG Stop;
static ULONG Stage, Err;
static ULONG64 T0;

/* A single value identifies one driver run and one SEE client generation.
 * All receipt updates after DriverEntry run on the SLPI worker. Times use UTC FILETIME. */
enum { SeeStarting, SeeBound, SeeAccelPublished, SeeWaiting, SeeStopped, SeeFailed };
typedef struct {
    ULONG Version, Bytes, Mode, BootStage, Error, State, Generation, LocalPort, Node, Port;
    ULONG64 RunUtc, UpdatedUtc, FirstAccelUtc, FirstAccelDspTicks, AccelPublishCount;
} OP8_SEE_RECEIPT;
C_ASSERT(sizeof(OP8_SEE_RECEIPT)==80);
static OP8_SEE_RECEIPT SeeReceipt;
static ULONG64 SeeUtc(VOID)
{
    LARGE_INTEGER utc;
    KeQuerySystemTimePrecise(&utc);
    return (ULONG64)utc.QuadPart;
}
static VOID SaveSee(VOID)
{
    if (!SeeReceipt.Version) return;
    SeeReceipt.UpdatedUtc=SeeUtc();
    SeeReceipt.BootStage=Stage;
    SeeReceipt.Error=Err;
    if (Err) SeeReceipt.State=SeeFailed;
    (void)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE,ServiceKey->Buffer,L"QrtrSeeReceipt",
                                REG_BINARY,&SeeReceipt,sizeof(SeeReceipt));
}


/* Request id is monotonic within RunUtc. One bounded binary value tracks a
 * submitted close through transport publication and the first new sample. */
enum { RebindIdle, RebindRejected, RebindQueued, RebindPublished, RebindProven, RebindFailed };
typedef struct {
    ULONG Version, Bytes, Nonce, Phase, Result, FromEpoch, ToEpoch, OldLocal, NewLocal, Node, Port, Reserved;
    ULONG64 RunUtc, UpdatedUtc;
} OP8_REBIND_RECEIPT;
C_ASSERT(sizeof(OP8_REBIND_RECEIPT)==64);
static OP8_REBIND_RECEIPT Rebind;
static ULONG LastRebindRequest;
static VOID SaveRebind(ULONG phase,NTSTATUS status)
{
    Rebind.Phase=phase;Rebind.Result=(ULONG)status;Rebind.UpdatedUtc=SeeUtc();
    (void)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE,ServiceKey->Buffer,L"QrtrRebindReceipt",
                                REG_BINARY,&Rebind,sizeof(Rebind));
    if (LastRebindRequest==Rebind.Nonce) {
        Put(L"QrtrRebindStatus",(ULONG)status);
        Put(L"QrtrRebindAck",Rebind.Nonce);
    }
}
static VOID Wr(volatile UCHAR *base, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v); KeMemoryBarrier(); }
static volatile UCHAR *MapRw(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}
static ULONG Ms(VOID) { return (ULONG)((KeQueryInterruptTime() - T0) / 10000); }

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
static VOID Sleep(ULONG us) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)us * 10; KeDelayExecutionThread(KernelMode, FALSE, &t); }
static VOID StageIs(ULONG s) { Stage = s;
#ifdef OP8_QRTR_EDGE
    if (s==21 && QrToken) QrApi.slpi_ready(QrToken);
#endif
    Put(L"Stage", s); SaveSee(); Say("[%6lu ms] stage %lu\n", Ms(), s); LogFlush(); }
static VOID Fail(ULONG e) { Err = e; Put(L"Err", e); SaveSee(); Say("[%6lu ms] FAILED err %#lx\n", Ms(), e); LogFlush(); }
static VOID SW(ULONG off, ULONG v) { Wr(Smem, off, v); }
static VOID IpccSend(ULONG client, ULONG sig) { Wr(Ipcc, 0x0c, client << 16 | sig); }

/* ---- firmware ---- */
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
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)SLPI_MEM_SIZE &&
        (b->data = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'ipls')) != NULL) {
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
    ULONG lowest = ~0u, highest = 0, base = (ULONG)SLPI_MEM, hashes = 0, count;
    if (!ReadAll(L"\\??\\C:\\op8\\slpi\\slpi.mdt", &Mdt)) { Say("slpi.mdt not readable\n"); return FALSE; }
    const UCHAR *h = Mdt.data;
    count = Mdt.size >= 116 ? (ULONG)(h[44] | h[45] << 8) : 0;
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
        52 + 32 * count > Mdt.size || Mdt.size > PAGE_SIZE * 4) { Say("slpi.mdt: not an ELF32 header (%lu segments)\n", count); return FALSE; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);   /* type offset vaddr paddr filesz memsz flags align */
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (ph[0] == 1 && !hash && ph[5] && (ph[6] >> 27 & 1) && ph[3] < lowest) lowest = ph[3];
    }
    if (lowest != ~0u) { Say("relocatable, linked at %#lx, placed at %#llx\n", lowest, SLPI_MEM); base = lowest; lowest = ~0u; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (hash) hashes = ph[4];
        if (ph[0] != 1 || hash || !ph[5]) continue;
        if (ph[3] < base || ph[4] > ph[5] || (ULONGLONG)ph[3] + ph[5] > (ULONGLONG)base + SLPI_MEM_SIZE) {
            Say("segment %lu (%#lx + %#lx) outside the region\n", i, ph[3], ph[5]); return FALSE;
        }
        Load[Loads].at = ph[3] - base; Load[Loads].file = ph[4]; Load[Loads].mem = ph[5]; Load[Loads].blob = -1;
        if (ph[4]) {
            WCHAR path[64];
            RtlStringCbPrintfW(path, sizeof(path), L"\\??\\C:\\op8\\slpi\\slpi.b%02lu", i);
            if (!ReadAll(path, &Seg[i]) || Seg[i].size != ph[4]) {
                Say("slpi.b%02lu: missing or %lu bytes, the header says %lu\n", i, Seg[i].size, ph[4]); return FALSE;
            }
            Load[Loads].blob = (LONG)i;
        }
        if (ph[3] < lowest) lowest = ph[3];
        if (ph[3] + ph[5] > highest) highest = ph[3] + ph[5];
        Loads++;
    }
    ULONG size = ((highest + 0xfff) & ~0xfffu) - base;
    Say("image: %lu segments to load, header %lu bytes (%lu of hashes), spans %#lx of %#llx\n", Loads, Mdt.size, hashes, size,
        SLPI_MEM_SIZE);
    if (!Loads || lowest != base || 52 + 32 * count + hashes != Mdt.size || size != SLPI_MEM_SIZE) {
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

/* ---- RPMh: one AMC request on DRV2 TCS 2 ---- */
#define TCS_FREE        2u
static BOOLEAN RpmhVote(const ULONG *addr, const ULONG *val, ULONG n)
{
    const ULONG b = 0xd00 + 0x2a0 * TCS_FREE, mask = (1u << n) - 1;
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
    Say("  tcs status %#lx, irq status %#lx\n", Rd(Rsc, b + 0x18), Rd(Rsc, 0xd04));
    if (Rd(Rsc, 0xd04) >> TCS_FREE & 1) Wr(Rsc, 0xd08, 1u << TCS_FREE);
    if (done) {
        Wr(Rsc, b + 0x1c, 0);
        c = Rd(Rsc, b + 0x14) & ~(1u << 24); Wr(Rsc, b + 0x14, c);
        c &= ~(1u << 16); Wr(Rsc, b + 0x14, c);
    }
    return done;
}

/* ---- AOP QMP ---- */
static BOOLEAN QmpWait(ULONG off, ULONG v, ULONG ms)
{
    for (ULONG i = 0; i < ms * 10; i++) { if (Rd(Aoss, off) == v) return TRUE; KeStallExecutionProcessor(100); }
    return Rd(Aoss, off) == v;
}
static ULONG QmpBox;
static BOOLEAN QmpOpen(VOID)
{
    if (Rd(Aoss, 0) != 0x4d41494c || Rd(Aoss, 4) != 1) { Say("qmp: unknown descriptor\n"); return FALSE; }
    QmpBox = Rd(Aoss, 0x38);
    ULONG size = Rd(Aoss, 0x34);
    if (QmpBox < 0x3c || size < 68 || QmpBox + size > 0x1000) { Say("qmp: box %#lx size %#lx\n", QmpBox, size); return FALSE; }
    if (Rd(Aoss, 0x24) == QMP_UP && Rd(Aoss, 0x28) == QMP_UP && Rd(Aoss, 0x2c) == QMP_UP && Rd(Aoss, 0x14) == QMP_UP &&
        Rd(Aoss, 0x30) == QMP_UP) { Say("qmp: already open\n"); return TRUE; }
    Wr(Aoss, 0x10, Rd(Aoss, 0x0c));
    Wr(Aoss, 0x24, QMP_UP); IpccSend(IPCC_AOP, 0);
    if (!QmpWait(0x28, QMP_UP, 1000)) { Say("qmp: AOP does not ack our link\n"); return FALSE; }
    Wr(Aoss, 0x2c, QMP_UP); IpccSend(IPCC_AOP, 0);
    if (!QmpWait(0x14, QMP_UP, 1000)) { Say("qmp: AOP does not open its channel\n"); return FALSE; }
    Wr(Aoss, 0x18, QMP_UP); IpccSend(IPCC_AOP, 0);
    if (!QmpWait(0x30, QMP_UP, 1000)) { Say("qmp: AOP does not ack our channel\n"); return FALSE; }
    Say("qmp: open\n");
    return TRUE;
}
static BOOLEAN QmpSend(PCSTR text)
{
    ULONG w[16] = {0};
    for (ULONG i = 0; text[i] && i < 63; i++) ((CHAR *)w)[i] = text[i];
    if (Rd(Aoss, QmpBox)) { Say("qmp: box busy (%lu)\n", Rd(Aoss, QmpBox)); return FALSE; }
    for (ULONG i = 0; i < 16; i++) Wr(Aoss, QmpBox + 4 + 4 * i, w[i]);
    Wr(Aoss, QmpBox, 64); IpccSend(IPCC_AOP, 0);
    BOOLEAN taken = QmpWait(QmpBox, 0, 1000);
    Say("qmp: \"%s\" %s\n", text, taken ? "taken" : "NOT TAKEN");
    if (!taken) Wr(Aoss, QmpBox, 0);
    return taken;
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->SLPI partition) ---- */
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
        SW(Part + at, 0xa5a5 | (ULONG)item << 16); SW(Part + at + 4, isz); SW(Part + at + 8, isz - bytes); SW(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        SW(Part + 12, at + need);
        made = TRUE;
    } else Say("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P ---- */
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
    if (ItemFind(Part, PartSize, 430, &b) || !ItemMake(430, 340)) return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, 430, &b)) || b < 340) return FALSE;
    for (ULONG o = 0; o < 340; o += 4) SW(Ours + o, 0);
    SW(Ours, 0x504d5324);
    SW(Ours + 8, 0 | 3u << 16);
    SW(Ours + 20, 'tsam'); SW(Ours + 24, 'k-re'); SW(Ours + 28, 'enre'); SW(Ours + 32, 'l');   /* "master-kernel" */
    SW(Ours + 12, 16 | 1u << 16);
    SW(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    SW(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    Say("our SMP2P item 430 at %#lx: master-kernel = %#lx\n", Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}
static VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, 481, &b)) != 0) Say("[%6lu ms] SLPI's SMP2P item 481 appeared\n", Ms());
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
        IpccSend(IPCC_SLPI, SIG_SMP2P);
        Say("[%6lu ms] SLPI restart flag %#lx answered\n", Ms(), S32(Theirs + 16));
    }
}
static ULONG Doorbells[4];
static VOID IpccPoll(VOID)
{
    for (ULONG i = 0; i < 8; i++) {
        ULONG who = Rd(Ipcc, 0x10);
        if (who == 0xffffffff) return;
        Wr(Ipcc, 0x1c, who);
        if (who >> 16 == IPCC_SLPI && (who & 0xffff) < 4) Doorbells[who & 0xffff]++;
        else Say("[%6lu ms] ipcc: signal %#lx cleared\n", Ms(), who);
    }
}

static ULONG64 PasMetaPa; static PVOID PasMeta;
static ULONG Mode, IpccRx, LoadStateAt, LoadState;
static ULONG LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize;
static VOID Attach(VOID);
static VOID AttachAls(VOID);
static BOOLEAN AlsPrepare(VOID);
static BOOLEAN AlsBoard(VOID);
static VOID Watch(ULONG ms);
static SCM_RES Pas(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what)
{
    Say("[%6lu ms] PAS %s: calling\n", Ms(), what);
    SCM_RES r = ScmCall(2, cmd, arginfo, a0, a1, a2);
    Say("[%6lu ms] PAS %s: x0 %#llx x1 %#llx\n", Ms(), what, r.a0, r.a1);
    return r;
}

/* qcpep's own DRV2 active request votes cx.lvl 0 (survey: TCS 0 command 0, 0x30000 = 0). Rounds 2-9: about 130 us
   after the AOP acts on "load_state slpi on" (its log: TEST_CMD 5) the system dies with CONFIG_NOC/A2NOC decode errors
   and UFS stuck. Hypothesis: the load_state ends the AOP's boot-time CX hold and CX collapses, because no apps vote
   keeps it. Hold CX and MX at the NOM corner (the cmd-db level 256) from TCS 2 before the message. */
static BOOLEAN HoldCxMx(VOID)
{
    PVOID dbm = (PVOID)Map(CMDDB_PHYS, CMDDB_SIZE); ULONG lv = 0, a[2] = {0}, v[2] = {0};
    if (!dbm) return FALSE;
    static const PCSTR nm[2] = { "cx.lvl", "mx.lvl" };
    for (ULONG k = 0; k < 2; k++) {
        RtlZeroMemory(ArcLv, sizeof(ArcLv));
        a[k] = CmdDbAddr((volatile UCHAR *)dbm, nm[k], &lv);
        for (ULONG j = 0; j < lv && j < 16; j++) if (ArcLv[j] && ArcLv[j] <= 256) v[k] = j;
        Say("  %s at %#lx: index %lu (level %lu) of %lu\n", nm[k], a[k], v[k], ArcLv[v[k]], lv);
        if (!a[k] || !v[k] || ArcLv[v[k]] < 128) { MmUnmapIoSpace(dbm, CMDDB_SIZE); return FALSE; }
    }
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    Say("[%6lu ms] RPMh: holding cx %lu mx %lu on TCS %lu\n", Ms(), v[0], v[1], TCS_FREE);
    return RpmhVote(a, v, 2);
}

/* apps SMMU stream table snapshot: does TZ's SLPI start touch the SMRs/S2CRs (PCIe0's 0x1c00 rule in particular)? */
static ULONG SnapSmr[128], SnapS2cr[128], SnapCb[4];
static volatile UCHAR *SmmuG;
static VOID SmmuSnap(BOOLEAN compare, PCSTR when)
{
    if (!SmmuG && !(SmmuG = MapRw(SMMU_PHYS, 0x100000))) return;
    ULONG groups = Rd(SmmuG, 0x20) & 0xff, diffs = 0;
    if (groups > 128) groups = 128;
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = Rd(SmmuG, 0x800 + 4 * i), s2 = Rd(SmmuG, 0xc00 + 4 * i);
        if (compare && (smr != SnapSmr[i] || s2 != SnapS2cr[i]) && diffs++ < 24)
            Say("  smmu %s: slot %lu smr %#lx -> %#lx s2cr %#lx -> %#lx\n", when, i, SnapSmr[i], smr, SnapS2cr[i], s2);
        if (!compare) {
            SnapSmr[i] = smr; SnapS2cr[i] = s2;
            if ((smr >> 31) && ((smr & 0x7fff) == 0x1c00 || ((smr & 0x7fff) >= 0x540 && (smr & 0x7fff) < 0x560)))
                Say("  smmu %s: slot %lu smr %#lx s2cr %#lx\n", when, i, smr, s2);
        }
    }
    ULONG cb[4] = { Rd(SmmuG, 0x80000 + 0x1000 * 62), Rd(SmmuG, 0x1000 + 4 * 62), Rd(SmmuG, 0x80000 + 0x1000 * 63), Rd(SmmuG, 0x1000 + 4 * 63) };
    if (compare) {
        for (ULONG k = 0; k < 4; k++) if (cb[k] != SnapCb[k]) { diffs++; Say("  smmu %s: bank reg %lu %#lx -> %#lx\n", when, k, SnapCb[k], cb[k]); }
        if (diffs || when[0] != 'w') Say("[%6lu ms] smmu %s: %lu differences; sCR0 %#lx sGFSR %#lx\n", Ms(), when, diffs, Rd(SmmuG, 0), Rd(SmmuG, 0x48));
    } else {
        RtlCopyMemory(SnapCb, cb, sizeof(cb));
        Say("[%6lu ms] smmu %s: %lu groups; bank62 sctlr %#lx cbar %#lx bank63 sctlr %#lx cbar %#lx sCR0 %#lx\n", Ms(), when,
            groups, cb[0], cb[1], cb[2], cb[3], Rd(SmmuG, 0));
    }
}

#include "el2.inc"   /* iteration 38: EL2 only, the hypervisor's post-auth SLPI start (El2Start) and the shared watchdog */

static VOID Boot(VOID)
{
    ULONG b = 0;
    T0 = KeQueryInterruptTime();
    Say("op8slpi boot (mode 1)\n");
    QheEl = QheCurrentEl(); El2Path = QheEl == QHE2_EL2;   /* iteration 38: EL2 only when QHE2 says so; else the EL1 path */
    Put(L"QheCurrentEl", QheEl); Put(L"El2Path", El2Path);
    LogCopyEl2 = El2Path;   /* iteration 38: EL2 path only, the log also in C:\op8\op8slpi-el2.log (op8slpi.c LogCopy) */
    Aoss = MapRw(AOSS_PHYS, 0x1000); Ipcc = MapRw(IPCC_PHYS, 0x1000); Rsc = MapRw(RSC_PHYS, 0x10000);
    Mutex = MapRw(MUTEX_PHYS, 0x1000); Smem = MapRw(SMEM_PHYS, SMEM_SIZE);
    if (!Aoss || !Ipcc || !Rsc || !Mutex || !Smem || InRam(SLPI_MEM, SLPI_MEM_SIZE, FALSE) || InRam(SMEM_PHYS, SMEM_SIZE, FALSE)) {
        Fail(1); return;
    }
    Part = PartFind(0, 3, &PartSize);
    if (Mode == 4) {   /* attach to the SLPI an earlier start in this boot left READY */
        ULONG ob = 0;
        Ours = ItemFind(Part, PartSize, 430, &ob); Theirs = ItemFind(Part, PartSize, 481, &b);
        ULONG st = Theirs ? EntryValue(Theirs, "slave-kernel") : ~0u;
        Say("[%6lu ms] mode 4: partition %#lx ours %#lx theirs %#lx slave-kernel %#lx\n", Ms(), Part, Ours, Theirs, st);
        if (!Ours || !Theirs || st == ~0u || !(st & 2) || (st & 1)) { Fail(0x40); return; }
        Agreed = TRUE; AckFeature = (S32(Ours + 4) >> 8 & 1) != 0; Acked = (S32(Ours + 16) & 2) != 0;
        StageIs(19);
        Attach();
        Watch(30000);
        return;
    }
    if (Part != 0x17f000 || PartSize != 0x30000 || S32(Part + 12) != 32 || ItemFind(Part, PartSize, 481, &b)) {
        Say("preflight: partition %#lx size %#lx free_uncached %#lx: not the empty cold one\n", Part, PartSize, Part ? S32(Part + 12) : 0);
        Fail(2); return;
    }
    if (Mode == 3) {   /* the AOP message with CX/MX held: is the crash the AOP letting CX collapse? */
        Say("[%6lu ms] mode 3: CX/MX hold + QMP open + load_state\n", Ms());
        if (!HoldCxMx()) { Fail(11); return; }
        if (!QmpOpen()) { Fail(12); return; }
        StageIs(12);
        Say("[%6lu ms] QMP: load_state slpi on\n", Ms());
        if (!QmpSend("{class: image, res: load_state, name: slpi, val: on}")) { Fail(17); return; }
        StageIs(17);
        Watch(60000);
        return;
    }
    if (!Firmware()) { Fail(10); return; }
    if (El2Path) El2BootAddress();   /* iteration 38, EL2 only: from slpi.mdt, before FirmwareFree */
    if ((Mode == 5 || Mode == 6) && !AlsPrepare()) { Fail(0x50); return; }
    StageIs(10);

    static const ULONG va[2] = { 0x30030, 0x30040 }, vv[2] = { 6, 4 };   /* lcx.lvl, lmx.lvl: highest levels (384) */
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

    /* Rounds 2-10: about 140 us after the AOP acts on "load_state slpi on" Windows dies (TZ crash path, NoC decode
       errors), even with no PAS and with CX/MX held; rounds 4/5 reached READY before the AOP acted. LoadState
       (REG_DWORD, default 0) decides whether the message goes out at all. */
    if (LoadState) {
        Say("[%6lu ms] QMP: opening\n", Ms());
        if (!QmpOpen()) { Fail(12); return; }
        StageIs(12);
        Say("[%6lu ms] QMP: load_state slpi on\n", Ms());
        if (!QmpSend("{class: image, res: load_state, name: slpi, val: on}")) { Fail(17); return; }
        StageIs(17);
    } else Say("[%6lu ms] no AOP message (LoadState 0)\n", Ms());
    LoadStateAt = Ms();

    PHYSICAL_ADDRESS lo = {0}, hi, bd = {0}; hi.QuadPart = 0xffffffffLL;
    PasMeta = MmAllocateContiguousMemorySpecifyCache(Mdt.size, lo, hi, bd, MmNonCached);
    if (!PasMeta) { Fail(13); return; }
    RtlCopyMemory(PasMeta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    PasMetaPa = (ULONG64)MmGetPhysicalAddress(PasMeta).QuadPart;
    SCM_RES r = Pas(1, 0x82, PAS_SLPI, PasMetaPa, 0, "init_image");
    if (r.a0 || r.a1) { Fail(13); return; }
    StageIs(13);
    r = Pas(2, 3, PAS_SLPI, SLPI_MEM, SLPI_MEM_SIZE, "mem_setup");
    if (r.a0 || r.a1) { Fail(14); return; }
    StageIs(14);

    PHYSICAL_ADDRESS rp; rp.QuadPart = (LONGLONG)SLPI_MEM;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)SLPI_MEM_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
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
    MmUnmapIoSpace(dst, (SIZE_T)SLPI_MEM_SIZE);
    Say("copied %lu bytes in %lu segments, %lu segments read back wrong\n", written, Loads, wrong);
    FirmwareFree();
    if (wrong) { Fail(15); return; }
    StageIs(15);

    if (!Smp2pPublish()) { Fail(16); return; }
    if (IpccRx) { Wr(Ipcc, 0x14, IPCC_SLPI << 16 | SIG_SMP2P); Wr(Ipcc, 0x14, IPCC_SLPI << 16 | SIG_GLINK); }
    Say("IPCC receive enable for SLPI signals: %lu\n", IpccRx);
    IpccSend(IPCC_SLPI, SIG_SMP2P);
    StageIs(16);

    /* load_state was sent right after the QMP open (Linux order: qcom_q6v5_prepare first); give the AOP time to
       power the SSC before TrustZone touches it (rounds 3/6/7: auth 0-2 ms after load_state -> NoC errors). */
    if ((Mode == 5 || Mode == 6) && !AlsBoard()) { Fail(0x51); return; }
    while (Ms() < LoadStateAt + 100) Sleep(5000);
    Say("[%6lu ms] auth %lu ms after load_state\n", Ms(), Ms() - LoadStateAt);

    SmmuSnap(FALSE, "before auth");
    r = Pas(5, 1, PAS_SLPI, 0, 0, "auth_and_reset");
    SmmuSnap(TRUE, "after auth");
    for (ULONG until = Ms() + 2000, k = 0; Ms() < until; k++) {   /* 2 s of fast looks at the stream table */
        SmmuSnap(TRUE, "watch");
        if (k > 40) break;
        Sleep(50000);
    }
    if (r.a0 || r.a1) { Fail(18); return; }
    StageIs(18);
    /* iteration 38, EL2 only: TrustZone authenticated the image (init_image, mem_setup, auth_and_reset all x0 0 x1 0);
       without the hypervisor nobody releases the SLPI, so do its post-auth start (el2.inc). FALSE = it failed, PAS
       shutdown was sent and Err set: stop. TRUE = released, or not started (then the wait below ends in 0x18). */
    if (El2Path && !El2Start()) return;

    ULONG state = ~0u, last = ~0u, beat = Ms();
    volatile UCHAR *smmu = Map(SMMU_PHYS, 0x1000);
    ULONG gsize = 0, gpart = PartFind(0xfffe, 0xfffe, &gsize);
    for (ULONG until = Ms() + 10000; Ms() < until && !Stop;) {   /* 10 s */
        if (Ms() >= beat) {   /* heartbeat: how far the SLPI got and whether its accesses fault in the apps SMMU */
            ULONG b424 = 0, a424 = gpart ? ItemFind(gpart, gsize, 424, &b424) : 0;
            Say("[%6lu ms] beat: 481 %#lx state %#lx ipcc %#lx sGFSR %#lx syn %#lx/%#lx/%#lx 424 %s\n", Ms(), Theirs,
                Theirs ? EntryValue(Theirs, "slave-kernel") : 0, Rd(Ipcc, 0x10), smmu ? Rd(smmu, 0x48) : 0,
                smmu ? Rd(smmu, 0x50) : 0, smmu ? Rd(smmu, 0x54) : 0, smmu ? Rd(smmu, 0x58) : 0, a424 ? "PRESENT" : "-");
            if (a424 && b424) {
                CHAR txt[81] = {0};
                for (ULONG i = 0; i < 80 && i < b424; i++) txt[i] = (CHAR)(S32((a424 + i) & ~3u) >> (((a424 + i) & 3) * 8));
                Say("  SLPI crash reason: \"%s\"\n", txt);
            }
            beat = Ms() + 100;
        }
        IpccPoll();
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
    Say("doorbells from SLPI: glink %lu smp2p %lu; their item %#lx\n", Doorbells[SIG_GLINK], Doorbells[SIG_SMP2P], Theirs);
    if (Theirs) ShowSmp2p(Theirs, "SLPI's (481)");
    PartList(Part, PartSize, "APSS<->SLPI after");
    Put(L"SlpiState", state);
    LogFlush();
    if ((Mode == 5 || Mode == 6) && Stage == 19) AttachAls();
    else if (Mode >= 2 && Stage == 19) Attach();
    if (Stage >= 19 && Mode != 6) Watch(Mode == 5 ? 15000 : 60000);
}

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
static VOID FakeSamples(VOID);
static VOID RunFake(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); T0 = KeQueryInterruptTime(); FakeSamples(); PsTerminateSystemThread(STATUS_SUCCESS); }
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
    Boot();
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
    /* the SLPI, its votes and the mappings stay as they are until the next reset */
    /* iteration 38 (EL2 only): end the watchdog thread (../common/op8wd.h; it turns the watchdog off only if op8slpi
       armed it, WdOwner 1); nothing when it never started */
    Op8WdStop(&Wd);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    ULONG mode = 0, d0 = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    /* the registry path DriverEntry gets is freed once it returns: the worker thread writes through a copy */
    static WCHAR keybuf[256]; static UNICODE_STRING key;
    if (registry->Length >= sizeof(keybuf)) return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(keybuf, registry->Buffer, registry->Length); keybuf[registry->Length / 2] = 0;
    key.Buffer = keybuf; key.Length = registry->Length; key.MaximumLength = sizeof(keybuf);
    ServiceKey = &key;
    driver->DriverUnload = Unload;
    DrvObj = driver;   /* iteration 38: the watchdog thread's work item (IoInitializeWorkItem), EL2 only */
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT; q[0].Name = L"Mode"; q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD; q[0].DefaultData = &d0; q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    Log = ExAllocatePool2(POOL_FLAG_NON_PAGED, LogCap, 'ipls');
    MarkerMap();
    Put(L"Stage", 0); Put(L"Err", 0);
    RtlZeroMemory(&SeeReceipt,sizeof(SeeReceipt));
    SeeReceipt.Version=1; SeeReceipt.Bytes=sizeof(SeeReceipt);
    SeeReceipt.RunUtc=SeeUtc(); SeeReceipt.Mode=mode;
    SaveSee();
    Put(L"QrtrSeeGeneration",0);
    if (mode==6) {
        LastRebindRequest=0;
        Put(L"QrtrRebindRequest",0);
        Rebind.Version=1;Rebind.Bytes=sizeof(Rebind);Rebind.RunUtc=SeeReceipt.RunUtc;
        SaveRebind(RebindIdle,STATUS_SUCCESS);
    }
    if (mode == 0) { Survey(); LogFlush(); return STATUS_SUCCESS; }
    Mode = mode;
    { ULONG d1 = 0; RTL_QUERY_REGISTRY_TABLE r[2] = {0};
      r[0].Flags = RTL_QUERY_REGISTRY_DIRECT; r[0].Name = L"IpccRx"; r[0].EntryContext = &IpccRx;
      r[0].DefaultType = REG_DWORD; r[0].DefaultData = &d1; r[0].DefaultLength = sizeof(d1);
      RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, r, NULL, NULL);
      r[0].Name = L"LoadState"; r[0].EntryContext = &LoadState;
      RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, r, NULL, NULL); }
    if (mode == 7) {
        OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        return PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, RunFake, NULL);
    }
    if (mode >= 1 && mode <= 6) {
        OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        return PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, Run, NULL);
    }
    return STATUS_INVALID_PARAMETER;
}

/* After READY (and the attach): keep looking for a minute, a line every 500 ms in the crash-proof log, so a later
   failure is placed in time and the SLPI's own state at that moment is on record. */
static VOID Watch(ULONG ms)
{
    volatile UCHAR *smmu = Map(SMMU_PHYS, 0x1000);
    ULONG gsize = 0, gpart = PartFind(0xfffe, 0xfffe, &gsize), lastState = ~0u, lastFree = 0;
    for (ULONG until = Ms() + ms, beat = 0; Ms() < until && !Stop;) {
        ULONG st = Theirs ? EntryValue(Theirs, "slave-kernel") : ~0u, fr = S32(Part + 12);
        ULONG b424 = 0, a424 = gpart ? ItemFind(gpart, gsize, 424, &b424) : 0;
        if (Ms() >= beat || st != lastState || fr != lastFree) {
            Say("[%6lu ms] watch: slave-kernel %#lx flags %#lx free_uncached %#lx glink desc %lu/%lu/%lu/%lu ipcc %#lx sGFSR %#lx 424 %s\n",
                Ms(), st, Theirs ? S32(Theirs + 16) : 0, fr, LinkDesc ? S32(LinkDesc) : 0, LinkDesc ? S32(LinkDesc + 4) : 0,
                LinkDesc ? S32(LinkDesc + 8) : 0, LinkDesc ? S32(LinkDesc + 12) : 0, Rd(Ipcc, 0x10), smmu ? Rd(smmu, 0x48) : 0,
                a424 ? "PRESENT" : "-");
            if (a424 && b424) {
                CHAR txt[81] = {0};
                for (ULONG i = 0; i < 80 && i < b424; i++) txt[i] = (CHAR)(S32((a424 + i) & ~3u) >> (((a424 + i) & 3) * 8));
                Say("  SLPI crash reason: \"%s\"\n", txt);
            }
            lastState = st; lastFree = fr; beat = Ms() + 500;
        }
        Smp2pListen();
        Sleep(2000);
    }
    Say("[%6lu ms] watch: done\n", Ms());
    LogFlush();
}
