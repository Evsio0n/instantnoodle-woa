/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_diag.h -- the modem's debug messages, only when a program asks */
#pragma once
#include "mdm.h"
#include "mdm_sat.h"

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
