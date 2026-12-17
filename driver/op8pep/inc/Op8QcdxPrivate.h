/* 2026-12-14: qcpep 39fafcd6 private surface
 * that qcdx r21 uses, for native QCOM2519 builds only:
 *   \Device\QCOM_PEPDriver                 (qcpep EvtDeviceAdd 0x14020DD20)
 *   ACD query interface ff4f9890, 40 B v1  (qcpep 0x140145FF0, AOP QMP)
 *   IOCTL 0x88882098 + \Callback\PEPLTVRGFXRestrictionCB (qcpep 0x14022FEA0)
 * Spec, evidence and test plan: project notes */
#pragma once
#include <ntddk.h>
#include <wdf.h>

#define OP8_QCDX_IOCTL_LTVR 0x88882098u

/* LTVR (low-temperature voltage restriction) for GFX. The thermal owner
 * provides the real state; without a source the IOCTL fails as before. */
typedef BOOLEAN (*OP8_LTVR_SOURCE)(_Out_ UCHAR *Restricted);

enum {
    Op8QcdxNamed      = 0x0001,  /* \Device\QCOM_PEPDriver assigned */
    Op8QcdxIntrOk     = 0x0002,  /* PEP0.INTR evaluated and parsed */
    Op8QcdxMapped     = 0x0004,  /* AOP message RAM and doorbell mapped */
    Op8QcdxMagicOk    = 0x0008,  /* message RAM reads "MAIL", version 1 */
    Op8QcdxAcdIface   = 0x0010,  /* ACD interface published */
    Op8QcdxQueue      = 0x0020,  /* LTVR IOCTL queue created */
    Op8QcdxLtvrObject = 0x0040,  /* LTVR callback object created */
    Op8QcdxAdopted    = 0x0100,  /* channel was already open this boot */
    Op8QcdxNegotiated = 0x0200,  /* link and channel opened by op8pep */
    Op8QcdxQmpFailed  = 0x0400,  /* open failed; no further AOP traffic */
};

typedef struct {
    ULONG version;               /* 1 */
    ULONG flags;
    NTSTATUS intr;
    ULONG intrCount;
    ULONG msgramPhys, msgramSize, doorbellPhys;
    ULONG magic, qmpVersion;
    ULONG qmpState;
    NTSTATUS qmpOpen;
    ULONG acdCalls, acdLast;     /* acdLast 0xFF until the first call */
    NTSTATUS acdStatus;
    ULONG ltvrQueries, ltvrNotifies, ltvrRejected;
    NTSTATUS ltvrLast;
    ULONG rxDropped;
    ULONG ucoreLink, ucoreCh, ucoreChAck;
    ULONG mcoreLink, mcoreLinkAck, mcoreCh, mcoreChAck;
    ULONG txOffset, txSize;
} OP8_QCDX_STATUS;

/* Before WdfDeviceCreate. Only for the QCOM2519 devnode (qcpep absent). */
NTSTATUS Op8QcdxNameDevice(_Inout_ PWDFDEVICE_INIT Init);
/* After WdfDeviceCreate. Failure leaves qcdx on its degraded path. */
NTSTATUS Op8QcdxAdd(_In_ WDFDEVICE Device);
/* Device cleanup. */
VOID Op8QcdxCleanup(VOID);
VOID Op8QcdxSetLtvrSource(_In_opt_ OP8_LTVR_SOURCE Source);
NTSTATUS Op8QcdxLtvrChanged(VOID);
VOID Op8QcdxGetStatus(_Out_ OP8_QCDX_STATUS *Out);
