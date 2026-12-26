/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/sys/hk_qrtr_wire.h.
 * Modified 2026-12-18. See NOTICE.md and ../adsp/LICENSES/APSL-2.0.txt. */
/* QRTR packet fields. A decoded payload points into the caller's packet. */
#ifndef _SYS_HK_QRTR_WIRE_H_
#define _SYS_HK_QRTR_WIRE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HK_QRTR_WIRE_VERSION_1       1u
#define HK_QRTR_WIRE_VERSION_2       3u
#define HK_QRTR_WIRE_PORT_CONTROL    0xfffffffeu
#define HK_QRTR_WIRE_PORT_CONTROL_16 0xfffeu
#define HK_QRTR_WIRE_PORT_LEGACY     0xffffu

enum hk_qrtr_wire_type {
    HK_QRTR_WIRE_DATA = 1,
    HK_QRTR_WIRE_HELLO = 2,
    HK_QRTR_WIRE_BYE = 3,
    HK_QRTR_WIRE_NEW_SERVER = 4,
    HK_QRTR_WIRE_DEL_SERVER = 5,
    HK_QRTR_WIRE_DEL_CLIENT = 6,
    HK_QRTR_WIRE_RESUME_TX = 7,
    HK_QRTR_WIRE_NEW_LOOKUP = 10,
    HK_QRTR_WIRE_DEL_LOOKUP = 11,
};

struct hk_qrtr_wire_datagram {
    uint32_t version;
    uint32_t type;
    uint32_t from_node;
    uint32_t from_port;
    uint32_t to_node;
    uint32_t to_port;
    bool confirm;
    size_t header_length;
    size_t payload_length;
    const uint8_t *payload;
};

struct hk_qrtr_wire_control {
    uint32_t command;
    uint32_t words[4];
};

uint16_t hk_qrtr_wire_le16(const uint8_t *p);
uint32_t hk_qrtr_wire_le32(const uint8_t *p);
int hk_qrtr_wire_decode(const void *packet, size_t length, size_t max_payload, struct hk_qrtr_wire_datagram *out);
int hk_qrtr_wire_control_decode(const struct hk_qrtr_wire_datagram *datagram, struct hk_qrtr_wire_control *out);

#endif /* _SYS_HK_QRTR_WIRE_H_ */
