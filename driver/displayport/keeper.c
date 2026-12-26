/* SPDX-License-Identifier: MIT */
/* keeper.c -- one thread that watches the plug. Only when the phone powers what is plugged in (an adapter): contract,
   DisplayPort mode, side-band switch, PHY to DP, the display read over AUX, then the display driver told through the
   connector driver op8dpport. As a power sink (charger) it does nothing. */
#include "op8dp.h"
#include "portbus.h"

enum { IDLE, ACTIVE, GIVEN_UP };
#define MISC_ATTACHED   0x01u   /* Type-C MISC_STATUS (peripheral 0x215, 0x0b): attached, bit 1 CC2, bit 3 settled, bit 6 source */
#define MISC_CC2        0x02u
#define MISC_READY      0x49u

static KEVENT Wake;
static volatile LONG Stop, Replay;
static HANDLE Thread;
static LONG Tc = -1;
static ULONG Hpd, Cc, Pin, DetachedAt;
static BOOLEAN Configured, Shown, PhyTouched;
static OP8_DP_BUS_LEASE State, Resync;
static PVOID ResyncCall;
static KBUGCHECK_CALLBACK_RECORD BugRecord;
static volatile UCHAR *VconnPage;
static struct dp_panel_kept Panel;
static struct dp_phy_kept Kept;

/* ---- registers of the PHY and the DP block ---- */
static const struct { ULONGLONG pa; ULONG bytes; } Blocks[DP_BLOCKS] = {
    [DP_GCC] = {0x00100000, 0x10000}, [DP_DISPCC] = {0x0af00000, 0x4000}, [DP_AHB] = {0x0ae90000, 0x100}, [DP_AUX] = {0x0ae90200, 0x100},
    [DP_PHY] = {0x088eaa00, 0x200}, [DP_PLL] = {0x088ea000, 0x200}, [DP_COM] = {0x088e8000, 0x20}, [DP_USB] = {0x0a6f8800, 0x100},
    [DP_REFGEN] = {0x088e7000, 0x100}, [DP_LINK] = {0x0ae90400, 0x100}, [DP_TX0] = {0x088ea200, 0x100}, [DP_TX1] = {0x088ea600, 0x100},
    [DP_P0] = {0x0ae91000, 0x100}, [DP_INTF] = {0x0ae6b000, 0x300}, [DP_MDP] = {0x0ae01000, 0x100}, [DP_PANEL] = {0x0ae6b800, 0x300},
    [DP_CTL] = {0x0ae02000, 0xc00}};
static volatile UCHAR *Block[DP_BLOCKS];
static uint32_t IoRead(void *ctx, enum dp_block b, uint32_t o) { UNREFERENCED_PARAMETER(ctx); return Rd(Block[b], o); }
static void IoWrite(void *ctx, enum dp_block b, uint32_t o, uint32_t v) { UNREFERENCED_PARAMETER(ctx); Wr(Block[b], o, v); }
static VOID Sleep(ULONG ms)
{
    LARGE_INTEGER d;
    d.QuadPart = -(LONGLONG)ms * 10000;
    KeWaitForSingleObject(&Wake, Executive, KernelMode, FALSE, &d);
}
/* as Sleep, but a stop does not cut it short */
static VOID Pause(ULONG ms)
{
    LARGE_INTEGER d;
    d.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &d);
}
static void IoWait(void *ctx, uint32_t us)
{
    UNREFERENCED_PARAMETER(ctx);
    KeStallExecutionProcessor(us);
}
static const struct dp_io Io = {IoRead, IoWrite, IoWait, NULL};

/* ---- the connector driver (op8dpport): portbus.h and its README give the word ---- */
static VOID NTAPI AskedAgain(PVOID ctx, PVOID a, PVOID b)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
    InterlockedExchange(&Replay, 1);
}
static VOID Publish(BOOLEAN irq)
{
    ULONG word = 0;
    if (Configured && Shown)
        word = 1u | (Cc + 1) << 8 | Pin << 16 | (Hpd ? 2u : 0) | (Hpd && irq ? 4u : 0);
    ExNotifyCallback(State.Object, (PVOID)(ULONG_PTR)word, (PVOID)(ULONG_PTR)0x38504431);
    Put(L"Told", word);
}

