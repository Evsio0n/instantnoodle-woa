/* SPDX-License-Identifier: GPL-2.0-only */
/* op8venus.sys: our own driver for the SM8250 video decoder (Venus / IRIS2, HFI 6xx): VP9 profile 0 and 8-bit progressive H.264.
   Interface: op8venus_ioctl.h. OPEN starts Venus and a session, DECODE takes one frame and returns its picture, CLOSE stops Venus.
   Pictures live in a cached arena of their own; deadlines are per request; one decoder thread per OPEN.
   It grew out of one-shot probes; the comment below describes the last of those (op8vd4, one embedded keyframe) and is still how the hardware part
   works. Names such as vd4, op8vd6, i1-i3 and #NNN in the comments are those probes, their revisions and test-run numbers.
   Needs: qcdx must not own Venus (no VIDEO engine in GPU0's ACPI description) and op8pil with Parameters\\VenusNative = 1.
   Polling instead of the interrupt. */
/* op8vd4 (12-08): D4 probe. Boot Venus (IRIS2, HFI 6xx) exactly like op8vd3, then decode one embedded VP9
   keyframe (176x144, vp9_stream.h) into NV12 and hand the picture back in Parameters\Picture. One-shot legacy driver
   (sc create type= kernel), one worker thread, no ISR (polling), every wait bounded.

     0  power gate (read-only), as op8vd3.
     1  qcsmmu V0 VCM on CB10: window + 3 MiB queue arena (op8vd3 D1/D2), then a second 32 MiB reservation for the
        session buffers (same Reserve/Back/DevAddr/walk/WC-map sequence).
     2  op8pil LOAD + AUTH, Venus register bring-up and SYS_INIT exactly as op8vd3 (no new Venus register writes:
        the decode is driven only through HFI packets in the queues).
     3  GET_PROPERTY(image version) with the Linux-exact receive (hfi_queue.c, the D3 QUEUE_BAD fix).
        -DryRun (Options 0x2) stops here.
     4  sys properties like venus_sys_set_default_properties (hfi_venus.c:946-976): DEBUG_CONFIG(queue mode) and
        CODEC_POWER_PLANE_CTRL = 0 (power collapse off, i.e. venus_fw_low_power_mode = false, :134).
     5  VP9 decoder session in the venus vdec order (vdec.c vdec_session_init 873-892, vdec_start_output 1112-1183:
        vdec_set_properties 688-728, vdec_set_work_route 730-743, vdec_output_conf 748-871, set_num_bufs,
        venus_helper_vb2_start_streaming helpers.c:1637-1667 = intbufs_alloc + LOAD_RESOURCES + START), host-computed
        buffer sizes (hfi_plat_bufs_v6.c, vp9_bufsize.h), ETB of the keyframe; on the sequence-change event the
        vdec_start_capture reconfigure path (1040-1110): output_conf, set_num_bufs, intbufs_realloc (helpers.c:377-418),
        DPB allocation, SESSION_CONTINUE, FTB of the DPB (stream 0) and OPB (stream 1) buffers; EOS drain if needed.
     6  copy the OPB picture to Parameters\Picture, then FLUSH(ALL), STOP, RELEASE_RESOURCES, RELEASE_BUFFERS,
        SESSION_END (+ ABORT on error), vdec_stop_* 1232-1280 and vdec_session_release 1312-1342.
     7  op8pil UNLOAD, restore the Venus registers exactly like op8vd3, unmap, free both VCM arenas.
   Progress + Partial (+ ZwFlushKey) before every step that could stop the machine. Deadlines: decode steps stop
   at worker start + 40 s, teardown steps at + 52 s. */
#ifdef VD4_HOST
#include "host_shim.h"   /* test_sim.c: the HFI/session logic below runs on the Mac against a mock firmware */
#else
#include <ntifs.h>
#include <initguid.h>
#include <wdmguid.h>
#include <devpkey.h>
#endif
#include "hfi_queue.h"
#include "hfi_pkt.h"
#include "h264_bufsize.h"        /* and vp9_bufsize.h */
#include "venus_result.h"
#include "op8venus_ioctl.h"
#include "stream.h"

#ifndef VD4_HOST
static const GUID AppsSmmu = {0x36079ae4,0x78e8,0x452d,{0xaf,0x50,0x0c,0xff,0x78,0xb2,0xf1,0xca}};
static const GUID VideoV0 = {0xb7ddb2a6,0x7c10,0x4129,{0x81,0xcc,0x4b,0xc5,0x2b,0x48,0xed,0x95}};
static const GUID Op8PilInterface = {0xe2eb84c1,0x4068,0x4994,{0xa4,0x8f,0xf3,0xac,0x0d,0x38,0xdc,0x29}};
static const GUID VenusSubsystem = {0xa5fa4c42,0x185d,0x48e8,{0xbf,0x69,0x50,0xce,0xaa,0x8e,0x0d,0x82}};
static const UNICODE_STRING InstanceId =
    RTL_CONSTANT_STRING(L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\0");
#endif
static HANDLE ParametersKey;

/* ---- D1/D2 constants (op8vcm.c, op8vd3.c) ---- */
#define SMMU_BASE 0x15000000ULL
#define VIDEO_CLIENT 4
#define VIDEO_CB 10
#define VIDEO_USAGE 4
#define WINDOW_START 0x25800000ULL
#define WINDOW_BYTES 0xBA800000ULL
#define QUEUE_BYTES 0x300000ULL
#define BUFFER_MAX 0x40000000ULL       /* op8vd6: the session arena is sized from the stream (PlanBytes), at most 1 GiB */
#define INPUT_BUFS 8u                  /* compressed frames in flight */
#define OUT_MAX 64u                    /* returned pictures waiting for the stream loop */
#define RESERVE_ALIGN 2
#define RESERVE_ATTR 0x1E1
C_ASSERT(QUEUE_BYTES == VenusArenaBytes);

/* ---- op8pil (../../pil/op8pil.c) ---- */
#define IOCTL_PIL_LOAD 0x9C41241Cu
#define IOCTL_PIL_AUTH 0x9C412410u
#define IOCTL_PIL_UNLOAD 0x9C412408u
#define PIL_LOAD_IN_BYTES 540
#define PAS_VENUS 9

/* ---- clocks (drivers/clk/qcom/gcc-sm8250.c, videocc-sm8250.c; sm8250.dtsi videocc@abf0000) ---- */
#define GCC_VIDEO_PAGE 0x0010B000ULL
#define VIDEOCC_BASE 0x0ABF0000ULL
#define CBCR_CLK_OFF 0x80000000u
#define CBCR_ARES 0x4u
#define GDSC_PWR_ON 0x80000000u

/* ---- Venus registers, offsets from 0x0AA00000 (the op8vd3 set; vd4 writes no others) ---- */
#define VENUS_BASE 0x0AA00000ULL
#define VCODEC_SS_IDLE_STATUSN 0x00070
#define CPU_CS_A2HSOFTINTCLR 0xA001C
#define CPU_CS_VCICMD 0xA0020
#define CPU_CS_VMIMSGAG0 0xA0038
#define CPU_CS_VMIMSGAG1 0xA003C
#define CTRL_INIT 0xA0048
#define CTRL_STATUS 0xA004C
#define QTBL_INFO 0xA0050
#define QTBL_ADDR 0xA0054
#define CPU_CS_SCIACMDARG3 0xA0058
#define SFR_ADDR 0xA005C
#define MMAP_ADDR 0xA0060
#define UC_REGION_ADDR 0xA0064
#define UC_REGION_SIZE 0xA0068
#define CPU_CS_H2XSOFTINTEN 0xA0148
#define CPU_IC_SOFTINT 0xA0150
#define CPU_CS_X2RPMH 0xA0168
#define WRAPPER_HW_VERSION 0xB0000
#define WRAPPER_CLOCK_CONFIG 0xB0004
#define WRAPPER_INTR_STATUS 0xB000C
#define WRAPPER_INTR_MASK 0xB0010
#define WRAPPER_POWER_STATUS 0xB0044
#define WRAPPER_DEBUG_BRIDGE_LPI_STATUS 0xB0058
#define WRAPPER_CORE_POWER_STATUS 0xB0080
#define WRAPPER_CORE_POWER_CONTROL 0xB0084
#define WRAPPER_CORE_CLOCK_CONFIG 0xB0088
#define INTR_A2HCPU 0x4u
#define INTR_A2HWD 0x8u
#define CTRL_ERROR_MASK 0xFEu

#define REG_COUNT VD4_REG_COUNT
static const ULONG RegList[REG_COUNT] = {
    WRAPPER_HW_VERSION, WRAPPER_CLOCK_CONFIG, WRAPPER_INTR_STATUS, WRAPPER_INTR_MASK,
    WRAPPER_POWER_STATUS, WRAPPER_DEBUG_BRIDGE_LPI_STATUS, WRAPPER_CORE_POWER_STATUS, WRAPPER_CORE_POWER_CONTROL,
    WRAPPER_CORE_CLOCK_CONFIG, CPU_CS_VCICMD, CPU_CS_VMIMSGAG0, CPU_CS_VMIMSGAG1,
    CTRL_INIT, CTRL_STATUS, QTBL_INFO, QTBL_ADDR,
    CPU_CS_SCIACMDARG3, SFR_ADDR, MMAP_ADDR, UC_REGION_ADDR,
    UC_REGION_SIZE, CPU_CS_H2XSOFTINTEN, CPU_CS_X2RPMH, VCODEC_SS_IDLE_STATUSN,
};
enum { R_INTR_MASK = 3, R_CLOCK_CONFIG = 8, R_CTRL_STATUS = 13, R_QTBL_INFO = 14, R_QTBL_ADDR = 15,
       R_SFR = 17, R_UC_ADDR = 19, R_UC_SIZE = 20, R_H2X = 21, R_X2RPMH = 22 };
#define REG(r, snap, idx) ((r)->Regs[(snap) * REG_COUNT + (idx)])
/* Snapshots: 0 after the gate; 1 after AUTH; 2 after CTRL_INIT; 3 after the session; 4 after UNLOAD + restore. */

C_ASSERT(sizeof(((VD4_RESULT *)0)->Regs) == VD4_SNAP_COUNT * REG_COUNT * sizeof(ULONG));

/* ---- timing ---- */
#define MAIN_DEADLINE_US 40000000ULL
#define TEARDOWN_DEADLINE_US 52000000ULL
#define NOT_READY_LIMIT_US 100000ULL     /* same read index NotReady this long -> QUEUE_BAD (>= 6 polls even at the
                                            15.6 ms default Windows timer tick; Linux itself never gives up) */
#define SESSION_ID 0x56443401u           /* any u32; Linux uses hash32_ptr(inst) (hfi_cmds.c:170) */
#define DEFAULT_FW_DEBUG (HFI_DEBUG_MSG_HIGH | HFI_DEBUG_MSG_ERROR | HFI_DEBUG_MSG_FATAL)
#define PICTURE_MAX 0x10000u

typedef union {
    INTERFACE Header;
    ULONG_PTR Slots[0x190 / sizeof(ULONG_PTR)];
} VIDEO_INTERFACE_V0;
C_ASSERT(sizeof(VIDEO_INTERFACE_V0) == 0x190);
#define SLOT(r, off) ((r)->Slots[(off) / sizeof(ULONG_PTR)])

typedef NTSTATUS (NTAPI *SET_POWER)(PVOID, BOOLEAN);
typedef NTSTATUS (NTAPI *GET_CONTEXTS)(PVOID, ULONG, PVOID);
typedef PVOID (NTAPI *VCM_CREATE)(ULONG_PTR, ULONG_PTR, ULONG_PTR);
typedef PVOID (NTAPI *VCM_RESERVE)(PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);
typedef PVOID (NTAPI *VCM_ASSOC)(PVOID, ULONG_PTR, ULONG_PTR);
typedef NTSTATUS (NTAPI *VCM_BACK)(PVOID, PMDL);
typedef NTSTATUS (NTAPI *VCM_ONE)(PVOID);
typedef ULONG_PTR (NTAPI *VCM_DEVADDR)(PVOID);

typedef struct {
    PVOID volatile File;
    volatile LONG RemovalSeen;
    volatile LONG Gate;
} TARGET_LIFETIME;
enum { TargetIdle, TargetQueryInFlight, TargetRemoving };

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
    PUCHAR B60, G0;                 /* i1 (2026-12-16): firmware bank 60 and GR0, for the CTRL_INIT fault watch */
    BOOLEAN Powered, Active;
    PVOID Window, Avcm;
    VCM_ARENA Q, B;
    VCM_ARENA P;                    /* op8venus: the output pictures (OUTPUT2), mapped cached: reading write-combined memory cost 21.5 ms per 4K picture (#113) */
} VCM_STATE;

typedef struct {                  /* where ArenaUp records its results */
    int32_t *Back;
    uint64_t *DevAddr;
    uint32_t *Checked, *Matched, *WalkFail;
    int32_t *Map;
} ARENA_REC;

typedef struct { PUCHAR Page[3]; } VENUS_IO;

enum { PumpDone, PumpTimeout, PumpFatal, PumpExpired };
enum { IntScratch, IntScratch1, IntScratch2, IntPersist, IntPersist1, IntCount };
static const ULONG IntType[IntCount] = {       /* intbuf_types_6xx order, helpers.c:332-338 */
    HFI_BUFFER_INTERNAL_SCRATCH, HFI_BUFFER_INTERNAL_SCRATCH_1, HFI_BUFFER_INTERNAL_SCRATCH_2,
    HFI_BUFFER_INTERNAL_PERSIST, HFI_BUFFER_INTERNAL_PERSIST_1,
};
#define NO_BUF 0xFFFFFFFFu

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
    /* op8vd6 (2026-12-16): the stream, and who owns each input / output buffer */
    IVF ivf;
    const uint64_t *ref;           /* expected pic_hash per shown picture, or NULL */
    ULONG refCount;
    VD6_FRAME *frames;             /* one record per output */
    UCHAR *row;                    /* cached copy of one picture row */
    ULONG64 arenaBytes;
    ULONG nextFrame, ivfPos;       /* next packet to send */
    BOOLEAN inBusy[INPUT_BUFS];
    ULONG inFrame[INPUT_BUFS];
    BOOLEAN opbFw[32];             /* output buffer k is with the firmware */
    BOOLEAN opbHeld[32];           /* returned READONLY: the firmware still reads it as a reference (vdec.c:1462) */
    uint32_t out[OUT_MAX][FBD_WORDS];
    ULONG outUs[OUT_MAX], outRead, outWrite;
    ULONG sentUs;                           /* i3: Since() of the last packet, for OPT_ONE_BY_ONE */
    ULONG lastDoneUs;
    ULONG dpbSize, opbSize, inputSize;
    ULONG codec;                   /* v3: HFI_VIDEO_CODEC_VP9 or HFI_VIDEO_CODEC_H264 */
    ULONG width, height;           /* capture (output) size given to the firmware */
    ULONG64 watchFlushUs;           /* i1: last Partial flush inside the CTRL_INIT poll */
    /* op8venus: packets come from DECODE requests instead of a file */
    BOOLEAN service;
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
static SRV_REQ *SrvNext(CTX *c);                                /* wait for the next request; NULL = the decoder is being closed */
static void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status);

#define DSB() __asm__ volatile("dsb sy" ::: "memory")

/* ------------------------------------------------------------------------------------------------------------- */
#ifndef VD4_HOST
static NTSTATUS WriteValue(PCWSTR name, ULONG type, const VOID *data, ULONG bytes)
{
    UNICODE_STRING value;
    RtlInitUnicodeString(&value, name);
    return ZwSetValueKey(ParametersKey, &value, 0, type, (PVOID)data, bytes);
}

static ULONG ReadOption(PCWSTR name)
{
    UNICODE_STRING value;
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG got = 0;
    RtlInitUnicodeString(&value, name);
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    if (!NT_SUCCESS(ZwQueryValueKey(ParametersKey, &value, KeyValuePartialInformation, info, sizeof(buffer), &got)) ||
        info->Type != REG_DWORD || info->DataLength != sizeof(ULONG)) return 0;
    return *(ULONG *)info->Data;
}

#endif

/* Stage marker that survives a hard reset: Progress + the partial result, then flush the hive.
   v2 (2026-12-16): only with Parameters\\Trace = 1. OPEN is now reachable from a sandboxed browser
   process, so it must not write the registry (or flush a hive) by default. The tools set Trace = 1. */
static BOOLEAN Trace;
static void MarkR(VD4_RESULT *r, ULONG stage, BOOLEAN flush)
{
    r->Stage = stage;
    if (!flush || !Trace) return;
    WriteValue(L"Progress", REG_DWORD, &stage, sizeof(stage));
    WriteValue(L"Partial", REG_BINARY, r, sizeof(*r));
    ZwFlushKey(ParametersKey);
}

static ULONG64 NowUs(void)
{
    ULONG64 qpc;
    return KeQueryInterruptTimePrecise(&qpc) / 10;
}

static void SleepMs(LONG ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000LL * ms;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

#ifndef VD4_HOST
static PUCHAR MapPage(ULONG64 pa)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
}

static ULONG RegRead(PUCHAR page, ULONG offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(page + offset));
}

#endif

static ULONG Since(CTX *c) { return (ULONG)(NowUs() - c->t0); }
static void Mark(CTX *c, ULONG stage, BOOLEAN flush) { MarkR(c->r, stage, flush); }

/* ---- step table --------------------------------------------------------------------------------------------- */
static ULONG StepBegin(CTX *c, ULONG id, BOOLEAN flush)
{
    VD4_RESULT *r = c->r;
    ULONG i = r->StepCount++;
    if (i < VD4_STEP_MAX) {
        uint32_t *s = &r->Steps[i * VD4_STEP_WORDS];
        s[0] = id; s[1] = VD4_ST_PENDING; s[2] = Since(c); s[3] = 0; s[4] = 0;
    }
    Mark(c, id, flush);
    return i;
}
static ULONG StepEnd(CTX *c, ULONG i, ULONG status, ULONG detail)
{
    if (i < VD4_STEP_MAX) {
        uint32_t *s = &c->r->Steps[i * VD4_STEP_WORDS];
        s[1] = status; s[3] = Since(c) - s[2]; s[4] = detail;
    }
    return status;
}
static void StepSkip(CTX *c, ULONG id, ULONG detail)
{
    StepEnd(c, StepBegin(c, id, FALSE), VD4_ST_SKIPPED, detail);
}

/* ---- packet log + firmware debug text ----------------------------------------------------------------------- */
static void LogPkt(CTX *c, ULONG dir, ULONG queue, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG i = r->PktCount < VD4_PKT_MAX ? r->PktCount++ : VD4_PKT_MAX - 1;   /* full: keep overwriting the last */
    r->PktTotal++;
    uint32_t *e = &r->Pkts[i * VD4_PKT_WORDS];
    ULONG words = bytes / 4;
    e[0] = Since(c);
    e[1] = (dir << 31) | (queue << 24) | (bytes & 0xFFFFFFu);
    for (ULONG k = 1; k < 7; ++k) e[k + 1] = k < words ? p[k] : 0;
}

static void DbgPut(VD4_RESULT *r, UCHAR ch)
{
    r->DbgText[r->DbgTextTotal % VD4_DBG_TEXT] = ch;
    r->DbgTextTotal++;
}
/* struct hfi_msg_sys_debug_pkt {hdr, msg_type, msg_size, time_stamp_hi, time_stamp_lo, msg_data[]}
   (hfi_msgs.h:253-260); venus_flush_debug_queue prints msg_data as a string (hfi_venus.c). */
