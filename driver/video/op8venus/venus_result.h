/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* op8vd4 result blob (Parameters\Result and the running Parameters\Partial). The VD4_FIELDS list below
   (F = scalar, A = array; U32/S32/U64/U8) is the single description of the layout.
   Bytes 0x000-0x4A0 keep the layout of the earlier op8vd3 probe. */
#include <stdint.h>

#define VD4_REG_COUNT 24
#define VD4_SNAP_COUNT 5
#define VD4_STEP_MAX 72
#define VD4_STEP_WORDS 5            /* Id, Status, StartUs (since worker start), DurUs, Detail */
#define VD4_PKT_MAX 176
#define VD4_PKT_WORDS 8             /* TimeUs, Info (dir<<31 | queue<<24 | bytes), Type, W[2..6] */
#define VD4_DBG_TEXT 4096
#define VD4_BUF_MAX 64
#define VD4_BUF_WORDS 4             /* Type, DevAddr, Size, Tag */
#define VD4_FWREQ_MAX 11            /* HFI_BUFFER_TYPE_MAX, hfi_helper.h:417 */
#define VD4_SEQ_RAW 40
#define VD4_FBD_WORDS 25

#define VD4_FIELDS(F, A) \
    F(U32, Magic) F(U32, Version) F(U32, Bytes) F(U32, Stage) \
    F(S32, Status) F(U32, Flags) F(U32, Options) F(U32, FailStep) \
    F(S32, QueryStatus) F(S32, CbStatus) F(S32, PowerOn) F(S32, Activate) \
    F(S32, Back) F(S32, Unback) F(S32, Unreserve) F(S32, Deactivate) \
    F(S32, Deassoc) F(S32, Free) F(S32, PowerOff) F(S32, MapStatus) \
    F(U32, ReturnedSize) F(U32, SlotMask) F(U32, CbCount) F(U32, CbFound) \
    F(U32, CbUsage) F(U32, Idr1) F(U32, NumPageNdxb) F(U32, NumCb) \
    F(U32, SctlrActive) F(U32, TcrActive) F(U32, Cba2rActive) F(U32, FsrActive) \
    F(U32, PagesChecked) F(U32, PagesMatched) F(U32, WalkFail) F(U32, VcmTeardown) \
    F(U64, Ttbr0Active) F(U64, DevAddr) \
    A(U32, Power, 10) \
    F(U32, GateMask) F(U32, GateOk) \
    F(S32, PilList) F(S32, PilOpen) F(S32, PilLoad) F(S32, PilAuth) \
    F(S32, PilUnload) F(S32, PilClose) F(U32, PilLoadOut) F(U32, PilLoadInfo) \
    F(U32, PilAuthOut) F(U32, PilAuthInfo) F(U32, PilUnloadInfo) F(U32, RecheckMask) \
    F(U64, VideoVarX0) F(U64, VideoVarX1) \
    A(U32, Regs, 120) \
    F(U32, CtrlPolls) F(U32, CtrlStatus) F(U32, CtrlElapsedUs) F(U32, HwVersion) \
    F(U32, SysInitQueue) F(U32, SysInitNotify) F(U32, SoftInts) F(U32, IntrClears) \
    F(U32, FirstIntrStatus) F(U32, LastIntrStatus) F(U32, MsgPolls) F(U32, MsgElapsedUs) \
    F(U32, InitDoneError) F(U32, InitDoneProps) F(U32, InitDoneBytes) F(U32, InitDoneUs) \
    F(U32, VersionQueue) F(U32, VersionBytes) F(U32, EventId) F(U32, EventData1) \
    A(U32, QueueRead, 3) A(U32, QueueWrite, 3) A(U32, QueueRxReq, 3) A(U32, QueueTxReq, 3) \
    F(U32, Cb10FsrAfter) F(U32, Cb10Fsynr0After) F(U64, Cb10FarAfter) \
    F(U32, SfrBufSize) F(U32, LastRecv) F(U32, MsgCount) F(U32, MsgBytes) \
    F(U32, DbgCount) F(U32, DbgBytes) F(U32, Leaked) F(U32, RecheckGdscr) \
    A(U8, SfrText, 256) \
    /* ---- 0x4A0: D4 ---- */ \
    F(U32, Flags2) F(U32, StepCount) F(U32, PktCount) F(U32, PktTotal) \
    F(U32, DbgTextTotal) F(U32, FwDebugMask) F(U32, SessionId) F(U32, FwRev) \
    F(U32, WorkerUs) F(U32, VersionUs) F(U32, DrainAddr) F(U32, DeadlineHit) \
    F(U32, BadRecvCount) F(U32, BadRecvFirstUs) F(U32, BadRecvFirst) F(U32, BadRecvResolved) \
    F(U32, BadDiagSize) F(U32, BadDiagCopied0) F(U32, QueueBadUs) F(U32, DroppedCount) \
    A(U32, BadDiagHeader, 14) A(U32, BadDiagRing, 8) \
    A(U32, QueueHeaderEnd, 42) \
    A(U8, FwVersion, 128) \
    F(U64, BufDevAddr) F(U32, BufBytes) F(U32, BufUsed) \
    F(S32, BufBack) F(S32, BufUnback) F(S32, BufUnreserve) F(S32, BufMapStatus) \
    F(U32, BufPagesChecked) F(U32, BufPagesMatched) F(U32, BufWalkFail) F(U32, BufCount) \
    A(U32, BufTable, 256) \
    A(U32, LinuxSize, 12) \
    F(U32, FwReqCount) F(U32, FwReqError) F(U32, FwReqBytes) F(U32, FwReqUs) \
    A(U32, FwReq, 88) \
    F(U32, SessionInitError) F(U32, LoadResError) F(U32, StartError) F(U32, StopError) \
    F(U32, ReleaseResError) F(U32, EndError) F(U32, FlushError) F(U32, ReleaseBufError) \
    F(U32, AbortError) F(U32, SessionErrorCount) F(U32, SessionErrorData1) F(U32, SessionErrorData2) \
    F(U32, SeqEvents) F(U32, SeqData1) F(U32, SeqProps) F(U32, SeqUs) \
    F(U32, SeqWidth) F(U32, SeqHeight) F(U32, SeqBufCountMin) F(U32, SeqDpbFwMin) \
    F(U32, SeqBitDepth) F(U32, SeqPicStruct) F(U32, SeqProfile) F(U32, SeqLevel) \
    F(U32, SeqColour) F(U32, SeqCropW) F(U32, SeqCropH) F(U32, SeqParseEnd) \
    A(U32, SeqRaw, 40) \
    F(U32, EbdCount) F(U32, EbdError) F(U32, EbdFilled) F(U32, EbdUs) \
    F(U32, FbdCount) F(U32, FbdOpbCount) F(U32, FbdDpbCount) F(U32, ReleaseRefCount) \
    F(U32, FbdOpbUs) F(U32, DecodeUs) F(U32, EosSeen) F(U32, OtherEvents) \
    A(U32, FbdOpb, 25) F(U32, FbdPad0) F(U32, FbdPad1) F(U32, FbdPad2) \
    A(U32, FbdLast, 25) F(U32, FbdPad3) F(U32, FbdPad4) F(U32, FbdPad5) \
    F(U32, DpbCount) F(U32, OpbCount) F(U32, DpbQueued) F(U32, OpbQueued) \
    F(U32, ContinueSent) F(U32, DrainSent) F(U32, ReconfigCount) F(U32, ReallocCount) \
    F(U32, PictureBytes) F(U32, PictureStride) F(U32, PictureScanlines) F(U32, PictureUvScanlines) \
    F(U32, PictureWidth) F(U32, PictureHeight) F(U32, PictureFnv) F(S32, PictureWrite) \
    F(U32, PictureUntouched) F(U32, PictureOffset) F(U32, PictureDev) F(U32, PicturePad) \
    /* ---- 2026-12-16, i1 (after test run #97) ---- */ \
    /* apps SMMU stream table after Activate: (index, SMR, S2CR) for Venus SIDs 0x21xx/0x25xx and CB 10/60 entries */ \
    F(U32, SmmuScr0) F(U32, SmmuIdr0) F(U32, SmrCount) F(U32, SmrTotal) \
    A(U32, SmrTable, 96) \
    /* qcsmmu GetContexts(client 4): (cb | usage << 16) per entry, and each CB's SCTLR after Activate */ \
    A(U32, CtxList, 12) A(U32, CtxSctlr, 12) \
    /* CTRL_INIT fault watch: CB10, bank 60 (firmware route) and the global fault registers every poll */ \
    F(U32, WatchPolls) F(U32, WatchHitUs) F(U32, WatchHitBank) F(U32, WatchHitFsr) \
    F(U64, WatchHitFar) F(U32, WatchHitFsynr0) F(U32, WatchGfsr) \
    F(U64, WatchGfar) F(U32, WatchGfsynr0) F(U32, WatchGfsynr1) \
    F(U32, Bank60Sctlr) F(U32, Bank60Fsr) F(U32, WatchLastCtrl) F(U32, WatchFlushes) \
    /* ---- 2026-12-16, op8vd6: whole streams ---- */ \
    F(U32, StreamStatus) F(U32, StreamWidth) F(U32, StreamHeight) F(U32, StreamFrames) \
    F(U32, StreamBytes) F(U32, StreamLargest) F(U32, RefCount) F(U32, WorkMode) \
    F(U32, InputsSent) F(U32, InputsReturned) F(U32, InputErrors) F(U32, InputBytes) \
    F(U32, Outputs) F(U32, HashMatch) F(U32, HashBad) F(U32, HashFirstBad) \
    F(U32, EmptyOutputs) F(U32, CorruptOutputs) F(U32, DroppedOutputs) F(U32, HeldOutputs) \
    F(U32, Requeued) F(U32, BadReturns) F(U32, MaxInputs) F(U32, MaxOutputs) \
    F(U32, StreamUs) F(U32, HashUs) F(U32, DrainReturned) F(U32, StreamExit) \
    F(U32, TimerRes) F(U32, FirstOutUs) F(U32, LastOutUs) F(S32, FramesWrite) \
    F(U32, EosFlags) F(U32, EosFilled) F(U32, PllL) F(U32, MvsDiv)     /* v3: video_pll0 L (x 19.2 MHz) and the mvs0 divider: the core clock */ \
    F(U32, LatCount) F(U32, LatMinUs) F(U32, LatMaxUs) F(U32, LatSumUs) \
    F(U32, Served) F(U32, ServeFail) F(U32, ServeNoPicture) F(U32, PicBytes) \
    F(U32, CopySumUs) F(U32, CopyMaxUs) F(U32, SyncSumUs) F(U32, SyncMaxUs) \
    F(U64, PicDevAddr) F(S32, PicBack) F(S32, PicMapStatus) \
    F(U32, PicPagesChecked) F(U32, PicPagesMatched) F(U32, PicWalkFail) F(U32, CacheLine) \
    F(S32, PicUnback) F(S32, PicUnreserve) F(U32, ReadyUs) F(U32, Codec) \
    A(U32, Steps, 360) \
    A(U32, Pkts, 1408) \
    A(U8, DbgText, 4096)

