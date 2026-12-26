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
   its page of a ringing call. A request of its own, so that a program that reads the state alone does not get it. It lasts
   as long as the call and is never said in the log. how: 0 the number may be shown, 1 the caller withheld it, 2 the
   network has none. */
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
       taker wipes it); 0: nothing. ussd_tell: how it stands, with the network's text for that program. NULL: neither. */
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
       not at all; loc_tell: a report with a place; utc_ms: the time now, 0 when Windows' clock is not set. NULL: no GPS. */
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
       its sound now (0 none, else the call's subscription, 1 or 2), `speaker` on the loudspeakers and not the earpiece, and which run of the modem this is (0: the
       modem is not up). All NULL: there is no such road. */
    bool (*sat_open)(void *ctx);
    uint32_t (*sat_take)(void *ctx, uint8_t *message, uint32_t size);
    int (*sat_give)(void *ctx, const uint8_t *message, uint32_t length);
    void (*sat_call)(void *ctx, uint32_t run, uint32_t call, bool speaker);
    uint64_t bar_address;         /* the modem's registers as a processor beside this one addresses them */
    uint64_t dma_start, dma_stop; /* the device addresses of all memory hk_mhi_ops.dma_alloc hands out */
};

void mdm_say(const struct mdm_platform *p, const char *format, ...);

/* ---- mdm_fat.c ---- */

/* FAT16 only: the modem_a volume of this phone (label FAT16, 4096-byte sectors, 16 KB clusters). */
struct mdm_fat {
    const struct mdm_platform *p;
    unsigned part;
    uint32_t cluster_bytes;
    uint32_t clusters;    /* data clusters; valid numbers are 2 .. clusters + 1 */
    uint64_t data_offset; /* of cluster 2 */
    uint64_t root_offset; /* the fixed root directory */
    uint32_t root_bytes;
    uint16_t *table; /* the first FAT, whole */
    uint32_t table_bytes;
    uint8_t *dir; /* one cluster or the root, whichever is larger */
    uint32_t dir_bytes;
};

struct mdm_file {
    uint32_t first, size;
    uint32_t at_cluster,
        at_index; /* a cluster of the file and its index in the chain: sequential reads go on from it */
};

int mdm_fat_mount(struct mdm_fat *f, const struct mdm_platform *p, unsigned part);
void mdm_fat_unmount(struct mdm_fat *f);
int mdm_fat_open(struct mdm_fat *f, const char *path, struct mdm_file *out);
int mdm_fat_read(struct mdm_fat *f, struct mdm_file *file, uint64_t offset, void *dst, uint32_t length);

/* ---- mdm_sahara.c ---- */

struct mdm_sahara {
    const struct mdm_platform *p;
    struct mdm_fat *fat;
    struct hk_mhi *mhi;
    /* the SBL's image transfer (channels 2/3) */
    uint32_t images, bytes_lo, bytes_hi, unknown_id, read_errors, send_errors;
    bool done, finished; /* done: stopped (an error or an unknown image); finished: the modem has all its images */
    uint32_t file_id;    /* the image `file` is open for, 0 none */
    struct mdm_file file;
    uint8_t chunk[0x2000];

    /*
     * The mission's EFS channel (10/11): the modem hands its EFS over to be saved (Sahara memory debug). The table and the regions are read, the bytes dropped, then RESET. No partition is ever written.
     */
    struct {
        uint32_t state, is64;
        uint32_t want, got;
        uint8_t table[16 * 64];
        uint32_t table_length, entries, entry, chunk;
        uint64_t base[16], length[16], done;
        uint32_t syncs, regions, logged;
        uint64_t bytes;
    } efs;
};

void mdm_sahara_init(struct mdm_sahara *s, const struct mdm_platform *p, struct mdm_fat *fat, struct hk_mhi *mhi);
void mdm_sahara_packet(struct mdm_sahara *s, const uint8_t *data, uint32_t length);
void mdm_efs_packet(struct mdm_sahara *s, const uint8_t *data, uint32_t length);

/* ---- mdm_qrtr.c ---- */

#define MDM_QRTR_NODE    1u /* this side, as Android is on this phone */
#define MDM_QRTR_CONTROL 0xfffffffeu
#define MDM_QRTR_CLIENT  0x4000u /* our QMI client port */
#define MDM_QRTR_IMS     0x4007u /* a second QMI client: it holds the "ims" network for the modem's IMS (mdm_dcm.c) */
/* a third: the first reverse link (Wi-Fi calling, mdm_run.c). the first of MDM_REV_PORTS such
   clients, as this phone's Android has them: client i holds mux MDM_REV_MUX + i / 2, IPv4 when i is even, IPv6 when odd. */
#define MDM_QRTR_REV  0x4008u
#define MDM_REV_LINKS 4u
#define MDM_REV_PORTS (2u * MDM_REV_LINKS)
/* the second card: our client bound to the secondary subscription, and the one that holds its IMS network */
#define MDM_QRTR_SECOND  0x4010u
#define MDM_QRTR_IMS2    0x4011u
#define MDM_QRTR_SERVERS 64
#define MDM_QMI_EVENTS   8u
#define MDM_QMI_EVENT    3000u /* (the longest kept: the satellites in view, 28 bytes each) */

struct mdm_tftp;
struct mdm_dcm;

