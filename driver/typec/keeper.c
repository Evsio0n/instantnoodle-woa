/* SPDX-License-Identifier: MIT */
/* No PD negotiation while the phone sinks power. Poll Type-C on CPUs 4..7
 * and offer a single 5 V / 900 mA PDO to an attached Rd sink. Enter DP Alt
 * Mode for SVID 0xff01, route AUX, then forward HPD via GPU0.OPDN.
 * Record the negotiation result, adapter IDs, DP configuration and HPD
 * under the op8pdk service key. */
#include "op8pd.h"

static volatile LONG KStop; static KEVENT KWake;
static HANDLE KeeperThread;
static LONG Tc = -1, TcW = -1;
static ULONG KHpd, KHpdFailed, KCc, KPin, KDetachAt;

static VOID KSleep(ULONG ms) { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)ms * 10000; KeWaitForSingleObject(&KWake, Executive, KernelMode, FALSE, &d); }
static BOOLEAN KSource(UCHAR *misc) { UCHAR m = R8(Tc, 0x0b); if (misc) *misc = m; return m != 0xee && (m & 1) && (m >> 6 & 1); }
/* a settled source attach: attached, source role, debounce done (MISC bit3), any partner type bit in SRC_STATUS[4:0],
   same twice 50 ms apart. Rd is checked by the caller. */
