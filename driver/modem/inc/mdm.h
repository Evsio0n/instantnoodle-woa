/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The portable part of op8mdm. It knows no operating system: the driver (op8mdm.c) or a test (tests/) gives it the
 * modem's MHI registers and memory (struct hk_mhi_ops) and the rest through struct mdm_platform.
 *
 *   mdm_fat.c     files of the modem_a partition (FAT, long names), read only
 *   mdm_sahara.c  the SBL's image requests (Sahara) and the mission's EFS saves (read and dropped, never written)
 *   mdm_qrtr.c    QRTR on the IPCR channels and QMI requests to the modem's services
 *   mdm_tftp.c    the TFTP server the modem reads its files through (modem_a read only; /readwrite in memory)
 *   mdm_sim.c     the cards of UIM Get Card Status; the request that makes a USIM a subscription
 *   mdm_data.c    the data session's packets: QMAP frames on the hardware IP channel (100/101)
 *   mdm_cell.c    the card's files, network codes and the signal as Windows is told them
 *   mdm_mbim.c    the MBIM function Windows' mobile-broadband class extension talks to
 *   mdm_dcm.c     the "IMS data" service the modem's IMS needs
 *   mdm_sat.c     the audio DSP's own road to the modem, for a call's sound
 *   mdm_loc.c     the satellite receiver's reports
 *   mdm_heat.c    the modem's temperature sensors
 *   mdm_link.c, mdm_cycle.c  the PCIe link's power saving, and the link switched off and on once
 *   mdm_diag.c    the modem's debug messages, only when a program asks
 *   mdm_run.c     the sequence: boot loader, images, mission, then the work
 *   mhi_host.c    the MHI host
 */
#pragma once
#include "mdm_heat.h"
#include "mdm_link.h"
#include "mdm_cycle.h"
#include "mdm_loc.h"
#include "mdm_libc.h"
#include "hk_mhi.h"

/* Partitions the modem's start reads, all opened read only. */
enum { MDM_PART_MODEM, MDM_PART_EFS1, MDM_PART_EFS2, MDM_PART_EFS3, MDM_PARTS };

struct mdm_result;

/* what the phone device says and takes. A call: the modem's id, its state (1 dialling, 2 incoming,
   3 talking, 4 set up, 5 alerting, 6 held, 7 waiting, 8 ending, 9 ended), kind (0 voice, 2 voice over IP), direction
   (1 out, 2 in), network (2 GSM, 3 UMTS, 4 LTE). No number is in it. */
enum {
    MDM_PHONE_NONE,
    MDM_PHONE_DIAL,
    MDM_PHONE_ANSWER,
    MDM_PHONE_END,
    MDM_PHONE_SPEAKER,
    MDM_PHONE_EARPIECE,
    MDM_PHONE_KEYS, /* keys pressed in a call (0-9 * #), in `number` */
    /* two calls at once. In the order of the modem's own values. */
    MDM_PHONE_DROP_OTHER, /* the held or waiting call ended, the talking one goes on */
    MDM_PHONE_DROP_THIS,  /* the talking call ended, the held or waiting one taken */
    MDM_PHONE_SWAP,
    MDM_PHONE_LINE_ANY,
    MDM_PHONE_LINE_1,
    MDM_PHONE_LINE_2
}; /* the talking call held, the held or waiting one taken; with one call: held, or taken again */

enum {
    MDM_DIAL_NONE,     /* nothing dialled yet */
    MDM_DIAL_DONE,     /* the modem took the call */
    MDM_DIAL_REFUSED,  /* by the modem: dial_error is its code */
    MDM_DIAL_BAD,      /* not a number this driver dials: too short (every emergency number is), or not digits */
    MDM_DIAL_BUSY,     /* a call is already there */
    MDM_DIAL_NO_ANSWER /* the modem did not answer the request */
};

/* a code to the network (USSD) and its answer. The text is a person's (a balance, a number): it goes to the
   program that asks and is said nowhere. */
#define MDM_USSD_TEXT 182u
#define MDM_USSD_OUT  256u

enum { MDM_USSD_SEND = 1, MDM_USSD_ANSWER, MDM_USSD_CANCEL };