/* ---- the plug ---- */
static UCHAR T8(UCHAR reg) { UCHAR v = 0xee; return SpmiRead(Tc, reg, &v) ? v : 0xee; }
static VOID VconnOff(VOID)
{
    UCHAR v;
    if (SpmiRead(Tc, 0x46, &v))
        SpmiWrite(Tc, 0x46, (UCHAR)((v & ~3) | 1));
}
/* A sink that waited too long for our offer gives up PD: off for 1.5 s, then it starts over. The port never stays off. */
static VOID Detach(VOID)
{
    UCHAR m = 0x10;
    ULONG t;
    SpmiRead(Tc, 0x44, &m);
    Say("[%5lu] plug: off for 1.5 s, so that the other side starts over\n", Now() - T0);
    SpmiWrite(Tc, 0x44, 0x01);
    Sleep(1500);
    for (t = Now(); !SpmiWrite(Tc, 0x44, m == 0x01 ? 0x10 : m) && Now() - t < 5000;)
        KeStallExecutionProcessor(1000);
    DetachedAt = Now();
}
/* on a crash: VCONN off, or the recovery mode is not seen by a computer afterwards. No mapping at this level. */
static VOID NTAPI OnCrash(PVOID buffer, ULONG length)
{
    ULONG k;
    UNREFERENCED_PARAMETER(buffer); UNREFERENCED_PARAMETER(length);
    Wr(VconnPage, 0x10, 0x01);
    Wr(VconnPage, 0, 0x46u << 4);
    for (k = 0; k < 2000 && !(Rd(VconnPage, 8) & 1); k++)
        KeStallExecutionProcessor(1);
}

/* ---- the display ---- */
static BOOLEAN AskDisplay(VOID)
{
    static UCHAR edid[128];
    UCHAR d[16] = {0}, on = 1;
    uint32_t raw = 0, w = 0, h = 0, f = 0;
    enum dp_aux_result r;
    BOOLEAN good = FALSE;
    dp_aux_start(&Io);
    r = dp_dpcd_write(&Io, 0x600, &on, 1, &raw);
    Say("[%5lu] aux: display awake: %u (causes %08x)\n", Now() - T0, r, raw);
    r = dp_dpcd_read(&Io, 0, d, 15, &raw);
    Put(L"Aux", r);
    if (r != DP_AUX_OK) {
        Say("[%5lu] aux: the display's abilities: %u (causes %08x)\n", Now() - T0, r, raw);
        return FALSE;
    }
    Say("[%5lu] aux: DPCD %02x, up to %u.%02u Gbit/s on %u lanes, port behind %02x\n", Now() - T0, d[0], d[1] * 27 / 100, d[1] * 27 % 100, d[2] & 0x1f, d[5]);
    Say("[%5lu] aux: abilities %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", Now() - T0, d[0], d[1], d[2], d[3], d[4], d[5], d[6],
        d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14]);
    Put(L"Rate", d[1]);
    Put(L"Lanes", d[2] & 0x1f);
    if ((d[14] & 0x80) && dp_dpcd_read(&Io, 0x2200, d, 16, &raw) == DP_AUX_OK)
        Say("[%5lu] aux: more abilities %02x %02x %02x %02x %02x %02x %02x\n", Now() - T0, d[0], d[1], d[2], d[3], d[4], d[5], d[6]);
    if (dp_dpcd_read(&Io, 0x200, d, 6, &raw) == DP_AUX_OK)
        Say("[%5lu] aux: %u displays behind it, status %02x %02x %02x %02x\n", Now() - T0, d[0] & 0x3f, d[2], d[3], d[4], d[5]);
    r = dp_edid_read(&Io, 0, edid, &raw);
    if (r == DP_AUX_OK)
        good = dp_edid_good(edid, 0);
    Put(L"EdidGood", good);
    if (good && dp_edid_mode(edid, &w, &h, &f)) {
        Put(L"Width", w);
        Put(L"Height", h);
    }
    Say("[%5lu] aux: EDID %u (causes %08x), %s, wants %u x %u at %u.%02u, %u more blocks\n", Now() - T0, r, raw, good ? "right" : "NOT right", w, h, f / 100,
        f % 100, good ? edid[126] : 0);
    RtlZeroMemory(edid, sizeof(edid));
    return TRUE;
}
static VOID HpdSet(ULONG hpd, BOOLEAN irq)
{
    BOOLEAN rose = hpd && !Hpd, fell = !hpd && Hpd;
    Hpd = hpd;
    Put(L"Hpd", hpd);
    if (rose && !AskDisplay()) {
        LogOut();
        return; /* a display that does not answer is not shown to Windows */
    }
    if (rose)
        Shown = Get(L"Tell", 0) == 1;
    if (Shown && (rose || fell || irq)) {
        Say("[%5lu] display driver told: %s%s\n", Now() - T0, hpd ? "a display is there" : "gone", irq ? ", it asks for attention" : "");
        LogOut();
        Publish(irq);
    }
    LogOut();
}
VOID MatchOutput(VOID)
{
    static ULONG lines;
    if (dp_match_output(&Io) && lines++ < 40)
        Say("[%5lu] pixel block: set as the display driver meant it\n", Now() - T0);
}

