/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The SDX55's start and its work, on one thread:
 *   sbl1.mbn through BHI; Sahara on channels 2/3 until the modem has its images; its mission (EE AMSS) on the same link;
 *   the mission's channels (LOOPBACK 0/1, EFS 10/11, IPCR 20/21), the failure-reason buffer, the wake vote, a loopback ping;
 *   QRTR HELLO and lookups, our TFTP server from the first datagram on; DMS: mode, manufacturer, model, revision.
 *   Then the modem is Windows' cellular interface: Windows speaks MBIM to the driver (mdm_mbim.c) and decides when the
 *   radio goes on and when a session starts and stops, with the access point Windows names. When stopped, the radio goes
 *   to low power before MHI goes down.
 * For Windows' page the device's, the card's and the subscriber's numbers, the networks' codes and names and the default
 * profile's access point are read from the modem into struct mdm_cell. They go to Windows and nowhere else: no line of
 * the log and no field of the result has them. The session's packets go to and from Windows' adapter as they are.
 */
#include "mdm.h"

#define QUEUE  32
#define PACKET 0x2000u

static struct {
    uint8_t (*data)[PACKET];
    uint32_t length[QUEUE], channel[QUEUE];
    uint32_t head, tail, drops;
    uint32_t loopback, sys_errors;
    bool mission;
} in;

static struct hk_mhi mhi;
static struct mdm_fat fat;
static struct mdm_sahara sahara;
static struct mdm_qrtr qrtr;
static struct mdm_tftp tftp;
static struct mdm_data data;
static uint32_t data_handle;
static bool data_formatted, data_bound[2];   /* (bound: our first client, the second card's) */
static uint32_t data_port = MDM_QRTR_CLIENT; /* the client Windows' session is of */
static struct mdm_cell cell;
static struct mdm_mbim mbim;
static struct mdm_dcm dcm, dcm2; /* (dcm2, the second card's) */
static struct mdm_diag diag;     /* the modem's own messages, through a list */
static struct mdm_sms sms;       /* messages waiting for Windows */
static struct mdm_sat sat;       /* the audio DSP's road to the modem */
static struct mdm_phone phone;   /* what the phone device says */
static struct mdm_ussd ussd;     /* a code to the network and its answer */
static struct mdm_fix fix;       /* the receiver's last report; wiped when nobody wants it */

static struct {
    bool on;
    uint32_t interval, reports, places, skies, best, most;
    uint64_t since, retry_at, say_at;
} gnss;

static uint32_t run_id;                 /* this run of the modem, for the DSP's driver; never 0 */
static const struct mdm_platform *host; /* NULL: Windows has no adapter of ours */

static struct {
    uint32_t from_host, not_ip4, dropped, link;
} net;

/* (the three things Windows changes are asked through mdm_mbim.c, on mdm_run's thread: what they work with) */
static struct {
    const struct mdm_platform *p;
    struct mdm_result *r;
    const struct hk_mhi_ops *ops;
    void *ctx;
} run;

static uint64_t radio_at, poll_at, fresh[7];
static uint32_t iccid_tries, imsi_tries, home_tries, profile_tries, rates_class;

static uint64_t ms_now(const struct mdm_platform *p) { return p->nanoseconds(p->ctx) / 1000000u; }

/* (the MHI host calls this from hk_mhi_interrupt / hk_mhi_send on our thread: queued, handled by run_host_events()) */
void mdm_receive(unsigned channel, const void *data, size_t length)
{
    uint32_t at;
    if (channel == MDM_DIAG_DL) { /* (read at once, it sends nothing: a flood of it must not fill the queue) */
        mdm_diag_packet(&diag, data, (uint32_t)length, run.p ? (uint32_t)ms_now(run.p) : 0);
        return;
    }
    if (!in.data || in.head - in.tail >= QUEUE || length > PACKET) {
        in.drops++;
        return;
    }
    at = in.head % QUEUE;
    memcpy(in.data[at], data, length);
    in.length[at] = (uint32_t)length;
    in.channel[at] = channel;
    in.head++;
}

void mdm_status(enum hk_mhi_status what)
{
    if (what == HK_MHI_MISSION)
        in.mission = true;
    else
        in.sys_errors++;
}

static void dispatch_packet(unsigned channel, const uint8_t *d, uint32_t n)
{
    switch (channel) {
    case 3:
        mdm_sahara_packet(&sahara, d, n);
        break;
    case 11:
        mdm_efs_packet(&sahara, d, n);
        break;
    case 21:
        mdm_qrtr_packet(&qrtr, d, n);
        break;
    case 1:
        in.loopback++;
        break;
    case MDM_DATA_DL:
        mdm_data_packet(&data, d, n);
        break;
    default:
        break;
    }
}

/* the modem rests when nothing is to be done (rest_step). on: in service */
static struct {
    bool on, held, off;
    uint32_t why;
    uint64_t since, until, look_at, ask_at;
    bool allowed;
    uint32_t dsp;                                             /* the DSP's channel commands seen */
    uint32_t looks, asleep;                                   /* the modem's state read once a second */
    uint32_t cycles, cycle_end, cycle_m3, cycle_m0, cycle_ms; /* struct mdm_rest */
    /* quiet: the screen is dark and there is no call; rang: a call that comes in was seen */
    bool quiet, rang;
    uint64_t full_at, dark_since;
    uint32_t stirs, dark_ms, dark_stirs, dark_looks, dark_asleep, lit;
} resting;

static uint64_t run_ms(void) { return run.p ? ms_now(run.p) : 0; }

/* a packet of the session, for Windows as it is */
static void deliver_to_windows(void *ctx, const uint8_t *packet, uint32_t n)
{
    (void)ctx;
    if (host && net.link)
        host->net_give(host->ctx, packet, n);
}

/* the packets Windows sent since the last time (64 at most a turn): the session is IPv4, the others are counted */
static bool net_poll(void)
{
    static uint8_t packet[1500];
    bool any = false;
    for (unsigned i = 0; host && i < 64; i++) {
        uint32_t n = host->net_take(host->ctx, packet, sizeof(packet));
        if (!n)
            break;
        any = true;
        net.from_host++;
        if (packet[0] >> 4 != 4)
            net.not_ip4++;
        else if (mdm_data_send(&data, packet, n) != 0)
            net.dropped++;
    }
    return any;
}

/* the host's events once, then what they queued (a handler may queue more: each entry is copied out first) */
static bool run_host_events(void)
{
    static uint8_t one[PACKET];
    bool any = net_poll();
    uint64_t now = resting.on ? run_ms() : 0;
    bool asleep = false;
    /* in service the rings are looked at, which are in memory; the registers, and every doorbell again, once a
       second. Doorbells wake the modem: while it sleeps and has been sent all, every 30 s will do (5 minutes
       with the screen dark), and its state is read every 10 s with the screen dark. */
    if (resting.on && now >= resting.look_at) {
        uint32_t state = hk_mhi_device_state(&mhi);
        asleep = state == HK_MHI_STATE_M1 || state == HK_MHI_STATE_M2;
        resting.looks++;
        resting.asleep += asleep;
        resting.dark_looks += resting.quiet;
        resting.dark_asleep += resting.quiet && asleep;
        resting.look_at = now + (resting.quiet ? 10000 : 1000);
        asleep = asleep && now < resting.full_at && hk_mhi_sent_all(&mhi);
    } else if (resting.on) {
        asleep = true; /* (not looked at now) */
    }
    if (asleep) {
        hk_mhi_poll(&mhi);
    } else {
        hk_mhi_interrupt(&mhi, -1);
        resting.full_at = now + (resting.quiet ? 300000 : 30000);
    }
    while (in.tail != in.head) {
        uint32_t at = in.tail % QUEUE, n = in.length[at], ch = in.channel[at];
        memcpy(one, in.data[at], n);
        in.tail++;
        dispatch_packet(ch, one, n);
        any = true;
    }
    return any;
}

static bool link_up(const struct hk_mhi_ops *ops, void *ctx) { return ops->read(ctx, 0) != 0xffffffffu; }

/* Windows' side, as counts and states; of every identifier only its length */
static void mbim_fill(struct mdm_result *r)
{
    r->mbim_opens = mbim.opens;
    r->mbim_closes = mbim.closes;
    r->mbim_commands = mbim.commands;
    r->mbim_indications = mbim.indications;
    r->mbim_errors = mbim.errors;
    r->mbim_unsupported = mbim.unsupported;
    r->mbim_last_cid = mbim.last_cid;
    r->mbim_last_status = mbim.last_status;
    r->mbim_cids = mbim.cids;
    r->mbim_open = mbim.open;
    r->mbim_events = mbim.events;
    r->radio_sets = mbim.radio_sets;
    r->radio_on = cell.radio;
    r->connects = mbim.connects;
    r->disconnects = mbim.disconnects;
    r->activation = cell.activation;
    r->nw_error = cell.nw_error;
    r->apn_given = mbim.apn_given;
    r->apn_chars = mbim.apn_chars;
    r->user_given = mbim.user_given;
    r->serving_id_digits = (uint32_t)strlen(cell.serving_id);
    r->serving_name_chars = (uint32_t)strlen(cell.serving_name);
    r->ready_state = cell.ready;
    r->register_state = cell.reg;
    r->packet_state = cell.packet;
    r->data_class = cell.data_class;
    r->rssi_code = cell.rssi;
}

static void fill_result(struct mdm_result *r, const struct hk_mhi_ops *ops, void *ctx)
{
    r->images = sahara.images;
    r->bytes_lo = sahara.bytes_lo;
    r->bytes_hi = sahara.bytes_hi;
    r->unknown_id = sahara.unknown_id;
    r->read_errors = sahara.read_errors;
    r->loopback = in.loopback;
    r->qrtr_in = qrtr.in;
    r->qrtr_out = qrtr.out;
    r->hellos = qrtr.hellos;
    r->servers = qrtr.servers;
    r->resumes = qrtr.resumes;
    r->qrtr_lookups = qrtr.lookups_from_modem;
    r->qrtr_dropped = qrtr.dropped;
    r->efs_syncs = sahara.efs.syncs;
    r->queue_drops = in.drops;
    r->sys_errors = in.sys_errors;
    r->tftp_reads = tftp.reads;
    r->tftp_writes = tftp.writes;
    r->tftp_missing = tftp.missing;
    r->tftp_refused = tftp.refused;
    r->tftp_done = tftp.done;
    r->tftp_client_errors = tftp.client_errors;
    r->tftp_announced = qrtr.tftp_announced;
    r->tftp_bytes_out = (uint32_t)tftp.bytes_out;
    r->tftp_bytes_in = (uint32_t)tftp.bytes_in;
    r->data_to_modem = data.to_modem;
    r->data_from_modem = data.from_modem;
    r->data_dropped = data.dropped_in + data.dropped_out;
    r->data_commands = data.commands;
    r->data_other_mux = data.other_mux;
    r->net_link = net.link;
    r->net_from_host = net.from_host;
    r->net_not_ip4 = net.not_ip4;
    r->net_dropped = net.dropped;
    mbim_fill(r);
    if (link_up(ops, ctx)) {
        r->ee_end = mhi.bhi ? ops->read(ctx, mhi.bhi + MHI_BHI_EXECENV) : 0xff;
        r->mhistatus_end = ops->read(ctx, MHI_REG_MHISTATUS);
    } else {
        r->link_down = 1;
    }
}

static void enter_stage(struct mdm_result *r, const struct mdm_platform *p, const struct hk_mhi_ops *ops, void *ctx,
                        uint32_t s)
{
    r->stage = s;
    fill_result(r, ops, ctx);
    mdm_say(p, "stage %u", s);
    p->report(p->ctx, r);
}

/* While the modem has not answered yet, Windows' questions that
   need nothing of it are answered here. The first message that does need it is held for mbim_poll(); those behind it
   wait until it is being carried out. */
/* Windows has two cellular interfaces of ours: the first is the card data
   goes by, with everything as before; the second shows the other card (other_look). Each has its own road and state. */
static struct mdm_mbim mbim_other;
static struct mdm_cell other;

static struct {
    struct mdm_mbim *m;
    uint8_t held[MDM_MBIM_MESSAGE];
    uint32_t held_n, said;
} windows[2] = {{.m = &mbim}, {.m = &mbim_other}};

static bool window_there(const struct mdm_platform *p, uint32_t i)
{
    return i ? p->other_take && p->other_give : p->mbim_take && p->mbim_give;
}

static uint32_t window_take(const struct mdm_platform *p, uint32_t i, uint8_t *message, uint32_t size)
{
    return (i ? p->other_take : p->mbim_take)(p->ctx, message, size);
}

static void window_give(const struct mdm_platform *p, uint32_t i, const uint8_t *message, uint32_t n)
{
    (i ? p->other_give : p->mbim_give)(p->ctx, message, n);
}

static void mbim_meanwhile(const struct mdm_platform *p)
{
    static uint8_t answer[MDM_MBIM_MESSAGE];
    uint32_t k;
    for (uint32_t w = 0; run.r && w < 2; w++) {
        for (unsigned i = 0; i < 8 && window_there(p, w); i++) {
            if (!windows[w].held_n)
                windows[w].held_n = window_take(p, w, windows[w].held, sizeof(windows[w].held));
            if (!windows[w].held_n || !mdm_mbim_plain(windows[w].m, windows[w].held, windows[w].held_n))
                break;
            run.r->mbim_in++;
            k = mdm_mbim_in(windows[w].m, windows[w].held, windows[w].held_n, answer, sizeof(answer));
            memset(windows[w].held, 0, windows[w].held_n);
            windows[w].held_n = 0;
            if (k) {
                window_give(p, w, answer, k);
                run.r->mbim_out++;
            }
            memset(answer, 0, sizeof(answer));
        }
    }
}

/* a request the modem took longer than a second over, or never answered: which one, 24 lines a start at most */
static uint32_t slow_lines;

static void slow_said(const struct mdm_platform *p, uint32_t service, uint16_t message, uint32_t ms, bool answered)
{
    if (ms < 1000 || slow_lines >= 24)
        return;
    slow_lines++;
    mdm_say(p, "qmi: service %u message 0x%04x: %s after %u ms", service, message, answered ? "answered" : "no answer",
            ms);
}

static void pipe_meanwhile(const struct mdm_platform *p);

/* a QMI request to `service` and its answer within `ms`; 0, or an errno. `stopping`: also while the driver stops (the
   radio off at the end) */
static int qmi_at(const struct mdm_platform *p, uint32_t service, uint16_t message, const uint8_t *tlvs, uint32_t n,
                  uint32_t ms, bool stopping)
{
    int e = mdm_qmi_request(&qrtr, service, message, tlvs, n);
    uint64_t until = ms_now(p) + ms;
    if (e)
        return e;
    while (!qrtr.answered && ms_now(p) < until && (stopping || !p->stopping(p->ctx))) {
        if (!run_host_events())
            p->sleep_us(p->ctx, 500);
        if (!stopping) {
            mbim_meanwhile(p);
            pipe_meanwhile(p);
        }
    }
    slow_said(p, service, message, (uint32_t)(ms_now(p) + ms - until), qrtr.answered);
    if (!qrtr.answered) {
        qrtr.waiting = false;
        return ETIMEDOUT;
    }
    return 0;
}

static int send_dms_request(const struct mdm_platform *p, uint16_t message, const uint8_t *tlvs, uint32_t n,
                            uint32_t ms)
{
    return qmi_at(p, 2, message, tlvs, n, ms, false);
}

/* the result of the last request as the result fields keep it: 0 accepted, 1 refused (*error), ~0 no answer (e) */
static uint32_t request_outcome(int e, uint32_t *error)
{
    uint16_t code = 0xffff;
    uint32_t r = e ? 0xffffffffu : (uint32_t)(mdm_qmi_result(&qrtr, &code) == 0 ? 0 : 1);
    *error = e ? (uint32_t)e : code;
    return r;
}

static void wait_ms(const struct mdm_platform *p, uint32_t ms)
{
    for (uint64_t until = ms_now(p) + ms; ms_now(p) < until && !p->stopping(p->ctx);)
        if (!run_host_events())
            p->sleep_us(p->ctx, 1000);
}

static struct mdm_sim card;
static uint32_t card_view;

static struct fifth {
    uint64_t at;
    uint32_t said;
} nr[2]; /* of each interface's card: 5G's signal was last measured; what was said */

static uint32_t calls_n;  /* (the calls: below) */
static bool voice_events; /* the modem tells of call events by itself (Voice 0x03 taken) */
static bool sms_told;     /* and of messages (WMS 0x01 taken); sms.ready stays, for Windows, while it is asked again */

/* the slot whose card is used: 0 as before (the subscription's,
   else a ready one). What was read from the other slot's card is forgotten with it. */
static uint32_t slot_want, slot_read;
/* Both cards are subscriptions, each in standby with a client of ours: the first (as with one card: Wi-Fi calling is its)
   and the second. Windows is told of one: the slot chosen, or while none was, the one that has a network (slot_auto). */
static bool slot_one; /* one card at a time: asked for (SlotKeep's bit 4), or the modem refused a second subscription */
static uint32_t slot_auto, slot_better, session_tries[5], slot1_waits, cards_there;

static struct {
    bool nas, wds, voice, wms, ims, events, sms, looked;
    bool first_voice, first_wms; /* our first client's calls and messages are the first card's only */
    uint32_t tries, key;
    uint32_t reg[2], radio[2], service[2]; /* of the first and the second subscription: registration, radio, IMS */
    bool wifi[2];                          /* and whether its voice goes over Wi-Fi */
    uint64_t bind_at, ims_at;
} two;

/* the client of the card Windows is told of */
static uint32_t card_port(void)
{
    return card.known && card.bound && card.session == 2 ? MDM_QRTR_SECOND : MDM_QRTR_CLIENT;
}

static bool second_stands(void)
{
    return card.second_index != 0xffff && mdm_sim_slot(card.second_index) != 0 && card.slots != 0;
}

/* the client of a slot's card, 0 when that card is no subscription */
static uint32_t slot_port(uint32_t slot)
{
    return !slot || !card.slots                      ? 0
           : slot == mdm_sim_slot(card.second_index) ? MDM_QRTR_SECOND
           : slot == mdm_sim_slot(card.gw_index)     ? MDM_QRTR_CLIENT
                                                     : 0;
}

/* the client calls, messages and codes go out by: the slot the user picked for them, else Windows' card */
static uint32_t line_port(void)
{
    uint32_t port = slot_port(phone.line);
    return port ? port : card_port();
}

static void card_forget(struct mdm_result *r)
{
    memset(cell.iccid, 0, sizeof(cell.iccid));
    memset(cell.subscriber_id, 0, sizeof(cell.subscriber_id));
    memset(cell.home_id, 0, sizeof(cell.home_id));
    memset(cell.home_name, 0, sizeof(cell.home_name));
    memset(cell.apn, 0, sizeof(cell.apn));
    cell.profile = false;
    nr[0].at = 0;
    iccid_tries = imsi_tries = home_tries = profile_tries = rates_class = 0;
    r->provision_tries = 0; /* (another card gets its own tries) */
}

/* a slot as MBIM's extensions say it: 3 empty (also "error 3", no card answered), 4 not ready, 5 active, 6 an error */
static uint32_t slot_state(const struct mdm_sim *s, uint32_t i)
{
    if (s->card_state[i] == 1)
        return s->card_apps[i] ? 5 : 4;
    return s->card_state[i] == 2 && s->card_error[i] != 3 ? 6 : 3;
}

/* UIM Get Card Status (0x2f), TLV 0x10 (mdm_sim.c): the slots' card states and the application to use. Only states are
   kept and logged, on change. */
static void read_card_status(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t n = 0, view;
    const uint8_t *v;
    int e = qmi_at(p, 11, 0x002f, NULL, 0, 3000, false);
    r->sim_polls++;
    r->uim_result = request_outcome(e, &r->uim_error);
    card.want = slot_want ? slot_want : slot_auto;
    if (r->uim_result != 0 || !(v = mdm_qmi_tlv(&qrtr, 0x10, &n)) || mdm_sim_parse(&card, v, n) != 0) {
        mdm_say(p, "uim card status: %d, result %u error %u, %u bytes", e, r->uim_result, r->uim_error, n);
        if (r->uim_result == 0)
            r->uim_result = 3; /* answered without a whole card status */
        memset(&card, 0, sizeof(card));
        return;
    }
    r->uim_slots = card.slots;
    for (unsigned i = 0; i < 2; i++) {
        r->card_state[i] = card.card_state[i];
        r->card_error[i] = card.card_error[i];
        r->card_apps[i] = card.card_apps[i];
    }
    for (unsigned i = 0; i < 2; i++)
        cell.slot_state[i] = slot_state(&card, i);
    if (card.known && card.slot != slot_read) {
        if (slot_read) {
            mdm_say(p, "uim: the card used is now the one in slot %u, before in slot %u", card.slot, slot_read);
            card_forget(r);
        }
        slot_read = card.slot;
    }
    if (cards_there & ~((card.card_state[0] == 1) | (card.card_state[1] == 1) << 1)) {
        /* a card went: the next one gets its own tries, and whether the modem takes two is asked afresh */
        memset(session_tries, 0, sizeof(session_tries));
        r->provision_tries = slot1_waits = slot_auto = slot_better = 0;
    }
    cards_there = (card.card_state[0] == 1) | (card.card_state[1] == 1) << 1;
    cell.slot = card.known ? card.slot : 0;
    r->sim_known = card.known;
    r->sim_slot = card.slot;
    r->app_type = card.app_type;
    r->app_state = card.app_state;
    r->perso_state = card.perso_state;
    r->pin1_state = card.pin1_state;
    r->gw_bound = card.bound;
    view = (card.second_index & 0x1ff) * 0x9e3779b1u ^ (card.gw_index & 0x1ff) * 0x85ebca6bu;
    view ^= card.card_state[0] | card.card_state[1] << 4 | card.slot << 8 | card.app_type << 12 | card.app_state << 16 |
            card.perso_state << 20 | (uint32_t)card.bound << 24 | (uint32_t)card.known << 25 | card.pin1_state << 26;
    if (view == card_view)
        return;
    card_view = view;
    mdm_say(p, "uim: %u slots, card states %u %u (0 absent, 1 present, 2 error), errors %u %u, applications %u %u",
            card.slots, card.card_state[0], card.card_state[1], card.card_error[0], card.card_error[1],
            card.card_apps[0], card.card_apps[1]);
    if (card.known)
        mdm_say(
            p,
            "uim: application in slot %u: type %u (1 SIM, 2 USIM), state %u (1 detected, 2 PIN, 3 PUK, 7 ready), "
            "personalisation %u, PIN1 state %u, a subscription %s; the first is of slot %u, the second of slot %u (0 none)",
            card.slot, card.app_type, card.app_state, card.perso_state, card.pin1_state, card.bound ? "yes" : "no",
            mdm_sim_slot(card.gw_index), mdm_sim_slot(card.second_index));
    if (card.known && (card.app_state == 2 || card.app_state == 3))
        mdm_say(p, "uim: the card asks for its PIN or PUK: none is ever sent, the owner unlocks it elsewhere");
}

/* UIM Change Provisioning Session (0x38): the card's USIM made the primary subscription, as the XNU path's
   modem_bringup; three tries at most. The modem registers by itself once the application is ready. */
static void provision_card(const struct mdm_platform *p, struct mdm_result *r)
{
    static const char *const asked[5] = {"", "made the first subscription", "made the second subscription",
                                         "to give the first subscription back", "to give the second subscription back"};
    uint8_t tlvs[10 + sizeof(card.of[0].aid)];
    uint32_t n, slot,
        error = 0, result,
        what = mdm_sim_next(&card, slot_one || session_tries[MDM_SIM_TAKE_SECOND] >= 3, &slot, tlvs, sizeof(tlvs), &n);
    int e;
    if (what == MDM_SIM_NOTHING) {
        if (r->provision_tries == 0 && card.known && card.bound)
            r->provision_result = 2;
        return;
    }
    /* (at the start the second slot's card can be read before the first's: 10 looks for that one, so that a phone's cards
       keep their places) */
    if (what == MDM_SIM_TAKE_FIRST && slot == 2 && card.card_state[0] == 1 && !card.card_apps[0] && slot1_waits++ < 10)
        return;
    if (what == MDM_SIM_TAKE_FIRST ? r->provision_tries >= 3 : session_tries[what] >= 3)
        return;
    e = qmi_at(p, 11, 0x0038, tlvs, n, 5000, false);
    result = request_outcome(e, &error);
    if (what == MDM_SIM_TAKE_FIRST) {
        n = ++r->provision_tries;
        r->provision_result = result;
        r->provision_error = error;
    } else {
        n = ++session_tries[what];
    }
    mdm_say(p, "uim: the card in slot %u asked %s%s (try %u): result %u error %u", slot,
            what == MDM_SIM_TAKE_FIRST || what == MDM_SIM_TAKE_SECOND ? "to be " : "", asked[what], n, result, error);
    if (what == MDM_SIM_TAKE_SECOND && result == 0)
        two.bind_at = 0;
    if (what == MDM_SIM_TAKE_SECOND && n == 3 && result)
        mdm_say(p, "uim: the modem does not take a second subscription: one card at a time, the one chosen");
}

#define QMI_WDS 1u
#define QMI_WDA 0x1au

static void add_tlv(uint8_t *t, uint32_t *k, uint8_t type, const void *v, uint32_t n)
{
    t[*k] = type;
    t[*k + 1] = (uint8_t)n;
    t[*k + 2] = (uint8_t)(n >> 8);
    memcpy(t + *k + 3, v, n);
    *k += 3 + n;
}

static void add_tlv32(uint8_t *t, uint32_t *k, uint8_t type, uint32_t v)
{
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    add_tlv(t, k, type, b, 4);
}

static uint32_t get_le32(const uint8_t *c)
{
    return (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24;
}

/* a TLV of four bytes in the last response, 0 when it is not there */
static uint32_t reply_tlv32(uint8_t type)
{
    uint32_t n = 0;
    const uint8_t *v = mdm_qmi_tlv(&qrtr, type, &n);
    return v && n >= 4 ? get_le32(v) : 0;
}

/* The DMS operating mode, 0xff when the modem did not say. */
static uint32_t operating_mode(const struct mdm_platform *p)
{
    uint32_t n;
    const uint8_t *v;
    uint16_t error;
    if (send_dms_request(p, 0x002d, NULL, 0, 3000) || mdm_qmi_result(&qrtr, &error) != 0 ||
        !(v = mdm_qmi_tlv(&qrtr, 1, &n)) || n < 1)
        return 0xff;
    return v[0];
}

static bool radio_went;

static void radio_is(const struct mdm_platform *p, bool on)
{
    if (on && !cell.radio && !radio_at)
        radio_at = ms_now(p);
    if (!on)
        radio_went = true; /* (what carries data is read again) */
    cell.radio = on;
}

/* DMS Get IDs (0x25), TLV 0x11: the device's number, which Windows asks for first. Said: how many digits. */
static void read_device_id(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t n = 0;
    const uint8_t *v;
    int e = send_dms_request(p, 0x0025, NULL, 0, 3000);
    r->id_result = request_outcome(e, &r->id_error);
    if (r->id_result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x11, &n))) {
        while (n && (v[n - 1] == 0 || v[n - 1] == ' '))
            n--;
        r->device_id_digits = mdm_digits_text(v, n, cell.device_id, sizeof(cell.device_id));
    }
    mdm_qmi_forget(&qrtr);
    mdm_say(p, "dms get ids: result %u error %u, a device number of %u digits", r->id_result, r->id_error,
            r->device_id_digits);
}

/* UIM Read Transparent (0x20): one of the two card files Windows' page needs, whole. Its bytes (in the last response),
   or NULL. `session`: 6 and 7 the card in slot 1 and 2, 0 and 2 the first and the second
   subscription. */
static const uint8_t *card_file(const struct mdm_platform *p, uint8_t session, uint16_t file, uint16_t directory,
                                uint32_t *result, uint32_t *error, uint32_t *n)
{
    uint8_t t[32], s[2] = {session, 0}, f[7], whole[4] = {0, 0, 0, 0};
    uint32_t k = 0, fn = 0, size = 0;
    const uint8_t *v;
    int e;
    f[fn++] = (uint8_t)file;
    f[fn++] = (uint8_t)(file >> 8);
    f[fn++] = directory ? 4 : 2;
    f[fn++] = 0x00; /* 3F00, the card's root */
    f[fn++] = 0x3f;
    if (directory) {
        f[fn++] = (uint8_t)directory;
        f[fn++] = (uint8_t)(directory >> 8);
    }
    add_tlv(t, &k, 0x01, s, 2);
    add_tlv(t, &k, 0x02, f, fn);
    add_tlv(t, &k, 0x03, whole, 4);
    e = qmi_at(p, 11, 0x0020, t, k, 5000, false);
    *result = request_outcome(e, error);
    if (*result != 0 || !(v = mdm_qmi_tlv(&qrtr, 0x11, &size)) || size < 2 ||
        (*n = (uint32_t)(v[0] | v[1] << 8)) > size - 2)
        return NULL;
    return v + 2;
}

/* The card's number (EF 2FE2) once a card is there, the subscriber's (EF 6F07 of the application) once it is ready
   and the subscription; five tries each. Said: how many digits. */
