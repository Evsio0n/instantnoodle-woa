/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_fastrpc_wire.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Encode SensorsPD calls in caller-owned pages and decode apps_remotectl.open.
 * The caller supplies the DMA address and keeps the pages mapped. */
#include "hk_fastrpc_wire.h"

#include <string.h>

#define HK_FASTRPC_IOVA_BASE UINT64_C(0x80000000)
#define HK_FASTRPC_IOVA_SIZE UINT64_C(0x78000000)
#define HK_FASTRPC_IOVA_END  (HK_FASTRPC_IOVA_BASE + HK_FASTRPC_IOVA_SIZE)

#define HK_FASTRPC_ALIGN       128u
#define HK_FASTRPC_MAX_FDLIST  16u
#define HK_FASTRPC_MAX_CRCLIST 64u

uint32_t hk_fastrpc_scalars(unsigned method, unsigned in_bufs, unsigned out_bufs)
{
    return ((method & 0x1fu) << 24) | ((in_bufs & 0xffu) << 16) | ((out_bufs & 0xffu) << 8);
}

uint64_t hk_fastrpc_ctx(unsigned sequence, unsigned slot, unsigned pd)
{
    /* adsprpc's ctxtable index occupies bits 4..11. */
    return ((uint64_t)sequence << 12) | ((slot & 0xffu) << 4) | (pd & 0xfu);
}

static inline uint64_t hk_fastrpc_iova_tag(uint64_t iova, unsigned stream_id)
{
    return iova | ((uint64_t)(stream_id & 0xfu) << 32);
}

static inline bool hk_fastrpc_iova_valid(uint64_t iova)
{
    return iova >= HK_FASTRPC_IOVA_BASE && iova < HK_FASTRPC_IOVA_END;
}

static inline size_t hk_fastrpc_meta_size(unsigned nscalars)
{
    return nscalars * (sizeof(struct hk_fastrpc_remote_buf) + sizeof(struct hk_fastrpc_invoke_buf) +
                       sizeof(struct hk_fastrpc_phy_page)) +
           HK_FASTRPC_MAX_FDLIST * sizeof(uint64_t) + HK_FASTRPC_MAX_CRCLIST * sizeof(uint32_t) + sizeof(uint32_t);
}

size_t hk_fastrpc_align(size_t value) { return (value + HK_FASTRPC_ALIGN - 1u) & ~(HK_FASTRPC_ALIGN - 1u); }

/* Assemble one native ATTACH_SENSORS invocation into an already mapped
 * page. No translation or ownership is established by this encoder. */
bool hk_fastrpc_encode_attach(struct hk_fastrpc_invoke *message, uint8_t *arena, size_t capacity, uint64_t arena_va,
                              uint64_t iova, unsigned stream_id, unsigned job, unsigned slot, uint32_t tid,
                              uint32_t tgid)
{
    const size_t page_size = 4096;
    const size_t offset = hk_fastrpc_align(hk_fastrpc_meta_size(1));
    if (!message || !arena || capacity < page_size || !arena_va || (arena_va & (page_size - 1)) ||
        arena_va > UINT64_MAX - page_size || (iova & (page_size - 1)) || !hk_fastrpc_iova_valid(iova) ||
        stream_id < 0x541 || stream_id > 0x543 || slot > 255 || !tgid || !tid || offset + sizeof(tgid) > page_size)
        return false;

    uint64_t address = hk_fastrpc_iova_tag(iova, stream_id);
    struct hk_fastrpc_remote_buf arg = {arena_va + offset, sizeof(tgid)};
    struct hk_fastrpc_invoke_buf list = {1, 0};
    struct hk_fastrpc_phy_page page = {address, page_size};
    memset(arena, 0, page_size);
    memcpy(arena, &arg, sizeof(arg));
    memcpy(arena + sizeof(arg), &list, sizeof(list));
    memcpy(arena + sizeof(arg) + sizeof(list), &page, sizeof(page));
    memcpy(arena + offset, &tgid, sizeof(tgid));
    *message = (struct hk_fastrpc_invoke){.client_id = 0,
                                          .tid = (int32_t)tid,
                                          .ctx = hk_fastrpc_ctx(job, slot, HK_FASTRPC_SENSORS_PD),
                                          .handle = HK_FASTRPC_INIT_HANDLE,
                                          .scalars = hk_fastrpc_scalars(0, 1, 0),
                                          .addr = address,
                                          .size = page_size};
    return true;
}

size_t hk_listener_output_offset(void) { return hk_fastrpc_align(hk_fastrpc_align(hk_fastrpc_meta_size(4)) + 16); }