#define VD4_U32 uint32_t
#define VD4_S32 int32_t
#define VD4_U64 uint64_t
#define VD4_U8 uint8_t
#define VD4_F(t, n) VD4_##t n;
#define VD4_A(t, n, c) VD4_##t n[c];
typedef struct { VD4_FIELDS(VD4_F, VD4_A) } VD4_RESULT;
#undef VD4_F
#undef VD4_A

_Static_assert(__builtin_offsetof(VD4_RESULT, Power) == 0xA0, "vd3 head");
_Static_assert(__builtin_offsetof(VD4_RESULT, Regs) == 0x110, "vd3 head");
_Static_assert(__builtin_offsetof(VD4_RESULT, QueueRead) == 0x340, "vd3 head");
_Static_assert(__builtin_offsetof(VD4_RESULT, SfrText) == 0x3A0, "vd3 head");
_Static_assert(__builtin_offsetof(VD4_RESULT, Flags2) == 0x4A0, "d4 start");
_Static_assert(VD4_STEP_MAX * VD4_STEP_WORDS == 360 && VD4_PKT_MAX * VD4_PKT_WORDS == 1408, "arrays");
_Static_assert(VD4_BUF_MAX * VD4_BUF_WORDS == 256 && VD4_FWREQ_MAX * 8 == 88, "arrays");
_Static_assert(__builtin_offsetof(VD4_RESULT, BufDevAddr) % 8 == 0, "u64 alignment");
_Static_assert(sizeof(VD4_RESULT) % 8 == 0, "size");
_Static_assert(__builtin_offsetof(VD4_RESULT, WatchHitFar) % 8 == 0 && __builtin_offsetof(VD4_RESULT, WatchGfar) % 8 == 0,
               "i1 u64 alignment");