static void card_ids(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t n = 0;
    const uint8_t *v;
    if (!card.known)
        return;
    if (!cell.iccid[0] && iccid_tries < 5) {
        iccid_tries++;
        v = card_file(p, card.slot == 2 ? 7 : 6, 0x2fe2, 0, &r->iccid_result, &r->iccid_error, &n);
        if (v)
            r->iccid_digits = mdm_bcd_text(v, n, cell.iccid, sizeof(cell.iccid));
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "uim: the card's number read (try %u): result %u error %u, %u digits", iccid_tries, r->iccid_result,
                r->iccid_error, r->iccid_digits);
    }
    if (!cell.subscriber_id[0] && card.bound && card.app_state == 7 && imsi_tries < 5) {
        imsi_tries++;
        v = card_file(p, (uint8_t)card.session, 0x6f07, card.app_type == 2 ? 0x7fff : 0x7f20, &r->imsi_result,
                      &r->imsi_error, &n);
        if (v)
            r->imsi_digits = mdm_imsi_text(v, n, cell.subscriber_id, sizeof(cell.subscriber_id));
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "uim: the subscriber's number read (try %u): result %u error %u, %u digits", imsi_tries,
                r->imsi_result, r->imsi_error, r->imsi_digits);
    }
}

/* A card's application state as Windows is told it: `whole`, it is a subscription and its two numbers were read. */
static uint32_t ready_of(uint32_t state, bool whole, uint32_t *pin)
{
    *pin = 0;
    switch (state) {
    case 2: /* it waits for its PIN: none is ever sent from here, the card has to be unlocked elsewhere */
        *pin = 1;
        return MDM_READY_LOCKED;
    case 3:
        *pin = 2;
        return MDM_READY_LOCKED;
    case 5: /* PIN blocked for good */
    case 6: /* refused by the network */
        return MDM_READY_BAD_SIM;
    case 7:
        return whole ? MDM_READY_INITIALIZED : MDM_READY_OFF;
    default:
        return MDM_READY_OFF;
    }
}

/* The card as Windows is told it. Without a whole card status the last state stays. */
static void ready_state(struct mdm_result *r)
{
    if (r->uim_result != 0)
        return;
    cell.pin = 0;
    if (!card.known) {
        bool present = card.card_state[0] == 1 || card.card_state[1] == 1;
        bool error = card.card_state[0] == 2 || card.card_state[1] == 2;
        cell.ready = present ? MDM_READY_OFF : error ? MDM_READY_BAD_SIM : MDM_READY_NO_SIM;
        if (!present) {
            /* the card is gone: so is what was read from it */
            card_forget(r);
            slot_read = 0;
        }
        return;
    }
    cell.ready = ready_of(card.app_state, card.bound && cell.subscriber_id[0] && cell.iccid[0], &cell.pin);
}

/* The modem does not tell the home network of a card its network
   refuses (error 16), and each time Windows is told "not initialized" for it, it waits 5 s for the modem's information.
   The card itself says it. Said: how many digits and letters. */
static void home_from_card(const struct mdm_platform *p, struct mdm_cell *c, uint32_t session, uint32_t type)
{
    uint32_t n = 0, result = 0, error = 0, name_result = 0;
    uint16_t directory = type == 2 ? 0x7fff : 0x7f20;
    const uint8_t *v;
    if (!c->subscriber_id[0])
        return;
    v = card_file(p, (uint8_t)session, 0x6fad, directory, &result, &error, &n);
    if (v)
        mdm_home_text(v, n, c->subscriber_id, c->home_id, sizeof(c->home_id));
    if (c->home_id[0]) {
        v = card_file(p, (uint8_t)session, 0x6f46, directory, &name_result, &error, &n);
        if (v)
            mdm_spn_text(v, n, c->home_name, sizeof(c->home_name));
    }
    mdm_qmi_forget(&qrtr);
    mdm_say(
        p,
        "uim: the card's own network read from the card: results %u and %u, a code of %u digits, a name of %u characters",
        result, name_result, (uint32_t)strlen(c->home_id), (uint32_t)strlen(c->home_name));
}

/* NAS Get Home Network (0x25), of the client asking: the code and the name of the card's own network, once the subscription
   is ready; else, or without a name , from the card. */
static uint32_t home_read(const struct mdm_platform *p, struct mdm_cell *c, uint32_t session, uint32_t type,
                          uint32_t try_n, uint32_t *error)
{
    uint32_t n = 0, wn = 0, result = request_outcome(qmi_at(p, 3, 0x0025, NULL, 0, 3000, false), error);
    const uint8_t *v, *w;
    if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &n)) && n >= 5) {
        uint32_t mcc = (uint32_t)(v[0] | v[1] << 8), mnc = (uint32_t)(v[2] | v[3] << 8), chars = v[4];
        bool three = mnc > 99 || ((w = mdm_qmi_tlv(&qrtr, 0x12, &wn)) && wn >= 2 && w[1]);
        memset(c->home_id, 0, sizeof(c->home_id));
        memset(c->home_name, 0, sizeof(c->home_name));
        mdm_plmn_text(mcc, mnc, three, c->home_id, sizeof(c->home_id));
        mdm_name_text(v + 5, chars < n - 5 ? chars : n - 5, c->home_name, sizeof(c->home_name));
    }
    mdm_qmi_forget(&qrtr);
    mdm_say(p, "nas home network (try %u): result %u error %u, a code of %u digits, a name of %u characters", try_n,
            result, *error, (uint32_t)strlen(c->home_id), (uint32_t)strlen(c->home_name));
    if (!c->home_id[0] || !c->home_name[0])
        home_from_card(p, c, session, type);
    return result;
}

static void read_home_network(const struct mdm_platform *p, struct mdm_result *r)
{
    if (cell.home_id[0] || home_tries >= 5 || !card.known || !card.bound || card.app_state != 7)
        return;
    home_tries++;
    r->home_result = home_read(p, &cell, card.session, card.app_type, home_tries, &r->home_error);
    r->home_id_digits = (uint32_t)strlen(cell.home_id);
    r->home_name_chars = (uint32_t)strlen(cell.home_name);
}

/* The network as Windows is told it, while the radio is on: NAS Get Serving System (0x24: registration, attach, radio
   interfaces, roaming, the network's code and name) and Get Signal Strength (0x20), then once per kind of radio the
   channel's rates (WDS 0x23). Logged on change: states only. */
/* 5G. NAS Get Signal Info (0x4f), TLV 0x17: the 5G cell's strength and signal to noise, there when one is
   measured; on LTE also Get System Info (0x4d): TLV 0x4e, the cell offers 5G beside LTE, 0x4f, the network keeps this
   card from it. "5G beside LTE" is what is used only while its strength is measured; offered is told apart (classes). */
static void nr_look(const struct mdm_platform *p, struct mdm_cell *c, struct fifth *was, uint32_t radio)
{
    uint32_t n = 0, error = 0, result, offered = 0xff, kept = 0xff, key;
    int32_t rsrp = -32768, snr = -32768;
    const uint8_t *v;
    c->classes = c->data_class;
    if (radio == 8) {
        if (request_outcome(qmi_at(p, 3, 0x004d, NULL, 0, 3000, false), &error) == 0) {
            if ((v = mdm_qmi_tlv(&qrtr, 0x4e, &n)) && n >= 1)
                offered = v[0];
            if ((v = mdm_qmi_tlv(&qrtr, 0x4f, &n)) && n >= 1)
                kept = v[0];
        }
        mdm_qmi_forget(&qrtr);
        if (offered == 1 && kept != 1)
            c->classes |= MDM_CLASS_NSA;
    }
    result = request_outcome(qmi_at(p, 3, 0x004f, NULL, 0, 3000, false), &error);
    if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x17, &n)) && n >= 4) {
        rsrp = (int16_t)(v[0] | v[1] << 8);
        snr = (int16_t)(v[2] | v[3] << 8);
    }
    mdm_qmi_forget(&qrtr);
    c->nr_rsrp = mdm_rsrp_code(rsrp);
    c->nr_snr = mdm_snr_code(snr);
    /* 5G beside LTE is there only while packets flow: it stays shown for 30 s after its signal was last measured */
    if (c->nr_rsrp != MDM_RSRP_UNKNOWN)
        was->at = ms_now(p);
    if (radio == 8 && was->at && ms_now(p) - was->at < 30000) {
        c->data_class = MDM_CLASS_NSA;
        c->classes |= MDM_CLASS_NSA;
    }
    key = 1 | radio << 1 | offered << 8 | kept << 16 | (uint32_t)(c->nr_rsrp != MDM_RSRP_UNKNOWN) << 24 | result << 25;
    if (key != was->said)
        mdm_say(
            p,
            "nas 5g: serving radio %u (8 LTE, 12 5G); beside LTE offered %u, kept from it %u (255 not said); 5G signal: result %u "
            "error %u, %d dBm, SNR %d tenths",
            radio, offered, kept, result, error, rsrp, snr);
    was->said = key;
}

/* with two subscriptions the modem answers Get Serving System (0x24) and Get Signal
   Strength (0x20) for the first one, whichever client asks (measured: the second card was in service and had its IMS,
   and 0x24 went on saying "searching" as for the first). Get System Info (0x4d) and Get Signal Info (0x4f) are the asking
   client's own. A radio's status TLV (2: full service) and its system TLV: the domain (bit 1: packets), roaming, why refused,
   the network's code. The code goes to Windows only; the area and the cell are not looked at. */
struct system_now {
    uint32_t reg, ps, roaming, radio, cause;
    char id[7];
};

static uint32_t system_info(const struct mdm_platform *p, struct system_now *s, uint32_t *error)
{
    static const uint8_t kind[4][3] = {{0x4a, 0x4b, 12}, {0x14, 0x19, 8}, {0x13, 0x18, 5}, {0x12, 0x17, 4}};
    uint32_t n = 0, result = request_outcome(qmi_at(p, 3, 0x004d, NULL, 0, 3000, false), error);
    const uint8_t *v;
    memset(s, 0, sizeof(*s));
    s->radio = s->cause = 0xff;
    if (result == 0)
        s->reg = 2;
    for (uint32_t i = 0; result == 0 && i < 4 && s->reg != 1; i++) {
        uint32_t status = (v = mdm_qmi_tlv(&qrtr, kind[i][0], &n)) && n >= 1 ? v[0] : 0;
        if (status != 1 && status != 2)
            continue; /* (1: a cell, but not this card's service) */
        if (s->radio == 0xff)
            s->radio = kind[i][2];
        v = mdm_qmi_tlv(&qrtr, kind[i][1], &n);
        if (v && n >= 19 && v[16] == 1 && s->cause == 0xff)
            s->cause = v[18];
        if (status != 2)
            continue;
        s->reg = 1;
        s->radio = kind[i][2];
        s->ps = v && n >= 2 && v[0] == 1 && (v[1] & 2) != 0;
        s->roaming = v && n >= 6 && v[4] == 1 && v[5] == 1;
        if (v && n >= 26 && v[19] == 1) /* letters, the third of the last three 0xff for a code of two */
            for (uint32_t k = 0; k < 6; k++)
                if (v[20 + k] >= '0' && v[20 + k] <= '9')
                    s->id[k] = (char)v[20 + k];
    }
    mdm_qmi_forget(&qrtr);
    return result;
}

/* the network of a client's card, from its system information; the network's name: the card's own when it is the card's own
   network */
static void cell_system(struct mdm_cell *c, const struct system_now *s)
{
    c->reg = s->reg == 1 ? s->roaming ? MDM_REG_ROAMING : MDM_REG_HOME : MDM_REG_SEARCHING;
    c->packet = s->reg == 1 && s->ps ? MDM_PACKET_ATTACHED : MDM_PACKET_DETACHED;
    c->data_class = s->reg == 1 ? mdm_data_class(s->radio) : 0;
    memcpy(c->serving_id, s->id, sizeof(s->id));
    memset(c->serving_name, 0, sizeof(c->serving_name));
    if (s->id[0] && memcmp(s->id, c->home_id, sizeof(s->id)) == 0)
        memcpy(c->serving_name, c->home_name, sizeof(c->serving_name));
}

/* Get Signal Info of the client asking: the first of LTE's, 3G's and 2G's strength there is; 3: none is told */
static uint32_t cell_signal(const struct mdm_platform *p, int32_t *dbm, uint32_t *radio, uint32_t *error)
{
    static const uint8_t kind[3][2] = {{0x14, 8}, {0x13, 5}, {0x12, 4}};
    uint32_t n = 0, result = request_outcome(qmi_at(p, 3, 0x004f, NULL, 0, 3000, false), error);
    const uint8_t *v;
    *dbm = -128;
    for (uint32_t i = 0; result == 0 && i < 3; i++) {
        if ((v = mdm_qmi_tlv(&qrtr, kind[i][0], &n)) && n >= 1) {
            *dbm = (int8_t)v[0];
            *radio = kind[i][1];
            break;
        }
    }
    mdm_qmi_forget(&qrtr);
    return result == 0 && *dbm == -128 ? 3 : result;
}

/* what Windows is told while its switch is off */
static void windows_sees_off(struct mdm_cell *c)
{
    c->reg = MDM_REG_DEREGISTERED;
    c->packet = MDM_PACKET_DETACHED;
    c->data_class = c->classes = 0;
    c->nr_rsrp = MDM_RSRP_UNKNOWN;
    c->nr_snr = MDM_SNR_UNKNOWN;
    c->rssi = 99;
    memset(c->serving_id, 0, sizeof(c->serving_id));
    memset(c->serving_name, 0, sizeof(c->serving_name));
}

static void read_serving_network(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t n = 0, before = r->registration | r->ps_attach << 8 | r->radio_first << 16 | r->roaming << 24;
    char id[sizeof(cell.serving_id)] = "", name[sizeof(cell.serving_name)] = "";
    const uint8_t *v;
    int e;

    if (!cell.radio) {
        windows_sees_off(&cell);
        return;
    }
    if (card.known && !card.bound && card.gw_index != 0xffff) {
        /* (the answers would be the other card's) */
        cell.reg = MDM_REG_SEARCHING;
        cell.packet = MDM_PACKET_DETACHED;
        cell.data_class = cell.classes = 0;
        memset(cell.serving_id, 0, sizeof(cell.serving_id));
        memset(cell.serving_name, 0, sizeof(cell.serving_name));
        return;
    }
    r->nas_polls++;
    if (second_stands()) {
        struct system_now s;
        r->nas_result = system_info(p, &s, &r->nas_error);
        if (r->nas_result == 0) {
            r->registration = s.reg;
            r->cs_attach = r->ps_attach = s.ps ? 1 : 2;
            r->radio_count = s.radio != 0xff;
            r->radio_first = s.radio;
            r->roaming = s.roaming;
            r->registered_polls += s.reg == 1;
            r->searching_polls += s.reg == 2;
            cell_system(&cell, &s);
        }
        r->signal_result = cell_signal(p, &r->signal_dbm, &r->signal_radio, &r->signal_error);
        goto told;
    }
    e = qmi_at(p, 3, 0x0024, NULL, 0, 3000, false);
    r->nas_result = request_outcome(e, &r->nas_error);
    if (r->nas_result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &n)) && n >= 5) {
        uint32_t mcc = 0, mnc = 0;
        bool three = false, named = false, roaming_said = false;
        r->registration = v[0];
        r->cs_attach = v[1];
        r->ps_attach = v[2];
        r->radio_count = v[4];
        r->radio_first = v[4] && n >= 6 ? v[5] : 0xff;
        r->registered_polls += v[0] == 1;
        r->searching_polls += v[0] == 2;
        if ((v = mdm_qmi_tlv(&qrtr, 0x10, &n)) && n >= 1) {
            r->roaming = v[0] == 0; /* the indicator: 0 on, 1 off */
            roaming_said = true;
        }
        if ((v = mdm_qmi_tlv(&qrtr, 0x12, &n)) && n >= 5) {
            mcc = (uint32_t)(v[0] | v[1] << 8);
            mnc = (uint32_t)(v[2] | v[3] << 8);
            three = mnc > 99;
            named = true;
            mdm_name_text(v + 5, v[4] < n - 5 ? v[4] : n - 5, name, sizeof(name));
        }
        if ((v = mdm_qmi_tlv(&qrtr, 0x27, &n)) && n >= 5) {
            mcc = (uint32_t)(v[0] | v[1] << 8);
            mnc = (uint32_t)(v[2] | v[3] << 8);
            three = mnc > 99 || v[4];
            named = true;
        }
        if (r->registration == 1 && named)
            mdm_plmn_text(mcc, mnc, three, id, sizeof(id));
        if (r->registration != 1)
            memset(name, 0, sizeof(name));
        /* without the indicator: roaming is a network other than the card's own */
        if (!roaming_said)
            r->roaming = r->registration == 1 && cell.home_id[0] && id[0] && memcmp(id, cell.home_id, sizeof(id)) != 0;
        cell.reg = r->registration == 1   ? (r->roaming ? MDM_REG_ROAMING : MDM_REG_HOME)
                   : r->registration == 2 ? MDM_REG_SEARCHING
                   : r->registration == 3 ? MDM_REG_DENIED
                   : r->registration == 0 ? MDM_REG_DEREGISTERED
                                          : MDM_REG_UNKNOWN;
        cell.packet = r->registration == 1 && r->ps_attach == 1 ? MDM_PACKET_ATTACHED : MDM_PACKET_DETACHED;
        cell.data_class = r->registration == 1 ? mdm_data_class(r->radio_first) : 0;
        memcpy(cell.serving_id, id, sizeof(id));
        memcpy(cell.serving_name, name, sizeof(name));
    } else if (r->nas_result == 0) {
        r->nas_result = 3; /* answered without TLV 1 */
    }
    mdm_qmi_forget(&qrtr);
    e = qmi_at(p, 3, 0x0020, NULL, 0, 3000, false);
    r->signal_result = request_outcome(e, &r->signal_error);
    if (r->signal_result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &n)) && n >= 2) {
        r->signal_dbm = (int8_t)v[0];
        r->signal_radio = v[1];
    }
told:
    /* (also of a cell that gives this card no service: it is what the modem measures; the registration says the rest) */
    cell.rssi = r->signal_result == 0 ? mdm_rssi_code(r->signal_dbm) : 99;
    cell.classes = cell.data_class;
    cell.nr_rsrp = MDM_RSRP_UNKNOWN;
    cell.nr_snr = MDM_SNR_UNKNOWN;
    if (cell.data_class && (r->radio_first == 8 || r->radio_first == 12))
        nr_look(p, &cell, &nr[0], r->radio_first);
    if (cell.packet == MDM_PACKET_ATTACHED && cell.data_class != rates_class) {
        rates_class = cell.data_class;
        e = qmi_at(p, QMI_WDS, 0x0023, NULL, 0, 3000, false);
        r->rates_result = request_outcome(e, &r->rates_error);
        cell.up_bps = cell.down_bps = 0;
        if (r->rates_result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &n)) && n >= 16) {
            cell.up_bps = get_le32(v + 8); /* the channel's highest rates */
            cell.down_bps = get_le32(v + 12);
        }
        r->rate_up_kbps = (uint32_t)(cell.up_bps / 1000);
        r->rate_down_kbps = (uint32_t)(cell.down_bps / 1000);
        mdm_say(p, "wds channel rates: result %u error %u, up %u kbit/s, down %u kbit/s", r->rates_result,
                r->rates_error, r->rate_up_kbps, r->rate_down_kbps);
    }
    if (r->nas_polls == 1 || before != (r->registration | r->ps_attach << 8 | r->radio_first << 16 | r->roaming << 24))
        mdm_say(p,
                "nas: result %u error %u; registration %u (0 no, 1 yes, 2 searching, 3 denied), CS %u, PS %u, %u radio "
                "interfaces, first %u, roaming %u; a code of %u digits, a name of %u characters; signal result %u "
                "error %u, %d dBm on %u",
                r->nas_result, r->nas_error, r->registration, r->cs_attach, r->ps_attach, r->radio_count,
                r->radio_first, r->roaming, (uint32_t)strlen(cell.serving_id), (uint32_t)strlen(cell.serving_name),
                r->signal_result, r->signal_error, r->signal_dbm, r->signal_radio);
    if (cell.data_off)
        windows_sees_off(&cell);
}

/* WDS Get Default Settings (0x2c) of the 3GPP profiles: the access point's name and the kind of authentication, which
   Windows lists as the modem's stored context. The answer may also carry the profile's user name and password: they
   are not looked at, and the answer is wiped. */
static void read_default_profile(const struct mdm_platform *p, struct mdm_result *r)
{
    uint8_t t[4], kind = 0;
    uint32_t k = 0, n = 0;
    const uint8_t *v;
    int e;
    if (cell.profile || profile_tries >= 3)
        return;
    profile_tries++;
    add_tlv(t, &k, 0x01, &kind, 1);
    e = qmi_at(p, QMI_WDS, 0x002c, t, k, 3000, false);
    r->profile_result = request_outcome(e, &r->profile_error);
    if (r->profile_result == 0) {
        cell.profile = true;
        if ((v = mdm_qmi_tlv(&qrtr, 0x14, &n)))
            r->profile_apn_chars = mdm_name_text(v, n, cell.apn, sizeof(cell.apn));
        if ((v = mdm_qmi_tlv(&qrtr, 0x1d, &n)) && n >= 1)
            cell.profile_auth = v[0] & 2 ? 2 : v[0] & 1 ? 1 : 0;
    }
    mdm_qmi_forget(&qrtr);
    mdm_say(p, "wds default profile (try %u): result %u error %u, an access point name of %u characters", profile_tries,
            r->profile_result, r->profile_error, r->profile_apn_chars);
}

/* The session ended, by Windows or by the network: the adapter's link first, then the handle given back. */
static void session_down(const struct mdm_platform *p, struct mdm_result *r, bool stopping)
{
    if (host && net.link) {
        net.link = 0;
        host->net_link(host->ctx, false);
    }
    data.up = false;
    data.deliver = NULL;
    if (data_handle && link_up(run.ops, run.ctx)) {
        uint8_t t[8];
        uint32_t k = 0;
        int e;
        uint32_t was = qrtr.client;
        add_tlv32(t, &k, 0x01, data_handle);
        qrtr.client = data_port;
        e = qmi_at(p, QMI_WDS, 0x0021, t, k, 5000, stopping);
        qrtr.client = was;
        r->stop_result = request_outcome(e, &r->stop_error);
        mdm_say(p, "data: WDS stop network: result %u error %u", r->stop_result, r->stop_error);
    }
    data_handle = 0;
    data.address = data.gateway = data.mask = data.dns[0] = data.dns[1] = data.mtu = 0;
    cell.address = cell.gateway = cell.mask = cell.dns[0] = cell.dns[1] = cell.mtu = 0;
    cell.activation = MDM_ACT_DEACTIVATED;
}

/* WDS Get Packet Service Status (0x22) while the session is up: 1 says the network ended it. */
static void session_check(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t n = 0;
    const uint8_t *v;
    int e;
    if (cell.activation != MDM_ACT_ACTIVATED)
        return;
    qrtr.client = data_port;
    e = qmi_at(p, QMI_WDS, 0x0022, NULL, 0, 3000, false);
    qrtr.client = MDM_QRTR_CLIENT;
    r->session_result = request_outcome(e, &r->session_error);
    if (r->session_result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &n)) && n >= 1 && v[0] == 1) {
        r->session_lost++;
        mdm_say(p, "data: the network ended the session");
        session_down(p, r, false);
    }
}

/* ---- the second card in standby beside the first ----
   A QMI client is about one subscription. Ours of old is about the first; MDM_QRTR_SECOND is told once that it is about the
   second, for the network (NAS), data (WDS), calls (Voice), messages (WMS) and the state of its IMS (IMSA). Each lasts as
   long as the client: nothing is stored in the modem. */
static bool client_bind(const struct mdm_platform *p, uint32_t client, uint32_t service, uint16_t message, uint8_t type,
                        uint8_t value, bool wide, const char *what)
{
    uint8_t t[7] = {type, wide ? 4 : 1, 0, value, 0, 0, 0};
    uint32_t node, port, error = 0, result;
    if (!mdm_qrtr_find(&qrtr, service, &node, &port))
        return false;
    qrtr.client = client;
    result = request_outcome(qmi_at(p, service, message, t, wide ? 7 : 4, 3000, false), &error);
    qrtr.client = MDM_QRTR_CLIENT;
    mdm_say(p, "%s card: our client for %s is about its subscription: result %u error %u",
            client == MDM_QRTR_SECOND ? "second" : "first", what, result, error);
    return result == 0;
}

static bool second_bind(const struct mdm_platform *p, uint32_t service, uint16_t message, uint8_t type, uint8_t value,
                        bool wide, const char *what)
{
    return client_bind(p, MDM_QRTR_SECOND, service, message, type, value, wide, what);
}

static void second_step(const struct mdm_platform *p)
{
    static const uint8_t standby[8] = {0x14, 1, 0, 1, 0x15, 1, 0, 1};
    uint32_t error = 0, result, n = 0, room[4] = {0xff, 0xff, 0xff, 0xff}, modes[3] = {0xffff, 0xffff, 0xffff};
    const uint8_t *v;
    if (!cell.radio)
        return;
    if (!two.looked && card.card_state[0] == 1 && card.card_state[1] == 1) {
        /* once, read only: how many subscriptions the modem has room for, and each one's radio preference */
        two.looked = true;
        result = request_outcome(qmi_at(p, 2, 0x0020, NULL, 0, 3000, false), &error);
        if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x13, &n)) && n >= 2) {
            room[0] = v[0];
            room[1] = v[1];
        }
        if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x14, &n)) && n >= 2) {
            room[2] = v[0];
            room[3] = v[1];
        }
        mdm_qmi_forget(&qrtr);
        mdm_say(
            p,
            "two cards: the modem's room: result %u error %u; subscriptions %u (%u ways); at most %u, %u at once (255 not said)",
            result, error, room[0], room[1], room[2], room[3]);
        result = request_outcome(qmi_at(p, 3, 0x0049, NULL, 0, 3000, false), &error);
        for (uint32_t i = 0; result == 0 && i < 3; i++)
            if ((v = mdm_qmi_tlv(&qrtr, (uint8_t)(0x10 + i), &n)) && n >= 2)
                modes[i] = (uint32_t)(v[0] | v[1] << 8);
        mdm_qmi_forget(&qrtr);
        mdm_say(
            p,
            "two cards: radio preference of each subscription: result %u error %u; %#x, %#x, %#x (a bit a kind: 4 GSM, 8 UMTS, 10 LTE, "
            "40 5G; ffff not said)",
            result, error, modes[0], modes[1], modes[2]);
        result = request_outcome(qmi_at(p, 3, 0x0003, standby, sizeof(standby), 3000, false), &error);
        mdm_say(p, "two cards: the modem asked to tell of its standby settings: result %u error %u", result, error);
    }
    if (!second_stands() || two.tries >= 5 || ms_now(p) < two.bind_at ||
        (two.nas && two.wds && two.voice && two.wms && two.ims && two.events && two.sms && two.first_voice &&
         two.first_wms))
        return;
    two.tries++;
    two.bind_at = ms_now(p) + 10000;
    two.nas = two.nas || second_bind(p, 3, 0x0045, 0x01, 1, false, "the network");
    two.wds = two.wds || second_bind(p, QMI_WDS, 0x00af, 0x01, 2, true, "data");
    two.voice = two.voice || second_bind(p, 9, 0x0044, 0x01, 1, false, "calls");
    two.wms = two.wms || second_bind(p, 5, 0x004c, 0x01, 1, false, "messages");
    two.ims = two.ims || second_bind(p, 0x21, 0x0033, 0x10, 1, true, "the state of its IMS");
    /* a client that was not told is about both. Not while a call is
       on. What it asked to be told of is asked again. */
    if (two.voice && !two.first_voice && !calls_n) {
        two.first_voice = client_bind(p, MDM_QRTR_CLIENT, 9, 0x0044, 0x01, 0, false, "calls");
        voice_events = voice_events && !two.first_voice;
    }
    if (two.wms && !two.first_wms) {
        two.first_wms = client_bind(p, MDM_QRTR_CLIENT, 5, 0x004c, 0x01, 0, false, "messages");
        sms_told = sms_told && !two.first_wms;
    }
    qrtr.client = MDM_QRTR_SECOND;
    if (two.voice && !two.events) {
        static const uint8_t calls_on[4] = {0x13, 1, 0, 1}, codes_on[4] = {0x16, 1, 0, 1};
        result = request_outcome(qmi_at(p, 9, 0x0003, calls_on, 4, 3000, false), &error);
        two.events = result == 0;
        mdm_say(p, "second card: the modem asked to tell of its calls: result %u error %u", result, error);
        result = request_outcome(qmi_at(p, 9, 0x0003, codes_on, 4, 3000, false), &error);
        mdm_say(p, "second card: the modem asked to tell of its codes' answers: result %u error %u", result, error);
    }
    if (two.wms && !two.sms) {
        static const uint8_t arrivals[4] = {0x10, 1, 0, 1};
        result = request_outcome(qmi_at(p, 5, 0x0001, arrivals, 4, 3000, false), &error);
        two.sms = result == 0;
        mdm_say(p, "second card: the modem asked to tell of its messages: result %u error %u", result, error);
    }
    qrtr.client = MDM_QRTR_CLIENT;
}

/* the modem carries data on one subscription at a time, the first one after a start, and refuses
   a session on the other ("no service", 3/2001). The data service's Get Current DDS (0x4f) and Switch DDS (0x4e, TLV
   0x01: 1 the first, 2 the second), as Android's radio layer asks them. The second card's IMS network is made anew by it
   (5 s): not during a call. */
static uint32_t data_sub; /* the one that carries data now, 0 not read */
static uint64_t data_sub_at;