VOID GuardPanel(VOID)
{
    static ULONG lines;
    ULONG n = dp_panel_restore(&Io, &Panel);
    if (n && lines++ < 40)
        Say("[%5lu] panel: %lu of its tear check words had been changed, put back\n", Now() - T0, n);
}

static VOID LeaveMode(PCSTR why)
{
    BOOLEAN was = Shown;
    Say("[%5lu] leaving DisplayPort mode: %s\n", Now() - T0, why);
    Configured = FALSE;
    Hpd = 0;
    if (was) {
        Publish(FALSE);
        Pause(1000); /* the display driver stops its picture first */
        GuardPanel();
    }
    Shown = FALSE;
    if (PhyTouched && !dp_clocks_missing(&Io))
        dp_phy_to_usb(&Io, &Kept);
    PhyTouched = FALSE;
    PdOff();
    VconnOff();
    FsaSet(0);
    Put(L"Hpd", 0);
    Put(L"DpActive", 0);
}

static const ULONG Offer = 1u << 29 | 1u << 26 | 1u << 25 | 100u << 10 | 90u; /* 5 V 900 mA */

/* a settled adapter: contract, DisplayPort mode, switch, PHY. 0: in the mode */
static ULONG Negotiate(UCHAR misc, UCHAR src)
{
    USHORT header;
    ULONG o[7], n = 0, k, t, caps, pins, pin, status = 0, one = 1, config, missing;
    BOOLEAN got = FALSE;
    UCHAR v;
    if ((src & 4) && SpmiRead(Tc, 0x46, &v)) /* the adapter's own supply on the other CC pin */
        SpmiWrite(Tc, 0x46, (UCHAR)((v & ~7) | 3 | (misc & MISC_CC2 ? 0 : 4)));
    PdOn();
    for (k = 0; k < 50 && !got && !Stop; k++) {
        if ((T8(0x0b) & (MISC_ATTACHED | 0x40)) != (MISC_ATTACHED | 0x40))
            return 80;
        if (PdSend(1, 1, &Offer)) {
            for (t = Now(); !got && Now() - t < 150;)
                got = PdWait(10, &header, o) && (header >> 12 & 7) && (header & 0x1f) == 2;
        } else
            Sleep(150);
    }
    if (!got)
        return 81;
    PdSend(3, 0, NULL);
    Sleep(30);
    PdSend(6, 0, NULL);
    while (PdWait(60, &header, o))
        ;
    PdVdm(0xff00, 1, 0, NULL, o, &n);
    if (!PdVdm(0xff00, 2, 0, NULL, o, &n))
        return 82;
    for (k = 1, got = FALSE; k < n; k++)
        got |= o[k] >> 16 == 0xff01 || (o[k] & 0xffff) == 0xff01;
    if (!got)
        return 82;
    if (!PdVdm(0xff01, 3, 0, NULL, o, &n) || n < 2)
        return 83;
    caps = o[1];
    pins = caps >> 6 & 1 ? caps >> 16 & 0xff : caps >> 8 & 0xff;
    pin = pins & 4 ? 4 : pins & 0x10 ? 0x10 : 0; /* C or E: four lanes */
    if (!pin)
        return 84;
    if (!PdVdm(0xff01, 4, 1, NULL, o, &n))
        return 85;
    if (PdVdm(0xff01, 0x10, 1, &one, o, &n) && n >= 2)
        status = o[1];
    config = pin << 8 | 1u << 2 | 2;
    if (!PdVdm(0xff01, 0x11, 1, &config, o, &n))
        return 86;
    Cc = misc & MISC_CC2 ? 1 : 0;
    Pin = pin == 4 ? 3 : 5;
    Say("[%5lu] DisplayPort mode: plug side %lu, pins %c, status %08lx\n", Now() - T0, Cc + 1, pin == 4 ? 'C' : 'E', status);
    if (FsaSet(Cc ? 2 : 1))
        return 87;
    missing = dp_clocks_missing(&Io);
    if (missing) {
        Say("[%5lu] phy: clocks not on: %lx; nothing touched\n", Now() - T0, missing);
        return 88;
    }
    PhyTouched = TRUE;
    got = dp_phy_to_dp(&Io, &Kept, Cc);
    Say("[%5lu] phy: was mode %x (1 USB3, 2 DP) side %x, USB clock %x, reference current %x; now %s\n", Now() - T0, Kept.mode, Kept.typec, Kept.usb, Kept.refgen,
        got ? "DP" : "NOT DP");
    if (!got)
        return 89;
    Configured = TRUE;
    Put(L"DpActive", 1);
    if (status >> 7 & 1)
        HpdSet(1, FALSE);
    return 0;
}
/* in the mode: whatever the adapter says; FALSE: start over */
static BOOLEAN Serve(VOID)
{
    USHORT header;
    ULONG o[7], k, n, type, nak;
    for (k = 0; k < 4 && PdReceive(&header, o); k++) {
        n = header >> 12 & 7;
        type = header & 0x1f;
        if (n && type == 15 && (o[0] & 0x1f) == 6 && n >= 2)
            HpdSet(o[1] >> 7 & 1, (o[1] >> 8 & 1) != 0);
        else if (n && type == 15 && !(o[0] >> 6 & 3) && (o[0] >> 15 & 1)) {
            nak = (o[0] & ~0xc0u) | 2u << 6;
            PdSend(15, 1, &nak);
        } else if (n && type == 2) {
            PdSend(3, 0, NULL);
            Sleep(30);
            PdSend(6, 0, NULL);
        } else if (!n && type == 7)
            PdSend(1, 1, &Offer);
        else if (!n && type == 13)
            PdSend(3, 0, NULL);
        else if (!n && type >= 8 && type <= 11)
            PdSend(4, 0, NULL);
    }
    return !PdWasReset();
}


