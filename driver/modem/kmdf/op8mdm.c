/* SPDX-License-Identifier: MIT */
/*
 * op8mdm.c -- the SDX55 modem under Windows (KMDF 1.15, PCI\VEN_17CB&DEV_0306 on segment 2), as Windows' cellular interface:
 * a client of the mobile-broadband class extension (op8mbb.c: MBIM control messages; op8net.c: the session's adapter).
 *
 * This file is only the Windows side: BAR0, config space, device memory, the phone's partitions, a thread, the control
 * devices and the registry for what happened. The modem's start and work are in ../src (mdm_run.c).
 *
 * Order on D0Entry, on a thread of its own:
 *   1. the SMMU route of PCIe2 (streams 0x1D00, 0x1D01) is checked, read only: a valid stream-match entry that covers
 *      the stream, its S2CR naming a bank, that bank's CBAR "stage 1 with stage 2 bypass" (the firmware writes this at
 *      ExitBootServices). Without it nothing else runs: the modem's first DMA would fault (sCR0.USFCFG).
 *   2. the partitions modem_a and mdm1m9kefs1..3 found by their GPT names on the disks (\Device\HarddiskN\Partition0,
 *      opened for reading only; the volumes themselves are never opened, so no file system is mounted on them).
 *   3. 4 MB of physically contiguous memory below 4 GB, write-combined (Normal non-cacheable on ARM64), zeroed: all rings
 *      and buffers come from it; the device reaches it at its physical address (the route's bank does no translation).
 *   4. bus mastering on if Windows left it off; mdm_run().
 * On D0Exit: the thread is told to stop and waited for (mdm_run takes MHI down), bus mastering off, then the memory freed.
 *
 * No partition and no SMMU register is written. The registry gets, in the device's Device Parameters: Result (struct
 * mdm_result), Stage, Route (one word, see RouteCheck), RouteDetail, Parts, Log (the last lines), Heat; when the stage
 * changes, every QUIET_S seconds and at the end.
 *
 * Device Parameters read here, all absent by default:
 *   Watch      nonzero: every report (5 s) goes to the registry
 *   ReadyWait  seconds D0Entry waits for the modem's start (READY_WAIT_S). With 0 it returns at once, which makes Windows'
 *              boot shorter: Windows' first messages then wait in the queue until the modem's start is over
 *   Voice      1: the calls are read every second and their states logged (no number), 2: the ringing call is answered,
 *              3: every call is ended; 2 and 3 are taken once and 1 is put back
 *   ImsOff     1: without the "IMS data" service (../src/mdm_dcm.c). VoLTE then never registers and no call arrives
 *   Cycle, Rest, Link, Quiet, SimSlot: see where they are read
 *
 * \\.\Op8Phone, for a dialer program: the calls' states out, a dial, an answer, a hang-up, the earpiece in (PhoneIoctl).
 *   A dialled number is held in memory until the modem's thread has taken it, then wiped; it is never logged and never
 *   written to the registry. Emergency numbers are not dialled (mdm_dial_allowed).
 * \Callback\Op8Voice (../common/op8voice.h): the audio DSP's messages to and from op8adsp.sys, and whether a call wants
 *   its sound. The modem's MHI window is all memory below 4 GB, so that the DSP's own rings and the mailbox it shares with
 *   the modem lie in it: the PCIe streams pass the SMMU untranslated, so the modem reaches them at their physical addresses.
 * \\.\Op8Wifi, for the Wi-Fi calling service (PipeRead, PipeWrite): the modem's own Wi-Fi calling sends its packets on
 *   reverse links; the service reads them here, puts them on the Wi-Fi link and writes the answers back, and answers the
 *   modem's requests for a link (../inc/mdm.h, MDM_PIPE_*). Packets, addresses and the tunnel's keys pass through two rings
 *   in memory, wiped slot by slot as they are taken, and are never logged. With no program reading, the packets are dropped.
 *
 * The modem's message interrupt is taken: while Windows really sleeps it holds every ordinary timer still and wakes only
 * for interrupts, so a driver that only looks from time to time sees no call then. With the screen dark the thread looks
 * by itself only twice a second.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntdddisk.h>
#include <initguid.h>
#include <wdmguid.h>
#include "mdm.h"
#include "op8net.h"
#include "op8mbb.h"
#include "op8gnss.h"
#include "op8other.h"
#include "op8voice.h"
#include "op8wlan.h"

#define SAT_SLOTS                  8u
#define IOCTL_OP8_PHONE_STATE      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_OP8_PHONE_DIAL       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_ANSWER     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_END        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_SPEAKER    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_KEYS       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_MANAGE     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_USSD       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x807, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_USSD_STATE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x808, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_OP8_PHONE_LINE       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x809, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_PHONE_PARTIES    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80a, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_OP8_WIFI_TELL        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_WIFI_TRY         CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_WIFI_DIAG        CTL_CODE(FILE_DEVICE_UNKNOWN, 0x812, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_OP8_WIFI_PIPE_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x813, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_OP8_WIFI_PIPE_WRITE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x814, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define PIPE_SLOTS                 64u /* records waiting, each way */
#define PIPE_HEAD                  4u  /* a record as a program sees it: kind, link, length (2 bytes), then the bytes */
#define PIPE_HELD \
    (3 * 10000000ull) /* a program holds the pipe while a read of its waits or came this long ago at most */

struct pipe_slot {
    UCHAR kind, link;
    USHORT n;
    UCHAR d[MDM_PIPE_BYTES];
};

#define DIAG_RING 8192u /* kept messages of the modem's waiting for the program that reads them */
C_ASSERT(sizeof(struct mdm_diag_record) == 44);

#define POOL_BYTES   (4u << 20)
#define BOUNCE       (64u * 1024u)
#define LOG_LINES    200
#define LOG_LEN      176
#define SMMU_PHYS    0x15000000ULL
#define WATCH_S      90
#define QUIET_S      600 /* without Watch: Result, Stage and Log are written on a stage change and this often */
#define READY_WAIT_S 60  /* D0Entry waits this long at most for the modem's start (12 s when all is well) */

typedef struct {
    WDFDEVICE dev;
    volatile UCHAR *bar;
    ULONG bar_len;
    ULONG bar_bad; /* accesses outside BAR0, refused */
    BUS_INTERFACE_STANDARD bus;
    BOOLEAN bus_ok;
    USHORT command_before;
    PUCHAR pool;
    ULONGLONG pool_pa;
    SIZE_T pool_used;
    PKTHREAD thread;
    volatile LONG stop;
    FAST_MUTEX lock;

    struct {
        HANDLE h;
        ULONG sector;
    } disk[16];

    struct {
        int disk;
        ULONGLONG start;
    } part[MDM_PARTS];

    PUCHAR bounce;
    char log[LOG_LINES][LOG_LEN];
    ULONG log_count;
    PWCHAR log_w;
    ULONG route, route_detail[12];
    struct mdm_result result;
    struct mdm_platform plat;
    ULONGLONG seed;
    struct op8net *net;
    struct op8mbb *mbb;
    PKEVENT wake; /* Windows sent a packet or a message: the thread's sleep ends (op8other.c holds it) */
    KEVENT ready; /* the modem's start is over, well or not */
    ULONG ready_wait_ms;
    BOOLEAN started;  /* the modem's start is over (the thread's own copy of `ready`) */
    BOOLEAN fine;     /* the thread holds the 1 ms clock */
    BOOLEAN shown_ok; /* `shown` holds a report */
    struct mdm_rest rest;
    BOOLEAN rest_ok;
    struct mdm_link link; /* the PCIe link's power saving; the pages are mapped once it is asked for */
    volatile UCHAR *link_at[MDM_LINK_PAGES];
    /* the link off and on: its pages while it runs; no_bar: the modem must not be touched */
    volatile UCHAR *cycle_at[MDM_CY_PAGES];
    struct mdm_cycle cycle;
    BOOLEAN no_bar;
    ULONG port_looks, port_l1, port_state;
    PVOID screen_notice;  /* Windows says when the screen goes off and on */
    volatile LONG screen; /* 0 off, 1 on, 2 dimmed */
    volatile LONG interrupts, dark_interrupts;
    BOOLEAN quiet_trial;     /* Device Parameters\Quiet = 1: as with the screen dark, for measuring */
    struct mdm_result shown; /* the latest report, written or not */
    ULONGLONG put_at;        /* interrupt time of the last write of Result, 0 = never */
    ULONG put_stage;
    ULONGLONG bar_pa;
    /* the phone device (a dialer program) and the audio DSP's driver */
    KSPIN_LOCK side_lock; /* guards everything below */
    WDFDEVICE phone_dev;
    WDFDEVICE wifi_dev;       /* the Wi-Fi device (the system's programs only) */
    struct mdm_wifi wifi_ask; /* the Wi-Fi link as last told there; state 0 when the thread has taken it */
    volatile LONG wifi_ap_asked, wifi_ap_status; /* the adapter was asked for its access point, and how that went */
    struct mdm_try try_ask;                      /* a request to try, handed in there */
    BOOLEAN try_any;                             /* one waits for the thread */
    struct mdm_diag_record *diag_ring;           /* DIAG_RING of them, NULL when there was no memory */
    ULONG diag_head, diag_tail;                  /* counted up for ever; the ring holds head - tail */
    ULONG diag_lost;                             /* pushed out unread since the last reading */
    ULONG diag_ask; /* 1 ask the modem, 2 stop, 3 say the counts; 0 when the thread has taken it */
    /* the pipe: records from the modem for the program (up) and from the program for the modem (down) */
    struct pipe_slot *pipe_up, *pipe_down; /* PIPE_SLOTS each, one allocation; NULL when there was no memory */
    ULONG up_head, up_tail, down_head, down_tail;
    ULONG pipe_lost;        /* records for the program dropped: the ring was full */
    ULONGLONG pipe_read_at; /* interrupt time of the program's last read, 0 = never */
    WDFQUEUE pipe_queue;    /* the program's reads that wait for a record (not guarded: made once) */
    ULONG phone_ask;        /* MDM_PHONE_*, 0 when the thread has taken it */
    char phone_number[24];
    struct mdm_phone phone;     /* as the thread last said */
    struct mdm_parties parties; /* the calls' numbers, gone with the calls; for the dialer only */
    struct op8gnss *gnss;       /* the receiver for Windows' location service; NULL when it could not be made */
    ULONG ussd_ask, ussd_ask_n; /* MDM_USSD_*, 0 when the thread has taken it; its text's length */
    char ussd_text[MDM_USSD_TEXT + 1];
    struct mdm_ussd ussd; /* as the thread last said: the network's text, until a new code or the program's end of it */
    PCALLBACK_OBJECT voice_obj;
    PVOID voice_reg;

    struct {
        ULONG n;
        UCHAR d[OP8_VOICE_BYTES];
    } sat_in[SAT_SLOTS];

    ULONG sat_head, sat_tail, sat_lost;
    OP8_VOICE_STATE voice;     /* the DSP's driver's last answer */
    OP8_VOICE_MESSAGE sat_out; /* (the thread's own) */
} MDM;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MDM, Mdm)

typedef struct {
    MDM *m;
} PHONE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PHONE, Phone)

/* ---- log and registry ---- */

static void LogLine(void *ctx, const char *line)
{
    MDM *m = ctx;
    ULONG at = m->log_count % LOG_LINES, i = 0;
    LARGE_INTEGER t;
    KeQueryTickCount(&t);
    /* (milliseconds since boot, roughly: ticks of KeQueryTimeIncrement) */
    ULONGLONG ms = (ULONGLONG)t.QuadPart * KeQueryTimeIncrement() / 10000;
    char stamp[16];
    int n = 0;
    for (ULONGLONG v = ms, d = 1000000000ULL; d; d /= 10) {
        if (v / d || n || d == 1)
            stamp[n++] = (char)('0' + v / d % 10);
    }
    for (int k = 0; k < n && i < LOG_LEN - 2; k++)
        m->log[at][i++] = stamp[k];
    m->log[at][i++] = ' ';
    for (; *line && i < LOG_LEN - 1; line++)
        m->log[at][i++] = *line;
    m->log[at][i] = 0;
    m->log_count++;
}

