/* SPDX-License-Identifier: APSL-2.0 */
/*
 * QRTR datagrams on the IPCR channels (20 out, 21 in) and QMI requests over them. Two header versions exist (version 1,
 * 32 bytes; version 2, 16 bytes); ours follow the modem's. HELLO is answered, every service looked up, RESUME_TX sent
 * when asked. Two services are hosted here and announced as soon as the modem's router speaks, at its HELLO and in
 * answer to its lookups: TFTP (4096, port 0x4002, with q->tftp set) and "IMS data" (0x302, port 0x4006, with q->dcm
 * set).
 * Any other lookup is answered with the empty NEW_SERVER that ends an answer. Requests may leave from several client
 * ports.
 */
#include "mdm.h"
#include "mdm_qrtr.h"
#include "mdm_tftp.h"
#include "mdm_dcm.h"
#include "mdm_sat.h"

enum {
    QRTR_DATA = 1,
    QRTR_HELLO,
    QRTR_BYE,
    QRTR_NEW_SERVER,
    QRTR_DEL_SERVER,
    QRTR_DEL_CLIENT,
    QRTR_RESUME_TX,
    QRTR_NEW_LOOKUP = 10
};

#define PACKET_MAX 0x2000u

static uint32_t get_le32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

void mdm_qrtr_init(struct mdm_qrtr *q, const struct mdm_platform *p, struct hk_mhi *mhi, unsigned ul)
{
    memset(q, 0, sizeof(*q));
    q->p = p;
    q->mhi = mhi;
    q->ul = ul;
    q->v2 = true;
    q->client = MDM_QRTR_CLIENT;
}

static int send_packet(struct mdm_qrtr *q, uint32_t type, uint32_t from_port, uint32_t to_node, uint32_t to_port,
                       bool confirm, const void *data, uint32_t length)
{
    static uint8_t packet[32 + PACKET_MAX]; /* (one sender: mdm_run's thread) */
    uint32_t padded = (length + 3) & ~3u, header;

    if (length == 0 || padded > PACKET_MAX)
        return EMSGSIZE;
    if (q->v2) {
        header = 16;
        memset(packet, 0, header + padded);
        packet[0] = 3;
        packet[1] = (uint8_t)type;
        packet[2] = confirm ? 1 : 0;
        memcpy(packet + 4, &length, 4);
        packet[8] = (uint8_t)MDM_QRTR_NODE;
        packet[9] = (uint8_t)(MDM_QRTR_NODE >> 8);
        packet[10] = (uint8_t)(from_port == MDM_QRTR_CONTROL ? 0xfe : from_port);
        packet[11] = (uint8_t)(from_port == MDM_QRTR_CONTROL ? 0xff : from_port >> 8);
        packet[12] = (uint8_t)to_node;
        packet[13] = (uint8_t)(to_node >> 8);
        packet[14] = (uint8_t)(to_port == MDM_QRTR_CONTROL ? 0xfe : to_port);
        packet[15] = (uint8_t)(to_port == MDM_QRTR_CONTROL ? 0xff : to_port >> 8);
    } else {
        uint32_t h[8] = {1, type, MDM_QRTR_NODE, from_port, confirm ? 1u : 0u, length, to_node, to_port};
        header = 32;
        memset(packet, 0, header + padded);
        memcpy(packet, h, sizeof(h));
    }
    memcpy(packet + header, data, length);
    q->out++;
    return hk_mhi_send(q->mhi, q->ul, packet, header + padded);
}

static int send_control(struct mdm_qrtr *q, uint32_t type, uint32_t from_port, uint32_t to_node, const uint32_t w[5])
{
    return send_packet(q, type, from_port, to_node, MDM_QRTR_CONTROL, false, w, 20);
}

int mdm_qrtr_send_data(struct mdm_qrtr *q, uint32_t from_port, uint32_t node, uint32_t port, const void *data,
                       uint32_t length)
{
    return send_packet(q, QRTR_DATA, from_port, node, port, false, data, length);
}

/* Our TFTP server to the modem's router: the eleven NEW_SERVER entries of the XNU path, which worked on this phone
   (versions 1 instances 0–4, then the raw values 0–5; which one the modem takes was not seen). */
static void announce_tftp(struct mdm_qrtr *q, uint32_t node)
{
    int e = 0;
    if (!q->tftp)
        return;
    for (uint32_t i = 0; i < 11; i++) {
        uint32_t w[5] = {QRTR_NEW_SERVER, MDM_TFTP_SERVICE, i < 5 ? 1u | i << 8 : i - 5, MDM_QRTR_NODE, MDM_TFTP_PORT};
        int r = send_control(q, QRTR_NEW_SERVER, MDM_QRTR_CONTROL, node, w);
        e = e ? e : r;
    }
    if (q->tftp_announced++ < 4)
        mdm_say(q->p, "qrtr: our TFTP service (4096, port %#x) announced to node %u: %d", MDM_TFTP_PORT, node, e);
}