static BOOLEAN KSettled(UCHAR *misc, UCHAR *src)
{
    UCHAR m1 = R8(Tc, 0x0b), s1 = R8(Tc, 0x08);
    if (s1 == 0xee) { *src = s1; return FALSE; }
    if (m1 == 0xee || (m1 & 0x49) != 0x49 || !(s1 & 0x1f)) return FALSE;
    KSleep(50);
    UCHAR m2 = R8(Tc, 0x0b), s2 = R8(Tc, 0x08);
    if (s2 == 0xee) { *src = s2; return FALSE; }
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
    /* Resend high with the current orientation after a failed low. */
    BOOLEAN needHigh = !KHpd || KHpdFailed == 0x95 || KHpdFailed == 0x92;
    ULONG ev = hpd && needHigh ? 0x92 : !hpd && KHpd ? 0x95 : hpd && irq ? 0x94 : 0;
    if (ev) {
        Say("[%5lu] keeper: sending %#lx to qcdx\n", Now() - T0, ev); KFlush();
        NTSTATUS st = GpuNotify(ev, KCc, KPin);
        for (ULONG i = 1; i < 3 && !NT_SUCCESS(st); i++) {
            KSleep(20);
            st = GpuNotify(ev, KCc, KPin);
        }
        if (!NT_SUCCESS(st)) {
            KHpdFailed = ev;
            Put(L"Err", 88);
            Say("[%5lu] keeper: HPD %#lx failed after 3 attempts (%08lx)\n", Now() - T0, ev, (ULONG)st);
            KFlush();
            return;
        }
        KFlush();
        if (KHpdFailed) { KHpdFailed = 0; Put(L"Err", 0); }
    }
    KHpd = hpd; Put(L"Hpd", hpd);
}
static VOID KTeardown(PCSTR why)
{
    Say("[%5lu] keeper: teardown (%s)\n", Now() - T0, why);
    if (KHpd) KHpdSet(0, 0);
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
    PdOn();
    BOOLEAN got = FALSE;
    for (ULONG i = 0; i < 50 && !got && !KStop; i++) {
        if (!KSource(NULL)) return 80;
        if (PdSend(1, 1, &KPdo, &took)) {
            ULONG t = Now();
            while (!got && Now() - t < 150) if (WaitMsg(10, &hdr, obj) && (hdr >> 12 & 7) && (hdr & 0x1f) == 2) got = TRUE;
        } else KSleep(150);
    }
    if (!got) return 81;
    /* Accept, then PS_RDY. The PMIC already supplies 5 V. */
    PdSend(3, 0, NULL, &took); KSleep(30); PdSend(6, 0, NULL, &took);
    while (WaitMsg(60, &hdr, obj)) {}

    /* Discover Identity and SVIDs, then take the first mode for DisplayPort. */
    ULONG dpvdo = 0, svid = 0;
    if (Vdm(0xff00, 1, 0, NULL, 0, r, &nr) && nr >= 4) { Put(L"AdapterVid", r[1] & 0xffff); Put(L"AdapterPid", r[3] >> 16); }
    if (Vdm(0xff00, 2, 0, NULL, 0, r, &nr))
        for (ULONG i = 1; i < nr; i++) if (r[i] >> 16 == 0xff01 || (r[i] & 0xffff) == 0xff01) svid = 0xff01;
    if (!svid) return 82;
    if (Vdm(0xff01, 3, 0, NULL, 0, r, &nr) && nr >= 2) dpvdo = r[1];
    if (!dpvdo) return 83;
    /* A plug reports UFP_D assignments in the DFP_D field (Linux DP_CAP_PIN_ASSIGN_UFP_D).
       Prefer pin C, then E, then D. */
    ULONG pins = dpvdo >> 6 & 1 ? dpvdo >> 16 & 0xff : dpvdo >> 8 & 0xff, pin = pins & 4 ? 4 : pins & 0x10 ? 0x10 : pins & 8 ? 8 : 0;
    if (!pin) return 84;
    if (!Vdm(0xff01, 4, 1, NULL, 0, r, &nr)) return 85;
    /* DP Status is optional here. Only a Configure ACK lets us route AUX. */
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
        return 87;
    }
    Put(L"DpConfigured", cfg); Put(L"DpActive", 1);
    if (status >> 7 & 1) KHpdSet(1, 0);
    return 0;
}
/* Process up to four messages per poll. A hard reset requests renegotiation. */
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
/* Switch VCONN off (software control, 0x01) on bugcheck. Use only the
   pre-mapped channel page at HIGH_LEVEL so the cable can enumerate after reset. */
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
    BOOLEAN registered = FALSE, srcFailed = FALSE;
    if (TcW >= 0) KVconnPage = Page(SPMI_CHNLS + 0x10000ULL * (ULONG)TcW);
    if (KVconnPage) {
        KeInitializeCallbackRecord(&KBugRec);
        registered = KeRegisterBugCheckCallback(&KBugRec, KBugCheck, NULL, 0, (PUCHAR)"op8pdk");
    }
    Say("[%5lu] keeper: bugcheck VCONN-off callback %u\n", Now() - T0, registered);
    Put(L"Err", registered ? 0 : 89);
    if (!registered) KFlush();
    Say("[%5lu] keeper: typec channels %ld/%ld, pdphy %ld\n", Now() - T0, Tc, TcW, Pd);
    ULONG state = 0, retries = 0, gone = 0, tick = 0; BOOLEAN first = TRUE;   /* 0 idle, 2 DP active, 3 given up until detach */
    while (!KStop) {
        UCHAR misc = 0, s = 0;
        if (state == 2 && (++tick % 10)) {   /* Check attach instead of servicing PD every tenth poll. */
            if (!KService()) { KTeardown("hard reset"); state = 0; KDetach(); KFlush(); continue; }
            if (At > 8192 || Now() - KLastFlush > 2000) KFlush();
            KSleep(5); continue;
        }
        BOOLEAN src = Tc >= 0 && Pd >= 0 && KSource(&misc);
        if (src) gone = 0;
        else if (misc == 0xee || (state == 2 && ++gone < 3)) { KSleep(20); continue; }   /* Ignore read failures and require three misses while active. */
        if (!src) {
            gone = 0; srcFailed = FALSE;
            if (state == 2) KTeardown("detached");
            if (state) Say("[%5lu] keeper: idle (MISC %02x, SPMI read retries so far %lu)\n", Now() - T0, misc, SpmiFails);
            state = 0; if (Now() - KDetachAt > 4000) retries = 0; first = FALSE;
            KFlush(); KSleep(100); continue;
        }
        if (state == 0) {
            if (!KSettled(&misc, &s)) {
                if (s == 0xee && !srcFailed) {
                    Put(L"Err", 90);
                    Say("[%5lu] keeper: SRC_STATUS read failed\n", Now() - T0); KFlush();
                }
                srcFailed = s == 0xee;
                KSleep(50); continue;
            }
            srcFailed = FALSE;
            Say("[%5lu] keeper: source attach MISC %02x SRC %02x\n", Now() - T0, misc, s);
            if (!(s & 0x0c)) { Say("        not an Rd sink: left alone\n"); state = 3; continue; }
            /* A sink present at startup may have timed out waiting for Source_Capabilities. */
            if (first) { first = FALSE; KDetach(); continue; }
            KSleep(100);
            if (!KHpd) KHpdFailed = 0;   /* A missed high belongs to the previous connection. */
            ULONG e = KNegotiate(misc, s);
            if (e || !KHpdFailed) Put(L"Err", e);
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
    if (registered) KeDeregisterBugCheckCallback(&KBugRec);
    if (state == 2) KTeardown("stop");
    else if (state) { PdOff(); VconnOff(); }
    Say("[%5lu] keeper: stopped\n", Now() - T0);
    KFlush();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS KeeperStart(VOID)
{
    KeInitializeEvent(&KWake, NotificationEvent, FALSE);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa,NULL,OBJ_KERNEL_HANDLE,NULL,NULL);
    return PsCreateSystemThread(&KeeperThread,SYNCHRONIZE,&oa,NULL,NULL,KeeperMain,NULL);
}

VOID KeeperStop(VOID)
{
    if (KeeperThread) {
        InterlockedExchange(&KStop, 1);
        KeSetEvent(&KWake, 0, FALSE);
        ZwWaitForSingleObject(KeeperThread, FALSE, NULL);
        ZwClose(KeeperThread);
        KeeperThread=NULL;
    }
}
