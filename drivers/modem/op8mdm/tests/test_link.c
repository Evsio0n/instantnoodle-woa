/* SPDX-License-Identifier: MIT */
/* core/link.c against two made-up config spaces: order of the writes, refusals, nothing else changed. */
#include <stdio.h>
#include <string.h>
#include "core/link.h"

static uint32_t space[4][0x400], failed, checks, writes, log_n;

static struct {
    unsigned s;
    uint32_t at, v;
} said[64];

static bool deaf;
#define CHECK(c)                                          \
    do {                                                  \
        checks++;                                         \
        if (!(c)) {                                       \
            failed++;                                     \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

static uint32_t r(void *c, unsigned s, uint32_t at)
{
    (void)c;
    CHECK(at < 0x1000 && !(at & 3));
    return space[s][at / 4];
}

static void w(void *c, unsigned s, uint32_t at, uint32_t v)
{
    (void)c;
    writes++;
    if (log_n < 64) {
        said[log_n].s = s;
        said[log_n].at = at;
        said[log_n++].v = v;
    }
    if (deaf)
        return;
    if (at == 0x80) {
        uint32_t st = space[s][at / 4] & 0xffff0000u;
        space[s][at / 4] = (st & ~(v & 0xc0000000u)) | (v & 0xffff);
    } else
        space[s][at / 4] = v;
}

static void fresh(void)
{
    memset(space, 0, sizeof(space));
    writes = log_n = 0;
    deaf = false;
    for (unsigned s = 0; s < 2; s++) {
        space[s][0] = s ? 0x030617cbu : 0x010b17cbu;
        space[s][0x34 / 4] = 0x40;
        space[s][0x40 / 4] = 0x5001;
        space[s][0x50 / 4] = 0x7005;
        space[s][0x70 / 4] = 0x00010;
        space[s][0x7c / 4] = 2u << 10 | 0x22;
        space[s][0x80 / 4] = 0xe0220040u;
        space[s][0x98 / 4] = 0;
        space[s][0x100 / 4] = 0x1f810001u;
        space[s][0x1f8 / 4] = 0x0001001eu;
        space[s][0x1fc / 4] = 0x28001f;
        space[s][0x200 / 4] = 0x00460000u;
    }
    space[2][0] = 0x365e;
    space[3][0xc0c / 4] = 7;
    space[3][0xc84 / 4] = 8;
    space[3][0xc88 / 4] = 9;
}

int main(void)
{
    struct mdm_link l = {0};
    struct mdm_link_ops o = {NULL, r, w};
    fresh();
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_DONE && l.root_control == 0x42 && l.end_control == 0x42 && l.caps == 0xff22);
    CHECK(space[0][0x80 / 4] == 0xe0220042u && space[2][0] == 0x365e &&
          space[0][0x98 / 4] == 0); /* the status bits are not cleared */
    CHECK(said[log_n - 2].s == MDM_LINK_ROOT && said[log_n - 1].s == MDM_LINK_END); /* on: the port first */
    log_n = 0;
    mdm_link_set(&l, &o, MDM_LINK_L1SS);
    CHECK(l.state == MDM_LINK_DONE && l.root_l1ss == 0x46000fu && l.end_l1ss == 0x46000fu && space[2][0] == 0x3656);
    CHECK(space[0][0x98 / 4] == 1u << 10 && space[1][0x98 / 4] == 1u << 10);
    CHECK(said[0].s == MDM_LINK_END && said[0].at == 0x80 && !(said[0].v & 3) && said[1].s == MDM_LINK_ROOT &&
          !(said[1].v & 3)); /* L1 off first */
    log_n = 0;
    mdm_link_set(&l, &o, MDM_LINK_OFF);
    CHECK(l.state == MDM_LINK_DONE && !(l.root_control & 3) && !(l.end_control & 3) && l.root_l1ss == 0x460000u &&
          l.end_l1ss == 0x460000u && said[0].s == MDM_LINK_END);
    mdm_link_count(&l, &o);
    CHECK(l.in_l1 == 7 && l.in_l11 == 8 && l.in_l12 == 9);
    fresh();
    space[1][0] = 0xffffffffu;
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_NOT_OURS && !writes);
    fresh();
    mdm_link_set(&l, &o, 3);
    CHECK(l.state == MDM_LINK_NOT_OURS && !writes);
    fresh();
    space[1][0x7c / 4] = 1u << 10;
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_NO_CAP && !writes);
    fresh();
    space[0][0x1fc / 4] = 0;
    mdm_link_set(&l, &o, MDM_LINK_L1SS);
    CHECK(l.state == MDM_LINK_NO_CAP && !writes);
    fresh();
    space[0][0x70 / 4] = 0x7001;
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_NO_CAP && !writes); /* a list that goes round */
    fresh();
    space[1][0x100 / 4] = 0x10010001u;
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_DONE && l.end_l1ss == 0xffffffffu);
    fresh();
    deaf = true;
    mdm_link_set(&l, &o, MDM_LINK_L1);
    CHECK(l.state == MDM_LINK_NOT_TAKEN);
    printf("%s test_link (%u checks)\n", failed ? "FAIL" : "PASS", checks);
    return failed != 0;
}