static void AppendDbgText(CTX *c, const uint32_t *p, ULONG bytes)
{
    if (bytes <= 24) return;
    const UCHAR *s = (const UCHAR *)(p + 6);
    UCHAR last = 0;
    for (ULONG i = 0; i < bytes - 24 && s[i]; ++i) { DbgPut(c->r, s[i]); last = s[i]; }
    if (last != '\n') DbgPut(c->r, '\n');
}

/* ---- Venus MMIO --------------------------------------------------------------------------------------------- */
static volatile ULONG *VenusReg(VENUS_IO *io, ULONG off)
{
    ULONG block = off >> 16, index = block == 0 ? 0 : block == 0xA ? 1 : block == 0xB ? 2 : 3;
    if (index > 2 || (off & 0xF003) || !io->Page[index]) return NULL;
    return (volatile ULONG *)(io->Page[index] + (off & 0xFFF));
}
static ULONG VR(VENUS_IO *io, ULONG off)
{
    volatile ULONG *p = VenusReg(io, off);
    return p ? READ_REGISTER_ULONG(p) : 0xFFFFFFFFu;
}
static void VW(VENUS_IO *io, ULONG off, ULONG value)
{
    volatile ULONG *p = VenusReg(io, off);
    if (p) WRITE_REGISTER_ULONG(p, value);
}
#ifndef VD4_HOST
static BOOLEAN VenusMap(VENUS_IO *io)
{
    io->Page[0] = MapPage(VENUS_BASE);
    io->Page[1] = MapPage(VENUS_BASE + 0xA0000);
    io->Page[2] = MapPage(VENUS_BASE + 0xB0000);
    return io->Page[0] && io->Page[1] && io->Page[2];
}
static void VenusUnmap(VENUS_IO *io)
{
    for (ULONG i = 0; i < 3; ++i)
        if (io->Page[i]) { MmUnmapIoSpace(io->Page[i], PAGE_SIZE); io->Page[i] = NULL; }
}
static void Snap(VENUS_IO *io, VD4_RESULT *r, ULONG which)
{
    for (ULONG i = 0; i < REG_COUNT; ++i) REG(r, which, i) = VR(io, RegList[i]);
}

/* ---- step 0: power gate (op8vd3) ---------------------------------------------------------------------------- */
static void PowerGate(VD4_RESULT *r)
{
    PUCHAR gcc = MapPage(GCC_VIDEO_PAGE);
    if (!gcc) { r->GateMask = 0x80000000u; return; }
    r->Power[0] = RegRead(gcc, 0x004);   /* GCC_VIDEO_AHB_CLK  0x0b004 (gcc-sm8250.c:3647, always on) */
    r->Power[1] = RegRead(gcc, 0x024);   /* GCC_VIDEO_AXI0_CLK 0x0b024 (:3186; venus "iface" clock) */
    r->Power[2] = RegRead(gcc, 0x03C);   /* GCC_VIDEO_XO_CLK   0x0b03c (:3212) */
    MmUnmapIoSpace(gcc, PAGE_SIZE);
    if (r->Power[0] & CBCR_CLK_OFF) r->GateMask |= 0x1;
    if (r->Power[1] & CBCR_CLK_OFF) r->GateMask |= 0x2;
    if (r->Power[1] & CBCR_ARES) r->GateMask |= 0x4;
    if (r->GateMask & 0x1) return;
    PUCHAR vcc = MapPage(VIDEOCC_BASE);
    if (!vcc) { r->GateMask |= 0x40000000u; return; }
    r->Power[3] = RegRead(vcc, 0xE58);   /* VIDEO_CC_AHB_CLK (videocc-sm8250.c:386-388) */
    r->Power[4] = RegRead(vcc, 0xEEC);   /* VIDEO_CC_XO_CLK */
    r->Power[5] = RegRead(vcc, 0xBF8);   /* MVS0C_GDSC gdscr (:273-274) */
    r->Power[6] = RegRead(vcc, 0xC34);   /* VIDEO_CC_MVS0C_CLK cbcr (:202) = venus "core" */
    r->Power[7] = RegRead(vcc, 0xD18);   /* MVS0_GDSC gdscr (:291-292), record only */
    r->Power[8] = RegRead(vcc, 0xD34);   /* VIDEO_CC_MVS0_CLK cbcr (:220), record only */
    r->Power[9] = RegRead(vcc, 0xB98);   /* video_cc_mvs0_clk_src CFG, record only */
    r->PllL = RegRead(vcc, 0x430);       /* video_pll0 + 4 = L_VAL (lucid), record only */
    r->MvsDiv = RegRead(vcc, 0xD54);     /* video_cc_mvs0_div_clk_src: divide by 1 + (value & 3) */
    MmUnmapIoSpace(vcc, PAGE_SIZE);
    if (r->Power[3] & CBCR_CLK_OFF) r->GateMask |= 0x8;
    if (!(r->Power[5] & GDSC_PWR_ON)) r->GateMask |= 0x10;
    if (r->Power[6] & CBCR_CLK_OFF) r->GateMask |= 0x20;
    if (r->Power[6] & CBCR_ARES) r->GateMask |= 0x40;
    r->GateOk = r->GateMask == 0;
    if (r->GateOk) r->Flags |= F_GATE_OK;
}

static BOOLEAN GateRecheck(VD4_RESULT *r, ULONG shift)
{
    PUCHAR vcc = MapPage(VIDEOCC_BASE);
    if (!vcc) { r->RecheckMask |= 0x4u << shift; return FALSE; }
    ULONG gdscr = RegRead(vcc, 0xBF8), cbcr = RegRead(vcc, 0xC34);
    MmUnmapIoSpace(vcc, PAGE_SIZE);
    r->RecheckGdscr = gdscr;
    if (!(gdscr & GDSC_PWR_ON)) r->RecheckMask |= 0x1u << shift;
    if (cbcr & (CBCR_CLK_OFF | CBCR_ARES)) r->RecheckMask |= 0x2u << shift;
    return !(r->RecheckMask & (0xFFu << shift));
}

/* ---- TZ VIDEO_VAR (qcom_scm.c:1282-1303), op8vd3 ------------------------------------------------------------ */
typedef struct { ULONG64 a0, a1, a2, a3; } SCM_RES;
static __declspec(noinline) SCM_RES ScmRaw(ULONG64 x0, ULONG64 x1, ULONG64 x2, ULONG64 x3, ULONG64 x4, ULONG64 x5,
                                           ULONG64 *x6io)
{
    register ULONG64 r0 __asm__("x0") = x0;
    register ULONG64 r1 __asm__("x1") = x1;
    register ULONG64 r2 __asm__("x2") = x2;
    register ULONG64 r3 __asm__("x3") = x3;
    register ULONG64 r4 __asm__("x4") = x4;
    register ULONG64 r5 __asm__("x5") = x5;
    register ULONG64 r6 __asm__("x6") = *x6io;
    register ULONG64 r7 __asm__("x7") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    *x6io = r6;
    SCM_RES r = {r0, r1, r2, r3};
    return r;
}
static SCM_RES ScmCall4(ULONG64 fn, ULONG64 a0, ULONG64 a1, ULONG64 a2, ULONG64 a3)
{
    SCM_RES r = {0};
    for (ULONG busy = 0;; ++busy) {
        ULONG64 id = fn, x6 = 0;
        for (ULONG spins = 0;; ++spins) {
            r = ScmRaw(id, 4, a0, a1, a2, a3, &x6);
            if (r.a0 != 1 || spins > 100000) break;
            id = 1;
        }
        if ((LONG64)r.a0 != -12 || busy >= 20) break;
        SleepMs(30);
    }
    return r;
}

/* ---- step 1: VCM (op8vd3 VcmUp/VcmDown, the arena part split out so it can run twice) ------------------------ */
static ULONG64 ReadPhys64Ok(ULONG64 pa, BOOLEAN *ok)
{
    MM_COPY_ADDRESS src;
    SIZE_T copied = 0;
    ULONG64 out = 0;
    src.PhysicalAddress.QuadPart = (LONGLONG)pa;
    *ok = NT_SUCCESS(MmCopyMemory(&out, src, sizeof(out), MM_COPY_MEMORY_PHYSICAL, &copied)) && copied == sizeof(out);
    return out;
}

static ULONG64 Walk(ULONG64 ttbr0, ULONG tcr, BOOLEAN va64, ULONG64 va)
{
    ULONG vaBits;
    if (va64) {
        ULONG t0sz = tcr & 0x3f, tg0 = (tcr >> 14) & 3;
        if (tg0 != 0 || t0sz < 16 || t0sz > 39) return 0;
        vaBits = 64 - t0sz;
    } else {
        if (!(tcr & 0x80000000)) return 0;
        vaBits = 32 - (tcr & 7);
    }
    if (vaBits < 25) return 0;
    ULONG level = vaBits > 39 ? 0 : vaBits > 30 ? 1 : 2;
    ULONG firstBits = vaBits - (12 + 9 * (3 - level));
    ULONG64 table = (ttbr0 & 0x0000FFFFFFFFFFFEULL) & ~((8ULL << firstBits) - 1);
    for (; level <= 3; ++level) {
        ULONG shift = 12 + 9 * (3 - level);
        BOOLEAN ok;
        ULONG64 desc = ReadPhys64Ok(table + ((va >> shift) & 0x1ff) * 8, &ok);
        if (!ok || !(desc & 1)) return 0;
        ULONG64 out = desc & 0x0000FFFFFFFFF000ULL;
        if (level == 3) return (desc & 2) ? out | (va & 0xfff) : 0;
        if (!(desc & 2)) return (out & ~((1ULL << shift) - 1)) | (va & ((1ULL << shift) - 1));
        table = out;
    }
    return 0;
}

/* Reserve + back + device address + stage-1 walk of 4 pages + write-combined CPU mapping. */
static BOOLEAN ArenaUp(VCM_STATE *v, VCM_ARENA *a, ULONG64 bytes, const ARENA_REC *rec, VD4_RESULT *r, ULONG mark, MEMORY_CACHING_TYPE cache)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    a->Bytes = bytes;
    MarkR(r, mark + 0, FALSE);
    a->Reservation = ((VCM_RESERVE)SLOT(f, 0x68))(v->Window, (ULONG_PTR)bytes, RESERVE_ALIGN, RESERVE_ATTR);
    if (!a->Reservation) return FALSE;
    PHYSICAL_ADDRESS low, high, skip;
    low.QuadPart = 0; high.QuadPart = -1; skip.QuadPart = 0;
    MarkR(r, mark + 1, FALSE);
    a->Mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)bytes, cache, MM_ALLOCATE_FULLY_REQUIRED);
    if (!a->Mdl || MmGetMdlByteCount(a->Mdl) != bytes) return FALSE;
    MarkR(r, mark + 2, FALSE);
    *rec->Back = ((VCM_BACK)SLOT(f, 0x90))(a->Reservation, a->Mdl);
    if (!NT_SUCCESS(*rec->Back)) return FALSE;
    a->Backed = TRUE;
    ULONG_PTR dev = ((VCM_DEVADDR)SLOT(f, 0xC0))(a->Reservation);
    *rec->DevAddr = dev;
    if (dev == 1 || (dev >> 32) || dev < WINDOW_START || dev + bytes > WINDOW_START + WINDOW_BYTES ||
        (dev & 0xFFF)) return FALSE;
    a->Dev = dev;
    MarkR(r, mark + 3, FALSE);
    PPFN_NUMBER pfn = MmGetMdlPfnArray(a->Mdl);
    ULONG n = (ULONG)(bytes >> PAGE_SHIFT);
    const ULONG pages[4] = {0, 1, n / 2, n - 1};
    for (ULONG k = 0; k < 4; ++k) {
        ULONG64 out = Walk(r->Ttbr0Active, r->TcrActive, (BOOLEAN)(r->Cba2rActive & 1),
                           dev + (ULONG64)pages[k] * PAGE_SIZE);
        (*rec->Checked)++;
        if (out && out == ((ULONG64)pfn[pages[k]] << PAGE_SHIFT)) (*rec->Matched)++;
        else if (!out) (*rec->WalkFail)++;
    }
    if (*rec->Matched != 4 || !(r->SctlrActive & 1)) return FALSE;
    MarkR(r, mark + 4, FALSE);
    a->Va = MmMapLockedPagesSpecifyCache(a->Mdl, KernelMode, cache, NULL, FALSE,
                                         NormalPagePriority | MdlMappingNoExecute);
    *rec->Map = a->Va ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    return a->Va != NULL;
}

static void ArenaDown(VCM_STATE *v, VCM_ARENA *a, int32_t *unback, int32_t *unreserve, uint32_t *bits, ULONG shift)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    if (a->Va) { MmUnmapLockedPages((PVOID)a->Va, a->Mdl); a->Va = NULL; *bits |= 0x1u << shift; }
    BOOLEAN freePages = TRUE;
    if (a->Backed) {
        *unback = ((VCM_ONE)SLOT(f, 0x98))(a->Reservation);
        *bits |= 0x2u << shift;
        freePages = NT_SUCCESS(*unback);   /* else the table may still point at the pages: keep them */
    }
    if (a->Mdl && freePages) { MmFreePagesFromMdl(a->Mdl); ExFreePool(a->Mdl); *bits |= 0x4u << shift; }
    if (a->Reservation) { *unreserve = ((VCM_ONE)SLOT(f, 0x78))(a->Reservation); *bits |= 0x8u << shift; }
    RtlZeroMemory(a, sizeof(*a));
}

/* 2026-12-16, i1 (after test run #97). Read-only dump of the apps
   SMMU stream table: (index, SMR, S2CR) for valid SMRs whose ID is a Venus SID 0x21xx (bit 10 ignored, as the 0x400
   masks) or whose translating S2CR points at CB 10 / bank 60. sCR0.USFCFG says what an unmatched SID does (our EL2
   UEFI clears it: bypass). No writes. */
#define FW_BANK 60                  /* Op8El2Dxe VenusRoute: firmware SID 0x2102 -> bank 60 */
static void SmrDump(VD4_RESULT *r)
{
    PUCHAR g = MapPage(SMMU_BASE);
    if (!g) return;
    r->SmmuScr0 = RegRead(g, 0x000);
    r->SmmuIdr0 = RegRead(g, 0x020);
    ULONG n = r->SmmuIdr0 & 0xff;
    r->SmrTotal = n;
    r->SmrCount = 0;
    for (ULONG i = 0; i < n; ++i) {
        ULONG smr = RegRead(g, 0x800 + 4 * i);
        if (!(smr & 0x80000000u)) continue;
        ULONG s2cr = RegRead(g, 0xC00 + 4 * i);
        ULONG id = smr & 0x7fff, cb = s2cr & 0xff, type = (s2cr >> 16) & 3;
        BOOLEAN venus = ((id & ~0x400u) & 0x7f00u) == 0x2100u;
        BOOLEAN ours = type == 0 && (cb == VIDEO_CB || cb == FW_BANK);
        if (!venus && !ours) continue;
        if (r->SmrCount < 32) {
            r->SmrTable[3 * r->SmrCount] = i;
            r->SmrTable[3 * r->SmrCount + 1] = smr;
            r->SmrTable[3 * r->SmrCount + 2] = s2cr;
        }
        r->SmrCount++;
    }
    MmUnmapIoSpace(g, PAGE_SIZE);
    r->Flags2 |= F2_SMR_DUMP;
}

static PUCHAR CbPage(VD4_RESULT *r, ULONG cb)
{
    return MapPage(SMMU_BASE + ((ULONG64)PAGE_SIZE << (r->NumPageNdxb + 1)) + (ULONG64)cb * PAGE_SIZE);
}

static BOOLEAN VcmUp(VCM_STATE *v, VD4_RESULT *r)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    UCHAR *buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, 4096, '4dV8');
    if (!buffer) { r->CbStatus = STATUS_INSUFFICIENT_RESOURCES; return FALSE; }
    RtlFillMemory(buffer, 4096, 0xa5);
    RtlZeroMemory(buffer, 0x128);
    MarkR(r, 0x300, FALSE);
    r->CbStatus = ((GET_CONTEXTS)SLOT(f, 0x30))(v->Ctx, VIDEO_CLIENT, buffer);
    ULONG_PTR handle = 0;
    if (NT_SUCCESS(r->CbStatus)) {
        ULONGLONG count;
        RtlCopyMemory(&count, buffer, sizeof(count));
        r->CbCount = (ULONG)count;
        for (ULONG i = 0; i < 0x1000 - 0x128; ++i)
            if (buffer[0x128 + i] != 0xa5) { r->CbStatus = STATUS_BUFFER_OVERFLOW; break; }
        for (ULONG i = 0; NT_SUCCESS(r->CbStatus) && i < count && i < 12; ++i) {
            UCHAR *e = buffer + 8 + 24 * i;
            ULONG usage;
            RtlCopyMemory(&usage, e + 16, sizeof(usage));
            r->CtxList[i] = e[0] | (usage << 16);           /* i1 */
            if (e[0] == VIDEO_CB) {
                r->CbFound = 1;
                r->CbUsage = usage;
                RtlCopyMemory(&handle, e + 8, sizeof(handle));
            }
        }
    }
    ExFreePool(buffer);
    if (!NT_SUCCESS(r->CbStatus) || !r->CbFound || r->CbUsage != VIDEO_USAGE || !handle) return FALSE;

    PUCHAR global = MapPage(SMMU_BASE);
    if (!global) return FALSE;
    r->Idr1 = RegRead(global, 0x24);
    MmUnmapIoSpace(global, PAGE_SIZE);
    r->NumPageNdxb = (r->Idr1 >> 28) & 7;
    r->NumCb = r->Idr1 & 0xff;
    if (r->Idr1 & 0x80000000 || r->NumCb <= VIDEO_CB) return FALSE;
    v->Cb = MapPage(SMMU_BASE + ((ULONG64)PAGE_SIZE << (r->NumPageNdxb + 1)) + VIDEO_CB * PAGE_SIZE);
    if (!v->Cb) return FALSE;
    v->Gr1 = MapPage(SMMU_BASE + PAGE_SIZE);

    MarkR(r, 0x301, FALSE);
    r->PowerOn = ((SET_POWER)SLOT(f, 0x28))(v->Ctx, TRUE);
    if (!NT_SUCCESS(r->PowerOn)) return FALSE;
    v->Powered = TRUE;
    MarkR(r, 0x302, FALSE);
    v->Window = ((VCM_CREATE)SLOT(f, 0x50))(WINDOW_START, WINDOW_BYTES, VIDEO_USAGE);
    if (!v->Window) return FALSE;
    MarkR(r, 0x303, FALSE);
    v->Avcm = ((VCM_ASSOC)SLOT(f, 0xA0))(v->Window, handle, 0);
    if (!v->Avcm) return FALSE;
    MarkR(r, 0x304, FALSE);
    r->Activate = ((VCM_ONE)SLOT(f, 0xB0))(v->Avcm);
    if (!NT_SUCCESS(r->Activate)) return FALSE;
    v->Active = TRUE;
    r->SctlrActive = RegRead(v->Cb, 0x00);
    r->TcrActive = RegRead(v->Cb, 0x30);
    r->Ttbr0Active = READ_REGISTER_ULONG64((volatile ULONG64 *)(v->Cb + 0x20));
    r->FsrActive = RegRead(v->Cb, 0x58);
    if (v->Gr1) r->Cba2rActive = RegRead(v->Gr1, 0x800 + 4 * VIDEO_CB);
    /* i1: every client-4 bank's SCTLR, bank 60, the stream table, and the pages the CTRL_INIT watch reads */
    for (ULONG i = 0; i < r->CbCount && i < 12; ++i) {
        PUCHAR p = CbPage(r, r->CtxList[i] & 0xff);
        if (p) { r->CtxSctlr[i] = RegRead(p, 0x00); MmUnmapIoSpace(p, PAGE_SIZE); }
    }
    v->B60 = CbPage(r, FW_BANK);
    if (v->B60) { r->Bank60Sctlr = RegRead(v->B60, 0x00); r->Bank60Fsr = RegRead(v->B60, 0x58); }
    v->G0 = MapPage(SMMU_BASE);
    SmrDump(r);
    const ARENA_REC rec = {&r->Back, &r->DevAddr, &r->PagesChecked, &r->PagesMatched, &r->WalkFail, &r->MapStatus};
    return ArenaUp(v, &v->Q, QUEUE_BYTES, &rec, r, 0x310, MmWriteCombined);
}

