/* SPDX-License-Identifier: MIT */
/*
 * Windows' mobile-broadband class extension (MbbCx) talks MBIM to its client driver, whatever the modem speaks. This
 * file is the MBIM function Windows sees: it takes the control messages (OPEN, CLOSE, COMMAND), answers the Basic
 * Connect commands from struct mdm_cell, and for the three that change something (radio, connect, disconnect) asks
 * the caller, which speaks QMI to the modem (mdm_run.c). Changes of the cell are told to Windows as notifications.
 *
 * Message and structure layouts: MBIM 1.0 (USB-IF), as written out in Microsoft's public sample
 * Windows-driver-samples/network/wwan/cxwmbclass/inc/mbbmessages.h and in libmbim's mbim-service-basic-connect.json.
 *
 * Not offered, answered "no device support": setting or entering a PIN (none is ever sent to the card), choosing a
 * network by hand, network scans, stored-context changes, service activation, packet filters, every other service
 * (messages, phone book, USSD, authentication, device service streams).
 *
 * Nothing here logs. The identifiers of struct mdm_cell go into the answers for Windows and nowhere else.
 */
#include "mdm.h"

enum { OPEN = 1, CLOSE = 2, COMMAND = 3, HOST_ERROR = 4 };

#define OPEN_DONE      0x80000001u
#define CLOSE_DONE     0x80000002u
#define COMMAND_DONE   0x80000003u
#define FUNCTION_ERROR 0x80000004u
#define INDICATE       0x80000007u

enum { ERR_OUT_OF_SEQUENCE = 2, ERR_LENGTH = 3, ERR_NOT_OPENED = 5, ERR_UNKNOWN = 6, ERR_MAX_TRANSFER = 8 };

enum {
    ST_OK = 0,
    ST_FAILURE = 2,
    ST_NO_SIM = 3,
    ST_BAD_SIM = 4,
    ST_PIN_REQUIRED = 5,
    ST_NOT_REGISTERED = 7,
    ST_NO_SUPPORT = 9,
    ST_DETACHED = 12,
    ST_MAX_CONTEXTS = 13,
    ST_NOT_INITIALIZED = 14,
    ST_NOT_ACTIVATED = 16,
    ST_BAD_ACCESS_STRING = 18,
    ST_BAD_USER = 19,
    ST_RADIO_OFF = 20,
    ST_BAD_PARAMETERS = 21,
    ST_READ_FAILURE = 22,
    ST_TOO_LONG = 26,
};

enum { ST_BAD_INDEX = 30, ST_SMS_TIMEOUT = 101, ST_SMS_FORMAT = 104 };

/* the message service's commands (MBIM 1.0, 10.5.13 to 10.5.17) */
enum { SMS_CONFIGURATION = 1, SMS_READ = 2, SMS_SEND = 3, SMS_DELETE = 4, SMS_STATUS = 5 };

#define SMS_EVENTS (1u << SMS_CONFIGURATION | 1u << SMS_READ | 1u << SMS_STATUS)

enum {
    CID_CAPS = 1,
    CID_READY = 2,
    CID_RADIO = 3,
    CID_PIN = 4,
    CID_PIN_LIST = 5,
    CID_HOME = 6,
    CID_REGISTER = 9,
    CID_PACKET = 10,
    CID_SIGNAL = 11,
    CID_CONNECT = 12,
    CID_CONTEXTS = 13,
    CID_IP = 15,
    CID_SERVICES = 16,
    CID_SUBSCRIBE = 19,
    CID_STATISTICS = 20,
};

static const uint8_t offered[] = {CID_CAPS,     CID_READY,    CID_RADIO,    CID_PIN,       CID_PIN_LIST,
                                  CID_HOME,     CID_REGISTER, CID_PACKET,   CID_SIGNAL,    CID_CONNECT,
                                  CID_CONTEXTS, CID_IP,       CID_SERVICES, CID_SUBSCRIBE, CID_STATISTICS};
#define ALL_EVENTS                                                                                  \
    (1u << CID_READY | 1u << CID_RADIO | 1u << CID_REGISTER | 1u << CID_PACKET | 1u << CID_SIGNAL | \
     1u << CID_CONNECT | 1u << CID_IP)

/* (as the bytes go on the wire) */
static const uint8_t basic_connect[16] = {0xa2, 0x89, 0xcc, 0x33, 0xbc, 0xbb, 0x8b, 0x4f,
                                          0xb6, 0xb0, 0x13, 0x3e, 0xc2, 0xaa, 0xe6, 0xdf};
static const uint8_t sms_service[16] = {0x53, 0x3f, 0xbe, 0xeb, 0x14, 0xfe, 0x44, 0x67,
                                        0x9f, 0x90, 0x33, 0xa2, 0x23, 0xe5, 0x6c, 0x3f};
/* Microsoft's extensions of Basic Connect: two card slots of which one is in use, and the version spoken */
static const uint8_t ex_service[16] = {0x3d, 0x01, 0xdc, 0xc5, 0xfe, 0xf5, 0x4d, 0x05,
                                       0x0d, 0x3a, 0xbe, 0xf7, 0x05, 0x8e, 0x9a, 0xaf};

enum { EX_SYSTEM = 5, EX_CAPS = 6, EX_MAPPING = 7, EX_SLOT = 8, EX_VERSION = 15 };

static const uint8_t ex_offered[] = {EX_SYSTEM, EX_CAPS, EX_MAPPING, EX_SLOT, EX_VERSION};
#define EX_EVENTS (1u << EX_SLOT)

enum { ST_BUSY_CALL = 15 };

static const uint8_t context_none[16] = {0xb4, 0x3f, 0x75, 0x8c, 0xa5, 0x60, 0x4b, 0x46,
                                         0xb3, 0x5e, 0xc5, 0x86, 0x96, 0x41, 0xfb, 0x54};
static const uint8_t context_internet[16] = {0x7e, 0x5e, 0x2a, 0x7e, 0x4e, 0x6f, 0x72, 0x72,
                                             0x73, 0x6b, 0x65, 0x6e, 0x7e, 0x5e, 0x2a, 0x7e};