enum {
    MDM_USSD_NONE,
    MDM_USSD_WAITING, /* sent, the network has not answered */
    MDM_USSD_TOLD,    /* its answer is here, and that is all */
    MDM_USSD_ASKED,   /* its answer is here, and it waits for one */
    MDM_USSD_FAILED,  /* `error` the modem's code, `cause` the network's */
    MDM_USSD_BAD,     /* not a code this driver sends */
    MDM_USSD_ENDED
}; /* the network ended it */

struct mdm_ussd {
    uint32_t serial; /* counts the changes */
    uint32_t state, error, cause;
    uint32_t length; /* UTF-16 units in text; 0 with an answer there: in a form this driver does not read */
    uint16_t text[MDM_USSD_OUT];
};

struct mdm_phone {
    uint32_t serial; /* counts the changes */
    uint32_t calls;

    struct {
        uint8_t id, state, kind, direction, network, reserved[3];
    } call[4];

    uint32_t ims;              /* IMS registration: 0 none, 1 registering, 2 registered, 3 limited */
    uint32_t dial, dial_error; /* MDM_DIAL_* of the last dial, the modem's code */
    uint32_t sound; /* bit 0: this side asks the DSP for the call's sound; bits 8-15, filled in by the Windows glue:
                              what the DSP's driver answers, 0 down, 1 coming up, 2 up, 3 it could not be brought up; bits 16-23: where
                              the sound is, 1 the earpiece, 2 hands-free; bits 24-27: keys the modem took for the other
                              side (counted, the low 4 bits), bits 28-31: keys it did not take */
    uint32_t speaker;
    uint32_t sms_in, sms_out, sms_kept; /* messages taken from the network, sent, waiting for Windows */
    /* two cards. (A reader with a shorter buffer gets what is before this.) A call's reserved[0] is its slot. */
    uint32_t line;      /* the slot calls, messages and codes go out by: 1, 2; 0 the one Windows uses for data */
    uint32_t data_slot; /* that one */

    struct {
        uint8_t state, reg, radio, ims;
    } card[2]; /* MBIM's slot state, NAS registration (1 registered), radio, IMS */

    /* which card the last messages came by, for the message program: Windows does not keep it.
       The slot and the network's own time of the message (TS 23.040's seven octets), never said in the log. */
    uint32_t arrivals; /* counts them; the next one goes to [arrivals % 16] */

    struct {
        uint8_t slot, stamp[7];
    } arrival[16];

    /* which of the modem's subscriptions each slot's card is (1, 2; 0 none), and
       whether the operator's settings for that card have voice over Wi-Fi: 0 not read, 1 off, 2 on */
    struct {
        uint8_t sub, wifi;
    } more[2];

    /* the other card can have Windows' second interface (its numbers are read: the service
       makes the device then, OP8MDM\CELL2); and whether the card in each slot has its calls over Wi-Fi now */
    uint8_t second, by_wifi[2], spare;
};

/* who is at the other end of each call, for the dialer's list of calls and
   its page of a ringing call. A request of its own, so that a program that reads the state alone does not get it. It
   lasts as long as the call and is never said in the log. how: 0 the number may be shown, 1 the caller withheld it,
   2 the network has none. */
#define MDM_PARTY_DIGITS 81u

struct mdm_parties {
    struct {
        uint8_t id, slot, how, n;
        char number[MDM_PARTY_DIGITS + 3];
    } call[4];
};

/* what a program says of the phone's Wi-Fi link through the driver's
   Wi-Fi device, for the modem's own Wi-Fi calling (the modem runs the tunnel to the operator itself and has to know
   the link). state 1: the link is up, with this access point, address and name servers; 2: it is gone; 3 :
   nothing new, only say how the modem sees its data systems. also, with state 1: MDM_WIFI_* bits, what more to tell.
   The access point, the network's name and the addresses are private: they go to the modem and are never said or
   kept in a result. Addresses as a << 24 | b << 16 | c << 8 | d. */
/* A request a system program hands in to try on the modem while Wi-Fi calling is worked out . Only what
   mdm_try_allowed() lets through: data system determination (0x2a), the packets' service (0x49), and reads of the
   carrier configuration (0x24). The answer goes to the log as each TLV's number and length, a short value under 65536
   as a number; show: one TLV of a 0x2a answer dumped with letters and digits hidden. Nothing of it is stored. */
