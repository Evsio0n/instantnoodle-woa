/* SPDX-License-Identifier: MIT */
/*
 * Interfaces for qcdx that are not part of any public header (PEP_QcdxPrivate.c): the device name
 * \Device\QCOM_PEPDriver, the ACD query interface and the LTVR IOCTL.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>

#define OP8_QCDX_IOCTL_LTVR 0x88882098u

/* LTVR (low-temperature voltage restriction) for GFX. The thermal owner
 * provides the real state; without a source the IOCTL fails as before. */
typedef BOOLEAN (*OP8_LTVR_SOURCE)(_Out_ UCHAR *Restricted);

enum {
    Op8QcdxNamed = 0x0001,      /* \Device\QCOM_PEPDriver assigned */
    Op8QcdxIntrOk = 0x0002,     /* PEP0.INTR evaluated and parsed */
    Op8QcdxMapped = 0x0004,     /* AOP message RAM and doorbell mapped */
    Op8QcdxMagicOk = 0x0008,    /* message RAM reads "MAIL", version 1 */
    Op8QcdxAcdIface = 0x0010,   /* ACD interface published */
    Op8QcdxQueue = 0x0020,      /* LTVR IOCTL queue created */
    Op8QcdxLtvrObject = 0x0040, /* LTVR callback object created */
    Op8QcdxAdopted = 0x0100,    /* channel was already open this boot */
    Op8QcdxNegotiated = 0x0200, /* link and channel opened by op8pep */
    Op8QcdxQmpFailed = 0x0400,  /* open failed; nothing more is sent to the AOP */
};

typedef struct {
    ULONG version; /* 1 */
    ULONG flags;
    NTSTATUS intr;
    ULONG intrCount;
    ULONG msgramPhys, msgramSize, doorbellPhys;
    ULONG magic, qmpVersion;
    ULONG qmpState;
    NTSTATUS qmpOpen;
    ULONG acdCalls, acdLast; /* acdLast 0xFF until the first call */
    NTSTATUS acdStatus;
    ULONG ltvrQueries, ltvrNotifies, ltvrRejected;
    NTSTATUS ltvrLast;
    ULONG rxDropped;
    ULONG ucoreLink, ucoreCh, ucoreChAck;
    ULONG mcoreLink, mcoreLinkAck, mcoreCh, mcoreChAck;
    ULONG txOffset, txSize;
} OP8_QCDX_STATUS;

NTSTATUS Op8QcdxNameDevice(_Inout_ PWDFDEVICE_INIT Init);
/* After WdfDeviceCreate. Failure leaves qcdx on its degraded path. */
NTSTATUS Op8QcdxAdd(_In_ WDFDEVICE Device);
/* Device cleanup. */
VOID Op8QcdxCleanup(VOID);
NTSTATUS Op8QcdxLtvrChanged(VOID);