#define VD4_MAGIC 0x52344456u      /* "VD4R" */
#define VD4_VERSION 7

/* op8vd6: one record per returned picture (Parameters\Frames) */
typedef struct { uint32_t Input, Opb, Flags, Filled, DoneUs, HashOk, Width, Height; uint64_t Hash; } VD6_FRAME;
_Static_assert(sizeof(VD6_FRAME) == 40, "frame record");

/* Flags2 (D4) */
#define F2_SYS_PROPS 0x1           /* debug config + power control sent */
#define F2_SESSION 0x2             /* SESSION_INIT_DONE, error 0 */
#define F2_CONFIGURED 0x4          /* input/output properties sent */
#define F2_FWREQ 0x8               /* firmware answered CONFIG_BUFFER_REQUIREMENTS */
#define F2_BUFS_SET 0x10           /* internal buffers given to the firmware */
#define F2_LOADED 0x20             /* LOAD_RESOURCES done, error 0 */
#define F2_STARTED 0x40            /* START done, error 0 */
#define F2_ETB 0x80                /* keyframe queued */
#define F2_EBD 0x100
#define F2_SEQ_EVENT 0x200
#define F2_INSUFFICIENT 0x400
#define F2_RECONFIG 0x800
#define F2_OUTPUTS_QUEUED 0x1000
#define F2_FBD_OPB 0x2000          /* an OUTPUT2 FBD with filled_len > 0 */
#define F2_PICTURE 0x4000          /* Parameters\Picture written */
#define F2_SESSION_ERROR 0x8000
#define F2_FLUSHED 0x10000
#define F2_STOPPED 0x20000
#define F2_RELEASED 0x40000
#define F2_BUFS_RELEASED 0x80000
#define F2_ENDED 0x100000
#define F2_ABORTED 0x200000
#define F2_BUF_ARENA 0x400000      /* second VCM reservation backed, walked, mapped */
#define F2_VERSION_PARSED 0x800000
#define F2_DRAIN 0x1000000
#define F2_DEADLINE 0x2000000
#define F2_ALLOC_FAIL 0x4000000
#define F2_NOT_READY_SEEN 0x8000000   /* at least one NotReady receive (the D3 case) that later resolved */
#define F2_WATCH_HIT 0x10000000       /* i1: a fault appeared on CB10 / bank 60 / global during the CTRL_INIT poll */
#define F2_SMR_DUMP 0x20000000        /* i1: SmrTable filled */
#define F2_PROGRESS 0x40000000        /* op8vd6: an input or output came back since the stream loop last looked */

