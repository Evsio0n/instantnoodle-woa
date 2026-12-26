/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_sim.h -- the cards of UIM Get Card Status; the request that makes a USIM a subscription */
#pragma once
#include "mdm.h"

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
   stands is left alone. `one`: only the card in use is a subscription, the other is given back first. A card that
   waits for its PIN is not usable: none is ever sent from here. */
enum { MDM_SIM_NOTHING, MDM_SIM_TAKE_FIRST, MDM_SIM_TAKE_SECOND, MDM_SIM_GIVE_FIRST, MDM_SIM_GIVE_SECOND };

uint32_t mdm_sim_next(const struct mdm_sim *s, bool one, uint32_t *slot, uint8_t *out, uint32_t size, uint32_t *n);