static uint32_t get_le32(const uint8_t *c)
{
    return (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24;
}

static void put_le32(uint8_t *c, uint32_t v)
{
    c[0] = (uint8_t)v;
    c[1] = (uint8_t)(v >> 8);
    c[2] = (uint8_t)(v >> 16);
    c[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *c, uint64_t v)
{
    put_le32(c, (uint32_t)v);
    put_le32(c + 4, (uint32_t)(v >> 32));
}

static void put_ip(uint8_t *c, uint32_t a)
{
    c[0] = (uint8_t)(a >> 24);
    c[1] = (uint8_t)(a >> 16);
    c[2] = (uint8_t)(a >> 8);
    c[3] = (uint8_t)a;
}

/* An information buffer being written: `fixed` bytes of fields, then the strings they point at. */
struct info {
    uint8_t *b;
    uint32_t size, n;
    bool short_buffer;
};

static bool info_start(struct info *o, uint8_t *b, uint32_t size, uint32_t fixed)
{
    o->b = b;
    o->size = size;
    o->n = fixed;
    o->short_buffer = fixed > size;
    if (!o->short_buffer)
        memset(b, 0, fixed);
    return !o->short_buffer;
}

/* the (offset, size) pair at `at` and the text itself, UTF-16, padded to four bytes; an empty text is the pair 0, 0 */
static void info_text(struct info *o, uint32_t at, const char *text)
{
    uint32_t chars = (uint32_t)strlen(text), bytes = chars * 2, padded = (bytes + 3) & ~3u;
    if (o->short_buffer || chars == 0)
        return;
    if (o->n + padded > o->size) {
        o->short_buffer = true;
        return;
    }
    put_le32(o->b + at, o->n);
    put_le32(o->b + at + 4, bytes);
    memset(o->b + o->n, 0, padded);
    for (uint32_t i = 0; i < chars; i++)
        o->b[o->n + 2 * i] = (uint8_t)text[i];
    o->n += padded;
}

/* A network's name for Windows' page, and " Wifi Call" behind it while the card's calls go over Wi-Fi. MBIM's names have 20 characters: the name gives way. */
static void info_name(struct info *o, uint32_t at, const char *name, bool wifi)
{
    static const char words[] = " Wifi Call";
    char text[21] = "";
    uint32_t room = sizeof(text) - sizeof(words), n = (uint32_t)strlen(name);
    if (!wifi) {
        info_text(o, at, name);
        return;
    }
    if (n > room)
        n = room;
    memcpy(text, name, n);
    memcpy(text + n, words + !n, sizeof(words) - !n);
    info_text(o, at, text);
}

static uint32_t info_end(const struct info *o) { return o->short_buffer ? 0 : o->n; }

/* ---- the answers' information buffers: their length, 0 when `size` is too small ---- */

/* A class as this Windows knows it: before the extensions 2.0 there is no 5G; beside LTE it is LTE then. */
static uint32_t class_told(const struct mdm_mbim *m, uint32_t c)
{
    return m->ex2 ? c : (c & ~(MDM_CLASS_NSA | MDM_CLASS_SA)) | (c & MDM_CLASS_NSA ? MDM_CLASS_LTE : 0);
}

/* `ex`: with the executor's number behind the fixed fields (MBIM_CID_MS_DEVICE_CAPS_V2) */
static uint32_t info_caps(const struct mdm_mbim *m, bool ex, uint8_t *b, uint32_t size)
{
    const struct mdm_cell *c = m->cell;
    struct info o;
    if (!info_start(&o, b, size, ex ? 68 : 64))
        return 0;
    put_le32(b + 0, 1);  /* embedded */
    put_le32(b + 4, 1);  /* GSM family */
    put_le32(b + 8, 1);  /* no voice through this function */
    put_le32(b + 12, 2); /* a removable card */
    /* what the modem has of MBIM 1.0's classes: GPRS, EDGE, UMTS, HSDPA, HSUPA, LTE; and 5G both ways */
    put_le32(b + 16, 0x3f | (m->ex2 ? MDM_CLASS_NSA | MDM_CLASS_SA : 0));
    put_le32(b + 20, m->sms ? 3 : 0); /* messages as PDUs, received and sent */
    put_le32(b + 28, 1);              /* one session */
    info_text(&o, 40, c->device_id);
    info_text(&o, 48, c->firmware);
    info_text(&o, 56, c->hardware);
    return info_end(&o);
}

static uint32_t info_ready(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    struct info o;
    if (!info_start(&o, b, size, 28))
        return 0;
    put_le32(b, c->ready);
    if (c->ready == MDM_READY_INITIALIZED)
        info_text(&o, 4, c->subscriber_id);
    info_text(&o, 12, c->iccid);
    return info_end(&o);
}

/* the radio as Windows is told it */
static bool radio_told(const struct mdm_cell *c) { return c->radio && !c->data_off; }

static uint32_t info_radio(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    if (size < 8)
        return 0;
    put_le32(b, 1); /* there is no hardware switch */
    put_le32(b + 4, radio_told(c));
    return 8;
}

static uint32_t info_pin(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    if (size < 12)
        return 0;
    put_le32(b, c->pin == 1 ? 2 : c->pin == 2 ? 11 : 0); /* PIN1, PUK1, none wanted */
    put_le32(b + 4, c->pin ? 1 : 0);
    put_le32(b + 8, 0xffffffffu); /* the tries left are not read */
    return 12;
}

static bool is_registered(const struct mdm_cell *c) { return c->reg == MDM_REG_HOME || c->reg == MDM_REG_ROAMING; }

/* Without a cellular network Windows' page shows the home operator's name, so " Wifi Call" is there too then.
   Windows asks for that name when an interface or a card comes, not when it is told of the same card again:
   the service lets the second interface come anew when this changes (apps/wifi-calling/Second.cs). */
static bool home_by_wifi(const struct mdm_cell *c) { return c->wifi_calls && !is_registered(c) && radio_told(c); }

static uint32_t info_provider(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    struct info o;
    bool here = c->serving_id[0] && strlen(c->serving_id) == strlen(c->home_id) &&
                memcmp(c->serving_id, c->home_id, strlen(c->home_id)) == 0;
    if (!info_start(&o, b, size, 32))
        return 0;
    info_text(&o, 0, c->home_id);
    put_le32(b + 8,
             1u | (here && (c->reg == MDM_REG_HOME || c->reg == MDM_REG_ROAMING) ? 0x10u : 0)); /* home; registered */
    info_name(&o, 12, c->home_name, home_by_wifi(c));
    put_le32(b + 20, 1);
    put_le32(b + 24, 99);
    put_le32(b + 28, 99);
    return info_end(&o);
}

static uint32_t info_register(const struct mdm_mbim *m, uint8_t *b, uint32_t size)
{
    const struct mdm_cell *c = m->cell;
    struct info o;
    if (!info_start(&o, b, size, m->ex2 ? 52 : 48))
        return 0;
    put_le32(b + 4, c->reg);
    put_le32(b + 8, 1); /* automatic */
    put_le32(b + 12, is_registered(c) ? class_told(m, c->classes | c->data_class) : 0);
    put_le32(b + 16, 1);
    if (is_registered(c)) {
        info_text(&o, 20, c->serving_id);
        info_name(&o, 28, c->serving_name[0] ? c->serving_name : c->wifi_calls ? c->home_name : "", c->wifi_calls);
    } else if (home_by_wifi(c)) {
        /* (the state above stays what it is: no cellular network; the name says what does work) */
        info_name(&o, 28, c->home_name, true);
    }
    put_le32(b + 44, 3); /* no manual selection; the packet service attaches by itself */
    if (m->ex2)
        put_le32(b + 48, 0x3f | MDM_CLASS_NSA | MDM_CLASS_SA); /* none is switched off here */
    return info_end(&o);
}

static uint32_t info_packet(const struct mdm_mbim *m, uint8_t *b, uint32_t size)
{
    const struct mdm_cell *c = m->cell;
    if (size < (m->ex2 ? 32u : 28u))
        return 0;
    put_le32(b, 0);
    put_le32(b + 4, c->packet);
    put_le32(b + 8, c->packet == MDM_PACKET_ATTACHED ? class_told(m, c->data_class) : 0);
    put_le64(b + 12, c->up_bps);
    put_le64(b + 20, c->down_bps);
    if (!m->ex2)
        return 28;
    put_le32(b + 28, 0); /* the frequency range: not read */
    return 32;
}

static bool nr_signal(const struct mdm_mbim *m)
{
    return m->ex2 && (m->cell->data_class & (MDM_CLASS_NSA | MDM_CLASS_SA)) && m->cell->nr_rsrp != MDM_RSRP_UNKNOWN;
}

static uint32_t info_signal(const struct mdm_mbim *m, uint8_t *b, uint32_t size)
{
    bool nr = nr_signal(m);
    uint32_t n = !m->ex2 ? 20 : nr ? 28 + 24 : 28;
    if (size < n)
        return 0;
    memset(b, 0, n);
    put_le32(b, nr ? 99 : m->cell->rssi); /* (one or the other: with a 5G strength there is no RSSI) */
    put_le32(b + 4, 99);                  /* the error rate is not read */
    put_le32(b + 8, m->signal_interval);
    put_le32(b + 12, m->rssi_threshold);
    put_le32(b + 16, m->error_threshold);
    if (nr) {
        put_le32(b + 20, 28);
        put_le32(b + 24, 24);
        put_le32(b + 28, 1);
        put_le32(b + 32, m->cell->nr_rsrp);
        put_le32(b + 36, m->cell->nr_snr);
        put_le32(b + 48, m->cell->data_class);
    }
    return n;
}

static uint32_t info_connect(const struct mdm_mbim *m, uint32_t session, uint8_t *b, uint32_t size)
{
    bool active = m->cell->activation == MDM_ACT_ACTIVATED;
    if (size < 36)
        return 0;
    put_le32(b, session);
    put_le32(b + 4, m->cell->activation ? m->cell->activation : MDM_ACT_DEACTIVATED);
    put_le32(b + 8, 0);
    put_le32(b + 12, active ? 1 : 0); /* IPv4, the only kind of session this driver starts */
    memcpy(b + 16, active ? m->context_type : context_none, 16);
    put_le32(b + 32, active ? 0 : m->cell->nw_error);
    return 36;
}

/* the modem's default profile as the one stored context; its user name and password are not read */
static uint32_t info_contexts(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    struct info o;
    uint32_t n;
    if (size < 12 + 52)
        return 0;
    memset(b, 0, 12);
    put_le32(b, 1);
    if (!info_start(&o, b + 12, size - 12, 52))
        return 0;
    put_le32(b + 12, 1);
    memcpy(b + 12 + 4, context_internet, 16);
    info_text(&o, 20, c->apn);
    put_le32(b + 12 + 48, c->profile_auth);
    n = info_end(&o);
    if (!n)
        return 0;
    put_le32(b + 4, 12);
    put_le32(b + 8, n);
    return 12 + n;
}

static uint32_t info_ip(const struct mdm_cell *c, uint32_t session, uint8_t *b, uint32_t size)
{
    uint32_t at = 60, servers = (c->dns[0] != 0) + (c->dns[1] != 0), bits = 0;
    if (size < 60 + 8 + 4 + 8)
        return 0;
    memset(b, 0, 60);
    put_le32(b, session);
    if (c->activation != MDM_ACT_ACTIVATED || !c->address)
        return 60;
    for (uint32_t m = c->mask; m & 0x80000000u; m <<= 1)
        bits++;
    put_le32(b + 4, 1u | (c->gateway ? 2u : 0) | (servers ? 4u : 0) | (c->mtu ? 8u : 0));
    put_le32(b + 12, 1);
    put_le32(b + 16, at);
    put_le32(b + at, bits);
    put_ip(b + at + 4, c->address);
    at += 8;
    if (c->gateway) {
        put_le32(b + 28, at);
        put_ip(b + at, c->gateway);
        at += 4;
    }
    if (servers) {
        put_le32(b + 36, servers);
        put_le32(b + 40, at);
        for (unsigned i = 0; i < 2; i++)
            if (c->dns[i]) {
                put_ip(b + at, c->dns[i]);
                at += 4;
            }
    }
    put_le32(b + 52, c->mtu);
    return at;
}

/* one service of the list: its length */
static uint32_t service_element(uint8_t *e, const uint8_t *id, const uint8_t *cids, uint32_t count)
{
    memcpy(e, id, 16);
    put_le32(e + 24, count);
    for (uint32_t i = 0; i < count; i++)
        put_le32(e + 28 + 4 * i, cids[i]);
    return 28 + 4 * count;
}

static uint32_t info_services(const struct mdm_mbim *m, uint8_t *b, uint32_t size)
{
    const uint32_t ex = m->ops->slot ? 28 + 4 * (uint32_t)sizeof(ex_offered) : 0;
    static const uint8_t sms_cids[] = {SMS_CONFIGURATION, SMS_READ, SMS_SEND, SMS_DELETE, SMS_STATUS};
    uint32_t count = (m->sms ? 2 : 1) + (ex ? 1 : 0), at = 8 + 8 * count, next = 16, k;
    if (size < at + 28 + 4 * sizeof(offered) + 28 + 4 * sizeof(sms_cids) + ex)
        return 0;
    memset(b, 0, at + 28 + 4 * sizeof(offered) + 28 + 4 * sizeof(sms_cids) + ex);
    put_le32(b, count);
    k = service_element(b + at, basic_connect, offered, sizeof(offered));
    put_le32(b + 8, at);
    put_le32(b + 12, k);
    at += k;
    if (m->sms) {
        k = service_element(b + at, sms_service, sms_cids, sizeof(sms_cids));
        put_le32(b + next, at);
        put_le32(b + next + 4, k);
        next += 8;
        at += k;
    }
    if (ex) {
        k = service_element(b + at, ex_service, ex_offered, sizeof(ex_offered));
        put_le32(b + next, at);
        put_le32(b + next + 4, k);
        at += k;
    }
    return at;
}

/* ---- messages ---- */

uint32_t mdm_sms_keep(struct mdm_sms *s, const uint8_t *d, uint32_t n)
{
    uint32_t at = MDM_SMS_SLOTS;
    if (!n || n > MDM_SMS_PDU)
        return 0;
    for (uint32_t i = 0; i < MDM_SMS_SLOTS && at == MDM_SMS_SLOTS; i++)
        if (s->slot[i].status == MDM_SMS_FREE)
            at = i;
    for (uint32_t i = 0; i < MDM_SMS_SLOTS && at == MDM_SMS_SLOTS; i++) {
        /* all taken: the read one that came first */
        if (s->slot[i].status != MDM_SMS_READ)
            continue;
        at = i;
        for (uint32_t k = i + 1; k < MDM_SMS_SLOTS; k++)
            if (s->slot[k].status == MDM_SMS_READ && s->slot[k].order < s->slot[at].order)
                at = k;
    }
    if (at == MDM_SMS_SLOTS) {
        s->no_room++;
        return 0;
    }
    memset(s->slot[at].pdu, 0, sizeof(s->slot[at].pdu));
    s->slot[at].status = MDM_SMS_NEW;
    s->slot[at].length = (uint8_t)n;
    memcpy(s->slot[at].pdu, d, n);
    s->slot[at].order = ++s->orders;
    s->arrived = at + 1;
    s->in++;
    return at + 1;
}

static uint32_t info_sms_configuration(const struct mdm_sms *s, uint8_t *b, uint32_t size)
{
    if (size < 24)
        return 0;
    memset(b, 0, 24);
    put_le32(b, s->ready ? 1 : 0); /* the store is there */
    put_le32(b + 4, 0);            /* PDUs */
    put_le32(b + 8, MDM_SMS_SLOTS);
    return 24; /* (no service centre's number is handed out: a message's own field says which) */
}

static uint32_t info_sms_status(const struct mdm_sms *s, uint8_t *b, uint32_t size)
{
    uint32_t flags = 2, taken = 0, newest = 0;
    if (size < 8)
        return 0;
    for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++) {
        taken += s->slot[i].status != MDM_SMS_FREE;
        if (s->slot[i].status == MDM_SMS_NEW)
            newest = i + 1;
    }
    if (s->arrived)
        newest = s->arrived;
    if (!newest)
        flags = 0;
    if (taken == MDM_SMS_SLOTS)
        flags |= 1; /* full */
    put_le32(b, flags);
    put_le32(b + 4, newest);
    return 8;
}

/* which messages a read or a delete means: 0 all, 1 the one at `index`, 2 new ones, 3 read ones (sent ones and
   drafts are not kept here) */
static bool sms_meant(const struct mdm_sms *s, uint32_t i, uint32_t flag, uint32_t index)
{
    if (s->slot[i].status == MDM_SMS_FREE)
        return false;
    return flag == 0 || (flag == 1 && index == i + 1) || (flag == 2 && s->slot[i].status == MDM_SMS_NEW) ||
           (flag == 3 && s->slot[i].status == MDM_SMS_READ);
}

/* the records of a read; those handed over are "read" from then on */
static uint32_t info_sms_read(struct mdm_sms *s, uint32_t flag, uint32_t index, uint8_t *b, uint32_t size)
{
    uint32_t count = 0, at, k = 0;
    for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
        count += sms_meant(s, i, flag, index);
    at = 8 + 8 * count;
    if (size < at)
        return 0;
    memset(b, 0, at);
    put_le32(b, 0);
    put_le32(b + 4, count);
    for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++) {
        uint32_t n = s->slot[i].length, bytes = 16 + ((n + 3) & ~3u);
        if (!sms_meant(s, i, flag, index))
            continue;
        if (size - at < bytes)
            return 0;
        memset(b + at, 0, bytes);
        put_le32(b + at, i + 1);
        put_le32(b + at + 4, s->slot[i].status == MDM_SMS_NEW ? 0 : 1);
        put_le32(b + at + 8, 16);
        put_le32(b + at + 12, n);
        memcpy(b + at + 16, s->slot[i].pdu, n);
        put_le32(b + 8 + 8 * k, at);
        put_le32(b + 12 + 8 * k, bytes);
        k++;
        at += bytes;
    }
    for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
        if (sms_meant(s, i, flag, index))
            s->slot[i].status = MDM_SMS_READ;
    if (s->arrived && s->slot[s->arrived - 1].status != MDM_SMS_NEW)
        s->arrived = 0;
    return at;
}