/* Flags (bytes 0x14-0x17), same bits as op8vd3 plus F_GATE_ONLY. */
#define F_GATE_OK 0x1
#define F_VCM_OK 0x2
#define F_QUEUE_STAGED 0x4
#define F_PIL_OPEN 0x8
#define F_LOADED 0x10
#define F_AUTHED 0x20
#define F_CTRL_OK 0x40
#define F_SYS_INIT_SENT 0x80
#define F_INIT_DONE 0x100
#define F_INIT_DONE_OK 0x200
#define F_VERSION 0x400
#define F_EVENT 0x800
#define F_SYS_ERROR 0x1000
#define F_WATCHDOG 0x2000
#define F_UNLOADED 0x4000
#define F_LEAKED 0x8000
#define F_DRY_RUN 0x10000          /* -DryRun: boot, SYS_INIT_DONE, image version, teardown (no session) */
#define F_VIDEO_VAR 0x20000
#define F_ARG3 0x40000
#define F_STALE_CTRL 0x80000
#define F_CTRL_ERR4 0x100000
#define F_CTRL_TIMEOUT 0x200000
#define F_QUEUE_BAD 0x400000
#define F_REGS_RESTORED 0x800000
#define F_MMIO_MAPPED 0x1000000
#define F_GATE_ONLY 0x2000000      /* -GateOnly: the old op8vd3 dry run (no op8pil, no Venus writes) */