static void LogPrint(MDM *m, const char *f, ...)
{
    char line[LOG_LEN];
    va_list a;
    va_start(a, f);
    vsnprintf(line, sizeof(line), f, a);
    va_end(a);
    LogLine(m, line);
}

static NTSTATUS SaveValue(MDM *m, PCWSTR name, ULONG type, const void *value, ULONG bytes)
{
    WDFKEY key;
    UNICODE_STRING n;
    NTSTATUS s =
        WdfDeviceOpenRegistryKey(m->dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(s))
        return s;
    RtlInitUnicodeString(&n, name);
    s = WdfRegistryAssignValue(key, &n, type, bytes, (PVOID)value);
    WdfRegistryClose(key);
    return s;
}

static void PutLog(MDM *m)
{
    ULONG first = m->log_count > LOG_LINES ? m->log_count - LOG_LINES : 0, w = 0;
    if (!m->log_w)
        return;
    for (ULONG k = first; k < m->log_count; k++) {
        const char *l = m->log[k % LOG_LINES];
        for (; *l; l++)
            m->log_w[w++] = (WCHAR)(UCHAR)*l;
        m->log_w[w++] = 0;
    }
    m->log_w[w++] = 0;
    SaveValue(m, L"Log", REG_MULTI_SZ, m->log_w, w * sizeof(WCHAR));
}

/* A number of the device's Device Parameters, `absent` when it is not there. */
static ULONG Parameter(MDM *m, PCWSTR name, ULONG absent)
{
    WDFKEY key;
    UNICODE_STRING n;
    ULONG v = absent;
    if (!NT_SUCCESS(
            WdfDeviceOpenRegistryKey(m->dev, PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return absent;
    RtlInitUnicodeString(&n, name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &n, &v)))
        v = absent;
    WdfRegistryClose(key);
    return v;
}

/* Device Parameters\Watch, absent by default: nonzero = every report goes to the registry */
static BOOLEAN Watch(MDM *m) { return Parameter(m, L"Watch", 0) != 0; }

/* Device Parameters\ImsOff set: the IMS data service is not offered to the modem (read at the modem's start) */
static bool ImsOff(void *ctx) { return Parameter((MDM *)ctx, L"ImsOff", 0) != 0; }

/* Device Parameters\Voice (the call test): what is asked; "answer" and "end" are asked once */
static uint32_t VoiceTake(void *ctx)
{
    MDM *m = ctx;
    ULONG v = Parameter(m, L"Voice", 0);
    WDFKEY key;
    UNICODE_STRING n;
    if (v > 3)
        return 0;
    if (v < 2)
        return v;
    if (!NT_SUCCESS(
            WdfDeviceOpenRegistryKey(m->dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return 1; /* (it cannot be taken back: not acted on, or it would be acted on every second) */
    RtlInitUnicodeString(&n, L"Voice");
    if (!NT_SUCCESS(WdfRegistryAssignULong(key, &n, 1)))
        v = 1;
    WdfRegistryClose(key);
    return v;
}

/* Device Parameters\Rest = 0: the modem is held awake as before (for comparing); absent: it rests when idle */
static uint32_t LinkRead(void *ctx, unsigned space, uint32_t at)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(((MDM *)ctx)->link_at[space] + at));
}

static void LinkWrite(void *ctx, unsigned space, uint32_t at, uint32_t v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(((MDM *)ctx)->link_at[space] + at), v);
}

static void LinkUnmap(MDM *m)
{
    for (ULONG i = 0; i < MDM_LINK_PAGES; i++) {
        if (m->link_at[i])
            MmUnmapIoSpace((PVOID)m->link_at[i], 0x1000);
        m->link_at[i] = NULL;
    }
}

/* Device Parameters\Link, for measuring: 0: the link as the firmware left it, 1: L1, 2 or absent: L1 and its substates.
   The port's registers are Windows' own, which leaves these alone because its table grants it no control. */
static void LinkStep(MDM *m, uint32_t want)
{
    static const ULONG pages[MDM_LINK_PAGES] = {
        0x64000000, 0x64100000, 0x01c10000, 0x01c13000}; /* the port, bus 1 device 0, the port's PARF, its counters */
    const struct mdm_link_ops ops = {m, LinkRead, LinkWrite};
    if (want == m->link.mode)
        return;
    for (ULONG i = 0; i < MDM_LINK_PAGES; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = pages[i];
        if (!m->link_at[i] && !(m->link_at[i] = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE)))
            return;
    }
    mdm_link_set(&m->link, &ops, want);
}

static void Sleep(ULONG us);

static uint32_t CycleRead(void *ctx, unsigned page, uint32_t at)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(((MDM *)ctx)->cycle_at[page] + at));
}

static void CycleWrite(void *ctx, unsigned page, uint32_t at, uint32_t v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(((MDM *)ctx)->cycle_at[page] + at), v);
}

static void CycleSleep(void *ctx, uint32_t us)
{
    UNREFERENCED_PARAMETER(ctx);
    Sleep(us);
}

/* The modem never lets its link rest until the link has been off once, so it is switched off and on at each start
   of its mission, as Android does. Device Parameters\Cycle, 0: not, 2: once now; absent or 1: at each start.
   CycleTries counts the tries that did not end well; it is on the disk before anything is touched, and after two of them
   in a row the link is left alone. */
#define CYCLE_TRIES 2

static bool CycleAsked(void *ctx, bool start)
{
    MDM *m = ctx;
    WDFKEY key;
    ULONG want = Parameter(m, L"Cycle", 1), tries = Parameter(m, L"CycleTries", 0), at_start = 1;
    if (want != (start ? 1u : 2u) ||
        (!start && !NT_SUCCESS(SaveValue(m, L"Cycle", REG_DWORD, &at_start, sizeof(at_start)))))
        return false;
    if (tries >= CYCLE_TRIES) {
        LogPrint(m, "link: not switched off and on: it went wrong %u times in a row", tries);
        return false;
    }
    tries++;
    if (!NT_SUCCESS(SaveValue(m, L"CycleTries", REG_DWORD, &tries, sizeof(tries))) ||
        !NT_SUCCESS(
            WdfDeviceOpenRegistryKey(m->dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return false;
    ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
    return true;
}

static uint32_t Cycle(void *ctx)
{
    /* PCIe 2 as in the board's device tree: the port, bus 1 device 0, its address windows, three pages of PARF, the PHY;
       the port's and the PHY's reset in GCC; the pin of the modem's PERST (85) in TLMM */
    static const ULONG pages[MDM_CY_PAGES] = {0x64000000, 0x64100000, 0x64001000, 0x01c10000, 0x01c11000,
                                              0x01c12000, 0x01c16000, 0x00106000, 0x0011f000, 0x0f555000};
    const struct mdm_cycle_ops ops = {ctx, CycleRead, CycleWrite, CycleSleep};
    MDM *m = ctx;
    BOOLEAN mapped = TRUE, ok = FALSE;
    ULONG none = 0;
    for (ULONG i = 0; i < MDM_CY_PAGES; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = pages[i];
        m->cycle_at[i] = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        mapped = mapped && m->cycle_at[i] != NULL;
    }
    if (mapped) {
        m->no_bar = TRUE;
        ok = mdm_link_cycle(&m->cycle, &ops);
        m->no_bar = !ok && m->cycle.state != MDM_CY_NOT_OURS;
        LogPrint(
            m,
            "link: state %u after %u, L23 %#x, %#x then %#x, up in %u, answered in %u, port state %#x, put back %u, differ %u (%#x %#x %#x)",
            m->cycle.state, m->cycle.attempts, m->cycle.l23, m->cycle.link_before, m->cycle.link_after,
            m->cycle.train_ms, m->cycle.answer_ms, m->cycle.ltssm, m->cycle.put_back, m->cycle.differ,
            m->cycle.differ_at[0], m->cycle.differ_at[1], m->cycle.differ_at[2]);
    }
    for (ULONG i = 0; i < MDM_CY_PAGES; i++) {
        if (m->cycle_at[i])
            MmUnmapIoSpace((PVOID)m->cycle_at[i], 0x1000);
        m->cycle_at[i] = NULL;
    }
    if (ok)
        SaveValue(m, L"CycleTries", REG_DWORD, &none, sizeof(none));
    return ok ? MDM_CYCLED_OK : m->no_bar ? MDM_CYCLED_LOST : MDM_CYCLED_NOTHING;
}

/* the port's own state, read 50 times in 1 ms: 0x11 the link works (L0), 0x13 and 0x14 it rests (L1) */
static void PortLook(MDM *m)
{
    for (ULONG i = 0; i < 50; i++) {
        m->port_state = LinkRead(m, MDM_LINK_PARF, 0x1b0);
        m->port_looks++;
        m->port_l1 += (m->port_state & 0x3f) == 0x13 || (m->port_state & 0x3f) == 0x14;
        KeStallExecutionProcessor(20);
    }
}

static bool AllowRest(void *ctx)
{
    LinkStep(ctx, Parameter((MDM *)ctx, L"Link", MDM_LINK_L1SS));
    ((MDM *)ctx)->quiet_trial = Parameter((MDM *)ctx, L"Quiet", 0) == 1;
    return Parameter((MDM *)ctx, L"Rest", 1) != 0;
}

/* The modem's own side of the PCIe link, read only: Link Control (ASPM: bits 0 and 1) and L1 PM Substates Control 1
   (bits 0 to 3); ~0 when the capability is not there. */
static void LinkLook(MDM *m, uint32_t *link, uint32_t *l1ss)
{
    UCHAR at = 0;
    USHORT v = 0;
    ULONG head = 0, far_at = 0x100;
    *link = *l1ss = 0xffffffffu;
    if (!m->bus_ok || m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &at, 0x34, 1) != 1)
        return;
    for (ULONG i = 0; i < 48 && at >= 0x40; i++) {
        UCHAR two[2] = {0, 0};
        at &= 0xfc;
        if (m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, two, at, 2) != 2)
            break;
        if (two[0] == 0x10) {
            if (m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &v, at + 0x10u, 2) == 2)
                *link = v;
            break;
        }
        at = two[1];
    }
    for (ULONG i = 0; i < 48 && far_at >= 0x100 && far_at <= 0xff0; i++) {
        if (m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &head, far_at, 4) != 4 || !head ||
            head == 0xffffffffu)
            break;
        if ((head & 0xffff) == 0x1e) {
            if (m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &head, far_at + 8, 4) == 4)
                *l1ss = head;
            break;
        }
        far_at = head >> 20 & 0xffc;
    }
}

/* Windows' word on the screen (GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed) */
static const GUID ScreenState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

static NTSTATUS ScreenNotice(LPCGUID setting, PVOID value, ULONG size, PVOID ctx)
{
    MDM *m = ctx;
    LONG now;
    UNREFERENCED_PARAMETER(setting);
    if (!value || size != sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;
    now = (LONG) * (ULONG *)value;
    if (InterlockedExchange(&m->screen, now) == 0 && now != 0)
        KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE); /* (what it shows is asked for at once) */
    return STATUS_SUCCESS;
}

static bool ScreenIsDark(void *ctx) { return ((MDM *)ctx)->screen == 0 || ((MDM *)ctx)->quiet_trial; }

/* a call comes in: as the power key does it (PonWake) */
static void Screen(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    PoSetSystemState(ES_USER_PRESENT | ES_DISPLAY_REQUIRED);
}

static void RestTell(void *ctx, const struct mdm_rest *rest)
{
    MDM *m = ctx;
    m->rest = *rest;
    m->rest_ok = TRUE;
}