/* Our "IMS data" service to the modem's router: version 1, instances 0 and 1, as the XNU path announces it (the
   modem's IMS connected at once there). */
static void announce_dcm(struct mdm_qrtr *q, uint32_t node)
{
    int e = 0;
    if (!q->dcm)
        return;
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t w[5] = {QRTR_NEW_SERVER, MDM_DCM_SERVICE, 1u | i << 8, MDM_QRTR_NODE,
                         i ? MDM_DCM_PORT2 : MDM_DCM_PORT};
        int r = send_control(q, QRTR_NEW_SERVER, MDM_QRTR_CONTROL, node, w);
        e = e ? e : r;
    }
    if (q->dcm_announced++ < 4)
        mdm_say(q->p, "qrtr: our IMS data service (0x302, port %#x) announced to node %u: %d", MDM_DCM_PORT, node, e);
}

/* HELLO and a lookup of every service, to the modem's router (or to every node before it has spoken) */
int mdm_qrtr_hello(struct mdm_qrtr *q)
{
    uint32_t hello[5] = {QRTR_HELLO, 0, 0, 0, 0}, lookup[5] = {QRTR_NEW_LOOKUP, 0, 0, 0, 0};
    int e1 = send_control(q, QRTR_HELLO, MDM_QRTR_CONTROL, q->node ? q->node : 0xffffffffu, hello);
    int e2 = send_control(q, QRTR_NEW_LOOKUP, MDM_QRTR_CLIENT, q->node ? q->node : 2, lookup);
    return e1 ? e1 : e2;
}

bool mdm_qrtr_find(struct mdm_qrtr *q, uint32_t service, uint32_t *node, uint32_t *port)
{
    for (unsigned i = 0; i < q->servers; i++) {
        if (q->server[i].service == service) {
            *node = q->server[i].node;
            *port = q->server[i].port;
            return true;
        }
    }
    return false;
}

static void control_packet(struct mdm_qrtr *q, uint32_t from_node, const uint8_t *d, uint32_t size)
{
    uint32_t w[5] = {0};
    memcpy(w, d, size < sizeof(w) ? size : sizeof(w));
    switch (w[0]) {
    case QRTR_HELLO: {
        uint32_t hello[5] = {QRTR_HELLO, w[1], w[2], 0, 0}, lookup[5] = {QRTR_NEW_LOOKUP, 0, 0, 0, 0};
        q->hellos++;
        mdm_say(q->p, "qrtr: HELLO from node %u: ours %d, lookup %d", from_node,
                send_control(q, QRTR_HELLO, MDM_QRTR_CONTROL, from_node, hello),
                send_control(q, QRTR_NEW_LOOKUP, MDM_QRTR_CLIENT, from_node, lookup));
        announce_tftp(q, from_node);
        announce_dcm(q, from_node);
        break;
    }
    case QRTR_NEW_SERVER:
        if (w[1] == 0 && w[3] == 0)
            break; /* (the end of a lookup's answer) */
        for (unsigned i = 0; i < q->servers; i++)
            if (q->server[i].service == w[1] && q->server[i].instance == w[2] && q->server[i].node == w[3]) {
                q->server[i].port = w[4];
                return;
            }
        if (q->servers < MDM_QRTR_SERVERS) {
            q->server[q->servers].service = w[1];
            q->server[q->servers].instance = w[2];
            q->server[q->servers].node = w[3];
            q->server[q->servers].port = w[4];
            q->servers++;
        }
        mdm_say(q->p, "qrtr: service %u (%#x) version %u instance %u at node %u port %#x", w[1], w[1], w[2] & 0xff,
                w[2] >> 8, w[3], w[4]);
        break;
    case QRTR_DEL_SERVER:
        for (unsigned i = 0; i < q->servers;) {
            if (q->server[i].service == w[1] && q->server[i].node == w[3] && q->server[i].port == w[4])
                q->server[i] = q->server[--q->servers];
            else
                i++;
        }
        mdm_say(q->p, "qrtr: service %u at node %u port %#x has gone", w[1], w[3], w[4]);
        break;
    case QRTR_BYE:
        mdm_say(q->p, "qrtr: BYE from node %u", from_node);
        break;
    case QRTR_NEW_LOOKUP: {
        /* the modem looks for a service of ours (TFTP 4096, IPA 0x31, IMS data 0x302): TFTP and IMS data are here */
        uint32_t end[5] = {QRTR_NEW_SERVER, 0, 0, 0, 0};
        bool tftp = q->tftp && (w[1] == 0 || w[1] == MDM_TFTP_SERVICE);
        bool dcm = q->dcm && (w[1] == 0 || w[1] == MDM_DCM_SERVICE);
        q->lookups_from_modem++;
        if (q->lookups_from_modem <= 20)
            mdm_say(q->p, "qrtr: the modem looks for service %u (%#x) instance %#x: %s%s", w[1], w[1], w[2],
                    tftp  ? "our TFTP"
                    : dcm ? ""
                          : "none here",
                    dcm ? (tftp ? " and our IMS data" : "our IMS data") : "");
        if (tftp)
            announce_tftp(q, from_node);
        if (dcm)
            announce_dcm(q, from_node);
        send_control(q, QRTR_NEW_SERVER, MDM_QRTR_CONTROL, from_node, end);
        break;
    }
    case QRTR_DEL_CLIENT:
    case QRTR_RESUME_TX:
        break;
    default:
        mdm_say(q->p, "qrtr: control command %u", w[0]);
        break;
    }
}