static BOOLEAN BufferArenaUp(VCM_STATE *v, VD4_RESULT *r, ULONG64 bytes)
{
    const ARENA_REC rec = {&r->BufBack, &r->BufDevAddr, &r->BufPagesChecked, &r->BufPagesMatched, &r->BufWalkFail,
                           &r->BufMapStatus};
    r->BufBytes = (ULONG)bytes;
    return ArenaUp(v, &v->B, bytes, &rec, r, 0x320, MmWriteCombined);
}

static BOOLEAN PictureArenaUp(VCM_STATE *v, VD4_RESULT *r, ULONG64 bytes)
{
    const ARENA_REC rec = {&r->PicBack, &r->PicDevAddr, &r->PicPagesChecked, &r->PicPagesMatched, &r->PicWalkFail,
                           &r->PicMapStatus};
    r->PicBytes = (ULONG)bytes;
    return ArenaUp(v, &v->P, bytes, &rec, r, 0x330, MmCached);
}

static void VcmDown(VCM_STATE *v, VD4_RESULT *r)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    MarkR(r, 0x390, FALSE);
    /* VcmTeardown bits: 0x1-0x8 queue arena, 0x10-0x80 window/power (as op8vd3), 0x100-0x800 buffer arena, 0x1000-0x8000 pictures */
    ArenaDown(v, &v->P, &r->PicUnback, &r->PicUnreserve, &r->VcmTeardown, 12);
    ArenaDown(v, &v->B, &r->BufUnback, &r->BufUnreserve, &r->VcmTeardown, 8);
    ArenaDown(v, &v->Q, &r->Unback, &r->Unreserve, &r->VcmTeardown, 0);
    if (v->Active) { r->Deactivate = ((VCM_ONE)SLOT(f, 0xB8))(v->Avcm); r->VcmTeardown |= 0x10; }
    if (v->Avcm) { r->Deassoc = ((VCM_ONE)SLOT(f, 0xA8))(v->Avcm); r->VcmTeardown |= 0x20; }
    if (v->Window) { r->Free = ((VCM_ONE)SLOT(f, 0x58))(v->Window); r->VcmTeardown |= 0x40; }
    if (v->Powered) { r->PowerOff = ((SET_POWER)SLOT(f, 0x28))(v->Ctx, FALSE); r->VcmTeardown |= 0x80; }
    if (v->Gr1) MmUnmapIoSpace(v->Gr1, PAGE_SIZE);
    if (v->B60) MmUnmapIoSpace(v->B60, PAGE_SIZE);
    if (v->G0) MmUnmapIoSpace(v->G0, PAGE_SIZE);
    if (v->Cb) MmUnmapIoSpace(v->Cb, PAGE_SIZE);
    RtlZeroMemory(v, sizeof(*v));
}

/* ---- op8pil (op8vd3) ------------------------------------------------------------------------------------------ */
static NTSTATUS PilOpen(HANDLE *handle, VD4_RESULT *r)
{
    PWSTR list = NULL;
    UNICODE_STRING link;
    *handle = NULL;
    r->PilList = IoGetDeviceInterfaces(&Op8PilInterface, NULL, 0, &list);
    if (!NT_SUCCESS(r->PilList)) return r->PilList;
    if (!list[0]) { ExFreePool(list); return r->PilList = STATUS_NO_SUCH_DEVICE; }
    RtlInitUnicodeString(&link, list);
    if (list[link.Length / sizeof(WCHAR) + 1] != 0) { ExFreePool(list); return r->PilList = STATUS_OBJECT_NAME_COLLISION; }
    OBJECT_ATTRIBUTES attrs;
    IO_STATUS_BLOCK io;
    InitializeObjectAttributes(&attrs, &link, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    r->PilOpen = ZwCreateFile(handle, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, &attrs, &io, NULL, 0,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    ExFreePool(list);
    if (!NT_SUCCESS(r->PilOpen)) *handle = NULL;
    return r->PilOpen;
}

static NTSTATUS PilIoctl(HANDLE handle, ULONG code, PVOID in, ULONG inBytes, PVOID out, ULONG outBytes, uint32_t *info)
{
    IO_STATUS_BLOCK io;
    io.Status = STATUS_UNSUCCESSFUL;
    io.Information = 0;
    NTSTATUS s = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io, code, in, inBytes, out, outBytes);
    if (s == STATUS_PENDING) s = io.Status;
    if (info) *info = (ULONG)io.Information;
    return s;
}

#endif   /* !VD4_HOST */

/* ---- HFI transport ------------------------------------------------------------------------------------------ */
static void SoftInt(CTX *c)
{
    DSB();                                   /* queue words and cursors before the doorbell */
    VW(&c->io, CPU_IC_SOFTINT, 1);           /* venus_soft_int, hfi_venus.c:378-389 */
    c->r->SoftInts++;
}

static ULONG BufDev(CTX *c, ULONG i);
static BOOLEAN IsSessionMsg(ULONG type)
{
    return type != HFI_MSG_SYS_INIT && type != HFI_MSG_SYS_DEBUG && type != HFI_MSG_SYS_PROPERTY_INFO;
}

/* Image version string "14:VIDEO.VPU.1.0-00113-PROD-1" (sys_get_prop_image_version, hfi_msgs.c:289-330). */
static ULONG ParseNumber(const UCHAR *s, ULONG n, ULONG *i, ULONG *out)
{
    ULONG digits = 0, v = 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9' && digits < 9) { v = v * 10 + (s[*i] - '0'); ++*i; ++digits; }
    *out = v;
    return digits;
}
static void ParseVersion(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    static const UCHAR key[] = "VIDEO.VPU.";
    if (bytes <= 16) return;
    const UCHAR *s = (const UCHAR *)(p + 4);
    ULONG n = bytes - 16;
    if (n > sizeof(r->FwVersion)) n = sizeof(r->FwVersion);
    for (ULONG i = 0; i < n; ++i) r->FwVersion[i] = s[i];
    for (ULONG i = 0; i + sizeof(key) - 1 < n; ++i) {
        ULONG k = 0;
        while (k < sizeof(key) - 1 && s[i + k] == key[k]) ++k;
        if (k != sizeof(key) - 1) continue;
        ULONG at = i + k, major, minor, rev;
        if (!ParseNumber(s, n, &at, &major) || at >= n || s[at++] != '.') return;
        if (!ParseNumber(s, n, &at, &minor) || at >= n || s[at++] != '-') return;
        if (!ParseNumber(s, n, &at, &rev)) return;
        r->FwRev = (major << 24) | ((minor & 0xFF) << 16) | (rev & 0xFFFF);
        r->Flags2 |= F2_VERSION_PARSED;
        /* vdec.c:569-580: IRIS2 firmware <= 1.0.87 wants a NULL EOS address, newer 0xdeadb000 (iris always) */
        r->DrainAddr = (major == 1 && minor == 0 && rev <= 87) ? 0 : 0xdeadb000u;
        return;
    }
}

/* event_seq_changed (hfi_msgs.c:22-160); iris_hfi_gen1_read_changed_params (iris_hfi_gen1_response.c:15-151) */
static void ParseSeq(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG words = bytes / 4;
    r->SeqEvents++;
    r->SeqData1 = p[4];
    r->SeqProps = p[5];
    r->SeqUs = Since(c);
    for (ULONG i = 0; i < VD4_SEQ_RAW; ++i) r->SeqRaw[i] = 6 + i < words ? p[6 + i] : 0;
    r->Flags2 |= F2_SEQ_EVENT | F2_PROGRESS;
    if (p[4] == HFI_EVENT_DATA_SEQ_INSUFFICIENT) r->Flags2 |= F2_INSUFFICIENT;
    if (p[4] != HFI_EVENT_DATA_SEQ_SUFFICIENT && p[4] != HFI_EVENT_DATA_SEQ_INSUFFICIENT) {
        r->SeqParseEnd = 0xFFFF0001u;
        return;
    }
    ULONG n = p[5], at = 6;
    if (!n) { r->SeqParseEnd = 0xFFFF0002u; return; }
    while (n--) {
        if (at >= words) { r->SeqParseEnd = 0xFFFF0003u; return; }
        ULONG ptype = p[at++], need = 0;
        switch (ptype) {
        case HFI_PROPERTY_PARAM_FRAME_SIZE: need = 3; break;                 /* hfi_framesize {type, w, h} */
        case HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT: need = 2; break;      /* {profile, level} */
        case HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH: need = 2; break;        /* {buffer_type, bit_depth} */
        case HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT: need = 1; break;            /* {progressive_only} */
        case HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE: need = 1; break;          /* {colour_space} */
        case HFI_PROPERTY_CONFIG_VDEC_ENTROPY: need = 1; break;
        case HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS: need = 8; break;       /* hfi_buffer_requirements */
        case HFI_INDEX_EXTRADATA_INPUT_CROP: need = 7; break;                /* {size, version, port, l, t, w, h} */
        case HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS: need = 5; break;            /* {..., fw_min_cnt} */
        default: need = 0; break;                                            /* Linux: size_read = 0 */
        }
        if (at + need > words) { r->SeqParseEnd = 0xFFFF0004u; return; }
        const uint32_t *d = p + at;
        switch (ptype) {
        case HFI_PROPERTY_PARAM_FRAME_SIZE: r->SeqWidth = d[1]; r->SeqHeight = d[2]; break;
        case HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT: r->SeqProfile = d[0]; r->SeqLevel = d[1]; break;
        case HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH: r->SeqBitDepth = d[1]; break;
        case HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT: r->SeqPicStruct = d[0]; break;
        case HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE: r->SeqColour = d[0]; break;
        case HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS: r->SeqBufCountMin = d[4]; break;   /* count_min (6xx order) */
        case HFI_INDEX_EXTRADATA_INPUT_CROP: r->SeqCropW = d[5]; r->SeqCropH = d[6]; break;
        case HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS: r->SeqDpbFwMin = d[4]; break;
        default: break;
        }
        at += need;
    }
    r->SeqParseEnd = at * 4;
}

/* hfi_event_notify (hfi_msgs.c:225-280) and event_session_error (:195-223) */
static void HandleEvent(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    if (bytes < 24) return;
    ULONG id = p[3];
    if (!(r->Flags & F_EVENT)) { r->Flags |= F_EVENT; r->EventId = id; r->EventData1 = p[4]; }
    switch (id) {
    case HFI_EVENT_SYS_ERROR:
        r->Flags |= F_SYS_ERROR;
        c->fatal = TRUE;
        break;
    case HFI_EVENT_SESSION_ERROR:
        r->SessionErrorCount++;
        r->SessionErrorData1 = p[4];
        r->SessionErrorData2 = p[5];
        switch (p[4]) {
        case 0x1012: case 0x1010: case 0x1008: case 0x1013:   /* non-fatal in Linux (hfi_msgs.c:207-213) */
            break;
        default:
            r->Flags2 |= F2_SESSION_ERROR;
            c->sessionError = TRUE;
            break;
        }
        break;
    case HFI_EVENT_SESSION_SEQUENCE_CHANGED:
        ParseSeq(c, p, bytes);
        break;
    case HFI_EVENT_RELEASE_BUFFER_REFERENCE:     /* {packet_buffer, extradata_buffer, output_tag} hfi_msgs.h:56-60 */
        r->ReleaseRefCount++;
        if (bytes >= 36 && p[8] < 32 && c->opbHeld[p[8]]) {   /* ext_event_data = {packet_buffer, extradata_buffer, output_tag} */
            c->opbHeld[p[8]] = FALSE;
            r->Flags2 |= F2_PROGRESS;
        }
        break;
    default:
        r->OtherEvents++;
        break;
    }
}

static void HandleMsg(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG type = p[1];
    if (bytes < 8) return;
    if (IsSessionMsg(type) && (bytes < 12 || p[2] != c->sid) && type != HFI_MSG_EVENT_NOTIFY) {
        r->OtherEvents += 0x10000;           /* a session message that is not ours */
        return;
    }
    switch (type) {
    case HFI_MSG_SYS_INIT:
        if (bytes >= 16 && !(r->Flags & F_INIT_DONE)) {   /* {hdr, error_type, num_properties, data} */
            r->Flags |= F_INIT_DONE;
            r->InitDoneError = p[2];
            r->InitDoneProps = p[3];
            r->InitDoneBytes = bytes;
            r->InitDoneUs = Since(c);
            if (p[2] == HFI_ERR_NONE) r->Flags |= F_INIT_DONE_OK;
        }
        break;
    case HFI_MSG_SYS_PROPERTY_INFO:          /* {hdr, num_properties, property, data[]} hfi_msgs.h:113-118 */
        if (!(r->Flags & F_VERSION)) {
            r->Flags |= F_VERSION;
            r->VersionBytes = bytes;
            r->VersionUs = Since(c);
            if (bytes >= 16 && p[3] == HFI_PROPERTY_SYS_IMAGE_VERSION) ParseVersion(c, p, bytes);
        }
        break;
    case HFI_MSG_EVENT_NOTIFY:
        HandleEvent(c, p, bytes);
        break;
    case HFI_MSG_SESSION_PROPERTY_INFO:      /* {shdr, num_properties, property, bufreq[]} (:234-239, :422-451) */
        if (bytes >= 20 && p[4] == HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS) {
            ULONG n = (bytes - 20) / 32;
            r->FwReqBytes = bytes;
            r->FwReqUs = Since(c);
            r->FwReqCount = n;
            r->FwReqError = (bytes - 20) % 32;
            for (ULONG i = 0; i < n && i < VD4_FWREQ_MAX; ++i)
                for (ULONG k = 0; k < 8; ++k) r->FwReq[i * 8 + k] = p[5 + i * 8 + k];
            if (n) r->Flags2 |= F2_FWREQ;
        }
        if (c->wantType == type) { c->got = TRUE; c->gotError = HFI_ERR_NONE; }
        return;
    case HFI_MSG_SESSION_EMPTY_BUFFER:       /* {shdr, error_type, offset, filled_len, input_tag, packet_buffer..} */
        if (bytes >= EBD_WORDS * 4) {
            r->EbdCount++;
            ULONG slot = NO_BUF;
            for (ULONG i = 0; i < INPUT_BUFS; ++i)
                if (c->inBusy[i] && BufDev(c, c->inFirst + i) == p[EBD_PACKET_BUFFER]) slot = i;
            if (slot != NO_BUF && c->inFrame[slot] == p[EBD_INPUT_TAG]) {
                c->inBusy[slot] = FALSE;
                r->InputsReturned++;
                if (p[EBD_ERROR]) r->InputErrors++;
            } else if (r->DrainSent && p[EBD_PACKET_BUFFER] == r->DrainAddr) {
                r->DrainReturned++;
            } else {
                r->BadReturns++;
            }
            if (!(r->Flags2 & F2_EBD)) {
                r->EbdError = p[EBD_ERROR];
                r->EbdFilled = p[EBD_FILLED_LEN];
                r->EbdUs = Since(c);
            }
            r->Flags2 |= F2_EBD | F2_PROGRESS;
        }
        break;
    case HFI_MSG_SESSION_FILL_BUFFER:        /* hfi_msg_session_fbd_uncompressed_plane0_pkt, hfi_msgs.h:182-207 */
        if (bytes >= FBD_WORDS * 4) {
            r->FbdCount++;
            for (ULONG k = 0; k < FBD_WORDS; ++k) r->FbdLast[k] = p[k];
            if (p[FBD_FLAGS] & HFI_BUFFERFLAG_EOS) r->EosSeen++;
            if (p[FBD_STREAM_ID] == 1) {
                r->FbdOpbCount++;
                if (c->outWrite - c->outRead < OUT_MAX) {
                    for (ULONG k = 0; k < FBD_WORDS; ++k) c->out[c->outWrite % OUT_MAX][k] = p[k];
                    c->outUs[c->outWrite % OUT_MAX] = Since(c);
                    c->outWrite++;
                    r->Flags2 |= F2_PROGRESS;
                } else {
                    r->BadReturns++;
                }
                if (p[FBD_FILLED_LEN] && !(r->Flags2 & F2_FBD_OPB)) {
                    for (ULONG k = 0; k < FBD_WORDS; ++k) r->FbdOpb[k] = p[k];
                    r->FbdOpbUs = Since(c);
                    r->DecodeUs = c->etbUs ? (ULONG)(NowUs() - c->etbUs) : 0;
                    r->Flags2 |= F2_FBD_OPB;
                }
            } else {
                r->FbdDpbCount++;
            }
        }
        break;
    default:
        break;
    }
    /* every "done" message carries error_type in word 3 (hfi_msgs.h:62-251) */
    if (c->wantType == type && bytes >= 16) { c->got = TRUE; c->gotError = p[3]; }
}

static void RecordBad(CTX *c, unsigned which, enum venus_queue_result res, const VENUS_RECV_DIAG *d)
{
    VD4_RESULT *r = c->r;
    if (r->BadRecvCount++) return;
    r->BadRecvFirstUs = Since(c);
    r->BadRecvFirst = (which << 8) | (ULONG)res;
    r->BadDiagSize = d->SizeWord;
    r->BadDiagCopied0 = d->Copied0;
    for (ULONG i = 0; i < VenusHeaderWords; ++i) r->BadDiagHeader[i] = d->Header[i];
    for (ULONG i = 0; i < 8; ++i) r->BadDiagRing[i] = d->Ring[i];
}

/* Drain one firmware-to-host queue (venus_isr_thread + venus_flush_debug_queue). Returns TRUE when the queue is
   declared bad: a non-Ok result that does not clear within NOT_READY_LIMIT_US at the same read index. */
static BOOLEAN DrainQueue(CTX *c, unsigned which)
{
    VD4_RESULT *r = c->r;
    for (ULONG n = 0; n < 512; ++n) {
        size_t bytes = 0;
        int notify = 0;
        VENUS_RECV_DIAG diag;
        RtlZeroMemory(&diag, sizeof(diag));
        enum venus_queue_result res = venus_queue_receive(c->q, which, c->rx, VenusPacketMax, &bytes, &notify, &diag);
        if (which == 1) r->LastRecv = (which << 8) | (ULONG)res;   /* message queue only (D3 lost it to dbg Empty) */
        if (res == VenusQueueEmpty) { c->nrActive[which] = FALSE; return FALSE; }
        if (res == VenusQueueDropped) {         /* Linux: -EBADMSG, read = write, keep going */
            r->DroppedCount++;
            RecordBad(c, which, res, &diag);
            if (notify) SoftInt(c);
            continue;
        }
        if (res != VenusQueueOk) {              /* NotReady / Invalid: nothing consumed, retry on the next poll */
            ULONG rd = diag.Header[12];
            ULONG64 now = NowUs();
            if (!c->nrActive[which] || c->nrRead[which] != rd) {
                c->nrActive[which] = TRUE;
                c->nrRead[which] = rd;
                c->nrSince[which] = now;
                RecordBad(c, which, res, &diag);
            } else if (now - c->nrSince[which] > NOT_READY_LIMIT_US) {
                r->Flags |= F_QUEUE_BAD;
                r->QueueBadUs = Since(c);
                return TRUE;
            }
            return FALSE;
        }
        if (c->nrActive[which]) {
            c->nrActive[which] = FALSE;
            r->BadRecvResolved++;
            r->Flags2 |= F2_NOT_READY_SEEN;
        }
        if (which == 2) {
            r->DbgCount++;
            r->DbgBytes += (ULONG)bytes;
            if (c->rx[1] == HFI_MSG_SYS_DEBUG) AppendDbgText(c, c->rx, (ULONG)bytes);
        } else {
            r->MsgCount++;
            r->MsgBytes += (ULONG)bytes;
            LogPkt(c, 0, 1, c->rx, (ULONG)bytes);
            HandleMsg(c, c->rx, (ULONG)bytes);
        }
        if (notify) SoftInt(c);                 /* firmware asked for tx space (tx_req) */
    }
    return FALSE;
}

/* Bounded poll (no ISR): clear A2H like venus_isr (hfi_venus.c:1132-1168, IRIS2 writes A2HSOFTINTCLR only), drain
   both queues, stop on the wanted reply, a Flags/Flags2 bit, SYS_ERROR, watchdog, a bad queue, or a deadline. */
static ULONG Pump(CTX *c, ULONG ms, ULONG flagsMask, ULONG flags2Mask)
{
    VD4_RESULT *r = c->r;
    ULONG64 start = NowUs(), limit = start + (ULONG64)ms * 1000;
    if (limit > c->t0 + c->deadline) limit = c->t0 + c->deadline;
    for (;;) {
        r->MsgPolls++;
        ULONG status = VR(&c->io, WRAPPER_INTR_STATUS);
        r->LastIntrStatus = status;
        if (status & (INTR_A2HCPU | INTR_A2HWD)) {
            if (!r->IntrClears) r->FirstIntrStatus = status;
            VW(&c->io, CPU_CS_A2HSOFTINTCLR, 1);
            r->IntrClears++;
        }
        if (status & INTR_A2HWD) { r->Flags |= F_WATCHDOG; c->fatal = TRUE; }
        DSB();
        BOOLEAN bad = DrainQueue(c, 1);
        bad |= DrainQueue(c, 2);
        if (bad) c->fatal = TRUE;
        if (c->fatal) return PumpFatal;
        if (c->wantType && c->got) return PumpDone;
        if ((flagsMask && (r->Flags & flagsMask)) || (flags2Mask && (r->Flags2 & flags2Mask))) return PumpDone;
        ULONG64 now = NowUs();
        if (now >= c->t0 + c->deadline) {
            c->expired = TRUE;
            r->Flags2 |= F2_DEADLINE;
            if (!r->DeadlineHit) r->DeadlineHit = r->Stage;
            return PumpExpired;
        }
        if (now >= limit) return PumpTimeout;
        SleepMs(1);
    }
}

/* venus_iface_cmdq_write_nolock (hfi_venus.c:391-428): write, ring the doorbell if the firmware asked (rx_req). */
static ULONG Send(CTX *c, BOOLEAN sync)
{
    int notify = 0;
    ULONG bytes = c->tx[0];
    enum venus_queue_result res = venus_queue_send(c->q, c->tx, bytes, sync, &notify);
    if (res == VenusQueueFull) {            /* 800 KiB ring: not expected; give the firmware 20 ms, retry once */
        Pump(c, 20, 0, 0);
        res = venus_queue_send(c->q, c->tx, bytes, sync, &notify);
    }
    LogPkt(c, 1, 0, c->tx, res == VenusQueueOk ? bytes : 0);
    if (res != VenusQueueOk) return VD4_ST_SEND;
    if (notify) SoftInt(c);
    return 0;
}

/* A synchronous command (Linux sync = true, then wait_session_msg): send, wait for `want` from our session. */
static ULONG Request(CTX *c, ULONG want, ULONG ms)
{
    if (c->fatal || c->expired) return VD4_ST_FATAL;
    c->wantType = want;
    c->got = FALSE;
    c->gotError = 0;
    if (Send(c, TRUE)) { c->wantType = 0; return VD4_ST_SEND; }
    ULONG p = Pump(c, ms, 0, 0);
    c->wantType = 0;
    if (c->got) return c->gotError;
    return p == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL;
}

static BOOLEAN Stopped(CTX *c) { return c->fatal || c->expired || c->sessionError; }

/* SESSION_SET_PROPERTY (no reply; errors arrive as session-error events). Returns 0 or VD4_ST_SEND. */
static ULONG Prop(CTX *c, ULONG ptype, const uint32_t *payload, ULONG words)
{
    pkt_session_set_property(c->tx, c->sid, ptype, payload, words);
    return Send(c, FALSE);
}

/* op8venus: clean + invalidate one range. The lines of P are only ever clean after the first call (the CPU does not write there). */
static void CacheSync(CTX *c, volatile UCHAR *va, ULONG bytes)
{
#ifndef VD4_HOST
    ULONG line = c->cacheLine;
    ULONG64 at = (ULONG64)va & ~(ULONG64)(line - 1), end = (ULONG64)va + bytes;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; at < end; at += line) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)c; (void)va; (void)bytes;