/* the latest report, to the registry */
static void PutShown(MDM *m)
{
    if (m->rest_ok) {
        if (!m->no_bar)
            LinkLook(m, &m->rest.link_control, &m->rest.l1ss_control);
        if (m->link_at[MDM_LINK_COUNTS] && !m->no_bar) {
            PortLook(m);
            const struct mdm_link_ops ops = {m, LinkRead, LinkWrite};
            mdm_link_count(&m->link, &ops);
        }
        m->rest.link = m->link;
        m->rest.cycle = m->cycle;
        m->rest.port_looks = m->port_looks;
        m->rest.port_l1 = m->port_l1;
        m->rest.port_state = m->port_state;
        m->rest.interrupts = (ULONG)m->interrupts;
        m->rest.dark_interrupts = (ULONG)m->dark_interrupts;
        SaveValue(m, L"Heat", REG_BINARY, &m->rest, sizeof(m->rest));
    }
    SaveValue(m, L"Result", REG_BINARY, &m->shown, sizeof(m->shown));
    SaveValue(m, L"Stage", REG_DWORD, &m->shown.stage, sizeof(m->shown.stage));
    PutLog(m);
    m->put_at = KeQueryInterruptTime() | 1;
    m->put_stage = m->shown.stage;
}

static void Report(void *ctx, const struct mdm_result *r)
{
    MDM *m = ctx;
    struct mdm_result w = *r;
    struct op8net_counts c;
    struct op8mbb_counts b;
    /* the driver's own numbers */
    Op8NetCounts(m->net, &c);
    Op8MbbCounts(m->mbb, &b);
    w.net_adapter = b.adapter;
    w.net_adapters = c.adapters;
    w.net_asked = b.asked;
    w.net_tx_queues = c.tx_queues;
    w.net_rx_queues = c.rx_queues;
    w.net_tx_lost = c.tx_lost;
    w.net_rx_lost = c.rx_lost;
    w.mbb_in = b.in;
    w.mbb_fetched = b.out;
    w.mbb_refused = b.refused;
    w.mbb_lost = b.in_lost + b.out_lost;
    w.mbb_empty = b.empty;
    w.ready_wait_ms = m->ready_wait_ms;
    m->shown = w;
    m->shown_ok = TRUE;
    /* a system that keeps the driver is not written to every 5 s: see QUIET_S */
    if (!m->put_at || w.stage != m->put_stage || KeQueryInterruptTime() - m->put_at >= (ULONGLONG)QUIET_S * 10000000 ||
        Watch(m))
        PutShown(m);
}

/* ---- the MHI host's operations ---- */

static uint32_t OpRead(void *ctx, uint32_t off)
{
    MDM *m = ctx;
    if (off > m->bar_len - 4 || (off & 3)) {
        m->bar_bad++;
        return 0xffffffffu;
    }
    if (m->no_bar)
        return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(m->bar + off));
}

static void OpWrite(void *ctx, uint32_t off, uint32_t v)
{
    MDM *m = ctx;
    if (off > m->bar_len - 4 || (off & 3)) {
        m->bar_bad++;
        return;
    }
    if (m->no_bar)
        return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(m->bar + off), v);
}

/* from the pool: aligned in the device's (physical) addresses, zeroed already */
static void *OpAlloc(void *ctx, size_t size, size_t align, uint64_t *address)
{
    MDM *m = ctx;
    ULONGLONG at = (m->pool_pa + m->pool_used + align - 1) & ~(ULONGLONG)(align - 1);
    if (!m->pool || at + size > m->pool_pa + POOL_BYTES)
        return NULL;
    m->pool_used = (SIZE_T)(at + size - m->pool_pa);
    *address = at;
    return m->pool + (at - m->pool_pa);
}

static uint64_t OpNowNs(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    ULONG64 qpc;
    return KeQueryInterruptTimePrecise(&qpc) * 100;
}

static void OpLock(void *ctx) { ExAcquireFastMutex(&((MDM *)ctx)->lock); }

static void OpUnlock(void *ctx) { ExReleaseFastMutex(&((MDM *)ctx)->lock); }

static void Sleep(ULONG us)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/* (the host's own waits: short ones spin, so that a full transfer ring does not cost a timer tick each time) */
static void OpPause(void *ctx, unsigned us)
{
    UNREFERENCED_PARAMETER(ctx);
    if (us < 1000)
        KeStallExecutionProcessor(us);
    else
        Sleep(us);
}

static void OpRandom(void *ctx, void *bytes, size_t n)
{
    MDM *m = ctx;
    for (size_t i = 0; i < n; i++) {
        m->seed = m->seed * 6364136223846793005ULL + 1442695040888963407ULL;
        ((UCHAR *)bytes)[i] = (UCHAR)(m->seed >> 56);
    }
}

static void OpStatus(void *ctx, enum hk_mhi_status what)
{
    UNREFERENCED_PARAMETER(ctx);
    mdm_status(what);
}

static void OpReceive(void *ctx, unsigned ch, const void *d, size_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    mdm_receive(ch, d, n);
}

/* (dma_free: the host never frees; the pool goes at once on D0Exit) */
static const struct hk_mhi_ops ops = {
    .read = OpRead,
    .write = OpWrite,
    .dma_alloc = OpAlloc,
    .nanoseconds = OpNowNs,
    .lock = OpLock,
    .unlock = OpUnlock,
    .pause = OpPause,
    .random = OpRandom,
    .say = LogLine,
    .status = OpStatus,
    .receive = OpReceive,
};

/* ---- the platform of mdm_run ---- */

static int PartRead(void *ctx, unsigned part, uint64_t off, void *dst, uint32_t len)
{
    MDM *m = ctx;
    int d = m->part[part].disk;
    ULONG sector;
    UCHAR *out = dst;
    if (d < 0 || !m->bounce)
        return ENODEV;
    sector = m->disk[d].sector;
    while (len) {
        ULONGLONG abs = m->part[part].start + off, base = abs & ~(ULONGLONG)(sector - 1);
        ULONG skip = (ULONG)(abs - base), take = BOUNCE - skip < len ? BOUNCE - skip : len;
        ULONG span = (skip + take + sector - 1) & ~(sector - 1);
        IO_STATUS_BLOCK io;
        LARGE_INTEGER at;
        NTSTATUS s;
        at.QuadPart = (LONGLONG)base;
        s = ZwReadFile(m->disk[d].h, NULL, NULL, NULL, &io, m->bounce, span, &at, NULL);
        if (!NT_SUCCESS(s) || io.Information != span) {
            LogPrint(m, "disk %d: read of %u bytes at %llu: %#x", d, span, base, s);
            return EIO;
        }
        memcpy(out, m->bounce + skip, take);
        out += take;
        off += take;
        len -= take;
    }
    return 0;
}

static void *PAlloc(void *ctx, size_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, n, 'mdm8');
}

static void PFree(void *ctx, void *p, size_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(n);
    ExFreePoolWithTag(p, 'mdm8');
}

static uint64_t PNowNs(void *ctx) { return OpNowNs(ctx); }

/* (a sleep ends early when Windows sends a packet or a message; every caller sleeps in a loop with its own deadline) */
static void PSleep(void *ctx, unsigned us)
{
    MDM *m = ctx;
    LARGE_INTEGER t;
    /* the 1 ms clock: for the modem's start and for short sleeps. An idle session asks for 10 ms and gets the system's
       own clock, so an idle phone is not held at 1000 clock interrupts a second. */
    BOOLEAN fine = !m->started || us < 10000;
    if (fine != m->fine) {
        ExSetTimerResolution(fine ? 10000 : 0, fine);
        m->fine = fine;
    }
    t.QuadPart = -(LONGLONG)us * 10;
    KeWaitForSingleObject(m->wake, Executive, KernelMode, FALSE, &t);
}

/* ---- Windows' cellular side, for mdm_run ---- */

static uint32_t MbimTake(void *ctx, uint8_t *message, uint32_t size)
{
    return Op8MbbTake(((MDM *)ctx)->mbb, message, size);
}

static void MbimGive(void *ctx, const uint8_t *message, uint32_t n) { Op8MbbGive(((MDM *)ctx)->mbb, message, n); }

/* the second interface, for the other card */
static uint32_t OtherTake(void *ctx, uint8_t *message, uint32_t size)
{
    UNREFERENCED_PARAMETER(ctx);
    return Op8OtherTake(message, size);
}

static void OtherGive(void *ctx, const uint8_t *message, uint32_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    Op8OtherGive(message, n);
}

static uint32_t NetTake(void *ctx, uint8_t *packet, uint32_t size)
{
    return Op8NetTake(((MDM *)ctx)->net, packet, size);
}

static void NetGive(void *ctx, const uint8_t *packet, uint32_t n) { Op8NetGive(((MDM *)ctx)->net, packet, n); }

static void NetLink(void *ctx, bool up) { Op8NetLink(((MDM *)ctx)->net, (BOOLEAN)up); }

static void Ready(void *ctx)
{
    MDM *m = ctx;
    m->started = TRUE;
    KeSetEvent(&m->ready, IO_NO_INCREMENT, FALSE);
}

static bool PStopping(void *ctx) { return ((MDM *)ctx)->stop != 0; }

/* GPS: Windows' clock in ms since 1970, 0 when it is before this driver's year (not set yet) */
static uint64_t PUtcMs(void *ctx)
{
    LARGE_INTEGER now;
    ULONGLONG ms;
    UNREFERENCED_PARAMETER(ctx);
    KeQuerySystemTimePrecise(&now);
    ms = ((ULONGLONG)now.QuadPart - 116444736000000000ull) / 10000;
    return ms > 1767225600000ull ? ms : 0; /* 2026-01-01 */
}

/* Windows' airplane mode, where Windows keeps it: the default
   value of RadioManagement\SystemRadioState (radiomgr's SYSTEM_RADIO_STATE: 0 radios allowed, 1 all off). Read only. True as
   well when it cannot be read: then a radio Windows turns off is off. */
static bool Airplane(void *ctx)
{
    static const WCHAR path[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\RadioManagement\\SystemRadioState";
    UCHAR room[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    KEY_VALUE_PARTIAL_INFORMATION *value = (KEY_VALUE_PARTIAL_INFORMATION *)room;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES at;
    HANDLE key;
    ULONG got = 0, state = 1;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(ctx);
    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&at, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &at)))
        return true;
    RtlInitUnicodeString(&name, L"");
    s = ZwQueryValueKey(key, &name, KeyValuePartialInformation, value, sizeof(room), &got);
    if (NT_SUCCESS(s) && value->Type == REG_DWORD && value->DataLength == sizeof(ULONG))
        RtlCopyMemory(&state, value->Data, sizeof(state));
    ZwClose(key);
    return state != 0;
}

/* Device Parameters\SimSlot: the card slot Windows chose last (1, 2), absent: none chosen */
static uint32_t SlotChosen(void *ctx) { return Parameter((MDM *)ctx, L"SimSlot", 0); }

static void SlotKeep(void *ctx, uint32_t slot)
{
    ULONG v = slot;
    SaveValue((MDM *)ctx, L"SimSlot", REG_DWORD, &v, sizeof(v));
}

static uint32_t LocWant(void *ctx)
{
    MDM *m = ctx;
    struct op8gnss_refused r;
    if (Op8GnssRefused(m->gnss, &r))
        LogPrint(m, "gps: a request of Windows refused: %#x (%u bytes in, %u out): %#x", r.code, r.in, r.out,
                 (ULONG)r.status);
    return Op8GnssWant(m->gnss);
}

static void LocTell(void *ctx, const struct mdm_fix *f) { Op8GnssTell(((MDM *)ctx)->gnss, f); }

/* ---- the phone device ---- */

/* what the dialer asked, once; the number leaves this structure with it */
static uint32_t PhoneTake(void *ctx, char *number, uint32_t size)
{
    MDM *m = ctx;
    KIRQL irql;
    uint32_t what;
    KeAcquireSpinLock(&m->side_lock, &irql);
    what = m->phone_ask;
    if ((what == MDM_PHONE_DIAL || what == MDM_PHONE_KEYS) && size >= sizeof(m->phone_number))
        RtlCopyMemory(number, m->phone_number, sizeof(m->phone_number));
    RtlSecureZeroMemory(m->phone_number, sizeof(m->phone_number));
    m->phone_ask = 0;
    KeReleaseSpinLock(&m->side_lock, irql);
    return what;
}