struct mdm_qrtr {
    const struct mdm_platform *p;
    struct mdm_tftp *tftp; /* our TFTP server, announced to the modem and handed its datagrams; NULL: none */
    uint32_t tftp_announced;
    struct mdm_dcm *dcm;  /* our "IMS data" service, announced and handed its datagrams; NULL: none */
    struct mdm_dcm *dcm2; /* the same service's second instance, for the second card's IMS */
    uint32_t dcm_announced;
    struct hk_mhi *mhi;
    unsigned ul;   /* the channel datagrams go out on (IPCR 20) */
    bool v2;       /* the modem's header version: ours follow it */
    uint32_t node; /* the modem's router, 0 before its first datagram */
    uint32_t in, out, hellos, resumes, lookups_from_modem, dropped;
    unsigned servers;

    struct {
        uint32_t service, instance, node, port;
    } server[MDM_QRTR_SERVERS];

    /* the QMI request in flight */
    uint16_t txn;
    bool waiting, answered;
    uint32_t service;
    uint32_t
        client; /* the port requests leave from and their answers come to: MDM_QRTR_CLIENT, MDM_QRTR_IMS or a reverse client */
    uint8_t reply[4096]; /* (4096, the answer with a tunnel's keys can be 3625 bytes) */
    uint32_t reply_length;
    bool door;  /* the request in hand is a tried one (mdm_try_allowed() decides) */
    bool carry; /* a program carries the reverse links' packets now: WDS 0x8f and 0x90 may be sent */

    /* a request whose answer is not waited for (mdm_qmi_later): its answer's result, error and TLV 0x01 */
    struct {
        bool waiting, answered;
        uint16_t txn, error;
        uint32_t client, service, result, handle;
    } later;

    /* what a service says by itself (QMI indications) to one of our client ports: kept until mdm_run
       takes it. They can hold a message's text or a caller's number: a slot is wiped when it is taken. */
    struct mdm_qmi_event {
        uint32_t service, port; /* (port: the client it was said to) */
        uint16_t message, length;
        uint32_t whole; /* its length as sent: more than length (then 0) when it was too long to keep */
        uint8_t tlvs[MDM_QMI_EVENT];
    } event[MDM_QMI_EVENTS];

    uint32_t event_in, event_out, event_dropped;
};

void mdm_qrtr_init(struct mdm_qrtr *q, const struct mdm_platform *p, struct hk_mhi *mhi, unsigned ul);
void mdm_qrtr_packet(struct mdm_qrtr *q, const uint8_t *data, uint32_t length);
int mdm_qrtr_hello(struct mdm_qrtr *q);
bool mdm_qrtr_find(struct mdm_qrtr *q, uint32_t service, uint32_t *node, uint32_t *port);
/* A datagram from one of our ports (the TFTP server's) to a port of the modem. 0 or an errno. */
int mdm_qrtr_send_data(struct mdm_qrtr *q, uint32_t from_port, uint32_t node, uint32_t port, const void *data,
                       uint32_t length);
/* Sends a QMI request to the service; mdm_qrtr_packet() sets answered when its response comes. 0 or an errno. */
int mdm_qmi_request(struct mdm_qrtr *q, uint32_t service, uint16_t message, const uint8_t *tlvs, uint32_t tlv_length);
/* the request just sent is not waited for: its answer goes to q->later, and other requests may follow. */
void mdm_qmi_later(struct mdm_qrtr *q);
/* In the last response: TLV `type`'s value and length, or NULL. */
const uint8_t *mdm_qmi_tlv(const struct mdm_qrtr *q, uint8_t type, uint32_t *length);
/* The last response's result TLV (2): 0 success; error code in *error. */
int mdm_qmi_result(const struct mdm_qrtr *q, uint16_t *error);
/* The last response wiped: after one that carried an identifier. */
void mdm_qmi_forget(struct mdm_qrtr *q);
/* The oldest indication not taken yet, copied to *e and wiped where it was kept; false: none. */
bool mdm_qmi_event(struct mdm_qrtr *q, struct mdm_qmi_event *e);
/* Whether this driver dials the number: any number of 1 to
   20 of 0-9 * # with one '+' in front allowed, short ones too; not one that ends with '#' (a code for the network,
   mdm_ussd_allowed) and not an emergency number (never tried on this port), also not behind a prefix as #31#. */
bool mdm_dial_allowed(const char *number, uint32_t length);
/* A code for the network (USSD): 2 to MDM_USSD_CODE of 0-9 * #, the last one '#'. */
#define MDM_USSD_CODE 60u
bool mdm_ussd_allowed(const char *code, uint32_t length);
/* An answer to the network's question: 1 to MDM_USSD_TEXT printable ASCII characters. */
bool mdm_ussd_answer_allowed(const char *text, uint32_t length);
/* keys a call may carry to the other side: 0-9, * and #. */
bool mdm_key_allowed(char key);
bool mdm_try_allowed(uint32_t service, uint16_t message);

/* mdm_diag.c: the modem's diagnostic channel, read through a list of allowed messages */
struct mdm_diag {
    const struct mdm_platform *p;
    struct hk_mhi *mhi;
    uint8_t frame[16384]; /* (a packet of the trace stream is up to 12 KB) */
    uint32_t used;
    bool escaped, over, on;
    uint32_t frames, kept, bare, places, dropped, damaged, too_long, other_kinds;
    /* the trace stream: packets, messages kept with numbers, kept by number, not of our files; the modem's
       milliseconds to this side's */
    uint32_t traces, traced, heard, unheard, skew;
    uint32_t trace_kinds[32]; /* packets by kind */

    struct {
        uint32_t number, count;
    } odd[MDM_TRACE_ODD]; /* the first different messages of neither list */

