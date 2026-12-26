/* SPDX-License-Identifier: MIT */
/* core/sim.c against made-up card statuses (no real card's bytes):
 * what the phone said without a card, a card whose USIM is not the subscription yet, the same bound and ready, a card
 * waiting for its PIN, two cards, and cut or over-long values. */
#include "core/mdm.h"
#include "core/sim.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                            \
        }                                                       \
    } while (0)

static uint8_t v[256];
static uint32_t n;

static void head(unsigned gw, unsigned slots)
{
    memset(v, 0xff, 8);
    v[0] = (uint8_t)gw;
    v[1] = (uint8_t)(gw >> 8);
    v[8] = (uint8_t)slots;
    n = 9;
}

static void slot(unsigned card, unsigned error, unsigned apps)
{
    uint8_t s[6] = {(uint8_t)card, 0, 3, 10, (uint8_t)error, (uint8_t)apps};
    memcpy(v + n, s, 6);
    n += 6;
}

static void app(unsigned type, unsigned state, unsigned perso, unsigned aid, uint8_t fill, unsigned pin1)
{
    uint8_t a[7] = {(uint8_t)type, (uint8_t)state, (uint8_t)perso, 0, 0, 0, (uint8_t)aid};
    memcpy(v + n, a, 7);
    n += 7;
    memset(v + n, fill, aid);
    n += aid;
    {
        uint8_t z[7] = {0, (uint8_t)pin1, 3, 10, 0, 3, 10};
        memcpy(v + n, z, 7);
        n += 7;
    }
}

/* what the parser would ask for next, both cards wanted */
static uint32_t next(const struct mdm_sim *s)
{
    uint8_t o[64];
    uint32_t slot, k;
    return mdm_sim_next(s, false, &slot, o, sizeof(o), &k);
}

static void second(uint32_t i)
{
    v[4] = (uint8_t)i;
    v[5] = (uint8_t)(i >> 8);
}