static void PhoneTell(void *ctx, const struct mdm_phone *phone)
{
    MDM *m = ctx;
    KIRQL irql;
    KeAcquireSpinLock(&m->side_lock, &irql);
    m->phone = *phone;
    KeReleaseSpinLock(&m->side_lock, irql);
}

static void PartyTell(void *ctx, const struct mdm_parties *parties)
{
    MDM *m = ctx;
    KIRQL irql;
    KeAcquireSpinLock(&m->side_lock, &irql);
    m->parties = *parties;
    KeReleaseSpinLock(&m->side_lock, irql);
}

/* what the dialer asked of USSD, once; the text leaves this structure with it */
static uint32_t UssdTake(void *ctx, char *text, uint32_t size, uint32_t *length)
{
    MDM *m = ctx;
    KIRQL irql;
    uint32_t what;
    KeAcquireSpinLock(&m->side_lock, &irql);
    what = m->ussd_ask;
    if (what && size >= sizeof(m->ussd_text)) {
        RtlCopyMemory(text, m->ussd_text, sizeof(m->ussd_text));
        *length = m->ussd_ask_n;
    }
    RtlSecureZeroMemory(m->ussd_text, sizeof(m->ussd_text));
    m->ussd_ask = m->ussd_ask_n = 0;
    KeReleaseSpinLock(&m->side_lock, irql);
    return what;
}

static void UssdTell(void *ctx, const struct mdm_ussd *u)
{
    MDM *m = ctx;
    KIRQL irql;
    KeAcquireSpinLock(&m->side_lock, &irql);
    m->ussd = *u;
    KeReleaseSpinLock(&m->side_lock, irql);
}

/* USSD : one byte, MDM_USSD_SEND, _ANSWER or _CANCEL, and the text after it. USSD_STATE: struct mdm_ussd out. */
static NTSTATUS UssdIoctl(MDM *m, WDFREQUEST request, size_t in_n, ULONG code, ULONG_PTR *done)
{
    NTSTATUS s;
    UCHAR *b = NULL;
    KIRQL irql;
    if (code == IOCTL_OP8_PHONE_USSD_STATE) {
        s = WdfRequestRetrieveOutputBuffer(request, sizeof(struct mdm_ussd), (PVOID *)&b, NULL);
        if (NT_SUCCESS(s)) {
            KeAcquireSpinLock(&m->side_lock, &irql);
            RtlCopyMemory(b, &m->ussd, sizeof(m->ussd));
            KeReleaseSpinLock(&m->side_lock, irql);
            *done = sizeof(struct mdm_ussd);
        }
        return s;
    }
    s = in_n >= 1 && in_n <= 1 + MDM_USSD_TEXT ? WdfRequestRetrieveInputBuffer(request, 1, (PVOID *)&b, NULL)
                                               : STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(s))
        return s;
    if (!(b[0] == MDM_USSD_SEND && mdm_ussd_allowed((char *)b + 1, (uint32_t)in_n - 1)) &&
        !(b[0] == MDM_USSD_ANSWER && mdm_ussd_answer_allowed((char *)b + 1, (uint32_t)in_n - 1)) &&
        !(b[0] == MDM_USSD_CANCEL && in_n == 1))
        s = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(s)) {
        KeAcquireSpinLock(&m->side_lock, &irql);
        if (!m->thread || m->stop) {
            s = STATUS_DEVICE_NOT_READY;
        } else if (m->ussd_ask) {
            s = STATUS_DEVICE_BUSY;
        } else {
            RtlCopyMemory(m->ussd_text, b + 1, in_n - 1);
            m->ussd_ask_n = (ULONG)in_n - 1;
            m->ussd_ask = b[0];
        }
        KeReleaseSpinLock(&m->side_lock, irql);
    }
    RtlSecureZeroMemory(b, in_n);
    if (NT_SUCCESS(s))
        KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE);
    return s;
}

/* STATE: struct mdm_phone out. DIAL: the number's characters in (1 to 23, no terminator needed). ANSWER, END: nothing.
   KEYS : 1 to 20 keys of 0-9 * # in, sent one by one to the other side of the talking call; STATE's sound
   counts those the modem took and those it did not.
   SPEAKER: one ULONG in, 0 the earpiece; 1 hands-free (both speakers at the earpiece's level, the next call starts at the earpiece again). A request while the last one waits for the modem's thread
   is refused as busy; one with no modem's thread as not ready. The dial's outcome is read from STATE (dial, serial). */
static VOID PhoneIoctl(WDFQUEUE queue, WDFREQUEST request, size_t out_n, size_t in_n, ULONG code)
{
    MDM *m = Phone(WdfIoQueueGetDevice(queue))->m;
    NTSTATUS s = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR done = 0;
    PVOID buffer = NULL;
    KIRQL irql;
    ULONG ask = 0;
    if (code == IOCTL_OP8_PHONE_USSD || code == IOCTL_OP8_PHONE_USSD_STATE) {
        s = UssdIoctl(m, request, in_n, code, &done);
        WdfRequestCompleteWithInformation(request, s, done);
        return;
    }
    if (code == IOCTL_OP8_PHONE_STATE) {
        /* (a dialer from before the two cards has the shorter structure) */
        size_t size =
            out_n < sizeof(struct mdm_phone) ? FIELD_OFFSET(struct mdm_phone, line) : sizeof(struct mdm_phone);
        s = WdfRequestRetrieveOutputBuffer(request, size, &buffer, NULL);
        if (NT_SUCCESS(s)) {
            KeAcquireSpinLock(&m->side_lock, &irql);
            RtlCopyMemory(buffer, &m->phone, size);
            KeReleaseSpinLock(&m->side_lock, irql);
            ((struct mdm_phone *)buffer)->sound |= (m->voice.Sound & 0xffu) << 8 | (m->voice.Route & 0xffu) << 16;
            done = size;
        }
        WdfRequestCompleteWithInformation(request, s, done);
        return;
    }
    if (code == IOCTL_OP8_PHONE_PARTIES) { /* struct mdm_parties out */
        s = WdfRequestRetrieveOutputBuffer(request, sizeof(struct mdm_parties), &buffer, NULL);
        if (NT_SUCCESS(s)) {
            KeAcquireSpinLock(&m->side_lock, &irql);
            RtlCopyMemory(buffer, &m->parties, sizeof(m->parties));
            KeReleaseSpinLock(&m->side_lock, irql);
            done = sizeof(m->parties);
        }
        WdfRequestCompleteWithInformation(request, s, done);
        return;
    }
    if (code == IOCTL_OP8_PHONE_DIAL) {
        s = in_n >= 1 && in_n < sizeof(m->phone_number) ? WdfRequestRetrieveInputBuffer(request, 1, &buffer, NULL)
                                                        : STATUS_INVALID_PARAMETER;
        ask = MDM_PHONE_DIAL;
    } else if (code == IOCTL_OP8_PHONE_ANSWER || code == IOCTL_OP8_PHONE_END) {
        s = STATUS_SUCCESS;
        ask = code == IOCTL_OP8_PHONE_ANSWER ? MDM_PHONE_ANSWER : MDM_PHONE_END;
    } else if (code == IOCTL_OP8_PHONE_KEYS) {
        /* 1 to 20 keys of 0-9 * # for the other side of the talking call; like a number, never kept or said */
        s = in_n >= 1 && in_n <= 20 ? WdfRequestRetrieveInputBuffer(request, 1, &buffer, NULL)
                                    : STATUS_INVALID_PARAMETER;
        for (size_t i = 0; NT_SUCCESS(s) && i < in_n; i++)
            if (!mdm_key_allowed(((char *)buffer)[i]))
                s = STATUS_INVALID_PARAMETER;
        ask = MDM_PHONE_KEYS;
    } else if (code == IOCTL_OP8_PHONE_MANAGE) {
        /* one ULONG: 1 the held or waiting call ended, 2 the talking one ended and the other taken, 3 swapped */
        s = WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &buffer, NULL);
        if (NT_SUCCESS(s) && (*(ULONG *)buffer < 1 || *(ULONG *)buffer > 3))
            s = STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(s))
            ask = MDM_PHONE_DROP_OTHER + *(ULONG *)buffer - 1;
    } else if (code == IOCTL_OP8_PHONE_LINE) {
        /* one ULONG: the slot calls, messages and codes go out by, 1 or 2; 0 the card Windows uses for data */
        s = WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &buffer, NULL);
        if (NT_SUCCESS(s) && *(ULONG *)buffer > 2)
            s = STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(s))
            ask = MDM_PHONE_LINE_ANY + *(ULONG *)buffer;
    } else if (code == IOCTL_OP8_PHONE_SPEAKER) {
        s = WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &buffer, NULL);
        /* (1: hands-free, both speakers at the earpiece's level: op8adsp's amp.inc says why. STATE says where the sound is) */
        ask = NT_SUCCESS(s) && *(ULONG *)buffer ? MDM_PHONE_SPEAKER : MDM_PHONE_EARPIECE;
    }
    if (NT_SUCCESS(s)) {
        KeAcquireSpinLock(&m->side_lock, &irql);
        if (!m->thread || m->stop) {
            s = STATUS_DEVICE_NOT_READY;
        } else if (m->phone_ask) {
            s = STATUS_DEVICE_BUSY;
        } else {
            RtlSecureZeroMemory(m->phone_number, sizeof(m->phone_number));
            if (ask == MDM_PHONE_DIAL || ask == MDM_PHONE_KEYS)
                RtlCopyMemory(m->phone_number, buffer, in_n);
            m->phone_ask = ask;
        }
        KeReleaseSpinLock(&m->side_lock, irql);
    }
    /* (the request's own copy of the number goes too: it is the buffer the I/O manager frees after this) */
    if ((code == IOCTL_OP8_PHONE_DIAL || code == IOCTL_OP8_PHONE_KEYS) && buffer)
        RtlSecureZeroMemory(buffer, in_n);
    if (NT_SUCCESS(s))
        KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE);
    WdfRequestCompleteWithInformation(request, s, 0);
}

/* ---- the Wi-Fi device ---- */

/* the Wi-Fi link as a program told it, once; it leaves this structure with the taking */
static bool WifiTake(void *ctx, struct mdm_wifi *w)
{
    MDM *m = ctx;
    KIRQL irql;
    bool any;
    KeAcquireSpinLock(&m->side_lock, &irql);
    any = m->wifi_ask.state != 0;
    if (any)
        *w = m->wifi_ask;
    RtlSecureZeroMemory(&m->wifi_ask, sizeof(m->wifi_ask));
    KeReleaseSpinLock(&m->side_lock, irql);
    if (InterlockedExchange(&m->wifi_ap_asked, 0))
        LogPrint(m, "wifi calling: the Wi-Fi adapter asked for its access point: %#x", (ULONG)m->wifi_ap_status);
    return any;
}

/* TELL: struct mdm_wifi in (and the adapter's GUID, for op8wlan.c). state 1 (the link is up) with an access point, an address, a name of at most 32 bytes and
   which of the MDM_WIFI_* notifications to add; state 2 (it is gone) or 3 (only say how the modem sees it) alone. A telling the thread has not taken yet is replaced by the next. Nothing of it is
   said or kept; the request's own copy is wiped. With no modem's thread: not ready. */
static bool TryTake(void *ctx, struct mdm_try *t)
{
    MDM *m = ctx;
    KIRQL irql;
    bool any;
    KeAcquireSpinLock(&m->side_lock, &irql);
    any = m->try_any;
    if (any)
        *t = m->try_ask;
    RtlSecureZeroMemory(&m->try_ask, sizeof(m->try_ask));
    m->try_any = FALSE;
    KeReleaseSpinLock(&m->side_lock, irql);
    return any;
}

