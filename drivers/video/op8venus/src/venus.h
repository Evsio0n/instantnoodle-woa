/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Private interface between the device, platform and HFI session. Only the
   decoder thread accesses CTX. SRV_REQ crosses threads via Work and Done. */
#ifdef _KERNEL_MODE
#include <ntifs.h>
#else
#include "host_shim.h"
#endif
#include "core/hfi_queue.h"
#include "core/hfi_pkt.h"
#include "venus_result.h"

#define QUEUE_BYTES 0x300000ULL
#define INPUT_BUFS  8u  /* compressed frames in flight */
#define OUT_MAX     64u /* returned pictures waiting for ServeOne */
C_ASSERT(QUEUE_BYTES == VenusArenaBytes);
#define MAIN_DEADLINE_US 40000000ULL
#define DEFAULT_FW_DEBUG (HFI_DEBUG_MSG_HIGH | HFI_DEBUG_MSG_ERROR | HFI_DEBUG_MSG_FATAL)
#define NO_BUF           0xFFFFFFFFu
#define DSB()            __asm__ volatile("dsb sy" ::: "memory")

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
    PUCHAR B60, G0; /* firmware bank 60 and GR0, for the CTRL_INIT fault watch */
    BOOLEAN Powered, Active;
    PVOID Window, Avcm;
    VCM_ARENA Q, B;
    VCM_ARENA P; /* cached NV12 output pictures (OUTPUT2) */
} VCM_STATE;

typedef struct {
    PUCHAR Page[3];
} VENUS_IO;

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
    ULONG intBuf[IntCount];   /* BufTable index of each internal buffer, NO_BUF if none */
    BOOLEAN intSet[IntCount]; /* currently given to the firmware */
    ULONG dpbFirst, opbFirst, inFirst;
    ULONG codedWidth, codedHeight; /* OPEN dimensions before capture alignment */
    ULONG64 arenaBytes;
    ULONG nextFrame; /* tag for the next input packet */
    BOOLEAN inBusy[INPUT_BUFS];
    ULONG inFrame[INPUT_BUFS];
    BOOLEAN opbFw[32];   /* output buffer k is with the firmware */
    BOOLEAN opbHeld[32]; /* returned READONLY: the firmware still reads it as a reference (vdec.c:1462) */
    uint32_t out[OUT_MAX][FBD_WORDS];
    ULONG outUs[OUT_MAX], outRead, outWrite;
    ULONG sentUs; /* Since() at the most recent submission */
    ULONG dpbSize, opbSize, inputSize;
    ULONG codec;                     /* HFI_VIDEO_CODEC_VP9, _H264 or _HEVC */
    ULONG width, height;             /* capture (output) size given to the firmware */
    ULONG64 watchFlushUs;            /* last CTRL_INIT trace checkpoint */
    struct SRV_REQ *req;             /* the request being served */
    ULONG reqSent, reqFirst, reqOut; /* its packets sent; index of its first packet; outRead when it started */
    ULONG pbump, cacheLine;
} CTX;

typedef struct SRV_REQ {
    const UCHAR *data;   /* one VP9 frame, or one H.264 access unit (Annex B) */
    ULONG size, packets; /* packets = 2 when a show_existing_frame follows */
    UCHAR showByte;
    UCHAR *out; /* NV12 */
    ULONG pitch;
    BOOLEAN picture, corrupt;
#ifdef OP8_VP9_BATCH
    /* Valid only until SrvDone signals Work's peer. */
    const UCHAR *nextData;
    ULONG nextSize;
    uint32_t seen;
    UCHAR *nextOut;
    BOOLEAN nextPicture, nextCorrupt;
#endif
#ifdef OP8_VP9_TIMELINE
    /* 1 or 2 pictures, never an image or address. */
    ULONG64 clocks[2][10];
#endif
    NTSTATUS status;
} SRV_REQ;