static void data_card(const struct mdm_platform *p)
{
    uint32_t want = card_port() == MDM_QRTR_SECOND ? 2 : 1, before = 0, error = 0, result, node, port;
    uint8_t t[7] = {0x01, 4, 0, (uint8_t)want, 0, 0, 0};
    bool asked = false;
    if (radio_went) {
        radio_went = false;
        data_sub = 0;
    }
    if (!cell.radio || data_sub == want || calls_n || ms_now(p) < data_sub_at ||
        !mdm_qrtr_find(&qrtr, 0x2a, &node, &port))
        return;
    if (want == 2 ? !second_stands() || !two.wds : data_sub != 2 && !second_stands())
        return;
    qrtr.client = MDM_QRTR_CLIENT;
    for (uint64_t until = ms_now(p) + 3000;;) {
        result = request_outcome(qmi_at(p, 0x2a, 0x004f, NULL, 0, 3000, false), &error);
        data_sub = result == 0 ? reply_tlv32(0x10) : 0;
        if (!asked)
            before = data_sub;
        if (result != 0 || data_sub == want || p->stopping(p->ctx) || (asked && ms_now(p) >= until))
            break;
        if (!asked) {
            result = request_outcome(qmi_at(p, 0x2a, 0x004e, t, sizeof(t), 10000, false), &error);
            if (result != 0)
                break;
            asked = true;
            until = ms_now(p) + 3000;
        }
        wait_ms(p, 200);
    }
    data_sub_at = data_sub == want ? 0 : ms_now(p) + 10000; /* (refused: tried again) */
    mdm_say(p, "two cards: data is carried by subscription %u (it was %u; %u wanted, %s): result %u error %u", data_sub,
            before, want, asked ? "asked for" : "not asked for", result, error);
}

static uint32_t ims_registration; /* (below: IMSA's of the first card) */
static uint8_t
    wifi_setting[2]; /* each subscription's voice over Wi-Fi in the operator's settings: 0 not read, 1 off, 2 on */
static uint32_t wifi_second; /* the second one's: 0 not looked at yet, 1 without its IMS, 2 with */

/* How the two subscriptions stand: Windows' card from what was just read, the other from its own client (registration and
   radio only; the network's and the cell's identifiers in the answers are not looked at). Said when it changes. */
/* IMSA Get IMS Services Status (0x21) in the last answer: calls full (TLV 0x11 is 2) and by Wi-Fi (0x14: 0 or 2, 1 is
   cellular) */
static bool voice_by_wifi(void)
{
    uint32_t n = 0, full = 0, by = 1;
    const uint8_t *v;
    if ((v = mdm_qmi_tlv(&qrtr, 0x11, &n)) && n >= 4)
        full = get_le32(v);
    if ((v = mdm_qmi_tlv(&qrtr, 0x14, &n)) && n >= 4)
        by = get_le32(v);
    return full == 2 && (by == 0 || by == 2);
}

/* ---- the other card, for Windows' second interface ----
   Its state, network, signal and names, from its own client; its calls and messages stay with the phone device and the first
   interface. Data goes over one card at a time, the first interface's: this one says "detached" and takes no session. The
   interface is shown once both cards were seen, and its device number is the modem's own second one. */
static struct {
    uint32_t slot, iccid_tries, imsi_tries, home_tries, device_tries; /* the slot of the card that was read */
    bool shown, off;                                                  /* off: Windows' switch of this interface */
    uint64_t fresh;
} more;

/* The second subscription's device number. DMS Bind Subscription (0x54, TLV 0x01), for our second client only, then Get IDs
   (0x25): the value that means the second one is the first that gives another number than the first interface's. */
static void other_device(const struct mdm_platform *p)
{
    uint32_t n = 0, error = 0, result = 0, digits = 0, value;
    const uint8_t *v;
    more.device_tries++;
    qrtr.client = MDM_QRTR_SECOND;
    for (value = 1; value <= 2; value++) {
        uint8_t t[7] = {0x01, 4, 0, (uint8_t)value, 0, 0, 0};
        result = request_outcome(qmi_at(p, 2, 0x0054, t, sizeof(t), 3000, false), &error);
        if (result == 0)
            result = request_outcome(qmi_at(p, 2, 0x0025, NULL, 0, 3000, false), &error);
        if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x11, &n))) {
            while (n && (v[n - 1] == 0 || v[n - 1] == ' '))
                n--;
            digits = mdm_digits_text(v, n, other.device_id, sizeof(other.device_id));
        }
        mdm_qmi_forget(&qrtr);
        if (digits && memcmp(other.device_id, cell.device_id, sizeof(cell.device_id)) != 0)
            break;
        memset(other.device_id, 0, sizeof(other.device_id));
    }
    qrtr.client = MDM_QRTR_CLIENT;
    mdm_say(p, "other card: its own device number (try %u): result %u error %u, %u digits, %s by value %u",
            more.device_tries, result, error, digits, other.device_id[0] ? "found" : "none that differs from the first",
            value);
}

/* `s`: the other card's network now, NULL when it was not read */
static void other_look(const struct mdm_platform *p, const struct system_now *s)
{
    uint32_t slot = card.known && (card.slot == 1 || card.slot == 2) ? 3 - card.slot : more.slot, port, session, n = 0,
             result = 0, error = 0;
    const struct mdm_sim_app *a;
    const uint8_t *v;
    bool there;
    if (!p->other_take || !slot)
        return;
    there = card.slots >= slot && card.card_state[slot - 1] == 1;
    if (more.slot != slot || (!there && other.iccid[0])) {
        /* another card: what was read is not its */
        memset(other.iccid, 0, sizeof(other.iccid));
        memset(other.subscriber_id, 0, sizeof(other.subscriber_id));
        memset(other.home_id, 0, sizeof(other.home_id));
        memset(other.home_name, 0, sizeof(other.home_name));
        more.iccid_tries = more.imsi_tries = more.home_tries = 0;
        more.slot = slot;
        nr[1].at = 0;
    }
    a = &card.of[slot - 1];
    if (!more.shown && (!there || !a->type))
        return;
    other.modem = cell.modem;
    memcpy(other.firmware, cell.firmware, sizeof(other.firmware));
    memcpy(other.hardware, cell.hardware, sizeof(other.hardware));
    other.radio = cell.radio;
    other.data_off = more.off || cell.data_off;
    other.slot = 1;
    other.slot_state[0] = cell.slot_state[slot - 1];
    other.slot_state[1] = 3;
    port = slot_port(slot);
    session = port == MDM_QRTR_SECOND ? 2 : 0;
    if (there && !other.iccid[0] && more.iccid_tries < 5) {
        more.iccid_tries++;
        if ((v = card_file(p, slot == 2 ? 7 : 6, 0x2fe2, 0, &result, &error, &n)))
            mdm_bcd_text(v, n, other.iccid, sizeof(other.iccid));
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "other card: its number read (try %u): result %u error %u, %u digits", more.iccid_tries, result,
                error, (uint32_t)strlen(other.iccid));
    }
    if (there && port && a->state == 7 && !other.subscriber_id[0] && more.imsi_tries < 5) {
        more.imsi_tries++;
        if ((v = card_file(p, (uint8_t)session, 0x6f07, a->type == 2 ? 0x7fff : 0x7f20, &result, &error, &n)))
            mdm_imsi_text(v, n, other.subscriber_id, sizeof(other.subscriber_id));
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "other card: the subscriber's number read (try %u): result %u error %u, %u digits", more.imsi_tries,
                result, error, (uint32_t)strlen(other.subscriber_id));
    }
    if (there && port && a->state == 7 && !other.home_id[0] && more.home_tries < 5) {
        qrtr.client = port;
        more.home_tries++;
        home_read(p, &other, session, a->type, more.home_tries, &error);
        qrtr.client = MDM_QRTR_CLIENT;
    }
    if (!there) {
        other.pin = 0;
        other.ready =
            card.card_state[slot - 1] == 2 && card.card_error[slot - 1] != 3 ? MDM_READY_BAD_SIM : MDM_READY_NO_SIM;
    } else {
        other.ready = ready_of(a->state, port && other.subscriber_id[0] && other.iccid[0], &other.pin);
    }
    other.rssi = 99;
    other.nr_rsrp = MDM_RSRP_UNKNOWN;
    other.nr_snr = MDM_SNR_UNKNOWN;
    other.wifi_calls = there && port && two.wifi[port == MDM_QRTR_SECOND];
    if (!there || !port || !other.radio || other.data_off || !s) {
        windows_sees_off(&other);
    } else {
        int32_t dbm = -128;
        uint32_t radio = 0;
        cell_system(&other, s);
        other.packet = MDM_PACKET_DETACHED;
        qrtr.client = port;
        if (cell_signal(p, &dbm, &radio, &error) == 0)
            other.rssi = mdm_rssi_code(dbm);
        other.classes = other.data_class;
        if (other.data_class && (s->radio == 8 || s->radio == 12))
            nr_look(p, &other, &nr[1], s->radio);
        qrtr.client = MDM_QRTR_CLIENT;
    }
    if (!more.shown && two.wds) { /* (its client is bound by then) */
        if (!other.device_id[0] && more.device_tries < 3)
            other_device(p);
        if (!other.device_id[0] && more.device_tries < 3)
            return;
        if (!other.device_id[0]) /* (the modem has one number for both) */
            memcpy(other.device_id, cell.device_id, sizeof(other.device_id));
        more.shown = true;
        mdm_say(
            p,
            "other card: ready for Windows' second cellular interface, for the card in slot %u: state %u, registration %u, signal %u",
            slot, other.ready, other.reg, other.rssi);
    }
}

static void second_look(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t mine = card_port() == MDM_QRTR_SECOND, other_of = !mine, n = 0, error = 0, key;
    struct system_now s;
    const uint8_t *v;
    bool read = false;
    two.reg[mine] = cell.radio && card.bound ? r->registration : 0;
    two.radio[mine] = cell.radio && card.bound ? r->radio_first : 0xff;
    two.reg[other_of] = 0;
    two.radio[other_of] = 0xff;
    if (!cell.radio || !second_stands() || card.gw_index == 0xffff || !two.nas) {
        two.key = two.service[1] = 0;
        two.wifi[1] = false;
        cell.wifi_calls = two.wifi[mine];
        other_look(p, NULL);
        return;
    }
    qrtr.client = other_of ? MDM_QRTR_SECOND : MDM_QRTR_CLIENT;
    if (system_info(p, &s, &error) == 0) {
        read = true;
        two.reg[other_of] = s.reg;
        two.radio[other_of] = s.radio;
    }
    if (two.ims && ms_now(p) >= two.ims_at) {
        two.ims_at = ms_now(p) + 10000;
        qrtr.client = MDM_QRTR_SECOND;
        if (request_outcome(qmi_at(p, 0x21, 0x0020, NULL, 0, 3000, false), &n) == 0 &&
            (v = mdm_qmi_tlv(&qrtr, 0x12, &n)) && n >= 1)
            two.service[1] = v[0];
        mdm_qmi_forget(&qrtr);
        two.wifi[1] = two.service[1] == 2 && request_outcome(qmi_at(p, 0x21, 0x0021, NULL, 0, 3000, false), &n) == 0 &&
                      voice_by_wifi();
        mdm_qmi_forget(&qrtr);
        /* the operator's settings of its card, read only, as wifi_look() does for the first */
        if ((two.service[1] == 2 ? wifi_second < 2
                                 : !wifi_second && two.reg[1] == 1 && ms_now(p) >= radio_at + 60000) &&
            mdm_qrtr_find(&qrtr, 0x12, &n, &error)) {
            static const uint8_t its[7] = {0x01, 4, 0, 1, 0, 0, 0};
            uint32_t bind, result;
            wifi_second = two.service[1] == 2 ? 2 : 1;
            bind = request_outcome(qmi_at(p, 0x12, 0x0098, its, sizeof(its), 3000, false), &error);
            result = request_outcome(qmi_at(p, 0x12, 0x0090, NULL, 0, 3000, false), &error);
            if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x15, &n)) && n >= 1)
                wifi_setting[1] = v[0] ? 2 : 1;
            mdm_qmi_forget(&qrtr);
            mdm_say(
                p,
                "wifi calling: the second card's IMS settings: bound %u, result %u error %u; voice over Wi-Fi %u (2 on, 1 off, 0 not said)",
                bind, result, error, wifi_setting[1]);
        }
    }
    qrtr.client = MDM_QRTR_CLIENT;
    cell.wifi_calls = two.wifi[mine];
    other_look(p, read ? &s : NULL);
    /* no slot chosen yet and Windows' card has no network while the other one has: that one, from the third look on */
    slot_better =
        !slot_want && !slot_auto && two.reg[mine] != 1 && two.reg[other_of] == 1 && cell.activation != MDM_ACT_ACTIVATED
            ? slot_better + 1
            : 0;
    if (slot_better >= 3) {
        slot_auto = mdm_sim_slot(other_of ? card.second_index : card.gw_index);
        slot_better = 0;
        mdm_say(
            p,
            "two cards: Windows is told of the one in slot %u: it has a network, the other has none, and none was chosen",
            slot_auto);
        poll_at = 0;
    }
    key = 1 | two.reg[0] << 1 | two.reg[1] << 3 | (two.radio[0] & 31) << 5 | (two.radio[1] & 31) << 10 |
          (ims_registration & 3) << 15 | (two.service[1] & 3) << 17 | (s.cause & 255) << 19 | mine << 27;
    if (key != two.key)
        mdm_say(
            p,
            "two cards: slot %u: network %u on %u, IMS %u; slot %u: network %u on %u, IMS %u (1 has it, 2 looks; 8 LTE, 12 5G; IMS 2 registered); "
            "Windows' slot %u; other refused %u",
            mdm_sim_slot(card.gw_index), two.reg[0], two.radio[0], ims_registration, mdm_sim_slot(card.second_index),
            two.reg[1], two.radio[1], two.service[1], card.slot, s.cause);
    two.key = key;
}

/* Card, radio and network once: what the service loop does every 2 to 5 s. */
static void poll_modem(const struct mdm_platform *p, struct mdm_result *r)
{
    uint32_t mode;
    read_card_status(p, r);
    mode = operating_mode(p);
    if (mode != 0xff)
        radio_is(p, mode == 0);
    if (cell.radio)
        provision_card(p, r); /* (after the radio came on) */
    card_ids(p, r);
    ready_state(r);
    second_step(p);
    data_card(p);
    qrtr.client = card_port();
    read_home_network(p, r);
    read_serving_network(p, r);
    qrtr.client = MDM_QRTR_CLIENT;
    session_check(p, r);
    second_look(p, r);
    /* whether a message can go: the card it goes by has a network, or its IMS stands */
    cell.sms_road = cell.radio && (line_port() == MDM_QRTR_SECOND
                                       ? two.reg[1] == 1 || two.service[1] == 2
                                       : (second_stands() ? two.reg[0] : r->registration) == 1 || cell.sms_ims);
}

/* ---- calls: looked at while a program or the Voice setting asks for it ----
   Voice Get All Call Info (0x2f), TLV 0x10: a count, then 7 bytes a call: id, state, kind, direction, network, and two
   more. TLV 0x11 (as in libqmi: a count, then id, whether it may be shown, a length and the digits) is the other party's
   number: it goes to the dialer (calls_who, party_tell) and nowhere else. The answer is forgotten at once.
   Said: states and kinds. No call is started from here, and none is to an emergency number. */
static bool list_has(const uint8_t *v, uint32_t n, uint8_t id)
{
    for (uint32_t i = 0; v && n && i < v[0] && 1 + (i + 1) * 7 <= n; i++)
        if (v[1 + i * 7] == id)
            return true;
    return false;
}

static struct {
    uint8_t id, state, kind, direction, network;
    uint32_t port;
    uint8_t how, n;
    char who[MDM_PARTY_DIGITS + 3];
} calls[4]; /* (port: our client of its card) */

static uint32_t calls_said[2], ims_said;
static uint32_t ims_registration;  /* IMSA's: 0 not registered, 1 registering, 2 registered, 3 limited */
static bool ims_bound, ims_silent; /* told the subscription; a look that got no answer (the next is a minute later) */
static uint64_t voice_at, voice_slow_at, ims_at, setup_at, sat_at, sat_told_at;
static bool speaker; /* the call's sound on the loudspeakers, not the earpiece */
static uint32_t dropped_said;

/* one TLV of a message's body, or NULL */
static const uint8_t *tlv_in(const uint8_t *b, uint32_t n, uint8_t type, uint32_t *length)
{
    for (uint32_t at = 0; at + 3 <= n;) {
        uint32_t l = (uint32_t)(b[at + 1] | b[at + 2] << 8);
        if (at + 3 + l > n)
            return NULL;
        if (b[at] == type) {
            *length = l;
            return b + at + 3;
        }
        at += 3 + l;
    }
    return NULL;
}

/* whether the call `id` is there as one of this client's card */
static bool call_of(uint32_t port, uint8_t id)
{
    for (uint32_t i = 0; i < calls_n; i++)
        if (calls[i].port == port && calls[i].id == id)
            return true;
    return false;
}

/* the calls out of a list (a count, then 7 bytes a call); true when they are not what was said last */
static bool calls_read(const struct mdm_platform *p, uint32_t port, const uint8_t *v, uint32_t n, uint32_t result,
                       uint32_t error)
{
    uint32_t key, first = 0, second = port == MDM_QRTR_SECOND;
    for (uint32_t i = 0; i < calls_n; i++) /* (the other card's calls stay) */
        if (calls[i].port != port && !(second && !two.first_voice && list_has(v, n, calls[i].id)))
            calls[first++] = calls[i];
    calls_n = first;
    if (v && n >= 1)
        for (uint32_t i = 0; i < v[0] && 1 + (i + 1) * 7 <= n && calls_n < 4; i++, calls_n++) {
            const uint8_t *c = v + 1 + i * 7;
            if (!second && two.voice && !two.first_voice && call_of(MDM_QRTR_SECOND, c[0])) {
                calls_n--; /* (the second card's: a first client that is about both lists it too) */
                continue;
            }
            memset(&calls[calls_n], 0, sizeof(calls[0]));
            calls[calls_n].how = 2;
            calls[calls_n].id = c[0];
            calls[calls_n].state = c[1];
            calls[calls_n].kind = c[2];
            calls[calls_n].direction = c[3];
            calls[calls_n].network = c[4];
            calls[calls_n].port = port;
        }
    key = 1 + result * 7 + error * 31 + (calls_n - first) * 131;
    for (uint32_t i = first; i < calls_n; i++)
        key = key * 33 + (uint32_t)(calls[i].id | calls[i].state << 8 | calls[i].kind << 16 | calls[i].network << 24) +
              calls[i].direction;
    if (key == calls_said[second])
        return false;
    calls_said[second] = key;
    mdm_say(p, "voice%s: result %u error %u, %u calls", second ? " (second card)" : "", result, error, calls_n - first);
    for (uint32_t i = first; i < calls_n; i++)
        mdm_say(p,
                "voice: call %u state %u (1 dialling, 2 incoming, 3 talking, 5 alerting, 8 ending, 9 ended), kind %u "
                "(0 voice, 2 voice over IP), direction %u (1 out, 2 in), network %u (2 GSM, 3 UMTS, 4 LTE)",
                calls[i].id, calls[i].state, calls[i].kind, calls[i].direction, calls[i].network);
    return true;
}

/* the other party's number of each call of one card, out of the same answer; never said */
static void calls_who(uint32_t port, const uint8_t *v, uint32_t n)
{
    uint32_t at = 1;
    for (uint32_t i = 0; v && n && i < v[0] && at + 3 <= n; i++) {
        const uint8_t *c = v + at;
        at += 3u + c[2];
        if (at > n)
            return;
        for (uint32_t k = 0; k < calls_n; k++) {
            if (calls[k].port != port || calls[k].id != c[0])
                continue;
            calls[k].how = c[1] > 2 ? 2 : c[1];
            for (uint32_t d = 0; calls[k].how == 0 && d < c[2] && calls[k].n < MDM_PARTY_DIGITS; d++)
                if (c[3 + d] == '+' || mdm_key_allowed((char)c[3 + d]))
                    calls[k].who[calls[k].n++] = (char)c[3 + d];
            if (!calls[k].n && !calls[k].how)
                calls[k].how = 2;
        }
    }
}

static bool voice_list_of(const struct mdm_platform *p, uint32_t from)
{
    uint32_t n = 0, error = 0, result;
    const uint8_t *v;
    bool news;
    qrtr.client = from;
    result = request_outcome(qmi_at(p, 9, 0x002f, NULL, 0, 3000, false), &error);
    qrtr.client = MDM_QRTR_CLIENT;
    v = result == 0 ? mdm_qmi_tlv(&qrtr, 0x10, &n) : NULL;
    news = calls_read(p, from, v, n, result, error);
    if (result == 0 && calls_n && p->party_tell && (v = mdm_qmi_tlv(&qrtr, 0x11, &n)))
        calls_who(from, v, n);
    mdm_qmi_forget(&qrtr);
    return news;
}

static bool voice_list(const struct mdm_platform *p)
{
    bool news = voice_list_of(p, MDM_QRTR_CLIENT);
    if (!second_stands()) /* (its card went, and its calls with it) */
        return calls_read(p, MDM_QRTR_SECOND, NULL, 0, 0, 0) || news;
    return (two.voice && voice_list_of(p, MDM_QRTR_SECOND)) || news;
}

/* a request about calls by the client of their card */
static int voice_at_port(const struct mdm_platform *p, uint32_t port, uint16_t message, const uint8_t *t, uint32_t n,
                         uint32_t ms)
{
    int e;
    qrtr.client = port;
    e = qmi_at(p, 9, message, t, n, ms, false);
    qrtr.client = MDM_QRTR_CLIENT;
    return e;
}

/* two calls (Voice Manage Calls, 0x31; its values as in libqmi's QmiVoiceSupplementaryServiceType): 1 the held or
   waiting call ended, 2 the talking call ended and the other taken, 3 the talking call held and the other taken. Asked only
   while the calls there fit it, so that no call is ended by a press that came late. */
static bool voice_manage_fits(uint32_t how)
{
    uint32_t talking = 0, other = 0, ringing = 0;
    for (uint32_t i = 0; i < calls_n; i++) {
        talking += calls[i].state == 3;
        other += calls[i].state == 6 || calls[i].state == 7;
        ringing += calls[i].state == 1 || calls[i].state == 2 || calls[i].state == 5;
    }
    return how == 1 ? other != 0 : how == 2 ? talking && other : how == 3 && !ringing && (talking || other);
}

static void voice_manage(const struct mdm_platform *p, uint32_t how)
{
    uint8_t t[4] = {0x01, 0x01, 0x00, (uint8_t)how};
    uint32_t error = 0, result;
    if (!voice_manage_fits(how)) {
        mdm_say(p, "voice: calls not changed (%u): the calls there do not fit it", how);
        return;
    }
    result = request_outcome(voice_at_port(p, calls[0].port, 0x0031, t, sizeof(t), 5000), &error);
    mdm_qmi_forget(&qrtr);
    mdm_say(
        p,
        "voice: calls changed (%u: 1 the other ended, 2 this one ended and the other taken, 3 this one held and the other "
        "taken): result %u error %u",
        how, result, error);
}

/* 2: the ringing call answered (0x22; a waiting one: the talking one is held for it); 3: every call ended (0x21). TLV 1 is
   the call's id. */
static void voice_act(const struct mdm_platform *p, uint32_t what)
{
    for (uint32_t i = 0; what == 2 && i < calls_n; i++)
        if (calls[i].state == 7) {
            voice_manage(p, 3);
            return;
        }
    for (uint32_t i = 0; i < calls_n; i++) {
        uint8_t t[4] = {0x01, 0x01, 0x00, calls[i].id};
        uint32_t error = 0, result;
        if (what == 2 ? calls[i].state != 2 : calls[i].state == 9)
            continue;
        result =
            request_outcome(voice_at_port(p, calls[i].port, what == 2 ? 0x0022 : 0x0021, t, sizeof(t), 5000), &error);
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "voice: call %u %s: result %u error %u", calls[i].id, what == 2 ? "answered" : "ended", result,
                error);
    }
}

/* keys pressed in a call go to the other side.
   One key: Voice Start Continuous DTMF (0x29: the talking call, the key), 150 ms, Stop (0x2a), 100 ms to the next.
   The keys can be a secret (a bank's code): they are never said, and wiped as they go. */
static char keys[24];
static uint32_t keys_n, keys_sent, keys_failed;
static uint64_t keys_at;
static bool key_on;
static uint8_t key_call;
static uint32_t key_port;

static void keys_forget(void)
{
    memset(keys, 0, sizeof(keys));
    keys_n = 0;
}

static bool keys_step(const struct mdm_platform *p)
{
    uint32_t error = 0, result;
    uint8_t talking = 0;
    if (!key_on && !keys_n)
        return false;
    if (ms_now(p) < keys_at)
        return false;
    if (key_on) {
        uint8_t t[4] = {0x01, 0x01, 0x00, key_call};
        result = request_outcome(voice_at_port(p, key_port, 0x002a, t, sizeof(t), 3000), &error);
        mdm_qmi_forget(&qrtr);
        key_on = false;
        keys_at = ms_now(p) + 100;
        if (result)
            mdm_say(p, "voice: a key's end: result %u error %u", result, error);
        return true;
    }
    for (uint32_t i = 0; i < calls_n; i++)
        if (calls[i].state == 3) {
            talking = calls[i].id;
            key_port = calls[i].port;
        }
    if (!talking) {
        /* (the call went: what was not sent yet is not sent to another one) */
        keys_failed += keys_n;
        mdm_say(p, "voice: %u keys not sent: no call is talking", keys_n);
        keys_forget();
        return false;
    }
    {
        uint8_t t[5] = {0x01, 0x02, 0x00, talking, (uint8_t)keys[0]};
        result = request_outcome(voice_at_port(p, key_port, 0x0029, t, sizeof(t), 3000), &error);
        mdm_qmi_forget(&qrtr);
        memset(t, 0, sizeof(t));
    }
    for (uint32_t i = 0; i + 1 < sizeof(keys); i++)
        keys[i] = keys[i + 1];
    keys[sizeof(keys) - 1] = 0;
    keys_n--;
    if (result == 0) {
        key_on = true;
        key_call = talking;
        keys_sent++;
        keys_at = ms_now(p) + 150;
    } else {
        keys_failed++;
        keys_at = ms_now(p) + 100;
    }
    mdm_say(p, "voice: a key to the other side: result %u error %u (%u taken, %u not, %u waiting)", result, error,
            keys_sent, keys_failed, keys_n);
    return true;
}

/* read once per run of the modem when its IMS is registered: whether the
   modem's IMS settings have voice over Wi-Fi on, and the data systems it sees. Read only; flags and numbers, no names. */
static uint32_t wifi_looked; /* 0 not yet; 1 without IMS registered (a card the network refuses); 2 with */

static void wifi_look(const struct mdm_platform *p)
{
    uint32_t error = 0, result, node, port, n = 0, systems = ~0u, first[2] = {~0u, ~0u};
    int flag[4] = {-1, -1, -1, -1};
    static const uint8_t which[4] = {0x11, 0x12, 0x15, 0x19};
    const uint8_t *v;
    bool settings = mdm_qrtr_find(&qrtr, 0x12, &node, &port), dsd = mdm_qrtr_find(&qrtr, 0x2a, &node, &port);
    wifi_looked = ims_registration == 2 ? 2 : 1;
    if (settings) {
        /* the subscription the settings are read for: the primary one */
        uint8_t t[7];
        uint32_t k = 0;
        add_tlv32(t, &k, 0x01, 0);
        result = request_outcome(qmi_at(p, 0x12, 0x0098, t, k, 3000, false), &error);
        mdm_say(p, "wifi calling: the IMS settings bound to the primary subscription: result %u error %u", result,
                error);
        result = request_outcome(qmi_at(p, 0x12, 0x0090, NULL, 0, 3000, false), &error);
        for (uint32_t i = 0; result == 0 && i < 4; i++)
            if ((v = mdm_qmi_tlv(&qrtr, which[i], &n)) && n >= 1)
                flag[i] = v[0];
        mdm_qmi_forget(&qrtr);
        wifi_setting[0] = flag[2] < 0 ? 0 : flag[2] ? 2 : 1;
        mdm_say(
            p,
            "wifi calling: the modem's IMS settings: result %u error %u; voice over LTE %d, video %d, voice over Wi-Fi %d, "
            "registration %d (1 on, 0 off, -1 not said)",
            result, error, flag[0], flag[1], flag[2], flag[3]);
    }
    if (dsd) {
        result = request_outcome(qmi_at(p, 0x2a, 0x0024, NULL, 0, 3000, false), &error);
        if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x10, &n)) && n >= 1) {
            systems = v[0];
            if (systems && n >= 1 + 8) {
                first[0] = (uint32_t)(v[1] | v[2] << 8 | v[3] << 16) | (uint32_t)v[4] << 24;
                first[1] = (uint32_t)(v[5] | v[6] << 8 | v[7] << 16) | (uint32_t)v[8] << 24;
            }
        }
        mdm_qmi_forget(&qrtr);
        mdm_say(
            p,
            "wifi calling: the modem's data systems: result %u error %u; %u available, the first: network %u (0 3GPP, 1 3GPP2, "
            "2 WLAN), technology %u",
            result, error, systems, first[0], first[1]);
    }
    mdm_say(p, "wifi calling: services the modem offers: IMS settings %s, data system determination %s",
            settings ? "yes" : "no", dsd ? "yes" : "no");
}

