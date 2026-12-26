/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_mbim.h -- the MBIM function Windows' mobile-broadband class extension talks to */
#pragma once
#include "mdm.h"
#include "mdm_cell.h"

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