struct mdm_try {
    uint16_t service, message, n;
    uint8_t show, spare;
    uint8_t tlvs[248];
};

/* One kept
   message of the modem's (mdm_diag.c): which one, when it came by this side's clock, and its numbers. Its text is in
   the firmware's own table, on the computer. */
#define MDM_DIAG_UL    4u
#define MDM_DIAG_DL    5u
#define MDM_DIAG_ARGS  8u
#define MDM_DIAG_KINDS 8u
#define MDM_TRACE_ODD  10u

/* kind 0 = a message on the list, with its numbers. 1 = one not on the list: only which message it was
   (the line of the firmware that printed), none of its numbers. 2 = a message that carries its own text: only where
   it came from (hash = FNV-1a of the source file's name, a[0] = the line, a[1] = the subsystem), no text, no numbers.
   3 and 4 = as 0 and 1, from the modem's trace stream: 3 on that stream's list, with its numbers; 4 one of the
   same source files that is not on it, its number only. Their ms is the modem's own time, set to this side's clock. */
struct mdm_diag_record {
    uint32_t ms, hash;
    uint8_t n, size; /* how many numbers, and each one's size in bytes on the wire */
    uint16_t kind;
    uint32_t a[MDM_DIAG_ARGS];
};

/* The modem's own Wi-Fi calling has this side carry its packets: it sends them on
   reverse links (mdm_data.c) and a program on the phone puts them on the Wi-Fi link and brings the answers back. That
   program holds "the pipe" of the driver's Wi-Fi device: records of a kind, a link and bytes, both ways.
   From the modem: MDM_PIPE_PACKET, link = the mux (18 to 21), one IP packet; MDM_PIPE_QMI, link = which reverse
   client (0 to 7), what the modem said to it by itself: the message's number (2 bytes), then its TLVs (WDS 0x8e: it
   wants a link or gives one up); MDM_PIPE_ANSWER, the answer to a request of the program's: the message's number,
   0 or 1 (no answer came), then the answer's TLVs.
   To the modem: MDM_PIPE_PACKET the same; MDM_PIPE_QMI, a request on that client: its number and TLVs, only WDS
   0x90 (the link is ready, or is given back) and 0x8f (the tunnel's keys), and only while the program holds the pipe.
   Packets, addresses and keys are private: they pass between the modem and that program and are never said. */
#define MDM_PIPE_PACKET 0u
#define MDM_PIPE_QMI    1u
#define MDM_PIPE_ANSWER 2u
#define MDM_PIPE_BYTES  4104u /* the longest record: an answer of 4096 bytes behind its number and outcome */

struct mdm_wifi {
    uint32_t state;
    uint8_t ap[6], ssid_n, also;
    uint32_t address, dns[2];
    uint8_t ssid[32];
};

/* how the modem rests (MHI's M2: idle, woken by either side) and how warm it says it is. Kept in the
   registry (Heat) as it is: 32 bit words, then the sensors. */
struct mdm_rest {
    uint32_t version;                         /* 6 */
    uint32_t allowed, off;                    /* the setting; off: a wake failed, so it is held awake as before */
    uint32_t held;                            /* held awake now */
    uint32_t why;                             /* what kept it awake last: MDM_REST_* */
    uint32_t run_ms, rested_ms, idles, rests; /* idles: how often the modem said it was idle */
    uint32_t wakes_waited, wake_us_max, wake_errors;
    uint32_t link_control, l1ss_control; /* the driver's own: the modem's PCIe link settings (~0: not read) */
    struct mdm_heat heat;
    uint32_t looks,
        asleep; /* once a second its state is read; how often that was M1 or M2 (it may go there without a word) */
    struct mdm_link link; /* the driver's own: the link's power saving (Device Parameters\Link) */
    /* the link switched off and on (Device Parameters\Cycle): how often, what became of it (MDM_CYCLED_*), the
       errors of MHI's pause before and of its end after, the time it all took, the driver's own account of the link */
    uint32_t cycles, cycle_end, cycle_m3, cycle_m0, cycle_ms;
    struct mdm_cycle cycle;
    uint32_t port_looks, port_l1,
        port_state; /* the driver's own: the port's state read, how often it was in L1, the last one */
    /* how often the modem was woken for something; the same, its looks and the time with the screen dark; how
       often a call lit the screen */
    uint32_t stirs, dark_ms, dark_stirs, dark_looks, dark_asleep, lit;
    uint32_t interrupts, dark_interrupts; /* the driver's own: the modem's interrupts, those with the screen dark */
};

