/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_qrtr.h -- QRTR on the IPCR channels and QMI requests to the modem's services */
#pragma once
#include "mdm.h"
#include "mdm_sat.h"

#define MDM_QRTR_NODE    1u /* this side, as Android is on this phone */
#define MDM_QRTR_CONTROL 0xfffffffeu
#define MDM_QRTR_CLIENT  0x4000u /* our QMI client port */
#define MDM_QRTR_IMS     0x4007u /* a second QMI client: it holds the "ims" network for the modem's IMS (mdm_dcm.c) */
/* a third: the first reverse link (Wi-Fi calling, mdm_run.c). the first of MDM_REV_PORTS such
   clients, as this phone's Android has them: client i holds mux MDM_REV_MUX + i / 2, IPv4 when i is even, IPv6 when
   odd. */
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