/* the picture as the display driver meant it, and one line for each change of the main link */
static VOID WatchLink(VOID)
{
    static ULONG last, lines;
    ULONG now;
    if (!Shown || dp_clocks_missing(&Io))
        return;
    MatchOutput();
    now = dp_link_now(&Io);
    if (now != last && lines++ < 200)
        Say("[%5lu] link: %s, %lu lanes, %s (%03lx)\n", Now() - T0, now & 1 ? "on" : "off", now >> 4 & 7,
            now >> 23 & 1 ? "picture" : now >> 24 & 1 ? "idle" : now >> 16 ? "training" : "nothing", now >> 16);
    last = now;
}
/* the PHY's two supplies, shared with others: only looked at */
static VOID SaySupplies(VOID)
{
    static const struct { ULONG peripheral; PCSTR name; } s[] = {{0x151, "L18A"}, {0x148, "L9A"}};
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(s); k++) {
        LONG c = SpmiChannel(s[k].peripheral, FALSE);
        UCHAR low = 0xee, high = 0xee, mode = 0xee, on = 0xee;
        SpmiRead(c, 0x40, &low);
        SpmiRead(c, 0x41, &high);
        SpmiRead(c, 0x45, &mode);
        SpmiRead(c, 0x46, &on);
        Say("[%5lu] supply %s: %u mV, mode %02x (7 full, 4 low), enable %02x\n", Now() - T0, s[k].name, low | high << 8, mode, on);
    }
}