/* Why the network has not taken the phone: NAS 0x4d, read only, while the radio is on and the phone is not
   registered. Per radio kind: the service status, whether the network is marked forbidden, and the last refusal's
   domain and cause (the cause numbers of 3GPP TS 24.008 and TS 24.301); and what the modem says of the card. The
   network's, the area's and the cell's identifiers in the same answer are not read. Said when it changes.
   In the line: service 0 none, 1 limited, 2 full, 3 limited regional; refused = domain/cause; card 1 = usable, 2 to 4 =
   the network marked it invalid, 255 = the modem did not say. A radio kind the modem said nothing of is left out.
   Layout: libqmi, data/qmi-service-nas.json, "... System Info v2": a flag at byte 6 with its value at 7, the refusal's
   flag at 16 with domain and cause at 17 and 18. */
static uint32_t refusal_said;
static uint64_t refusal_at;

static void refusal_look(const struct mdm_platform *p)
{
    static const uint8_t status[4] = {0x12, 0x13, 0x14, 0x4a}, info[4] = {0x17, 0x18, 0x19, 0x4b};
    static const char *const kind[4] = {"GSM", "WCDMA", "LTE", "5G"};
    char line[224];
    uint32_t k = 0, key = 1, size = 0, error = 0, sim = 0xff;
    uint32_t result = request_outcome(qmi_at(p, 3, 0x004d, NULL, 0, 3000, false), &error);
    const uint8_t *v;

    line[0] = 0;
    for (uint32_t i = 0; result == 0 && i < 4; i++) {
        uint32_t service = 0xff, forbidden = 0xff, domain = 0xff, cause = 0xff;
        if ((v = mdm_qmi_tlv(&qrtr, status[i], &size)) && size >= 1)
            service = v[0];
        if ((v = mdm_qmi_tlv(&qrtr, info[i], &size)) && size >= 19) {
            if (v[6] == 1)
                forbidden = v[7];
            if (v[16] == 1) {
                domain = v[17];
                cause = v[18];
            }
        }
        key = key * 33 + service + forbidden * 3 + domain * 5 + cause * 7;
        /* (after the log keeps about 190 characters of a line, and the 5G part and the card were cut off; so only
           what the modem said is written, and the card comes first) */
        if (service != 0xff && k < sizeof(line) - 50) {
            k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, "; %s service %u", kind[i], service);
            if (forbidden != 0xff)
                k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, " forbidden %u", forbidden);
            if (cause != 0xff)
                k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, " refused %u/%u", domain, cause);
        }
    }
    if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x27, &size)) && size >= 1)
        sim = v[0];
    mdm_qmi_forget(&qrtr);
    key = key * 33 + result * 7 + error + sim * 11;
    if (key == refusal_said)
        return;
    refusal_said = key;
    mdm_say(p, "nas refusal: result %u error %u; card %u%s", result, error, sim, line);
}

/* A call out that the modem made an emergency call (kinds 9, 11, 12, 13) is ended at once: this driver starts none
   (mdm_dial_allowed), so one that is there all the same is not left standing. */
static void calls_guard(const struct mdm_platform *p)
{
    for (uint32_t i = 0; i < calls_n; i++) {
        uint8_t t[4] = {0x01, 0x01, 0x00, calls[i].id}, k = calls[i].kind;
        uint32_t error = 0, result;
        if (calls[i].direction != 1 || calls[i].state == 9 || (k != 9 && k != 11 && k != 12 && k != 13))
            continue;
        result = request_outcome(voice_at_port(p, calls[i].port, 0x0021, t, sizeof(t), 5000), &error);
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "voice: call %u out is of kind %u (an emergency call): ENDED, result %u error %u", calls[i].id, k,
                result, error);
    }
}

/* ---- messages, dialling, the call's sound ----
   From the same phone's XNU path (cell/instantnoodle_cell.c), where each was seen to work with this modem. */

/* The modem asked to tell of arriving messages (WMS 0x01, TLV 0x10 = 1) and of call events (Voice 0x03, TLV 0x13 = 1):
   until each is taken, every 10 s. */
static void events_setup(const struct mdm_platform *p)
{
    static const uint8_t arrivals[4] = {0x10, 0x01, 0x00, 0x01}, call_events[4] = {0x13, 0x01, 0x00, 0x01},
                         ussd_events[4] = {0x16, 0x01, 0x00, 0x01};
    uint32_t node, port, error = 0, result;
    if (!sms_told && mdm_qrtr_find(&qrtr, 5, &node, &port)) {
        result = request_outcome(qmi_at(p, 5, 0x0001, arrivals, sizeof(arrivals), 3000, false), &error);
        sms_told = result == 0;
        sms.ready = sms.ready || sms_told;
        mdm_say(p, "sms: the modem asked to tell of arrivals: result %u error %u", result, error);
    }
    if (!voice_events && mdm_qrtr_find(&qrtr, 9, &node, &port)) {
        result = request_outcome(qmi_at(p, 9, 0x0003, call_events, sizeof(call_events), 3000, false), &error);
        voice_events = result == 0;
        mdm_say(p, "voice: the modem asked to tell of call events: result %u error %u", result, error);
        result = request_outcome(qmi_at(p, 9, 0x0003, ussd_events, sizeof(ussd_events), 3000, false), &error);
        mdm_say(p, "ussd: the modem asked to tell of the network's words: result %u error %u", result, error);
    }
}

/* An arrival (WMS indication 0x01). TLV 0x11, a message handed over ("transferred", this card's way): whether the
   network waits for an acknowledgement (0: yes), a transaction number, the format (6: 3GPP), the length, the message
   with no service-centre field. It is kept for Windows with an empty such field in front, and only then acknowledged
   (WMS 0x37: the transaction, protocol 1, success): with no room it is not, and the network sends it again later.
   TLV 0x10, a message the modem stored: where; it is read from there (WMS 0x22; the layout from libqmi's description,
   this card's messages come transferred, so that part has not run on the phone) and left where it is.
   Said: sizes and outcomes. Nothing of a message or of who sent it. */
/* the network's time in an SMS-DELIVER (TS 23.040, 9.2.2.1): behind the service-centre field, the first octet
   (its low two bits 0), the sender's address (its length in digits), the protocol and the coding. Kept with the slot. */
static void arrival_mark(const uint8_t *d, uint32_t n)
{
    uint32_t at = n ? 1u + d[0] : 0, i = phone.arrivals % 16u;
    if (!n || at + 2 > n || (d[at] & 3) != 0)
        return;
    at += 3u + (d[at + 1] + 1u) / 2u + 2u;
    if (at + 7 > n)
        return;
    phone.arrival[i].slot = (uint8_t)mdm_sim_slot(qrtr.client == MDM_QRTR_SECOND ? card.second_index : card.gw_index);
    memcpy(phone.arrival[i].stamp, d + at, 7);
    phone.arrivals++;
}

static void sms_arrival(const struct mdm_platform *p, const uint8_t *b, uint32_t n)
{
    uint32_t l = 0, error = 0, result = 0xffffffffu, slot = 0;
    const uint8_t *v = tlv_in(b, n, 0x16, &l);
    bool by_ims = v && l >= 1 && v[0] == 1; /* it came by IMS, and is acknowledged the same way */
    if ((v = tlv_in(b, n, 0x11, &l)) && l >= 8) {
        uint32_t bytes = (uint32_t)(v[6] | v[7] << 8), format = v[5];
        uint8_t pdu[MDM_SMS_PDU];
        if (format == 6 && bytes && bytes < sizeof(pdu) && 8 + bytes <= l) {
            pdu[0] = 0;
            memcpy(pdu + 1, v + 8, bytes);
            slot = mdm_sms_keep(&sms, pdu, bytes + 1);
            if (slot)
                arrival_mark(pdu, bytes + 1);
            memset(pdu, 0, sizeof(pdu));
        }
        if (slot && v[0] == 0) {
            uint8_t t[13] = {0x01, 0x06, 0x00, v[1], v[2], v[3], v[4], 1, 1, 0x12, 0x01, 0x00, 1};
            result = request_outcome(qmi_at(p, 5, 0x0037, t, by_ims ? 13 : 9, 3000, false), &error);
        }
        mdm_say(p,
                "sms: a message of %u octets came (format %u%s): %s, slot %u, acknowledgement %s: result %u error %u",
                bytes, format, by_ims ? ", by IMS" : "", slot ? "kept" : "NOT kept", slot,
                !slot       ? "withheld"
                : v[0] == 0 ? "sent"
                            : "not asked",
                result, error);
    }
    if ((v = tlv_in(b, n, 0x10, &l)) && l >= 5) {
        uint8_t t[12], mode = 1;
        uint32_t k = 0, m = 0, bytes = 0;
        const uint8_t *d;
        add_tlv(t, &k, 0x01, v, 5);
        add_tlv(t, &k, 0x10, &mode, 1);
        result = request_outcome(qmi_at(p, 5, 0x0022, t, k, 3000, false), &error);
        if (result == 0 && (d = mdm_qmi_tlv(&qrtr, 0x01, &m)) && m >= 4) {
            bytes = (uint32_t)(d[2] | d[3] << 8);
            if (d[1] == 6 && bytes && 4 + bytes <= m)
                slot = mdm_sms_keep(&sms, d + 4, bytes);
            if (slot)
                arrival_mark(d + 4, bytes);
        }
        mdm_qmi_forget(&qrtr);
        mdm_say(p, "sms: a stored message (storage %u) read: result %u error %u, %u octets, %s", v[0], result, error,
                bytes, slot ? "kept" : "NOT kept");
    }
}

/* A message Windows composed, sent as it is (WMS 0x20: format 6, the length, the message with its service-centre
   field; 30 s for the network's answer, as on XNU). The answer's TLV 1 is the network's reference. */
static int op_sms_send(void *ctx, const uint8_t *pdu, uint32_t n, uint32_t *reference)
{
    const struct mdm_platform *p = run.p;
    uint8_t raw[3 + MDM_SMS_PDU], t[3 + 3 + MDM_SMS_PDU + 4], yes = 1;
    uint32_t k = 0, error = 0, result, l = 0;
    uint32_t by = line_port();
    bool ims = cell.sms_ims && by == MDM_QRTR_CLIENT; /* (sms_ims is the first card's) */
    const uint8_t *v;
    int e;
    (void)ctx;
    if (n > MDM_SMS_PDU)
        return EINVAL;
    raw[0] = 6;
    raw[1] = (uint8_t)n;
    raw[2] = (uint8_t)(n >> 8);
    memcpy(raw + 3, pdu, n);
    add_tlv(t, &k, 0x01, raw, 3 + n);
    if (ims)
        add_tlv(t, &k, 0x13, &yes, 1); /* by IMS, which is on Wi-Fi now */
    qrtr.client = by;
    e = qmi_at(p, 5, 0x0020, t, k, 30000, false);
    qrtr.client = MDM_QRTR_CLIENT;
    result = request_outcome(e, &error);
    if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x01, &l)) && l >= 2)
        *reference = (uint32_t)(v[0] | v[1] << 8);
    memset(raw, 0, sizeof(raw));
    memset(t, 0, sizeof(t));
    mdm_qmi_forget(&qrtr);
    if (result == 0)
        sms.out++;
    else
        sms.unsent++;
    mdm_say(p, "sms: a message of %u octets from Windows%s, %s: result %u error %u", n,
            by == MDM_QRTR_SECOND ? " by the second card" : "", ims ? "by IMS over Wi-Fi" : "by the cellular network",
            result, error);
    return e ? e : result ? EIO : 0;
}

/* what the services said by themselves since the last time */
static void rev_event(const struct mdm_platform *p, uint32_t client, uint16_t message, const uint8_t *b,
                      uint32_t n); /* (Wi-Fi calling, below) */
static void systems_say(const struct mdm_platform *p, const char *how, const uint8_t *b, uint32_t n);
static uint32_t sys_changed;
static void pdc_said(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n);
static void wishes_say(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n);
static void tlvs_brief(char *line, uint32_t size, const uint8_t *b, uint32_t n);
static void quality_question(const struct mdm_platform *p, const uint8_t *b, uint32_t n);

/* ---- a code to the network and its answer ---- */

/* The network's text out of an indication, never said; only its form is. The same text may come as UTF-16 (type `wide`,
   one byte of count; `longer`, two) and as coded bytes (type `coded`: the scheme, a count, the bytes). the coded one alone as well, UCS-2 (scheme 3, high byte first as ModemManager has it) or bytes. */
static uint32_t ussd_units(const uint8_t *v, uint32_t units, bool high_first)
{
    units = units > MDM_USSD_OUT ? MDM_USSD_OUT : units;
    for (uint32_t i = 0; i < units; i++)
        ussd.text[i] = (uint16_t)(high_first ? v[2 * i] << 8 | v[2 * i + 1] : v[2 * i] | v[2 * i + 1] << 8);
    return units;
}

/* how many of the units are of Latin or Chinese text */
static uint32_t ussd_plain(const uint8_t *v, uint32_t units, bool high_first)
{
    uint32_t good = 0;
    for (uint32_t i = 0; i < units; i++) {
        uint32_t u = high_first ? (uint32_t)(v[2 * i] << 8 | v[2 * i + 1]) : (uint32_t)(v[2 * i] | v[2 * i + 1] << 8);
        good += u == 10 || u == 13 || (u >= 0x20 && u < 0x17f) || (u >= 0x2010 && u < 0x2070) ||
                (u >= 0x3000 && u < 0x3100) || (u >= 0x4e00 && u < 0xa000) || (u >= 0xff00 && u < 0xfff0);
    }
    return good;
}

/* UTF-8 (ASCII is) into ussd.text: its units, or 0 when it is not that */
static uint32_t ussd_utf8(const uint8_t *v, uint32_t n)
{
    uint32_t units = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t c = v[i], more = c < 0x80                ? 0
                                  : c >= 0xc2 && c < 0xe0 ? 1
                                  : c >= 0xe0 && c < 0xf0 ? 2
                                  : c >= 0xf0 && c < 0xf5 ? 3
                                                          : 9;
        if (!c || more == 9 || i + more >= n || units + 2 > MDM_USSD_OUT)
            return 0;
        c = more ? c & (0x3fu >> more) : c;
        for (uint32_t k = 1; k <= more; k++) {
            if ((v[i + k] & 0xc0) != 0x80)
                return 0;
            c = c << 6 | (v[i + k] & 0x3fu);
        }
        if (c >= 0x10000) {
            ussd.text[units++] = (uint16_t)(0xd800 + ((c - 0x10000) >> 10));
            c = 0xdc00 + ((c - 0x10000) & 0x3ff);
        }
        ussd.text[units++] = (uint16_t)c;
        i += more + 1;
    }
    return units;
}

static void ussd_text(const struct mdm_platform *p, const uint8_t *b, uint32_t n, uint8_t coded, uint8_t wide,
                      uint8_t longer)
{
    uint32_t lc = 0, lw = 0, ll = 0, count, units = 0;
    const uint8_t *c = tlv_in(b, n, coded, &lc), *w = tlv_in(b, n, wide, &lw), *g = tlv_in(b, n, longer, &ll);
    memset(ussd.text, 0, sizeof(ussd.text));
    if (g && ll >= 4) {
        count = (uint32_t)(g[0] | g[1] << 8);
        units = ussd_units(g + 2, count < (ll - 2) / 2 ? count : (ll - 2) / 2, false);
    }
    if (!units && w && lw >= 3)
        units = ussd_units(w + 1, w[0] < (lw - 1) / 2 ? w[0] : (lw - 1) / 2, false);
    if (!units && c && lc >= 3) {
        count = c[1] < lc - 2 ? c[1] : lc - 2;
        if (c[0] != 3 && (units = ussd_utf8(c + 2, count)) == 0)
            memset(ussd.text, 0, sizeof(ussd.text));
        if (!units && count >= 2 && (c[0] == 3 || (count % 2 == 0 && ussd_plain(c + 2, count / 2, true) == count / 2)))
            units =
                ussd_units(c + 2, count / 2, ussd_plain(c + 2, count / 2, true) >= ussd_plain(c + 2, count / 2, false));
        if (!units)
            for (units = 0; units < count; units++)
                ussd.text[units] = c[2 + units];
    }
    ussd.length = units;
    mdm_say(
        p,
        "ussd: the network's words came as: coded %u bytes (scheme %u, count %u), UTF-16 %u bytes (count %u), longer %u bytes (count %u)",
        lc, c && lc ? c[0] : 0, c && lc > 1 ? c[1] : 0, lw, w && lw ? w[0] : 0, ll,
        g && ll > 1 ? (uint32_t)(g[0] | g[1] << 8) : 0);
}

static void ussd_now(const struct mdm_platform *p, uint32_t state, uint32_t error, uint32_t cause)
{
    static const char *const words[] = {"nothing",
                                        "sent, the network's answer awaited",
                                        "answered",
                                        "answered, with a question",
                                        "failed",
                                        "not a code this driver sends",
                                        "ended by the network"};
    if (state != MDM_USSD_TOLD && state != MDM_USSD_ASKED && state != MDM_USSD_ENDED) {
        memset(ussd.text, 0, sizeof(ussd.text));
        ussd.length = 0;
    }
    ussd.state = state;
    ussd.error = error;
    ussd.cause = cause;
    ussd.serial++;
    mdm_say(p, "ussd: %s (%u characters), error %u, the network's cause %u", words[state], ussd.length, error, cause);
    if (p->ussd_tell)
        p->ussd_tell(p->ctx, &ussd);
}

/* What the modem says of it: 0x43 the outcome of the code sent, 0x3e the network's words (1 that is all, 2 it waits for an
   answer), 0x3d the network ended it. */
static void ussd_event(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n)
{
    uint32_t l = 0, error = 0, cause = 0;
    const uint8_t *v;
    if (ussd.state == MDM_USSD_NONE || (message == 0x0043 && ussd.state != MDM_USSD_WAITING)) {
        /* (the outcome of a code already ended here, or words nobody asked for: no program waits for them) */
        mdm_say(p, "ussd: the modem said 0x%04x with nothing waiting: not kept", message);
        return;
    }
    if (message == 0x0043) {
        if ((v = tlv_in(b, n, 0x10, &l)) && l >= 2)
            error = (uint32_t)(v[0] | v[1] << 8);
        if ((v = tlv_in(b, n, 0x11, &l)) && l >= 2)
            cause = (uint32_t)(v[0] | v[1] << 8);
        if (error || cause) {
            ussd_now(p, MDM_USSD_FAILED, error, cause);
        } else if (tlv_in(b, n, 0x12, &l) || tlv_in(b, n, 0x14, &l) || tlv_in(b, n, 0x15, &l)) {
            ussd_text(p, b, n, 0x12, 0x14, 0x15);
            ussd_now(p, MDM_USSD_TOLD, 0, 0);
        } /* (else the network took it, and its words come as 0x3e) */
    } else if (message == 0x003e) {
        bool asks = (v = tlv_in(b, n, 0x01, &l)) && l >= 1 && v[0] == 2;
        ussd_text(p, b, n, 0x10, 0x11, 0x12);
        ussd_now(p, asks ? MDM_USSD_ASKED : MDM_USSD_TOLD, 0, 0);
    } else if (ussd.state == MDM_USSD_WAITING || ussd.state == MDM_USSD_ASKED) {
        ussd_now(p, MDM_USSD_ENDED, 0, 0);
    }
}

/* What a program asked: a code sent, an answer to the network's question, or all of it ended and wiped. */
static uint32_t ussd_port = MDM_QRTR_CLIENT; /* the client of the card the exchange is of */

static void ussd_step(const struct mdm_platform *p)
{
    char text[MDM_USSD_TEXT + 1];
    uint8_t t[3 + 2 + MDM_USSD_TEXT], raw[2 + MDM_USSD_TEXT];
    uint32_t n = 0, k = 0, what, error = 0, result;
    if (!p->ussd_take)
        return;
    memset(text, 0, sizeof(text));
    what = p->ussd_take(p->ctx, text, sizeof(text), &n);
    if (!what)
        return;
    if (what == MDM_USSD_CANCEL) {
        if (cell.modem && (ussd.state == MDM_USSD_WAITING || ussd.state == MDM_USSD_ASKED)) {
            result = request_outcome(voice_at_port(p, ussd_port, 0x003c, NULL, 0, 5000), &error);
            mdm_say(p, "ussd: ended here: result %u error %u", result, error);
        }
        ussd_now(p, MDM_USSD_NONE, 0, 0);
    } else if (!cell.modem ||
               (what == MDM_USSD_SEND ? !mdm_ussd_allowed(text, n)
                                      : ussd.state != MDM_USSD_ASKED || !mdm_ussd_answer_allowed(text, n))) {
        ussd_now(p, MDM_USSD_BAD, 0, 0);
    } else {
        raw[0] = 1;
        raw[1] = (uint8_t)n;
        memcpy(raw + 2, text, n);
        add_tlv(t, &k, 0x01, raw, 2 + n);
        ussd_now(p, MDM_USSD_WAITING, 0, 0); /* (first: the network may be quicker than the modem's own answer) */
        ussd_port = what == MDM_USSD_SEND ? line_port() : ussd_port;
        result =
            request_outcome(voice_at_port(p, ussd_port, what == MDM_USSD_SEND ? 0x0043 : 0x003b, t, k, 15000), &error);
        mdm_qmi_forget(&qrtr);
        if (result)
            ussd_now(p, MDM_USSD_FAILED, error, 0);
    }
    memset(text, 0, sizeof(text));
    memset(raw, 0, sizeof(raw));
    memset(t, 0, sizeof(t));
}

/* ---- GPS ----
   On while Windows wants a place: the time given, the receiver's words asked for, a session started; then stopped, its
   words no longer asked for and the last place wiped. A start that fails is tried again after 30 s. */
static void loc_step(const struct mdm_platform *p)
{
    uint32_t node, port, want = p->loc_want && cell.modem ? p->loc_want(p->ctx) : 0, error[3] = {0, 0, 0},
                         result[3] = {0, 0, 0};
    uint64_t now = ms_now(p), utc;
    uint8_t t[32];
    want = want && want < 1000 ? 1000 : want > 3600000 ? 3600000 : want;
    if (gnss.on ? want == gnss.interval : !want || now < gnss.retry_at)
        return;
    if (gnss.on) {
        result[0] = request_outcome(qmi_at(p, 0x10, 0x0023, t, mdm_loc_stop(t), 3000, false), &error[0]);
        if (!want)
            result[1] = request_outcome(qmi_at(p, 0x10, 0x0021, t, mdm_loc_events(t, false), 3000, false), &error[1]);
        mdm_say(
            p,
            "gps: stopped after %u s: result %u error %u, no more words asked for: %u/%u; %u reports, %u with a place, %u times "
            "satellites (at most %u with a signal, the best %u.%u dB-Hz)",
            (uint32_t)((now - gnss.since) / 1000), result[0], error[0], result[1], error[1], gnss.reports, gnss.places,
            gnss.skies, gnss.most, gnss.best / 10, gnss.best % 10);
        memset(&gnss, 0, sizeof(gnss));
        memset(&fix, 0, sizeof(fix));
        if (!want)
            return;
    }
    gnss.retry_at = now + 30000;
    if (!mdm_qrtr_find(&qrtr, 0x10, &node, &port)) {
        mdm_say(p, "gps: wanted, but the modem has not announced its receiver's service");
        return;
    }
    utc = p->utc_ms ? p->utc_ms(p->ctx) : 0;
    if (utc)
        result[0] = request_outcome(qmi_at(p, 0x10, 0x0038, t, mdm_loc_time(t, utc), 3000, false), &error[0]);
    result[1] = request_outcome(qmi_at(p, 0x10, 0x0021, t, mdm_loc_events(t, true), 3000, false), &error[1]);
    result[2] = request_outcome(qmi_at(p, 0x10, 0x0022, t, mdm_loc_start(t, want), 5000, false), &error[2]);
    mdm_say(
        p,
        "gps: started, a report every %u ms: the time given %u: %u/%u, its words asked for: %u/%u, the start: %u/%u (result/error)",
        want, utc != 0, result[0], error[0], result[1], error[1], result[2], error[2]);
    if (result[1] || result[2])
        return;
    gnss.on = true;
    gnss.interval = want;
    gnss.since = now;
}

static void loc_event(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n)
{
    uint64_t now = ms_now(p);
    if (!gnss.on)
        return;
    if (message == MDM_LOC_SKY) {
        if (!mdm_loc_sky(&fix.sky, b, n) && !gnss.skies)
            mdm_say(p, "gps: the satellites' list has another shape (%u bytes): not read", n);
        if (fix.sky.signals && !gnss.most)
            mdm_say(p, "gps: the first signal after %u ms", (uint32_t)(now - gnss.since));
        gnss.skies++;
        gnss.most = fix.sky.signals > gnss.most ? fix.sky.signals : gnss.most;
        gnss.best = fix.sky.best > gnss.best ? fix.sky.best : gnss.best;
    } else if (message == MDM_LOC_REPORT) {
        bool place = mdm_loc_report(&fix, b, n);
        gnss.reports++;
        if (place) {
            fix.serial++;
            if (!gnss.places++)
                mdm_say(p, "gps: the first place after %u ms (status %u, %u satellites in it)",
                        (uint32_t)(now - gnss.since), fix.status, fix.used);
            if (p->loc_tell)
                p->loc_tell(p->ctx, &fix);
        }
    } else {
        mdm_say(p, "gps: the receiver said 0x%04x (%u bytes)%s", message, n,
                message == 0x002b && n >= 4 ? b[3] == 1 ? ": on" : ": off" : "");
        return;
    }
    if (now >= gnss.say_at) { /* (every 20 s in the first 5 minutes, then every 5 minutes) */
        gnss.say_at = now + (now - gnss.since < 300000 ? 20000 : 300000);
        mdm_say(
            p,
            "gps: +%u s: %u satellites listed, %u with a signal, the best %u.%u dB-Hz; %u reports, %u with a place, the last status %u",
            (uint32_t)((now - gnss.since) / 1000), fix.sky.n, fix.sky.signals, fix.sky.best / 10, fix.sky.best % 10,
            gnss.reports, gnss.places, fix.status);
    }
}

/* the modem's temperature sensors, one asked a turn, all of them every 30 s; said when the warmest moved by 3
   degrees, and every 10 minutes. The answers come as events. */
static struct {
    struct mdm_heat now;
    bool listed;
    uint32_t next; /* the sensor to ask */
    uint64_t at, say_at;
    int32_t said;
} heat;

static void heat_say(const struct mdm_platform *p)
{
    char line[150];
    uint32_t k = 0;
    int32_t most = MDM_HEAT_NONE;
    line[0] = 0;
    for (uint32_t i = 0; i < heat.now.sensors; i++) {
        if (heat.now.sensor[i].c == MDM_HEAT_NONE || heat.now.sensor[i].c <= -40) /* (-40, -273: no such part here) */
            continue;
        most = heat.now.sensor[i].c > most ? heat.now.sensor[i].c : most;
        if (k + MDM_HEAT_NAME + 8 < sizeof(line))
            k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, " %s %d", heat.now.sensor[i].name,
                                        heat.now.sensor[i].c);
    }
    if (most == MDM_HEAT_NONE || (ms_now(p) < heat.say_at && most < heat.said + 3 && most > heat.said - 3))
        return;
    heat.said = most;
    heat.say_at = ms_now(p) + 600000;
    mdm_say(p, "heat (C):%s", line);
}

static void heat_step(const struct mdm_platform *p)
{
    uint8_t t[MDM_HEAT_ASK];
    uint32_t node, port, k, result, error;
    if (ms_now(p) < heat.at)
        return;
    if (!mdm_qrtr_find(&qrtr, MDM_HEAT_SERVICE, &node, &port)) {
        heat.at = ms_now(p) + 60000;
        return;
    }
    if (!heat.listed) {
        heat.at = ms_now(p) + 60000;
        result = request_outcome(qmi_at(p, MDM_HEAT_SERVICE, 0x0020, NULL, 0, 3000, false), &error);
        if (result == 0) {
            mdm_heat_list(&heat.now, qrtr.reply, qrtr.reply_length);
            heat.listed = heat.now.sensors != 0;
            heat.at = heat.listed ? 0 : heat.at;
        }
        mdm_say(p, "heat: the modem's sensors: result %u error %u, %u of them, %u more", result, error,
                heat.now.sensors, heat.now.more);
        return;
    }
    if (heat.next < heat.now.sensors) {
        k = mdm_heat_ask(t, heat.now.sensor[heat.next++].name);
        if (k)
            qmi_at(p, MDM_HEAT_SERVICE, 0x0021, t, k, 2000, false);
        return;
    }
    heat_say(p);
    heat.next = 0;
    heat.at = ms_now(p) + (resting.quiet ? 300000 : 30000);
}

static uint32_t call_sound(void);
static bool link_cycle(const struct mdm_platform *p);

/* The modem held awake while there is something to do and 100 ms longer (3 s after a call), and let go otherwise: it
   then goes to M2 by itself and either side wakes it. hk_mhi_send() wakes it on its own; the DSP's packets of a call
   are not seen here, so a call holds it. A wake that fails once: held for good. */
