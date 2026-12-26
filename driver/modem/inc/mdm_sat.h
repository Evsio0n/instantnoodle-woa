/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_sat.h -- the audio DSP's own road to the modem, for a call's sound */
#pragma once
#include "mdm.h"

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