    bool clocked, tracing;

    struct {
        uint8_t command;
        uint32_t count;
    } kinds[MDM_DIAG_KINDS];
};

void mdm_diag_init(struct mdm_diag *d, const struct mdm_platform *p, struct hk_mhi *mhi);
int mdm_diag_switch(struct mdm_diag *d, bool on);

/* the trace stream of the modem's IMS, registration and data systems (clients 52 and 89) */
enum mdm_trace_ask { MDM_TRACE_ON = 4, MDM_TRACE_SEND = 5, MDM_TRACE_FLUSH = 6, MDM_TRACE_OFF = 7 };

int mdm_diag_trace(struct mdm_diag *d, enum mdm_trace_ask what);
uint32_t mdm_trace_allow_count(void);
uint32_t mdm_trace_allow_at(uint32_t i);
uint32_t mdm_trace_heard_at(uint32_t i);
void mdm_diag_packet(struct mdm_diag *d, const uint8_t *data, uint32_t n, uint32_t ms);
void mdm_diag_say(const struct mdm_diag *d);
uint16_t mdm_diag_crc(const uint8_t *d, uint32_t n);
uint32_t mdm_diag_frame(uint8_t *out, uint32_t size, const uint8_t *request, uint32_t n);
bool mdm_diag_allowed(uint32_t hash);
uint32_t mdm_diag_allow_count(void);
uint32_t mdm_diag_allow_at(uint32_t i);

/* ---- mdm_tftp.c ---- */

#define MDM_TFTP_SERVICE  4096u
#define MDM_TFTP_PORT     0x4002u
#define MDM_TFTP_BLOCK    1024u /* the largest block offered (XNU's modem_blk; the modem asks for 7680) */
#define MDM_TFTP_SESSIONS 8
#define MDM_TFTP_FILES    8
#define MDM_TFTP_FILE_MAX 0x10000u

struct mdm_tftp_session {
    bool used, writing;
    uint32_t node, port, serial;
    uint32_t block; /* read: the block last sent (0: OACK sent); write: the block last acknowledged */
    uint32_t blksize, base, size;
    int store; /* a /readwrite file: index in store[]; -1: a file of modem_a */
    struct mdm_file file;
    char name[96];
};

struct mdm_tftp_file {
    bool used;
    uint32_t size;
    uint8_t *data; /* MDM_TFTP_FILE_MAX bytes, allocated at its first write */
    char name[64];
};

struct mdm_tftp {
    const struct mdm_platform *p;
    struct mdm_fat *fat;
    struct mdm_qrtr *q;
    struct mdm_tftp_session s[MDM_TFTP_SESSIONS];
    struct mdm_tftp_file store[MDM_TFTP_FILES];
    uint32_t serial, packets, reads, writes, missing, refused, done, resent, read_errors, send_errors, client_errors;
    uint32_t dropped_sessions, logged;
    uint64_t bytes_out, bytes_in;
};

void mdm_tftp_init(struct mdm_tftp *t, const struct mdm_platform *p, struct mdm_fat *fat, struct mdm_qrtr *q);
void mdm_tftp_free(struct mdm_tftp *t);
void mdm_tftp_packet(struct mdm_tftp *t, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);

/* ---- mdm_dcm.c ---- */

/*
 * The "IMS data" service (QMI IMS DCM, 0x302) this side hosts for the modem's IMS, as Android's imsdatadaemon does and
 * as the same phone's XNU path does: without it the modem's IMS never registers (no VoLTE, no call reaches the phone).
 */
#define MDM_DCM_SERVICE 0x302u
#define MDM_DCM_PORT    0x4006u
#define MDM_DCM_PORT2   0x4012u /* the second instance, for the second card */
#define MDM_DCM_PDP2    0x15u
#define MDM_IMS_MUX2    4u
#define MDM_DCM_PDP     0x14u /* the PDP's number given to the modem (the one Android's daemon gives its first) */
#define MDM_IMS_MUX     3u    /* the "ims" network's mux id: its packets are the modem's own, none is taken here */

struct mdm_dcm {
    const struct mdm_platform *p;
    struct mdm_qrtr *q;
    uint32_t from; /* our port: MDM_DCM_PORT or MDM_DCM_PORT2 */
    uint8_t pdp;
    uint32_t node, port; /* the modem's IMS, our client: where indications go; port 0 before its first request */
    /* asked and not yet done by mdm_run's thread: the network's end (before a start); its start; its address again */
    bool close, activate, address;
    uint32_t sequence, word12, family, profile; /* of the last PDP_ACTIVATE_REQ; family 0 IPv4, 1 IPv6 */
    uint32_t requests, activations, deactivations, indications, said;
    char text[48]; /* the network's address as text, for the modem's IMS only: never logged */
};

void mdm_dcm_init(struct mdm_dcm *d, const struct mdm_platform *p, struct mdm_qrtr *q, uint32_t instance);
/* A datagram to MDM_DCM_PORT. A request is answered at once; what it asks of mdm_run's thread is left in *d. */
void mdm_dcm_packet(struct mdm_dcm *d, uint32_t node, uint32_t port, const uint8_t *message, uint32_t size);
/* the same for two cards. Both cards' IMS talk to one of our two services (measured); which card a request
   is for is in it: 0x20's TLV 0x11 (0 the first subscription, 1 the second), later the number the first answer gave its
   network. `to`: our port it came to. `second` may be NULL. */