static void take_late_answer(struct mdm_qrtr *q, const uint8_t *t, uint32_t n)
{
    q->later.waiting = false;
    q->later.answered = true;
    q->later.result = q->later.error = 0xffff;
    for (uint32_t at = 0; at + 3 <= n;) {
        const uint8_t *v = t + at + 3;
        uint32_t k = (uint32_t)(t[at + 1] | t[at + 2] << 8);
        if (at + 3 + k > n)
            return;
        if (t[at] == 0x02 && k >= 4) {
            q->later.result = (uint32_t)(v[0] | v[1] << 8);
            q->later.error = (uint16_t)(v[2] | v[3] << 8);
        } else if (t[at] == 0x01 && k >= 4) {
            q->later.handle = v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
        }
        at += 3 + k;
    }
}

void mdm_qrtr_packet(struct mdm_qrtr *q, const uint8_t *d, uint32_t length)
{
    uint32_t type, confirm, size, from_node, from_port, to_port, at;

    if (length >= 32 && d[0] == 1) {
        type = get_le32(d + 4);
        from_node = get_le32(d + 8);
        from_port = get_le32(d + 12);
        confirm = get_le32(d + 16);
        size = get_le32(d + 20);
        to_port = get_le32(d + 28);
        at = 32;
    } else if (length >= 16 && d[0] == 3) {
        type = d[1];
        confirm = d[2] & 1;
        size = get_le32(d + 4);
        from_node = (uint32_t)(d[8] | d[9] << 8);
        from_port = (uint32_t)(d[10] | d[11] << 8);
        to_port = (uint32_t)(d[14] | d[15] << 8);
        from_port = from_port == 0xfffe ? MDM_QRTR_CONTROL : from_port;
        to_port = to_port == 0xfffe ? MDM_QRTR_CONTROL : to_port;
        at = 16u + d[3];
    } else {
        q->dropped++;
        return;
    }
    if (size == 0 || at > length || size > length - at) {
        q->dropped++;
        return;
    }
    q->in++;
    if (q->node == 0) {
        q->node = from_node;
        q->v2 = d[0] == 3;
        mdm_say(q->p, "qrtr: the modem is node %u, version %u headers", from_node, q->v2 ? 2 : 1);
        announce_tftp(q, from_node);
        announce_dcm(q, from_node);
    }
    if (confirm) {
        uint32_t resume[5] = {QRTR_RESUME_TX, MDM_QRTR_NODE, to_port, 0, 0};
        send_packet(q, QRTR_RESUME_TX, to_port, from_node, from_port, false, resume, 20);
        /* (XNU path: the router that forwards another node's packets counts them against us too) */
        if (from_node != q->node)
            send_packet(q, QRTR_RESUME_TX, to_port, q->node, from_port, false, resume, 20);
        q->resumes++;
    }
    if (type == QRTR_RESUME_TX)
        return;
    /* control: to our control port (HELLO's announcements), or to the port a lookup came from (its answers) */
    if (to_port == MDM_QRTR_CONTROL || (type != QRTR_DATA && to_port == MDM_QRTR_CLIENT)) {
        control_packet(q, from_node, d + at, size);
        return;
    }
    if (type == QRTR_DATA && to_port == MDM_TFTP_PORT && q->tftp) {
        mdm_tftp_packet(q->tftp, from_node, from_port, d + at, size);
        return;
    }
    if (type == QRTR_DATA && q->dcm && (to_port == MDM_DCM_PORT || (to_port == MDM_DCM_PORT2 && q->dcm2))) {
        mdm_dcm_request(q->dcm, q->dcm2, to_port, from_node, from_port, d + at, size);
        return;
    }
    if (type == QRTR_DATA &&
        (to_port == MDM_QRTR_CLIENT || to_port == MDM_QRTR_IMS || to_port == MDM_QRTR_SECOND ||
         to_port == MDM_QRTR_IMS2 || (to_port >= MDM_QRTR_REV && to_port < MDM_QRTR_REV + MDM_REV_PORTS)) &&
        size >= 7) {
        const uint8_t *m = d + at;
        uint16_t txn = (uint16_t)(m[1] | m[2] << 8);
        uint32_t tl = (uint32_t)(m[5] | m[6] << 8);
        /* a response (type 2) to the request in flight, to the port it left from, from the service it went to */
        if (m[0] == 2 && q->waiting && to_port == q->client && txn == q->txn && 7 + tl <= size &&
            tl <= sizeof(q->reply)) {
            uint32_t node, port;
            if (mdm_qrtr_find(q, q->service, &node, &port) && node == from_node && port == from_port) {
                memcpy(q->reply, m + 7, tl);
                q->reply_length = tl;
                q->answered = true;
                q->waiting = false;
            }
        }
        /* the answer to the request nobody waits for: its result and one number are kept */
        if (m[0] == 2 && q->later.waiting && to_port == q->later.client && txn == q->later.txn && 7 + tl <= size) {
            uint32_t node, port;
            if (mdm_qrtr_find(q, q->later.service, &node, &port) && node == from_node && port == from_port)
                take_late_answer(q, m + 7, tl);
        }
        /* an indication (type 4): kept for mdm_run with the service it came from. One too long to keep, or more than
           the slots hold, is dropped and counted. */
        if (m[0] == 4 && 7 + tl <= size) {
            uint32_t service = 0;
            for (unsigned i = 0; i < q->servers; i++)
                if (q->server[i].node == from_node && q->server[i].port == from_port)
                    service = q->server[i].service;
            if (service == 0x10 && q->event_in - q->event_out >= MDM_QMI_EVENTS / 2)
                return; /* (the receiver tells all of it again every second; the room left is for calls and IMS) */
            if (service && tl <= MDM_QMI_EVENT && q->event_in - q->event_out < MDM_QMI_EVENTS) {
                struct mdm_qmi_event *e = &q->event[q->event_in % MDM_QMI_EVENTS];
                e->service = service;
                e->port = to_port;
                e->message = (uint16_t)(m[3] | m[4] << 8);
                e->length = (uint16_t)tl;
                e->whole = tl;
                memcpy(e->tlvs, m + 7, tl);
                q->event_in++;
            } else if (service == 0x2a && q->event_in - q->event_out < MDM_QMI_EVENTS) {
                /* the data systems changed, said in more than a slot holds: kept as a notice without its
                   content; mdm_run reads the systems afresh */
                struct mdm_qmi_event *e = &q->event[q->event_in % MDM_QMI_EVENTS];
                e->service = service;
                e->port = to_port;
                e->message = (uint16_t)(m[3] | m[4] << 8);
                e->length = 0;
                e->whole = tl;
                q->event_in++;
            } else if (service) {
                q->event_dropped++;
            }
        }
        return;
    }
}