static void rest_step(const struct mdm_platform *p, bool any)
{
    uint64_t now = ms_now(p);
    uint32_t why = 0;
    int e;
    if (now >= resting.ask_at) {
        resting.ask_at = now + 5000;
        resting.allowed = !p->rest || p->rest(p->ctx);
        /* (only when a setting asks for it; never in a call: the DSP then uses the link by itself) */
        if (p->cycle_asked && !calls_n && !call_sound() && p->cycle_asked(p->ctx, false)) {
            if (resting.held)
                hk_mhi_wake_put(&mhi);
            resting.held = false;
            if (!link_cycle(p))
                return;
        }
    }
    why |= any ? MDM_REST_TRAFFIC : 0;
    why |= calls_n || call_sound() ? MDM_REST_CALL : 0;
    /* the DSP starts its two channels as soon as it is told of the modem and keeps them: only the command itself needs
       the modem awake (Android's mhi_satellite.c holds no vote for them either); a call's sound is MDM_REST_CALL */
    why |= sat.starts + sat.resets != resting.dsp ? MDM_REST_DSP : 0;
    resting.dsp = sat.starts + sat.resets;
    why |= !hk_mhi_sent_all(&mhi) ? MDM_REST_SENDING : 0;
    if (why) {
        uint64_t until = now + (why & (MDM_REST_CALL | MDM_REST_DSP) ? 3000 : 100);
        resting.why = why;
        resting.until = until > resting.until ? until : resting.until;
    }
    if (mhi.wake_errors && !resting.off) {
        resting.off = true;
        mdm_say(p, "rest: the modem did not wake once: held awake from now on");
    }
    if (resting.off || !resting.allowed || now < resting.until) {
        if (!resting.held) {
            resting.held = true;
            resting.stirs++;
            resting.dark_stirs += resting.quiet;
            if ((e = hk_mhi_wake_get(&mhi)) != 0)
                mdm_say(p, "rest: waking the modem: %d", e);
        }
    } else if (resting.held) {
        resting.held = false;
        hk_mhi_wake_put(&mhi);
    }
}

/* The screen dark and no call: the modem tells of calls, messages and packets by itself, so it is asked for the
   rest seldom. A call that comes in lights the screen, once a call: a dark screen's desktop programs are held still by
   Windows, the dialer too. True: the screen is back on or a call began, everything is to be looked at now. */
static bool quiet_step(const struct mdm_platform *p)
{
    uint64_t now = ms_now(p);
    bool dark = p->dark && p->dark(p->ctx), ringing = false, was = resting.quiet;
    for (uint32_t i = 0; i < calls_n; i++)
        ringing = ringing || calls[i].state == 2;
    if (ringing && !resting.rang && dark && p->screen) {
        p->screen(p->ctx);
        resting.lit++;
        mdm_say(p, "voice: a call comes in and the screen is dark: it is lit");
    }
    resting.rang = ringing;
    resting.quiet = dark && !calls_n && !call_sound();
    if (resting.quiet && !was) {
        resting.dark_since = now;
        resting.look_at = now + 10000;
    } else if (was && !resting.quiet) {
        resting.dark_ms += (uint32_t)(now - resting.dark_since);
        resting.look_at = resting.full_at = heat.at = 0;
    }
    return was && !resting.quiet;
}

/* The link off and on, with MHI in M3 meanwhile. False: the link is gone. */
static bool link_cycle(const struct mdm_platform *p)
{
    uint64_t from = ms_now(p);
    int m3 = hk_mhi_suspend(&mhi), m0 = 0;
    uint32_t end = m3 ? MDM_CYCLED_NOTHING : p->cycle(p->ctx);
    if (end != MDM_CYCLED_LOST)
        m0 = hk_mhi_resume(&mhi);
    resting.cycles++;
    resting.cycle_end = end;
    resting.cycle_m3 = (uint32_t)m3;
    resting.cycle_m0 = (uint32_t)m0;
    resting.cycle_ms = (uint32_t)(ms_now(p) - from);
    mdm_say(p, "link off and on: end %u, pause %d, back %d, %u ms", end, m3, m0, resting.cycle_ms);
    return end != MDM_CYCLED_LOST;
}

static void rest_tell(const struct mdm_platform *p)
{
    static struct mdm_rest v;
    if (!p->rest_tell)
        return;
    memset(&v, 0, sizeof(v));
    v.version = 6;
    v.stirs = resting.stirs;
    v.dark_ms = resting.dark_ms + (resting.quiet ? (uint32_t)(ms_now(p) - resting.dark_since) : 0);
    v.dark_stirs = resting.dark_stirs;
    v.dark_looks = resting.dark_looks;
    v.dark_asleep = resting.dark_asleep;
    v.lit = resting.lit;
    v.cycles = resting.cycles;
    v.cycle_end = resting.cycle_end;
    v.cycle_m3 = resting.cycle_m3;
    v.cycle_m0 = resting.cycle_m0;
    v.cycle_ms = resting.cycle_ms;
    v.looks = resting.looks;
    v.asleep = resting.asleep;
    v.allowed = resting.allowed;
    v.off = resting.off;
    v.held = resting.held;
    v.why = resting.why;
    v.run_ms = (uint32_t)(ms_now(p) - resting.since);
    v.rested_ms =
        (uint32_t)((mhi.rested_ns + (mhi.rest_since ? p->nanoseconds(p->ctx) - mhi.rest_since : 0)) / 1000000u);
    v.idles = mhi.idles;
    v.rests = mhi.rests;
    v.wakes_waited = mhi.wakes_waited;
    v.wake_us_max = mhi.wake_us_max;
    v.wake_errors = mhi.wake_errors;
    v.link_control = v.l1ss_control = 0xffffffffu;
    v.heat = heat.now;
    p->rest_tell(p->ctx, &v);
}

static bool events_take(const struct mdm_platform *p)
{
    static struct mdm_qmi_event e;
    bool any = false;
    while (mdm_qmi_event(&qrtr, &e)) {
        uint32_t from = e.port == MDM_QRTR_SECOND ? MDM_QRTR_SECOND : MDM_QRTR_CLIENT;
        any = true;
        if (e.service == 5 && e.message == 0x0001) {
            qrtr.client = from;
            sms_arrival(p, e.tlvs, e.length);
            qrtr.client = MDM_QRTR_CLIENT;
        } else if (e.service == 3 && (e.message == 0x0047 || e.message == 0x0048)) {
            /* (settings and roles, all small numbers) */
            char brief[110];
            tlvs_brief(brief, sizeof(brief), e.tlvs, e.length);
            mdm_say(p, "two cards: the modem's %s:%s",
                    e.message == 0x0047 ? "standby settings" : "word on a subscription", brief);
        } else if (e.service == 9 && e.message == 0x002e) {
            /* All Call Status: the calls as they are now (TLV 1; the numbers in the others are not looked at) */
            uint32_t n = 0;
            const uint8_t *v = tlv_in(e.tlvs, e.length, 0x01, &n);
            if (v) {
                calls_read(p, from, v, n, 0, 0);
                calls_guard(p);
            }
        } else if (e.service == 9 && (e.message == 0x0043 || e.message == 0x003e || e.message == 0x003d)) {
            ussd_event(p, e.message, e.tlvs, e.length);
        } else if (e.service == 0x10) {
            loc_event(p, e.message, e.tlvs, e.length);
        } else if (e.service == MDM_HEAT_SERVICE) {
            if (e.message == 0x0022)
                mdm_heat_report(&heat.now, e.tlvs, e.length);
        } else if (e.service == QMI_WDS && e.port >= MDM_QRTR_REV && e.port < MDM_QRTR_REV + MDM_REV_PORTS) {
            rev_event(p, e.port - MDM_QRTR_REV, e.message, e.tlvs, e.length);
        } else if (e.service == 0x24) {
            pdc_said(p, e.message, e.tlvs, e.length);
        } else if (e.service == 0x2a && e.message == 0x0026) {
            if (e.length)
                systems_say(p, "said by the modem", e.tlvs, e.length);
            else
                sys_changed = 1; /* (too long to keep: wifi_step reads them) */
        } else if (e.service == 0x2a && (e.message == 0x0066 || e.message == 0x0067) && e.length) {
            wishes_say(p, e.message, e.tlvs, e.length);
        } else if (e.service == 0x2a && e.message == 0x003f) {
            quality_question(p, e.tlvs, e.length);
        } else if (e.service == 0x2a) {
            char brief[110];
            tlvs_brief(brief, sizeof(brief), e.tlvs, e.length);
            mdm_say(p, "wifi calling: the data system determination said 0x%04x by itself (%u bytes):%s", e.message,
                    e.whole, brief);
        } else if (e.service == 0x49) {
            mdm_say(p, "wifi calling: the packets' service said 0x%04x by itself (%u bytes)", e.message, e.whole);
        }
        memset(&e, 0, sizeof(e));
    }
    if (qrtr.event_dropped != dropped_said) {
        dropped_said = qrtr.event_dropped;
        mdm_say(p, "qmi: %u indications dropped so far (too long, or too many at once)", dropped_said);
    }
    return any;
}

/* What a program asked through the phone device. A dial: only a number mdm_dial_allowed() lets through, only with no
   call there; Voice 0x20 with the number alone, as on XNU (the modem chose voice over LTE itself). The number is in
   memory for the request only: never said, never kept. */
/* kept over a restart: the slot Windows chose, one card at a time, the slot calls and messages go out by */
static void choices_keep(const struct mdm_platform *p)
{
    if (p->slot_keep)
        p->slot_keep(p->ctx, slot_want | (slot_one ? 16u : 0) | phone.line << 8);
}

static void phone_step(const struct mdm_platform *p)
{
    char number[24];
    uint32_t what;
    if (!p->phone_take)
        return;
    memset(number, 0, sizeof(number));
    what = p->phone_take(p->ctx, number, sizeof(number));
    number[sizeof(number) - 1] = 0;
    switch (what) {
    case MDM_PHONE_DIAL: {
        uint32_t n = (uint32_t)strlen(number), k = 0, error = 0, result;
        uint8_t t[3 + sizeof(number)];
        voice_list(p);
        if (!cell.modem || !mdm_dial_allowed(number, n)) {
            phone.dial = MDM_DIAL_BAD;
        } else if (calls_n) {
            phone.dial = MDM_DIAL_BUSY;
        } else {
            int e;
            add_tlv(t, &k, 0x01, number, n);
            uint32_t by = line_port();
            e = by == MDM_QRTR_SECOND && !two.voice ? ENOENT_MDM : voice_at_port(p, by, 0x0020, t, k, 10000);
            mdm_say(p, "voice: a dial by the %s card", by == MDM_QRTR_SECOND ? "second" : "first");
            result = request_outcome(e, &error);
            mdm_qmi_forget(&qrtr);
            memset(t, 0, sizeof(t));
            phone.dial = e ? MDM_DIAL_NO_ANSWER : result ? MDM_DIAL_REFUSED : MDM_DIAL_DONE;
        }
        phone.dial_error = error;
        mdm_say(
            p,
            "voice: a dial asked: %u (1 the modem took it, 2 it refused, 3 a number this driver does not dial, 4 a call is "
            "there, 5 no answer), error %u",
            phone.dial, error);
        voice_at = 0;
        break;
    }
    case MDM_PHONE_ANSWER:
    case MDM_PHONE_END:
        voice_list(p);
        voice_act(p, what == MDM_PHONE_ANSWER ? 2 : 3);
        voice_at = 0;
        break;
    case MDM_PHONE_DROP_OTHER:
    case MDM_PHONE_DROP_THIS:
    case MDM_PHONE_SWAP:
        voice_list(p);
        voice_manage(p, what - MDM_PHONE_DROP_OTHER + 1);
        voice_at = 0;
        break;
    case MDM_PHONE_KEYS: {
        uint32_t n = (uint32_t)strlen(number), taken = 0;
        bool talking = false;
        for (uint32_t i = 0; i < calls_n; i++)
            talking = talking || calls[i].state == 3;
        for (uint32_t i = 0; talking && i < n && keys_n < sizeof(keys) - 1; i++)
            if (mdm_key_allowed(number[i])) {
                keys[keys_n++] = number[i];
                taken++;
            }
        keys_failed += n - taken;
        if (taken != n)
            mdm_say(p, "voice: %u of %u keys not taken (%s)", n - taken, n,
                    talking ? "not a key, or too many waiting" : "no call is talking");
        break;
    }
    case MDM_PHONE_SPEAKER:
    case MDM_PHONE_EARPIECE:
        speaker = what == MDM_PHONE_SPEAKER;
        mdm_say(p, "voice: the call's sound on the %s", speaker ? "loudspeakers" : "earpiece");
        break;
    case MDM_PHONE_LINE_ANY:
    case MDM_PHONE_LINE_1:
    case MDM_PHONE_LINE_2:
        phone.line = what - MDM_PHONE_LINE_ANY;
        choices_keep(p);
        mdm_say(p, "two cards: calls, messages and codes go out by slot %u (0: Windows' card)", phone.line);
        break;
    default:
        break;
    }
    memset(number, 0, sizeof(number));
}

/* A call wants its sound while it is talked on or held, and an outgoing one from its alerting on. 0: none
   does; else the subscription (1, 2) of the one that is heard, the one talked on before a held one: the DSP has one voice
   for each (with the wrong one the call has no sound). */
static uint32_t call_sound(void)
{
    uint32_t of = 0;
    for (uint32_t i = 0; i < calls_n; i++) {
        bool talk = calls[i].state == 3 || (calls[i].direction == 1 && calls[i].state == 5);
        if (talk || (calls[i].state == 6 && !of))
            of = calls[i].port == MDM_QRTR_SECOND ? 2 : 1;
        if (talk)
            break;
    }
    return of;
}

/* The DSP's road (mdm_sat.c): the hello once the DSP's channel is open (again after it closed), its messages done and
   answered, and the DSP's driver told whether a call wants its sound, at each change and every second. */
static bool sat_step(const struct mdm_platform *p)
{
    static uint8_t from[MDM_SAT_MESSAGE], to[MDM_SAT_MESSAGE];
    static uint32_t told;
    uint32_t n, k, now_told, sound = call_sound();
    bool any = false;
    if (!calls_n)
        speaker = false; /* (the next call starts at the earpiece) */
    if (!p->sat_open || !p->sat_take || !p->sat_give || !p->sat_call)
        return false;
    if (!p->sat_open(p->ctx)) {
        sat.hello = false;
    } else if (!sat.hello && ms_now(p) >= sat_at) {
        sat_at = ms_now(p) + 1000;
        if ((k = mdm_sat_hello(&sat, to, sizeof(to))) != 0 && p->sat_give(p->ctx, to, k) != 0)
            sat.hello = false; /* (not taken: again in a second) */
        any = true;
    }
    while ((n = p->sat_take(p->ctx, from, sizeof(from))) != 0) {
        any = true;
        if ((k = mdm_sat_message(&sat, from, n, to, sizeof(to))) != 0 && p->sat_give(p->ctx, to, k) != 0)
            mdm_say(p, "sat: an answer of %u bytes was not taken", k);
    }
    now_told = 1u | sound << 1 | (speaker ? 8u : 0);
    if (now_told != told || ms_now(p) >= sat_told_at) {
        told = now_told;
        sat_told_at = ms_now(p) + 1000;
        p->sat_call(p->ctx, run_id, sound, speaker);
    }
    phone.sound = sound != 0;
    return any;
}

/* the phone device's view, handed over when it changed */
static void phone_tell(const struct mdm_platform *p)
{
    static struct mdm_phone last;
    uint32_t kept = 0;
    if (!p->phone_tell)
        return;
    phone.calls = calls_n;
    memset(phone.call, 0, sizeof(phone.call));
    for (uint32_t i = 0; i < calls_n; i++) {
        phone.call[i].id = calls[i].id;
        phone.call[i].state = calls[i].state;
        phone.call[i].kind = calls[i].kind;
        phone.call[i].direction = calls[i].direction;
        phone.call[i].network = calls[i].network;
        phone.call[i].reserved[0] =
            (uint8_t)mdm_sim_slot(calls[i].port == MDM_QRTR_SECOND ? card.second_index : card.gw_index);
    }
    phone.data_slot = cell.slot;
    phone.second = more.shown;
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t of = i + 1 == mdm_sim_slot(card.second_index), there = slot_port(i + 1) != 0;
        phone.card[i].state = (uint8_t)cell.slot_state[i];
        phone.card[i].reg = (uint8_t)(there ? two.reg[of] : 0);
        phone.card[i].radio = (uint8_t)(there ? two.radio[of] : 0xff);
        phone.card[i].ims = (uint8_t)(there ? of ? two.service[1] : ims_registration : 0);
        phone.more[i].sub = (uint8_t)(there ? of + 1 : 0);
        phone.more[i].wifi = there ? wifi_setting[of] : 0;
        phone.by_wifi[i] = there && two.wifi[of];
    }
    if (p->party_tell) { /* (first: a program that sees the new state finds the number there) */
        static struct mdm_parties were;
        struct mdm_parties now;
        memset(&now, 0, sizeof(now));
        for (uint32_t i = 0; i < calls_n; i++) {
            now.call[i].id = calls[i].id;
            now.call[i].slot = phone.call[i].reserved[0];
            now.call[i].how = calls[i].how;
            now.call[i].n = calls[i].n;
            memcpy(now.call[i].number, calls[i].who, sizeof(now.call[i].number));
        }
        if (memcmp(&were, &now, sizeof(now)) != 0) {
            were = now;
            p->party_tell(p->ctx, &now);
        }
        memset(&now, 0, sizeof(now));
    }
    for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
        kept += sms.slot[i].status != MDM_SMS_FREE;
    phone.ims = line_port() == MDM_QRTR_SECOND ? two.service[1] : ims_registration; /* (of the card calls go out by) */
    phone.speaker = speaker;
    phone.sound = (phone.sound & 1u) | (keys_sent & 15u) << 24 | (keys_failed & 15u) << 28;
    phone.sms_in = sms.in;
    phone.sms_out = sms.out;
    phone.sms_kept = kept;
    last.serial = phone.serial;
    if (memcmp(&last, &phone, sizeof(phone)) == 0)
        return;
    phone.serial++;
    last = phone;
    p->phone_tell(p->ctx, &phone);
}

/* IMS registration (0x20) and services (0x21), read only, after IMSA is told which subscription is meant (0x33: the
   primary one; unbound it answers error 70). The numbers of each answer's TLVs of four bytes or fewer are said
   (states; registration is TLV 0x12 of 0x20, the voice service TLV 0x11 of 0x21, 2 = full); longer ones (texts,
   addresses of the subscription) are not looked at. Then what the serving system says of voice (NAS 0x4d): three values
   are read, the rest of that answer (the network's and the cell's identifiers) is forgotten unread. */
static bool ims_state(const struct mdm_platform *p)
{
    char line[200];
    uint32_t k = 0, key = 1, size = 0, error = 0, result, lte = 0xff, ims = 0xff, domain = 0xff, message_service,
             message_radio;
    const uint8_t *v;
    if (!ims_bound) {
        uint8_t t[7];
        add_tlv32(t, &k, 0x10, 0);
        result = request_outcome(qmi_at(p, 0x21, 0x0033, t, k, 3000, false), &error);
        ims_bound = result == 0;
        if (result != 0xffffffffu)
            mdm_say(p, "ims: bound to the primary subscription: result %u error %u", result, error);
        k = 0;
    }
    ims_silent = false;
    message_service = 0;
    message_radio = 0xff;
    for (uint16_t message = 0x0020; message <= 0x0021; message++) {
        result = request_outcome(qmi_at(p, 0x21, message, NULL, 0, 3000, false), &error);
        ims_silent = ims_silent || (result == 0xffffffffu && error == ETIMEDOUT);
        key = key * 33 + result * 7 + error;
        k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, "%s%#x: result %u error %u", k ? "; " : "", message,
                                    result, error);
        for (uint32_t at = 0; result == 0 && at + 3 <= qrtr.reply_length && k < sizeof(line) - 24;) {
            uint32_t n = (uint32_t)(qrtr.reply[at + 1] | qrtr.reply[at + 2] << 8), value = 0;
            if (at + 3 + n > qrtr.reply_length)
                break;
            if (qrtr.reply[at] >= 0x10 && n >= 1 && n <= 4) {
                for (uint32_t i = 0; i < n; i++)
                    value |= (uint32_t)qrtr.reply[at + 3 + i] << (8 * i);
                key = key * 33 + qrtr.reply[at] + value * 5;
                k += (uint32_t)snprintf_mdm(line + k, sizeof(line) - k, " %x=%u", qrtr.reply[at], value);
                if (message == 0x0020 && qrtr.reply[at] == 0x12)
                    ims_registration = value;
                if (message == 0x0021 && qrtr.reply[at] == 0x10)
                    message_service = value;
                if (message == 0x0021 && qrtr.reply[at] == 0x13)
                    message_radio = value;
            }
            at += 3 + n;
        }
        if (message == 0x0021)
            two.wifi[0] = result == 0 && ims_registration == 2 && voice_by_wifi();
        mdm_qmi_forget(&qrtr);
    }
    /* the message service full (TLV 0x10 of 0x21 is 2) and on Wi-Fi (TLV 0x13: 0 or 2, 1 is cellular) */
    cell.sms_ims = message_service == 2 && (message_radio == 0 || message_radio == 2);
    result = request_outcome(qmi_at(p, 3, 0x004d, NULL, 0, 3000, false), &error);
    if (result == 0) {
        if ((v = mdm_qmi_tlv(&qrtr, 0x21, &size)) && size >= 1)
            lte = v[0];
        if ((v = mdm_qmi_tlv(&qrtr, 0x29, &size)) && size >= 1)
            ims = v[0];
        if ((v = mdm_qmi_tlv(&qrtr, 0x2a, &size)) && size >= 4)
            domain = get_le32(v);
    }
    mdm_qmi_forget(&qrtr);
    key = key * 33 + result * 7 + error + lte * 3 + ims * 11 + domain * 17;
    if (key == ims_said)
        return false;
    ims_said = key;
    mdm_say(p, "ims %s", line);
    mdm_say(p,
            "nas voice: result %u error %u; voice on LTE %u, IMS voice %u, voice domain %u (0 none, 1 IMS, 3 circuit-"
            "switched fallback; 255 not said)",
            result, error, lte, ims, domain);
    return true;
}

/* ---- what Windows changes (struct mdm_mbim_ops) ---- */

/* The radio. On: DMS Set Operating Mode online, as the XNU path's modem_bringup; refused with 52 (device not ready)
   while the modem is still starting, so asked again every 3 s, 20 s at most. Off: the session first, then low
   power. */
static uint64_t radio_step_at;        /* the next look at airplane mode against the radio */
static bool switch_off, switch_known; /* Windows' cellular switch, as it last asked (over a modem's restart too) */

static int radio_set(const struct mdm_platform *p, struct mdm_result *r, bool on, const char *who)
{
    static const uint8_t online[4] = {0x01, 0x01, 0x00, 0x00}, low[4] = {0x01, 0x01, 0x00, 0x01};
    uint32_t mode = operating_mode(p), want = on ? 0 : 1, error = 0, result = 2;
    int e;
    if (!on && cell.activation == MDM_ACT_ACTIVATED)
        session_down(p, r, false);
    if (mode != want) {
        for (uint64_t until = ms_now(p) + 20000;;) {
            e = send_dms_request(p, 0x002e, on ? online : low, 4, 5000);
            result = request_outcome(e, &error);
            if (on)
                r->online_tries++;
            if (!on || result != 1 || error != 52 || ms_now(p) >= until || p->stopping(p->ctx))
                break;
            wait_ms(p, 3000);
        }
        /* (an accepted request shows in the mode a little later: read until it does, 10 s at most) */
        mode = operating_mode(p);
        for (uint64_t until = ms_now(p) + 10000;
             mode != want && result == 0 && ms_now(p) < until && !p->stopping(p->ctx);) {
            wait_ms(p, 300);
            mode = operating_mode(p);
        }
    }
    if (on) {
        r->online_result = result;
        r->online_error = error;
        r->mode_after = mode;
    }
    mdm_say(p, "radio %s asked by %s: result %u error %u (2: it was so already), mode %u", on ? "on" : "off", who,
            result, error, mode);
    if (mode != 0xff)
        radio_is(p, mode == 0);
    if (!cell.radio)
        read_serving_network(p, r);
    poll_at = 0; /* the card and the network at once */
    return mode == want ? 0 : EIO;
}

/* Windows' cellular switch turned off ends the data and is
   shown as off; the modem stays online, for calls and messages. In airplane mode off is off (radio_step). */
static int op_radio(void *ctx, bool on)
{
    const struct mdm_platform *p = run.p;
    (void)ctx;
    switch_known = true;
    switch_off = cell.data_off = !on;
    if (on || !p->airplane || p->airplane(p->ctx))
        return radio_set(p, run.r, on, "Windows");
    if (cell.activation == MDM_ACT_ACTIVATED)
        session_down(p, run.r, false);
    windows_sees_off(&cell);
    mdm_say(p, "radio: Windows' switch is off: no data; the modem stays online for calls and messages");
    radio_step_at = 0;
    poll_at = 0;
    return 0;
}

/* Every 3 s: airplane mode came after the switch, or went; and a start with the switch off, where Windows never asks for the
   radio (it does 27 s after the start when the switch is on: waited for 45 s). */
static void radio_step(const struct mdm_platform *p, struct mdm_result *r)
{
    bool air;
    if (!p->airplane || ms_now(p) < radio_step_at)
        return;
    radio_step_at = ms_now(p) + 3000;
    air = p->airplane(p->ctx);
    if (air && cell.radio && switch_off) {
        radio_set(p, r, false, "airplane mode");
    } else if (!air && !cell.radio && (!switch_known || switch_off)) {
        switch_off = cell.data_off = true; /* (until Windows asks for the radio) */
        if (radio_set(p, r, true, "this driver, for calls and messages") != 0)
            radio_step_at = ms_now(p) + 15000;
    }
}

/* The session, in the order of the XNU path's data_bringup: WDA Set Data Format once (raw IP, QMAP both ways, the
   endpoint = the PCIe data port; the interface number the modem wants is tried), WDS Bind Mux Data Port, Set Client IP
   Family (4), both once; Start Network Interface with what Windows gave (an access point's name, a user name and password; with
   none of them the modem's default profile), Get Current Settings. One try: Windows asks again by itself. The
   addresses are not logged and not put in the result: only what kind the address is, how many servers, the MTU. */
/* WDA Set Data Format, once for the modem's run: raw IP in QMAP frames on the PCIe endpoint. The interface that took
   it is r->data_iface. True when the modem has it. */
static bool data_format(const struct mdm_platform *p, struct mdm_result *r)
{
    static const uint8_t ifaces[] = {4, 0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12};
    uint8_t t[64], ep[8] = {3, 0, 0, 0, 0, 0, 0, 0}; /* endpoint type 3: PCIe */
    uint32_t k;
    int e = 0;

    for (unsigned i = 0; i < sizeof(ifaces) && !data_formatted && !e && !p->stopping(p->ctx); i++) {
        ep[4] = ifaces[i];
        k = 0;
        add_tlv32(t, &k, 0x11, 2);      /* link layer: raw IP */
        add_tlv32(t, &k, 0x12, 5);      /* uplink aggregation: QMAP */
        add_tlv32(t, &k, 0x13, 5);      /* downlink aggregation: QMAP */
        add_tlv32(t, &k, 0x15, 4);      /* at most 4 datagrams ... */
        add_tlv32(t, &k, 0x16, 0x1c00); /* ... or 7168 bytes per downlink transfer (the buffers are 8 KB) */
        add_tlv(t, &k, 0x17, ep, 8);
        e = qmi_at(p, QMI_WDA, 0x0020, t, k, 5000, false);
        r->format_result = request_outcome(e, &r->format_error);
        r->data_iface = ifaces[i];
        data_formatted = r->format_result == 0;
        mdm_say(p, "data: WDA set data format, endpoint type 3 interface %u: result %u error %u", r->data_iface,
                r->format_result, r->format_error);
    }
    return data_formatted;
}

/* ---- the "ims" network for the modem's IMS (mdm_dcm.c takes the modem's request, this thread does it) ----
   As the XNU path: on a QMI client of its own (MDM_QRTR_IMS) WDS binds mux 3, sets the family, starts the profile the
   modem named and reads the address, which goes back to the modem's IMS in the indication. The network's packets are
   the modem's own: none comes to Windows (mdm_data.c counts another mux and drops it). No profile is changed.
   IPv4 or IPv6, as the modem asks. The address is never logged. */
/* the start itself can take 15 s, and for Wi-Fi calling the modem needs its packets carried in just that time:
   it is not waited for. ims_wait looks at its answer from the service loop; then ims_done reads the address and tells. */
static struct ims_net {
    struct mdm_dcm *dcm; /* one for each card */
    uint32_t client;
    uint8_t mux;
    bool on; /* a start is on its way */
    uint64_t t0, until;
    uint32_t bind, bind_e, fam, fam_e, start, start_e;
    uint8_t family, profile;
    bool activate;
    uint32_t handle; /* of the network, for its end; 0: none known */
    uint32_t said;   /* the subscription its client was last bound to, for the log */
} ims_start = {.dcm = &dcm, .client = MDM_QRTR_IMS, .mux = MDM_IMS_MUX},
  ims_second = {.dcm = &dcm2, .client = MDM_QRTR_IMS2, .mux = MDM_IMS_MUX2};

static void ims_net_forget(struct ims_net *g, uint32_t handle)
{
    struct mdm_dcm *d = g->dcm;
    uint32_t client = g->client, said = g->said;
    uint8_t mux = g->mux;
    memset(g, 0, sizeof(*g));
    g->said = said;
    g->dcm = d;
    g->client = client;
    g->mux = mux;
    g->handle = handle;
}

static void ims_done(const struct mdm_platform *p, struct ims_net *g);

