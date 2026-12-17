/* SPDX-License-Identifier: MIT */
/* op8pd Mode 10: resident DisplayPort Alt Mode keeper (service op8pdk). A system thread on CPUs 4..7 polls the Type-C block.
   Only when the phone is the power SOURCE to an attached sink (Rd, or Rd + Ra: an adapter) it runs PD: VCONN on the Ra pin,
   PD 2.0 Source_Capabilities 5 V 900 mA within ~0.15 s, Accept / PS_RDY, Discover Identity / SVIDs / Modes, and for SVID
   FF01: Enter Mode, DP Status, Configure (pin C, else E/D), FSA4480 SBU -> AUX, then HPD to qcdx via GPU0.OPDN (acpi.inc).
   While in the mode it answers the adapter (Attention -> HPD high 0x92 / low 0x95 / IRQ 0x94, Get_Source_Cap, Request,
   Soft_Reset, swaps rejected, other VDM requests NAKed). A sink attached before the keeper started, or one that failed, is
   detached once (MODE_CFG 0x01 for 1.5 s): a sink left without Source_Capabilities gives up PD (billboard only).
   As a power SINK (charger, display that powers us) it does nothing: no PD, the phone keeps Type-C default 5 V. */
static volatile LONG KStop; static KEVENT KWake;
static HANDLE KeeperThread;
static LONG Tc = -1, TcW = -1;
static ULONG KHpd, KCc, KPin, KLastFlush, KDetachAt;
static UNICODE_STRING LogName;
#include "native-source.inc"

static VOID KFlush(VOID)
{
    if (!At) return;
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    InitializeObjectAttributes(&oa, &LogName, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) { ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL); ZwClose(h); }
    At = 0; KLastFlush = Now();
}
static VOID KSleep(ULONG ms) { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)ms * 10000; KeWaitForSingleObject(&KWake, Executive, KernelMode, FALSE, &d); }
static BOOLEAN KSource(UCHAR *misc) { UCHAR m = R8(Tc, 0x0b); if (misc) *misc = m; return m != 0xee && (m & 1) && (m >> 6 & 1); }
/* a settled source attach: attached, source role, debounce done (MISC bit3), a sink type in SRC_STATUS, same twice 50 ms apart */
static BOOLEAN KSettled(UCHAR *misc, UCHAR *src)
{
    UCHAR m1 = R8(Tc, 0x0b), s1 = R8(Tc, 0x08);
    if (m1 == 0xee || (m1 & 0x49) != 0x49 || !(s1 & 0x1f)) return FALSE;
    KSleep(50);
    UCHAR m2 = R8(Tc, 0x0b), s2 = R8(Tc, 0x08);
    if (m2 != m1 || s2 != s1) return FALSE;
    *misc = m1; *src = s1; return TRUE;
}
static VOID KDetach(VOID)
{
    UCHAR m = R8(Tc, 0x44);
    SpmiWriteRaw(TcW, 0x44, 0x01); KDetachAt = Now();
    Say("[%5lu] keeper: detach (MODE_CFG %02x -> 01) so the sink starts over\n", Now() - T0, m);
    KSleep(1500);
    SpmiWriteRaw(TcW, 0x44, m == 0x01 ? 0x10 : m);
}
static VOID KHpdSet(ULONG hpd, ULONG irq)
{
    ULONG ev = hpd && !KHpd ? 0x92 : !hpd && KHpd ? 0x95 : hpd && irq ? 0x94 : 0;
    KHpd = hpd; Put(L"Hpd", hpd);
    if (!ev) return;
    if (NativeKeeper) {
        NativePublish(ev==0x94);
        Say("[%5lu] keeper: native HPD %lu irq %lu CC%lu pin %lu\n",Now()-T0,hpd,irq,KCc+1,KPin);
        KFlush();
        return;
    }
    if (Get(L"NoNotify", 0)) { Say("[%5lu] keeper: HPD event %#lx not sent (NoNotify)\n", Now() - T0, ev); KFlush(); return; }
    Say("[%5lu] keeper: sending %#lx to qcdx\n", Now() - T0, ev); KFlush();   /* on disk before qcdx acts on it */
    GpuNotify(ev, KCc, KPin);
    KFlush();
}
static VOID KTeardown(PCSTR why)
{
    Say("[%5lu] keeper: teardown (%s)\n", Now() - T0, why);
    NativeConfigured=FALSE;
    if (KHpd) KHpdSet(0, 0);
    else NativePublish(FALSE);
    PdOff(); VconnOff(); FsaSet(0);
    Put(L"DpActive", 0);
}
static const ULONG KPdo = 1u << 29 | 1u << 26 | 1u << 25 | 100u << 10 | 90u;   /* 5 V 900 mA, DRP, USB comm, DRD */

