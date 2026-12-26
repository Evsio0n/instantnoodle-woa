/* SPDX-License-Identifier: MIT */
#pragma once
#include <ntddk.h>
#include <stdint.h>
#include <stdbool.h>

#define OP8_QRTR_ABI   1u
#define OP8_QRTR_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN, 0x890, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define OP8_QRTR_NAME  L"\\Device\\Op8Qrtr"

enum qr_domain { QrSlpi, QrAdsp, QrDomainCount };

#define OP8_QRTR_SERVERS 64u

struct op8_qrtr_server {
    uint32_t service, instance, node, port;
    bool present;
};

struct qr_snapshot {
    struct op8_qrtr_server servers[OP8_QRTR_SERVERS];
    unsigned count, changes, dropped;
};
struct hk_qrtr_wire_datagram;

struct qr_api {
    ULONG size, version;
    NTSTATUS (*attach)(enum qr_domain domain, ULONG64 *token);
    void (*detach)(ULONG64 token);
    bool (*update)(ULONG64 token, bool add, uint32_t service, uint32_t instance, uint32_t node, uint32_t port);
    void (*forget)(ULONG64 token, uint32_t node, bool all);
    bool (*lookup)(ULONG64 token, bool by_address, uint32_t first, uint32_t second, struct op8_qrtr_server *out);
    bool (*snapshot)(ULONG64 token, struct qr_snapshot *out);
    bool (*bind)(ULONG64 token, uint32_t local_port, uint32_t node, uint32_t port);
    bool (*accept)(ULONG64 token, uint32_t local_port, uint32_t node, uint32_t port);
    bool (*decode)(ULONG64 token, const void *packet, unsigned bytes, unsigned maximum,
                   struct hk_qrtr_wire_datagram *out);
    void (*slpi_ready)(ULONG64 token);
};