static uint32_t sms_command(struct mdm_mbim *m, uint32_t cid, bool set, const uint8_t *in, uint32_t in_n, uint8_t *b,
                            uint32_t room, uint32_t *k)
{
    struct mdm_sms *s = m->sms;
    uint32_t status = ST_NO_SUPPORT;
    switch (cid) {
    case SMS_CONFIGURATION:
        /* a set: PDUs are what there is; the service centre Windows names is not kept (each message says its own) */
        if (set && (in_n < 4 || get_le32(in) != 0))
            return in_n < 4 ? ST_BAD_PARAMETERS : ST_SMS_FORMAT;
        status = (*k = info_sms_configuration(s, b, room)) ? ST_OK : ST_FAILURE;
        m->told_sms_ready = s->ready;
        break;
    case SMS_READ:
        if (set)
            break;
        if (in_n < 12)
            return ST_BAD_PARAMETERS;
        if (get_le32(in) != 0)
            return ST_SMS_FORMAT;
        if (get_le32(in + 4) == 1 && (get_le32(in + 8) == 0 || get_le32(in + 8) > MDM_SMS_SLOTS ||
                                      s->slot[get_le32(in + 8) - 1].status == MDM_SMS_FREE))
            return ST_BAD_INDEX;
        status = (*k = info_sms_read(s, get_le32(in + 4), get_le32(in + 8), b, room)) ? ST_OK : ST_FAILURE;
        break;
    case SMS_SEND: {
        uint32_t at, n, reference = 0;
        int e;
        if (!set)
            break;
        if (in_n < 12)
            return ST_BAD_PARAMETERS;
        if (get_le32(in) != 0)
            return ST_SMS_FORMAT;
        at = get_le32(in + 4);
        n = get_le32(in + 8);
        if (!n || n > MDM_SMS_PDU || at > in_n - 4 || n > in_n - 4 - at)
            return ST_BAD_PARAMETERS;
        if (!m->ops->sms_send || !s->ready)
            return ST_NOT_INITIALIZED;
        if (m->cell->reg != MDM_REG_HOME && m->cell->reg != MDM_REG_ROAMING && !m->cell->sms_ims && !m->cell->sms_road)
            return ST_NOT_REGISTERED;
        e = m->ops->sms_send(m->ops->ctx, in + 4 + at, n, &reference);
        if (e)
            return e == ETIMEDOUT ? ST_SMS_TIMEOUT : ST_FAILURE;
        if (room < 4)
            return ST_FAILURE;
        put_le32(b, reference);
        *k = 4;
        status = ST_OK;
        break;
    }
    case SMS_DELETE: {
        uint32_t flag, index;
        if (!set)
            break;
        if (in_n < 8)
            return ST_BAD_PARAMETERS;
        flag = get_le32(in);
        index = get_le32(in + 4);
        if (flag == 1 && (index == 0 || index > MDM_SMS_SLOTS || s->slot[index - 1].status == MDM_SMS_FREE))
            return ST_BAD_INDEX;
        for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
            if (sms_meant(s, i, flag, index))
                memset(&s->slot[i], 0, sizeof(s->slot[i]));
        if (s->arrived && s->slot[s->arrived - 1].status != MDM_SMS_NEW)
            s->arrived = 0;
        status = ST_OK;
        break;
    }
    case SMS_STATUS:
        if (!set)
            status = (*k = info_sms_status(s, b, room)) ? ST_OK : ST_FAILURE;
        break;
    default:
        break;
    }
    return status;
}