/* fresh source attach: contract, discovery, DP mode, AUX switch, HPD. 0 = DP mode active. */
static ULONG KNegotiate(UCHAR misc, UCHAR src)
{
    USHORT hdr; ULONG obj[7], took, r[7], nr = 0;
    if (src & 4) {   /* Rd-Ra: VCONN on the inverse of the active CC (Linux set_vconn) */
        UCHAR vc = R8(Tc, 0x46);
        SpmiWriteRaw(TcW, 0x46, (UCHAR)((vc & ~7) | 3 | ((misc >> 1 & 1) ? 0 : 4)));
        Say("[%5lu] keeper: VCONN %02x -> %02x\n", Now() - T0, vc, R8(Tc, 0x46));
    }
    PdRev = 1; PdOn(0x0c);
    BOOLEAN got = FALSE;
    for (ULONG i = 0; i < 50 && !got && !KStop; i++) {
        if (!KSource(NULL)) return 80;
        if (PdSend(1, 1, &KPdo, &took)) {
            ULONG t = Now();
            while (!got && Now() - t < 150) if (WaitMsg(10, &hdr, obj) && (hdr >> 12 & 7) && (hdr & 0x1f) == 2) got = TRUE;
        } else KSleep(150);
    }
    if (!got) return 81;
    PdSend(3, 0, NULL, &took); KSleep(30); PdSend(6, 0, NULL, &took);
    while (WaitMsg(60, &hdr, obj)) {}
    ULONG dpvdo = 0, svid = 0;
    if (Vdm(0xff00, 1, 0, NULL, 0, r, &nr) && nr >= 4) { Put(L"AdapterVid", r[1] & 0xffff); Put(L"AdapterPid", r[3] >> 16); }
    if (Vdm(0xff00, 2, 0, NULL, 0, r, &nr))
        for (ULONG i = 1; i < nr; i++) if (r[i] >> 16 == 0xff01 || (r[i] & 0xffff) == 0xff01) svid = 0xff01;
    if (!svid) return 82;
    if (Vdm(0xff01, 3, 0, NULL, 0, r, &nr) && nr >= 2) dpvdo = r[1];
    if (!dpvdo) return 83;
    ULONG pins = dpvdo >> 6 & 1 ? dpvdo >> 16 & 0xff : dpvdo >> 8 & 0xff, pin = pins & 4 ? 4 : pins & 0x10 ? 0x10 : pins & 8 ? 8 : 0;
    if (!pin) return 84;
    if (!Vdm(0xff01, 4, 1, NULL, 0, r, &nr)) return 85;
    ULONG st = 1, status = 0;
    if (Vdm(0xff01, 0x10, 1, &st, 1, r, &nr) && nr >= 2) { status = r[1]; SayDpStatus("adapter", status); }
    ULONG cfg = pin << 8 | 1u << 2 | 2u;
    if (!Vdm(0xff01, 0x11, 1, &cfg, 1, r, &nr)) return 86;
    KCc = misc >> 1 & 1;
    KPin = pin == 4 ? 3 : pin == 8 ? 4 : 5;   /* Qualcomm DPAM numbering: A 1, B 2, C 3, D 4, E 5 */
    Say("[%5lu] keeper: DP configured %08lx, orientation CC%lu, pin %c\n", Now() - T0, cfg, KCc + 1, pin == 4 ? 'C' : pin == 8 ? 'D' : 'E');
    ULONG routed=FsaSet(KCc ? 2 : 1);
    if (routed) {
        FsaSet(0);
        NativeConfigured=FALSE;
        NativePublish(FALSE);
        return 87;
    }
    Put(L"DpConfigured", cfg); Put(L"DpActive", 1);
    NativeConfigured=TRUE;
    NativePublish(FALSE);
    if (status >> 7 & 1) KHpdSet(1, 0);
    return 0;
}
/* in the mode: answer whatever the adapter sends; FALSE = start over (hard reset) */
static BOOLEAN KService(VOID)
{
    USHORT hdr; ULONG obj[7], took, frame;
    for (ULONG k = 0; k < 4 && PdRecv(&hdr, obj, &frame); k++) {   /* one INT_LATCHED read when nothing is pending */
        SayMsg("RX", hdr, obj);
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
        if (n && type == 15) {
            ULONG cmd = obj[0] & 0x1f, ct = obj[0] >> 6 & 3;
            if (cmd == 6 && n >= 2) { SayDpStatus("Attention", obj[1]); KFlush(); KHpdSet(obj[1] >> 7 & 1, obj[1] >> 8 & 1); }
            else if (!ct && (obj[0] >> 15 & 1)) { ULONG nak = (obj[0] & ~0xc0u) | 2u << 6; PdSend(15, 1, &nak, &took); }
        } else if (n && type == 2) { PdSend(3, 0, NULL, &took); KSleep(30); PdSend(6, 0, NULL, &took); }
        else if (!n && type == 7) PdSend(1, 1, &KPdo, &took);                        /* Get_Source_Cap */
        else if (!n && type == 13) { PdSend(3, 0, NULL, &took); }                   /* Soft_Reset -> Accept */
        else if (!n && (type == 8 || type == 9 || type == 10 || type == 11)) PdSend(4, 0, NULL, &took);   /* sink caps / swaps: Reject */
    }
    if (GotHardReset) { GotHardReset = FALSE; return FALSE; }
    return TRUE;
}
/* on any bugcheck: VCONN off (software control, value 0) so a later 900E enumerates on a Mac cable (VCONN left on the
   adapter's Ra pin kept the Mac from seeing the phone). Only the page mapped at start is used: no mapping at HIGH_LEVEL. */