#endif
}

/* ---- session buffers (arena B, 4 KiB bump allocator like dma_alloc_attrs pages) ----------------------------- */
static ULONG Alloc(CTX *c, ULONG type, ULONG size, ULONG tag)
{
    VD4_RESULT *r = c->r;
    ULONG aligned = (size + 0xFFF) & ~0xFFFu;
    const BOOLEAN pic = c->service && type == HFI_BUFFER_OUTPUT2;       /* op8venus: pictures live in the cached arena P */
    const VCM_ARENA *a = pic ? &c->v->P : &c->v->B;
    ULONG *bump = pic ? &c->pbump : &c->bump;
    if (!a->Va || !size || r->BufCount >= VD4_BUF_MAX || aligned > (ULONG)a->Bytes - *bump) {
        r->Flags2 |= F2_ALLOC_FAIL;
        return NO_BUF;
    }
    ULONG i = r->BufCount++;
    uint32_t *e = &r->BufTable[i * VD4_BUF_WORDS];
    e[0] = type;
    e[1] = (ULONG)a->Dev + *bump;
    e[2] = size;
    e[3] = tag;
    *bump += aligned;
    r->BufUsed = c->bump + c->pbump;
    return i;
}
static ULONG BufDev(CTX *c, ULONG i) { return c->r->BufTable[i * VD4_BUF_WORDS + 1]; }
static ULONG BufSize(CTX *c, ULONG i) { return c->r->BufTable[i * VD4_BUF_WORDS + 2]; }
static volatile UCHAR *BufVa(CTX *c, ULONG i)
{
    const VCM_ARENA *a = c->service && c->r->BufTable[i * VD4_BUF_WORDS] == HFI_BUFFER_OUTPUT2 ? &c->v->P : &c->v->B;
    return a->Va + (BufDev(c, i) - (ULONG)a->Dev);
}

/* Host buffer sizes, Linux v6 (platform_get_bufreq helpers.c:619-665 -> bufreq_dec hfi_plat_bufs_v6.c:1182-1257):
   params width/height = the capture size (inst->width/height, height aligned to 32 by vdec_try_fmt_common
   vdec.c:211-212); split mode, 4 VPP pipes (core.c:1047). */
static ULONG IntSize(ULONG codec, ULONG which, ULONG w, ULONG h)
{
    if (codec == HFI_VIDEO_CODEC_H264) switch (which) {
    case IntScratch: return v6_h264_scratch(w, h);
    case IntScratch1: return v6_h264_scratch1(w, h, 1, 4);
    case IntPersist1: return v6_h264_persist1();
    default: return 0;
    }
    switch (which) {
    case IntScratch: return v6_vp9_scratch(w, h);
    case IntScratch1: return v6_vp9_scratch1(w, h, 1, 4);
    case IntPersist1: return v6_vp9_persist1();
    default: return 0;               /* SCRATCH_2 and PERSIST: bufreq size 0 for decoders -> skipped */
    }
}
static ULONG FwSize(CTX *c, ULONG type)
{
    VD4_RESULT *r = c->r;
    for (ULONG i = 0; i < r->FwReqCount && i < VD4_FWREQ_MAX; ++i)
        if (r->FwReq[i * 8] == type) return r->FwReq[i * 8 + 1];
    return 0;
}

/* ---- the decode session ------------------------------------------------------------------------------------- */
/* vdec_output_conf (vdec.c:748-871) for split mode: OPB = OUTPUT2 NV12, DPB = OUTPUT NV12_UBWC. */
static ULONG OutputConf(CTX *c, ULONG w, ULONG h)
{
    VD4_RESULT *r = c->r;
    ULONG e = 0;
    uint32_t a[10];
    /* venus_helper_get_work_mode helpers.c:1152-1172: mode 1 up to 3600 macroblocks, else 2 (both VPP stages) */
    a[0] = (V6_ALIGN(w, 16) / 16) * (V6_ALIGN(h, 16) / 16) <= 3600 ? VIDC_WORK_MODE_1 : VIDC_WORK_MODE_2;
    r->WorkMode = a[0];
    e |= Prop(c, HFI_PROPERTY_PARAM_WORK_MODE, a, 1);
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = HFI_COLOR_FORMAT_NV12;          /* set_raw_format(opb) helpers.c:1250-1280 */
    e |= Prop(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT, a, 2);
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = 2;                  /* set_format_constraints helpers.c:1189-1215 */
    a[2] = 128; a[3] = 8192; a[4] = 32; a[5] = 256;       /* plane 0: stride x128, max 8192, height x32, align 256 */
    a[6] = 128; a[7] = 8192; a[8] = 16; a[9] = 256;       /* plane 1: height x16 */
    e |= Prop(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO, a, 10);
    a[0] = HFI_BUFFER_OUTPUT; a[1] = 0;                   /* set_multistream(false, true) helpers.c:1282-1301, */
    e |= Prop(c, HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM, a, 2);   /* 3xx packer {type, enable} hfi_cmds.c:1147-1154 */
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = 1;
    e |= Prop(c, HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM, a, 2);
    a[0] = HFI_BUFFER_OUTPUT; a[1] = HFI_COLOR_FORMAT_NV12_UBWC;     /* set_raw_format(dpb) */
    e |= Prop(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT, a, 2);
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = w; a[2] = h;        /* set_output_resolution helpers.c:1137-1150 */
    e |= Prop(c, HFI_PROPERTY_PARAM_FRAME_SIZE, a, 3);
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = c->opbSize;          /* set_bufsize {type, size} helpers.c:1325-1334, */
    e |= Prop(c, HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL, a, 2);  /* OUTPUT2 first (vdec.c:847-861) */
    a[0] = HFI_BUFFER_OUTPUT; a[1] = c->dpbSize;
    e |= Prop(c, HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL, a, 2);
    /* BUFFER_ALLOC_MODE (set_dyn_bufmode) is -ENOTSUPP on 4xx/6xx (hfi_cmds.c:1283-1290): not sent */
    c->width = w;
    c->height = h;
    return e;
}

/* venus_helper_set_num_bufs (helpers.c:1217-1248) with the 4xx packer {type, count_actual, count_min_host =
   count_actual} (hfi_cmds.c:1211-1219). Input 32 like iris (iris_hfi_gen1_command.c:888-899), outputs
   VB2_MAX_FRAME = 32 (vdec.c:1159-1161, 1063-1066). */
#define BUFS_TOLD 32u   /* count we give the firmware for INPUT/OUTPUT/OUTPUT2; it sends this back as fw_min_cnt */
static ULONG NumBufs(CTX *c)
{
    ULONG e = 0;
    uint32_t a[3];
    a[0] = HFI_BUFFER_INPUT; a[1] = BUFS_TOLD; a[2] = BUFS_TOLD;
    e |= Prop(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    a[0] = HFI_BUFFER_OUTPUT; a[1] = BUFS_TOLD; a[2] = BUFS_TOLD;
    e |= Prop(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    a[0] = HFI_BUFFER_OUTPUT2; a[1] = BUFS_TOLD; a[2] = BUFS_TOLD;
    e |= Prop(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    return e;
}

/* intbufs_set_buffer (helpers.c:233-290): one SET_BUFFERS per buffer, not synchronous. */
static ULONG SetInternal(CTX *c, ULONG which)
{
    ULONG i = c->intBuf[which];
    if (i == NO_BUF) return 0;
    pkt_session_set_buffers(c->tx, c->sid, IntType[which], BufSize(c, i), BufDev(c, i));
    ULONG s = Send(c, FALSE);
    if (!s) c->intSet[which] = TRUE;
    return s;
}
/* intbufs_unset_buffers (helpers.c:292-318): RELEASE_BUFFERS with response_required, synchronous. */
static ULONG ReleaseInternal(CTX *c, ULONG which)
{
    ULONG i = c->intBuf[which];
    if (i == NO_BUF || !c->intSet[which]) return 0;
    pkt_session_release_buffers(c->tx, c->sid, IntType[which], BufSize(c, i), BufDev(c, i), 1);
    ULONG s = Request(c, HFI_MSG_SESSION_RELEASE_BUFFERS, 500);
    c->intSet[which] = FALSE;               /* Linux frees the memory whatever the answer */
    return s;
}

/* output_buffer_count (hfi_plat_bufs_v6.c:1157-1180): how many pictures of each kind (OUTPUT and OUTPUT2) the decoder gets. */
static ULONG Pictures(ULONG codec) { return codec == HFI_VIDEO_CODEC_H264 ? V6_H264_OUTPUT_MIN_COUNT : V6_VP9_OUTPUT_MIN_COUNT; }

/* What AllocAll() and Reconfigure() take from the arena, with 2 MiB to spare (op8vd4 had a fixed 32 MiB). */
static ULONG64 PlanPictures(ULONG codec, ULONG w, ULONG h)
{
    ULONG64 n = (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_bytes(w, V6_ALIGN(h, 32)), v6_nv12_bytes(w, h)), 4096);
    return (n + 0xFFFF) & ~0xFFFFULL;
}

static ULONG64 PlanBytes(ULONG codec, ULONG w, ULONG h)
{
    ULONG h32 = V6_ALIGN(h, 32);
    ULONG64 n = 0x200000;
    for (ULONG k = 0; k < IntCount; ++k) n += V6_ALIGN(v6_max(IntSize(codec, k, w, h32), IntSize(codec, k, w, h)), 4096);
    n += (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_ubwc_bytes(w, h32), v6_nv12_ubwc_bytes(w, h)), 4096);
    n += (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_bytes(w, h32), v6_nv12_bytes(w, h)), 4096);
    n += (ULONG64)INPUT_BUFS * V6_ALIGN(v6_compressed_v4l2(w, h), 4096);
    return (n + 0xFFFF) & ~0xFFFFULL;
}

static ULONG AllocAll(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG w = c->ivf.width, h = c->ivf.height, h32 = V6_ALIGN(h, 32);
    const ULONG pictures = Pictures(c->codec);
    r->LinuxSize[0] = IntSize(c->codec, IntScratch, w, h32);
    r->LinuxSize[1] = IntSize(c->codec, IntScratch1, w, h32);
    r->LinuxSize[2] = IntSize(c->codec, IntPersist1, w, h32);
    r->LinuxSize[3] = v6_nv12_bytes(w, h32);
    r->LinuxSize[4] = v6_nv12_ubwc_bytes(w, h32);
    r->LinuxSize[5] = v6_compressed_v4l2(w, h);
    r->LinuxSize[6] = v6_vp9_input_linux(w, h32);
    r->LinuxSize[7] = IntSize(c->codec, IntScratch, w, h);
    r->LinuxSize[8] = IntSize(c->codec, IntScratch1, w, h);
    r->LinuxSize[9] = 4;
    r->LinuxSize[10] = pictures;
    r->LinuxSize[11] = pictures;
    for (ULONG k = 0; k < IntCount; ++k) {
        ULONG size = v6_max3(IntSize(c->codec, k, w, h32), IntSize(c->codec, k, w, h), FwSize(c, IntType[k]));
        c->intBuf[k] = size ? Alloc(c, IntType[k], size, 0) : NO_BUF;
        if (size && c->intBuf[k] == NO_BUF) return 1;
    }
    c->dpbSize = v6_max3(r->LinuxSize[4], v6_nv12_ubwc_bytes(w, h), FwSize(c, HFI_BUFFER_OUTPUT));
    c->opbSize = v6_max3(r->LinuxSize[3], v6_nv12_bytes(w, h), FwSize(c, HFI_BUFFER_OUTPUT2));
    c->inputSize = r->LinuxSize[5];          /* the V4L2 default compressed sizeimage (Linux never tells the fw) */
    c->dpbFirst = r->BufCount;
    for (ULONG k = 0; k < pictures; ++k)          /* dpb_out_tag from VB2_MAX_FRAME (helpers.c:214) */
        if (Alloc(c, HFI_BUFFER_OUTPUT, c->dpbSize, 32 + k) == NO_BUF) return 2;
    c->opbFirst = r->BufCount;
    for (ULONG k = 0; k < pictures; ++k)
        if (Alloc(c, HFI_BUFFER_OUTPUT2, c->opbSize, k) == NO_BUF) return 3;
    c->inFirst = r->BufCount;
    for (ULONG k = 0; k < INPUT_BUFS; ++k)
        if (Alloc(c, HFI_BUFFER_INPUT, c->inputSize, k) == NO_BUF) return 4;
    r->DpbCount = r->OpbCount = pictures;
    DSB();
    return 0;
}

/* venus_helper_queue_dpb_bufs (helpers.c:103-160) then venus_helper_process_initial_cap_bufs: FTB stream 0 for
   the DPB (OUTPUT), stream 1 for the OPB (OUTPUT2) (pkt_session_ftb hfi_cmds.c:313-337). */
static ULONG QueueOutputs(CTX *c)
{
    VD4_RESULT *r = c->r;
    for (ULONG k = 0; k < r->DpbCount; ++k) {
        ULONG i = c->dpbFirst + k;
        pkt_session_ftb(c->tx, c->sid, 0, BufSize(c, i), 32 + k, BufDev(c, i));
        if (Send(c, FALSE)) return VD4_ST_SEND;
        r->DpbQueued++;
    }
    for (ULONG k = 0; k < r->OpbCount; ++k) {
        ULONG i = c->opbFirst + k;
        if (c->service) CacheSync(c, BufVa(c, i), BufSize(c, i));       /* no dirty line may be written back over a picture later */
        pkt_session_ftb(c->tx, c->sid, 1, BufSize(c, i), k, BufDev(c, i));
        if (Send(c, FALSE)) return VD4_ST_SEND;
        r->OpbQueued++;
        c->opbFw[k] = TRUE;
    }
    r->Flags2 |= F2_OUTPUTS_QUEUED;
    return 0;
}

/* 2026-12-16: op8vd6: decode a whole stream.
   Up to INPUT_BUFS packets are with the firmware at once; every output buffer (OUTPUT2, linear NV12) goes back as soon as its picture
   has been hashed. The decoder's own pictures (OUTPUT, UBWC) stay with the firmware until the flush: Linux only queues those again
   after a flush (vdec.c:1051, 1127), and #108 showed all 11 coming back there and not before. */