void mdm_dcm_request(struct mdm_dcm *first, struct mdm_dcm *second, uint32_t to, uint32_t node, uint32_t port,
                     const uint8_t *message, uint32_t size);
/* d->text from an IPv6 address (the longest has 39 letters) */
void mdm_dcm_ipv6(struct mdm_dcm *d, const uint8_t a[16]);
/* The indication that ends that work: how the network's start went (`activate`), or its address again. An empty
   d->text is a failed start. 0 or an errno. */
int mdm_dcm_indicate(struct mdm_dcm *d, bool activate);
/* the network was ended, as the modem's IMS asked. 0 or an errno. */
int mdm_dcm_closed(struct mdm_dcm *d);

/* ---- mdm_sim.c ---- */

/*
 * What UIM Get Card Status (0x2f, TLV 0x10) says, as the same phone's XNU path reads it (cell_sim_logical): the slots'
 * card states and the SIM or USIM application to use. Only states are kept. The application's identifier stays in this
 * structure for the provisioning request: it is never logged and never put in the result.
 */
struct mdm_sim_app {
    uint32_t index, type, state;
    uint8_t aid_len, aid[32];
}; /* index: slot << 8 | application, 0xffff none */

struct mdm_sim {
    bool known;       /* a present card has a SIM (1) or USIM (2) application: the fields below are of the best */
    bool bound;       /* that application is a subscription already */
    uint32_t session; /* UIM's session of it: 0 the primary GW subscription, 2 the secondary */
    uint32_t slots;
    uint32_t card_state[2], card_error[2], card_apps[2]; /* state: 0 absent, 1 present, 2 error */
    uint32_t gw_index;        /* the primary GW subscription: slot << 8 | application, 0xffff none */
    uint32_t second_index;    /* the secondary GW subscription, the same */
    struct mdm_sim_app of[2]; /* the best application of each slot */
    uint32_t slot;            /* of the application, from 1 */
    uint32_t want;            /* the slot chosen (1, 2), 0 none; set before mdm_sim_parse(), which keeps it. A
                               chosen slot without a usable card counts as none */
    uint32_t app_type, app_state, perso_state, pin1_state; /* app_state: 1 detected, 2 PIN, 3 PUK, 4 perso, 7 ready */
};

/* 0, or EINVAL when the value is not a whole card status (nothing of *s is then valid). */
int mdm_sim_parse(struct mdm_sim *s, const uint8_t *v, uint32_t n);
/* The slot (1, 2) a subscription's index is of; 0 none. */
uint32_t mdm_sim_slot(uint32_t index);

/* The next UIM Change Provisioning Session (0x38), its TLVs in out (*n bytes) and the slot it is about. with two
   cards the first usable USIM is the primary subscription and the other slot's the secondary, both in standby; one that
   stands is left alone. `one`: only the card in use is a subscription, the other is given back first. A card that waits for
   its PIN is not usable: none is ever sent from here. */
enum { MDM_SIM_NOTHING, MDM_SIM_TAKE_FIRST, MDM_SIM_TAKE_SECOND, MDM_SIM_GIVE_FIRST, MDM_SIM_GIVE_SECOND };

uint32_t mdm_sim_next(const struct mdm_sim *s, bool one, uint32_t *slot, uint8_t *out, uint32_t size, uint32_t *n);

/* ---- mdm_data.c ---- */

/*
 * The data session's packets: raw IP packets in QMAP frames (pad length, mux id, big-endian length)
 * on MHI channel 100 to the modem and 101 from it. The session's addresses stay in this structure: never logged, never
 * in the result.
 */
#define MDM_DATA_UL  100u
#define MDM_DATA_DL  101u
#define MDM_DATA_MUX 1u
/* the first reverse link's mux id, the number this phone's Android gives it (netmgrd: 17 forward links, then
   the reverse ones from 18). The modem sends on it what it wants carried out over Wi-Fi. */
#define MDM_REV_MUX 18u
/* what this phone's Android also tells the modem when Wi-Fi comes up (its CnE's start-up notifications) */
#define MDM_WIFI_SWITCH 1u /* the Wi-Fi switch is on (DSD 0x34) */
#define MDM_WIFI_QUALITY \
    2u                      /* the program measured the link and found it good enough: the answer to the modem's
                                question for the Wi-Fi's quality (DSD 0x3f, answered with 0x43); without it: not good */
#define MDM_WIFI_ABLE   4u  /* Wi-Fi service capability 1 (DSD 0x53) */
#define MDM_WIFI_CARRY  8u  /* this side can carry Wi-Fi calling's packets (service 0x49, 0x2b = 0) */
#define MDM_WIFI_ASSIST 16u /* this side picks each access point's system (DSD 0x65 = 1, wishes heard: 0x38) */
/* "Wi-Fi is up" in full: associated as a station, connected, the default route (DSD 0x20's 0x1f = 2,
   0x21 = 2, 0x24 = 1, as this phone's CnE fills them). Only with them does the modem count the link and start
   toward the operator's gateway, so it is said only while a program holds the pipe. */
#define MDM_WIFI_STATION 32u
#define MDM_WIFI_ALSO    63u