/* what a program asked of the debug reader, once */
static uint32_t DiagTake(void *ctx)
{
    MDM *m = ctx;
    KIRQL irql;
    ULONG what;
    KeAcquireSpinLock(&m->side_lock, &irql);
    what = m->diag_ask;
    m->diag_ask = 0;
    KeReleaseSpinLock(&m->side_lock, irql);
    return what;
}

/* one allowed message of the modem's; with the ring full the oldest goes */
static void DiagKeep(void *ctx, const struct mdm_diag_record *r)
{
    MDM *m = ctx;
    KIRQL irql;
    if (!m->diag_ring)
        return;
    KeAcquireSpinLock(&m->side_lock, &irql);
    if (m->diag_head - m->diag_tail >= DIAG_RING) {
        m->diag_tail++;
        m->diag_lost++;
    }
    m->diag_ring[m->diag_head++ % DIAG_RING] = *r;
    KeReleaseSpinLock(&m->side_lock, irql);
}

/* ---- the pipe ---- */

/* a program holds the pipe: a read of its waits, or one came within the last 3 s */
static bool PipeHeld(void *ctx)
{
    MDM *m = ctx;
    ULONG waiting = 0;
    ULONGLONG at;
    KIRQL irql;
    if (!m->pipe_queue || !m->pipe_up)
        return false;
    WdfIoQueueGetState(m->pipe_queue, &waiting, NULL);
    KeAcquireSpinLock(&m->side_lock, &irql);
    at = m->pipe_read_at;
    KeReleaseSpinLock(&m->side_lock, irql);
    return waiting > 0 || (at && KeQueryInterruptTime() - at < PIPE_HELD);
}

/* both rings emptied and wiped (side_lock held) */
static void PipeWipe(MDM *m)
{
    RtlSecureZeroMemory(m->pipe_up, 2 * PIPE_SLOTS * sizeof(struct pipe_slot));
    m->up_head = m->up_tail = m->down_head = m->down_tail = 0;
}

/* as many whole records as fit, out of the ring and wiped there; how many bytes were written */
static size_t PipeCopy(MDM *m, PUCHAR out, size_t room)
{
    size_t used = 0;
    KIRQL irql;
    KeAcquireSpinLock(&m->side_lock, &irql);
    while (m->up_tail != m->up_head) {
        struct pipe_slot *k = &m->pipe_up[m->up_tail % PIPE_SLOTS];
        if (used + PIPE_HEAD + k->n > room)
            break;
        out[used] = k->kind;
        out[used + 1] = k->link;
        out[used + 2] = (UCHAR)k->n;
        out[used + 3] = (UCHAR)(k->n >> 8);
        RtlCopyMemory(out + used + PIPE_HEAD, k->d, k->n);
        used += PIPE_HEAD + k->n;
        RtlSecureZeroMemory(k, sizeof(*k));
        m->up_tail++;
    }
    m->pipe_read_at = KeQueryInterruptTime();
    KeReleaseSpinLock(&m->side_lock, irql);
    return used;
}

/* the reads that wait are answered while there are records */
static void PipePump(MDM *m)
{
    for (;;) {
        WDFREQUEST request;
        PVOID out = NULL;
        size_t room = 0;
        BOOLEAN any;
        KIRQL irql;
        KeAcquireSpinLock(&m->side_lock, &irql);
        any = m->up_tail != m->up_head;
        KeReleaseSpinLock(&m->side_lock, irql);
        if (!any || !NT_SUCCESS(WdfIoQueueRetrieveNextRequest(m->pipe_queue, &request)))
            return;
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(request, PIPE_HEAD + MDM_PIPE_BYTES, &out, &room)))
            WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, PipeCopy(m, out, room));
        else
            WdfRequestComplete(request, STATUS_BUFFER_TOO_SMALL);
    }
}

/* the modem's thread: one record for the program; false when nobody holds the pipe or it is full */
static bool PipeGive(void *ctx, uint8_t kind, uint8_t link, const uint8_t *d, uint32_t n)
{
    MDM *m = ctx;
    bool kept = false;
    KIRQL irql;
    if (n > MDM_PIPE_BYTES)
        return false;
    if (!PipeHeld(m)) { /* (nothing of a program that left stays in memory) */
        KeAcquireSpinLock(&m->side_lock, &irql);
        if (m->up_head != m->up_tail || m->down_head != m->down_tail)
            PipeWipe(m);
        KeReleaseSpinLock(&m->side_lock, irql);
        return false;
    }
    KeAcquireSpinLock(&m->side_lock, &irql);
    if (m->up_head - m->up_tail < PIPE_SLOTS) {
        struct pipe_slot *k = &m->pipe_up[m->up_head++ % PIPE_SLOTS];
        k->kind = kind;
        k->link = link;
        k->n = (USHORT)n;
        RtlCopyMemory(k->d, d, n);
        kept = true;
    } else {
        m->pipe_lost++;
    }
    KeReleaseSpinLock(&m->side_lock, irql);
    if (kept)
        PipePump(m);
    return kept;
}

/* the modem's thread: the next record the program wrote */
static bool PipeTake(void *ctx, uint8_t *kind, uint8_t *link, uint8_t *d, uint32_t size, uint32_t *n)
{
    MDM *m = ctx;
    bool any = false;
    KIRQL irql;
    KeAcquireSpinLock(&m->side_lock, &irql);
    if (m->pipe_down && m->down_tail != m->down_head) {
        struct pipe_slot *k = &m->pipe_down[m->down_tail++ % PIPE_SLOTS];
        if (k->n <= size) {
            *kind = k->kind;
            *link = k->link;
            *n = k->n;
            RtlCopyMemory(d, k->d, k->n);
            any = true;
        }
        RtlSecureZeroMemory(k, sizeof(*k));
    }
    KeReleaseSpinLock(&m->side_lock, irql);
    return any;
}

/* the modem's thread has ended: reads that wait are answered "not ready", and what was queued is wiped */
static void PipeEnd(MDM *m)
{
    WDFREQUEST request;
    KIRQL irql;
    if (!m->pipe_queue || !m->pipe_up)
        return;
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(m->pipe_queue, &request)))
        WdfRequestComplete(request, STATUS_DEVICE_NOT_READY);
    KeAcquireSpinLock(&m->side_lock, &irql);
    PipeWipe(m);
    m->pipe_read_at = 0;
    KeReleaseSpinLock(&m->side_lock, irql);
}

/* PIPE_READ: one ULONG in (0: answer at once, 1: wait for a record), room for the longest record at least out.
   Out: whole records, each kind, link, length (2 bytes, low first) and its bytes. A program's first read after
   nobody held the pipe starts with both rings empty: nothing of an earlier program's is left for it. */
static void PipeRead(MDM *m, WDFREQUEST request, size_t in_n)
{
    PVOID in = NULL, out = NULL;
    size_t room = 0, told;
    ULONG wait = 0;
    BOOLEAN ready, held;
    KIRQL irql;
    NTSTATUS s = in_n == sizeof(ULONG) && m->pipe_up && m->pipe_queue
                     ? WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &in, NULL)
                     : STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(s)) {
        wait = *(ULONG *)in;
        s = wait <= 1 ? WdfRequestRetrieveOutputBuffer(request, PIPE_HEAD + MDM_PIPE_BYTES, &out, &room)
                      : STATUS_INVALID_PARAMETER;
    }
    if (!NT_SUCCESS(s)) {
        WdfRequestComplete(request, s);
        return;
    }
    held = (BOOLEAN)PipeHeld(m);
    KeAcquireSpinLock(&m->side_lock, &irql);
    ready = m->thread && !m->stop;
    if (ready && !held)
        PipeWipe(m);
    if (ready)
        m->pipe_read_at = KeQueryInterruptTime();
    KeReleaseSpinLock(&m->side_lock, irql);
    if (!ready) {
        WdfRequestComplete(request, STATUS_DEVICE_NOT_READY);
        return;
    }
    told = PipeCopy(m, out, room);
    if (told || !wait) {
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, told);
        return;
    }
    s = WdfRequestForwardToIoQueue(request, m->pipe_queue);
    if (!NT_SUCCESS(s)) {
        WdfRequestComplete(request, s);
        return;
    }
    KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE); /* (the thread sees at once that the pipe is held) */
    PipePump(m);                                 /* (a record that came meanwhile) */
}

/* PIPE_WRITE: records in, all taken or none: a packet of 20 to 1500 bytes for a reverse link's mux, or a request
   for a reverse client (the modem's thread decides what passes: mdm_run.c). The request's own copy is wiped. */
static void PipeWrite(MDM *m, WDFREQUEST request, size_t in_n)
{
    PUCHAR in = NULL;
    ULONG count = 0;
    size_t at = 0;
    KIRQL irql;
    NTSTATUS s = in_n >= PIPE_HEAD && in_n <= PIPE_SLOTS * (PIPE_HEAD + MDM_PIPE_BYTES) && m->pipe_down
                     ? WdfRequestRetrieveInputBuffer(request, PIPE_HEAD, (PVOID *)&in, NULL)
                     : STATUS_INVALID_PARAMETER;
    while (NT_SUCCESS(s) && at < in_n) {
        size_t n = at + PIPE_HEAD <= in_n ? (size_t)(in[at + 2] | in[at + 3] << 8) : MDM_PIPE_BYTES + 1;
        if (n > MDM_PIPE_BYTES || at + PIPE_HEAD + n > in_n || in[at] > MDM_PIPE_QMI ||
            (in[at] == MDM_PIPE_PACKET && (n < 20 || n > 1500)))
            s = STATUS_INVALID_PARAMETER;
        at += PIPE_HEAD + n;
        count++;
    }
    if (NT_SUCCESS(s)) {
        KeAcquireSpinLock(&m->side_lock, &irql);
        if (!m->thread || m->stop) {
            s = STATUS_DEVICE_NOT_READY;
        } else if (m->down_head - m->down_tail + count > PIPE_SLOTS) {
            s = STATUS_DEVICE_BUSY;
        } else {
            for (at = 0; at < in_n;) {
                struct pipe_slot *k = &m->pipe_down[m->down_head++ % PIPE_SLOTS];
                k->kind = in[at];
                k->link = in[at + 1];
                k->n = (USHORT)(in[at + 2] | in[at + 3] << 8);
                RtlCopyMemory(k->d, in + at + PIPE_HEAD, k->n);
                at += PIPE_HEAD + k->n;
            }
        }
        KeReleaseSpinLock(&m->side_lock, irql);
    }
    if (in)
        RtlSecureZeroMemory(in, in_n);
    if (NT_SUCCESS(s))
        KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE);
    WdfRequestComplete(request, s);
}

/* DIAG: a 32-bit word in. 1 to 3, and 4 to 7 (enum mdm_trace_ask): handed to the thread (DiagTake). 0: the kept messages are read and leave the ring:
   out come two words (how many, how many were pushed out unread) and that many struct mdm_diag_record. */