static void ims_network(const struct mdm_platform *p, struct mdm_result *r, struct ims_net *g)
{
    uint8_t t[24], ep[8] = {3, 0, 0, 0, 0, 0, 0, 0};
    uint8_t mux = g->mux, family = g->dcm->family == 1 ? 6 : 4, profile = (uint8_t)g->dcm->profile;
    uint32_t k;
    bool activate = g->dcm->activate;

    ims_net_forget(g, g->handle);
    g->t0 = ms_now(p);
    g->family = family;
    g->profile = profile;
    g->activate = activate;
    g->dcm->activate = g->dcm->address = false;
    qrtr.client = g->client;
    if (activate) {
        memset(g->dcm->text, 0, sizeof(g->dcm->text));
        qrtr.client = MDM_QRTR_CLIENT;
        g->bind = data_format(p, r) ? 0 : 0xffffffffu; /* (the format is the modem's, not a client's) */
        qrtr.client = g->client;
        ep[4] = (uint8_t)r->data_iface;
        if (g->bind == 0) {
            int e;
            k = 0;
            {
                /* whose network it is. the first card's says so too. Without it the modem takes the card that
                   carries data, and that can be the second one: the first card's IMS network is then refused
                   (1/14), over Wi-Fi as well. */
                uint32_t error, result, sub = g == &ims_second && second_stands() ? 2 : 1;
                add_tlv32(t, &k, 0x01, sub);
                result = request_outcome(qmi_at(p, QMI_WDS, 0x00af, t, k, 5000, false), &error);
                if (result != 0 || g->said != sub)
                    mdm_say(p, "dcm: the IMS network's client of mux %u is about subscription %u: result %u error %u",
                            mux, sub, result, error);
                g->said = sub;
                k = 0;
            }
            add_tlv(t, &k, 0x10, ep, 8);
            add_tlv(t, &k, 0x11, &mux, 1);
            g->bind = request_outcome(qmi_at(p, QMI_WDS, 0x00a2, t, k, 5000, false), &g->bind_e);
            k = 0;
            add_tlv(t, &k, 0x01, &family, 1);
            g->fam = request_outcome(qmi_at(p, QMI_WDS, 0x004d, t, k, 5000, false), &g->fam_e);
            k = 0;
            add_tlv(t, &k, 0x31, &profile, 1); /* the 3GPP profile the modem's IMS named */
            add_tlv(t, &k, 0x19, &family, 1);
            e = mdm_qmi_request(&qrtr, QMI_WDS, 0x0020, t, k);
            if (e == 0) {
                mdm_qmi_later(&qrtr);
                g->until = ms_now(p) + 15000;
                g->on = true;
                qrtr.client = MDM_QRTR_CLIENT;
                return;
            }
            g->start = request_outcome(e, &g->start_e);
        }
    }
    ims_done(p, g);
}

/* true once: the start that was on its way was answered, or 15 s went by */
static bool ims_wait(const struct mdm_platform *p, struct ims_net *g)
{
    if (!g->on || (!qrtr.later.answered && ms_now(p) < g->until))
        return false;
    g->on = false;
    if (qrtr.later.answered) {
        g->start = qrtr.later.result ? 1 : 0;
        g->start_e = qrtr.later.error;
        if (!qrtr.later.result && qrtr.later.handle)
            g->handle = qrtr.later.handle;
    } else {
        g->start = request_outcome(ETIMEDOUT, &g->start_e);
    }
    memset(&qrtr.later, 0, sizeof(qrtr.later));
    ims_done(p, g);
    return true;
}

/* the modem's IMS gave its network up: ended here, then the modem is told, whatever the end's answer (the
   modem may have ended it itself, as it does when the tunnel over Wi-Fi goes). */
static void ims_close(const struct mdm_platform *p, struct ims_net *g)
{
    uint8_t t[8];
    uint32_t k = 0, stop = 0, stop_e = 0, handle = g->handle;
    int e;

    g->dcm->close = false;
    g->handle = 0;
    if (handle) {
        add_tlv32(t, &k, 0x01, handle);
        qrtr.client = g->client;
        stop = request_outcome(qmi_at(p, QMI_WDS, 0x0021, t, k, 5000, false), &stop_e);
        qrtr.client = MDM_QRTR_CLIENT;
    }
    e = mdm_dcm_closed(g->dcm);
    mdm_say(p, "dcm: the IMS network ended: %s %u/%u; told: %d", handle ? "stop" : "nothing to stop", stop, stop_e, e);
}

/* the network's address, and all of it told to the modem's IMS */
static void ims_done(const struct mdm_platform *p, struct ims_net *g)
{
    uint8_t t[8];
    uint32_t k = 0, n = 0, set, set_e = 0;
    bool activate = g->activate;
    const uint8_t *v;
    int e;

    if (g->dcm->close) /* (given up while its start was on its way: no address is told, the end follows) */
        return;
    qrtr.client = g->client;
    add_tlv32(t, &k, 0x10, 0x100); /* the address only */
    set = request_outcome(qmi_at(p, QMI_WDS, 0x002d, t, k, 5000, false), &set_e);
    if (set == 0 && g->dcm->family != 1 && (v = mdm_qmi_tlv(&qrtr, 0x1e, &n)) && n == 4)
        snprintf_mdm(g->dcm->text, sizeof(g->dcm->text), "%u.%u.%u.%u", v[3], v[2], v[1], v[0]);
    if (set == 0 && g->dcm->family == 1 && (v = mdm_qmi_tlv(&qrtr, 0x25, &n)) &&
        n == 17) /* (the address, its prefix' length) */
        mdm_dcm_ipv6(g->dcm, v);
    mdm_qmi_forget(&qrtr);
    qrtr.client = MDM_QRTR_CLIENT;
    e = mdm_dcm_indicate(g->dcm, activate);
    if (activate)
        mdm_say(p,
                "dcm: the IMS network: mux %u bound %u/%u, family %u %u/%u, start of profile %u %u/%u (handle %s), "
                "settings %u/%u: an address of %u letters after %u ms; told: %d",
                g->mux, g->bind, g->bind_e, g->family, g->fam, g->fam_e, g->profile, g->start, g->start_e,
                g->handle ? "given" : "none", set, set_e, (uint32_t)strlen(g->dcm->text), (uint32_t)(ms_now(p) - g->t0),
                e);
    else
        mdm_say(p,
                "dcm: the IMS network's address asked again: settings result %u error %u, %u letters; indication: %d",
                set, set_e, (uint32_t)strlen(g->dcm->text), e);
}

/* ---- Wi-Fi calling, the first step ----
   How this phone's Android does it (its netmgrd and CnE and their settings, read for behaviour): the modem runs the
   tunnel to the operator itself. This side tells it that Wi-Fi is up (DSD 0x20: the access point, the address, the
   name servers), holds "reverse" links for it (WDS clients bound with the reversed flag to mux 18 and up, told of the
   modem's requests by 0x8d), carries the modem's packets between those links and Wi-Fi, and encrypts with the keys the
   modem hands over (WDS 0x8f), answering each request with 0x90.
   This step: the telling and one reverse link, to see whether the modem asks for it (WDS indication 0x8e). Nothing
   carries the modem's packets on yet, so its request is not answered (0x90 would say the road is there); what it
   sends on the link is counted by kind (mdm_data.c) and dropped. All of it only after a program said the Wi-Fi link
   through the Wi-Fi device: without one, nothing here is sent.
   Layouts: this phone's own libqmiservices.so, read with the table format of Qualcomm's public qmi-framework. 0x20 is what the phone's CnE sends as "WLAN available"; 0x8e is named in
   Qualcomm's public qcom-usb-kernel-drivers. */
static struct mdm_wifi wifi; /* a program's telling, here only until the modem has it */
static uint32_t wifi_state;  /* what the modem was last told: 0 nothing, 1 Wi-Fi is up, 2 it is gone */
static uint32_t rev_state;   /* the reverse link: 0 not set up, 1 bound and listening, 2 the modem refused a step */
static uint32_t rev_asks, rev_said;
static uint64_t rev_at;

static uint32_t rev_bound; /* a bit per reverse client that is bound and listening */
static uint32_t rev_works; /* answers "it works" passed to the modem since Wi-Fi was last told up */
static uint32_t wifi_full; /* Wi-Fi was told up in full (MDM_WIFI_STATION): the modem counts on the program */
static uint64_t pipe_seen; /* when a program last held the pipe, by ms_now() */
static uint32_t pipe_odd;  /* records of the program's that were not understood or not passed on */
#define PIPE_LATER 4u

static struct {
    uint8_t link, n, d[66];
} pipe_later[PIPE_LATER]; /* its requests that came while another one waited */

static uint32_t pipe_later_n;
static uint32_t sys_told;                /* asked to be told when the data systems change */
static uint32_t carry_told, assist_told; /* said that this side carries the packets / picks the systems */
/* the modem's question for the Wi-Fi's quality */
static uint32_t quality_heard;   /* it was told that this side hears the question */
static uint32_t quality_good;    /* the program found the link good enough when it last told Wi-Fi up */
static uint32_t quality_due;     /* a question waits for its answer */
static uint64_t quality_asked;   /* the profiles it asks about, a bit each */
static uint8_t quality_token[8]; /* its token, given back with the answer */
/* (sys_changed, above events_take: the systems changed, said too long to keep: read them) */

static void pdc_forget(void);
static void pdc_ask(const struct mdm_platform *p);

static void wifi_forget(void)
{
    memset(&wifi, 0, sizeof(wifi));
    wifi_state = rev_state = rev_asks = rev_said = sys_told = sys_changed = carry_told = assist_told = 0;
    rev_bound = rev_works = wifi_full = pipe_odd = pipe_later_n = 0;
    quality_heard = quality_good = quality_due = 0;
    quality_asked = 0;
    pdc_forget();
    rev_at = pipe_seen = 0;
}

/* The modem's data systems, from DSD 0x24's answer or its 0x26 said by itself (the layout is public: libqmi's
   Get System Status): the first three in the modem's order of preference as network/technology (network: 0 3GPP,
   2 WLAN; technology: 3 LTE, 5 WLAN, 6 5G, 0 none) and the first's service options. Of the per-access-point list
   (TLV 0x11, layout from this phone's libqmiservices.so) only how many there are and how many have WLAN at all and
   first; their names are not read. */
static void systems_say(const struct mdm_platform *p, const char *how, const uint8_t *b, uint32_t n)
{
    uint32_t k = 0, count = 0, names = 0, any = 0, first = 0, so = 0;
    int s[6] = {-1, -1, -1, -1, -1, -1};
    const uint8_t *v;
    if ((v = tlv_in(b, n, 0x10, &k)) && k >= 1) {
        count = v[0];
        for (uint32_t i = 0; i < count && i < 3 && 1 + 16 * (i + 1) <= k; i++) {
            s[2 * i] = (int)get_le32(v + 1 + 16 * i);
            s[2 * i + 1] = (int)get_le32(v + 5 + 16 * i);
        }
        if (count && k >= 17)
            so = get_le32(v + 9);
    }
    if ((v = tlv_in(b, n, 0x11, &k)) && k >= 1) {
        uint32_t o = 1;
        names = v[0];
        for (uint32_t i = 0; i < names && o < k; i++) {
            uint32_t systems;
            o += 1u + v[o];
            if (o >= k)
                break;
            systems = v[o++];
            if (o + 16 * systems > k)
                break;
            for (uint32_t j = 0; j < systems; j++)
                if (get_le32(v + o + 16 * j) == 2 || get_le32(v + o + 16 * j + 4) == 5) {
                    any++;
                    first += j == 0;
                    break;
                }
            o += 16 * systems;
        }
    }
    mdm_say(
        p,
        "wifi calling: data systems (%s): %u: %d/%d, %d/%d, %d/%d (network/technology, -1 none); first's options %#x; "
        "%u access points, %u with WLAN, %u WLAN first",
        how, count, s[0], s[1], s[2], s[3], s[4], s[5], so, names, any, first);
}

static void systems_look(const struct mdm_platform *p, const char *how)
{
    uint32_t error = 0, result = request_outcome(qmi_at(p, 0x2a, 0x0024, NULL, 0, 3000, false), &error);
    if (result == 0)
        systems_say(p, how, qrtr.reply, qrtr.reply_length);
    else
        mdm_say(p, "wifi calling: data systems (%s): result %u error %u", how, result, error);
    mdm_qmi_forget(&qrtr);
}

/* IMS takes Wi-Fi for its access point only after it heard that the link is good: it asks (DSD 0x3f) and
   gives Wi-Fi up when no answer comes within 10 seconds (from the modem's trace). The question has a bit per
   profile and a token; none asked means that it no longer wants to know. (Its TLV 0x10 can be the operator's code:
   not looked at.) */
static void quality_question(const struct mdm_platform *p, const uint8_t *b, uint32_t n)
{
    uint32_t k = 0, token = 0;
    const uint8_t *v = tlv_in(b, n, 0x01, &k);
    quality_asked = v && k == 8 ? (uint64_t)get_le32(v + 4) << 32 | get_le32(v) : 0;
    memset(quality_token, 0, sizeof(quality_token));
    if ((v = tlv_in(b, n, 0x11, &k)) && k == 8) {
        memcpy(quality_token, v, 8);
        token = 1;
    }
    quality_due = quality_asked != 0 && token;
    mdm_say(p, "wifi calling: the modem asks for the Wi-Fi's quality: profiles 0x%08x%08x, %s token",
            (uint32_t)(quality_asked >> 32), (uint32_t)quality_asked, token ? "with a" : "no");
}

/* A profile's number in the answer, from its bit in the question (the modem's own table: 1-3 are bits 0-2, 4-35 bits
   32-63, 36-42 bits 3-9; other bits have no number: 0). */
static uint32_t quality_profile(uint32_t bit)
{
    return bit < 3 ? bit + 1 : bit < 10 ? bit + 33 : bit >= 32 && bit < 64 ? bit - 28 : 0;
}

/* The answer, once per profile asked: 0 met, 1 not met, as the program measured the link. */
static void quality_answer(const struct mdm_platform *p)
{
    uint32_t good = wifi_state == 1 && quality_good, sent = 0, bad = 0, bad_error = 0, error;
    quality_due = 0;
    for (uint32_t bit = 0; bit < 64; bit++) {
        uint8_t t[25];
        uint32_t k = 0, profile = quality_profile(bit);
        if (!(quality_asked >> bit & 1) || !profile)
            continue;
        add_tlv32(t, &k, 0x01, profile);
        add_tlv32(t, &k, 0x10, good ? 0 : 1);
        add_tlv(t, &k, 0x12, quality_token, 8);
        sent++;
        if (request_outcome(qmi_at(p, 0x2a, 0x0043, t, k, 3000, false), &error) != 0) {
            bad++;
            bad_error = error;
            break; /* (the rest would be refused, or not answered, the same way) */
        }
    }
    mdm_say(p, "wifi calling: the Wi-Fi's quality answered: %s, %u profiles, %u refused (error %u)",
            good ? "met" : "not met", sent, bad, bad_error);
}

/* What this phone's Android also tells the modem when Wi-Fi is up, as its CnE does at start (read from its libcne.so):
   each only when the program that told the link asked for it. */
static void wifi_also(const struct mdm_platform *p, uint32_t also)
{
    static const uint8_t able[8] = {1};
    uint8_t t[16], on = 1;
    uint32_t k = 0, e[2] = {0, 0};
    int r[2] = {-1, -1};
    if (also & MDM_WIFI_SWITCH) {
        add_tlv(t, &k, 0x13, &on, 1);
        r[0] = (int)request_outcome(qmi_at(p, 0x2a, 0x0034, t, k, 3000, false), &e[0]);
    }
    if (also & MDM_WIFI_ABLE) {
        k = 0;
        add_tlv(t, &k, 0x01, able, 8);
        r[1] = (int)request_outcome(qmi_at(p, 0x2a, 0x0053, t, k, 3000, false), &e[1]);
    }
    mdm_say(
        p,
        "wifi calling: also told: the Wi-Fi switch is on: %d/%u; Wi-Fi service capability 1: %d/%u (result/error, -1 not told)",
        r[0], e[0], r[1], e[1]);
}

/* After everything above was told the modem still listed no Wi-Fi among its data systems, though its
   carrier configuration has Wi-Fi calling on. The phone's Android says two more things first, in its radio
   daemon (initializeIWLAN, read for behaviour): that it picks each access point's system itself and wants the modem's
   wishes (DSD 0x65, 0x38), and that it can carry the packets (service 0x49, 0x2b). Told here before "Wi-Fi is up",
   each only when the program asks for it; taken back when the link is told gone. Nothing of it is stored. */
static void wifi_first(const struct mdm_platform *p, uint32_t also)
{
    uint8_t t[8], on = 1;
    uint32_t k = 0, node, port, n = 0, e[3] = {0, 0, 0};
    int r[3] = {-1, -1, -1}, back[2] = {-1, -1};
    const uint8_t *v;
    if (also & (MDM_WIFI_STATION | MDM_WIFI_QUALITY)) {
        add_tlv(t, &k, 0x12, &on, 1);
        r[0] = (int)request_outcome(qmi_at(p, 0x2a, 0x0038, t, k, 3000, false), &e[0]);
        quality_heard = r[0] == 0;
        mdm_say(p, "wifi calling: first told: questions for the Wi-Fi's quality wanted: %d/%u; the link is %s", r[0],
                e[0], also & MDM_WIFI_QUALITY ? "good" : "not good");
        r[0] = -1;
        e[0] = k = 0;
    }
    if (!(also & (MDM_WIFI_CARRY | MDM_WIFI_ASSIST)))
        return;
    if (also & MDM_WIFI_ASSIST) {
        add_tlv32(t, &k, 0x10, 1);
        r[0] = (int)request_outcome(qmi_at(p, 0x2a, 0x0065, t, k, 3000, false), &e[0]);
        if (r[0] == 0 && (v = mdm_qmi_tlv(&qrtr, 0x11, &n)) && n >= 4)
            back[0] = (int)get_le32(v);
        if (r[0] == 0 && (v = mdm_qmi_tlv(&qrtr, 0x12, &n)) && n >= 4)
            back[1] = (int)get_le32(v);
        assist_told = r[0] == 0;
        k = 0;
        add_tlv(t, &k, 0x1e, &on, 1);
        add_tlv(t, &k, 0x1f, &on, 1);
        r[1] = (int)request_outcome(qmi_at(p, 0x2a, 0x0038, t, k, 3000, false), &e[1]);
    }
    if (also & MDM_WIFI_CARRY) {
        if (!mdm_qrtr_find(&qrtr, 0x49, &node, &port)) {
            r[2] = -2;
        } else {
            k = 0;
            add_tlv32(t, &k, 0x10, 0);
            r[2] = (int)request_outcome(qmi_at(p, 0x49, 0x002b, t, k, 3000, false), &e[2]);
            carry_told = r[2] == 0;
        }
    }
    mdm_say(
        p,
        "wifi calling: first told: this side picks the systems: %d/%u (the modem's answer %d, %d); wishes wanted: %d/%u; "
        "it carries the packets: %d/%u (-1 not told, -2 no such service)",
        r[0], e[0], back[0], back[1], r[1], e[1], r[2], e[2]);
}

static void wifi_last(const struct mdm_platform *p)
{
    uint8_t t[8], off = 0;
    uint32_t k = 0, e[3] = {0, 0, 0};
    int r[3] = {-1, -1, -1};
    quality_asked = 0;
    quality_due = quality_good = 0;
    if (quality_heard) {
        add_tlv(t, &k, 0x12, &off, 1);
        r[0] = (int)request_outcome(qmi_at(p, 0x2a, 0x0038, t, k, 3000, false), &e[0]);
        mdm_say(p, "wifi calling: taken back: questions for the Wi-Fi's quality wanted: %d/%u", r[0], e[0]);
        quality_heard = 0;
        r[0] = -1;
        e[0] = k = 0;
    }
    if (!carry_told && !assist_told)
        return;
    if (carry_told) {
        add_tlv32(t, &k, 0x10, 1);
        r[2] = (int)request_outcome(qmi_at(p, 0x49, 0x002b, t, k, 3000, false), &e[2]);
        carry_told = 0;
    }
    if (assist_told) {
        k = 0;
        add_tlv(t, &k, 0x1e, &off, 1);
        add_tlv(t, &k, 0x1f, &off, 1);
        r[1] = (int)request_outcome(qmi_at(p, 0x2a, 0x0038, t, k, 3000, false), &e[1]);
        k = 0;
        add_tlv32(t, &k, 0x10, 0);
        r[0] = (int)request_outcome(qmi_at(p, 0x2a, 0x0065, t, k, 3000, false), &e[0]);
        assist_told = 0;
    }
    mdm_say(
        p,
        "wifi calling: taken back: this side picks the systems: %d/%u; wishes wanted: %d/%u; it carries the packets: "
        "%d/%u (-1 was not told)",
        r[0], e[0], r[1], e[1], r[2], e[2]);
}

/* The modem's wish for its access points' systems (DSD 0x66), and the result of a pick (0x67). Said per access point:
   its name's length (the name is not read), the system wished and the two numbers after it; the layout is from the
   phone's library, the meaning of the numbers is not known yet. */
static void wishes_say(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n)
{
    char line[120];
    uint32_t k = 0, o = 1, count = 0, shown = 0, used = 0;
    const uint8_t *v = tlv_in(b, n, 0x01, &k);
    line[0] = 0;
    if (message == 0x0067) {
        if (v && k >= 9 && 5u + v[4] + 4 <= k)
            mdm_say(p, "wifi calling: a pick's result: %u, for an access point of %u letters, system %u", get_le32(v),
                    v[4], get_le32(v + 5 + v[4]));
        else
            mdm_say(p, "wifi calling: a pick's result came, not understood (%u bytes)", n);
        return;
    }
    if (v && k >= 1) {
        count = v[0];
        for (uint32_t i = 0; i < count && o < k; i++) {
            uint32_t letters = v[o];
            if (o + 1 + letters + 24 > k)
                break;
            if (shown < 5 && used + 28 < sizeof(line)) {
                const uint8_t *x = v + o + 1 + letters;
                used += (uint32_t)snprintf_mdm(line + used, sizeof(line) - used, " %u:%u/%u/%#x", letters, get_le32(x),
                                               get_le32(x + 4), get_le32(x + 8));
                shown++;
            }
            o += 1 + letters + 24;
        }
    }
    mdm_say(p, "wifi calling: the modem's wish, %u access points (letters:system/number/options):%s", count, line);
}

/* TLVs in brief: each one's number, then its value when that is short and under 65536, else its length.
   (A larger value can be an address: not said.) */
static void tlvs_brief(char *line, uint32_t size, const uint8_t *b, uint32_t n)
{
    uint32_t used = 0;
    line[0] = 0;
    for (uint32_t o = 0; o + 3 <= n && used + 16 < size;) {
        uint32_t id = b[o], len = (uint32_t)(b[o + 1] | b[o + 2] << 8), value = 0x10000;
        const uint8_t *v = b + o + 3;
        if (o + 3 + len > n)
            break;
        if (len == 1)
            value = v[0];
        else if (len == 2)
            value = (uint32_t)(v[0] | v[1] << 8);
        else if (len == 4 || (len == 8 && get_le32(v + 4) == 0))
            value = get_le32(v);
        if (value < 0x10000)
            used += (uint32_t)snprintf_mdm(line + used, size - used, " %x=%u", id, value);
        else
            used += (uint32_t)snprintf_mdm(line + used, size - used, " %x[%u]", id, len);
        o += 3 + len;
    }
}

/* what a system program asked of the debug reader */
static uint64_t trace_until; /* a program that is gone leaves the trace stream on for 5 minutes at most */

static bool diag_step(const struct mdm_platform *p)
{
    uint32_t what = p->diag_take && cell.modem ? p->diag_take(p->ctx) : 0;
    if (!what && diag.tracing && ms_now(p) >= trace_until)
        what = MDM_TRACE_OFF;
    if (what >= MDM_TRACE_ON && what <= MDM_TRACE_OFF) {
        static const char *const asks[] = {"on for clients 52 and 89", "sent as it fills", "sent now", "off"};
        if (what == MDM_TRACE_ON)
            trace_until = ms_now(p) + 300000;
        mdm_say(p, "diag: the modem is asked for its trace stream %s: %d", asks[what - MDM_TRACE_ON],
                mdm_diag_trace(&diag, (enum mdm_trace_ask)what));
    }
    if (what == 1 || what == 2)
        mdm_say(p, "diag: the modem is %s for the messages of subsystems 91, 5000 and 5005: %d",
                what == 1 ? "asked" : "no longer asked", mdm_diag_switch(&diag, what == 1));
    if (what == 2 || what == 3)
        mdm_diag_say(&diag);
    return what != 0;
}

static struct mdm_try try_one;

static bool try_step(const struct mdm_platform *p)
{
    char line[2 * 64 + 1];
    uint32_t result, error = 0, node, port, k = 0, used = 0;
    const uint8_t *v;
    if (!p->try_take || !cell.modem || !p->try_take(p->ctx, &try_one))
        return false;
    if (try_one.n > sizeof(try_one.tlvs) || !mdm_try_allowed(try_one.service, try_one.message)) {
        mdm_say(p, "try: %#x/%#06x is not one that may be tried", try_one.service, try_one.message);
    } else if (!mdm_qrtr_find(&qrtr, try_one.service, &node, &port)) {
        mdm_say(p, "try: the modem offers no service %#x", try_one.service);
    } else {
        qrtr.door = true;
        result = request_outcome(
            qmi_at(p, try_one.service, try_one.message, try_one.n ? try_one.tlvs : NULL, try_one.n, 3000, false),
            &error);
        qrtr.door = false;
        tlvs_brief(line, sizeof(line), qrtr.reply, qrtr.reply_length);
        mdm_say(p, "try: %#x/%#06x with %u bytes: result %u error %u; the answer's %u bytes:%s", try_one.service,
                try_one.message, try_one.n, result, error, qrtr.reply_length, line);
        if (try_one.show && try_one.service == 0x2a && (v = mdm_qmi_tlv(&qrtr, try_one.show, &k))) {
            for (uint32_t i = 0; i < k && i < 64; i++) {
                bool name = (v[i] >= '0' && v[i] <= '9') || (v[i] >= 'a' && v[i] <= 'z') ||
                            (v[i] >= 'A' && v[i] <= 'Z') || v[i] == '.' || v[i] == '-' || v[i] == '_';
                used += (uint32_t)(name ? snprintf_mdm(line + used, sizeof(line) - used, "..")
                                        : snprintf_mdm(line + used, sizeof(line) - used, "%02x", v[i]));
            }
            mdm_say(p, "try: TLV %#x of it, %u bytes, the first %u (letters and digits hidden): %s", try_one.show, k,
                    k < 64 ? k : 64, line);
        }
        mdm_qmi_forget(&qrtr);
    }
    memset(line, 0, sizeof(line));
    memset(&try_one, 0, sizeof(try_one));
    return true;
}

/* the numbers of the services the modem offers, for finding one by its number; said when a program asks */
static void services_say(const struct mdm_platform *p)
{
    char line[150];
    uint32_t used = 0, from = 0;
    for (uint32_t i = 0; i < qrtr.servers; i++) {
        used += (uint32_t)snprintf_mdm(line + used, sizeof(line) - used, " %x", qrtr.server[i].service);
        if (used + 6 > sizeof(line) || i + 1 == qrtr.servers) {
            mdm_say(p, "wifi calling: services %u-%u of %u:%s", from + 1, i + 1, qrtr.servers, line);
            used = 0;
            from = i + 1;
        }
    }
}

static bool pipe_held(const struct mdm_platform *p) { return p->pipe_held && p->pipe_held(p->ctx); }

/* all the reverse links this phone's Android holds, each with an IPv4 and an IPv6 client (with one
   link the modem's second pair of interfaces found no free port). A client counts when its bind and its "tell me"
   were taken; the first refusal is said. */
static void rev_setup(const struct mdm_platform *p, struct mdm_result *r)
{
    uint8_t t[24], ep[8] = {3, 0, 0, 0, 0, 0, 0, 0}, one = 1;
    uint32_t bad = 0, bad_at = 0, bad_step = 0, bad_error = 0, families = 0;
    if (!data_format(p, r)) {
        rev_state = 2;
        mdm_say(p, "wifi calling: no reverse links: the data format was not set");
        return;
    }
    ep[4] = (uint8_t)r->data_iface;
    rev_bound = 0;
    for (uint32_t i = 0; i < MDM_REV_PORTS; i++) {
        uint8_t mux = (uint8_t)(MDM_REV_MUX + i / 2), family = i & 1 ? 6 : 4;
        uint32_t k = 0, step[3], error[3] = {0, 0, 0};
        qrtr.client = MDM_QRTR_REV + i;
        add_tlv(t, &k, 0x10, ep, 8);
        add_tlv(t, &k, 0x11, &mux, 1);
        add_tlv(t, &k, 0x12, &one, 1); /* reversed */
        step[0] = request_outcome(qmi_at(p, QMI_WDS, 0x00a2, t, k, 5000, false), &error[0]);
        k = 0;
        add_tlv(t, &k, 0x01, &family, 1);
        step[1] = request_outcome(qmi_at(p, QMI_WDS, 0x004d, t, k, 5000, false), &error[1]);
        k = 0;
        add_tlv(t, &k, 0x01, &one, 1);
        step[2] = request_outcome(qmi_at(p, QMI_WDS, 0x008d, t, k, 5000, false), &error[2]);
        if (step[0] == 0 && step[2] == 0)
            rev_bound |= 1u << i;
        families += step[1] == 0;
        for (uint32_t j = 0; j < 3; j++) {
            if (step[j] && !bad++) {
                bad_at = i;
                bad_step = j;
                bad_error = error[j];
            }
        }
        /* (a modem that does not answer is not asked 20 more times: each wait holds up Windows' own messages) */
        if (step[0] == 0xffffffffu || step[1] == 0xffffffffu || step[2] == 0xffffffffu)
            break;
    }
    qrtr.client = MDM_QRTR_CLIENT;
    rev_state = rev_bound ? 1 : 2;
    mdm_say(
        p,
        "wifi calling: reverse links, mux %u-%u, IPv4 and IPv6 clients: bound 0x%02x of 0x%02x, family taken by %u; "
        "%u steps refused (first: client %u step %u error %u)",
        MDM_REV_MUX, MDM_REV_MUX + MDM_REV_LINKS - 1, rev_bound, (1u << MDM_REV_PORTS) - 1, families, bad, bad_at,
        bad_step, bad_error);
}