struct mdm_data {
    struct hk_mhi *mhi;
    bool up;
    uint32_t address, gateway, mask, dns[2], mtu; /* a.b.c.d as a << 24 | b << 16 | c << 8 | d */
    uint32_t to_modem, from_modem, dropped_out, dropped_in, commands, other_mux;
    uint64_t bytes_to_modem, bytes_from_modem;
    /* what came on the reverse links, by kind: 0 to a name server (port 53), 1 key exchange (500), 2 the same
       or tunnelled packets behind a translator (4500), 3 anything else. handed to rev_deliver, which says
       whether a program took the packet (rev_carried) or not (rev_dropped; NULL: all dropped); rev_back: packets that
       program sent to the modem. */
    uint32_t rev_packets, rev_kind[4], rev_carried, rev_dropped, rev_back, rev_back_dropped;
    uint64_t rev_bytes, rev_back_bytes;
    bool (*rev_deliver)(void *ctx, uint8_t mux, const uint8_t *packet, uint32_t length);
    void *rev_ctx;
    /* every packet of our mux is handed on (NULL: nobody takes them) */
    void (*deliver)(void *ctx, const uint8_t *packet, uint32_t length);
    void *deliver_ctx;
};

/* One packet as a QMAP frame of `mux`; the frame's length, 0 when it does not fit. */
uint32_t mdm_qmap_frame(uint8_t *out, uint32_t size, uint8_t mux, const uint8_t *packet, uint32_t length);
/* What channel 101 gave: QMAP frames; the packets of our mux are counted and handed on. */
void mdm_data_packet(struct mdm_data *d, const uint8_t *data, uint32_t length);
/* One packet to the modem on our mux. 0 or an errno. */
int mdm_data_send(struct mdm_data *d, const uint8_t *packet, uint32_t length);
/* one packet to the modem on a reverse link's mux (MDM_REV_MUX and the MDM_REV_LINKS - 1 after it), whether
   a session of Windows' is up or not. 0 or an errno. */
int mdm_rev_send(struct mdm_data *d, uint8_t mux, const uint8_t *packet, uint32_t length);
/* What kind of IPv4 address: 0 none, 1 private (10/8, 172.16/12, 192.168/16), 2 carrier NAT (100.64/10),
   3 192.0.0.0/24 (the modem's own translation of an IPv6-only network), 4 any other. */
uint32_t mdm_address_kind(uint32_t address);

/* ---- mdm_cell.c ---- */

/* MBIM 1.0's numbers for the states Windows is told */
enum {
    MDM_READY_OFF,
    MDM_READY_INITIALIZED,
    MDM_READY_NO_SIM,
    MDM_READY_BAD_SIM,
    MDM_READY_FAILURE,
    MDM_READY_NOT_ACTIVATED,
    MDM_READY_LOCKED
};

enum {
    MDM_REG_UNKNOWN,
    MDM_REG_DEREGISTERED,
    MDM_REG_SEARCHING,
    MDM_REG_HOME,
    MDM_REG_ROAMING,
    MDM_REG_PARTNER,
    MDM_REG_DENIED
};

enum { MDM_PACKET_UNKNOWN, MDM_PACKET_ATTACHING, MDM_PACKET_ATTACHED, MDM_PACKET_DETACHING, MDM_PACKET_DETACHED };

enum { MDM_ACT_UNKNOWN, MDM_ACT_ACTIVATED, MDM_ACT_ACTIVATING, MDM_ACT_DEACTIVATED, MDM_ACT_DEACTIVATING };

#define MDM_CLASS_GPRS   0x01u
#define MDM_CLASS_UMTS   0x04u
#define MDM_CLASS_LTE    0x20u
#define MDM_CLASS_NSA    0x40u /* 5G beside LTE, and 5G on its own (MBIM's extensions 2.0) */
#define MDM_CLASS_SA     0x80u
#define MDM_RSRP_UNKNOWN 127u
#define MDM_SNR_UNKNOWN  128u

/*
 * What Windows is told about the modem, the card and the network. mdm_run.c keeps it up to date from the modem's QMI
 * answers; mdm_mbim.c reads it. The identifiers in it (the device's, the card's and the subscriber's numbers, the
 * networks' codes and names, the access point's name, the session's addresses) are for Windows alone: they are never
 * logged and never put in the result, which only says how long each is.
 */
struct mdm_cell {
    bool modem;         /* the modem answered: its DMS service is there */
    char device_id[16]; /* IMEI */
    char firmware[31], hardware[31];
    uint32_t ready; /* MDM_READY_* */
    uint32_t pin;   /* what the card waits for: 0 nothing, 1 PIN1, 2 PUK1 */
    char subscriber_id[16], iccid[21];
    bool radio; /* online */
    /* Windows' switch is off and the modem stays online for
       calls and messages: Windows is told of a radio that is off, with no network and no data */
    bool data_off;
    bool sms_road; /* a network or the IMS of the card messages go out by stands, whatever the switch says */
    char home_id[7], home_name[21];
    uint32_t reg, packet; /* MDM_REG_*, MDM_PACKET_* */
    uint32_t data_class;  /* MDM_CLASS_* of the serving radio */
    uint32_t classes;     /* what the cell offers: data_class, and 5G beside it when it says so */
    uint32_t nr_rsrp,
        nr_snr; /* the 5G signal on MBIM's scales, MDM_RSRP_UNKNOWN and MDM_SNR_UNKNOWN when not measured */
    uint32_t slot, slot_state[2]; /* the slot in use (1, 2; 0 none), the two slots as MBIM's UICC slot states */
    char serving_id[7], serving_name[21];
    uint32_t rssi;      /* 0..31, 99 unknown */
    bool sms_ims;       /* the modem's IMS carries messages now, over Wi-Fi: no cellular network is needed */
    bool wifi_calls;    /* the card's IMS stands and its voice goes over Wi-Fi */
    uint32_t slot_kept; /* the slot chosen before; Windows' question at the start can come before the card is read */
    uint64_t up_bps, down_bps;                    /* the channel's highest rates, 0 unknown */
    uint32_t activation;                          /* MDM_ACT_* of the one session */
    uint32_t nw_error;                            /* the network's cause when the last start was refused, 0 none */
    uint32_t address, gateway, mask, dns[2], mtu; /* a.b.c.d as a << 24 | b << 16 | c << 8 | d */
    bool profile;                                 /* the modem's default profile was read */
    char apn[101];
    uint32_t profile_auth; /* MBIM: 0 none, 1 PAP, 2 CHAP */
    uint64_t in_octets, in_packets, out_octets, out_packets;
    uint32_t in_discards, out_discards;
};