static VOID WifiIoctl(WDFQUEUE queue, WDFREQUEST request, size_t out_n, size_t in_n, ULONG code)
{
    ULONG diag_what = 0, *diag_out = NULL;
    size_t diag_room = 0, told = 0;
    struct mdm_try *y = NULL;
    MDM *m = Phone(WdfIoQueueGetDevice(queue))->m;
    NTSTATUS s = STATUS_INVALID_DEVICE_REQUEST;
    struct mdm_wifi *w = NULL;
    PVOID buffer = NULL;
    KIRQL irql;
    if (code == IOCTL_OP8_WIFI_PIPE_READ) {
        PipeRead(m, request, in_n);
        return;
    }
    if (code == IOCTL_OP8_WIFI_PIPE_WRITE) {
        PipeWrite(m, request, in_n);
        return;
    }
    if (code == IOCTL_OP8_WIFI_TELL) {
        /* with the adapter's GUID behind it and no access point in it, the adapter is asked here */
        bool by_adapter = in_n == sizeof(*w) + sizeof(GUID);
        s = by_adapter || in_n == sizeof(*w) ? WdfRequestRetrieveInputBuffer(request, in_n, &buffer, NULL)
                                             : STATUS_INVALID_PARAMETER;
        w = buffer;
        if (NT_SUCCESS(s) && by_adapter && w->state == 1) {
            s = Op8WlanAccessPoint((const GUID *)(w + 1), w->ap);
            InterlockedExchange(&m->wifi_ap_status, s); /* (said by the modem's thread: the log has one writer) */
            InterlockedExchange(&m->wifi_ap_asked, 1);
        }
        if (NT_SUCCESS(s) && w->state != 2 && w->state != 3 &&
            !(w->state == 1 && w->address && w->ssid_n <= sizeof(w->ssid) && w->also <= MDM_WIFI_ALSO &&
              (w->ap[0] | w->ap[1] | w->ap[2] | w->ap[3] | w->ap[4] | w->ap[5])))
            s = STATUS_INVALID_PARAMETER;
    } else if (code == IOCTL_OP8_WIFI_TRY) {
        s = in_n == sizeof(*y) ? WdfRequestRetrieveInputBuffer(request, sizeof(*y), &buffer, NULL)
                               : STATUS_INVALID_PARAMETER;
        y = buffer;
        if (NT_SUCCESS(s) && (y->n > sizeof(y->tlvs) || !mdm_try_allowed(y->service, y->message)))
            s = STATUS_INVALID_PARAMETER;
        if (!NT_SUCCESS(s))
            y = NULL;
    } else if (code == IOCTL_OP8_WIFI_DIAG) {
        s = in_n == sizeof(ULONG) ? WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &buffer, NULL)
                                  : STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(s)) {
            diag_what = *(ULONG *)buffer;
            buffer = NULL; /* the answer goes into the same memory: nothing of it is wiped below */
            if (diag_what > MDM_TRACE_OFF)
                s = STATUS_INVALID_PARAMETER;
            else if (diag_what == 0)
                s = out_n >= 2 * sizeof(ULONG)
                        ? WdfRequestRetrieveOutputBuffer(request, 2 * sizeof(ULONG), (PVOID *)&diag_out, &diag_room)
                        : STATUS_BUFFER_TOO_SMALL;
        }
    }
    if (NT_SUCCESS(s)) {
        KeAcquireSpinLock(&m->side_lock, &irql);
        if (!m->thread || m->stop) {
            s = STATUS_DEVICE_NOT_READY;
        } else if (code == IOCTL_OP8_WIFI_DIAG && diag_what) {
            m->diag_ask = diag_what;
        } else if (code == IOCTL_OP8_WIFI_DIAG) {
            struct mdm_diag_record *to = (struct mdm_diag_record *)(diag_out + 2);
            ULONG room = (ULONG)((diag_room - 2 * sizeof(ULONG)) / sizeof(*to)), k = 0;
            while (m->diag_ring && k < room && m->diag_tail != m->diag_head)
                to[k++] = m->diag_ring[m->diag_tail++ % DIAG_RING];
            diag_out[0] = k;
            diag_out[1] = m->diag_lost;
            m->diag_lost = 0;
            told = 2 * sizeof(ULONG) + k * sizeof(*to);
        } else if (y) {
            if (m->try_any) {
                s = STATUS_DEVICE_BUSY;
            } else {
                m->try_ask = *y;
                m->try_any = TRUE;
            }
        } else {
            RtlSecureZeroMemory(&m->wifi_ask, sizeof(m->wifi_ask));
            if (w->state == 1)
                m->wifi_ask = *w;
            m->wifi_ask.state = w->state;
        }
        KeReleaseSpinLock(&m->side_lock, irql);
    }
    if (buffer)
        RtlSecureZeroMemory(buffer, in_n);
    if (NT_SUCCESS(s))
        KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE);
    WdfRequestCompleteWithInformation(request, s, NT_SUCCESS(s) ? told : 0);
}

/* A control device of this driver: its name, its link, who may open it, what answers its requests. NULL when it
   could not be made: the modem works as before without it, and why it is missing is said in the log. */
static WDFDEVICE ControlCreate(MDM *m, PCUNICODE_STRING name, PCUNICODE_STRING link, PCUNICODE_STRING sddl,
                               PFN_WDF_IO_QUEUE_IO_DEVICE_CONTROL ioctl, const char *what, WDFQUEUE *waiting)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queue;
    WDFDEVICE dev;
    NTSTATUS s;
    PWDFDEVICE_INIT init = WdfControlDeviceInitAllocate(WdfDeviceGetDriver(m->dev), sddl);
    if (!init) {
        LogPrint(m, "%s: no control device (no memory)", what);
        return NULL;
    }
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    s = WdfDeviceInitAssignName(init, name);
    if (NT_SUCCESS(s)) {
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, PHONE);
        s = WdfDeviceCreate(&init, &attrs, &dev);
    }
    if (!NT_SUCCESS(s)) {
        if (init)
            WdfDeviceInitFree(init);
        LogPrint(m, "%s: no control device: %#x", what, (ULONG)s);
        return NULL;
    }
    Phone(dev)->m = m;
    s = WdfDeviceCreateSymbolicLink(dev, link);
    if (NT_SUCCESS(s)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
        queue.EvtIoDeviceControl = ioctl;
        s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    }
    if (NT_SUCCESS(s) && waiting) { /* a second queue, for requests that wait until the driver has an answer */
        WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
        s = WdfIoQueueCreate(dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, waiting);
    }
    if (!NT_SUCCESS(s)) {
        if (waiting)
            *waiting = NULL;
        WdfObjectDelete(dev);
        LogPrint(m, "%s: the control device could not be finished: %#x", what, (ULONG)s);
        return NULL;
    }
    WdfControlFinishInitializing(dev);
    return dev;
}

/* \Device\Op8Phone, for the system, administrators and the user at the phone (a dialer). */
static void PhoneCreate(MDM *m)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\Op8Phone");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Op8Phone");
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)");
    m->phone_dev = ControlCreate(m, &name, &link, &sddl, PhoneIoctl, "phone", NULL);
}

/* \Device\Op8Wifi, for the system and administrators only: what is said there goes to the modem as the Wi-Fi link. */
static void WifiCreate(MDM *m)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\Op8Wifi");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Op8Wifi");
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    m->wifi_dev = ControlCreate(m, &name, &link, &sddl, WifiIoctl, "wifi", &m->pipe_queue);
}

/* ---- the audio DSP's driver (op8voice.h) ---- */

/* op8adsp's thread: a message of the DSP's for the modem's thread */
static VOID VoiceCallback(PVOID ctx, PVOID op, PVOID arg)
{
    MDM *m = ctx;
    OP8_VOICE_MESSAGE *g = arg;
    KIRQL irql;
    if ((ULONG_PTR)op != OP8_VOICE_TO_MODEM || !g || g->Magic != OP8_VOICE_MAGIC || !g->Length ||
        g->Length > OP8_VOICE_BYTES)
        return;
    KeAcquireSpinLock(&m->side_lock, &irql);
    if (m->sat_head - m->sat_tail < SAT_SLOTS) {
        m->sat_in[m->sat_head % SAT_SLOTS].n = g->Length;
        RtlCopyMemory(m->sat_in[m->sat_head % SAT_SLOTS].d, g->Data, g->Length);
        m->sat_head++;
        g->Taken = 1;
    } else {
        m->sat_lost++;
    }
    KeReleaseSpinLock(&m->side_lock, irql);
    KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE);
}

static void VoiceAttach(MDM *m)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS s;
    RtlInitUnicodeString(&n, OP8_VOICE_CALLBACK);
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    s = ExCreateCallback(&m->voice_obj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s))
        m->voice_reg = ExRegisterCallback(m->voice_obj, VoiceCallback, m);
    if (!m->voice_reg)
        LogPrint(m, "voice: no callback object (%#x): no call sound", (ULONG)s);
}

static void VoiceDetach(MDM *m)
{
    if (m->voice_reg)
        ExUnregisterCallback(m->voice_reg);
    if (m->voice_obj)
        ObDereferenceObject(m->voice_obj);
    m->voice_reg = NULL;
    m->voice_obj = NULL;
}

static bool SatOpen(void *ctx) { return ((MDM *)ctx)->voice.DspOpen != 0; }

static uint32_t SatTake(void *ctx, uint8_t *message, uint32_t size)
{
    MDM *m = ctx;
    KIRQL irql;
    uint32_t n = 0;
    KeAcquireSpinLock(&m->side_lock, &irql);
    if (m->sat_tail != m->sat_head) {
        n = m->sat_in[m->sat_tail % SAT_SLOTS].n;
        if (n <= size)
            RtlCopyMemory(message, m->sat_in[m->sat_tail % SAT_SLOTS].d, n);
        else
            n = 0;
        m->sat_tail++;
    }
    KeReleaseSpinLock(&m->side_lock, irql);
    return n;
}

static int SatGive(void *ctx, const uint8_t *message, uint32_t n)
{
    MDM *m = ctx;
    if (!m->voice_obj || n > OP8_VOICE_BYTES)
        return EIO;
    m->sat_out.Magic = OP8_VOICE_MAGIC;
    m->sat_out.Length = n;
    m->sat_out.Taken = 0;
    RtlCopyMemory(m->sat_out.Data, message, n);
    ExNotifyCallback(m->voice_obj, (PVOID)(ULONG_PTR)OP8_VOICE_TO_DSP, &m->sat_out);
    return m->sat_out.Taken ? 0 : EIO;
}

/* The DSP's driver told the modem's run and whether a call wants its sound; what it answers is kept, and said when it
   changes: whether the DSP's channel is open, the mailbox, how far the sound's path is. */
static void SatCall(void *ctx, uint32_t run, uint32_t call, bool speaker)
{
    MDM *m = ctx;
    OP8_VOICE_STATE v;
    if (!m->voice_obj)
        return;
    RtlZeroMemory(&v, sizeof(v));
    v.Magic = OP8_VOICE_MAGIC;
    v.Run = run;
    v.Call = call;
    v.Speaker = speaker;
    ExNotifyCallback(m->voice_obj, (PVOID)(ULONG_PTR)OP8_VOICE_MODEM, &v);
    if (v.DspOpen != m->voice.DspOpen || v.Mailbox != m->voice.Mailbox || v.Sound != m->voice.Sound ||
        v.Step != m->voice.Step || v.Status != m->voice.Status || v.Call != m->voice.Call ||
        v.Route != m->voice.Route || v.Speaker != m->voice.Speaker)
        LogPrint(
            m,
            "voice: call %u (by card), speaker %u; the DSP's driver: channel %s, mailbox %s, sound %u (0 down, 1 coming, 2 up, 3 failed), "
            "step %u, status %#x, on %u (1 the earpiece, 2 hands-free)",
            v.Call, v.Speaker, v.DspOpen ? "open" : "closed",
            !v.Mailbox         ? "not told"
            : v.Mailbox == run ? "told for this run"
                               : "told for another run",
            v.Sound, v.Step, v.Status, v.Route);
    m->voice = v;
}

/* ---- 1. the route ---- */

/*
 * Route word: 0x100 all streams routed; else 0x200 | reason: 1 GR0 not mapped, 2 unexpected ID registers, 3 GR1 not mapped,
 * 4 a stream has no valid entry, 5 a stream has more than one, 6 its S2CR faults or names no bank, 7 its bank's CBAR is not
 * "stage 1, stage 2 bypass". RouteDetail: sCR0, IDR0, IDR1, sGFSR, then per stream: SMR index, S2CR, CBAR (or ~0).
 */
