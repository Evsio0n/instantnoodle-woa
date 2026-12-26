/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_data.h -- the data session's packets: QMAP frames on the hardware IP channel (100/101) */
#pragma once
#include "mdm.h"
#include "mdm_sat.h"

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
       or tunnelled packets behind a translator (4500), 3 anything else. They are handed to rev_deliver, which says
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