/* Digits of a card file in swapped BCD up to the filler (the card's number, EF 2FE2); their count, 0 when `size` is
   too small. */
uint32_t mdm_bcd_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* The subscriber's number out of EF 6F07 (a length byte, then swapped BCD after a parity half); 0 when it is not one. */
uint32_t mdm_imsi_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* `n` bytes copied as text when all are digits; else 0. */
uint32_t mdm_digits_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* A network's code, "46000" or "310260" (`three`: its second part has three digits); 0 when out of range. */
uint32_t mdm_plmn_text(uint32_t mcc, uint32_t mnc, bool three, char *out, uint32_t size);
/* The printable ASCII of a name, at most size - 1 characters. */
uint32_t mdm_name_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* the card's own network out of the card: EF AD (6FAD, how many of the subscriber's digits name the network) with
   the subscriber's number, and EF SPN (6F46, the operator's name; only its plain letters). 0: the card does not say. */
uint32_t mdm_home_text(const uint8_t *ad, uint32_t n, const char *subscriber, char *out, uint32_t size);
uint32_t mdm_spn_text(const uint8_t *spn, uint32_t n, char *out, uint32_t size);
/* dBm on MBIM's scale: 0 (-113 or less) .. 31 (-51 or more), 99 unknown. */
uint32_t mdm_rssi_code(int32_t dbm);
/* a 5G cell's strength (dBm) and signal to noise (tenths of a dB) on the scales of MBIM's extensions 2.0:
   0 (below -156) .. 126 (-31 or more); 0 (below -23) .. 127 (40 or more); -32768: unknown. */
uint32_t mdm_rsrp_code(int32_t dbm);
uint32_t mdm_snr_code(int32_t tenths);
/* QMI's radio interface as an MBIM data class, 0 when there is none for it. */
uint32_t mdm_data_class(uint32_t radio_interface);

/* ---- mdm_mbim.c ---- */

/* What Windows asked for in MBIM CONNECT. Kept only for the length of the request. */
struct mdm_connect {
    char apn[101], user[65], password[65]; /* empty: none given */
    uint32_t auth;                         /* MBIM: 0 none, 1 PAP, 2 CHAP */
    uint32_t ip_type;                      /* MBIM: 0 default, 1 IPv4, 3 and 4 both */
};

enum {
    MDM_REFRESH_CARD,
    MDM_REFRESH_RADIO,
    MDM_REFRESH_HOME,
    MDM_REFRESH_NETWORK,
    MDM_REFRESH_SESSION,
    MDM_REFRESH_PROFILE,
    MDM_REFRESH_COUNTS
};

/* The three things Windows can change, and the cell brought up to date before an answer. All on the modem's thread. */
/* messages. What came from the network waits here, in memory only, until Windows has read and deleted it:
   one record a message as MBIM hands it over, a service-centre field (one octet 0 when the network gave none) and the
   message itself. Never logged; a slot is wiped when it is freed. */
#define MDM_SMS_SLOTS 16u
#define MDM_SMS_PDU   184u

enum { MDM_SMS_FREE, MDM_SMS_NEW, MDM_SMS_READ };

struct mdm_sms {
    bool ready; /* the modem's message service tells this side of arrivals */

    struct {
        uint8_t status, length;
        uint8_t pdu[MDM_SMS_PDU];
        uint32_t order; /* counts arrivals: which came first */
    } slot[MDM_SMS_SLOTS];

    uint32_t orders;
    uint32_t arrived; /* the slot (1..) of an arrival Windows has not been told of, 0 none */
    uint32_t in, out, unsent, no_room;
};

/* A message kept: its slot (1..), or 0 when all are taken by messages Windows has not read. (With all taken, the one
   Windows has read that came first gives its place: Windows keeps its own copy, and does not delete here.) */
uint32_t mdm_sms_keep(struct mdm_sms *s, const uint8_t *centre_and_message, uint32_t n);

struct mdm_mbim_ops {
    void *ctx;
    int (*radio)(void *ctx, bool on);                       /* 0 (cell->radio says the state now) or an errno */
    int (*connect)(void *ctx, const struct mdm_connect *c); /* 0 (activation, addresses) or an errno (nw_error) */
    int (*disconnect)(void *ctx);
    void (*refresh)(void *ctx, unsigned what); /* MDM_REFRESH_* */
    /* a message Windows composed, service-centre field first: 0 and the network's reference, or an errno
       (ETIMEDOUT: no answer). NULL: none can be sent. */
    int (*sms_send)(void *ctx, const uint8_t *pdu, uint32_t n, uint32_t *reference);
    /* the card in this slot (1, 2) is the one to use from now on: 0, EBUSY (a call is on). NULL: one slot. */
    int (*slot)(void *ctx, uint32_t slot);
};

