/* SPDX-License-Identifier: MIT */
/* mdm_run against a device that does not answer (BHIOFF 0, then a dead link):
 * it must stop cleanly at the right stage; and how much device memory hk_mhi_init asks for (the driver's pool size). */
#include "host.h"
#include "core/run.h"

static uint64_t pool_used, pool_base = 0x80000000u;
static uint32_t regs_value;

static uint32_t op_read(void *c, uint32_t off) { return regs_value; }

static void op_write(void *c, uint32_t off, uint32_t v) {}

static void *op_alloc(void *c, size_t n, size_t align, uint64_t *addr)
{
    uint64_t at = (pool_base + pool_used + align - 1) & ~(uint64_t)(align - 1);
    pool_used = at + n - pool_base;
    *addr = at;
    return calloc(1, n);
}

static uint64_t op_ns(void *c) { return host_ns(c); }

static void op_lock(void *c) {}

static void op_pause(void *c, unsigned us) { usleep(us); }

static void op_random(void *c, void *b, size_t n) { memset(b, 7, n); }

static void op_say(void *c, const char *l)
{
    if (!host_quiet)
        printf("  | mhi: %s\n", l);
}

static void op_status(void *c, enum hk_mhi_status s) { mdm_status(s); }

static void op_receive(void *c, unsigned ch, const void *d, size_t n) { mdm_receive(ch, d, n); }
static const struct hk_mhi_ops ops = {.read = op_read,
                                      .write = op_write,
                                      .dma_alloc = op_alloc,
                                      .nanoseconds = op_ns,
                                      .lock = op_lock,
                                      .unlock = op_lock,
                                      .pause = op_pause,
                                      .random = op_random,
                                      .say = op_say,
                                      .status = op_status,
                                      .receive = op_receive};
static unsigned reports;
static uint32_t last_stage;

static void report(void *c, const struct mdm_result *r)
{
    reports++;
    last_stage = r->stage;
}

static int stop_after;

static bool stopping(void *c) { return stop_after-- <= 0; }

static unsigned readies, takes, gives;

static void ready(void *c) { readies++; }

/* Windows' OPEN, once */
static uint32_t take(void *c, uint8_t *m, uint32_t size)
{
    static const uint8_t open[16] = {1, 0, 0, 0, 16, 0, 0, 0, 5, 0, 0, 0, 0, 0x10, 0, 0};
    if (takes++)
        return 0;
    memcpy(m, open, 16);
    return 16;
}

/* the answer: OPEN_DONE, failure */
static void give(void *c, const uint8_t *m, uint32_t n)
{
    static const uint8_t refused[16] = {1, 0, 0, 0x80, 16, 0, 0, 0, 5, 0, 0, 0, 2, 0, 0, 0};
    CHECK(n == 16 && memcmp(m, refused, 16) == 0);
    gives++;
}

int main(int argc, char **argv)
{
    static struct mdm_result r;
    CHECK(argc == 2 && host_open_part(MDM_PART_MODEM, argv[1]) == 0);
    host_platform.report = report;
    host_platform.dma_start = pool_base;
    host_platform.dma_stop = pool_base + (16u << 20) - 1;
    host_platform.stopping = stopping;
    host_platform.ready = ready;
    stop_after = 1000000;
    regs_value = 0; /* BHIOFF 0: "no BHI" */
    mdm_run(&r, &host_platform, &ops, NULL, 30);
    printf("device memory asked: %llu bytes (%.2f MB)\n", (unsigned long long)pool_used, pool_used / 1048576.0);
    CHECK(r.stage == MDM_STAGE_MHI && r.error == ENODEV && r.sbl_bytes == 547904 && reports >= 3 &&
          last_stage == MDM_STAGE_MHI);
    printf("sbl1.mbn word sum %u\n", r.sbl_sum);
    /* no modem partition: stops at once */
    host_platform.part_bytes[MDM_PART_MODEM] = 0;
    mdm_run(&r, &host_platform, &ops, NULL, 30);
    CHECK(r.stage == MDM_STAGE_NONE && r.error == ENODEV && r.version == 7);
    /* D6: the start is always reported over (so the driver stops waiting), and with no modem Windows' OPEN is
     * refused */
    CHECK(readies == 2);
    host_platform.mbim_take = take;
    host_platform.mbim_give = give;
    stop_after = 3;
    mdm_idle(&r, &host_platform);
    CHECK(takes >= 1 && gives == 1 && r.mbim_in == 1 && r.mbim_out == 1 && r.mbim_opens == 1 && r.mbim_open == 0);
    printf("PASS test_run\n");
    return 0;
}