bool mdm_qmi_event(struct mdm_qrtr *q, struct mdm_qmi_event *e)
{
    struct mdm_qmi_event *k;
    if (q->event_in == q->event_out)
        return false;
    k = &q->event[q->event_out % MDM_QMI_EVENTS];
    *e = *k;
    memset(k, 0, sizeof(*k));
    q->event_out++;
    return true;
}

bool mdm_try_allowed(uint32_t service, uint16_t message)
{
    if (service == 0x2a || service == 0x49)
        return true;
    /* the carrier configuration: which is selected, the list, one's information; nothing that changes it */
    return service == 0x24 && (message == 0x0022 || message == 0x0024 || message == 0x0028);
}

bool mdm_key_allowed(char key) { return (key >= '0' && key <= '9') || key == '*' || key == '#'; }

bool mdm_dial_allowed(const char *number, uint32_t length)
{
    /* TS 22.101's list, Hong Kong's 992, China's 120 and 122, Singapore's 995. The modem knows its card's and its
       network's own as well: a call it calls an emergency one is ended at once (calls_guard in mdm_run.c). */
    static const char *const emergency[] = {"112", "911", "000", "08",  "110", "118",
                                            "119", "999", "992", "120", "122", "995"};
    uint32_t from = 0, digits = 0;
    if (!length || length > 20 || number[length - 1] == '#')
        return false;
    for (uint32_t i = 0; i < length; i++) {
        if (number[i] == '+' && i == 0) {
            from = 1;
        } else if (number[i] == '*' || number[i] == '#') {
            from = i + 1;
        } else if (number[i] >= '0' && number[i] <= '9') {
            digits++;
        } else {
            return false;
        }
    }
    for (uint32_t k = 0; k < sizeof(emergency) / sizeof(emergency[0]); k++) {
        uint32_t n = 0;
        while (emergency[k][n] && from + n < length && number[from + n] == emergency[k][n])
            n++;
        if (!emergency[k][n] && from + n == length)
            return false;
    }
    return digits != 0;
}