#define MDM_MBIM_MESSAGE 4096u /* the longest control message either way (MbbDeviceSetMbimParameters) */

struct mdm_mbim {
    struct mdm_cell *cell;
    const struct mdm_mbim_ops *ops;
    struct mdm_sms *sms; /* set after mdm_mbim_init(); NULL: the message service is not offered */
    bool other;          /* set after mdm_mbim_init(): the second interface: a modem of its own with one
                                   slot, the card in cell->slot_state[0] */
    bool open;
    uint32_t events;     /* bit n: Windows wants the notification of Basic Connect command n */
    uint32_t sms_events; /* the same for the message service's commands */
    uint32_t ex_events;  /* the same for the extensions' commands */
    bool ex2;            /* Windows speaks the extensions 2.0: three answers have more fields */
    bool told_sms_ready;
    uint32_t signal_interval, rssi_threshold, error_threshold; /* as Windows set them; 0: ours */
    uint8_t context_type[16];                                  /* of the session Windows activated */
    uint8_t whole[MDM_MBIM_MESSAGE];                           /* a command arriving in fragments */
    uint32_t have, have_tid, have_next;

    struct { /* what Windows was told last */
        uint32_t ready, reg, reg_class, packet, packet_class, rssi, activation, address, gateway, dns[2], mtu;
        uint32_t classes, nr_rsrp, slot_state[2];
        bool ready_ids, radio, wifi_calls;
        char serving_id[7], serving_name[21];
    } told;

    uint32_t opens, closes, commands, indications, errors, unsupported, last_cid, last_status, cids;
    uint32_t radio_sets, connects, disconnects, apn_given, apn_chars, user_given;

    /* each kind of command Windows sent and how it was answered, once each: the service's first four bytes, the
       command, query or set, the status. For the log; nothing of the command's content. */
    struct {
        uint32_t service;
        uint16_t cid;
        uint8_t set, status;
    } seen[64];

    uint32_t seen_n;
};

void mdm_mbim_init(struct mdm_mbim *m, struct mdm_cell *cell, const struct mdm_mbim_ops *ops);
/* One message fragment from Windows. The answer, a whole message, is written to `out` (at least MDM_MBIM_MESSAGE
   bytes): its length, or 0 when there is none (more fragments to come, or nothing to say). */
uint32_t mdm_mbim_in(struct mdm_mbim *m, const uint8_t *fragment, uint32_t n, uint8_t *out, uint32_t size);
/* whether this message is a question that what is known answers, with nothing asked of the modem. Such a one
   may be given to mdm_mbim_in() while another command of Windows is still being carried out. */
bool mdm_mbim_plain(const struct mdm_mbim *m, const uint8_t *message, uint32_t n);
/* The next notification of a change Windows has not been told: its length, 0 when there is none. Called until 0. */
uint32_t mdm_mbim_notify(struct mdm_mbim *m, uint8_t *out, uint32_t size);

/* ---- mdm_sat.c: the audio DSP's own road to the modem ---- */

#define MDM_SAT_HEADER  24u
#define MDM_SAT_MESSAGE 1024u /* the longest message either way */

struct hk_mhi;

struct mdm_sat {
    const struct mdm_platform *p;
    struct hk_mhi *mhi;
    bool hello; /* the DSP has been told of this run of the modem */
    uint16_t seq;
    uint32_t hellos, answers, maps, contexts, starts, resets, refused, bad, said;
};

void mdm_sat_init(struct mdm_sat *s, const struct mdm_platform *p, struct hk_mhi *mhi);
/* Each writes a message for the DSP to `out` (MDM_SAT_MESSAGE bytes): its length, 0 when there is none.
   hello: where the modem is, once a run. gone: the modem stops (only after a hello).
   message: one message of the DSP's, done and answered. */
uint32_t mdm_sat_hello(struct mdm_sat *s, uint8_t *out, uint32_t size);
uint32_t mdm_sat_gone(struct mdm_sat *s, uint8_t *out, uint32_t size);
uint32_t mdm_sat_message(struct mdm_sat *s, const uint8_t *m, uint32_t n, uint8_t *out, uint32_t size);

/* ---- mdm_run.c ---- */

/* Stages, in order; the result says the last one reached. */
enum {
    MDM_STAGE_NONE,
    MDM_STAGE_FILES,     /* modem_a mounted, sbl1.mbn read */
    MDM_STAGE_MHI,       /* memory for the rings */
    MDM_STAGE_SBL,       /* boot loader taken through BHI, SBL's Sahara channels started */
    MDM_STAGE_IMAGES,    /* Sahara: all images handed over */
    MDM_STAGE_MISSION,   /* the modem in EE AMSS on the same link */
    MDM_STAGE_CHANNELS,  /* mission channels started */
    MDM_STAGE_QRTR,      /* a QRTR datagram from the modem */
    MDM_STAGE_DMS_FOUND, /* DMS (service 2) announced */
    MDM_STAGE_DMS,       /* DMS answered */
    MDM_STAGE_RADIO,     /* the radio on: DMS reports online (0) */
    MDM_STAGE_SIM,       /* UIM answered: the card state of each slot */
    MDM_STAGE_NAS,       /* NAS answered: registration state */
    MDM_STAGE_HELD,      /* still up, online, at the end of the watch */
};