static uint32_t info_statistics(const struct mdm_cell *c, uint8_t *b, uint32_t size)
{
    if (size < 48)
        return 0;
    memset(b, 0, 48); /* (the two error counts stay 0: none is kept) */
    put_le32(b, c->in_discards);
    put_le64(b + 8, c->in_octets);
    put_le64(b + 16, c->in_packets);
    put_le64(b + 24, c->out_octets);
    put_le64(b + 32, c->out_packets);
    put_le32(b + 44, c->out_discards);
    return 48;
}

/* ---- what Windows was told last ---- */

static void tell_ready(struct mdm_mbim *m)
{
    m->told.ready = m->cell->ready;
    m->told.ready_ids = m->cell->iccid[0] != 0;
}

static void tell_register(struct mdm_mbim *m)
{
    m->told.reg = m->cell->reg;
    m->told.reg_class = m->cell->data_class;
    m->told.classes = m->cell->classes;
    m->told.wifi_calls = m->cell->wifi_calls;
    memcpy(m->told.serving_id, m->cell->serving_id, sizeof(m->told.serving_id));
    memcpy(m->told.serving_name, m->cell->serving_name, sizeof(m->told.serving_name));
}

static void tell_packet(struct mdm_mbim *m)
{
    m->told.packet = m->cell->packet;
    m->told.packet_class = m->cell->data_class;
}

