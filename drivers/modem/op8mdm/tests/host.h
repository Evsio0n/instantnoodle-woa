/* SPDX-License-Identifier: MIT */
/* The platform of the tests: partitions are image files on the Mac. */
#pragma once
#include "core/mdm.h"
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static FILE *host_parts[MDM_PARTS];
static int host_quiet;

static void host_say(void *ctx, const char *line)
{
    if (!host_quiet)
        printf("  | %s\n", line);
}

static int host_part_read(void *ctx, unsigned part, uint64_t off, void *dst, uint32_t len)
{
    if (!host_parts[part] || fseeko(host_parts[part], (off_t)off, SEEK_SET) ||
        fread(dst, 1, len, host_parts[part]) != len)
        return EIO;
    return 0;
}

static void *host_alloc(void *ctx, size_t n) { return calloc(1, n); }

static void host_free(void *ctx, void *p, size_t n) { free(p); }

static uint64_t host_ns(void *ctx)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

static void host_sleep(void *ctx, unsigned us) { usleep(us); }

static bool host_stopping(void *ctx) { return false; }
static struct mdm_platform host_platform = {
    .say = host_say,
    .part_read = host_part_read,
    .alloc = host_alloc,
    .free = host_free,
    .nanoseconds = host_ns,
    .sleep_us = host_sleep,
    .stopping = host_stopping,
};

static int host_open_part(unsigned part, const char *path)
{
    host_parts[part] = fopen(path, "rb");
    if (!host_parts[part])
        return -1;
    fseeko(host_parts[part], 0, SEEK_END);
    host_platform.part_bytes[part] = (uint64_t)ftello(host_parts[part]);
    return 0;
}

#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                            \
        }                                                       \
    } while (0)