static KBUGCHECK_CALLBACK_RECORD KBugRec; static volatile UCHAR *KVconnPage;
static VOID KBugCheck(PVOID buf, ULONG len)
{
    UNREFERENCED_PARAMETER(buf); UNREFERENCED_PARAMETER(len);
    volatile UCHAR *w = KVconnPage; if (!w) return;
    Wr(w, 0x10, 0x01); Wr(w, 0, 0x46u << 4);
    for (ULONG i = 0; i < 2000 && !(Rd(w, 8) & 1); i++) KeStallExecutionProcessor(1);
}
static VOID KeeperMain(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetSystemAffinityThreadEx(0xf0);
    Tc = SpmiChannel(0x215, FALSE, NULL); TcW = SpmiChannel(0x215, TRUE, NULL);
    if (TcW >= 0) { KVconnPage = Page(SPMI_CHNLS + 0x10000ULL * (ULONG)TcW); KeInitializeCallbackRecord(&KBugRec);
                    Say("[%5lu] keeper: bugcheck VCONN-off callback %u\n", Now() - T0, KeRegisterBugCheckCallback(&KBugRec, KBugCheck, NULL, 0, (PUCHAR)"op8pdk")); }
    Say("[%5lu] keeper: typec channels %ld/%ld, pdphy %ld\n", Now() - T0, Tc, TcW, Pd);
    ULONG state = 0, retries = 0, gone = 0, tick = 0; BOOLEAN first = TRUE;   /* 0 idle, 2 DP active, 3 given up until detach */
    NativePublish(FALSE);
    while (!KStop) {
        if (NativeKeeper && InterlockedExchange(&NativeReplay,0)) NativePublish(FALSE);
        UCHAR misc = 0, s = 0;
        if (state == 2 && (++tick % 10)) {   /* in the mode: PD messages every 5 ms, the attach state every 50 ms */
            if (!KService()) { KTeardown("hard reset"); state = 0; KDetach(); KFlush(); continue; }
            if (At > 8192 || Now() - KLastFlush > 2000) KFlush();
            KSleep(5); continue;
        }
        BOOLEAN src = Tc >= 0 && Pd >= 0 && KSource(&misc);
        if (src) gone = 0;
        else if (misc == 0xee || (state == 2 && ++gone < 3)) { KSleep(20); continue; }   /* a failed read or one sample: not a detach */
        if (!src) {
            gone = 0;
            if (state == 2) KTeardown("detached");
            if (state) Say("[%5lu] keeper: idle (MISC %02x, SPMI read retries so far %lu)\n", Now() - T0, misc, SpmiFails);
            state = 0; if (Now() - KDetachAt > 4000) retries = 0; first = FALSE;
            KFlush(); KSleep(100); continue;
        }
        if (state == 0) {
            if (!KSettled(&misc, &s)) { KSleep(50); continue; }
            Say("[%5lu] keeper: source attach MISC %02x SRC %02x\n", Now() - T0, misc, s);
            if (!(s & 0x0c)) { Say("        not an Rd sink: left alone\n"); state = 3; continue; }
            if (first) { first = FALSE; KDetach(); continue; }
            KSleep(100);
            ULONG e = KNegotiate(misc, s);
            Put(L"Err", e);
            if (!e) { state = 2; Say("[%5lu] keeper: in DisplayPort mode\n", Now() - T0); }
            else {
                Say("[%5lu] keeper: negotiation failed %lu\n", Now() - T0, e);
                PdOff(); VconnOff();
                if (retries++ < 1) KDetach(); else state = 3;
            }
            KFlush(); continue;
        }
        if (state == 2) { KSleep(5); continue; }
        KSleep(100);
    }
    if (KVconnPage) KeDeregisterBugCheckCallback(&KBugRec);
    if (state == 2) KTeardown("stop");
    else if (state) { PdOff(); VconnOff(); }
    Say("[%5lu] keeper: stopped\n", Now() - T0);
    KFlush();
    PsTerminateSystemThread(STATUS_SUCCESS);
}