static void tell_ip(struct mdm_mbim *m)
{
    m->told.address = m->cell->address;
    m->told.gateway = m->cell->gateway;
    m->told.dns[0] = m->cell->dns[0];
    m->told.dns[1] = m->cell->dns[1];
    m->told.mtu = m->cell->mtu;
}

static void tell_all(struct mdm_mbim *m)
{
    tell_ready(m);
    m->told.radio = radio_told(m->cell);
    tell_register(m);
    tell_packet(m);
    m->told.rssi = m->cell->rssi;
    m->told.nr_rsrp = nr_signal(m) ? m->cell->nr_rsrp : MDM_RSRP_UNKNOWN;
    m->told.slot_state[0] = m->cell->slot_state[0];
    m->told.slot_state[1] = m->cell->slot_state[1];
    m->told.activation = m->cell->activation;
    tell_ip(m);
}

/* ---- messages ---- */

static uint32_t short_message(uint8_t *out, uint32_t size, uint32_t type, uint32_t tid, uint32_t value)
{
    if (size < 16)
        return 0;
    put_le32(out, type);
    put_le32(out + 4, 16);
    put_le32(out + 8, tid);
    put_le32(out + 12, value);
    return 16;
}

/* a text of a command: ASCII out of UTF-16; 0, or the status that refuses it */
static uint32_t command_text(const uint8_t *in, uint32_t in_n, uint32_t at, char *out, uint32_t size, uint32_t bad)
{
    uint32_t offset = get_le32(in + at), bytes = get_le32(in + at + 4);
    out[0] = 0;
    if (bytes == 0)
        return ST_OK;
    if (offset > in_n || bytes > in_n - offset || (bytes & 1))
        return ST_BAD_PARAMETERS;
    if (bytes / 2 + 1 > size)
        return ST_TOO_LONG;
    for (uint32_t i = 0; i < bytes / 2; i++) {
        uint32_t unit = (uint32_t)in[offset + 2 * i] | (uint32_t)in[offset + 2 * i + 1] << 8;
        if (unit < 0x20 || unit > 0x7e)
            return bad;
        out[i] = (char)unit;
    }
    out[bytes / 2] = 0;
    return ST_OK;
}

static uint32_t handle_connect(struct mdm_mbim *m, const uint8_t *in, uint32_t in_n, uint32_t *status)
{
    struct mdm_cell *c = m->cell;
    struct mdm_connect want;
    uint32_t session, command;
    if (in_n < 60) {
        *status = ST_BAD_PARAMETERS;
        return 0;
    }
    session = get_le32(in);
    command = get_le32(in + 4);
    if (session != 0 || command > 1) {
        *status = ST_BAD_PARAMETERS;
        return session;
    }
    if (command == 0) {
        m->disconnects++;
        if (c->activation != MDM_ACT_ACTIVATED)
            *status = ST_NOT_ACTIVATED;
        else
            *status = m->ops->disconnect(m->ops->ctx) == 0 ? ST_OK : ST_FAILURE;
        return 0;
    }
    m->connects++;
    memset(&want, 0, sizeof(want));
    want.auth = get_le32(in + 36);
    want.ip_type = get_le32(in + 40);
    if ((*status = command_text(in, in_n, 8, want.apn, sizeof(want.apn), ST_BAD_ACCESS_STRING)) != ST_OK ||
        (*status = command_text(in, in_n, 16, want.user, sizeof(want.user), ST_BAD_USER)) != ST_OK ||
        (*status = command_text(in, in_n, 24, want.password, sizeof(want.password), ST_BAD_USER)) != ST_OK)
        return 0;
    m->apn_given = want.apn[0] != 0;
    m->apn_chars = (uint32_t)strlen(want.apn);
    m->user_given = want.user[0] != 0 || want.password[0] != 0;
    if (want.auth > 2 || want.ip_type == 2) /* MS-CHAPv2 and IPv6-only sessions are not offered */
        *status = ST_NO_SUPPORT;
    else if (c->ready == MDM_READY_NO_SIM)
        *status = ST_NO_SIM;
    else if (c->ready != MDM_READY_INITIALIZED)
        *status = ST_NOT_INITIALIZED;
    else if (!radio_told(c))
        *status = ST_RADIO_OFF;
    else if (!is_registered(c))
        *status = ST_NOT_REGISTERED;
    else if (c->packet != MDM_PACKET_ATTACHED)
        *status = ST_DETACHED;
    else if (c->activation == MDM_ACT_ACTIVATED)
        *status = ST_MAX_CONTEXTS;
    else {
        memcpy(m->context_type, in + 44, 16);
        *status = m->ops->connect(m->ops->ctx, &want) == 0 ? ST_OK : ST_FAILURE;
    }
    /* (the access point's name and the credentials stay nowhere in this function) */
    memset(&want, 0, sizeof(want));
    return 0;
}

/* the list of notifications Windows wants: bit n for Basic Connect command n */
static uint32_t handle_subscribe(struct mdm_mbim *m, const uint8_t *in, uint32_t in_n)
{
    uint32_t count, events = 0, sms_events = 0, ex_events = 0;
    if (in_n < 4 || (count = get_le32(in)) > (in_n - 4) / 8)
        return ST_BAD_PARAMETERS;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = get_le32(in + 4 + 8 * i), bytes = get_le32(in + 8 + 8 * i), cids;
        if (at > in_n || bytes > in_n - at || bytes < 20 || (cids = get_le32(in + at + 16)) > (bytes - 20) / 4)
            return ST_BAD_PARAMETERS;
        if (memcmp(in + at, sms_service, 16) == 0) {
            if (cids == 0)
                sms_events |= SMS_EVENTS;
            for (uint32_t k = 0; k < cids; k++) {
                uint32_t cid = get_le32(in + at + 20 + 4 * k);
                if (cid < 32)
                    sms_events |= 1u << cid;
            }
            continue;
        }
        if (memcmp(in + at, ex_service, 16) == 0) {
            if (cids == 0)
                ex_events |= EX_EVENTS;
            for (uint32_t k = 0; k < cids; k++) {
                uint32_t cid = get_le32(in + at + 20 + 4 * k);
                if (cid < 32)
                    ex_events |= 1u << cid;
            }
            continue;
        }
        if (memcmp(in + at, basic_connect, 16) != 0)
            continue;
        if (cids == 0)
            events |= ALL_EVENTS;
        for (uint32_t k = 0; k < cids; k++) {
            uint32_t cid = get_le32(in + at + 20 + 4 * k);
            if (cid < 32)
                events |= 1u << cid;
        }
    }
    m->events = events & ALL_EVENTS;
    m->sms_events = sms_events & SMS_EVENTS;
    m->ex_events = ex_events & EX_EVENTS;
    return ST_OK;
}