static ULONG SendFrame(CTX *c)
{
    VD4_RESULT *r = c->r;
    const uint8_t *data;
    uint32_t size, pos = c->ivfPos;
    ULONG slot = NO_BUF;
    for (ULONG i = 0; i < INPUT_BUFS && slot == NO_BUF; ++i) if (!c->inBusy[i]) slot = i;
    if (slot == NO_BUF) return 20;
    if (c->service) {
        SRV_REQ *q = c->req;
        if (!q || c->reqSent >= q->packets) return 21;
        data = c->reqSent ? &q->showByte : q->data;
        size = c->reqSent ? 1 : q->size;
    } else if (!ivf_next(&c->ivf, &pos, &data, &size)) return 21;
    if (size > c->inputSize) return 22;
    ULONG buf = c->inFirst + slot;
    RtlCopyMemory((PVOID)BufVa(c, buf), data, size);
    DSB();
    c->inBusy[slot] = TRUE;
    c->inFrame[slot] = c->nextFrame;
    c->sentUs = Since(c);
    pkt_session_etb(c->tx, c->sid, 0, c->inputSize, size, c->nextFrame, BufDev(c, buf));
    if (Send(c, FALSE)) return 23;
    c->ivfPos = pos;
    c->nextFrame++;
    c->reqSent++;
    r->InputsSent++;
    r->InputBytes += size;
    ULONG busy = 0;
    for (ULONG i = 0; i < INPUT_BUFS; ++i) busy += c->inBusy[i];
    if (busy > r->MaxInputs) r->MaxInputs = busy;
    return 0;
}

/* Hash the visible part of output buffer k: stride and plane offset as OutputConf() told the firmware. The mapping is write-combined,
   so each row is copied to cached memory once. */
static uint64_t HashPicture(CTX *c, ULONG k)
{
    ULONG stride = v6_nv12_y_stride(c->width), w = c->ivf.width, h = c->ivf.height;
    ULONG chroma = stride * v6_nv12_y_scanlines(c->height);
    volatile UCHAR *base = BufVa(c, c->opbFirst + k);
    uint64_t hash = PIC_HASH_SEED;
    DSB();
    for (ULONG y = 0; y < h + h / 2; ++y) {
        ULONG at = y < h ? y * stride : chroma + (y - h) * stride;
        RtlCopyMemory(c->row, (const VOID *)(base + at), w);
        hash = pic_hash_row(hash, c->row, w);
    }
    return hash;
}

static ULONG Requeue(CTX *c, ULONG k)
{
    ULONG i = c->opbFirst + k;
    pkt_session_ftb(c->tx, c->sid, 1, BufSize(c, i), k, BufDev(c, i));
    if (Send(c, FALSE)) return 30;
    c->opbFw[k] = TRUE;
    c->r->Requeued++;
    return 0;
}

/* One returned output. 0 = go on, 1 = end of stream, else an error. */
static ULONG TakeOutput(CTX *c, const uint32_t *f, ULONG us)
{
    VD4_RESULT *r = c->r;
    ULONG k = f[FBD_OUTPUT_TAG], flags = f[FBD_FLAGS], filled = f[FBD_FILLED_LEN];
    if (k >= r->OpbCount || k >= 32 || !c->opbFw[k] || f[FBD_PACKET_BUFFER] != BufDev(c, c->opbFirst + k)) { r->BadReturns++; return 40; }
    c->opbFw[k] = FALSE;
    if (flags & HFI_BUFFERFLAG_DATACORRUPT) r->CorruptOutputs++;
    /* i2 (#111): the firmware marks its empty end-of-stream buffer DROP_FRAME as well; that one is no lost picture */
    if (flags & HFI_BUFFERFLAG_EOS) { r->EosFlags = flags; r->EosFilled = filled; }
    else if (flags & HFI_BUFFERFLAG_DROP_FRAME) r->DroppedOutputs++;
    if (filled && !(flags & HFI_BUFFERFLAG_DROP_FRAME)) {
        ULONG n = r->Outputs;
        if (n >= c->ivf.frames) return 41;              /* more pictures than packets */
        VD6_FRAME *rec = &c->frames[n];
        rec->Input = f[FBD_INPUT_TAG]; rec->Opb = k; rec->Flags = flags; rec->Filled = filled; rec->DoneUs = us;
        rec->Width = f[FBD_FRAME_WIDTH]; rec->Height = f[FBD_FRAME_HEIGHT];
        if (!n) r->FirstOutUs = us;
        r->LastOutUs = us;
        r->Outputs++;
        if (rec->Width != c->ivf.width || rec->Height != c->ivf.height || f[FBD_OFFSET] || filled > BufSize(c, c->opbFirst + k)) return 42;
        if (!(r->Options & OPT_NO_HASH)) {
            ULONG64 t = NowUs();
            rec->Hash = HashPicture(c, k);
            r->HashUs += (ULONG)(NowUs() - t);
            if (n < c->refCount) {
                rec->HashOk = rec->Hash == c->ref[n];
                if (rec->HashOk) r->HashMatch++;
                else if (!r->HashBad++) r->HashFirstBad = n;
            }
        }
    } else {
        r->EmptyOutputs++;
    }
    if (flags & HFI_BUFFERFLAG_EOS) return 1;             /* HandleMsg() counts EosSeen */
    if (flags & HFI_BUFFERFLAG_READONLY) { c->opbHeld[k] = TRUE; r->HeldOutputs++; return 0; }
    return Requeue(c, k);
}

static ULONG StreamLoop(CTX *c)
{
    VD4_RESULT *r = c->r;
    const ULONG sequence = r->SeqEvents;
    const BOOLEAN one = (r->Options & OPT_ONE_BY_ONE) != 0;     /* every packet of these streams gives exactly one output */
    ULONG e;
    for (;;) {
        while (c->outRead != c->outWrite) {
            ULONG waiting = c->outWrite - c->outRead;
            if (waiting > r->MaxOutputs) r->MaxOutputs = waiting;
            uint32_t f[FBD_WORDS];
            for (ULONG k = 0; k < FBD_WORDS; ++k) f[k] = c->out[c->outRead % OUT_MAX][k];
            ULONG us = c->outUs[c->outRead % OUT_MAX];
            c->outRead++;
            if (one && c->outRead > 1 && c->outRead == c->nextFrame && !r->DrainSent) {     /* packet 1 also waited for the buffers */
                ULONG lat = us - c->sentUs;
                if (!r->LatCount || lat < r->LatMinUs) r->LatMinUs = lat;
                if (lat > r->LatMaxUs) r->LatMaxUs = lat;
                r->LatSumUs += lat;
                r->LatCount++;
            }
            e = TakeOutput(c, f, us);
            if (e) { r->StreamUs = (ULONG)(NowUs() - c->etbUs); return e == 1 ? 0 : e; }
        }
        for (ULONG k = 0; k < r->OpbCount && k < 32; ++k)      /* references the firmware has let go of */
            if (!c->opbHeld[k] && !c->opbFw[k] && (e = Requeue(c, k)) != 0) return e;
        while (c->nextFrame < c->ivf.frames && (!one || c->outRead >= c->nextFrame)) {
            e = SendFrame(c);
            if (e == 20) break;                                 /* all input buffers are in use */
            if (e) return e;
        }
        if (c->nextFrame == c->ivf.frames && !r->DrainSent && (!one || c->outRead >= c->nextFrame)) {
            /* V4L2_DEC_CMD_STOP (vdec.c:561-580): an empty EOS buffer right behind the last packet */
            if (!(r->Flags2 & F2_VERSION_PARSED)) r->DrainAddr = 0xdeadb000u;
            pkt_session_etb(c->tx, c->sid, HFI_BUFFERFLAG_EOS, 0, 0, 0, r->DrainAddr);
            if (Send(c, FALSE)) return 50;
            r->DrainSent++;
            r->Flags2 |= F2_DRAIN;
        }
        if (c->outRead != c->outWrite) continue;                /* Send() may have drained the queue */
        r->Flags2 &= ~F2_PROGRESS;
        ULONG p = Pump(c, 2000, 0, F2_PROGRESS);
        if (Stopped(c)) return 51;
        if (r->SeqEvents != sequence) return 53;                /* a size change in the middle: not handled yet */
        if (p != PumpDone) return 52;                           /* nothing came back for 2 s */
        if (r->BadReturns) return 54;
    }
}

/* Sequence-change reconfigure, vdec_start_capture (vdec.c:1040-1110): output_conf, set_num_bufs, intbufs_realloc
   (helpers.c:377-418: release every non-persist internal buffer with a response, then set SCRATCH/_1/_2 again),
   then (caller) SESSION_CONTINUE and the DPB/OPB FTBs. VP9 DPB count stays 11 (vdec.c:1513-1516). */
/* ---- op8venus (2026-12-16): DECODE requests --------------------------------------------------------------- */
/* Take the next request. The session deadline moves along: it bounds each request, not the life of the decoder. */
static BOOLEAN ServeWait(CTX *c)
{
    SRV_REQ *q = SrvNext(c);
    if (!q) return FALSE;
    c->req = q;
    c->reqSent = 0;
    c->reqFirst = c->nextFrame;
    c->reqOut = c->outRead;
    q->picture = q->corrupt = FALSE;
    c->deadline = NowUs() - c->t0 + 6000000;
    return TRUE;
}

/* Output buffer k -> the caller's NV12. The device is not coherent: the lines the CPU may have fetched meanwhile go first. */
static void CopyPicture(CTX *c, ULONG k, SRV_REQ *q)
{
    VD4_RESULT *r = c->r;
    ULONG stride = v6_nv12_y_stride(c->width), w = c->ivf.width, h = c->ivf.height;
    ULONG chroma = stride * v6_nv12_y_scanlines(c->height);
    volatile UCHAR *base = BufVa(c, c->opbFirst + k);
    ULONG64 t = NowUs();
    CacheSync(c, base, stride * h);
    CacheSync(c, base + chroma, stride * (h / 2));
    ULONG sync = (ULONG)(NowUs() - t);
    for (ULONG y = 0; y < h + h / 2; ++y) {
        ULONG at = y < h ? y * stride : chroma + (y - h) * stride;
        RtlCopyMemory(q->out + (SIZE_T)y * q->pitch, (const VOID *)(base + at), w);
    }
    ULONG all = (ULONG)(NowUs() - t);
    r->SyncSumUs += sync;
    if (sync > r->SyncMaxUs) r->SyncMaxUs = sync;
    r->CopySumUs += all;
    if (all > r->CopyMaxUs) r->CopyMaxUs = all;
}

/* As TakeOutput(), but the picture goes to the caller. Every packet gives exactly one output and carries its own index as the tag
   (#113: all 316 pictures); the last packet of a request is the one that shows. */
static ULONG TakeServed(CTX *c, const uint32_t *f)
{
    VD4_RESULT *r = c->r;
    SRV_REQ *q = c->req;
    ULONG k = f[FBD_OUTPUT_TAG], flags = f[FBD_FLAGS], filled = f[FBD_FILLED_LEN];
    if (k >= r->OpbCount || k >= 32 || !c->opbFw[k] || f[FBD_PACKET_BUFFER] != BufDev(c, c->opbFirst + k)) { r->BadReturns++; return 40; }
    c->opbFw[k] = FALSE;
    if (flags & HFI_BUFFERFLAG_EOS) return 55;                    /* we never send one */
    if (flags & HFI_BUFFERFLAG_DROP_FRAME) r->DroppedOutputs++;
    if (filled && !(flags & HFI_BUFFERFLAG_DROP_FRAME)) {
        if (f[FBD_FRAME_WIDTH] != c->ivf.width || f[FBD_FRAME_HEIGHT] != c->ivf.height || f[FBD_OFFSET] ||
            filled > BufSize(c, c->opbFirst + k)) return 42;
        r->Outputs++;
        if (f[FBD_INPUT_TAG] == c->reqFirst + q->packets - 1) {
            CopyPicture(c, k, q);
            q->picture = TRUE;
            if (flags & HFI_BUFFERFLAG_DATACORRUPT) { q->corrupt = TRUE; r->CorruptOutputs++; }
        }
    } else {
        r->EmptyOutputs++;
    }
    if (flags & HFI_BUFFERFLAG_READONLY) { c->opbHeld[k] = TRUE; r->HeldOutputs++; return 0; }
    return Requeue(c, k);
}

/* One request: its packets in, one output per packet back. 0 = served, else the session cannot go on (codes as StreamLoop). */
static ULONG ServeOne(CTX *c, ULONG sequence)
{
    VD4_RESULT *r = c->r;
    SRV_REQ *q = c->req;
    ULONG e;
    for (;;) {
        while (c->outRead != c->outWrite) {
            uint32_t f[FBD_WORDS];
            for (ULONG k = 0; k < FBD_WORDS; ++k) f[k] = c->out[c->outRead % OUT_MAX][k];
            ULONG lat = c->outUs[c->outRead % OUT_MAX] - c->sentUs;
            c->outRead++;
            if (c->reqSent == q->packets && c->outRead - c->reqOut == q->packets && c->reqFirst) {      /* send of the last packet -> its output */
                if (!r->LatCount || lat < r->LatMinUs) r->LatMinUs = lat;
                if (lat > r->LatMaxUs) r->LatMaxUs = lat;
                r->LatSumUs += lat;
                r->LatCount++;
            }
            e = TakeServed(c, f);
            if (e) return e;
        }
        for (ULONG k = 0; k < r->OpbCount && k < 32; ++k)
            if (!c->opbHeld[k] && !c->opbFw[k] && (e = Requeue(c, k)) != 0) return e;
        if (c->outRead - c->reqOut >= q->packets) return 0;
        while (c->reqSent < q->packets) {
            e = SendFrame(c);
            if (e == 20) break;
            if (e) return e;
        }
        if (c->outRead != c->outWrite) continue;
        r->Flags2 &= ~F2_PROGRESS;
        ULONG p = Pump(c, 2000, 0, F2_PROGRESS);
        if (Stopped(c)) return 51;
        if (r->SeqEvents != sequence) return 53;                /* another size: the caller has to open a new decoder */
        if (p != PumpDone) return 52;
        if (r->BadReturns) return 54;
    }
}

static ULONG ServiceLoop(CTX *c)
{
    VD4_RESULT *r = c->r;
    const ULONG sequence = r->SeqEvents;
    do {
        ULONG e = ServeOne(c, sequence);
        SRV_REQ *q = c->req;
        if (e) return e;                                        /* Session() answers the request */
        c->req = NULL;
        r->Served++;
        if (!q->picture) r->ServeNoPicture++;
        SrvDone(c, q, !q->picture ? STATUS_NO_DATA_DETECTED : q->corrupt ? STATUS_DATA_ERROR : STATUS_SUCCESS);
    } while (ServeWait(c));
    return 0;                                                   /* Teardown() flushes: nothing is in flight here */
}

static void Reconfigure(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG w = r->SeqWidth ? r->SeqWidth : c->ivf.width, h = r->SeqHeight ? r->SeqHeight : c->ivf.height;
    if (w < 128) w = 128;                  /* vdec_try_fmt_common clamp to the v6 VP9 minimum (hfi_platform_v6.c:90-91) */
    if (h < 128) h = 128;
    ULONG h32 = V6_ALIGN(h, 32);
    ULONG k = StepBegin(c, VD4_STEP_RECONFIG, TRUE);
    r->ReconfigCount++;
    ULONG need = v6_max(v6_nv12_bytes(w, h32), v6_nv12_bytes(w, h));
    ULONG needDpb = v6_max(v6_nv12_ubwc_bytes(w, h32), v6_nv12_ubwc_bytes(w, h));
    if (need > c->opbSize || needDpb > c->dpbSize) {   /* bigger than the keyframe we built for: report, keep going */
        StepEnd(c, k, VD4_ST_FAILED, need);
        r->Flags2 |= F2_ALLOC_FAIL;
        return;
    }
    ULONG e = OutputConf(c, w, h32);
    e |= NumBufs(c);
    StepEnd(c, k, e, (w << 16) | h32);
    if (e || Stopped(c)) return;
    r->Flags2 |= F2_RECONFIG;
    if (r->Options & OPT_NO_REALLOC) { StepSkip(c, VD4_STEP_REALLOC, OPT_NO_REALLOC); return; }
    k = StepBegin(c, VD4_STEP_REALLOC, FALSE);
    ULONG first = 0, done = 0;
    for (ULONG which = 0; which < IntCount && !Stopped(c); ++which) {
        if (IntType[which] == HFI_BUFFER_INTERNAL_PERSIST || IntType[which] == HFI_BUFFER_INTERNAL_PERSIST_1) continue;
        ULONG s = ReleaseInternal(c, which);
        if (s && !first) first = s;
    }
    for (ULONG which = IntScratch; which <= IntScratch2 && !Stopped(c); ++which) {
        ULONG size = v6_max(IntSize(c->codec, which, w, h32), FwSize(c, IntType[which]));
        if (!size) continue;
        if (c->intBuf[which] == NO_BUF || BufSize(c, c->intBuf[which]) < size) {
            c->intBuf[which] = Alloc(c, IntType[which], size, 1);
            if (c->intBuf[which] == NO_BUF) { if (!first) first = VD4_ST_FAILED; break; }
        }
        ULONG s = SetInternal(c, which);
        if (s && !first) first = s;
        ++done;
    }
    if (first) r->Flags2 |= F2_ALLOC_FAIL;
    r->ReallocCount++;
    StepEnd(c, k, Stopped(c) && !first ? VD4_ST_FATAL : first, done);
}

static void Teardown(CTX *c, BOOLEAN inited, BOOLEAN loaded, BOOLEAN started)
{
    VD4_RESULT *r = c->r;
    ULONG k, s;
    BOOLEAN abort = c->sessionError;
    c->deadline = c->service ? NowUs() - c->t0 + 12000000 : TEARDOWN_DEADLINE_US;      /* op8venus: a session may have run for hours */
    c->expired = FALSE;
    if (!inited) return;
    if (r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG)) {   /* cannot talk to the firmware: PAS shutdown next */
        StepSkip(c, VD4_STEP_SESSION_END, r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG));
        return;
    }
    if (started) {   /* vdec_stop_output / vdec_stop_capture: hfi_session_flush(HFI_FLUSH_ALL, true) */
        k = StepBegin(c, VD4_STEP_FLUSH, TRUE);
        pkt_session_flush(c->tx, c->sid, HFI_FLUSH_ALL);
        s = r->FlushError = Request(c, HFI_MSG_SESSION_FLUSH, 1000);
        StepEnd(c, k, s, r->FbdCount);
        if (!s) r->Flags2 |= F2_FLUSHED;
        Pump(c, 20, 0, 0);                  /* late buffer returns */
        k = StepBegin(c, VD4_STEP_STOP, FALSE);   /* vdec_session_release (vdec.c:1312-1342) */
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_STOP, c->sid);
        s = r->StopError = Request(c, HFI_MSG_SESSION_STOP, 1000);
        StepEnd(c, k, s, 0);
        if (!s) r->Flags2 |= F2_STOPPED; else abort = TRUE;
    }
    if (loaded) {
        k = StepBegin(c, VD4_STEP_RELEASE_RES, FALSE);
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_RELEASE_RESOURCES, c->sid);
        s = r->ReleaseResError = Request(c, HFI_MSG_SESSION_RELEASE_RESOURCES, 1000);
        StepEnd(c, k, s, 0);
        if (!s) r->Flags2 |= F2_RELEASED; else abort = TRUE;
    }
    k = StepBegin(c, VD4_STEP_RELEASE_BUFS, TRUE);   /* venus_helper_intbufs_free */
    ULONG first = 0, count = 0;
    for (ULONG which = 0; which < IntCount; ++which) {
        if (!c->intSet[which]) continue;
        s = ReleaseInternal(c, which);
        ++count;
        if (s && !first) first = s;
    }
    r->ReleaseBufError = first;
    StepEnd(c, k, first, count);
    if (!first) r->Flags2 |= F2_BUFS_RELEASED; else abort = TRUE;
    k = StepBegin(c, VD4_STEP_SESSION_END, FALSE);   /* hfi_session_deinit */
    pkt_session_cmd(c->tx, HFI_CMD_SYS_SESSION_END, c->sid);
    s = r->EndError = Request(c, HFI_MSG_SYS_SESSION_END, 1000);
    StepEnd(c, k, s, 0);
    if (!s) r->Flags2 |= F2_ENDED; else abort = TRUE;
    if (abort && !(r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG))) {   /* hfi_session_abort */
        k = StepBegin(c, VD4_STEP_ABORT, FALSE);
        pkt_session_cmd(c->tx, HFI_CMD_SYS_SESSION_ABORT, c->sid);
        s = r->AbortError = Request(c, HFI_MSG_SYS_SESSION_ABORT, 1000);
        StepEnd(c, k, s, 0);
        if (!s) r->Flags2 |= F2_ABORTED;
    }
}

