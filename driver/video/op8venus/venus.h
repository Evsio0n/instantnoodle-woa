/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Private interface between the device, platform and HFI session. Only the
   decoder thread accesses CTX. SRV_REQ crosses threads via Work and Done. */
#ifdef _KERNEL_MODE
#include <ntifs.h>
#else
#include "host_shim.h"
#endif
#include "hfi_queue.h"
#include "hfi_pkt.h"
#include "venus_result.h"

#define QUEUE_BYTES 0x300000ULL
#define INPUT_BUFS 8u                  /* compressed frames in flight */
#define OUT_MAX 64u                    /* returned pictures waiting for ServeOne */
C_ASSERT(QUEUE_BYTES == VenusArenaBytes);
#define MAIN_DEADLINE_US 40000000ULL
#define DEFAULT_FW_DEBUG (HFI_DEBUG_MSG_HIGH | HFI_DEBUG_MSG_ERROR | HFI_DEBUG_MSG_FATAL)
#define NO_BUF 0xFFFFFFFFu
#define DSB() __asm__ volatile("dsb sy" ::: "memory")

/* Venus registers used by the HFI transport and platform. */
#define CPU_CS_A2HSOFTINTCLR 0xA001C
#define CPU_IC_SOFTINT 0xA0150
#define WRAPPER_INTR_STATUS 0xB000C
#define INTR_A2HCPU 0x4u
#define INTR_A2HWD 0x8u

typedef union {
    INTERFACE Header;
    ULONG_PTR Slots[0x190 / sizeof(ULONG_PTR)];
} VIDEO_INTERFACE_V0;
C_ASSERT(sizeof(VIDEO_INTERFACE_V0) == 0x190);

typedef struct {
    PVOID Reservation;
    PMDL Mdl;
    BOOLEAN Backed;
    volatile UCHAR *Va;
    ULONG64 Dev, Bytes;
} VCM_ARENA;

typedef struct {
    VIDEO_INTERFACE_V0 *If;
    PVOID Ctx;
    PUCHAR Cb, Gr1;
    PUCHAR B60, G0;                 /* firmware bank 60 and GR0, for the CTRL_INIT fault watch */
    BOOLEAN Powered, Active;
    PVOID Window, Avcm;
    VCM_ARENA Q, B;
    VCM_ARENA P;                    /* cached NV12 output pictures (OUTPUT2) */
} VCM_STATE;

typedef struct { PUCHAR Page[3]; } VENUS_IO;

enum { IntScratch, IntScratch1, IntScratch2, IntPersist, IntPersist1, IntCount };

typedef struct {
    VD4_RESULT *r;
    VCM_STATE *v;
    VENUS_HFI_QUEUES *q;
    VENUS_IO io;
    uint32_t *rx, *tx;
    ULONG64 t0, deadline, etbUs;
    BOOLEAN fatal, expired, sessionError;
    BOOLEAN nrActive[3];
    ULONG nrRead[3];
    ULONG64 nrSince[3];
    ULONG wantType;
    BOOLEAN got;
    ULONG gotError;
    ULONG sid;
    ULONG bump;
    ULONG intBuf[IntCount];        /* BufTable index of each internal buffer, NO_BUF if none */
    BOOLEAN intSet[IntCount];      /* currently given to the firmware */
    ULONG dpbFirst, opbFirst, inFirst;
    ULONG codedWidth, codedHeight; /* OPEN dimensions before capture alignment */
    ULONG64 arenaBytes;
    ULONG nextFrame;               /* tag for the next input packet */
    BOOLEAN inBusy[INPUT_BUFS];
    ULONG inFrame[INPUT_BUFS];
    BOOLEAN opbFw[32];             /* output buffer k is with the firmware */
    BOOLEAN opbHeld[32];           /* returned READONLY: the firmware still reads it as a reference (vdec.c:1462) */
    uint32_t out[OUT_MAX][FBD_WORDS];
    ULONG outUs[OUT_MAX], outRead, outWrite;
    ULONG sentUs;                  /* Since() at the most recent submission */
    ULONG dpbSize, opbSize, inputSize;
    ULONG codec;                   /* HFI_VIDEO_CODEC_VP9, _H264 or _HEVC */
    ULONG width, height;           /* capture (output) size given to the firmware */
    ULONG64 watchFlushUs;           /* last CTRL_INIT trace checkpoint */
    struct SRV_REQ *req;            /* the request being served */
    ULONG reqSent, reqFirst, reqOut; /* its packets sent; index of its first packet; outRead when it started */
    ULONG pbump, cacheLine;
} CTX;

typedef struct SRV_REQ {
    const UCHAR *data;              /* one VP9 frame, or one H.264 access unit (Annex B) */
    ULONG size, packets;            /* packets = 2 when a show_existing_frame follows */
    UCHAR showByte;
    UCHAR *out;                     /* NV12 */
    ULONG pitch;
    BOOLEAN picture, corrupt;
    NTSTATUS status;
} SRV_REQ;

SRV_REQ *SrvNext(CTX *c);                                /* wait for the next request; NULL = the decoder is being closed */
void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status);

void CacheSync(CTX *c, volatile UCHAR *va, ULONG bytes);
void SetResultProgress(VD4_RESULT *r, ULONG stage, BOOLEAN flush);

#ifdef _KERNEL_MODE
void PowerGate(VD4_RESULT *r);
NTSTATUS Probe(PDRIVER_OBJECT driver, CTX *c);
#endif

enum { PumpDone, PumpTimeout, PumpFatal, PumpExpired };
ULONG64 NowUs(void);
void SleepMs(LONG ms);
ULONG Since(CTX *c);
void SetProgress(CTX *c, ULONG stage, BOOLEAN flush);
ULONG StepBegin(CTX *c, ULONG id, BOOLEAN flush);
ULONG StepEnd(CTX *c, ULONG i, ULONG status, ULONG detail);
void StepSkip(CTX *c, ULONG id, ULONG detail);
ULONG ReadVenusReg(VENUS_IO *io, ULONG off);
void WriteVenusReg(VENUS_IO *io, ULONG off, ULONG value);
ULONG WaitForEvents(CTX *c, ULONG ms, ULONG flagsMask, ULONG flags2Mask);
ULONG SendPacket(CTX *c, BOOLEAN sync);
ULONG Request(CTX *c, ULONG want, ULONG ms);
BOOLEAN Stopped(CTX *c);
ULONG SetProperty(CTX *c, ULONG ptype, const uint32_t *payload, ULONG words);
void SysInit(CTX *c);
void SysProps(CTX *c);

ULONG BufDev(CTX *c, ULONG i);
ULONG64 PlanPictures(ULONG codec, ULONG w, ULONG h);
ULONG64 PlanBytes(ULONG codec, ULONG w, ULONG h);
void Session(CTX *c);
