/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_fastrpc_wire.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSES/APSL-2.0.txt. */
/* Encode SensorsPD calls in caller-owned pages and decode apps_remotectl.open. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HK_FASTRPC_SENSORS_PD            2u
#define HK_FASTRPC_INIT_HANDLE           1u
#define HK_FASTRPC_LISTENER_HANDLE       3u
#define HK_FASTRPC_LISTENER_INIT2_METHOD 3u

/* Linux FastRPC's rpmsg invoke descriptor (40 bytes on arm64). */
struct hk_fastrpc_invoke {
    int32_t client_id;
    int32_t tid;
    uint64_t ctx;
    uint32_t handle;
    uint32_t scalars;
    uint64_t addr;
    uint64_t size;
} __attribute__((packed));

struct hk_fastrpc_remote_buf {
    uint64_t pv;
    uint64_t len;
} __attribute__((packed));

struct hk_fastrpc_invoke_buf {
    uint32_t num;
    uint32_t pgidx;
} __attribute__((packed));

struct hk_fastrpc_phy_page {
    uint64_t addr;
    uint64_t size;
} __attribute__((packed));

_Static_assert(sizeof(struct hk_fastrpc_invoke) == 40, "FastRPC invoke size");
_Static_assert(sizeof(struct hk_fastrpc_remote_buf) == 16, "remote arg size");
_Static_assert(sizeof(struct hk_fastrpc_invoke_buf) == 8, "invoke buf size");
_Static_assert(sizeof(struct hk_fastrpc_phy_page) == 16, "page info size");

/* listener.next2 reports the callback header and its required input size. */
struct hk_listener_work {
    uint32_t ctx, handle, scalars;
    int32_t required;
};

_Static_assert(sizeof(struct hk_listener_work) == 16, "listener primitive output");

/* 896..2047: incoming callback including its wire framing. 2048..4095:
 * outgoing reply to the previous callback. Neither can overlap descriptors. */
#define HK_LISTENER_RX_CAP 1152u
/* Native SDSP remotectl_open uses a 255-byte diagnostic string. */
#define HK_OPEN_RESULT_OFFSET 896u

uint32_t hk_fastrpc_scalars(unsigned method, unsigned in_bufs, unsigned out_bufs);
uint64_t hk_fastrpc_ctx(unsigned sequence, unsigned slot, unsigned pd);
size_t hk_fastrpc_align(size_t value);
bool hk_fastrpc_encode_attach(struct hk_fastrpc_invoke *message, uint8_t *arena, size_t capacity, uint64_t arena_va,
                              uint64_t iova, unsigned stream_id, unsigned job, unsigned slot, uint32_t tid,
                              uint32_t tgid);
size_t hk_listener_output_offset(void);
bool hk_fastrpc_encode_next_receive(struct hk_fastrpc_invoke *message, uint8_t *arena, size_t capacity,
                                    uint64_t arena_va, uint64_t iova, unsigned sid, uint32_t tgid, uint32_t tid,
                                    unsigned receive_size);
bool hk_listener_module_name(const uint8_t *buf, size_t n, char name[65]);
bool hk_fastrpc_encode_default_open(struct hk_fastrpc_invoke *message, uint8_t *page, size_t capacity, uint64_t va,
                                    uint64_t iova, uint32_t tgid, uint32_t tid);