/* 2026-12-16, #106: the real firmware reports fw_min_cnt 32 = BUFS_TOLD for this 176x144 stream, so comparing it with the 11
   DPBs we own stopped a healthy session. D4 (#1681) got the same event word for word and decoded bit-exact with 11; Linux also
   keeps 11 DPBs for VP9 (vdec.c:1513-1516). Refuse only a count above what we told the firmware. */
static BOOLEAN SequenceFits(CTX *c)
{
    const VD4_RESULT *r = c->r;
    return r->SeqWidth == c->ivf.width && r->SeqHeight == c->ivf.height &&
           !r->SeqBitDepth && r->SeqParseEnd < 0xffff0000u && (c->codec == HFI_VIDEO_CODEC_VP9 || r->SeqPicStruct) &&      /* PIC_STRUCT 1 = progressive only */
           r->SeqDpbFwMin <= BUFS_TOLD && r->SeqBufCountMin <= r->OpbCount;
}

static void Session(CTX *c)
{
    VD4_RESULT *r = c->r;
    BOOLEAN inited = FALSE, loaded = FALSE, started = FALSE;
    ULONG k, s, e;
    uint32_t a[4];
    c->sid = SESSION_ID;
    r->SessionId = c->sid;
    for (ULONG i = 0; i < IntCount; ++i) c->intBuf[i] = NO_BUF;

    /* hfi_session_init -> pkt_session_init (hfi_cmds.c:162-175), synchronous */
    k = StepBegin(c, VD4_STEP_SESSION_INIT, TRUE);
    pkt_session_init(c->tx, c->sid, VIDC_SESSION_TYPE_DEC, c->codec);
    s = r->SessionInitError = Request(c, HFI_MSG_SYS_SESSION_INIT, 1000);
    StepEnd(c, k, s, 0);
    if (s) goto teardown;
    inited = TRUE;
    r->Flags2 |= F2_SESSION;

    /* input side: FRAME_SIZE(INPUT) (vdec_session_init uses the 128x128 minimum, vdec.c:883-884; iris the stream
       size, iris_hfi_gen1_command.c:789-813), VIDEOCORES_USAGE core 1 (pm_helpers.c:774-832 decide_core legacy,
       iris :815-822), CONCEAL_COLOR (vdec.c:716-723, default 0x8000800010 vdec_ctrls.c:179-180 packed by
       hfi_cmds.c:1242-1251), WORK_ROUTE = num_vpp_pipes 4 (vdec.c:730-743, core.c:1047, hfi_cmds.c 6xx packer) */
    k = StepBegin(c, VD4_STEP_CONFIG_INPUT, FALSE);
    e = 0;
    a[0] = HFI_BUFFER_INPUT;
    a[1] = (r->Options & OPT_MIN_INPUT) ? 128 : c->ivf.width;
    a[2] = (r->Options & OPT_MIN_INPUT) ? 128 : c->ivf.height;
    e |= Prop(c, HFI_PROPERTY_PARAM_FRAME_SIZE, a, 3);
    a[0] = VIDC_CORE_ID_1;
    e |= Prop(c, HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE, a, 1);
    if (!(r->Options & OPT_NO_CONCEAL)) {
        a[0] = 0x808010u;                   /* 8-bit: Y 0x10, Cb 0x80, Cr 0x80 */
        a[1] = 0x08020010u;                 /* 10-bit packed as by vdec_set_properties */
        e |= Prop(c, HFI_PROPERTY_PARAM_VDEC_CONCEAL_COLOR, a, 2);
    }
    /* v3: DXVA hands over pictures in decode order and shows them itself, so the firmware must not reorder (vdec_set_properties, vdec.c:701-708) */
    if (c->codec == HFI_VIDEO_CODEC_H264) {
        a[0] = HFI_OUTPUT_ORDER_DECODE;
        e |= Prop(c, HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER, a, 1);
    }
    a[0] = 4;
    e |= Prop(c, HFI_PROPERTY_PARAM_WORK_ROUTE, a, 1);
    StepEnd(c, k, e, 0);
    if (e) goto teardown;

    /* sizes at the capture size Linux would use: 176 x ALIGN(144, 32) */
    c->dpbSize = v6_nv12_ubwc_bytes(c->ivf.width, V6_ALIGN(c->ivf.height, 32));
    c->opbSize = v6_nv12_bytes(c->ivf.width, V6_ALIGN(c->ivf.height, 32));
    k = StepBegin(c, VD4_STEP_CONFIG_OUTPUT, FALSE);
    e = OutputConf(c, c->ivf.width, V6_ALIGN(c->ivf.height, 32));
    StepEnd(c, k, e, (c->width << 16) | c->height);
    if (e) goto teardown;
    k = StepBegin(c, VD4_STEP_NUM_BUFS, FALSE);
    e = NumBufs(c);
    Pump(c, 30, 0, 0);                      /* let any session-error event for the properties arrive */
    StepEnd(c, k, e ? e : Stopped(c) ? VD4_ST_FATAL : 0, r->SessionErrorCount);
    r->Flags2 |= F2_CONFIGURED;
    if (e || Stopped(c)) goto teardown;

    if (r->Options & OPT_FW_BUFREQ) {       /* Linux v6 computes on the host; this asks the firmware too */
        k = StepBegin(c, VD4_STEP_FW_BUFREQ, FALSE);
        pkt_session_get_property(c->tx, c->sid, HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS);
        s = Request(c, HFI_MSG_SESSION_PROPERTY_INFO, 300);
        StepEnd(c, k, s, r->FwReqCount);
        if (c->fatal || c->expired) goto teardown;
        c->sessionError = FALSE;            /* a refusal of this optional query must not stop the decode */
        r->Flags2 &= ~F2_SESSION_ERROR;
    }

    k = StepBegin(c, VD4_STEP_ALLOC, FALSE);
    s = AllocAll(c);
    StepEnd(c, k, s ? VD4_ST_FAILED : 0, s ? s : r->BufUsed);
    if (s) goto teardown;

    k = StepBegin(c, VD4_STEP_SET_BUFFERS, FALSE);   /* venus_helper_intbufs_alloc order, helpers.c:340-369 */
    e = 0;
    for (ULONG which = 0; which < IntCount; ++which) e |= SetInternal(c, which);
    StepEnd(c, k, e, r->BufCount);
    if (e) goto teardown;
    r->Flags2 |= F2_BUFS_SET;

    k = StepBegin(c, VD4_STEP_LOAD_RES, TRUE);
    pkt_session_cmd(c->tx, HFI_CMD_SESSION_LOAD_RESOURCES, c->sid);
    s = r->LoadResError = Request(c, HFI_MSG_SESSION_LOAD_RESOURCES, 1000);
    StepEnd(c, k, s, r->SessionErrorCount);
    if (s != VD4_ST_SEND && s != VD4_ST_FATAL) loaded = TRUE;   /* also on timeout: release it in the teardown */
    if (s || Stopped(c)) goto teardown;
    r->Flags2 |= F2_LOADED;

    k = StepBegin(c, VD4_STEP_START, TRUE);
    pkt_session_cmd(c->tx, HFI_CMD_SESSION_START, c->sid);
    s = r->StartError = Request(c, HFI_MSG_SESSION_START, 1000);
    StepEnd(c, k, s, r->SessionErrorCount);
    if (s != VD4_ST_SEND && s != VD4_ST_FATAL) started = TRUE;
    if (s || Stopped(c)) goto teardown;
    r->Flags2 |= F2_STARTED;

    if (c->service && !ServeWait(c)) goto teardown;             /* closed before the first frame */
    /* venus_helper_process_initial_out_bufs -> pkt_session_etb_decoder (hfi_cmds.c:264-285) */
    k = StepBegin(c, VD4_STEP_ETB, TRUE);
    c->ivfPos = 32;
    c->etbUs = NowUs();
    s = SendFrame(c);                       /* only the first packet: the rest follow once the outputs are queued */
    StepEnd(c, k, s, r->InputBytes);
    if (s) goto teardown;
    r->Flags2 |= F2_ETB;

    k = StepBegin(c, VD4_STEP_WAIT_EVENT, FALSE);
    s = Pump(c, 1500, 0, F2_SEQ_EVENT | F2_FBD_OPB);
    StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL,
            (r->Flags2 & F2_SEQ_EVENT) ? r->SeqData1 : r->EbdCount);
    if (Stopped(c)) goto teardown;
    Mark(c, VD4_STEP_WAIT_EVENT, TRUE);

    if (r->Flags2 & F2_SEQ_EVENT) {
        if (!SequenceFits(c)) {
            r->Flags2 |= F2_ALLOC_FAIL;
            goto teardown;
        }
        Reconfigure(c);
        if (Stopped(c) || !(r->Flags2 & F2_RECONFIG) || (r->Flags2 & F2_ALLOC_FAIL)) goto teardown;
        k = StepBegin(c, VD4_STEP_CONTINUE, FALSE);   /* hfi_session_continue: venus_session_cmd(.., false) */
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_CONTINUE, c->sid);
        s = Send(c, FALSE);
        StepEnd(c, k, s, 0);
        if (s) goto teardown;
        r->ContinueSent++;
    }
    k = StepBegin(c, VD4_STEP_FTB, TRUE);
    s = QueueOutputs(c);
    StepEnd(c, k, s, (r->DpbQueued << 16) | r->OpbQueued);
    if (s) goto teardown;
    if (c->service && c->req->packets > 1 && SendFrame(c)) goto teardown;      /* a hidden first frame: ask for its picture too */

    {
        BOOLEAN hadEvent = (r->Flags2 & F2_SEQ_EVENT) != 0;
        k = StepBegin(c, VD4_STEP_WAIT_PICTURE, FALSE);
        s = Pump(c, 2000, 0, F2_FBD_OPB | (hadEvent ? 0 : F2_SEQ_EVENT));
        StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL, r->FbdCount);
        if (!hadEvent && (r->Flags2 & F2_SEQ_EVENT) && !(r->Flags2 & F2_FBD_OPB) && !Stopped(c)) {
            /* the event came only after the outputs were queued: they already have the sizes it asks for, so
               only resume (hfi_session_continue) and keep waiting */
            if (!SequenceFits(c)) {
                r->Flags2 |= F2_ALLOC_FAIL;
                goto teardown;
            }
            k = StepBegin(c, VD4_STEP_CONTINUE, TRUE);
            pkt_session_cmd(c->tx, HFI_CMD_SESSION_CONTINUE, c->sid);
            s = Send(c, FALSE);
            StepEnd(c, k, s, 2);
            if (!s) r->ContinueSent++;
            k = StepBegin(c, VD4_STEP_WAIT_PICTURE, FALSE);
            s = Pump(c, 2000, 0, F2_FBD_OPB);
            StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL, r->FbdCount);
        }
    }
    if (!c->service && !(r->Flags2 & F2_FBD_OPB) && !c->fatal && !c->expired) {
        /* V4L2_DEC_CMD_STOP: empty EOS buffer (vdec.c:561-580; iris_hfi_gen1_session_drain :453-465) */
        k = StepBegin(c, VD4_STEP_DRAIN, TRUE);
        if (!(r->Flags2 & F2_VERSION_PARSED)) r->DrainAddr = 0xdeadb000u;
        pkt_session_etb(c->tx, c->sid, HFI_BUFFERFLAG_EOS, 0, 0, 0, r->DrainAddr);
        s = Send(c, FALSE);
        StepEnd(c, k, s, r->DrainAddr);
        if (!s) {
            r->DrainSent++;
            r->Flags2 |= F2_DRAIN;
            k = StepBegin(c, VD4_STEP_WAIT_DRAIN, FALSE);
            s = Pump(c, 1500, 0, F2_FBD_OPB);
            StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL, r->FbdCount);
        }
    }
    if ((r->Flags2 & F2_FBD_OPB) && !r->DrainSent) {
        k = StepBegin(c, VD4_STEP_STREAM, TRUE);
        s = c->service ? ServiceLoop(c) : StreamLoop(c);
        r->StreamExit = s;
        StepEnd(c, k, s ? VD4_ST_FAILED : 0, s ? s : r->Outputs);
        Mark(c, VD4_STEP_STREAM, TRUE);
    }
teardown:
    if (c->service && c->req) {                                 /* the caller must not wait for the teardown */
        r->ServeFail++;
        SrvDone(c, c->req, STATUS_UNSUCCESSFUL);
        c->req = NULL;
    }
    Teardown(c, inited, loaded, started);
}

/* ---- steps 3-7 ------------------------------------------------------------------------------------------------- */
static void SysInit(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG k = StepBegin(c, VD4_STEP_SYS_INIT, TRUE);
    int notify = 0;
    pkt_sys_init(c->tx);                     /* venus_core_init (hfi_venus.c:1170-1197) */
    r->SysInitQueue = venus_queue_send(c->q, c->tx, c->tx[0], 0, &notify);
    r->SysInitNotify = (ULONG)notify;
    LogPkt(c, 1, 0, c->tx, c->tx[0]);
    if (r->SysInitQueue != VenusQueueOk) { StepEnd(c, k, VD4_ST_SEND, r->SysInitQueue); return; }
    r->Flags |= F_SYS_INIT_SENT;
    if (r->SysInitNotify) SoftInt(c);
    ULONG64 start = NowUs();
    ULONG p = Pump(c, 2000, F_INIT_DONE, 0);
    r->MsgElapsedUs = (ULONG)(NowUs() - start);
    StepEnd(c, k, (r->Flags & F_INIT_DONE) ? r->InitDoneError : p == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL,
            r->InitDoneUs);
    if (!(r->Flags & F_INIT_DONE)) return;
    Mark(c, VD4_STEP_SYS_INIT, TRUE);

    /* pkt_sys_image_version (hfi_cmds.c:154-160); the D3 QUEUE_BAD point */
    k = StepBegin(c, VD4_STEP_IMAGE_VERSION, FALSE);
    pkt_sys_get_property(c->tx, HFI_PROPERTY_SYS_IMAGE_VERSION);
    r->VersionQueue = Send(c, FALSE);
    if (!r->VersionQueue) Pump(c, 500, F_VERSION, 0);
    Pump(c, 20, 0, 0);                       /* anything published right behind it */
    StepEnd(c, k, r->VersionQueue ? VD4_ST_SEND : (r->Flags & F_QUEUE_BAD) ? VD4_ST_FATAL :
                  (r->Flags & F_VERSION) ? 0 : VD4_ST_TIMEOUT, r->FwRev);
}

static void SysProps(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG k = StepBegin(c, VD4_STEP_SYS_PROPS, TRUE), e = 0;
    pkt_sys_debug_config(c->tx, HFI_DEBUG_MODE_QUEUE, r->FwDebugMask);   /* venus_sys_set_debug :859-869 */
    e |= Send(c, FALSE);
    pkt_sys_power_control(c->tx, 0);                                   /* venus_sys_set_power_control :899-910 */
    e |= Send(c, FALSE);
    /* sm8250 has no ubwc_conf (core.c), so no UBWC_CONFIG (hfi_venus.c:967-972) */
    Pump(c, 20, 0, 0);
    StepEnd(c, k, e ? e : c->fatal ? VD4_ST_FATAL : 0, r->DbgCount);
    if (!e) r->Flags2 |= F2_SYS_PROPS;
}

#ifndef VD4_HOST
/* i1 (2026-12-16, #97): one CTRL_INIT poll's fault check. FSR bits 10:9 are FORMAT only (0x400 = idle). The first fault
   on CB10 (qcsmmu's bank: CFIE on, so its ISR may clear it first), bank 60 (no CFIE: latched) or GFSR is recorded and the
   Partial is flushed at once (#75: a Venus fault hung the whole system 5-10 s later). Every 100 ms the Partial is flushed
   anyway, so a hang shows how far the poll got. */
static void Watch(CTX *c, ULONG64 start, ULONG status)
{
    VD4_RESULT *r = c->r;
    VCM_STATE *v = c->v;
    ULONG fsr10 = v->Cb ? RegRead(v->Cb, 0x58) : 0, fsr60 = v->B60 ? RegRead(v->B60, 0x58) : 0;
    ULONG gfsr = v->G0 ? RegRead(v->G0, 0x48) : 0;
    ULONG64 now = NowUs();
    r->WatchPolls++;
    r->WatchLastCtrl = status;
    if (!(r->Flags2 & F2_WATCH_HIT) && ((fsr10 & ~0x600u) || (fsr60 & ~0x600u) || gfsr)) {
        PUCHAR b = (fsr10 & ~0x600u) ? v->Cb : (fsr60 & ~0x600u) ? v->B60 : NULL;
        r->WatchHitUs = (ULONG)(now - start);
        r->WatchHitBank = b == v->Cb ? VIDEO_CB : b ? FW_BANK : 0xff;
        if (b) {
            r->WatchHitFsr = RegRead(b, 0x58);
            r->WatchHitFar = (ULONG64)RegRead(b, 0x64) << 32 | RegRead(b, 0x60);
            r->WatchHitFsynr0 = RegRead(b, 0x68);
        }
        r->WatchGfsr = gfsr;
        if (v->G0) {
            r->WatchGfar = (ULONG64)RegRead(v->G0, 0x44) << 32 | RegRead(v->G0, 0x40);
            r->WatchGfsynr0 = RegRead(v->G0, 0x50);
            r->WatchGfsynr1 = RegRead(v->G0, 0x54);
        }
        r->Flags2 |= F2_WATCH_HIT;
    } else if (now - c->watchFlushUs < 100000) {
        return;
    }
    c->watchFlushUs = now;
    r->WatchFlushes++;
    MarkR(r, r->Stage, TRUE);
}

/* i3 (2026-12-16, #107): the second run of a boot failed because CTRL_INIT still read 1 from the first.  The firmware looks
   at it as soon as it leaves reset, found the queue table address 0 and set CTRL_STATUS error 2 before this driver had written
   anything.  Linux never sees this: it resets the core on every power-on (core_resets_reset), and here the Venus power stays on
   between runs.  Only while the core is held in reset (before AUTH, after UNLOAD); no write when both already read 0, so the first
   run of a boot is the same as before. */
static VOID ClearCtrl(VENUS_IO *io)
{
    if (!VR(io, CTRL_INIT) && !VR(io, CTRL_STATUS)) return;
    VW(io, CTRL_INIT, 0);
    VW(io, CTRL_STATUS, 0);
    DSB();
}

