/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_rpc_call.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
#pragma once
#include "hk_fastrpc_wire.h"

/* One in-flight SensorsPD call. RX_DONE retires a GLINK packet.
 * The matching FastRPC reply signals completion of the call. */
struct sg_rpc_call {
    struct hk_fastrpc_invoke message;
    uint32_t peer_id, fill, remaining;
    uint8_t response[64];
    bool prepared, have_peer, offered, sent, tx_done, completed;
    int32_t retval;
};