bool mdm_ussd_allowed(const char *code, uint32_t length)
{
    for (uint32_t i = 0; i < length && i < MDM_USSD_CODE; i++)
        if (!mdm_key_allowed(code[i]))
            return false;
    return length >= 2 && length <= MDM_USSD_CODE && code[length - 1] == '#';
}

bool mdm_ussd_answer_allowed(const char *text, uint32_t length)
{
    for (uint32_t i = 0; i < length && i < MDM_USSD_TEXT; i++)
        if (text[i] < 0x20 || text[i] > 0x7e)
            return false;
    return length >= 1 && length <= MDM_USSD_TEXT;
}

/* Requests this side may send; everything else is refused here.
 * DMS (2): manufacturer, model, revision, operating mode get/set, Get IDs (0x25: the device's number).
 * UIM (11): Get Card Status (0x2f: card and application states); Change Provisioning Session (0x38: the card's USIM
 * made
 *     the subscription, with the application identifier Get Card Status gave); Read Transparent (0x20) of the files
 *     named below.
 * NAS (3): Get Signal Strength (0x20), Get Serving System (0x24), Get Home Network (0x25), Get System Info (0x4d).
 * WDA (0x1a): Set Data Format (0x20).
 * WDS (1): Bind Mux Data Port (0xa2), Set Client IP Family (0x4d), Start and Stop Network Interface (0x20, 0x21), Get
 *     Current Settings (0x2d), Get Default Settings (0x2c: the default profile's access point), Get Packet Service
 *     Status (0x22), Get Channel Rates (0x23). The "ims" network is started with the same ones, from the second client.
 * Voice (9): Get All Call Info (0x2f), Answer (0x22), End (0x21), and the ones named below.
 * IMSA (0x21): registration and services (0x20, 0x21), Bind (0x33: the subscription its answers are about).
 * The numbers, names and addresses they return go to Windows and are never logged (mdm_run.c).
 * Never: a PIN, the subscriber's phone number (DMS 0x24), any other file of the card, a call to an emergency number, a
 * write to a profile. */
/* "Wi-Fi is up" for the modem (DSD 0x20): the access point's six bytes first, then only the link's IPv4
   address (0x10), up to two name servers (0x13, 0x14) and the network's name (0x1b: its length, then 1 to 32 bytes),
   and the three fixed values of MDM_WIFI_STATION: 0x1f = 2, 0x21 = 2 (four bytes each), 0x24 = 1. */
static bool wifi_up_allowed(const uint8_t *t, uint32_t n)
{
    if (n < 9 || t[0] != 0x01 || t[1] != 6 || t[2] != 0)
        return false;
    for (uint32_t o = 9; o < n;) {
        uint32_t size = o + 3 <= n ? (uint32_t)(t[o + 1] | t[o + 2] << 8) : ~0u;
        if (size > n || o + 3 + size > n)
            return false;
        if (t[o] == 0x10 || t[o] == 0x13 || t[o] == 0x14) {
            if (size != 4)
                return false;
        } else if (t[o] == 0x1f || t[o] == 0x21) {
            if (size != 4 || t[o + 3] != 2 || (t[o + 4] | t[o + 5] | t[o + 6]))
                return false;
        } else if (t[o] == 0x24) {
            if (size != 1 || t[o + 3] != 1)
                return false;
        } else if (t[o] != 0x1b || size < 2 || size > 33 || t[o + 3] != size - 1) {
            return false;
        }
        o += 3 + size;
    }
    return true;
}