static VOID KeeperMain(PVOID ctx)
{
    ULONG state = IDLE, tries = 0, gone = 0, tick = 0, e;
    BOOLEAN first = TRUE;
    UCHAR misc, src;
    UNREFERENCED_PARAMETER(ctx);
    KeSetSystemAffinityThreadEx(0xf0);
    Publish(FALSE);
    SaySupplies();
    Say("[%5lu] panel: its tear check %s\n", Now() - T0, dp_panel_keep(&Io, &Panel) ? "kept" : "NOT kept, not a panel's own values");
    while (!Stop) {
        if (InterlockedExchange(&Replay, 0))
            Publish(FALSE);
        GuardPanel();
        if (state == ACTIVE && ++tick % 10) { /* messages every 5 ms, the plug every 50 */
            if (!Serve()) {
                LeaveMode("hard reset");
                state = IDLE;
                Detach();
            }
            WatchLink();
            LogOut();
            Sleep(5);
            continue;
        }
        misc = T8(0x0b);
        if (misc == 0xee || (misc & (MISC_ATTACHED | 0x40)) != (MISC_ATTACHED | 0x40)) {
            if (misc == 0xee || (state == ACTIVE && ++gone < 3)) { /* unread, or not yet sure */
                Sleep(20);
                continue;
            }
            if (state == ACTIVE)
                LeaveMode("unplugged");
            if (state != IDLE)
                Say("[%5lu] plug: nothing there (%02x)\n", Now() - T0, misc);
            if (Now() - DetachedAt > 4000)
                tries = 0;
            state = IDLE;
            gone = 0;
            first = FALSE;
            LogOut();
            Sleep(200);
            continue;
        }
        gone = 0;
        if (state != IDLE) {
            Sleep(state == ACTIVE ? 5 : 200);
            continue;
        }
        src = T8(0x08);
        if ((misc & MISC_READY) != MISC_READY || src == 0xee || !(src & 0x1f)) {
            Sleep(50);
            continue;
        }
        if (!(src & 0x0c)) {
            Say("[%5lu] plug: not an adapter (%02x): left alone\n", Now() - T0, src);
            state = GIVEN_UP;
            continue;
        }
        if (first) {
            first = FALSE;
            Detach();
            continue;
        }
        Sleep(100);
        Say("[%5lu] plug: an adapter (%02x %02x)\n", Now() - T0, misc, src);
        KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY); /* the other side waits only milliseconds */
        e = Negotiate(misc, src);
        KeSetPriorityThread(KeGetCurrentThread(), 8);
        Put(L"Err", e);
        if (!e)
            state = ACTIVE;
        else {
            Say("[%5lu] no DisplayPort: step %lu\n", Now() - T0, e);
            if (e >= 87)
                LeaveMode("not complete");
            else {
                PdOff();
                VconnOff();
            }
            if (tries++ < 1)
                Detach();
            else
                state = GIVEN_UP;
        }
        LogOut();
    }
    if (state == ACTIVE)
        LeaveMode("stopped");
    Say("[%5lu] stopped\n", Now() - T0);
    LogOut();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Release(VOID)
{
    ULONG k;
    if (VconnPage)
        KeDeregisterBugCheckCallback(&BugRecord);
    VconnPage = NULL;
    if (ResyncCall)
        ExUnregisterCallback(ResyncCall);
    Op8DpBusClose(&Resync);
    Op8DpBusClose(&State);
    for (k = 0; k < DP_BLOCKS; k++)
        if (Block[k])
            MmUnmapIoSpace((PVOID)Block[k], Blocks[k].bytes);
    FsaUnmap();
    SpmiUnmap();
}
NTSTATUS KeeperStart(VOID)
{
    OBJECT_ATTRIBUTES oa;
    NTSTATUS s;
    ULONG k;
    KeInitializeEvent(&Wake, NotificationEvent, FALSE);
    KeInitializeCallbackRecord(&BugRecord);
    for (k = 0; k < DP_BLOCKS; k++)
        if (!(Block[k] = Map(Blocks[k].pa, Blocks[k].bytes)))
            goto poor;
    Tc = SpmiChannel(0x215, TRUE);
    if (Tc < 0 || !PdFind()) {
        Say("the power chip's Type-C or PD channel is not ours (%ld)\n", Tc);
        s = STATUS_DEVICE_NOT_READY;
        goto out;
    }
    s = Op8DpBusOpen(L"\\Callback\\Op8DpPort0StateV1", &State);
    if (NT_SUCCESS(s))
        s = Op8DpBusOpen(L"\\Callback\\Op8DpPort0ResyncV1", &Resync);
    if (!NT_SUCCESS(s))
        goto out;
    ResyncCall = ExRegisterCallback(Resync.Object, AskedAgain, NULL);
    VconnPage = SpmiWritePage(Tc);
    if (!ResyncCall || !VconnPage || !KeRegisterBugCheckCallback(&BugRecord, OnCrash, NULL, 0, (PUCHAR)"op8dp"))
        goto poor;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    s = PsCreateSystemThread(&Thread, SYNCHRONIZE, &oa, NULL, NULL, KeeperMain, NULL);
    if (NT_SUCCESS(s))
        return s;
    goto out;
poor:
    s = STATUS_INSUFFICIENT_RESOURCES;
out:
    Release();
    return s;
}
VOID KeeperStop(VOID)
{
    InterlockedExchange(&Stop, 1);
    KeSetEvent(&Wake, 0, FALSE);
    ZwWaitForSingleObject(Thread, FALSE, NULL);
    ZwClose(Thread);
    Release();
}