static void log_new_command(struct mdm_mbim *m, const uint8_t *service, uint32_t cid, bool set, uint32_t status)
{
    uint32_t s = (uint32_t)service[0] << 24 | (uint32_t)service[1] << 16 | (uint32_t)service[2] << 8 | service[3];
    for (uint32_t i = 0; i < m->seen_n; i++) {
        if (m->seen[i].service == s && m->seen[i].cid == (uint16_t)cid && m->seen[i].set == set &&
            m->seen[i].status == (uint8_t)status)
            return;
    }
    if (m->seen_n < sizeof(m->seen) / sizeof(m->seen[0])) {
        m->seen[m->seen_n].service = s;
        m->seen[m->seen_n].cid = (uint16_t)cid;
        m->seen[m->seen_n].set = set;
        m->seen[m->seen_n].status = (uint8_t)status;
        m->seen_n++;
    }
}

static uint32_t info_slot(const struct mdm_mbim *m, uint32_t slot, uint8_t *b, uint32_t size)
{
    if (size < 8)
        return 0;
    put_le32(b, slot);
    put_le32(b + 4, m->cell->slot_state[slot]);
    return 8;
}

static uint32_t info_mapping(const struct mdm_mbim *m, uint8_t *b, uint32_t size)
{
    if (size < 16)
        return 0;
    put_le32(b, 1);
    put_le32(b + 4, 12);
    put_le32(b + 8, 4);
    put_le32(b + 12, !m->other && (m->cell->slot ? m->cell->slot : m->cell->slot_kept) == 2 ? 1 : 0);
    return 16;
}

static uint32_t slot_count(const struct mdm_mbim *m) { return m->other ? 1 : 2; }

/* The extensions' commands: the version, two slots of which one is in use, which one. */
static uint32_t ex_command(struct mdm_mbim *m, uint32_t cid, bool set, const uint8_t *in, uint32_t in_n, uint8_t *b,
                           uint32_t room, uint32_t *k)
{
    switch (cid) {
    case EX_VERSION:
        if (set || in_n < 4 || room < 4)
            return set ? ST_NO_SUPPORT : ST_BAD_PARAMETERS;
        /* the lower of Windows' version and 2.0, which is what is answered from here on */
        m->ex2 = in[3] >= 2;
        put_le32(b, 0x0100u | (m->ex2 ? 0x0200u : (uint32_t)in[2] | (uint32_t)in[3] << 8) << 16);
        *k = 4;
        return ST_OK;
    case EX_SYSTEM:
        if (set || room < 20)
            return ST_NO_SUPPORT;
        put_le32(b, 1); /* one function */
        put_le32(b + 4, slot_count(m));
        put_le32(b + 8, 1);                 /* one in use at a time */
        put_le64(b + 12, m->other ? 2 : 1); /* (which modem: each interface is one by itself) */
        *k = 20;
        return ST_OK;
    case EX_CAPS:
        if (set)
            return ST_NO_SUPPORT;
        return (*k = info_caps(m, true, b, room)) ? ST_OK : ST_FAILURE;
    case EX_SLOT:
        if (set || in_n < 4 || get_le32(in) >= slot_count(m))
            return set ? ST_NO_SUPPORT : ST_BAD_PARAMETERS;
        return (*k = info_slot(m, get_le32(in), b, room)) ? ST_OK : ST_FAILURE;
    case EX_MAPPING: {
        uint32_t status = ST_OK;
        if (set) {
            uint32_t at = in_n >= 12 ? get_le32(in + 4) : 0;
            if (in_n < 16 || get_le32(in) != 1 || get_le32(in + 8) != 4 || at > in_n - 4 || at < 12 ||
                get_le32(in + at) >= slot_count(m)) {
                status = ST_BAD_PARAMETERS;
            } else if (!m->other) {
                int e = m->ops->slot(m->ops->ctx, get_le32(in + at) + 1);
                status = e == 0 ? ST_OK : e == EBUSY ? ST_BUSY_CALL : ST_FAILURE;
            }
        }
        *k = info_mapping(m, b, room); /* (the mapping there is now, also after a refusal) */
        return *k ? status : ST_FAILURE;
    }
    default:
        return ST_NO_SUPPORT;
    }
}