static ULONG RouteCheck(MDM *m)
{
    static const ULONG sids[2] = {0x1D00, 0x1D01};
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *g0, *g1;
    ULONG scr0, idr0, idr1, page, groups, banks, why = 0;

    pa.QuadPart = SMMU_PHYS;
    g0 = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g0)
        return 0x201;
    scr0 = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0));
    idr0 = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0x20));
    idr1 = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0x24));
    m->route_detail[0] = scr0;
    m->route_detail[1] = idr0;
    m->route_detail[2] = idr1;
    m->route_detail[3] = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0x48));
    page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    groups = idr0 & 0xff;
    banks = idr1 & 0xff;
    if (idr0 == 0xffffffffu || groups == 0 || groups > 255 || banks == 0) {
        MmUnmapIoSpace((PVOID)g0, 0x1000);
        return 0x202;
    }
    pa.QuadPart = SMMU_PHYS + page;
    g1 = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g1) {
        MmUnmapIoSpace((PVOID)g0, 0x1000);
        return 0x203;
    }
    for (ULONG k = 0; k < 2 && !why; k++) {
        ULONG hits = 0, slot = ~0u, s2cr = ~0u, cbar = ~0u;
        for (ULONG i = 0; i < groups; i++) {
            ULONG smr = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0x800 + 4 * i));
            ULONG id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
            if (!(smr & 1u << 31) || ((id ^ sids[k]) & ~mask & 0x7fff))
                continue;
            hits++;
            slot = i;
        }
        if (hits == 1) {
            s2cr = READ_REGISTER_ULONG((volatile ULONG *)(g0 + 0xc00 + 4 * slot));
            if ((s2cr >> 16 & 3) == 0 && (s2cr & 0xff) < banks)
                cbar = READ_REGISTER_ULONG((volatile ULONG *)(g1 + 4 * (s2cr & 0xff)));
        }
        m->route_detail[4 + 4 * k] = sids[k];
        m->route_detail[5 + 4 * k] = slot;
        m->route_detail[6 + 4 * k] = s2cr;
        m->route_detail[7 + 4 * k] = cbar;
        why = hits == 0 ? 4 : hits > 1 ? 5 : cbar == ~0u ? 6 : (cbar >> 16 & 3) != 1 ? 7 : 0;
        LogPrint(m, "route: stream %#x: %u entries, slot %u, s2cr %#x, cbar %#x", sids[k], hits, slot, s2cr, cbar);
    }
    MmUnmapIoSpace((PVOID)g1, 0x1000);
    MmUnmapIoSpace((PVOID)g0, 0x1000);
    LogPrint(m, "route: sCR0 %#x IDR0 %#x IDR1 %#x sGFSR %#x: %s", scr0, idr0, idr1, m->route_detail[3],
             why ? "NOT ROUTED" : "routed");
    return why ? 0x200 | why : 0x100;
}

/* ---- 2. the partitions ---- */

static void DiskPath(PWCHAR out, ULONG n)
{
    static const WCHAR head[] = L"\\Device\\Harddisk", tail[] = L"\\Partition0";
    ULONG i = 0;
    for (ULONG k = 0; head[k]; k++)
        out[i++] = head[k];
    if (n >= 10)
        out[i++] = (WCHAR)(L'0' + n / 10);
    out[i++] = (WCHAR)(L'0' + n % 10);
    for (ULONG k = 0; tail[k]; k++)
        out[i++] = tail[k];
    out[i] = 0;
}

static BOOLEAN SameName(const WCHAR *gpt, const char *want)
{
    ULONG i = 0;
    for (; i < 36 && want[i]; i++) {
        WCHAR a = gpt[i], b = (WCHAR)want[i];
        if (a >= L'A' && a <= L'Z')
            a = (WCHAR)(a + 32);
        if (a != b)
            return FALSE;
    }
    return i == 36 || gpt[i] == 0;
}

static void FindParts(MDM *m)
{
    static const char *names[MDM_PARTS] = {"modem_a", "mdm1m9kefs1", "mdm1m9kefs2", "mdm1m9kefs3"};
    ULONG layout_bytes = 64 * 1024;
    PDRIVE_LAYOUT_INFORMATION_EX layout = ExAllocatePool2(POOL_FLAG_NON_PAGED, layout_bytes, 'mdm8');
    for (ULONG p = 0; p < MDM_PARTS; p++) {
        m->part[p].disk = -1;
        m->plat.part_bytes[p] = 0;
    }
    if (!layout)
        return;
    for (ULONG d = 0; d < 16; d++) {
        WCHAR path[48];
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK io;
        DISK_GEOMETRY_EX geo;
        HANDLE h;
        BOOLEAN used = FALSE;
        NTSTATUS s;
        DiskPath(path, d);
        RtlInitUnicodeString(&name, path);
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        s = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
        if (!NT_SUCCESS(s))
            continue;
        s = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo,
                                  sizeof(geo));
        if (NT_SUCCESS(s))
            s = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, layout,
                                      layout_bytes);
        if (NT_SUCCESS(s) && layout->PartitionStyle == PARTITION_STYLE_GPT && geo.Geometry.BytesPerSector >= 512 &&
            geo.Geometry.BytesPerSector <= BOUNCE &&
            !(geo.Geometry.BytesPerSector & (geo.Geometry.BytesPerSector - 1))) {
            for (ULONG e = 0; e < layout->PartitionCount; e++) {
                PPARTITION_INFORMATION_EX pe = &layout->PartitionEntry[e];
                for (ULONG p = 0; p < MDM_PARTS; p++) {
                    if (m->part[p].disk < 0 && SameName(pe->Gpt.Name, names[p])) {
                        m->part[p].disk = (int)d;
                        m->part[p].start = (ULONGLONG)pe->StartingOffset.QuadPart;
                        m->plat.part_bytes[p] = (ULONGLONG)pe->PartitionLength.QuadPart;
                        used = TRUE;
                        LogPrint(m, "part %s: disk %u, %llu bytes at %llu, sector %u", names[p], d,
                                 (ULONGLONG)pe->PartitionLength.QuadPart, (ULONGLONG)pe->StartingOffset.QuadPart,
                                 geo.Geometry.BytesPerSector);
                    }
                }
            }
        }
        if (used) {
            m->disk[d].h = h;
            m->disk[d].sector = geo.Geometry.BytesPerSector;
        } else {
            ZwClose(h);
        }
    }
    ExFreePoolWithTag(layout, 'mdm8');
}

/* ---- config space ---- */

static USHORT Command(MDM *m)
{
    USHORT c = 0xffff;
    if (m->bus_ok)
        m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &c, 4, 2);
    return c;
}

static void SetCommand(MDM *m, USHORT c)
{
    if (m->bus_ok)
        m->bus.SetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, &c, 4, 2);
}

/* ---- the thread ---- */

static VOID Worker(PVOID ctx)
{
    MDM *m = ctx;
    ULONG parts = 0;
    m->started = FALSE;
    ExSetTimerResolution(10000, TRUE);
    m->fine = TRUE;
    m->route = RouteCheck(m);
    SaveValue(m, L"Route", REG_DWORD, &m->route, sizeof(m->route));
    SaveValue(m, L"RouteDetail", REG_BINARY, m->route_detail, sizeof(m->route_detail));
    if (m->route == 0x100) {
        FindParts(m);
        for (ULONG p = 0; p < MDM_PARTS; p++)
            parts |= (m->part[p].disk >= 0 ? 1u : 0u) << p;
        SaveValue(m, L"Parts", REG_DWORD, &parts, sizeof(parts));
        m->bounce = ExAllocatePool2(POOL_FLAG_NON_PAGED, BOUNCE, 'mdm8');
        {
            PHYSICAL_ADDRESS low, high, none;
            low.QuadPart = 0;
            high.QuadPart = 0xffffffffLL;
            none.QuadPart = 0;
            m->pool = MmAllocateContiguousNodeMemory(POOL_BYTES, low, high, none, PAGE_READWRITE | PAGE_WRITECOMBINE,
                                                     MM_ANY_NODE_OK);
        }
        if (m->pool) {
            RtlZeroMemory(m->pool, POOL_BYTES);
            KeMemoryBarrier();
            m->pool_pa = (ULONGLONG)MmGetPhysicalAddress(m->pool).QuadPart;
            /* the window is all memory below 4 GB, where the pool is: see the top */
            m->plat.dma_start = 0;
            m->plat.dma_stop = 0xffffffffull;
            m->plat.bar_address = m->bar_pa;
            LogPrint(m, "pool: %u bytes at %#llx, the modem's window 0 to %#llx", POOL_BYTES, m->pool_pa,
                     m->plat.dma_stop);
        }
        m->command_before = Command(m);
        LogPrint(m, "pci command %#x, BAR0 %u bytes", m->command_before, m->bar_len);
        if (m->pool && m->bounce && (parts & 1) && m->command_before != 0xffff) {
            if (!(m->command_before & 4))
                SetCommand(m, m->command_before | 4);
            mdm_run(&m->result, &m->plat, &ops, m, WATCH_S);
        } else {
            LogPrint(m, "not started: pool %p, bounce %p, parts %#x", m->pool, m->bounce, parts);
        }
    }
    /* stopped, failed or never started: what is known is in the registry. Until D0Exit Windows' messages are still
       answered: there is no modem to open (mdm_idle). */
    Ready(m);
    mdm_idle(&m->result, &m->plat);
    Op8MbbServe(m->mbb, FALSE);
    if (m->bar_bad)
        LogPrint(m, "BAR0 accesses refused: %u", m->bar_bad);
    /* the end is always written: the last report if there was one, and the log */
    if (m->shown_ok)
        PutShown(m);
    else
        PutLog(m);
    if (m->fine)
        ExSetTimerResolution(0, FALSE);
    m->fine = FALSE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS D0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE from)
{
    MDM *m = Mdm(dev);
    HANDLE h;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(from);
    LARGE_INTEGER wait, t0, t1, hz;
    ULONG wait_s;
    if (m->thread)
        return STATUS_SUCCESS;
    m->stop = 0;
    /* no session yet, whatever the link was when the device last stopped */
    Op8NetLink(m->net, FALSE);
    KeClearEvent(&m->ready);
    Op8MbbServe(m->mbb, TRUE);
    s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Worker, m);
    if (!NT_SUCCESS(s)) {
        Op8MbbServe(m->mbb, FALSE);
        return s;
    }
    ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&m->thread, NULL);
    ZwClose(h);
    /* Windows' first MBIM message comes once this returns: wait for the modem's start, so that the answer is the
       modem's. Longer than that and Windows is answered when the start is over: its messages wait in the queue
       (op8mbb.c) for the thread. ReadyWait 0: no wait at all. */
    wait_s = Parameter(m, L"ReadyWait", READY_WAIT_S);
    if (wait_s > READY_WAIT_S)
        wait_s = READY_WAIT_S;
    m->ready_wait_ms = 0;
    if (!wait_s)
        return STATUS_SUCCESS;
    wait.QuadPart = -(LONGLONG)wait_s * 10000000;
    t0 = KeQueryPerformanceCounter(&hz);
    s = KeWaitForSingleObject(&m->ready, Executive, KernelMode, FALSE, &wait);
    t1 = KeQueryPerformanceCounter(NULL);
    m->ready_wait_ms = s == STATUS_SUCCESS ? (ULONG)((t1.QuadPart - t0.QuadPart) * 1000 / hz.QuadPart) : 0xffffffffu;
    return STATUS_SUCCESS;
}

static NTSTATUS D0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE to)
{
    MDM *m = Mdm(dev);
    UNREFERENCED_PARAMETER(to);
    if (!m->thread)
        return STATUS_SUCCESS;
    InterlockedExchange(&m->stop, 1);
    KeSetEvent(m->wake, IO_NO_INCREMENT, FALSE); /* (a sleeping thread sees the stop at once) */
    KeWaitForSingleObject(m->thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(m->thread);
    m->thread = NULL;
    PipeEnd(m);
    /* MHI is down (mdm_run's end): bus mastering off before the memory goes */
    if (m->bus_ok && !m->no_bar)
        SetCommand(m, (USHORT)(Command(m) & ~4));
    if (m->pool)
        MmFreeContiguousMemory(m->pool);
    m->pool = NULL;
    m->pool_used = 0;
    for (ULONG d = 0; d < 16; d++) {
        if (m->disk[d].h)
            ZwClose(m->disk[d].h);
        m->disk[d].h = NULL;
    }
    if (m->bounce)
        ExFreePoolWithTag(m->bounce, 'mdm8');
    m->bounce = NULL;
    return STATUS_SUCCESS;
}

/* ---- the modem's interrupt ---- */

typedef struct {
    MDM *m;
} CALL;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CALL, Call)