/* Returns TRUE when the firmware may still be running (PAS shutdown failed): the caller leaks the VCM state. */
static BOOLEAN BootVenus(CTX *c)
{
    VD4_RESULT *r = c->r;
    VCM_STATE *v = c->v;
    VENUS_IO *io = &c->io;
    HANDLE pil = NULL;
    BOOLEAN running = FALSE, leak = FALSE;
    ULONG k;

    if (!VenusMap(io)) { r->FailStep = 40; VenusUnmap(io); return FALSE; }
    r->Flags |= F_MMIO_MAPPED;
    Snap(io, r, 0);
    if (REG(r, 0, R_CTRL_STATUS)) r->Flags |= F_STALE_CTRL;
    if (r->Options & OPT_GATE_ONLY) { r->FailStep = 41; goto unmap; }
    c->rx = ExAllocatePool2(POOL_FLAG_NON_PAGED, VenusPacketMax, 'xdV8');
    c->tx = ExAllocatePool2(POOL_FLAG_NON_PAGED, 4096, 'tdV8');
    if (!c->rx || !c->tx) { r->FailStep = 42; goto unmap; }

    k = StepBegin(c, VD4_STEP_PIL_OPEN, TRUE);
    StepEnd(c, k, (ULONG)PilOpen(&pil, r), 0);
    if (!NT_SUCCESS(r->PilOpen)) { r->FailStep = 50; goto unmap; }
    r->Flags |= F_PIL_OPEN;
    if (!GateRecheck(r, 0)) { r->FailStep = 49; goto close; }

    {   /* LOAD: GUID | PAS id | WCHAR path[260]; op8pil maps the leaf qcvss8280.mbn to op8venus\venus-in2010.mbn.
           2026-12-16: at EL2 op8pil t7 with Parameters\VenusNative = 1 refuses
           qcdx's qcvss8280.mbn and maps only op8vd-venus.mbn (same board firmware file), so this driver is the one owner. */
        UCHAR in[PIL_LOAD_IN_BYTES];
        ULONG out[2] = {0, 0};
        static const WCHAR path[] = L"\\SystemRoot\\System32\\drivers\\op8vd-venus.mbn";
        RtlZeroMemory(in, sizeof(in));
        RtlCopyMemory(in, &VenusSubsystem, sizeof(GUID));
        *(ULONG *)(in + 16) = PAS_VENUS;
        RtlCopyMemory(in + 20, path, sizeof(path));
        k = StepBegin(c, VD4_STEP_PIL_LOAD, TRUE);
        r->PilLoad = PilIoctl(pil, IOCTL_PIL_LOAD, in, sizeof(in), out, sizeof(out), &r->PilLoadInfo);
        r->PilLoadOut = out[0];
        StepEnd(c, k, (ULONG)r->PilLoad, out[0]);
        if (!NT_SUCCESS(r->PilLoad)) { r->FailStep = 51; goto close; }
        r->Flags |= F_LOADED;
    }
    {   /* AUTH always follows a successful LOAD (op8pil cannot unload a loaded-but-unauthenticated Venus) */
        ULONG scratch = 0, out = 0;
        k = StepBegin(c, VD4_STEP_PIL_AUTH, TRUE);
        if (!GateRecheck(r, 8)) { StepEnd(c, k, VD4_ST_SKIPPED, r->RecheckMask); r->FailStep = 48; goto close; }
        ClearCtrl(io);
        r->PilAuth = PilIoctl(pil, IOCTL_PIL_AUTH, &scratch, sizeof(scratch), &out, sizeof(out), &r->PilAuthInfo);
        r->PilAuthOut = out;
        StepEnd(c, k, (ULONG)r->PilAuth, out);
        if (!NT_SUCCESS(r->PilAuth)) { r->FailStep = 52; goto close; }
        r->Flags |= F_AUTHED;
        running = TRUE;
    }
    if (r->Options & OPT_VIDEO_VAR) {
        k = StepBegin(c, VD4_STEP_VIDEO_VAR, TRUE);
        SCM_RES s = ScmCall4(0x42000C08ULL, 0, 0x25800000ULL, 0x01000000ULL, 0x24800000ULL);
        r->VideoVarX0 = s.a0;
        r->VideoVarX1 = s.a1;
        r->Flags |= F_VIDEO_VAR;
        StepEnd(c, k, (ULONG)s.a0, (ULONG)s.a1);
    }
    Snap(io, r, 1);
    if (REG(r, 1, R_CTRL_STATUS)) r->Flags |= F_STALE_CTRL;

    /* venus_run (hfi_venus.c:533-561) + venus_boot_core (:466-512), IRIS2 branch: the op8vd3 sequence */
    k = StepBegin(c, VD4_STEP_CTRL_INIT, TRUE);
    {
        ULONG dev = (ULONG)v->Q.Dev;
        VW(io, WRAPPER_CORE_CLOCK_CONFIG, 0);
        VW(io, UC_REGION_ADDR, dev);
        VW(io, UC_REGION_SIZE, (ULONG)QUEUE_BYTES);
        VW(io, QTBL_ADDR, dev);
        VW(io, QTBL_INFO, 1);
        VW(io, SFR_ADDR, dev + VenusSfrOffset);
        VW(io, WRAPPER_INTR_MASK, REG(r, 1, R_INTR_MASK) & ~(INTR_A2HWD | INTR_A2HCPU));
        DSB();
        VW(io, CTRL_INIT, 1);
        if (r->Options & OPT_ARG3) { VW(io, CPU_CS_SCIACMDARG3, 1); r->Flags |= F_ARG3; }
        ULONG64 start = NowUs();
        ULONG status = 0;
        c->watchFlushUs = start;            /* i1: StepBegin just flushed */
        for (;;) {
            status = VR(io, CTRL_STATUS);
            r->CtrlPolls++;
            Watch(c, start, status);        /* i1 */
            if (status) break;
            if (NowUs() - start > 1000000) break;
            SleepMs(1);
        }
        r->CtrlElapsedUs = (ULONG)(NowUs() - start);
        r->CtrlStatus = status;
        r->WatchFlushes++;
        MarkR(r, r->Stage, TRUE);           /* i1: the poll ended (status or 1 s timeout) */
        if (!status) r->Flags |= F_CTRL_TIMEOUT;
        else if ((status & CTRL_ERROR_MASK) == 4) r->Flags |= F_CTRL_ERR4;
        else r->Flags |= F_CTRL_OK;
        VW(io, CPU_CS_H2XSOFTINTEN, 1);
        VW(io, CPU_CS_X2RPMH, 0);
        r->HwVersion = VR(io, WRAPPER_HW_VERSION);
        Snap(io, r, 2);
        StepEnd(c, k, (r->Flags & F_CTRL_OK) ? 0 : VD4_ST_FAILED, status);
    }

    if (r->Flags & F_CTRL_OK) {
        SysInit(c);
        if ((r->Flags & F_INIT_DONE_OK) && !c->fatal && !(r->Options & OPT_DRY_RUN)) {
            SysProps(c);
            if (!c->fatal && (r->Flags2 & F2_BUF_ARENA)) Session(c);
            else if (!c->fatal) StepSkip(c, VD4_STEP_SESSION_INIT, F2_BUF_ARENA);
        }
    }

    k = StepBegin(c, VD4_STEP_SNAPSHOT, FALSE);
    Snap(io, r, 3);
    if (v->Cb) {
        r->Cb10FsrAfter = RegRead(v->Cb, 0x58);             /* arm-smmu.h:200 FSR, :226 FAR, :228 FSYNR0 */
        r->Cb10FarAfter = READ_REGISTER_ULONG64((volatile ULONG64 *)(v->Cb + 0x60));
        r->Cb10Fsynr0After = RegRead(v->Cb, 0x68);
    }
    for (ULONG i = 0; i < 3; ++i) {
        volatile VENUS_QUEUE_HEADER *h = &c->q->Table->Header[i];
        r->QueueRead[i] = h->Read;
        r->QueueWrite[i] = h->Write;
        r->QueueRxReq[i] = h->RxRequested;
        r->QueueTxReq[i] = h->TxRequested;
        volatile uint32_t *w = (volatile uint32_t *)h;
        for (ULONG j = 0; j < VenusHeaderWords; ++j) r->QueueHeaderEnd[i * VenusHeaderWords + j] = w[j];
    }
    {   /* hfi_sfr {u32 buf_size; u8 data[]} (hfi_cmds.h:243-246, sfr_print hfi_venus.c:1049-1075) */
        volatile UCHAR *sfr = v->Q.Va + VenusSfrOffset;
        r->SfrBufSize = *(volatile ULONG *)sfr;
        for (ULONG i = 0; i < sizeof(r->SfrText); ++i) r->SfrText[i] = sfr[4 + i];
    }
    StepEnd(c, k, r->Cb10FsrAfter, r->SfrBufSize);

    /* PAS shutdown while the handle that owns it is still open (venus_shutdown, firmware.c:273-283) */
    k = StepBegin(c, VD4_STEP_PIL_UNLOAD, TRUE);
    {
        UCHAR in[sizeof(GUID)];
        ULONG out = 0;
        RtlCopyMemory(in, &VenusSubsystem, sizeof(GUID));
        r->PilUnload = PilIoctl(pil, IOCTL_PIL_UNLOAD, in, sizeof(in), &out, sizeof(out), &r->PilUnloadInfo);
        if (NT_SUCCESS(r->PilUnload)) { running = FALSE; r->Flags |= F_UNLOADED; }
        StepEnd(c, k, (ULONG)r->PilUnload, out);
    }
    if (!running) {
        k = StepBegin(c, VD4_STEP_RESTORE, FALSE);
        VW(io, CPU_CS_A2HSOFTINTCLR, 1);
        VW(io, CPU_CS_X2RPMH, REG(r, 1, R_X2RPMH));
        VW(io, CPU_CS_H2XSOFTINTEN, REG(r, 1, R_H2X));
        VW(io, WRAPPER_INTR_MASK, REG(r, 1, R_INTR_MASK));
        VW(io, SFR_ADDR, REG(r, 1, R_SFR));
        VW(io, QTBL_INFO, REG(r, 1, R_QTBL_INFO));
        VW(io, QTBL_ADDR, REG(r, 1, R_QTBL_ADDR));
        VW(io, UC_REGION_SIZE, REG(r, 1, R_UC_SIZE));
        VW(io, UC_REGION_ADDR, REG(r, 1, R_UC_ADDR));
        VW(io, WRAPPER_CORE_CLOCK_CONFIG, REG(r, 1, R_CLOCK_CONFIG));
        DSB();
        ClearCtrl(io);
        r->Flags |= F_REGS_RESTORED;
        Snap(io, r, 4);
        StepEnd(c, k, 0, REG(r, 4, R_CTRL_STATUS));
    } else {
        leak = TRUE;   /* the firmware may still DMA into both arenas: keep memory, mappings and VCM state */
    }
close:
    r->PilClose = ZwClose(pil);
unmap:
    VenusUnmap(io);
    if (c->rx) ExFreePool(c->rx);
    if (c->tx) ExFreePool(c->tx);
    c->rx = c->tx = NULL;
    return leak;
}

static BOOLEAN Run(VIDEO_INTERFACE_V0 *reply, CTX *c)
{
    VD4_RESULT *r = c->r;
    VCM_STATE v;
    VENUS_HFI_QUEUES q;
    BOOLEAN leak = FALSE;
    ULONG k;
    RtlZeroMemory(&v, sizeof(v));
    RtlZeroMemory(&q, sizeof(q));
    v.If = reply;
    v.Ctx = reply->Header.Context;
    c->v = &v;
    c->q = &q;
    k = StepBegin(c, VD4_STEP_VCM_QUEUE, TRUE);
    if (VcmUp(&v, r)) {
        r->Flags |= F_VCM_OK;
        if (venus_queue_initialize(&q, v.Q.Va, QUEUE_BYTES) && venus_queue_stage_rings(&q, v.Q.Dev))
            r->Flags |= F_QUEUE_STAGED;
    }
    StepEnd(c, k, (r->Flags & F_QUEUE_STAGED) ? 0 : VD4_ST_FAILED, (ULONG)v.Q.Dev);
    if ((r->Flags & F_QUEUE_STAGED) && !(r->Options & OPT_GATE_ONLY)) {
        k = StepBegin(c, VD4_STEP_VCM_BUFFERS, TRUE);
        if (BufferArenaUp(&v, r, c->arenaBytes)) r->Flags2 |= F2_BUF_ARENA;
        if (c->service && (r->Flags2 & F2_BUF_ARENA) && !PictureArenaUp(&v, r, PlanPictures(c->codec, c->ivf.width, c->ivf.height)))
            r->Flags2 &= ~F2_BUF_ARENA;                     /* no session without it */
        StepEnd(c, k, (r->Flags2 & F2_BUF_ARENA) ? 0 : VD4_ST_FAILED, (ULONG)v.B.Dev);
    }
    if (r->GateOk && (r->Flags & F_QUEUE_STAGED)) {
        leak = BootVenus(c);
    } else if (r->GateOk) {
        VENUS_IO io = {0};
        if (VenusMap(&io)) { r->Flags |= F_MMIO_MAPPED; Snap(&io, r, 0); }
        VenusUnmap(&io);
        r->FailStep = r->FailStep ? r->FailStep : 30;
    } else {
        r->FailStep = r->FailStep ? r->FailStep : 1;
    }
    if (leak) {
        r->Leaked = 1;
        r->Flags |= F_LEAKED;
        if (v.Gr1) MmUnmapIoSpace(v.Gr1, PAGE_SIZE);
        if (v.Cb) MmUnmapIoSpace(v.Cb, PAGE_SIZE);
    } else {
        k = StepBegin(c, VD4_STEP_VCM_DOWN, FALSE);
        VcmDown(&v, r);
        StepEnd(c, k, 0, r->VcmTeardown);
    }
    c->v = NULL;
    c->q = NULL;
    return leak;
}

/* ---- qcsmmu interface plumbing (op8vcm.c / op8vd3.c) ------------------------------------------------------ */
static void CloseFile(TARGET_LIFETIME *life)
{
    PVOID file = InterlockedExchangePointer(&life->File, NULL);
    if (file) ObDereferenceObject(file);
}

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE TargetChange;
static NTSTATUS TargetChange(PVOID notification, PVOID context)
{
    PPLUGPLAY_NOTIFICATION_HEADER header = notification;
    TARGET_LIFETIME *life = context;
    if (IsEqualGUID(&header->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE)) {
        InterlockedExchange(&life->RemovalSeen, 1);
        if (InterlockedCompareExchange(&life->Gate, TargetRemoving, TargetIdle) == TargetQueryInFlight)
            return STATUS_UNSUCCESSFUL;
        CloseFile(life);
    } else if (IsEqualGUID(&header->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE)) {
        InterlockedExchange(&life->Gate, TargetRemoving);
        InterlockedExchange(&life->RemovalSeen, 1);
        CloseFile(life);
    }
    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE QueryComplete;
static NTSTATUS QueryComplete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static BOOLEAN InProvider(PDEVICE_OBJECT top, ULONG_PTR routine)
{
    ULONG_PTR base = (ULONG_PTR)top->DriverObject->DriverStart;
    return base && routine >= base && routine - base < top->DriverObject->DriverSize;
}

static BOOLEAN Query(PDEVICE_OBJECT top, CTX *c)
{
    VD4_RESULT *r = c->r;
    BOOLEAN leak = FALSE;
    KEVENT completed;
    KeInitializeEvent(&completed, NotificationEvent, FALSE);
    VIDEO_INTERFACE_V0 *reply = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*reply), 'fdV8');
    if (!reply) { r->QueryStatus = STATUS_INSUFFICIENT_RESOURCES; return FALSE; }
    PIRP irp = IoAllocateIrp(top->StackSize, FALSE);
    if (!irp) { ExFreePool(reply); r->QueryStatus = STATUS_INSUFFICIENT_RESOURCES; return FALSE; }
    irp->RequestorMode = KernelMode;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    PIO_STACK_LOCATION next = IoGetNextIrpStackLocation(irp);
    next->MajorFunction = IRP_MJ_PNP;
    next->MinorFunction = IRP_MN_QUERY_INTERFACE;
    next->Parameters.QueryInterface.InterfaceType = &VideoV0;
    next->Parameters.QueryInterface.Size = sizeof(*reply);
    next->Parameters.QueryInterface.Version = 0;
    next->Parameters.QueryInterface.Interface = &reply->Header;
    next->Parameters.QueryInterface.InterfaceSpecificData = NULL;
    IoSetCompletionRoutine(irp, QueryComplete, &completed, TRUE, TRUE, TRUE);
    (void)IoCallDriver(top, irp);
    KeWaitForSingleObject(&completed, Executive, KernelMode, FALSE, NULL);
    r->QueryStatus = irp->IoStatus.Status;
    IoFreeIrp(irp);
    if (NT_SUCCESS(r->QueryStatus)) {
        PINTERFACE header = &reply->Header;
        r->ReturnedSize = header->Size;
        static const USHORT used[] = {0x28,0x30,0x50,0x58,0x68,0x78,0x90,0x98,0xA0,0xA8,0xB0,0xB8,0xC0};
        for (ULONG i = 0; i < RTL_NUMBER_OF(used); ++i)
            if (header->Size == sizeof(*reply) && InProvider(top, SLOT(reply, used[i]))) r->SlotMask |= 1u << i;
        UNICODE_STRING expected;
        RtlInitUnicodeString(&expected, L"\\Driver\\qcsmmu");
        if (header->Size == sizeof(*reply) && header->Version == 0 && header->Context &&
            *(ULONG *)&reply->Slots[4] == 0x49554d4d && r->SlotMask == (1u << RTL_NUMBER_OF(used)) - 1 &&
            RtlEqualUnicodeString(&top->DriverObject->DriverName, &expected, TRUE))
            leak = Run(reply, c);
        else
            r->QueryStatus = STATUS_REVISION_MISMATCH;
        if (!leak && header->InterfaceDereference) header->InterfaceDereference(header->Context);
    }
    if (!leak) ExFreePool(reply);
    return leak;
}