static bool is_allowed(bool q_carry, uint32_t service, uint16_t message, const uint8_t *tlvs, uint32_t n)
{
    /* which subscription a client's requests are about (0 or 1; WDS counts from 1); it lasts
       as long as the client */
    if ((service == 3 && message == 0x0045) || (service == 9 && message == 0x0044) ||
        (service == 5 && message == 0x004c))
        return n == 4 && tlvs[0] == 0x01 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1;
    if (service == 1 && message == 0x00af)
        return n == 7 && tlvs[0] == 0x01 && tlvs[1] == 4 && tlvs[2] == 0 && (tlvs[3] == 1 || tlvs[3] == 2) &&
               !(tlvs[4] | tlvs[5] | tlvs[6]);
    /* the same for the device's numbers (DMS 0x54, counted from 1): the second one's for the second interface */
    if (service == 2 && message == 0x0054)
        return n == 7 && tlvs[0] == 0x01 && tlvs[1] == 4 && tlvs[2] == 0 && (tlvs[3] == 1 || tlvs[3] == 2) &&
               !(tlvs[4] | tlvs[5] | tlvs[6]);
    /* how many subscriptions the modem has room for (DMS 0x20), each one's radio preference (NAS 0x49), read only;
       told of the dual standby settings (NAS 0x03, only 0x14 and 0x15): none of them is ever set from here */
    if ((service == 2 && message == 0x0020) || (service == 3 && message == 0x0049))
        return n == 0;
    if (service == 3 && message == 0x0003)
        return n == 8 && tlvs[0] == 0x14 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] == 1 && tlvs[4] == 0x15 &&
               tlvs[5] == 1 && tlvs[6] == 0 && tlvs[7] == 1;
    if (service == 2)
        return message == 0x0021 || message == 0x0022 || message == 0x0023 || message == 0x0025 || message == 0x002d ||
               message == 0x002e;
    if (service == 11 && message == 0x0020) {
        /* the file is TLV 2: only EF 2FE2 (the card's number), EF 6F07 (the subscriber's number), EF 6FAD
           and EF 6F46 (how long the network's code in it is, the operator's name) */
        for (uint32_t at = 0; at + 3 <= n;) {
            uint32_t size = (uint32_t)(tlvs[at + 1] | tlvs[at + 2] << 8);
            if (at + 3 + size > n)
                return false;
            if (tlvs[at] == 0x02) {
                uint32_t file = size >= 2 ? (uint32_t)(tlvs[at + 3] | tlvs[at + 4] << 8) : 0;
                return file == 0x2fe2 || file == 0x6f07 || file == 0x6fad || file == 0x6f46;
            }
            at += 3 + size;
        }
        return false;
    }
    if (service == 11)
        return message == 0x002f || message == 0x0038;
    if (service == 3)
        return message == 0x0020 || message == 0x0024 || message == 0x0025 || message == 0x004d ||
               (message == 0x004f && n == 0); /* the signal of each radio kind, for 5G */
    if (service == 0x1a)
        return message == 0x0020;
    /* the calls listed, a call answered, a call ended; told of call events (0x03); a call dialled (0x20), only with
       a number mdm_dial_allowed() lets through and no other TLV: no emergency number passes. */
    if (service == 9 && message == 0x0020) {
        uint32_t size = n >= 3 ? (uint32_t)(tlvs[1] | tlvs[2] << 8) : 0;
        return n >= 3 && tlvs[0] == 0x01 && 3 + size == n && mdm_dial_allowed((const char *)tlvs + 3, size);
    }
    /* a key of a call to the other side, started
       (0x29: the call and one key of 0-9 * #) and ended (0x2a: the call). */
    if (service == 9 && message == 0x0029)
        return n == 5 && tlvs[0] == 0x01 && tlvs[1] == 2 && tlvs[2] == 0 && mdm_key_allowed((char)tlvs[4]);
    if (service == 9 && message == 0x002a)
        return n == 4 && tlvs[0] == 0x01 && tlvs[1] == 1 && tlvs[2] == 0;
    /* two calls at once (Manage Calls): 1 the held or waiting one ended, 2 the
       talking one ended and the other taken, 3 the talking one held and the other taken; no other value, no other
       TLV */
    if (service == 9 && message == 0x0031)
        return n == 4 && tlvs[0] == 0x01 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] >= 1 && tlvs[3] <= 3;
    /* a code sent to the network (0x43), an answer to its question (0x3b), both ASCII (1) and
       with no other TLV; the exchange ended (0x3c) */
    if (service == 9 && (message == 0x0043 || message == 0x003b)) {
        uint32_t size = n >= 5 ? (uint32_t)(tlvs[1] | tlvs[2] << 8) : 0;
        if (n < 5 || tlvs[0] != 0x01 || 3 + size != n || tlvs[3] != 1 || tlvs[4] + 2u != size)
            return false;
        return message == 0x0043 ? mdm_ussd_allowed((const char *)tlvs + 5, tlvs[4])
                                 : mdm_ussd_answer_allowed((const char *)tlvs + 5, tlvs[4]);
    }
    if (service == 9 && message == 0x003c)
        return n == 0;
    if (service == 9)
        return message == 0x002f || message == 0x0022 || message == 0x0021 || message == 0x0003;
    /* read only: whether the modem's IMS settings have voice over Wi-Fi on
       (IMS settings, 0x12: Get IMS Services Enabled Setting 0x90), and which data systems it sees (DSD, 0x2a: Get
       System Status 0x24). Nothing is set. */
    /* unbound, the IMS settings answer error 70: Bind (0x98) says which subscription the read is about,
       as IMSA's 0x33 above: the primary one (0) or the second (1). It lasts as long as the client. */
    if (service == 0x12)
        return (message == 0x0090 && n == 0) || (message == 0x0098 && n == 7 && tlvs[0] == 0x01 && tlvs[1] == 4 &&
                                                 tlvs[2] == 0 && tlvs[3] <= 1 && !(tlvs[4] | tlvs[5] | tlvs[6]));
    /* the modem's own Wi-Fi calling. DSD: the Wi-Fi link told up (0x20, wifi_up_allowed) or gone (0x21, nothing with
       it), the modem's Wi-Fi preference read (0x23). WDS, below: asked to be told of reverse links (0x8d, on or off).
       The answer to a reverse link (WDS 0x90) and the read of its keys (0x8f) go through only for the program that
       carries the modem's packets (carry, mdm_run.c rev_request). */
    if (service == 0x2a && message == 0x0020)
        return wifi_up_allowed(tlvs, n);
    /* what this phone's Android also tells the modem of Wi-Fi, each with one fixed content: told of data
       system changes (0x25, on), the Wi-Fi switch is on or off (0x34), Wi-Fi service capability 1 (0x53).
       And the answer to the modem's question for the Wi-Fi's quality (0x43): one of its profiles (1 to 42), met
       (0) or not (1), and the question's 8 byte token. */
    /* Get Current DDS (0x4f, nothing in it) and Switch DDS (0x4e): one TLV, the first or the second
       subscription; the kind of switch is left to the modem */
    if (service == 0x2a && message == 0x004f)
        return n == 0;
    if (service == 0x2a && message == 0x004e)
        return n == 7 && tlvs[0] == 0x01 && tlvs[1] == 4 && !tlvs[2] && (tlvs[3] == 1 || tlvs[3] == 2) && !tlvs[4] &&
               !tlvs[5] && !tlvs[6];
    if (service == 0x2a && message == 0x0025)
        return n == 4 && tlvs[0] == 0x11 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] == 1;
    if (service == 0x2a && message == 0x0034)
        return n == 4 && tlvs[0] == 0x13 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1;
    if (service == 0x2a && message == 0x0043) {
        return n == 25 && tlvs[0] == 0x01 && tlvs[1] == 4 && tlvs[2] == 0 && tlvs[3] >= 1 && tlvs[3] <= 42 &&
               !(tlvs[4] | tlvs[5] | tlvs[6]) && tlvs[7] == 0x10 && tlvs[8] == 4 && tlvs[9] == 0 && tlvs[10] <= 1 &&
               !(tlvs[11] | tlvs[12] | tlvs[13]) && tlvs[14] == 0x12 && tlvs[15] == 8 && tlvs[16] == 0;
    }
    if (service == 0x2a && message == 0x0053) {
        static const uint8_t able[11] = {0x01, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        return n == sizeof(able) && memcmp(tlvs, able, sizeof(able)) == 0;
    }
    /* What the phone's Android says before its modem counts Wi-Fi at all (its radio daemon's initializeIWLAN,
       read for behaviour): this side picks each access point's system (0x65, 0x10: 1 on, 0 off), it wants to hear the
       modem's wishes and their results (0x38, only 0x1e and 0x1f, both the same), and it can carry Wi-Fi calling's
       packets (service 0x49, 0x2b, 0x10: 0 can, 1 cannot). */
    if (service == 0x2a && message == 0x0065)
        return n == 7 && tlvs[0] == 0x10 && tlvs[1] == 4 && tlvs[2] == 0 && tlvs[3] <= 1 &&
               !(tlvs[4] | tlvs[5] | tlvs[6]);
    /* 0x12 alone: it wants to hear the modem's questions for the Wi-Fi's quality (0x3f, 0x45). */
    if (service == 0x2a && message == 0x0038 && n == 4)
        return tlvs[0] == 0x12 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1;
    if (service == 0x2a && message == 0x0038)
        return n == 8 && tlvs[0] == 0x1e && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1 && tlvs[4] == 0x1f &&
               tlvs[5] == 1 && tlvs[6] == 0 && tlvs[7] == tlvs[3];
    if (service == 0x49)
        return message == 0x002b && n == 7 && tlvs[0] == 0x10 && tlvs[1] == 4 && tlvs[2] == 0 && tlvs[3] <= 1 &&
               !(tlvs[4] | tlvs[5] | tlvs[6]);
    if (service == 0x2a)
        return (message == 0x0024 || message == 0x0021 || message == 0x0023) && n == 0;
    /* the satellite receiver (LOC): the time given (0x38), what to hear of (0x21), started (0x22), stopped (0x23) */
    if (service == 0x10)
        return mdm_loc_allowed(message, tlvs, n);
    /* the modem's temperature sensors, listed and read; no threshold is set */
    if (service == MDM_HEAT_SERVICE)
        return mdm_heat_allowed(message, tlvs, n);
    /* messages (WMS): told of arrivals (0x01), one sent as Windows gave it (0x20), a stored one read (0x22),
       an arrival acknowledged to the network (0x37). No route, storage or service centre is changed. */
    if (service == 5)
        return message == 0x0001 || message == 0x0020 || message == 0x0022 || message == 0x0037;
    /* which carrier configuration the modem runs (PDC, 0x24), read only: the selected software configuration
       (0x22, type 1) and one configuration's information by its id (0x28, type 1, an id of 1 to 124 bytes, a token).
       Nothing is selected, loaded, activated, deactivated or deleted. */
    if (service == 0x24 && message == 0x0022)
        return n == 7 && tlvs[0] == 0x01 && tlvs[1] == 4 && tlvs[2] == 0 && tlvs[3] == 1 &&
               !(tlvs[4] | tlvs[5] | tlvs[6]);
    if (service == 0x24 && message == 0x0028) {
        uint32_t size = n >= 8 ? (uint32_t)(tlvs[1] | tlvs[2] << 8) : 0;
        return n >= 8 && tlvs[0] == 0x01 && tlvs[3] == 1 && !(tlvs[4] | tlvs[5] | tlvs[6]) && tlvs[7] >= 1 &&
               tlvs[7] <= 124 && size == 5u + tlvs[7] && n == 3 + size + 7 && tlvs[3 + size] == 0x10 &&
               tlvs[4 + size] == 4 && tlvs[5 + size] == 0;
    }
    /* IMS: its registration and its services' state, read only, and the subscription they are read for */
    if (service == 0x21)
        return message == 0x0020 || message == 0x0021 || message == 0x0033;
    /* the reverse links' two requests, only while a program carries the modem's packets
       (q->carry): the link is ready or given back (0x90: one byte, 1 it works or 0 it does not, as this phone's
       Android fills it, and the number the modem gave its request), and the tunnel's keys read for that program
       (0x8f, nothing with it). */
    if (service == 1 && message == 0x0090)
        return q_carry && n == 11 && tlvs[0] == 0x01 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1 &&
               tlvs[4] == 0x02 && tlvs[5] == 4 && tlvs[6] == 0;
    if (service == 1 && message == 0x008f)
        return q_carry && n == 0;
    if (service == 1)
        return message == 0x00a2 || message == 0x004d || message == 0x0020 || message == 0x0021 || message == 0x0022 ||
               message == 0x0023 || message == 0x002c || message == 0x002d ||
               (message == 0x008d && n == 4 && tlvs[0] == 0x01 && tlvs[1] == 1 && tlvs[2] == 0 && tlvs[3] <= 1);
    return false;
}

