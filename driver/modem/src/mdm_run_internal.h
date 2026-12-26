/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_run_internal.h -- constants and types of mdm_run.c */
#pragma once

#define QUEUE   32
#define PACKET  0x2000u
#define QMI_WDS 1u
#define QMI_WDA 0x1au

/* with two subscriptions the modem answers Get Serving System (0x24) and Get Signal
   Strength (0x20) for the first one, whichever client asks (measured: the second card was in service and had its IMS,
   and 0x24 went on saying "searching" as for the first). Get System Info (0x4d) and Get Signal Info (0x4f) are the asking
   client's own. A radio's status TLV (2: full service) and its system TLV: the domain (bit 1: packets), roaming, why refused,
   the network's code. The code goes to Windows only; the area and the cell are not looked at. */
struct system_now {
    uint32_t reg, ps, roaming, radio, cause;
    char id[7];
};

#define PIPE_LATER 4u
