/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_dcm.h -- the "IMS data" service the modem's IMS needs */
#pragma once
#include "mdm.h"
#include "mdm_qrtr.h"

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