int mdm_qmi_request(struct mdm_qrtr *q, uint32_t service, uint16_t message, const uint8_t *tlvs, uint32_t tlv_length)
{
    uint8_t m[7 + 320]; /* (the longest: a session's start with an access point, a user name and a password) */
    uint32_t node, port;
    int e;

    if (!(q->door && mdm_try_allowed(service, message)) && !is_allowed(q->carry, service, message, tlvs, tlv_length))
        return EINVAL;
    if (tlv_length > sizeof(m) - 7)
        return EMSGSIZE;
    if (!mdm_qrtr_find(q, service, &node, &port))
        return ENOENT_MDM;
    q->txn++;
    m[0] = 0; /* a request */
    m[1] = (uint8_t)q->txn;
    m[2] = (uint8_t)(q->txn >> 8);
    m[3] = (uint8_t)message;
    m[4] = (uint8_t)(message >> 8);
    m[5] = (uint8_t)tlv_length;
    m[6] = (uint8_t)(tlv_length >> 8);
    if (tlv_length)
        memcpy(m + 7, tlvs, tlv_length);
    q->service = service;
    q->answered = false;
    q->waiting = true;
    q->reply_length = 0;
    e = send_packet(q, QRTR_DATA, q->client, node, port, false, m, 7 + tlv_length);
    memset(m, 0, sizeof(m)); /* (a session's start carries what Windows gave for the access point) */
    return e;
}