int main(void)
{
    struct mdm_sim s;
    uint8_t out[64];
    memset(&s, 0, sizeof(s));
    /* two slots, each "error 3" (no card answered), no applications */
    head(0xffff, 2);
    slot(2, 3, 0);
    slot(2, 3, 0);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.slots == 2 && s.card_state[0] == 2 && s.card_error[1] == 3 && !s.known &&
          next(&s) == MDM_SIM_NOTHING);
    /* a card in slot 1: USIM detected, an ISIM after it; nothing is the subscription */
    head(0xffff, 2);
    slot(1, 0, 2);
    app(2, 1, 0, 16, 0xa1, 2);
    app(5, 1, 0, 16, 0xa2, 0);
    slot(0, 0, 0);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && !s.bound && s.slot == 1 && s.app_type == 2 && s.app_state == 1 &&
          s.pin1_state == 2 && s.of[0].aid_len == 16 && s.of[0].aid[0] == 0xa1 && s.of[0].aid[15] == 0xa1 &&
          s.card_state[1] == 0 && s.card_apps[0] == 2 && next(&s) == MDM_SIM_TAKE_FIRST);
    /* its request: 01 02 00 00 01 | 10 12 00 01 10 <16 bytes> */
    {
        static const uint8_t want[10] = {0x01, 2, 0, 0, 1, 0x10, 18, 0, 1, 16};
        uint32_t k, at_slot;
        CHECK(mdm_sim_next(&s, false, &at_slot, out, sizeof(out), &k) == MDM_SIM_TAKE_FIRST && at_slot == 1 &&
              k == 26 && memcmp(out, want, 10) == 0 && out[10] == 0xa1 && out[25] == 0xa1);
        CHECK(mdm_sim_next(&s, false, &at_slot, out, 25, &k) == MDM_SIM_NOTHING && k == 0);
    }
    /* the same once bound (index 0x0000 = slot 1, application 1) and ready: nothing to ask */
    head(0x0000, 2);
    slot(1, 0, 2);
    app(2, 7, 2, 16, 0xa1, 2);
    app(5, 1, 0, 16, 0xa2, 0);
    slot(0, 0, 0);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && s.bound && s.app_state == 7 && s.perso_state == 2 &&
          next(&s) == MDM_SIM_NOTHING);
    /* a card that waits for its PIN: never provisioned by us, never unlocked by us */
    head(0xffff, 1);
    slot(1, 0, 1);
    app(2, 2, 0, 16, 0xa1, 1);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && s.app_state == 2 && s.pin1_state == 1 &&
          next(&s) == MDM_SIM_NOTHING);
    /* two cards: the second slot's USIM is the subscription (index 0x0100) and wins over a ready SIM in slot 1 */
    head(0x0100, 2);
    slot(1, 0, 1);
    app(1, 7, 2, 0, 0, 2);
    slot(1, 0, 1);
    app(2, 1, 0, 12, 0xb3, 2);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && s.bound && s.slot == 2 && s.app_type == 2 &&
          s.of[1].aid_len == 12 && next(&s) == MDM_SIM_NOTHING);
    { /* two USIMs: the first slot's the first subscription, then the other the second; the chosen one is told of */
        static const uint8_t take2[10] = {0x01, 2, 0, 2, 1, 0x10, 14, 0, 2, 12}, give1[5] = {0x01, 2, 0, 0, 0},
                             give2[5] = {0x01, 2, 0, 2, 0};
        uint32_t k, at_slot;
        head(0xffff, 2);
        slot(1, 0, 1);
        app(2, 1, 0, 16, 0xa1, 2);
        slot(1, 0, 1);
        app(2, 7, 0, 12, 0xb3, 2);
        CHECK(mdm_sim_parse(&s, v, n) == 0 &&
              mdm_sim_next(&s, false, &at_slot, out, sizeof(out), &k) == MDM_SIM_TAKE_FIRST && at_slot == 1 &&
              out[3] == 0);
        head(0x0000, 2);
        slot(1, 0, 1);
        app(2, 7, 0, 16, 0xa1, 2);
        slot(1, 0, 1);
        app(2, 1, 0, 12, 0xb3, 2);
        CHECK(mdm_sim_parse(&s, v, n) == 0 && s.slot == 1 && s.session == 0 &&
              mdm_sim_next(&s, false, &at_slot, out, sizeof(out), &k) == MDM_SIM_TAKE_SECOND && at_slot == 2 &&
              k == 22 && memcmp(out, take2, 10) == 0 && out[10] == 0xb3);
        second(0x0100);
        s.want = 2;
        CHECK(mdm_sim_parse(&s, v, n) == 0 && s.want == 2 && s.slot == 2 && s.bound && s.session == 2 &&
              next(&s) == MDM_SIM_NOTHING && mdm_sim_slot(s.gw_index) == 1 && mdm_sim_slot(s.second_index) == 2 &&
              mdm_sim_slot(0xffff) == 0);
        /* one card at a time: the second given back, then the first, then the chosen one taken */
        CHECK(mdm_sim_next(&s, true, &at_slot, out, sizeof(out), &k) == MDM_SIM_GIVE_SECOND && k == 5 &&
              memcmp(out, give2, 5) == 0);
        second(0xffff);
        CHECK(mdm_sim_parse(&s, v, n) == 0 && s.slot == 2 && !s.bound &&
              mdm_sim_next(&s, true, &at_slot, out, sizeof(out), &k) == MDM_SIM_GIVE_FIRST && k == 5 &&
              memcmp(out, give1, 5) == 0);
        v[0] = v[1] = 0xff;
        CHECK(mdm_sim_parse(&s, v, n) == 0 &&
              mdm_sim_next(&s, true, &at_slot, out, sizeof(out), &k) == MDM_SIM_TAKE_FIRST && at_slot == 2 &&
              out[3] == 0);
        /* the first card pulled while the second stands: the second stays, nothing is asked; another card in slot 1
         * is the first */
        head(0xffff, 2);
        slot(0, 0, 0);
        slot(1, 0, 1);
        app(2, 7, 0, 12, 0xb3, 2);
        second(0x0100);
        CHECK(mdm_sim_parse(&s, v, n) == 0 && s.slot == 2 && s.session == 2 && next(&s) == MDM_SIM_NOTHING);
        head(0xffff, 2);
        slot(1, 0, 1);
        app(2, 1, 0, 16, 0xa1, 2);
        slot(1, 0, 1);
        app(2, 7, 0, 12, 0xb3, 2);
        second(0x0100);
        CHECK(mdm_sim_parse(&s, v, n) == 0 && next(&s) == MDM_SIM_TAKE_FIRST);
        /* the second card waits for its PIN: left alone */
        head(0x0000, 2);
        slot(1, 0, 1);
        app(2, 7, 0, 16, 0xa1, 2);
        slot(1, 0, 1);
        app(2, 2, 0, 12, 0xb3, 1);
        CHECK(mdm_sim_parse(&s, v, n) == 0 && next(&s) == MDM_SIM_NOTHING);
        s.want = 0;
    }
    /* an old SIM (no USIM): present, nothing we ask for */
    head(0xffff, 1);
    slot(1, 0, 1);
    app(1, 1, 0, 0, 0, 2);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && s.app_type == 1 && next(&s) == MDM_SIM_NOTHING);
    /* an identifier longer than we keep: read past, not kept, so never sent */
    head(0xffff, 1);
    slot(1, 0, 1);
    app(2, 1, 0, 40, 0xc4, 2);
    CHECK(mdm_sim_parse(&s, v, n) == 0 && s.known && s.of[0].aid_len == 0 && next(&s) == MDM_SIM_NOTHING);
    /* cut values and a tail: refused whole */
    head(0xffff, 2);
    slot(1, 0, 2);
    app(2, 1, 0, 16, 0xa1, 2);
    app(5, 1, 0, 16, 0xa2, 0);
    slot(0, 0, 0);
    for (uint32_t cut = 0; cut < n; cut++)
        CHECK(mdm_sim_parse(&s, v, cut) == EINVAL && !s.known);
    v[n] = 0;
    CHECK(mdm_sim_parse(&s, v, n + 1) == EINVAL);
    head(0xffff, 0);
    CHECK(mdm_sim_parse(&s, v, n) == EINVAL);
    printf("PASS test_sim\n");
    return 0;
}
