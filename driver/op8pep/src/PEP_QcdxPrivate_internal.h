/* SPDX-License-Identifier: MIT */
/* PEP_QcdxPrivate_internal.h -- constants and types of PEP_QcdxPrivate.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>

#define QCDX_TAG 'xQ8O'

typedef NTSTATUS (*OP8_ENABLE_GFX_ACD)(UCHAR Enable);

typedef struct {
    INTERFACE Header;
    OP8_ENABLE_GFX_ACD EnableGfxAcd;
} OP8_ACD_INTERFACE;

C_ASSERT(sizeof(OP8_ACD_INTERFACE) == 40 && FIELD_OFFSET(OP8_ACD_INTERFACE, EnableGfxAcd) == 32);

typedef struct {
    ULONG Type; /* 1 */
    UCHAR Restricted;
    UCHAR Reserved[3];
} OP8_LTVR_RECORD;

C_ASSERT(sizeof(OP8_LTVR_RECORD) == 8);

/* msm_qmp.c struct mbox_desc, byte offsets. */
enum {
    D_MAGIC = 0x00,
    D_VERSION = 0x04,
    U_LINK = 0x0C,
    U_LINK_ACK = 0x10,
    U_CH = 0x14,
    U_CH_ACK = 0x18,
    U_SIZE = 0x1C,
    U_OFF = 0x20,
    M_LINK = 0x24,
    M_LINK_ACK = 0x28,
    M_CH = 0x2C,
    M_CH_ACK = 0x30,
    M_SIZE = 0x34,
    M_OFF = 0x38,
    D_END = 0x40
};

#define QMP_MAGIC   0x4d41494cu /* "MAIL" */
#define QMP_UP      0x0000FFFFu
#define QMP_DOWN    0xFFFF0000u
#define QMP_OPEN_MS 5000 /* msm_qmp QMP_TOUT_MS */
#define QMP_TX_MS   1000 /* msm_qmp QMP_TX_TOUT_MS */
#define QMP_BELL    1u

enum { QmpClosed, QmpNegotiating, QmpLinked, QmpConnecting, QmpConnected, QmpFailed };