enum {
    MDM_CYCLED_OK,
    MDM_CYCLED_NOTHING,
    MDM_CYCLED_LOST
}; /* the link is back; nothing was touched; the link is gone */

enum { MDM_REST_TRAFFIC = 1, MDM_REST_CALL = 2, MDM_REST_DSP = 4, MDM_REST_READER = 8, MDM_REST_SENDING = 16 };

struct mdm_platform {
    void *ctx;
    void (*say)(void *ctx, const char *line);
    /* Bytes [offset, offset + length) of a partition; 0 or an errno. */
    int (*part_read)(void *ctx, unsigned part, uint64_t offset, void *dst, uint32_t length);
    uint64_t part_bytes[MDM_PARTS];          /* 0: the partition was not found */
    void *(*alloc)(void *ctx, size_t bytes); /* zeroed ordinary memory */
    void (*free)(void *ctx, void *p, size_t bytes);
    uint64_t (*nanoseconds)(void *ctx);
    void (*sleep_us)(void *ctx, unsigned us);
    bool (*stopping)(void *ctx); /* the driver is being stopped */
    /* Windows' cellular side (mbim_take NULL: there is none; the modem is then started and only watched).
       mbim_take: the next MBIM message fragment Windows sent, 0 when there is none; mbim_give: a whole MBIM message
       for Windows. net_take: the next IP packet Windows sent on the session's adapter, 0 when there is none; net_give:
       a packet for it; net_link: the session came up or went (packets still queued are dropped).
       ready: the start is over, well or not: from now on MBIM messages are answered. */
    uint32_t (*mbim_take)(void *ctx, uint8_t *message, uint32_t size);
    void (*mbim_give)(void *ctx, const uint8_t *message, uint32_t length);
    /* a second cellular interface, for the card that is not the first
       one's. Both as above; other_take NULL: there is none. */
    uint32_t (*other_take)(void *ctx, uint8_t *message, uint32_t size);
    void (*other_give)(void *ctx, const uint8_t *message, uint32_t length);
    uint32_t (*net_take)(void *ctx, uint8_t *packet, uint32_t size);
    void (*net_give)(void *ctx, const uint8_t *packet, uint32_t length);
    void (*net_link)(void *ctx, bool up);
    void (*ready)(void *ctx);
    void (*report)(void *ctx, const struct mdm_result *r); /* at every stage and every few seconds */
    /* what the Voice setting asks right now. 0 nothing (no call is looked at), 1 watch the calls,
       2 answer the ringing call, 3 end every call; 2 and 3 are given once. NULL: as 0. */
    uint32_t (*voice_take)(void *ctx);
    /* rest: whether the modem may rest when idle (NULL: it may);
       rest_tell: how much it rested and its sensors' temperatures, before each report. */
    bool (*rest)(void *ctx);
    void (*rest_tell)(void *ctx, const struct mdm_rest *rest);
    /* cycle_asked: whether the link is to be switched off and on, at the start of the mission
       (start) or now; cycle: does it with MHI at rest, MDM_CYCLED_*. NULL: never. */
    bool (*cycle_asked)(void *ctx, bool start);
    uint32_t (*cycle)(void *ctx);
    /* dark: the screen is off (then the modem is asked seldom);
       screen: a call comes in while it is: light it. NULL: never dark. */
    bool (*dark)(void *ctx);
    /* the modem's interrupts arrive and end sleep_us(), so that it need not be asked often. NULL: they do not */
    bool (*called)(void *ctx);
    void (*screen)(void *ctx);
    /* the "IMS data" service (mdm_dcm.c) is not offered to the modem while this says so. NULL: offered. */
    bool (*ims_off)(void *ctx);
    /* phone_take: what a program asked through the driver's phone device, once:
       MDM_PHONE_* and, for a dial, the number's digits in `number` (the taker wipes it); NULL: nothing is asked.
       phone_tell: the calls as they are now, for that program. */
    uint32_t (*phone_take)(void *ctx, char *number, uint32_t size);
    void (*phone_tell)(void *ctx, const struct mdm_phone *phone);
    void (*party_tell)(void *ctx, const struct mdm_parties *parties); /* NULL: the numbers are not looked at */
    /* ussd_take: what a program asked of USSD, once (MDM_USSD_SEND, _ANSWER, _CANCEL; its text and length; the
       taker wipes it); 0: nothing. ussd_tell: how it stands, with the network's text for that program. NULL:
       neither. */
    uint32_t (*ussd_take)(void *ctx, char *text, uint32_t size, uint32_t *length);
    void (*ussd_tell)(void *ctx, const struct mdm_ussd *u);
    /* the slot chosen at an earlier time (0 none), and one
       to remember. NULL: not remembered. */
    uint32_t (*slot_chosen)(void *ctx);
    void (*slot_keep)(void *ctx, uint32_t slot);
    /* Windows' airplane mode: with it the radio really goes off, without it Windows' cellular switch ends the data
       only. NULL, or true when it cannot be read: off means off. */
    bool (*airplane)(void *ctx);
    /* loc_want: how often Windows wants to know where the phone is, in ms, 0
       not at all; loc_tell: a report with a place; utc_ms: the time now, 0 when Windows' clock is not set. NULL: no
       GPS. */
    uint32_t (*loc_want)(void *ctx);
    void (*loc_tell)(void *ctx, const struct mdm_fix *f);
    uint64_t (*utc_ms)(void *ctx);
    /* what a program said of the Wi-Fi link, once per telling (the taker wipes its copy when the modem has
       it); false: nothing new. NULL: nothing is ever said, and the modem is told nothing of Wi-Fi. */
    bool (*wifi_take)(void *ctx, struct mdm_wifi *w);
    bool (*try_take)(void *ctx, struct mdm_try *t);
    /* the pipe (MDM_PIPE_*). pipe_held: a program reads it now. pipe_give: one record for that program;
       false when nobody holds the pipe or it is full (the record is then dropped by the caller). pipe_take: the next
       record the program wrote, false when there is none. NULL: there is no pipe, and reverse packets are dropped. */
    bool (*pipe_held)(void *ctx);
    bool (*pipe_give)(void *ctx, uint8_t kind, uint8_t link, const uint8_t *bytes, uint32_t n);
    bool (*pipe_take)(void *ctx, uint8_t *kind, uint8_t *link, uint8_t *bytes, uint32_t size, uint32_t *n);
    /* diag_take: what a system program asked of the debug reader, once: 1 ask the modem for the three
       subsystems' messages, 2 stop asking, 3 say the counts, 0 nothing. diag_keep: one allowed message, for that
       program to read. NULL: the modem is never asked. */
    uint32_t (*diag_take)(void *ctx);
    void (*diag_keep)(void *ctx, const struct mdm_diag_record *r);
    /* The audio DSP's own road to the modem (mdm_sat.c). sat_open: the DSP's channel to this side is open; sat_take:
       its next message, 0 when there is none; sat_give: a message for it, 0 or an errno; sat_call: whether a call wants
       its sound now (0 none, else the call's subscription, 1 or 2), `speaker` on the loudspeakers and not the
       earpiece, and which run of the modem this is (0: the modem is not up). All NULL: there is no such road. */
    bool (*sat_open)(void *ctx);
    uint32_t (*sat_take)(void *ctx, uint8_t *message, uint32_t size);
    int (*sat_give)(void *ctx, const uint8_t *message, uint32_t length);
    void (*sat_call)(void *ctx, uint32_t run, uint32_t call, bool speaker);
    uint64_t bar_address;         /* the modem's registers as a processor beside this one addresses them */
    uint64_t dma_start, dma_stop; /* the device addresses of all memory hk_mhi_ops.dma_alloc hands out */
};

void mdm_say(const struct mdm_platform *p, const char *format, ...);