static BOOLEAN CallIsr(WDFINTERRUPT interrupt, ULONG message)
{
    MDM *m = Call(interrupt)->m;
    UNREFERENCED_PARAMETER(message);
    InterlockedIncrement(&m->interrupts);
    if (m->screen == 0)
        InterlockedIncrement(&m->dark_interrupts);
    WdfInterruptQueueDpcForIsr(interrupt);
    return TRUE;
}

static VOID CallDpc(WDFINTERRUPT interrupt, WDFOBJECT device)
{
    UNREFERENCED_PARAMETER(device);
    KeSetEvent(Call(interrupt)->m->wake, IO_NO_INCREMENT, FALSE);
}

static bool Called(void *ctx) { return ((MDM *)ctx)->interrupts != 0; }

/* Only a message interrupt: it is this device's alone and has nothing to acknowledge. Without one the thread looks as
   often as before. */
static VOID CallCreate(MDM *m, PCM_PARTIAL_RESOURCE_DESCRIPTOR raw, PCM_PARTIAL_RESOURCE_DESCRIPTOR translated)
{
    WDF_INTERRUPT_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFINTERRUPT interrupt;
    NTSTATUS s;
    if (!(raw->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)) {
        LogPrint(m, "the modem's interrupt is not a message: %#x, not used", raw->Flags);
        return;
    }
    WDF_INTERRUPT_CONFIG_INIT(&config, CallIsr, CallDpc);
    config.InterruptRaw = raw;
    config.InterruptTranslated = translated;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, CALL);
    s = WdfInterruptCreate(m->dev, &config, &attrs, &interrupt);
    if (NT_SUCCESS(s))
        Call(interrupt)->m = m;
    LogPrint(m, "the modem's interrupt: %#x, %u message(s)", (ULONG)s, raw->u.MessageInterrupt.Raw.MessageCount);
}

static NTSTATUS Prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    MDM *m = Mdm(dev);
    UCHAR cfg[0x40] = {0};
    ULONGLONG bar0;
    BOOLEAN called = FALSE;
    NTSTATUS s;

    s = WdfFdoQueryForInterface(dev, &GUID_BUS_INTERFACE_STANDARD, (PINTERFACE)&m->bus, sizeof(m->bus), 1, NULL);
    if (!NT_SUCCESS(s))
        return s;
    m->bus_ok = TRUE;
    if (m->bus.GetBusData(m->bus.Context, PCI_WHICHSPACE_CONFIG, cfg, 0, sizeof(cfg)) != sizeof(cfg))
        return STATUS_DEVICE_DATA_ERROR;
    if (*(ULONG *)cfg != 0x030617cbu)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    bar0 = *(ULONG *)(cfg + 0x10) & ~0xfull;
    if ((*(ULONG *)(cfg + 0x10) & 6) == 4)
        bar0 |= (ULONGLONG) * (ULONG *)(cfg + 0x14) << 32;
    for (ULONG i = 0; i < WdfCmResourceListGetCount(raw); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR a = WdfCmResourceListGetDescriptor(raw, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR b = WdfCmResourceListGetDescriptor(translated, i);
        ULONGLONG ra = 0, ta = 0, len;
        if (a && b && a->Type == CmResourceTypeInterrupt && !called) {
            called = TRUE;
            CallCreate(m, a, b);
        }
        if (!a || !b || a->Type != CmResourceTypeMemory || b->Type != CmResourceTypeMemory)
            continue;
        len = RtlCmDecodeMemIoResource(a, &ra);
        RtlCmDecodeMemIoResource(b, &ta);
        if (ra == bar0 && len >= 0x1000 && len <= 0x100000 && !m->bar) {
            PHYSICAL_ADDRESS pa;
            pa.QuadPart = (LONGLONG)ta;
            m->bar = MmMapIoSpaceEx(pa, (SIZE_T)len, PAGE_READWRITE | PAGE_NOCACHE);
            m->bar_len = (ULONG)len;
            m->bar_pa = ta;
        }
    }
    if (!m->bar)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Op8MbbPrepare(m->mbb);
    return STATUS_SUCCESS;
}

static NTSTATUS Release(WDFDEVICE dev, WDFCMRESLIST translated)
{
    MDM *m = Mdm(dev);
    UNREFERENCED_PARAMETER(translated);
    if (m->link_at[MDM_LINK_ROOT])
        LinkStep(m, MDM_LINK_OFF);
    LinkUnmap(m);
    if (m->bar)
        MmUnmapIoSpace((PVOID)m->bar, m->bar_len);
    m->bar = NULL;
    if (m->bus_ok && m->bus.InterfaceDereference)
        m->bus.InterfaceDereference(m->bus.Context);
    m->bus_ok = FALSE;
    return STATUS_SUCCESS;
}

/* The device is on its way out: the control device and the link to the DSP's driver go first (at passive level). */
static VOID DeviceCleanup(WDFOBJECT dev)
{
    MDM *m = Mdm((WDFDEVICE)dev);
    if (m->screen_notice)
        PoUnregisterPowerSettingCallback(m->screen_notice);
    m->screen_notice = NULL;
    if (m->phone_dev)
        WdfObjectDelete(m->phone_dev);
    m->phone_dev = NULL;
    if (m->wifi_dev)
        WdfObjectDelete(m->wifi_dev);
    m->wifi_dev = NULL;
    m->pipe_queue = NULL; /* (it went with its device; the modem's thread ended at D0Exit) */
    VoiceDetach(m);
}

/* The device object itself goes, after everything that hung on it (the adapter, its queues): what they pointed at. */
static VOID DeviceDestroy(WDFOBJECT dev)
{
    MDM *m = Mdm((WDFDEVICE)dev);
    if (m->log_w)
        ExFreePoolWithTag(m->log_w, 'mdm8');
    m->log_w = NULL;
    if (m->diag_ring)
        ExFreePoolWithTag(m->diag_ring, 'mdm8');
    m->diag_ring = NULL;
    if (m->pipe_up) {
        RtlSecureZeroMemory(m->pipe_up, 2 * PIPE_SLOTS * sizeof(struct pipe_slot));
        ExFreePoolWithTag(m->pipe_up, 'mdm8');
    }
    m->pipe_up = m->pipe_down = NULL;
    if (m->mbb)
        Op8MbbFree(m->mbb);
    m->mbb = NULL;
    if (m->net)
        Op8NetFree(m->net);
    m->net = NULL;
    if (m->gnss)
        Op8GnssFree(m->gnss);
    m->gnss = NULL;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE dev;
    MDM *m;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(driver);
    if (Op8OtherIs(init))
        return Op8OtherAdd(init);
    s = Op8MbbDeviceInit(init);
    if (!NT_SUCCESS(s))
        return s;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = Prepare;
    pnp.EvtDeviceReleaseHardware = Release;
    pnp.EvtDeviceD0Entry = D0Entry;
    pnp.EvtDeviceD0Exit = D0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MDM);
    attrs.EvtDestroyCallback = DeviceDestroy;
    attrs.EvtCleanupCallback = DeviceCleanup;
    s = WdfDeviceCreate(&init, &attrs, &dev);
    if (!NT_SUCCESS(s))
        return s;
    m = Mdm(dev);
    m->dev = dev;
    ExInitializeFastMutex(&m->lock);
    KeInitializeSpinLock(&m->side_lock);
    m->wake = Op8OtherWake();
    KeInitializeEvent(&m->ready, NotificationEvent, FALSE);
    m->screen = 1;
    /* the queues between Windows and the modem's thread; then the class extension is told our callbacks */
    s = Op8NetCreate(m->wake, &m->net);
    if (NT_SUCCESS(s))
        s = Op8MbbCreate(dev, m->wake, m->net, &m->mbb);
    if (!NT_SUCCESS(s))
        return s;
    m->seed = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    m->log_w = ExAllocatePool2(POOL_FLAG_NON_PAGED, (LOG_LINES * (LOG_LEN + 1) + 1) * sizeof(WCHAR), 'mdm8');
    m->diag_ring = ExAllocatePool2(POOL_FLAG_NON_PAGED, DIAG_RING * sizeof(struct mdm_diag_record), 'mdm8');
    m->pipe_up = ExAllocatePool2(POOL_FLAG_NON_PAGED, 2 * PIPE_SLOTS * sizeof(struct pipe_slot), 'mdm8');
    m->pipe_down = m->pipe_up ? m->pipe_up + PIPE_SLOTS : NULL;
    m->plat.ctx = m;
    m->plat.say = LogLine;
    m->plat.part_read = PartRead;
    m->plat.alloc = PAlloc;
    m->plat.free = PFree;
    m->plat.nanoseconds = PNowNs;
    m->plat.sleep_us = PSleep;
    m->plat.stopping = PStopping;
    m->plat.report = Report;
    m->plat.mbim_take = MbimTake;
    m->plat.mbim_give = MbimGive;
    m->plat.net_take = NetTake;
    m->plat.net_give = NetGive;
    m->plat.net_link = NetLink;
    m->plat.ready = Ready;
    m->plat.voice_take = VoiceTake;
    m->plat.rest = AllowRest;
    m->plat.rest_tell = RestTell;
    m->plat.cycle_asked = CycleAsked;
    m->plat.cycle = Cycle;
    m->plat.dark = ScreenIsDark;
    m->plat.called = Called;
    m->plat.screen = Screen;
    m->plat.ims_off = ImsOff;
    m->plat.phone_take = PhoneTake;
    m->plat.phone_tell = PhoneTell;
    m->plat.party_tell = PartyTell;
    m->plat.ussd_take = UssdTake;
    m->plat.ussd_tell = UssdTell;
    m->plat.wifi_take = WifiTake;
    m->plat.slot_chosen = SlotChosen;
    m->plat.airplane = Airplane;
    m->plat.slot_keep = SlotKeep;
    m->plat.try_take = TryTake;
    m->plat.diag_take = DiagTake;
    m->plat.diag_keep = DiagKeep;
    m->plat.sat_open = SatOpen;
    m->plat.sat_take = SatTake;
    m->plat.sat_give = SatGive;
    m->plat.sat_call = SatCall;
    for (ULONG p = 0; p < MDM_PARTS; p++)
        m->part[p].disk = -1;
    PhoneCreate(m);
    WifiCreate(m);
    s = Op8GnssCreate(dev, m->wake, &m->gnss);
    if (NT_SUCCESS(s)) {
        m->plat.loc_want = LocWant;
        m->plat.loc_tell = LocTell;
        m->plat.utc_ms = PUtcMs;
    } else {
        LogPrint(m, "gps: no receiver for Windows: %#x", (ULONG)s);
    }
    m->plat.other_take = OtherTake;
    m->plat.other_give = OtherGive;
    if (m->pipe_queue && m->pipe_up) { /* (without both there is no pipe: the modem's reverse packets are dropped) */
        m->plat.pipe_held = PipeHeld;
        m->plat.pipe_give = PipeGive;
        m->plat.pipe_take = PipeTake;
    }
    VoiceAttach(m);
    s = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev), &ScreenState, ScreenNotice, m,
                                       &m->screen_notice);
    if (!NT_SUCCESS(s)) { /* (then the screen counts as on: asked as often as before) */
        m->screen_notice = NULL;
        LogPrint(m, "the screen's state is not told: %#x", (ULONG)s);
    }
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    Op8OtherInit();
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