/* The Wi-Fi link as a program told it, on to the modem; then the modem's Wi-Fi preference, read. */
static void wifi_tell(const struct mdm_platform *p, struct mdm_result *r)
{
    uint8_t t[3 + 6 + 3 * 7 + 3 + 33 + 2 * 7 + 4], name[33], one = 1;
    uint32_t k = 0, node, port, result, error = 0, n = 0, servers = (wifi.dns[0] != 0) + (wifi.dns[1] != 0), full = 0;
    uint32_t state = wifi.state, kind = mdm_address_kind(wifi.address), letters = wifi.ssid_n, also = wifi.also;
    int preference = -1;
    const uint8_t *v;
    if (!mdm_qrtr_find(&qrtr, 0x2a, &node, &port)) {
        mdm_say(p, "wifi calling: the Wi-Fi link was told, but the modem offers no data system determination");
        memset(&wifi, 0, sizeof(wifi));
        return;
    }
    if (state == 1) {
        if (rev_state == 0)
            rev_setup(p, r);
        wifi_first(p, also);
        quality_good = (also & MDM_WIFI_QUALITY) != 0;
        quality_due = quality_asked != 0; /* (told again: a question that still stands is answered anew) */
        add_tlv(t, &k, 0x01, wifi.ap, 6);
        add_tlv32(t, &k, 0x10, wifi.address);
        if (wifi.dns[0])
            add_tlv32(t, &k, 0x13, wifi.dns[0]);
        if (wifi.dns[1])
            add_tlv32(t, &k, 0x14, wifi.dns[1]);
        if (letters && letters <= 32) {
            name[0] = (uint8_t)letters;
            memcpy(name + 1, wifi.ssid, letters);
            add_tlv(t, &k, 0x1b, name, 1 + letters);
        }
        /* in full only while a program holds the pipe: with these the modem starts toward the
           operator's gateway and wants its packets carried */
        full = (also & MDM_WIFI_STATION) && pipe_held(p) && rev_state == 1;
        if (full) {
            add_tlv32(t, &k, 0x1f, 2);     /* associated as a station */
            add_tlv32(t, &k, 0x21, 2);     /* connected */
            add_tlv(t, &k, 0x24, &one, 1); /* the default route */
        }
        result = request_outcome(qmi_at(p, 0x2a, 0x0020, t, k, 5000, false), &error);
        mdm_say(
            p,
            "wifi calling: the modem told that Wi-Fi is up: result %u error %u (address kind %u, %u name servers, a name "
            "of %u letters)",
            result, error, kind, servers, letters);
        mdm_say(p, "wifi calling: that was told %s",
                full                      ? "in full: a station, connected, the default route"
                : also & MDM_WIFI_STATION ? "not in full: no program holds the pipe, or no reverse link"
                                          : "not in full: not asked");
        if (result == 0) {
            wifi_full = full;
            rev_works = 0;
            pipe_seen = ms_now(p);
        }
        if (result == 0 && also)
            wifi_also(p, also);
    } else if (state == 2) {
        result = request_outcome(qmi_at(p, 0x2a, 0x0021, NULL, 0, 5000, false), &error);
        mdm_say(p, "wifi calling: the modem told that Wi-Fi is gone: result %u error %u", result, error);
        wifi_last(p);
        wifi_full = 0;
    } else {
        result = 1; /* (state 3: nothing was told) */
    }
    memset(t, 0, sizeof(t));
    memset(name, 0, sizeof(name));
    memset(&wifi, 0, sizeof(wifi));
    if (result == 0)
        wifi_state = state;
    if (!sys_told) {
        static const uint8_t change[4] = {0x11, 1, 0, 1};
        result = request_outcome(qmi_at(p, 0x2a, 0x0025, change, sizeof(change), 3000, false), &error);
        sys_told = result == 0;
        mdm_say(p, "wifi calling: asked to be told when the data systems change: result %u error %u", result, error);
    }
    systems_look(p, "asked");
    pdc_ask(p);
    if (state == 3) {
        mdm_say(
            p,
            "wifi calling: now: told %u (1 up, 2 gone; in full %u), reverse clients 0x%02x, %u requests, %u answers "
            "\"it works\", the pipe %s, %u odd records, %u changes lost",
            wifi_state, wifi_full, rev_bound, rev_asks, rev_works, pipe_held(p) ? "held" : "not held", pipe_odd,
            qrtr.event_dropped);
        mdm_say(p, "wifi calling: now: packets from the modem %u (%u carried, %u dropped), to it %u (%u dropped)",
                data.rev_packets, data.rev_carried, data.rev_dropped, data.rev_back, data.rev_back_dropped);
        services_say(p);
    }
    result = request_outcome(qmi_at(p, 0x2a, 0x0023, NULL, 0, 3000, false), &error);
    if (result == 0 && (v = mdm_qmi_tlv(&qrtr, 0x10, &n)) && n >= 4)
        preference = (int)get_le32(v);
    mdm_say(p, "wifi calling: the modem's Wi-Fi preference: result %u error %u, value %d (-1 not said)", result, error,
            preference);
    rev_at = ms_now(p) + 15000;
}

/* What the modem says by itself to a reverse client. WDS 0x8e: it asks for a reverse link or gives one up: said here
   are its status and the technology it is for (0x8020 the modem's own use of the Wi-Fi link, 0x8021 the tunnel), as
   numbers; of the addresses only whether one came. the whole of it goes to the program that holds the pipe,
   which answers when its side is ready; with nobody there it is not answered. */
static void rev_event(const struct mdm_platform *p, uint32_t client, uint16_t message, const uint8_t *b, uint32_t n)
{
    static uint8_t record[2 + MDM_QMI_EVENT];
    uint32_t k = 0, status = ~0u, technology = 0xffff;
    int shared = -1;
    const uint8_t *v;
    bool four, six, handed;
    record[0] = (uint8_t)message;
    record[1] = (uint8_t)(message >> 8);
    memcpy(record + 2, b, n);
    handed = p->pipe_give && p->pipe_give(p->ctx, MDM_PIPE_QMI, (uint8_t)client, record, 2 + n);
    memset(record, 0, sizeof(record));
    if (message != 0x008e) {
        mdm_say(p, "wifi calling: reverse client %u was told 0x%04x by the modem (%u bytes): %s", client, message, n,
                handed ? "handed to the program" : "nobody holds the pipe");
        return;
    }
    if ((v = tlv_in(b, n, 0x01, &k)) && k >= 4)
        status = get_le32(v);
    if ((v = tlv_in(b, n, 0x10, &k)) && k >= 2)
        technology = (uint32_t)(v[0] | v[1] << 8);
    if ((v = tlv_in(b, n, 0x11, &k)) && k >= 1)
        shared = v[0];
    four = tlv_in(b, n, 0x12, &k) != NULL;
    six = tlv_in(b, n, 0x14, &k) != NULL;
    rev_asks++;
    mdm_say(
        p,
        "wifi calling: reverse link request %u, client %u (mux %u, IPv%u): status %u, technology 0x%04x, shared %d, "
        "IPv4 %s, IPv6 %s; %s",
        rev_asks, client, MDM_REV_MUX + client / 2, client & 1 ? 6 : 4, status, technology, shared,
        four ? "given" : "none", six ? "given" : "none",
        handed ? "handed to the program" : "nobody holds the pipe: not answered");
}

/* A request of the program's for a reverse client: its answer to the modem's request (WDS 0x90) or the
   read of the tunnel's keys (0x8f). Passed on only while that program holds the pipe: it is the one that carries the
   packets. The answer goes back to it whole; of the keys nothing is said or kept here. */
static void rev_request(const struct mdm_platform *p, uint32_t client, uint16_t message, const uint8_t *t, uint32_t n)
{
    static uint8_t record[MDM_PIPE_BYTES];
    uint32_t result, error = 0, back;
    bool handed;
    int e;
    if (client >= MDM_REV_PORTS || !(rev_bound >> client & 1) || (message != 0x008f && message != 0x0090) ||
        !pipe_held(p)) {
        pipe_odd++;
        mdm_say(p, "wifi calling: the program's request 0x%04x for reverse client %u is not passed on", message,
                client);
        return;
    }
    qrtr.client = MDM_QRTR_REV + client;
    qrtr.carry = true;
    e = qmi_at(p, QMI_WDS, message, n ? t : NULL, n, 3000, false);
    qrtr.carry = false;
    qrtr.client = MDM_QRTR_CLIENT;
    result = request_outcome(e, &error);
    back = e || qrtr.reply_length > sizeof(record) - 4 ? 0 : qrtr.reply_length;
    record[0] = (uint8_t)message;
    record[1] = (uint8_t)(message >> 8);
    record[2] = e ? 1 : 0;
    record[3] = 0;
    memcpy(record + 4, qrtr.reply, back);
    handed = p->pipe_give(p->ctx, MDM_PIPE_ANSWER, (uint8_t)client, record, 4 + back);
    memset(record, 0, sizeof(record));
    mdm_qmi_forget(&qrtr);
    if (message == 0x0090) {
        bool works = n >= 4 && t[3] == 1;
        if (result == 0 && works)
            rev_works++;
        mdm_say(p, "wifi calling: reverse client %u: the program's answer to the modem, \"it %s\": result %u error %u",
                client, works ? "works" : "does not work", result, error);
    } else {
        mdm_say(
            p,
            "wifi calling: reverse client %u: the tunnel's keys asked for the program: result %u error %u, %u bytes, %s",
            client, result, error, back, handed ? "handed over" : "not taken");
    }
}

static bool pipe_packet(uint8_t kind, uint8_t link)
{
    return kind == MDM_PIPE_PACKET && link >= MDM_REV_MUX && link < MDM_REV_MUX + MDM_REV_LINKS &&
           (rev_bound >> ((link - MDM_REV_MUX) * 2u) & 3u);
}

/* While the modem has not answered yet, the network's packets still go to it: over Wi-Fi
   its answer to a message sent (WMS 0x20) waits for the network's, which comes through the program. The program's own
   requests to the modem are kept for pipe_step(): one request is asked at a time. */
static void pipe_meanwhile(const struct mdm_platform *p)
{
    static uint8_t packet[MDM_PIPE_BYTES];
    uint8_t kind = 0, link = 0;
    uint32_t n = 0;
    if (!p->pipe_take || !cell.modem)
        return;
    for (unsigned i = 0;
         i < 64 && pipe_later_n < PIPE_LATER && p->pipe_take(p->ctx, &kind, &link, packet, sizeof(packet), &n); i++) {
        if (pipe_packet(kind, link)) {
            mdm_rev_send(&data, link, packet, n);
        } else if (kind == MDM_PIPE_QMI && n >= 2 && n <= sizeof(pipe_later[0].d)) {
            pipe_later[pipe_later_n].link = link;
            pipe_later[pipe_later_n].n = (uint8_t)n;
            memcpy(pipe_later[pipe_later_n++].d, packet, n);
        } else {
            pipe_odd++;
        }
        memset(packet, 0, n);
    }
}

/* what the program that holds the pipe wrote since the last time (64 records at most a turn) */
static bool pipe_step(const struct mdm_platform *p)
{
    static uint8_t record[MDM_PIPE_BYTES];
    uint8_t kind = 0, link = 0;
    uint32_t n = 0;
    bool any = false;
    if (!p->pipe_take || !cell.modem)
        return false;
    for (unsigned i = 0; i < 64; i++) {
        if (pipe_later_n) { /* (they came before what is still in the pipe) */
            link = pipe_later[0].link;
            n = pipe_later[0].n;
            memcpy(record, pipe_later[0].d, n);
            pipe_later_n--;
            for (unsigned k = 0; k < pipe_later_n; k++)
                pipe_later[k] = pipe_later[k + 1];
            kind = MDM_PIPE_QMI;
        } else if (!p->pipe_take(p->ctx, &kind, &link, record, sizeof(record), &n)) {
            break;
        }
        any = true;
        if (pipe_packet(kind, link))
            mdm_rev_send(&data, link, record, n);
        else if (kind == MDM_PIPE_QMI && n >= 2 && n - 2 <= 64)
            rev_request(p, link, (uint16_t)(record[0] | record[1] << 8), record + 2, n - 2);
        else
            pipe_odd++;
    }
    memset(record, 0, sizeof(record));
    return any;
}

/* a packet the modem sent on a reverse link, for the program that carries them; false: nobody took it */
static bool rev_deliver(void *ctx, uint8_t mux, const uint8_t *packet, uint32_t n)
{
    const struct mdm_platform *p = ctx;
    return p && p->pipe_give && p->pipe_give(p->ctx, MDM_PIPE_PACKET, mux, packet, n);
}

/* The modem was told Wi-Fi is up in full and counts on the program that carries its packets. When that
   program has been away for 10 s the modem is told that Wi-Fi is gone: it must not keep a tunnel nobody carries. */
static bool pipe_watch(const struct mdm_platform *p)
{
    uint32_t result, error = 0;
    if (wifi_state != 1 || !wifi_full)
        return false;
    if (pipe_held(p)) {
        pipe_seen = ms_now(p);
        return false;
    }
    if (ms_now(p) < pipe_seen + 10000)
        return false;
    result = request_outcome(qmi_at(p, 0x2a, 0x0021, NULL, 0, 5000, false), &error);
    mdm_say(p,
            "wifi calling: the program that carries the packets is gone: the modem told that Wi-Fi is gone: result %u "
            "error %u",
            result, error);
    wifi_last(p);
    wifi_full = 0;
    wifi_state = 2;
    return true;
}

/* Which carrier configuration the modem runs, asked when a program tells or asks about Wi-Fi (PDC; the layout
   is public: libqmi's Get Selected Config and Get Config Info; both answer by an indication). Said: the active one's
   size and version, enough to find its file in the firmware, and whether another waits to be activated. Its
   description, a carrier's name, is not read. Nothing is selected or activated. */
static uint8_t pdc_id[124];
static uint32_t pdc_id_n,
    pdc_step; /* 0 idle; 1 the selection asked; 2 the active id is here; 3 its information asked */

static void pdc_forget(void)
{
    memset(pdc_id, 0, sizeof(pdc_id));
    pdc_id_n = pdc_step = 0;
}

static void pdc_ask(const struct mdm_platform *p)
{
    uint8_t t[7];
    uint32_t k = 0, node, port, result, error = 0;
    if (!mdm_qrtr_find(&qrtr, 0x24, &node, &port)) {
        mdm_say(p, "carrier config: the modem offers no configuration service");
        return;
    }
    add_tlv32(t, &k, 0x01, 1);
    result = request_outcome(qmi_at(p, 0x24, 0x0022, t, k, 3000, false), &error);
    pdc_step = result == 0 ? 1 : 0;
    if (result)
        mdm_say(p, "carrier config: the selection asked: result %u error %u", result, error);
}

static void pdc_said(const struct mdm_platform *p, uint16_t message, const uint8_t *b, uint32_t n)
{
    uint32_t k = 0, error = 0xffff;
    const uint8_t *v;
    if ((v = tlv_in(b, n, 0x01, &k)) && k >= 2)
        error = (uint32_t)(v[0] | v[1] << 8);
    if (message == 0x0022) {
        uint32_t pending = 0;
        pdc_id_n = 0;
        if ((v = tlv_in(b, n, 0x11, &k)) && k >= 1 && v[0] <= sizeof(pdc_id) && 1u + v[0] <= k) {
            pdc_id_n = v[0];
            memcpy(pdc_id, v + 1, pdc_id_n);
        }
        if ((v = tlv_in(b, n, 0x12, &k)) && k >= 1)
            pending = v[0];
        mdm_say(
            p,
            "carrier config: selected: error %u; the active one's id has %u bytes, one waiting to be activated %u bytes "
            "(0: none)",
            error, pdc_id_n, pending);
        pdc_step = pdc_id_n ? 2 : 0;
    } else if (message == 0x0028) {
        uint32_t size = 0, version = 0, letters = 0;
        if ((v = tlv_in(b, n, 0x11, &k)) && k >= 4)
            size = get_le32(v);
        if ((v = tlv_in(b, n, 0x12, &k)) && k >= 1)
            letters = v[0];
        if ((v = tlv_in(b, n, 0x13, &k)) && k >= 4)
            version = get_le32(v);
        mdm_say(p, "carrier config: the active one: error %u, %u bytes, version %#x, a description of %u letters",
                error, size, version, letters);
        pdc_step = 0;
    }
}

static bool pdc_next(const struct mdm_platform *p)
{
    uint8_t t[3 + 5 + sizeof(pdc_id) + 7], one[5 + sizeof(pdc_id)] = {1, 0, 0, 0};
    uint32_t k = 0, result, error = 0;
    if (pdc_step != 2)
        return false;
    one[4] = (uint8_t)pdc_id_n;
    memcpy(one + 5, pdc_id, pdc_id_n);
    add_tlv(t, &k, 0x01, one, 5 + pdc_id_n);
    add_tlv32(t, &k, 0x10, 1);
    result = request_outcome(qmi_at(p, 0x24, 0x0028, t, k, 3000, false), &error);
    pdc_step = result == 0 ? 3 : 0;
    if (result)
        mdm_say(p, "carrier config: the active one's information asked: result %u error %u", result, error);
    return true;
}

static bool wifi_step(const struct mdm_platform *p, struct mdm_result *r)
{
    if (p->wifi_take && cell.modem && p->wifi_take(p->ctx, &wifi)) {
        wifi_tell(p, r);
        return true;
    }
    if (quality_due) {
        quality_answer(p);
        return true;
    }
    if (sys_changed) {
        sys_changed = 0;
        systems_look(p, "after a change");
        return true;
    }
    if (pdc_next(p))
        return true;
    if (wifi_state == 1 && ms_now(p) >= rev_at) {
        rev_at = ms_now(p) + 15000;
        if (data.rev_packets != rev_said) {
            rev_said = data.rev_packets;
            mdm_say(
                p,
                "wifi calling: reverse links: %u packets from the modem (%u bytes): %u name server, %u key exchange, %u "
                "port 4500, %u other; %u carried, %u dropped; %u back",
                data.rev_packets, (uint32_t)data.rev_bytes, data.rev_kind[0], data.rev_kind[1], data.rev_kind[2],
                data.rev_kind[3], data.rev_carried, data.rev_dropped, data.rev_back);
        }
    }
    return false;
}

static int connect_session(const struct mdm_connect *c)
{
    const struct mdm_platform *p = run.p;
    struct mdm_result *r = run.r;
    uint8_t t[300], ep[8] = {3, 0, 0, 0, 0, 0, 0, 0}; /* endpoint type 3: PCIe */
    uint8_t mux = MDM_DATA_MUX, four = 4;
    uint32_t k, n = 0;
    const uint8_t *v;
    uint64_t t0 = ms_now(p);
    int e = 0;
    uint32_t second = data_port == MDM_QRTR_SECOND;

    cell.nw_error = 0;
    if (!data_format(p, r))
        return EIO;
    ep[4] = (uint8_t)r->data_iface;

    qrtr.client = data_port;
    if (!data_bound[second]) {
        k = 0;
        add_tlv(t, &k, 0x10, ep, 8);
        add_tlv(t, &k, 0x11, &mux, 1);
        e = qmi_at(p, QMI_WDS, 0x00a2, t, k, 5000, false);
        r->bind_result = request_outcome(e, &r->bind_error);
        k = 0;
        add_tlv(t, &k, 0x01, &four, 1);
        e = qmi_at(p, QMI_WDS, 0x004d, t, k, 5000, false);
        r->family_result = request_outcome(e, &r->family_error);
        data_bound[second] = r->bind_result == 0 && r->family_result == 0; /* (once: they stay for our client) */
        mdm_say(p, "data: WDS bind mux %u: result %u error %u; IP family 4: result %u error %u", mux, r->bind_result,
                r->bind_error, r->family_result, r->family_error);
    }

    k = 0;
    if (c->apn[0])
        add_tlv(t, &k, 0x14, c->apn, (uint32_t)strlen(c->apn));
    if (c->auth && (c->user[0] || c->password[0])) {
        uint8_t how = c->auth == 1 ? 1 : 2; /* PAP, CHAP */
        add_tlv(t, &k, 0x16, &how, 1);
        if (c->user[0])
            add_tlv(t, &k, 0x17, c->user, (uint32_t)strlen(c->user));
        if (c->password[0])
            add_tlv(t, &k, 0x18, c->password, (uint32_t)strlen(c->password));
    }
    add_tlv(t, &k, 0x19, &four, 1); /* IP family preference: IPv4 */
    e = qmi_at(p, QMI_WDS, 0x0020, t, k, 30000, false);
    memset(t, 0, sizeof(t));
    r->start_tries++;
    r->start_result = request_outcome(e, &r->start_error);
    r->end_reason = r->end_type = r->end_verbose = 0;
    if (r->start_result == 0)
        data_handle = reply_tlv32(0x01);
    if (r->start_result == 1 && (v = mdm_qmi_tlv(&qrtr, 0x10, &n)) && n >= 2)
        r->end_reason = (uint32_t)v[0] | (uint32_t)v[1] << 8;
    if (r->start_result == 1 && (v = mdm_qmi_tlv(&qrtr, 0x11, &n)) && n >= 4) {
        r->end_type = (uint32_t)v[0] | (uint32_t)v[1] << 8;
        r->end_verbose = (uint32_t)v[2] | (uint32_t)v[3] << 8;
    }
    mdm_say(p,
            "data: WDS start network asked by Windows (%u so far), %s access point name: result %u error %u, handle "
            "%s, end reason %u, verbose %u/%u",
            r->start_tries, c->apn[0] ? "with an" : "without", r->start_result, r->start_error,
            data_handle ? "given" : "none", r->end_reason, r->end_type, r->end_verbose);
    if (!data_handle) {
        cell.nw_error = r->end_type == 6 ? r->end_verbose : 0; /* type 6: the cause as the 3GPP network gave it */
        return EIO;
    }

    k = 0;
    add_tlv32(t, &k, 0x10, 0xa310); /* DNS, address, gateway, MTU, family */
    e = qmi_at(p, QMI_WDS, 0x002d, t, k, 5000, false);
    r->settings_result = request_outcome(e, &r->settings_error);
    if (r->settings_result == 0) {
        data.address = reply_tlv32(0x1e);
        data.gateway = reply_tlv32(0x20);
        data.mask = reply_tlv32(0x21);
        data.dns[0] = reply_tlv32(0x15);
        data.dns[1] = reply_tlv32(0x16);
        data.mtu = reply_tlv32(0x29);
    }
    mdm_qmi_forget(&qrtr);
    r->address_kind = mdm_address_kind(data.address);
    r->dns_servers = (data.dns[0] != 0) + (data.dns[1] != 0);
    r->mtu = data.mtu;
    r->data_ms = (uint32_t)(ms_now(p) - t0) | 1u;
    mdm_say(p,
            "data: settings result %u error %u; the session is %s after %u ms: IPv4 address of kind %u (1 private, "
            "2 carrier NAT, 3 192.0.0.x, 4 other), %u DNS servers, MTU %u",
            r->settings_result, r->settings_error, data.address ? "UP" : "not up", r->data_ms, r->address_kind,
            r->dns_servers, r->mtu);
    if (!data.address) {
        session_down(p, r, false);
        return EIO;
    }
    cell.address = data.address;
    cell.gateway = data.gateway;
    cell.mask = data.mask;
    cell.dns[0] = data.dns[0];
    cell.dns[1] = data.dns[1];
    cell.mtu = data.mtu > 1500 || data.mtu < 576 ? 1500 : data.mtu; /* (the adapter's packets are 1500 bytes at most) */
    cell.activation = MDM_ACT_ACTIVATED;
    data.up = true;
    data.deliver = deliver_to_windows;
    if (host) {
        net.link = 1;
        host->net_link(host->ctx, true);
    }
    return 0;
}

static int op_connect(void *ctx, const struct mdm_connect *c)
{
    int e;
    (void)ctx;
    if (cell.activation == MDM_ACT_ACTIVATED && data_port != card_port())
        session_down(run.p, run.r, false);
    data_port = card_port();
    data_sub_at = 0;
    data_card(run.p);
    e = connect_session(c);
    if (e && run.r->end_type == 3 && run.r->end_verbose == 2001)
        data_sub = 0; /* ("no service": read again before the next try) */
    qrtr.client = MDM_QRTR_CLIENT;
    return e;
}

static int op_disconnect(void *ctx)
{
    (void)ctx;
    run.r->stop_result = 0xffffffffu;
    session_down(run.p, run.r, false);
    return run.r->stop_result == 0 ? 0 : EIO;
}

/* Before an answer: what it is about, read again, unless that was done less than half a second ago. */
static void op_refresh(void *ctx, unsigned what)
{
    const struct mdm_platform *p = run.p;
    struct mdm_result *r = run.r;
    (void)ctx;
    if (what >= sizeof(fresh) / sizeof(fresh[0]) || ms_now(p) < fresh[what])
        return;
    /* Windows is answered with what the last look said (2 to 5 s ago), and the next look comes at once: a
       change is told by itself (mdm_mbim_notify). Asked of the modem while Windows waits: only what was never read. */
    if (what != MDM_REFRESH_COUNTS && !(what == MDM_REFRESH_HOME && !cell.home_id[0]) &&
        !(what == MDM_REFRESH_PROFILE && !cell.profile)) {
        if (what != MDM_REFRESH_PROFILE && poll_at > ms_now(p))
            poll_at = ms_now(p);
        fresh[what] = ms_now(p) + 500;
        return;
    }
    qrtr.client = card_port();
    switch (what) {
    case MDM_REFRESH_HOME:
        read_home_network(p, r);
        break;
    case MDM_REFRESH_PROFILE:
        read_default_profile(p, r);
        break;
    default: /* MDM_REFRESH_COUNTS */
        cell.in_octets = data.bytes_from_modem;
        cell.in_packets = data.from_modem;
        cell.in_discards = data.dropped_in;
        cell.out_octets = data.bytes_to_modem;
        cell.out_packets = data.to_modem;
        cell.out_discards = data.dropped_out;
        break;
    }
    qrtr.client = MDM_QRTR_CLIENT;
    fresh[what] = ms_now(p) + 500;
}

/* Windows chose the slot (Settings, "use this SIM for cellular data"): not in a call; the session ends first */
static int op_slot(void *ctx, uint32_t slot)
{
    (void)ctx;
    if (phone.calls)
        return EBUSY;
    mdm_say(run.p, "uim: Windows chose slot %u (in use: %u)", slot, cell.slot);
    slot_want = cell.slot_kept = slot;
    choices_keep(run.p);
    data_sub_at = 0; /* (data follows at the next look) */
    slot_auto = 0;
    if (slot != cell.slot) {
        if (cell.activation == MDM_ACT_ACTIVATED)
            session_down(run.p, run.r, false);
        read_card_status(run.p, run.r);
        ready_state(run.r);
        poll_at = ms_now(run.p);
    }
    return 0;
}

static const struct mdm_mbim_ops cell_ops = {NULL,       op_radio,    op_connect, op_disconnect,
                                             op_refresh, op_sms_send, op_slot};

/* the second interface. Its switch off: it shows nothing; the modem's radio is the first one's switch and airplane
   mode's. Data over it is not offered: never reached while it says "detached". */
static int other_radio(void *ctx, bool on)
{
    (void)ctx;
    if (more.off != !on)
        mdm_say(run.p, "other card: Windows' switch of its interface is %s", on ? "on" : "off");
    more.off = !on;
    other.data_off = more.off || cell.data_off;
    if (other.data_off)
        windows_sees_off(&other);
    poll_at = 0;
    return 0;
}

static int other_connect(void *ctx, const struct mdm_connect *c)
{
    (void)ctx;
    (void)c;
    return ENODEV;
}

static int other_disconnect(void *ctx)
{
    (void)ctx;
    return 0;
}

static void other_refresh(void *ctx, unsigned what)
{
    (void)ctx;
    if (what == MDM_REFRESH_COUNTS || what == MDM_REFRESH_PROFILE || ms_now(run.p) < more.fresh)
        return;
    if (poll_at > ms_now(run.p))
        poll_at = ms_now(run.p);
    more.fresh = ms_now(run.p) + 500;
}

static int other_one_slot(void *ctx, uint32_t slot)
{
    (void)ctx;
    (void)slot;
    return 0;
}
static const struct mdm_mbim_ops other_ops = {NULL,          other_radio, other_connect, other_disconnect,
                                              other_refresh, NULL,        other_one_slot};

static void other_start(void)
{
    bool off = more.off; /* (Windows' word, over a restart of the modem) */
    memset(&other, 0, sizeof(other));
    memset(&more, 0, sizeof(more));
    more.off = off;
    other.rssi = 99;
    other.nr_rsrp = MDM_RSRP_UNKNOWN;
    other.nr_snr = MDM_SNR_UNKNOWN;
    other.profile = true; /* (none is stored for it: an empty one) */
    mdm_mbim_init(&mbim_other, &other, &other_ops);
    mbim_other.other = true;
}