static NTSTATUS CheckInstance(PDEVICE_OBJECT top)
{
    WCHAR id[256];
    ULONG bytes = 0;
    DEVPROPTYPE type = 0;
    PDEVICE_OBJECT pdo = IoGetDeviceAttachmentBaseRef(top);
    NTSTATUS status = IoGetDevicePropertyData(pdo, &DEVPKEY_Device_InstanceId,
        LOCALE_NEUTRAL, 0, sizeof(id), id, &bytes, &type);
    ObDereferenceObject(pdo);
    if (!NT_SUCCESS(status)) return status;
    if (type != DEVPROP_TYPE_STRING || bytes != InstanceId.Length + sizeof(WCHAR) ||
        id[InstanceId.Length / sizeof(WCHAR)] != L'\0') return STATUS_NO_SUCH_DEVICE;
    UNICODE_STRING actual = {InstanceId.Length, (USHORT)bytes, id};
    return RtlEqualUnicodeString(&actual, &InstanceId, TRUE) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static NTSTATUS Probe(PDRIVER_OBJECT driver, CTX *c)
{
    VD4_RESULT *r = c->r;
    PWSTR interfaces = NULL;
    PFILE_OBJECT file = NULL;
    PDEVICE_OBJECT top = NULL;
    PVOID registration = NULL;
    TARGET_LIFETIME life = {0};
    UNICODE_STRING link;
    BOOLEAN leak = FALSE;
    ULONG k = StepBegin(c, VD4_STEP_QUERY, FALSE);
    NTSTATUS status = IoGetDeviceInterfaces(&AppsSmmu, NULL, 0, &interfaces);
    if (!NT_SUCCESS(status)) { StepEnd(c, k, (ULONG)status, 1); return status; }
    if (!interfaces[0]) { ExFreePool(interfaces); StepEnd(c, k, VD4_ST_FAILED, 2); return STATUS_NO_SUCH_DEVICE; }
    RtlInitUnicodeString(&link, interfaces);
    if (interfaces[link.Length / sizeof(WCHAR) + 1] != 0) {
        ExFreePool(interfaces);
        StepEnd(c, k, VD4_ST_FAILED, 3);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    status = IoGetDeviceObjectPointer(&link, FILE_READ_ATTRIBUTES, &file, &top);
    ExFreePool(interfaces);
    if (!NT_SUCCESS(status)) { StepEnd(c, k, (ULONG)status, 4); return status; }
    ObReferenceObject(top);
    ObReferenceObject(file);
    life.File = file;
    status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange, 0,
        file, driver, TargetChange, &life, &registration);
    ObDereferenceObject(file);
    if (NT_SUCCESS(status)) {
        status = CheckInstance(top);
        if (NT_SUCCESS(status) &&
            InterlockedCompareExchange(&life.Gate, TargetQueryInFlight, TargetIdle) == TargetIdle) {
            StepEnd(c, k, 0, 0);
            k = NO_BUF;
            leak = Query(top, c);
            status = r->QueryStatus;
            InterlockedCompareExchange(&life.Gate, TargetIdle, TargetQueryInFlight);
        }
        IoUnregisterPlugPlayNotificationEx(registration);   /* `life` is on this stack: always unregister */
    }
    if (k != NO_BUF) StepEnd(c, k, (ULONG)status, 5);
    if (!leak) {
        CloseFile(&life);
        ObDereferenceObject(top);
    }
    return status;
}

/* ---- op8venus: device, decoder thread ----------------------------------------------------------------------------
   One decoder at a time, owned by a file object. OPEN starts a thread that boots Venus, opens the session and then waits in SrvNext();
   every DECODE hands it one request and waits; CLOSE (or the last handle going away) lets it tear down. All entry points run under
   S.Lock, so there is never more than one request. */
static struct {
    PDRIVER_OBJECT Driver;
    PDEVICE_OBJECT Device;
    KEVENT Lock;                    /* synchronization event used as a lock */
    KEVENT Ready, Work, Done;
    PFILE_OBJECT Owner;
    PKTHREAD Thread;
    ULONG Codec, Width, Height, InputMax;
    BOOLEAN Opened;                 /* the session took its first wait: OPEN succeeded */
    volatile LONG Closing;
    BOOLEAN Leaked;                 /* the firmware could not be stopped: its memory stays, no further decoder in this boot */
    ULONG StartUs;
    SRV_REQ Req;
} S;
static CTX Context;                 /* one decoder; too big for the kernel stack with the output ring */

static SRV_REQ *SrvNext(CTX *c)
{
    if (!S.Opened) {
        S.InputMax = c->inputSize;
        S.StartUs = c->r->ReadyUs = Since(c);
        S.Opened = TRUE;
        KeSetEvent(&S.Ready, IO_NO_INCREMENT, FALSE);
    }
    KeWaitForSingleObject(&S.Work, Executive, KernelMode, FALSE, NULL);
    return InterlockedCompareExchange(&S.Closing, 0, 0) ? NULL : &S.Req;
}

static void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status)
{
    UNREFERENCED_PARAMETER(c);
    q->status = status;
    KeSetEvent(&S.Done, IO_VIDEO_INCREMENT, FALSE);
}

static KSTART_ROUTINE Decoder;
static VOID Decoder(PVOID context)
{
    VD4_RESULT *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VD4_RESULT), 'rdV8');
    UNREFERENCED_PARAMETER(context);
    if (r) {
        CTX *const c = &Context;
        ULONG64 ctr;
        RtlZeroMemory(c, sizeof(*c));
        c->r = r;
        c->t0 = NowUs();
        c->deadline = MAIN_DEADLINE_US;
        c->service = TRUE;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        c->cacheLine = 4u << ((ctr >> 16) & 15);                /* DminLine */
        r->CacheLine = c->cacheLine;
        r->Magic = VD4_MAGIC;
        r->Version = VD4_VERSION;
        r->Bytes = sizeof(*r);
        Trace = ReadOption(L"Trace") == 1;
        r->Options = ReadOption(L"Options") & (OPT_VIDEO_VAR | OPT_ARG3 | OPT_NO_REALLOC | OPT_NO_CONCEAL);
        r->FwDebugMask = ReadOption(L"FwDebug");
        if (!r->FwDebugMask) r->FwDebugMask = DEFAULT_FW_DEBUG;
        r->DrainAddr = 0xdeadb000u;
        r->QueryStatus = r->CbStatus = r->PowerOn = r->Activate = r->Back = r->Unback = STATUS_NOT_SUPPORTED;
        r->Unreserve = r->Deactivate = r->Deassoc = r->Free = r->PowerOff = r->MapStatus = STATUS_NOT_SUPPORTED;
        r->PilList = r->PilOpen = r->PilLoad = r->PilAuth = r->PilUnload = r->PilClose = STATUS_NOT_SUPPORTED;
        r->BufBack = r->BufUnback = r->BufUnreserve = r->BufMapStatus = r->PictureWrite = STATUS_NOT_SUPPORTED;
        r->PicBack = r->PicMapStatus = r->PicUnback = r->PicUnreserve = STATUS_NOT_SUPPORTED;
        c->ivf.width = r->StreamWidth = S.Width;
        c->ivf.height = r->StreamHeight = S.Height;
        c->codec = r->Codec = S.Codec;
        c->arenaBytes = PlanBytes(S.Codec, S.Width, S.Height) - PlanPictures(S.Codec, S.Width, S.Height) + 0x10000;       /* rounding of both plans */
        r->TimerRes = ExSetTimerResolution(10000, TRUE);        /* 1 ms: Pump() and the waits sleep 1 ms at a time */
        ULONG k = StepBegin(c, VD4_STEP_GATE, TRUE);
        PowerGate(r);
        StepEnd(c, k, r->GateOk ? 0 : VD4_ST_FAILED, r->GateMask);
        r->Status = Probe(S.Driver, c);
        ExSetTimerResolution(0, FALSE);
        if (r->Leaked) S.Leaked = TRUE;
        r->WorkerUs = Since(c);
        Mark(c, VD4_STEP_DONE, FALSE);
        if (Trace) {
            WriteValue(L"Result", REG_BINARY, r, sizeof(*r));   /* the last decoder's record, for the tools */
            ZwFlushKey(ParametersKey);
        }
        if (!r->Leaked) ExFreePool(r);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void Enter(void)
{
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&S.Lock, Executive, KernelMode, FALSE, NULL);
}
static void Leave(void) { KeSetEvent(&S.Lock, IO_NO_INCREMENT, FALSE); KeLeaveCriticalRegion(); }

/* Under the lock: end the decoder of `file` (any owner when NULL) and wait until its thread is gone. */
static void Stop(PFILE_OBJECT file)
{
    if (!S.Thread || (file && S.Owner != file)) return;
    InterlockedExchange(&S.Closing, 1);
    KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(S.Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(S.Thread);
    S.Thread = NULL;
    S.Owner = NULL;
}

/* Wait for `event` or for the decoder thread to end. TRUE = the event. */
static BOOLEAN WaitOrGone(PKEVENT event)
{
    PVOID objects[2] = {event, S.Thread};
    return KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_0;
}

static NTSTATUS Open(PFILE_OBJECT file, const OP8V_OPEN *in, OP8V_OPENED *out)
{
    OBJECT_ATTRIBUTES attrs;
    HANDLE thread;
    NTSTATUS status;
    const BOOLEAN h264 = in->Codec == OP8V_CODEC_H264;
    if (in->Version != OP8V_VERSION || (in->Codec != OP8V_CODEC_VP9 && !h264)) return STATUS_NOT_SUPPORTED;
    if (in->Reserved[0] | in->Reserved[1] | in->Reserved[2] | in->Reserved[3]) return STATUS_INVALID_PARAMETER;
    if (in->Width < 128 || in->Width > 4096 || in->Height < 128 || in->Height > 2304 ||
        ((in->Width | in->Height) & (h264 ? 15 : 1)))           /* H.264: the coded size, whole macroblocks */
        return STATUS_NOT_SUPPORTED;                            /* as ivf_open(): v6 VP9 minimum, 4K buffers */
    if (S.Leaked) return STATUS_DEVICE_NOT_READY;
    if (S.Thread) return S.Owner == file ? STATUS_INVALID_DEVICE_STATE : STATUS_DEVICE_BUSY;
    S.Codec = h264 ? HFI_VIDEO_CODEC_H264 : HFI_VIDEO_CODEC_VP9;
    S.Width = in->Width;
    S.Height = in->Height;
    S.Opened = FALSE;
    S.Closing = 0;
    S.InputMax = S.StartUs = 0;
    KeClearEvent(&S.Ready);
    KeClearEvent(&S.Work);
    KeClearEvent(&S.Done);
    InitializeObjectAttributes(&attrs, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attrs, NULL, NULL, Decoder, NULL);
    if (!NT_SUCCESS(status)) return status;
    status = ObReferenceObjectByHandle(thread, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&S.Thread, NULL);
    if (!NT_SUCCESS(status)) {                                  /* cannot happen with a fresh kernel handle; do not leave it running */
        InterlockedExchange(&S.Closing, 1);
        KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(thread, FALSE, NULL);
        ZwClose(thread);
        S.Thread = NULL;
        return status;
    }
    ZwClose(thread);
    S.Owner = file;
    if (!WaitOrGone(&S.Ready) || !S.Opened) {
        Stop(NULL);
        return STATUS_DEVICE_NOT_READY;
    }
    out->Version = OP8V_VERSION;
    out->MaxFrameBytes = S.InputMax;
    out->StartUs = S.StartUs;
    out->Reserved = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS Decode(PFILE_OBJECT file, const OP8V_DECODE *in, ULONG inBytes, PMDL mdl, ULONG outBytes, ULONG_PTR *done)
{
    const UCHAR *frame = (const UCHAR *)(in + 1);
    if (!S.Thread || S.Owner != file) return STATUS_INVALID_DEVICE_STATE;
    if (in->Version != OP8V_VERSION || in->Reserved[0] | in->Reserved[1] | in->Reserved[2] | in->Reserved[3]) return STATUS_INVALID_PARAMETER;
    if (!in->FrameBytes || in->FrameBytes != inBytes - sizeof(*in)) return STATUS_INVALID_PARAMETER;
    if (in->FrameBytes > S.InputMax) return STATUS_INVALID_BUFFER_SIZE;
    if (S.Codec == HFI_VIDEO_CODEC_H264) {
        if (in->ShowSlot != OP8V_NO_SLOT || !h264_starts_with_nal(frame, in->FrameBytes)) return STATUS_INVALID_PARAMETER;
    } else {
        if (in->ShowSlot != OP8V_NO_SLOT && in->ShowSlot > 7) return STATUS_INVALID_PARAMETER;
        if (vp9_is_superframe(frame, in->FrameBytes)) return STATUS_INVALID_PARAMETER;
    }
    if (in->OutPitch < S.Width || in->OutPitch > 65536) return STATUS_INVALID_PARAMETER;
    ULONG64 need = (ULONG64)in->OutPitch * (S.Height + S.Height / 2);
    if (!mdl || outBytes < need) return STATUS_BUFFER_TOO_SMALL;
    UCHAR *out = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    if (!out) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(&S.Req, sizeof(S.Req));
    S.Req.data = frame;
    S.Req.size = in->FrameBytes;
    S.Req.packets = in->ShowSlot == OP8V_NO_SLOT ? 1 : 2;
    S.Req.showByte = (UCHAR)(0x88 | (in->ShowSlot & 7));        /* frame_marker 2, profile 0, show_existing_frame, slot */
    S.Req.out = out;
    S.Req.pitch = in->OutPitch;
    S.Req.status = STATUS_UNSUCCESSFUL;
    KeClearEvent(&S.Done);
    KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
    if (!WaitOrGone(&S.Done)) return STATUS_DEVICE_NOT_READY;   /* an earlier error already ended the thread */
    if (NT_SUCCESS(S.Req.status) || S.Req.status == STATUS_DATA_ERROR) *done = (ULONG_PTR)need;
    return S.Req.status;
}

static DRIVER_DISPATCH Dispatch;
static NTSTATUS Dispatch(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION at = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR done = 0;
    UNREFERENCED_PARAMETER(device);
    switch (at->MajorFunction) {
    case IRP_MJ_CREATE:         /* who may open it is the device's security descriptor, see Protect() */
        if (at->FileObject->FileName.Length) status = STATUS_OBJECT_NAME_NOT_FOUND;
        break;
    case IRP_MJ_CLEANUP:
        Enter();
        Stop(at->FileObject);
        Leave();
        break;
    case IRP_MJ_CLOSE:
        break;
    case IRP_MJ_DEVICE_CONTROL: {
        ULONG in = at->Parameters.DeviceIoControl.InputBufferLength, out = at->Parameters.DeviceIoControl.OutputBufferLength;
        PVOID buffer = irp->AssociatedIrp.SystemBuffer;
        Enter();
        switch (at->Parameters.DeviceIoControl.IoControlCode) {
        case IOCTL_OP8V_OPEN: {
            if (in != sizeof(OP8V_OPEN) || out < sizeof(OP8V_OPENED)) { status = STATUS_INVALID_PARAMETER; break; }
            OP8V_OPEN o = *(OP8V_OPEN *)buffer;
            status = Open(at->FileObject, &o, buffer);
            if (NT_SUCCESS(status)) done = sizeof(OP8V_OPENED);
            break;
        }
        case IOCTL_OP8V_DECODE:
            if (in <= sizeof(OP8V_DECODE)) { status = STATUS_INVALID_PARAMETER; break; }
            status = Decode(at->FileObject, buffer, in, irp->MdlAddress, out, &done);
            break;
        case IOCTL_OP8V_CLOSE:
            if (!S.Thread || S.Owner != at->FileObject) status = STATUS_INVALID_DEVICE_STATE;
            else Stop(at->FileObject);
            break;
        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
        }
        Leave();
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = done;
    IoCompleteRequest(irp, done ? IO_VIDEO_INCREMENT : IO_NO_INCREMENT);
    return status;
}

static const UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\Op8Venus");
static const UNICODE_STRING LinkName = RTL_CONSTANT_STRING(L"\\DosDevices\\Op8Venus");

/* D:(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFW;;;BU)(A;;FRFW;;;AC)S:(ML;;NW;;;LW)
   The caller is a D3D11 user-mode driver, so the decoder must open from where that runs: Chromium's GPU process keeps only Users, Everyone
   and the logon SID, restricted and at low integrity (gpu_process_host.cc, USER_LIMITED). wdmsec's SDDL parser has no mandatory label, so
   the descriptor is built here. v4 (2026-12-16): AC = all app packages; the built-in Media Player opens .mp4 files
   in an app container, where Users alone does not count. What such a process can send: OPEN / DECODE / CLOSE, all copied and checked before use. */
static NTSTATUS Protect(PDEVICE_OBJECT device)
{
    DECLSPEC_ALIGN(8) UCHAR dacl[256], sacl[128], ace[64];
    SYSTEM_MANDATORY_LABEL_ACE *label = (SYSTEM_MANDATORY_LABEL_ACE *)ace;
    ULONG sid = RtlLengthSid(SeExports->SeLowMandatorySid);
    SECURITY_DESCRIPTOR sd;
    HANDLE handle;
    NTSTATUS status = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (NT_SUCCESS(status)) status = RtlCreateAcl((PACL)dacl, sizeof(dacl), ACL_REVISION);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_ALL_ACCESS, SeExports->SeLocalSystemSid);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_ALL_ACCESS, SeExports->SeAliasAdminsSid);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE, SeExports->SeAliasUsersSid);
    if (NT_SUCCESS(status)) status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE, SeExports->SeAllAppPackagesSid);
    if (NT_SUCCESS(status)) status = RtlSetDaclSecurityDescriptor(&sd, TRUE, (PACL)dacl, FALSE);
    if (NT_SUCCESS(status)) status = RtlCreateAcl((PACL)sacl, sizeof(sacl), ACL_REVISION);
    if (!NT_SUCCESS(status)) return status;
    if (sid > sizeof(ace) - FIELD_OFFSET(SYSTEM_MANDATORY_LABEL_ACE, SidStart)) return STATUS_INVALID_SID;
    RtlZeroMemory(ace, sizeof(ace));
    label->Header.AceType = SYSTEM_MANDATORY_LABEL_ACE_TYPE;
    label->Header.AceSize = (USHORT)(FIELD_OFFSET(SYSTEM_MANDATORY_LABEL_ACE, SidStart) + sid);
    label->Mask = SYSTEM_MANDATORY_LABEL_NO_WRITE_UP;
    RtlCopyMemory(&label->SidStart, SeExports->SeLowMandatorySid, sid);
    status = RtlAddAce((PACL)sacl, ACL_REVISION, 0, ace, label->Header.AceSize);
    if (!NT_SUCCESS(status)) return status;
    sd.Sacl = (PACL)sacl;
    sd.Control |= SE_SACL_PRESENT;
    status = ObOpenObjectByPointer(device, OBJ_KERNEL_HANDLE, NULL, WRITE_DAC | WRITE_OWNER, NULL, KernelMode, &handle);
    if (!NT_SUCCESS(status)) return status;
    status = ZwSetSecurityObject(handle, DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, &sd);
    ZwClose(handle);
    return status;
}

static DRIVER_UNLOAD Unload;
static VOID Unload(PDRIVER_OBJECT driver)       /* only once every handle is closed, so no decoder is left */
{
    UNREFERENCED_PARAMETER(driver);
    IoDeleteSymbolicLink((PUNICODE_STRING)&LinkName);
    IoDeleteDevice(S.Device);
    ZwClose(ParametersKey);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING serviceKey)
{
    OBJECT_ATTRIBUTES attrs;
    HANDLE parent = NULL;
    UNICODE_STRING parameters = RTL_CONSTANT_STRING(L"Parameters");
    InitializeObjectAttributes(&attrs, serviceKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&parent, KEY_CREATE_SUB_KEY, &attrs);
    if (!NT_SUCCESS(status)) return status;
    InitializeObjectAttributes(&attrs, &parameters, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, parent, NULL);
    status = ZwCreateKey(&ParametersKey, KEY_SET_VALUE | KEY_QUERY_VALUE, &attrs, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parent);
    if (!NT_SUCCESS(status)) return status;
    ULONG layout = sizeof(VD4_RESULT);
    WriteValue(L"ResultBytes", REG_DWORD, &layout, sizeof(layout));
    S.Driver = driver;
    KeInitializeEvent(&S.Lock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&S.Ready, NotificationEvent, FALSE);
    KeInitializeEvent(&S.Work, SynchronizationEvent, FALSE);
    KeInitializeEvent(&S.Done, NotificationEvent, FALSE);
    status = IoCreateDevice(driver, 0, (PUNICODE_STRING)&DeviceName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &S.Device);
    if (!NT_SUCCESS(status)) { ZwClose(ParametersKey); return status; }
    status = Protect(S.Device);                                 /* before the link exists and the device takes opens */
    if (!NT_SUCCESS(status)) { IoDeleteDevice(S.Device); ZwClose(ParametersKey); return status; }
    driver->MajorFunction[IRP_MJ_CREATE] = driver->MajorFunction[IRP_MJ_CLEANUP] = driver->MajorFunction[IRP_MJ_CLOSE] =
        driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Dispatch;
    driver->DriverUnload = Unload;
    status = IoCreateSymbolicLink((PUNICODE_STRING)&LinkName, (PUNICODE_STRING)&DeviceName);
    if (!NT_SUCCESS(status)) { IoDeleteDevice(S.Device); ZwClose(ParametersKey); return status; }
    S.Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
#endif   /* !VD4_HOST */
