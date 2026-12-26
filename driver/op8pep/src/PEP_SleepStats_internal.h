/* SPDX-License-Identifier: MIT */
/* PEP_SleepStats_internal.h -- constants and types of PEP_SleepStats.c */
#pragma once

enum {
    OP8_SLEEP_NOT_READ = 0,
    OP8_SLEEP_OK = 1,
    OP8_SLEEP_MAP_OFFSET = 2,
    OP8_SLEEP_OFFSET_RANGE = 3,
    OP8_SLEEP_MAP_RECORDS = 4,
    OP8_SLEEP_NOT_PASSIVE = 5
};

#define OP8_SLEEP_OFFSET_PAGE  0x0c3f0000ULL /* holds offset_addr 0xc3f0004 (rpm) and 0xc3f001c (ddr) */
#define OP8_SLEEP_BASE         0x0c300000ULL /* phys_addr_base */
#define OP8_SLEEP_REGION_END   0x0c400000ULL /* records must stay in AOSS message RAM */
#define OP8_SLEEP_RECORDS      3
#define OP8_SLEEP_RECORD_WORDS 8