struct mdm_result {
    uint32_t version; /* 7  */
    uint32_t stage;
    int32_t error; /* errno of the step that stopped, 0 */
    uint32_t sbl_bytes, sbl_sum;
    uint32_t ee_sbl, images, bytes_lo, bytes_hi, unknown_id, read_errors;
    uint32_t mission_ms; /* from the boot loader's hand-over */
    uint32_t loopback;   /* echoes */
    uint32_t qrtr_in, qrtr_out, hellos, servers, resumes;
    uint32_t dms_node, dms_port;
    uint32_t mode_before, mode_after; /* DMS operating mode before and after the online request, 0xff unknown */
    uint32_t online_result,
        online_error; /* 0 accepted, 1 refused (online_error), 2 not sent (already online), ~0 no answer */
    uint32_t efs_syncs;
    uint32_t ee_end, mhistatus_end, link_down, held_s;
    uint32_t queue_drops, sys_errors, qrtr_lookups, qrtr_dropped;
    uint32_t ee_start, mhistatus_start;
    uint32_t mode_settled, online_tries;      /* mode_settled: not read any more, stays 0xff (the layout is kept) */
    uint32_t off_result, off_error, mode_end; /* the radio off (low power) when stopped: as online_result */
    uint32_t uim_result, uim_error,
        uim_slots; /* uim_result as online_result; card state 0 absent, 1 present, 2 error */
    uint32_t card_state[2], card_error[2], card_apps[2];
    uint32_t nas_result, nas_error, nas_polls, registration, cs_attach, ps_attach, radio_count, radio_first;
    uint32_t registered_polls, searching_polls; /* polls that read 1 (registered) and 2 (searching) */
    uint32_t signal_result, signal_error, signal_radio;
    int32_t signal_dbm;
    uint32_t tftp_reads, tftp_writes, tftp_missing, tftp_refused, tftp_done, tftp_client_errors, tftp_announced;
    uint32_t tftp_bytes_out, tftp_bytes_in;
    uint32_t sim_known, sim_slot, app_type, app_state, perso_state, pin1_state, gw_bound, sim_polls;
    uint32_t provision_tries, provision_result, provision_error; /* provision_result as online_result; 2 not needed */
    uint32_t ready_ms, registered_ms; /* from the radio on to the USIM ready and bound, and to registered; 0 never */
    uint32_t off_wait_ms;             /* how long the mode took to read low power after the request */
    /* each *_result as online_result (0 accepted, 1 refused with *_error, ~0 no answer or not asked) */
    uint32_t format_result, format_error, data_iface;
    uint32_t bind_result, bind_error, family_result, family_error;
    uint32_t start_result, start_error, start_tries, end_reason, end_type, end_verbose;
    uint32_t settings_result, settings_error, address_kind, dns_servers, mtu;
    uint32_t data_to_modem, data_from_modem, data_dropped, data_commands, data_other_mux, data_ms;
    uint32_t stop_result, stop_error;
    /* Windows' side. Counts, states and lengths only: no identifier is ever put here. */
    uint32_t net_adapter; /* the driver's own: 0 made and started, else the NTSTATUS; ~0 Windows asked for none yet */
    uint32_t net_link, net_from_host, net_not_ip4, net_dropped;
    uint32_t net_tx_queues, net_rx_queues, net_tx_lost, net_rx_lost, net_adapters, net_asked; /* the driver's own */
    uint32_t mbb_in, mbb_fetched, mbb_refused, mbb_lost, mbb_empty; /* the driver's own message queues */
    uint32_t ready_wait_ms; /* the driver's own: how long D0Entry waited for the start; ~0 it gave up */
    uint32_t mbim_in, mbim_out, mbim_opens, mbim_closes, mbim_commands, mbim_indications, mbim_errors;
    uint32_t mbim_unsupported, mbim_last_cid, mbim_last_status, mbim_cids; /* mbim_cids: bit n, command n was asked */
    uint32_t mbim_open, mbim_events;
    uint32_t radio_sets, radio_on, connects, disconnects, activation, nw_error;
    uint32_t apn_given, apn_chars, user_given; /* of Windows' last connect: whether it named an access point */
    /* each *_result as online_result; the lengths of what was read, never the text */
    uint32_t id_result, id_error, device_id_digits;
    uint32_t iccid_result, iccid_error, iccid_digits, imsi_result, imsi_error, imsi_digits;
    uint32_t home_result, home_error, home_id_digits, home_name_chars;
    uint32_t serving_id_digits, serving_name_chars, roaming;
    uint32_t profile_result, profile_error, profile_apn_chars;
    uint32_t rates_result, rates_error, rate_up_kbps, rate_down_kbps;
    uint32_t ready_state, register_state, packet_state, data_class, rssi_code; /* as Windows is told them */
    uint32_t session_result, session_error, session_lost;
    char revision[96], model[48], manufacturer[48];
};

/*
 * The whole start, then service (EFS saves, QRTR) until p->stopping(); after `watch_s` seconds of that the stage is HELD.
 * Returns after hk_mhi_power_down(): the caller still turns bus mastering off before it frees the memory.
 */
void mdm_run(struct mdm_result *r, const struct mdm_platform *p, const struct hk_mhi_ops *ops, void *mhi_ctx,
             uint32_t watch_s);
/* When the modem was not started, or after mdm_run() returned on a failed start: Windows' MBIM messages are answered
   until p->stopping() (OPEN is refused), so nothing of Windows waits for a modem that is not there. */
void mdm_idle(struct mdm_result *r, const struct mdm_platform *p);
/* The hk_mhi_ops.receive and .status of the driver hand on to these (called on mdm_run's thread, from the MHI host). */
void mdm_receive(unsigned channel, const void *data, size_t length);
void mdm_status(enum hk_mhi_status what);