static uint32_t handle_command(struct mdm_mbim *m, const uint8_t *msg, uint32_t n, uint8_t *out, uint32_t size)
{
    struct mdm_cell *c = m->cell;
    const uint8_t *in = msg + 48;
    uint32_t cid = get_le32(msg + 36), in_n = get_le32(msg + 44), status = ST_NO_SUPPORT, k = 0, session = 0;
    bool set = get_le32(msg + 40) == 1;
    uint8_t *b = out + 48;
    uint32_t room;

    if (size < 48)
        return 0;
    room = size - 48;
    if (in_n > n - 48)
        return short_message(out, size, FUNCTION_ERROR, get_le32(msg + 8), ERR_LENGTH);
    m->commands++;
    m->last_cid = cid;
    if (memcmp(msg + 20, basic_connect, 16) == 0) {
        if (cid < 32)
            m->cids |= 1u << cid;
        switch (cid) {
        case CID_CAPS:
            if (!set)
                status = (k = info_caps(m, false, b, room)) ? ST_OK : ST_FAILURE;
            break;
        case CID_READY:
            if (!set) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_CARD);
                status = (k = info_ready(c, b, room)) ? ST_OK : ST_FAILURE;
                tell_ready(m);
            }
            break;
        case CID_RADIO:
            if (set && in_n >= 4 && get_le32(in) <= 1) {
                m->radio_sets++;
                status = m->ops->radio(m->ops->ctx, get_le32(in) == 1) == 0 ? ST_OK : ST_FAILURE;
            } else if (set) {
                status = ST_BAD_PARAMETERS;
            } else {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_RADIO);
                status = ST_OK;
            }
            if (status == ST_OK) {
                k = info_radio(c, b, room);
                m->told.radio = radio_told(c);
            }
            break;
        case CID_PIN:
            if (!set) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_CARD);
                status = c->ready == MDM_READY_NO_SIM ? ST_NO_SIM : (k = info_pin(c, b, room)) ? ST_OK : ST_FAILURE;
            }
            break;
        case CID_PIN_LIST:
            /* ten descriptions, each "not supported": no PIN operation goes through this function */
            if (!set && room >= 160) {
                memset(b, 0, 160);
                k = 160;
                status = ST_OK;
            }
            break;
        case CID_HOME:
            if (!set) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_HOME);
                status = c->ready == MDM_READY_NO_SIM      ? ST_NO_SIM
                         : !c->home_id[0]                  ? ST_NOT_INITIALIZED
                         : (k = info_provider(c, b, room)) ? ST_OK
                                                           : ST_FAILURE;
            }
            break;
        case CID_REGISTER:
            /* a set is answered only when it asks for what the modem does anyway: automatic selection */
            if (!set || (in_n >= 16 && get_le32(in + 8) == 0)) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_NETWORK);
                status = (k = info_register(m, b, room)) ? ST_OK : ST_FAILURE;
                tell_register(m);
            }
            break;
        case CID_PACKET:
            /* a set: "attach" is what the modem does by itself once registered; "detach" is not offered */
            if (!set || (in_n >= 4 && get_le32(in) == 0)) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_NETWORK);
                k = info_packet(m, b, room);
                status = !k || (set && c->packet != MDM_PACKET_ATTACHED) ? ST_FAILURE : ST_OK;
                tell_packet(m);
            }
            break;
        case CID_SIGNAL:
            if (set && in_n >= 12) {
                m->signal_interval = get_le32(in);
                m->rssi_threshold = get_le32(in + 4);
                m->error_threshold = get_le32(in + 8);
            } else if (set) {
                status = ST_BAD_PARAMETERS;
                break;
            }
            m->ops->refresh(m->ops->ctx, MDM_REFRESH_NETWORK);
            status = (k = info_signal(m, b, room)) ? ST_OK : ST_FAILURE;
            m->told.rssi = c->rssi;
            m->told.nr_rsrp = nr_signal(m) ? c->nr_rsrp : MDM_RSRP_UNKNOWN;
            break;
        case CID_CONNECT:
            if (set) {
                session = handle_connect(m, in, in_n, &status);
            } else {
                session = in_n >= 4 ? get_le32(in) : 0;
                status = session == 0 ? ST_OK : ST_BAD_PARAMETERS;
                if (status == ST_OK)
                    m->ops->refresh(m->ops->ctx, MDM_REFRESH_SESSION);
            }
            if (status != ST_BAD_PARAMETERS && status != ST_NO_SUPPORT && status != ST_TOO_LONG) {
                k = info_connect(m, session, b, room);
                m->told.activation = c->activation;
            }
            break;
        case CID_CONTEXTS:
            if (!set) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_PROFILE);
                if (m->other && room >= 4) { /* (none is stored for the second interface) */
                    put_le32(b, 0);
                    k = 4;
                    status = ST_OK;
                    break;
                }
                status = !c->profile ? ST_READ_FAILURE : (k = info_contexts(c, b, room)) ? ST_OK : ST_FAILURE;
            }
            break;
        case CID_IP:
            if (!set) {
                session = in_n >= 4 ? get_le32(in) : 0;
                status = session == 0 && (k = info_ip(c, 0, b, room)) ? ST_OK : ST_BAD_PARAMETERS;
                tell_ip(m);
            }
            break;
        case CID_SERVICES:
            if (!set)
                status = (k = info_services(m, b, room)) ? ST_OK : ST_FAILURE;
            break;
        case CID_SUBSCRIBE:
            if (set && (status = handle_subscribe(m, in, in_n)) == ST_OK && in_n <= room) {
                memcpy(b, in, in_n); /* the answer is the list as it was set */
                k = in_n;
            }
            break;
        case CID_STATISTICS:
            if (!set) {
                m->ops->refresh(m->ops->ctx, MDM_REFRESH_COUNTS);
                status = (k = info_statistics(c, b, room)) ? ST_OK : ST_FAILURE;
            }
            break;
        default:
            break;
        }
    } else if (m->sms && memcmp(msg + 20, sms_service, 16) == 0) {
        status = sms_command(m, cid, set, in, in_n, b, room, &k);
    } else if (m->ops->slot && memcmp(msg + 20, ex_service, 16) == 0) {
        status = ex_command(m, cid, set, in, in_n, b, room, &k);
    }
    if (status == ST_NO_SUPPORT)
        m->unsupported++;
    m->last_status = status;
    log_new_command(m, msg + 20, cid, set, status);
    put_le32(out, COMMAND_DONE);
    put_le32(out + 4, 48 + k);
    put_le32(out + 8, get_le32(msg + 8));
    put_le32(out + 12, 1);
    put_le32(out + 16, 0);
    memcpy(out + 20, msg + 20, 16);
    put_le32(out + 36, cid);
    put_le32(out + 40, status);
    put_le32(out + 44, k);
    return 48 + k;
}

void mdm_mbim_init(struct mdm_mbim *m, struct mdm_cell *cell, const struct mdm_mbim_ops *ops)
{
    memset(m, 0, sizeof(*m));
    m->cell = cell;
    m->ops = ops;
}

uint32_t mdm_mbim_in(struct mdm_mbim *m, const uint8_t *f, uint32_t n, uint8_t *out, uint32_t size)
{
    uint32_t type, tid, total, current;
    if (n < 12 || get_le32(f + 4) < 12 || get_le32(f + 4) > n) {
        m->errors++;
        return n >= 12 ? short_message(out, size, FUNCTION_ERROR, get_le32(f + 8), ERR_LENGTH) : 0;
    }
    n = get_le32(f + 4);
    type = get_le32(f);
    tid = get_le32(f + 8);
    switch (type) {
    case OPEN:
        /* open only with a modem that answered and said what device it is */
        m->opens++;
        m->open = m->cell->modem && m->cell->device_id[0];
        m->events = ALL_EVENTS;
        m->sms_events = SMS_EVENTS;
        m->ex_events = EX_EVENTS;
        m->ex2 = false; /* (until Windows says so) */
        m->signal_interval = 0;
        m->rssi_threshold = 0;
        m->error_threshold = 0;
        m->have = 0;
        tell_all(m);
        return short_message(out, size, OPEN_DONE, tid, m->open ? ST_OK : ST_FAILURE);
    case CLOSE:
        /* a session Windows left up ends with the function */
        m->closes++;
        if (m->open && m->cell->activation == MDM_ACT_ACTIVATED)
            m->ops->disconnect(m->ops->ctx);
        m->open = false;
        return short_message(out, size, CLOSE_DONE, tid, ST_OK);
    case HOST_ERROR:
        m->errors++;
        return 0;
    case COMMAND:
        break;
    default:
        m->errors++;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_UNKNOWN);
    }
    if (!m->open) {
        m->errors++;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_NOT_OPENED);
    }
    if (n < 20) {
        m->errors++;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_LENGTH);
    }
    total = get_le32(f + 12);
    current = get_le32(f + 16);
    /* a command in several fragments: the first whole, of the others what follows their two headers */
    if (current == 0) {
        m->have = 0;
        m->have_tid = tid;
        m->have_next = 0;
    }
    if (total == 0 || current >= total || current != m->have_next || tid != m->have_tid) {
        m->errors++;
        m->have = 0;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_OUT_OF_SEQUENCE);
    }
    if (m->have + n - (current ? 20 : 0) > sizeof(m->whole)) {
        m->errors++;
        m->have = 0;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_MAX_TRANSFER);
    }
    /* (whole in one: read where it is, so that a question answered while a command waits leaves that command's text alone) */
    if (total == 1)
        return n < 48 ? (m->errors++, short_message(out, size, FUNCTION_ERROR, tid, ERR_LENGTH))
                      : handle_command(m, f, n, out, size);
    memcpy(m->whole + m->have, f + (current ? 20 : 0), n - (current ? 20 : 0));
    m->have += n - (current ? 20 : 0);
    m->have_next = current + 1;
    if (current + 1 < total)
        return 0;
    n = m->have;
    m->have = 0;
    if (n < 48) {
        m->errors++;
        return short_message(out, size, FUNCTION_ERROR, tid, ERR_LENGTH);
    }
    return handle_command(m, m->whole, n, out, size);
}