/* Options (Parameters\Options). */
#define OPT_VIDEO_VAR 0x1          /* TZ mem_protect_video_var after AUTH (iris order) */
#define OPT_DRY_RUN 0x2            /* stop after SYS_INIT_DONE + image version (the QUEUE_BAD check) */
#define OPT_ARG3 0x4               /* CPU_CS_SCIACMDARG3 = 1 after CTRL_INIT (iris_vpu_common.c:85) */
#define OPT_GATE_ONLY 0x8          /* gate + VCM + read-only snapshot, no op8pil */
#define OPT_NO_REALLOC 0x10        /* on a sequence-change event keep the internal buffers (skip intbufs_realloc) */
#define OPT_FW_BUFREQ 0x20         /* also ask the firmware for CONFIG_BUFFER_REQUIREMENTS (Linux v6 never does) */
#define OPT_NO_CONCEAL 0x40        /* do not send VDEC_CONCEAL_COLOR */
#define OPT_MIN_INPUT 0x80         /* FRAME_SIZE(INPUT) = 128x128 like venus vdec_session_init (vdec.c:883-884) */
#define OPT_NO_HASH 0x200            /* op8vd6: do not read the pictures back (speed only) */
#define OPT_ONE_BY_ONE 0x400        /* i3: next packet only after the last one's output came back (a D3D11 DecoderEndFrame that waits) */
#define OPT_SMR_ONLY 0x100         /* i1: read-only stream table dump (SmrTable, no gate/VCM/op8pil); works on the daily */

/* Step table ids (Steps[i*5+0]); the worker also stores the current id in Stage. */
#define VD4_STEP_GATE 1
#define VD4_STEP_QUERY 2
#define VD4_STEP_VCM_QUEUE 3
#define VD4_STEP_VCM_BUFFERS 4
#define VD4_STEP_PIL_OPEN 5
#define VD4_STEP_PIL_LOAD 6
#define VD4_STEP_PIL_AUTH 7
#define VD4_STEP_VIDEO_VAR 8
#define VD4_STEP_CTRL_INIT 9
#define VD4_STEP_SYS_INIT 10
#define VD4_STEP_IMAGE_VERSION 11
#define VD4_STEP_SYS_PROPS 12
#define VD4_STEP_SESSION_INIT 13
#define VD4_STEP_CONFIG_INPUT 14
#define VD4_STEP_CONFIG_OUTPUT 15
#define VD4_STEP_NUM_BUFS 16
#define VD4_STEP_FW_BUFREQ 17
#define VD4_STEP_ALLOC 18
#define VD4_STEP_SET_BUFFERS 19
#define VD4_STEP_LOAD_RES 20
#define VD4_STEP_START 21
#define VD4_STEP_ETB 22
#define VD4_STEP_WAIT_EVENT 23
#define VD4_STEP_RECONFIG 24
#define VD4_STEP_REALLOC 25
#define VD4_STEP_CONTINUE 26
#define VD4_STEP_FTB 27
#define VD4_STEP_WAIT_PICTURE 28
#define VD4_STEP_DRAIN 29
#define VD4_STEP_WAIT_DRAIN 30
#define VD4_STEP_SAVE_PICTURE 31
#define VD4_STEP_FLUSH 32
#define VD4_STEP_STOP 33
#define VD4_STEP_RELEASE_RES 34
#define VD4_STEP_RELEASE_BUFS 35
#define VD4_STEP_SESSION_END 36
#define VD4_STEP_ABORT 37
#define VD4_STEP_SNAPSHOT 38
#define VD4_STEP_PIL_UNLOAD 39
#define VD4_STEP_RESTORE 40
#define VD4_STEP_VCM_DOWN 41
#define VD4_STEP_STREAM 42           /* op8vd6: the whole stream */
#define VD4_STEP_DONE 99

/* Step status (Steps[i*5+1]): 0 ok, an HFI error code from the firmware, or one of these. */
#define VD4_ST_PENDING 0xFFFFFFFFu   /* begun, never ended (the machine stopped inside it) */
#define VD4_ST_TIMEOUT 0xEEEE0001u   /* bounded wait expired */
#define VD4_ST_FATAL 0xEEEE0002u     /* queue bad, SYS_ERROR, watchdog, or the deadline */
#define VD4_ST_SEND 0xEEEE0003u      /* command queue refused the packet */
#define VD4_ST_SKIPPED 0xEEEE0004u
#define VD4_ST_FAILED 0xEEEE0005u    /* a host-side failure; Detail says which */