/* Windows' MBIM messages since the last time, answered; then what changed and Windows has not been told. */
static bool mbim_poll(const struct mdm_platform *p, struct mdm_result *r)
{
    static uint8_t message[MDM_MBIM_MESSAGE], answer[MDM_MBIM_MESSAGE];
    bool any = false;
    uint32_t n, k, *said;
    for (uint32_t w = 0; w < 2; w++) {
        struct mdm_mbim *m = windows[w].m;
        if (!window_there(p, w))
            continue;
        for (unsigned i = 0; i < 8; i++) {
            if ((n = windows[w].held_n) != 0) {
                memcpy(message, windows[w].held, n);
                memset(windows[w].held, 0, n);
                windows[w].held_n = 0;
            } else if ((n = window_take(p, w, message, sizeof(message))) == 0) {
                break;
            }
            any = true;
            r->mbim_in++;
            k = mdm_mbim_in(m, message, n, answer, sizeof(answer));
            if (k) {
                window_give(p, w, answer, k);
                r->mbim_out++;
            }
        }
        while ((k = mdm_mbim_notify(m, answer, sizeof(answer))) != 0) {
            any = true;
            window_give(p, w, answer, k);
            r->mbim_out++;
        }
        /* each kind of command and its answer, once (service a289cc33 is Basic Connect; status 0 done, 9 not offered) */
        said = &windows[w].said;
        if (*said > m->seen_n)
            *said = 0;
        for (; *said < m->seen_n; (*said)++)
            mdm_say(p, "mbim%s: service %08x command %u %s: status %u", w ? " (the other card's)" : "",
                    m->seen[*said].service, m->seen[*said].cid, m->seen[*said].set ? "set" : "query",
                    m->seen[*said].status);
    }
    if (any) {
        /* (they carried identifiers, or what Windows gave for an access point) */
        memset(message, 0, sizeof(message));
        memset(answer, 0, sizeof(answer));
    }
    return any;
}

void mdm_idle(struct mdm_result *r, const struct mdm_platform *p)
{
    memset(&cell, 0, sizeof(cell)); /* no modem: Windows' OPEN is refused */
    mdm_mbim_init(&mbim, &cell, &cell_ops);
    other_start();
    while (!p->stopping(p->ctx)) {
        if (mbim_poll(p, r)) {
            mbim_fill(r);
            p->report(p->ctx, r);
        }
        p->sleep_us(p->ctx, 20000);
    }
}

static void copy_string(const struct mdm_platform *p, uint16_t message, char *out, uint32_t size)
{
    uint32_t n = 0;
    const uint8_t *v;
    uint16_t error;
    int e = send_dms_request(p, message, NULL, 0, 3000);
    out[0] = 0;
    if (e || mdm_qmi_result(&qrtr, &error) != 0 || !(v = mdm_qmi_tlv(&qrtr, 1, &n))) {
        mdm_say(p, "dms %#x: no answer (%d)", message, e);
        return;
    }
    for (uint32_t i = 0; i < n && i + 1 < size; i++)
        out[i] = v[i] >= 0x20 && v[i] < 0x7f ? (char)v[i] : '?';
    out[n < size ? n : size - 1] = 0;
    mdm_say(p, "dms %#x: \"%s\"", message, out);
}

static void fill_host_config(struct hk_mhi_config *c, const struct mdm_platform *p, const uint8_t *sbl,
                             uint32_t sbl_size)
{
    static const struct {
        uint32_t ul, ul_ring, dl_ring, elements, burst;
    } pairs[] = {
        {0, 2, 2, 16, 0},           /* LOOPBACK */
        {10, 1, 1, 16, 0},          /* EFS */
        {20, 2, 2, 64, 0},          /* IPCR (QRTR) */
        {100, 7, 8, 64, 3},         /* IP_HW0, the hardware channels: event rings 7 and 8, doorbell mode 3 */
        {MDM_DIAG_UL, 1, 3, 16, 0}, /* DIAG, rings as the XNU path; open and silent until a system program asks */
    };

    /* the device tree's 17 event rings: elements, moderation, another client's. The device tree gives nine of
       them a message of their own; Windows gives this device one, and the modem adds the ring's number to it without
       looking at how many it has, which would be another device's interrupt: so all of them use number 0. */
    static const struct {
        uint32_t elements, intmod;
        bool offload;
    } rings[17] = {
        {32, 0, false}, {256, 0, false},  {256, 0, false},  {256, 0, false},  {512, 5, true},   {512, 5, true},
        {64, 0, false}, {1024, 5, false}, {2048, 5, false}, {0, 0, true},     {1024, 5, false}, {0, 0, true},
        {0, 0, true},   {0, 0, true},     {0, 0, true},     {1024, 1, false}, {1024, 0, false},
    };

    memset(c, 0, sizeof(*c));
    c->max_channels = 300;
    c->timeout_ms = 3000;
    c->buffer_length = PACKET;
    c->channels[c->channel_count++] =
        (struct hk_mhi_channel_config){.number = 2, .elements = 32, .event_ring = 1, .ee_mask = 1u << 1};
    c->channels[c->channel_count++] = (struct hk_mhi_channel_config){
        .number = 3, .elements = 32, .event_ring = 1, .inbound = true, .ee_mask = 1u << 1};
    for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        c->channels[c->channel_count++] = (struct hk_mhi_channel_config){.number = pairs[i].ul,
                                                                         .elements = pairs[i].elements,
                                                                         .event_ring = pairs[i].ul_ring,
                                                                         .ee_mask = 1u << 2,
                                                                         .burst = pairs[i].burst};
        c->channels[c->channel_count++] = (struct hk_mhi_channel_config){.number = pairs[i].ul + 1,
                                                                         .elements = pairs[i].elements,
                                                                         .event_ring = pairs[i].dl_ring,
                                                                         .inbound = true,
                                                                         .ee_mask = 1u << 2,
                                                                         .burst = pairs[i].burst};
    }
    c->event_count = 17;
    c->hw_event_rings = 10;
    for (unsigned e = 0; e < 17; e++)
        c->events[e] = (struct hk_mhi_event_config){.elements = rings[e].elements,
                                                    .vector = 0,
                                                    .moderation_ms = rings[e].intmod,
                                                    .control = e == 0,
                                                    .offload = rings[e].offload};
    c->image = sbl;
    c->image_length = sbl_size;
    c->sbl_length = sbl_size;
    c->segment_length = sbl_size;
    c->iova_start = p->dma_start;
    c->iova_stop = p->dma_stop;
    c->no_bhie = true;
}

void mdm_run(struct mdm_result *r, const struct mdm_platform *p, const struct hk_mhi_ops *ops, void *ctx,
             uint32_t watch_s)
{
    static struct hk_mhi_config cfg;
    struct mdm_file file;
    uint8_t *sbl = NULL;
    uint64_t t0, held_at = 0, hello_at = 0, report_at = 0, link_at = 0;
    bool powered = false, told = false;
    int e;

    memset(r, 0, sizeof(*r));
    memset(&in, 0, sizeof(in));
    memset(&mhi, 0, sizeof(mhi)); /* (a second start in one load: hk_mhi_init keeps an allocated host as it is) */
    r->version = 7;
    r->mode_before = r->mode_after = r->mode_settled = r->mode_end = 0xff;
    r->online_result = r->uim_result = r->nas_result = r->signal_result = r->off_result = 0xffffffffu;
    r->radio_first = 0xff;
    r->provision_result = 0xffffffffu;
    r->format_result = r->bind_result = r->family_result = r->start_result = r->settings_result = r->stop_result =
        0xffffffffu;
    r->id_result = r->iccid_result = r->imsi_result = r->home_result = r->profile_result = r->rates_result =
        0xffffffffu;
    r->session_result = 0xffffffffu;
    memset(&data, 0, sizeof(data));
    data.mhi = &mhi;
    data.rev_deliver = rev_deliver;
    data.rev_ctx = (void *)p;
    data_handle = 0;
    data_formatted = data_bound[0] = data_bound[1] = false;
    data_port = MDM_QRTR_CLIENT;
    memset(&net, 0, sizeof(net));
    host = p->net_take && p->net_give && p->net_link ? p : NULL;
    memset(&card, 0, sizeof(card));
    card_view = 0xffffffffu;
    memset(&cell, 0, sizeof(cell));
    cell.rssi = 99;
    mdm_mbim_init(&mbim, &cell, &cell_ops);
    other_start();
    memset(&sms, 0, sizeof(sms));
    mbim.sms = &sms;
    memset(&phone, 0, sizeof(phone));
    memset(&ussd, 0, sizeof(ussd));
    memset(&fix, 0, sizeof(fix));
    memset(&gnss, 0, sizeof(gnss));
    if (p->ussd_tell)
        p->ussd_tell(p->ctx, &ussd);
    mdm_sat_init(&sat, p, &mhi);
    run.p = p;
    run.r = r;
    run.ops = ops;
    run.ctx = ctx;
    run_id = (uint32_t)(p->nanoseconds(p->ctx) / 1000000u) | 1u;
    radio_at = poll_at = 0;
    radio_step_at = switch_known ? 0 : ms_now(p) + 45000; /* (Windows' own first word is waited for) */
    cell.data_off = switch_known && switch_off;
    voice_at = voice_slow_at = ims_at = setup_at = sat_at = sat_told_at = 0;
    memset(&resting, 0, sizeof(resting));
    memset(&heat, 0, sizeof(heat));
    calls_said[0] = 0;
    calls_said[1] = 1; /* (no calls: not said) */
    calls_n = ims_said = ims_registration = dropped_said = 0;
    slow_lines = windows[0].held_n = windows[1].held_n = 0;
    ims_bound = ims_silent = voice_events = sms_told = speaker = false;
    keys_forget();
    keys_sent = keys_failed = 0;
    keys_at = 0;
    key_on = false;
    wifi_looked = wifi_second = 0;
    memset(wifi_setting, 0, sizeof(wifi_setting));
    memset(calls, 0, sizeof(calls));
    ims_start.said = ims_second.said = 0;
    wifi_forget();
    refusal_said = 0;
    refusal_at = 0;
    memset(fresh, 0, sizeof(fresh));
    iccid_tries = imsi_tries = home_tries = profile_tries = rates_class = 0;
    memset(&two, 0, sizeof(two));
    memset(session_tries, 0, sizeof(session_tries));
    ims_net_forget(&ims_start, 0);
    ims_net_forget(&ims_second, 0);
    key_port = ussd_port = MDM_QRTR_CLIENT;
    slot_read = slot_auto = slot_better = slot1_waits = cards_there = data_sub = 0;
    data_sub_at = 0;
    memset(nr, 0, sizeof(nr));
    slot_want = p->slot_chosen ? p->slot_chosen(p->ctx) : 0;
    slot_one = (slot_want & 16) != 0;
    phone.line = (slot_want >> 8 & 15) > 2 ? 0 : slot_want >> 8 & 15;
    slot_want = (slot_want & 15) > 2 ? 0 : slot_want & 15;
    cell.slot_kept = slot_want;
    cell.nr_rsrp = MDM_RSRP_UNKNOWN;
    cell.nr_snr = MDM_SNR_UNKNOWN;
    r->ee_start = link_up(ops, ctx) ? ops->read(ctx, ops->read(ctx, MHI_REG_BHIOFF) + MHI_BHI_EXECENV) : 0xffffffffu;
    r->mhistatus_start = ops->read(ctx, MHI_REG_MHISTATUS);
    mdm_say(p, "start: EE %u, MHISTATUS %#x", r->ee_start, r->mhistatus_start);

    /* 1. the files */
    e = mdm_fat_mount(&fat, p, MDM_PART_MODEM);
    if (!e)
        e = mdm_fat_open(&fat, "image/sdx55m/sbl1.mbn", &file);
    if (!e && (file.size == 0 || file.size > (4u << 20)))
        e = EINVAL;
    if (!e && !(sbl = p->alloc(p->ctx, file.size)))
        e = ENOMEM;
    if (!e)
        e = mdm_fat_read(&fat, &file, 0, sbl, file.size);
    if (e) {
        r->error = e;
        goto out;
    }
    r->sbl_bytes = file.size;
    for (uint32_t i = 0; i + 4 <= file.size; i += 4) {
        uint32_t w;
        memcpy(&w, sbl + i, 4);
        r->sbl_sum += w;
    }
    enter_stage(r, p, ops, ctx, MDM_STAGE_FILES);

    /* 2. memory for the rings, the boot loader where the device reads it */
    in.data = p->alloc(p->ctx, (size_t)QUEUE * PACKET);
    fill_host_config(&cfg, p, sbl, file.size);
    e = in.data ? hk_mhi_init(&mhi, ops, ctx, &cfg) : ENOMEM;
    if (e) {
        r->error = e;
        goto out;
    }
    enter_stage(r, p, ops, ctx, MDM_STAGE_MHI);
    mdm_sahara_init(&sahara, p, &fat, &mhi);
    mdm_qrtr_init(&qrtr, p, &mhi, 20);
    mdm_diag_init(&diag, p, &mhi);
    mdm_tftp_init(&tftp, p, &fat, &qrtr);
    qrtr.tftp = &tftp;
    mdm_dcm_init(&dcm, p, &qrtr, 0);
    mdm_dcm_init(&dcm2, p, &qrtr, 1);
    if (p->ims_off && p->ims_off(p->ctx))
        mdm_say(p, "dcm: switched off: the IMS data service is not offered to the modem");
    else
        qrtr.dcm = &dcm, qrtr.dcm2 = &dcm2;

    /* 3. BHI: the boot loader; its Sahara channels started */
    t0 = ms_now(p);
    e = hk_mhi_power_up(&mhi);
    if (e) {
        r->error = e;
        goto out;
    }
    powered = true;
    r->ee_sbl = mhi.ee;
    enter_stage(r, p, ops, ctx, MDM_STAGE_SBL);

    /* 4. Sahara until the modem has its images (60 s, as the XNU path's modem_secs) */
    for (uint64_t until = ms_now(p) + 60000;
         !sahara.done && !sahara.finished && ms_now(p) < until && !p->stopping(p->ctx);) {
        if (!link_up(ops, ctx)) {
            r->link_down = 1;
            break;
        }
        if (!run_host_events())
            p->sleep_us(p->ctx, 500);
    }
    if (!sahara.finished) {
        r->error = sahara.done ? EIO : ETIMEDOUT;
        goto out;
    }
    enter_stage(r, p, ops, ctx, MDM_STAGE_IMAGES);

    /* 5. its mission on the same link: reported by an EE event (40 s at most) */
    for (uint64_t until = ms_now(p) + 40000;
         !in.mission && mhi.ee != HK_MHI_EE_AMSS && ms_now(p) < until && !p->stopping(p->ctx);) {
        if (!link_up(ops, ctx)) {
            r->link_down = 1;
            break;
        }
        run_host_events();
        p->sleep_us(p->ctx, 20000);
    }
    if (!in.mission && mhi.ee != HK_MHI_EE_AMSS) {
        r->error = ETIMEDOUT;
        goto out;
    }
    r->mission_ms = (uint32_t)(ms_now(p) - t0);
    enter_stage(r, p, ops, ctx, MDM_STAGE_MISSION);

    /* Android switches the link off and on here, once, before any of the mission's channels is started */
    if (p->cycle_asked && p->cycle_asked(p->ctx, true) && !link_cycle(p)) {
        r->link_down = 1;
        r->error = EIO;
        goto out;
    }

    /* 6. the mission's channels, the failure-reason buffer, the device kept in M0 */
    e = hk_mhi_start_mission(&mhi);
    if (e) {
        r->error = e;
        goto out;
    }
    {
        uint64_t sfr;
        void *buffer = ops->dma_alloc(ctx, 0x1000, 0x1000, &sfr);
        mdm_say(p, "failure-reason buffer: %d", buffer ? hk_mhi_sfr_config(&mhi, sfr, 0x1000) : ENOMEM);
    }
    mdm_say(p, "wake vote: %d", hk_mhi_wake_get(&mhi));
    enter_stage(r, p, ops, ctx, MDM_STAGE_CHANNELS);
    {
        static const char ping[] = "op8mdm loopback";
        e = hk_mhi_send(&mhi, 0, ping, sizeof(ping));
        for (uint64_t until = ms_now(p) + 1500; !e && in.loopback == 0 && ms_now(p) < until;) {
            if (!run_host_events())
                p->sleep_us(p->ctx, 1000);
        }
        mdm_say(p, "loopback: sent %d, echoes %u", e, in.loopback);
    }

    /* 7. QRTR: HELLO and a lookup every 3 s until the modem's DMS (service 2) is announced (90 s at most).
       without a TFTP server (the modem reads modem_pr files from the host) DMS comes 32 s after the mission,
       with one after 1.9 s (mdm_tftp.c). */
    for (uint64_t until = ms_now(p) + 90000; ms_now(p) < until && !p->stopping(p->ctx);) {
        uint32_t node, port;
        if (mdm_qrtr_find(&qrtr, 2, &node, &port)) {
            r->dms_node = node;
            r->dms_port = port;
            break;
        }
        if (qrtr.servers == 0 && ms_now(p) >= hello_at) {
            mdm_say(p, "qrtr: HELLO and lookup: %d", mdm_qrtr_hello(&qrtr));
            hello_at = ms_now(p) + 3000;
        }
        if (!link_up(ops, ctx)) {
            r->link_down = 1;
            break;
        }
        if (qrtr.in && r->stage < MDM_STAGE_QRTR)
            enter_stage(r, p, ops, ctx, MDM_STAGE_QRTR);
        if (!run_host_events())
            p->sleep_us(p->ctx, 1000);
    }
    if (qrtr.in && r->stage < MDM_STAGE_QRTR)
        enter_stage(r, p, ops, ctx, MDM_STAGE_QRTR);
    if (!r->dms_port) {
        r->error = ETIMEDOUT;
        goto service;
    }
    enter_stage(r, p, ops, ctx, MDM_STAGE_DMS_FOUND);

    /* 8. DMS: what the modem is and the mode it starts in. That mode is not waited for: at a start during Windows'
       boot the modem said 5 (shutting down) for more than 10 s and was online by itself 20 s later, and a wait here
       holds up the device's start (10 s of Windows' boot). Windows' "radio on" waits for the modem (op_radio). */
    r->mode_before = operating_mode(p);
    if (r->mode_before != 0xff)
        enter_stage(r, p, ops, ctx, MDM_STAGE_DMS);
    copy_string(p, 0x0021, r->manufacturer, sizeof(r->manufacturer));
    copy_string(p, 0x0022, r->model, sizeof(r->model));
    copy_string(p, 0x0023, r->revision, sizeof(r->revision));
    if (r->stage < MDM_STAGE_DMS && (r->manufacturer[0] || r->model[0] || r->revision[0]))
        enter_stage(r, p, ops, ctx, MDM_STAGE_DMS);
    if (r->stage < MDM_STAGE_DMS)
        goto service;

    /* 9. What the device is, for Windows; then the card, before Windows asks. The radio is Windows' to turn on. */
    read_device_id(p, r);
    mdm_name_text((const uint8_t *)r->revision, (uint32_t)strlen(r->revision), cell.firmware, sizeof(cell.firmware));
    mdm_name_text((const uint8_t *)r->model, (uint32_t)strlen(r->model), cell.hardware, sizeof(cell.hardware));
    cell.modem = true;
    poll_modem(p, r);
    poll_at = ms_now(p) + 2000;

service:
    /* 10. service until stopped: EFS saves, QRTR, TFTP; Windows' MBIM messages; the card, the radio and the network
       read every 2 s until registered, then every 5 s; HELD once it has stayed up `watch_s` seconds with the radio on
       and the network answering. Without the modem's DMS, Windows' OPEN is refused (mdm_mbim.c). */
    told = true;
    if (p->ready)
        p->ready(p->ctx);
    held_at = ms_now(p) + (uint64_t)watch_s * 1000;
    resting.held = true; /* (the vote taken in step 6) */
    resting.since = ms_now(p);
    resting.on = cell.modem;
    heat.at = resting.since + 20000; /* (Windows' own start first) */
    for (uint32_t idle = 0; !p->stopping(p->ctx);) {
        bool any;
        if (resting.on && ms_now(p) < link_at) {
            ; /* (a register read wakes the link: once a second) */
        } else if (!link_up(ops, ctx)) {
            if (!r->link_down)
                mdm_say(p, "the link is down");
            r->link_down = 1;
            p->sleep_us(p->ctx, 100000);
            continue;
        } else {
            link_at = ms_now(p) + (resting.quiet ? 10000 : 1000);
        }
        any = run_host_events();
        any = mbim_poll(p, r) || any;
        any = events_take(p) || any;
        phone_step(p);
        ussd_step(p);
        loc_step(p);
        any = keys_step(p) || any;
        any = wifi_step(p, r) || any;
        any = pipe_step(p) || any;
        any = pipe_watch(p) || any;
        any = try_step(p) || any;
        any = diag_step(p) || any;
        if (cell.modem && mhi.ee == HK_MHI_EE_AMSS)
            any = sat_step(p) || any;
        phone_tell(p);
        if (cell.modem && quiet_step(p))
            poll_at = voice_at = voice_slow_at = ims_at = report_at = 0;
        if (resting.on)
            rest_step(p, any);
        idle = any ? 0 : idle + 1;
        if (held_at && ms_now(p) >= held_at) {
            held_at = 0;
            r->held_s = watch_s;
            if (r->stage == MDM_STAGE_NAS && mhi.ee == HK_MHI_EE_AMSS && !r->link_down && in.sys_errors == 0)
                enter_stage(r, p, ops, ctx, MDM_STAGE_HELD);
        }
        if (cell.modem)
            radio_step(p, r);
        if (cell.modem && ms_now(p) >= poll_at) {
            uint32_t ms;
            poll_modem(p, r);
            if (r->stage == MDM_STAGE_DMS && cell.radio)
                enter_stage(r, p, ops, ctx, MDM_STAGE_RADIO);
            if (r->stage == MDM_STAGE_RADIO && r->uim_result == 0)
                enter_stage(r, p, ops, ctx, MDM_STAGE_SIM);
            if (r->stage == MDM_STAGE_SIM && r->nas_result == 0)
                enter_stage(r, p, ops, ctx, MDM_STAGE_NAS);
            ms = (uint32_t)(ms_now(p) - radio_at) | 1u;
            if (radio_at && !r->ready_ms && card.known && card.bound && card.app_state == 7) {
                r->ready_ms = ms;
                mdm_say(p, "uim: the subscription is ready %u ms after the radio came on", ms);
            }
            if (radio_at && !r->registered_ms && r->nas_result == 0 && r->registration == 1) {
                r->registered_ms = ms;
                mdm_say(p, "nas: registered %u ms after the radio came on", ms);
            }
            poll_at = ms_now(p) + (resting.quiet ? 60000 : r->registration == 1 || !cell.radio ? 5000 : 2000);
        }
        if (cell.modem && !ims_start.on && !ims_second.on && dcm2.close)
            ims_close(p, &ims_second);
        if (cell.modem && !ims_start.on && !ims_second.on && (dcm2.activate || dcm2.address))
            ims_network(p, r, &ims_second);
        ims_wait(p, &ims_second);
        if (cell.modem && !ims_start.on && !ims_second.on && dcm.close) {
            ims_close(p, &ims_start);
            ims_at = ms_now(p) + 3000;
            report_at = 0;
        }
        if (cell.modem && !ims_start.on && !ims_second.on && (dcm.activate || dcm.address)) {
            /* the modem's IMS asked for its network: done here, and its registration looked at 3 s later */
            ims_network(p, r, &ims_start);
            ims_at = ms_now(p) + 3000;
            report_at = 0;
        }
        if (ims_wait(p, &ims_start)) {
            ims_at = ms_now(p) + 3000;
            report_at = 0;
        }
        if (cell.modem && cell.radio && (r->registration == 1 || dcm.text[0] || ims_registration) &&
            ms_now(p) >= ims_at) {
            /* IMS: every 10 s until it has registered, then every minute; said when it changes. Also without a cellular
               registration, while its network stands or it last said more than "none" (Wi-Fi calling). */
            if (ims_state(p))
                report_at = 0;
            ims_at = ms_now(p) + (resting.quiet ? 300000 : ims_registration == 2 || ims_silent ? 60000 : 10000);
        }
        /* once with IMS registered; before that once, 30 s after the subscription is ready (a card that never registers) */
        if (cell.modem && cell.radio && card.known && card.bound &&
            (ims_registration == 2 ? wifi_looked < 2
                                   : !wifi_looked && r->ready_ms && ms_now(p) >= radio_at + r->ready_ms + 30000))
            wifi_look(p);
        if (cell.modem && cell.radio && card.known && card.bound && r->nas_result == 0 && r->registration != 1 &&
            ms_now(p) >= refusal_at) {
            qrtr.client = card_port();
            refusal_look(p);
            qrtr.client = MDM_QRTR_CLIENT;
            refusal_at = ms_now(p) + (resting.quiet ? 300000 : 15000);
        }
        if (cell.modem && cell.radio && !(sms_told && voice_events) && ms_now(p) >= setup_at) {
            events_setup(p);
            setup_at = ms_now(p) + 10000;
        }
        if (cell.modem && ms_now(p) >= voice_at) {
            /* The calls are read every second while there is one or the registry's test switch asks, every 5 s
               while the modem does not tell of call events by itself, and every 30 s anyway. The switch: 2 answers
               the ringing call, 3 ends every call. */
            uint32_t what = p->voice_take ? p->voice_take(p->ctx) : 0;
            bool news = false;
            if (what || calls_n || !voice_events || ms_now(p) >= voice_slow_at) {
                news = voice_list(p);
                calls_guard(p);
                voice_slow_at = ms_now(p) + (resting.quiet ? 300000 : 30000);
                if ((what == 2 || what == 3) && calls_n) {
                    voice_act(p, what);
                    news = voice_list(p) || news;
                }
            }
            if (news)
                report_at = 0; /* (written at once) */
            voice_at = ms_now(p) + (what || calls_n ? 1000 : 5000);
        }
        if (resting.on)
            heat_step(p);
        if (ms_now(p) >= report_at) {
            fill_result(r, ops, ctx);
            rest_tell(p);
            p->report(p->ctx, r);
            report_at = ms_now(p) + (resting.quiet ? 30000 : 5000);
        }
        /* (Windows' packets and messages end the sleep; so do the modem's) */
        p->sleep_us(p->ctx, idle < 200                       ? 500
                            : idle < 1000                    ? 2000
                            : !resting.quiet                 ? 10000
                            : p->called && p->called(p->ctx) ? 500000
                                                             : 50000);
    }

out:
    /* awake for the way out, and everything looked at each time again */
    if (resting.on && !resting.held)
        hk_mhi_wake_get(&mhi);
    resting.on = false;
    /* the DSP's driver told that there is no modem for a call's sound, and the DSP that the modem goes */
    if (p->sat_call)
        p->sat_call(p->ctx, 0, 0, false);
    if (p->sat_give) {
        static uint8_t gone[MDM_SAT_MESSAGE];
        uint32_t k = mdm_sat_gone(&sat, gone, sizeof(gone));
        if (k)
            p->sat_give(p->ctx, gone, k);
    }
    /* the session given back before the radio goes off: the link taken from Windows first */
    if (data_handle || net.link)
        session_down(p, r, true);
    /* the radio off before MHI goes down: low power (1), allowed from online; 5 s at most */
    if (r->stage >= MDM_STAGE_RADIO && link_up(ops, ctx)) {
        static const uint8_t lpm[4] = {0x01, 0x01, 0x00, 0x01};
        uint32_t n = 0;
        const uint8_t *v;
        e = qmi_at(p, 2, 0x002e, lpm, sizeof(lpm), 5000, true);
        r->off_result = request_outcome(e, &r->off_error);
        r->mode_end = 0xff;
        /* the request was accepted and the mode read at once was still 0. Read until it says low power (1): a
           registered modem leaves its network first; 8 s at most. */
        for (uint64_t from = ms_now(p);;) {
            if (qmi_at(p, 2, 0x002d, NULL, 0, 3000, true) == 0 && (v = mdm_qmi_tlv(&qrtr, 1, &n)) && n >= 1)
                r->mode_end = v[0];
            r->off_wait_ms = (uint32_t)(ms_now(p) - from);
            if (r->mode_end == 1 || r->off_result != 0 || r->off_wait_ms >= 8000 || !link_up(ops, ctx))
                break;
            for (uint64_t until = ms_now(p) + 200; ms_now(p) < until;)
                if (!run_host_events())
                    p->sleep_us(p->ctx, 1000);
        }
        mdm_say(p, "dms set low power: result %u error %u, mode %u after %u ms", r->off_result, r->off_error,
                r->mode_end, r->off_wait_ms);
    } else {
        r->off_result = 2;
        r->mode_end = 0xff;
    }
    if (powered)
        hk_mhi_power_down(&mhi);
    fill_result(r, ops, ctx);
    mdm_say(p, "end: stage %u, error %d", r->stage, r->error);
    p->report(p->ctx, r);
    /* what was read for Windows goes with the modem, and the messages not fetched */
    memset(&cell, 0, sizeof(cell));
    mdm_mbim_init(&mbim, &cell, &cell_ops);
    other_start();
    memset(&sms, 0, sizeof(sms));
    calls_n = 0;
    memset(calls, 0, sizeof(calls));
    phone_tell(p);
    mdm_qmi_forget(&qrtr);
    host = NULL;
    if (!told && p->ready)
        p->ready(p->ctx);
    qrtr.tftp = NULL;
    qrtr.dcm = NULL;
    memset(dcm.text, 0, sizeof(dcm.text));
    mdm_tftp_free(&tftp);
    mdm_fat_unmount(&fat);
    if (sbl)
        p->free(p->ctx, sbl, file.size);
    if (in.data)
        p->free(p->ctx, in.data, (size_t)QUEUE * PACKET);
    in.data = NULL;
}
