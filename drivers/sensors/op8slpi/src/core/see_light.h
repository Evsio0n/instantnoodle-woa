/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_see_light.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSES/APSL-2.0.txt. */
/* SEE request encoding, event framing and attribute decoding. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

enum { SL_MAX_UID = 8, SL_MAX_RATES = 24, SL_MAX_QMI = 1032 };

struct sl_uid {
    uint64_t lo, hi;
};

struct sl_span {
    const uint8_t *p;
    size_t n;
};

struct sl_field {
    unsigned number, wire;
    uint64_t word;
    struct sl_span bytes;
};

struct sl_event {
    uint32_t id;
    uint64_t ticks;
    struct sl_span payload;
};

struct sl_events {
    uint64_t client;
    struct sl_uid source;
    unsigned count;
    struct sl_event event[16];
};

struct sl_lookup {
    unsigned count;
    struct sl_uid uids[SL_MAX_UID];
};

enum {
    SL_NAME = 0,
    SL_VENDOR = 1,
    SL_TYPE = 2,
    SL_AVAILABLE = 3,
    SL_API = 5,
    SL_RATES = 6,
    SL_STREAM = 16,
    SL_HW = 18,
    SL_RIGID = 19,
    SL_PHYSICAL = 21
};

struct sl_attrs {
    struct sl_uid source;
    uint32_t present;
    char name[64], vendor[64], type[48], api[4][64];
    unsigned api_count;
    bool extra_api;
    uint64_t hw, rigid[8], stream;
    unsigned rigid_count, rate_count;
    uint32_t rates[SL_MAX_RATES];
    bool available, physical, als_api;
};

enum sl_mode { SL_UNKNOWN, SL_ON_CHANGE, SL_STREAMING };

struct sl_config {
    struct sl_uid source;
    enum sl_mode mode;
    uint32_t rate_binary32;
};

uint16_t sl_u16(const uint8_t *p);
uint32_t sl_u32(const uint8_t *p);
uint64_t sl_u64(const uint8_t *p);
bool sl_equal(struct sl_uid a, struct sl_uid b);
bool sl_nonzero(struct sl_uid a);
bool sl_field(struct sl_span *in, struct sl_field *f);
bool sl_uid(struct sl_span in, struct sl_uid *out);
bool sl_str_eq(struct sl_span b, const char *want);
bool sl_indication(const uint8_t *p, size_t n, struct sl_events *out);
bool sl_lookup_named_event(struct sl_uid source, const struct sl_event *e, const char *datatype, struct sl_lookup *out);
uint32_t sl_bit(unsigned n);
bool sl_attributes(struct sl_uid expected, struct sl_uid source, const struct sl_event *e, struct sl_attrs *out);
void sl_le16(uint8_t *p, unsigned v);
void sl_le32(uint8_t *p, uint32_t v);
void sl_le64(uint8_t *p, uint64_t v);
size_t sl_request(uint8_t *out, size_t cap, uint16_t txn, struct sl_uid uid, uint32_t mid, uint32_t rate);
size_t sl_attribute_request(uint8_t *out, size_t cap, uint16_t txn, struct sl_uid uid);
size_t sl_config_request(uint8_t *out, size_t cap, uint16_t txn, const struct sl_config *c);
