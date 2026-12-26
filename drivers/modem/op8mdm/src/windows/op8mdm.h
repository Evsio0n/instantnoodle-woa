/* SPDX-License-Identifier: MIT */
/* op8mdm.h -- constants and types of op8mdm.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <ntdddisk.h>
#include "core/mdm.h"
#include "core/run.h"
#include "common/voice.h"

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
    PKEVENT wake; /* Windows sent a packet or a message: the thread's sleep ends (other.c holds it) */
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

/* The modem never lets its link rest until the link has been off once, so it is switched off and on at each start
   of its mission, as Android does. Device Parameters\Cycle, 0: not, 2: once now; absent or 1: at each start.
   CycleTries counts the tries that did not end well; it is on the disk before anything is touched, and after two of
   them in a row the link is left alone. */
#define CYCLE_TRIES 2

typedef struct {
    MDM *m;
} CALL;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CALL, Call)