void mdm_qmi_later(struct mdm_qrtr *q)
{
    memset(&q->later, 0, sizeof(q->later));
    q->later.waiting = q->waiting;
    q->later.txn = q->txn;
    q->later.client = q->client;
    q->later.service = q->service;
    q->waiting = false;
}

const uint8_t *mdm_qmi_tlv(const struct mdm_qrtr *q, uint8_t type, uint32_t *length)
{
    for (uint32_t at = 0; at + 3 <= q->reply_length;) {
        uint32_t n = (uint32_t)(q->reply[at + 1] | q->reply[at + 2] << 8);
        if (at + 3 + n > q->reply_length)
            return NULL;
        if (q->reply[at] == type) {
            *length = n;
            return q->reply + at + 3;
        }
        at += 3 + n;
    }
    return NULL;
}

void mdm_qmi_forget(struct mdm_qrtr *q)
{
    memset(q->reply, 0, sizeof(q->reply));
    q->reply_length = 0;
}

int mdm_qmi_result(const struct mdm_qrtr *q, uint16_t *error)
{
    uint32_t n;
    const uint8_t *r = mdm_qmi_tlv(q, 2, &n);
    if (!r || n < 4) {
        *error = 0xffff;
        return -1;
    }
    *error = (uint16_t)(r[2] | r[3] << 8);
    return (r[0] | r[1] << 8) == 0 ? 0 : -1;
}