bool mdm_mbim_plain(const struct mdm_mbim *m, const uint8_t *f, uint32_t n)
{
    uint32_t cid;
    if (!m->open || m->have || n < 48 || get_le32(f) != COMMAND || get_le32(f + 4) != n || get_le32(f + 12) != 1 ||
        get_le32(f + 16) != 0 || get_le32(f + 40) != 0)
        return false;
    cid = get_le32(f + 36);
    if (memcmp(f + 20, basic_connect, 16) == 0) {
        /* (these two are read from the modem when Windows first asks) */
        if (cid == CID_HOME)
            return m->cell->home_id[0] != 0;
        if (cid == CID_CONTEXTS)
            return m->cell->profile;
    }
    return true;
}

static uint32_t indicate_of(struct mdm_mbim *m, const uint8_t *service, uint32_t cid, uint32_t k, uint8_t *out)
{
    put_le32(out, INDICATE);
    put_le32(out + 4, 44 + k);
    put_le32(out + 8, 0);
    put_le32(out + 12, 1);
    put_le32(out + 16, 0);
    memcpy(out + 20, service, 16);
    put_le32(out + 36, cid);
    put_le32(out + 40, k);
    m->indications++;
    return 44 + k;
}

static uint32_t build_indication(struct mdm_mbim *m, uint32_t cid, uint32_t k, uint8_t *out)
{
    put_le32(out, INDICATE);
    put_le32(out + 4, 44 + k);
    put_le32(out + 8, 0);
    put_le32(out + 12, 1);
    put_le32(out + 16, 0);
    memcpy(out + 20, basic_connect, 16);
    put_le32(out + 36, cid);
    put_le32(out + 40, k);
    m->indications++;
    return 44 + k;
}

uint32_t mdm_mbim_notify(struct mdm_mbim *m, uint8_t *out, uint32_t size)
{
    struct mdm_cell *c = m->cell;
    uint8_t *b = out + 44;
    uint32_t room, k, step;
    if (!m->open || size < 44)
        return 0;
    room = size - 44;
    if (m->told.ready != c->ready || m->told.ready_ids != (c->iccid[0] != 0)) {
        tell_ready(m);
        if ((m->events & 1u << CID_READY) && (k = info_ready(c, b, room)))
            return build_indication(m, CID_READY, k, out);
    }
    if (m->told.radio != radio_told(c)) {
        m->told.radio = radio_told(c);
        if ((m->events & 1u << CID_RADIO) && (k = info_radio(c, b, room)))
            return build_indication(m, CID_RADIO, k, out);
    }
    if (m->told.reg != c->reg || m->told.reg_class != c->data_class || m->told.classes != c->classes ||
        m->told.wifi_calls != c->wifi_calls || memcmp(m->told.serving_id, c->serving_id, sizeof(c->serving_id)) != 0 ||
        memcmp(m->told.serving_name, c->serving_name, sizeof(c->serving_name)) != 0) {
        tell_register(m);
        if ((m->events & 1u << CID_REGISTER) && (k = info_register(m, b, room)))
            return build_indication(m, CID_REGISTER, k, out);
    }
    if (m->told.packet != c->packet || m->told.packet_class != c->data_class) {
        tell_packet(m);
        if ((m->events & 1u << CID_PACKET) && (k = info_packet(m, b, room)))
            return build_indication(m, CID_PACKET, k, out);
    }
    /* the signal: told when it moved by the step Windows set (0: ours, two units = 4 dB; all ones: never) */
    step = m->rssi_threshold == 0 ? 2 : m->rssi_threshold;
    /* (of a 5G cell its own strength, by 4 dB) */
    if (nr_signal(m) != (m->told.nr_rsrp != MDM_RSRP_UNKNOWN) ||
        (nr_signal(m) &&
         (m->told.nr_rsrp > c->nr_rsrp ? m->told.nr_rsrp - c->nr_rsrp : c->nr_rsrp - m->told.nr_rsrp) >= 4)) {
        m->told.nr_rsrp = nr_signal(m) ? c->nr_rsrp : MDM_RSRP_UNKNOWN;
        if ((m->events & 1u << CID_SIGNAL) && (k = info_signal(m, b, room)))
            return build_indication(m, CID_SIGNAL, k, out);
    }
    for (uint32_t i = 0; m->ops->slot && i < slot_count(m); i++) {
        if (m->told.slot_state[i] == c->slot_state[i])
            continue;
        m->told.slot_state[i] = c->slot_state[i];
        if ((m->ex_events & 1u << EX_SLOT) && (k = info_slot(m, i, b, room)))
            return indicate_of(m, ex_service, EX_SLOT, k, out);
    }
    if (m->rssi_threshold != 0xffffffffu && m->told.rssi != c->rssi &&
        (m->told.rssi == 99 || c->rssi == 99 ||
         (m->told.rssi > c->rssi ? m->told.rssi - c->rssi : c->rssi - m->told.rssi) >= step)) {
        m->told.rssi = c->rssi;
        if ((m->events & 1u << CID_SIGNAL) && (k = info_signal(m, b, room)))
            return build_indication(m, CID_SIGNAL, k, out);
    }
    if (m->told.activation != c->activation) {
        m->told.activation = c->activation;
        if ((m->events & 1u << CID_CONNECT) && (k = info_connect(m, 0, b, room)))
            return build_indication(m, CID_CONNECT, k, out);
    }
    if (m->told.address != c->address || m->told.gateway != c->gateway || m->told.dns[0] != c->dns[0] ||
        m->told.dns[1] != c->dns[1] || m->told.mtu != c->mtu) {
        tell_ip(m);
        if ((m->events & 1u << CID_IP) && (k = info_ip(c, 0, b, room)))
            return build_indication(m, CID_IP, k, out);
    }
    if (m->sms && m->told_sms_ready != m->sms->ready) {
        m->told_sms_ready = m->sms->ready;
        if ((m->sms_events & 1u << SMS_CONFIGURATION) && (k = info_sms_configuration(m->sms, b, room)))
            return indicate_of(m, sms_service, SMS_CONFIGURATION, k, out);
    }
    if (m->sms && m->sms->arrived) {
        /* a message came: Windows is told its place and reads it from there */
        k = (m->sms_events & 1u << SMS_STATUS) ? info_sms_status(m->sms, b, room) : 0;
        m->sms->arrived = 0;
        if (k)
            return indicate_of(m, sms_service, SMS_STATUS, k, out);
    }
    return 0;
}