bool hk_fastrpc_encode_next_receive(struct hk_fastrpc_invoke *message, uint8_t *arena, size_t capacity,
                                    uint64_t arena_va, uint64_t iova, unsigned sid, uint32_t tgid, uint32_t tid,
                                    unsigned receive_size)
{
    if (!message || !arena || capacity < 4096 || !arena_va || (arena_va & 4095) || arena_va > UINT64_MAX - 4096 ||
        (iova & 4095) || !hk_fastrpc_iova_valid(iova) || sid < 0x541 || sid > 0x543 || !tgid || !tid)
        return false;
    const size_t in = hk_fastrpc_align(hk_fastrpc_meta_size(4));
    const size_t out = hk_listener_output_offset();
    const size_t payload = hk_fastrpc_align(out + 16);
    if (payload > 4096 || receive_size > 4096 - payload)
        return false;
    uint64_t addr = hk_fastrpc_iova_tag(iova, sid);
    struct hk_fastrpc_remote_buf args[4] = {
        {arena_va + in, 16}, {0, 0}, {arena_va + out, 16}, {receive_size ? arena_va + payload : 0, receive_size}};
    struct hk_fastrpc_invoke_buf lists[4] = {{1, 0}, {0, 1}, {1, 2}, {receive_size ? 1u : 0u, 3}};
    struct hk_fastrpc_phy_page pages[4] = {
        {addr, 4096}, {0, 0}, {addr, 4096}, {receive_size ? addr : 0, receive_size ? 4096u : 0u}};
    const uint32_t input[4] = {0, UINT32_MAX, 0, receive_size}; /* no previous callback */
    memset(arena, 0, 4096);
    memcpy(arena, args, sizeof(args));
    memcpy(arena + sizeof(args), lists, sizeof(lists));
    memcpy(arena + sizeof(args) + sizeof(lists), pages, sizeof(pages));
    memcpy(arena + in, input, sizeof(input));
    memset(arena + out, 0xff, 16); /* detect a missing result before using it */
    *message = (struct hk_fastrpc_invoke){.client_id = (int32_t)tgid,
                                          .tid = (int32_t)tid,
                                          .ctx = hk_fastrpc_ctx(3, 0, HK_FASTRPC_SENSORS_PD),
                                          .handle = HK_FASTRPC_LISTENER_HANDLE,
                                          .scalars = hk_fastrpc_scalars(4, 2, 2),
                                          .addr = addr,
                                          .size = 4096};
    return true;
}

/* Decode only the apps_remotectl.open signature. Length words can be
 * unaligned, particularly the output lengths after the terminating NUL. */
bool hk_listener_module_name(const uint8_t *buf, size_t n, char name[65])
{
    if (!buf || n < 33 || n > 256)
        return false;
    uint32_t prim, named, name_arg, error_max, out_prim, out_error;
    memcpy(&prim, buf, 4);
    memcpy(&named, buf + 8, 4);
    memcpy(&error_max, buf + 12, 4);
    memcpy(&name_arg, buf + 16, 4);
    if (prim != 8 || named < 2 || named > 65 || name_arg != named || n != 24u + named + 8 || buf[24 + named - 1])
        return false;
    memcpy(&out_prim, buf + 24 + named, 4);
    memcpy(&out_error, buf + 28 + named, 4);
    if (out_prim != 8 || out_error != error_max)
        return false;
    for (unsigned i = 0; i + 1 < named; i++) {
        unsigned c = buf[24 + i];
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return false;
    }
    memcpy(name, buf + 24, named);
    return true;
}

bool hk_fastrpc_encode_default_open(struct hk_fastrpc_invoke *message, uint8_t *page, size_t capacity, uint64_t va,
                                    uint64_t iova, uint32_t tgid, uint32_t tid)
{
    static const char module[] = "adsp_default_listener";
    if (!message || !page || capacity < 4096 || !va || (va & 4095) || va > UINT64_MAX - 4096 ||
        !hk_fastrpc_iova_valid(iova) || (iova & 4095) || !tgid || !tid)
        return false;
    uint64_t addr = hk_fastrpc_iova_tag(iova, 0x541);
    const unsigned offsets[] = {640, 768, HK_OPEN_RESULT_OFFSET, 1024};
    const unsigned sizes[] = {8, sizeof(module), 8, 255};
    const uint32_t primitive[] = {sizeof(module), 255};
    memset(page, 0, 4096);
    for (unsigned i = 0; i < 4; i++) {
        struct hk_fastrpc_remote_buf arg = {va + offsets[i], sizes[i]};
        struct hk_fastrpc_invoke_buf list = {1, i};
        struct hk_fastrpc_phy_page entry = {addr, 4096};
        memcpy(page + i * 16, &arg, sizeof(arg));
        memcpy(page + 64 + i * 8, &list, sizeof(list));
        memcpy(page + 96 + i * 16, &entry, sizeof(entry));
    }
    memcpy(page + 640, primitive, 8);
    memcpy(page + 768, module, sizeof(module));
    memset(page + HK_OPEN_RESULT_OFFSET, 0xff, 8);
    *message = (struct hk_fastrpc_invoke){.client_id = (int32_t)tgid,
                                          .tid = (int32_t)tid,
                                          .ctx = hk_fastrpc_ctx(4, 1, HK_FASTRPC_SENSORS_PD),
                                          .handle = 0,
                                          .scalars = hk_fastrpc_scalars(0, 2, 2),
                                          .addr = addr,
                                          .size = 4096};
    return true;
}
