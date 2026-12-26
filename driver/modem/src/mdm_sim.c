/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The card status of QMI UIM and the request that makes the card's USIM application the primary subscription, as the
 * OnePlus 8's working XNU path does (instantnoodle-xnu tools/nf/cell: cell_sim_logical, modem_bringup). No identity is
 * read: no ICCID, IMSI or number. The application identifier is only handed back to the modem.
 * With two cards there are two subscriptions.
 */
#include "mdm.h"
#include "mdm_sim.h"

int mdm_sim_parse(struct mdm_sim *s, const uint8_t *v, uint32_t n)
{
    uint32_t at = 9, best = 0, want = s->want;
    memset(s, 0, sizeof(*s));
    s->want = want;
    if (n < 9 || v[8] == 0)
        return EINVAL;
    s->gw_index = (uint32_t)v[0] | (uint32_t)v[1] << 8;
    s->second_index = (uint32_t)v[4] | (uint32_t)v[5] << 8;
    s->of[0].index = s->of[1].index = 0xffff;
    s->slots = v[8];
    for (uint32_t slot = 0; slot < s->slots; slot++) {
        uint32_t card, apps, slot_best = 0;
        if (at + 6 > n)
            return EINVAL;
        card = v[at];
        apps = v[at + 5];
        if (slot < 2) {
            s->card_state[slot] = card;
            s->card_error[slot] = v[at + 4];
            s->card_apps[slot] = apps;
        }
        at += 6;
        for (uint32_t app = 0; app < apps; app++) {
            uint32_t aid, type, state, rank;
            if (at + 7 > n)
                return EINVAL;
            aid = v[at + 6];
            if (at + 14 + aid > n)
                return EINVAL;
            type = v[at];
            state = v[at + 1];
            /* the chosen slot first, then the primary subscription, then the secondary, then ready, then waiting for
               a PIN or PUK, then USIM before SIM */
            rank = (want == slot + 1 ? 64u : 0u) + (s->gw_index == (slot << 8 | app) ? 32u : 0u) +
                   (s->second_index == (slot << 8 | app) ? 16u : 0u) +
                   (state == 7                 ? 8u
                    : state == 2 || state == 3 ? 4u
                                               : 0u) +
                   type;
            if (slot < 2 && card == 1 && (type == 1 || type == 2) && rank > slot_best) {
                struct mdm_sim_app *a = &s->of[slot];
                slot_best = rank;
                a->index = slot << 8 | app;
                a->type = type;
                a->state = state;
                a->aid_len = aid <= sizeof(a->aid) ? (uint8_t)aid : 0;
                memset(a->aid, 0, sizeof(a->aid));
                memcpy(a->aid, v + at + 7, a->aid_len);
            }
            if (card == 1 && (type == 1 || type == 2) && rank > best) {
                best = rank;
                s->session = s->second_index == (slot << 8 | app) ? 2 : 0;
                s->bound = s->session == 2 || s->gw_index == (slot << 8 | app);
                s->slot = slot + 1;
                s->app_type = type;
                s->app_state = state;
                s->perso_state = v[at + 2];
                s->pin1_state = v[at + 8 + aid];
            }
            at += 14 + aid;
        }
    }
    if (at != n)
        return EINVAL;
    s->known = best != 0;
    return 0;
}

uint32_t mdm_sim_slot(uint32_t index) { return index == 0xffff ? 0 : (index >> 8) + 1; }

static bool app_is_usable(const struct mdm_sim_app *a)
{
    return a->type == 2 && a->aid_len >= 5 && (a->state == 1 || a->state == 7);
}

uint32_t mdm_sim_next(const struct mdm_sim *s, bool one, uint32_t *slot, uint8_t *out, uint32_t size, uint32_t *n)
{
    uint32_t first = mdm_sim_slot(s->gw_index), second = mdm_sim_slot(s->second_index), what = MDM_SIM_NOTHING, k = 0;
    const struct mdm_sim_app *a;

    *slot = *n = 0;
    if (one) {
        /* one card at a time: the one in use is the primary subscription, there is no other */
        *slot = s->known ? s->slot : 0;
        if (second)
            what = MDM_SIM_GIVE_SECOND;
        else if (*slot && app_is_usable(&s->of[*slot - 1]))
            what = !first ? MDM_SIM_TAKE_FIRST : first != *slot ? MDM_SIM_GIVE_FIRST : MDM_SIM_NOTHING;
    } else if (!first) {
        for (uint32_t i = 1; i <= 2 && !*slot; i++)
            if (i != second && app_is_usable(&s->of[i - 1]))
                *slot = i;
        what = *slot ? MDM_SIM_TAKE_FIRST : MDM_SIM_NOTHING;
    } else if (!second && first <= 2 && app_is_usable(&s->of[2 - first])) {
        *slot = 3 - first;
        what = MDM_SIM_TAKE_SECOND;
    }
    if (what == MDM_SIM_NOTHING || size < 5)
        return MDM_SIM_NOTHING;
    out[k++] = 0x01; /* session change: primary GW (0) or secondary GW (2); activate (1) or not */
    out[k++] = 2;
    out[k++] = 0;
    out[k++] = what == MDM_SIM_TAKE_SECOND || what == MDM_SIM_GIVE_SECOND ? 2 : 0;
    out[k++] = what == MDM_SIM_TAKE_FIRST || what == MDM_SIM_TAKE_SECOND;
    if (out[4]) {
        a = &s->of[*slot - 1];
        if (size < k + 5u + a->aid_len)
            return MDM_SIM_NOTHING;
        out[k++] = 0x10; /* the application: slot, identifier */
        out[k++] = (uint8_t)(2u + a->aid_len);
        out[k++] = 0;
        out[k++] = (uint8_t)*slot;
        out[k++] = a->aid_len;
        memcpy(out + k, a->aid, a->aid_len);
        k += a->aid_len;
    }
    *n = k;
    return what;
}
