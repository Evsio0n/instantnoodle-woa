/* SPDX-License-Identifier: GPL-2.0-only */
/* SM8250 only. qcdx must leave Venus to this driver. Map three arenas
   through qcsmmu, boot the firmware through op8pil and run the HFI session.
   If shutdown fails, keep the mappings alive for outstanding device access. */
#include "venus.h"
#include <initguid.h>
#include <wdmguid.h>
#include <devpkey.h>

static const GUID AppsSmmu = {0x36079ae4, 0x78e8, 0x452d, {0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca}};
static const GUID VideoV0 = {0xb7ddb2a6, 0x7c10, 0x4129, {0x81, 0xcc, 0x4b, 0xc5, 0x2b, 0x48, 0xed, 0x95}};
static const GUID Op8PilInterface = {0xe2eb84c1, 0x4068, 0x4994, {0xa4, 0x8f, 0xf3, 0xac, 0x0d, 0x38, 0xdc, 0x29}};
static const GUID VenusSubsystem = {0xa5fa4c42, 0x185d, 0x48e8, {0xbf, 0x69, 0x50, 0xce, 0xaa, 0x8e, 0x0d, 0x82}};
static const UNICODE_STRING InstanceId = RTL_CONSTANT_STRING(L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\0");

/* qcsmmu video client, context bank and device address window */
#define SMMU_BASE     0x15000000ULL
#define VIDEO_CLIENT  4
#define VIDEO_CB      10
#define VIDEO_USAGE   4
#define WINDOW_START  0x25800000ULL
#define WINDOW_BYTES  0xBA800000ULL
#define RESERVE_ALIGN 2
#define RESERVE_ATTR  0x1E1

/* ---- op8pil (../../pil/op8pil.c) ---- */
#define IOCTL_PIL_LOAD    0x9C41241Cu
#define IOCTL_PIL_AUTH    0x9C412410u
#define IOCTL_PIL_UNLOAD  0x9C412408u
#define PIL_LOAD_IN_BYTES 540
#define PAS_VENUS         9

/* ---- clocks (drivers/clk/qcom/gcc-sm8250.c, videocc-sm8250.c; sm8250.dtsi videocc@abf0000) ---- */
#define GCC_VIDEO_PAGE 0x0010B000ULL
#define VIDEOCC_BASE   0x0ABF0000ULL
#define CBCR_CLK_OFF   0x80000000u
#define CBCR_ARES      0x4u
#define GDSC_PWR_ON    0x80000000u

/* Venus offsets from VENUS_BASE */
#define VENUS_BASE                      0x0AA00000ULL
#define VCODEC_SS_IDLE_STATUSN          0x00070
#define CPU_CS_VCICMD                   0xA0020
#define CPU_CS_VMIMSGAG0                0xA0038
#define CPU_CS_VMIMSGAG1                0xA003C
#define CTRL_INIT                       0xA0048
#define CTRL_STATUS                     0xA004C
#define QTBL_INFO                       0xA0050
#define QTBL_ADDR                       0xA0054
#define CPU_CS_SCIACMDARG3              0xA0058
#define SFR_ADDR                        0xA005C
#define MMAP_ADDR                       0xA0060
#define UC_REGION_ADDR                  0xA0064
#define UC_REGION_SIZE                  0xA0068
#define CPU_CS_H2XSOFTINTEN             0xA0148
#define CPU_CS_X2RPMH                   0xA0168
#define WRAPPER_HW_VERSION              0xB0000
#define WRAPPER_CLOCK_CONFIG            0xB0004
#define WRAPPER_INTR_MASK               0xB0010
#define WRAPPER_POWER_STATUS            0xB0044
#define WRAPPER_DEBUG_BRIDGE_LPI_STATUS 0xB0058
#define WRAPPER_CORE_POWER_STATUS       0xB0080
#define WRAPPER_CORE_POWER_CONTROL      0xB0084
#define WRAPPER_CORE_CLOCK_CONFIG       0xB0088
#define CTRL_ERROR_MASK                 0xFEu

#define REG_COUNT VD4_REG_COUNT
static const ULONG RegList[REG_COUNT] = {
    WRAPPER_HW_VERSION,
    WRAPPER_CLOCK_CONFIG,
    WRAPPER_INTR_STATUS,
    WRAPPER_INTR_MASK,
    WRAPPER_POWER_STATUS,
    WRAPPER_DEBUG_BRIDGE_LPI_STATUS,
    WRAPPER_CORE_POWER_STATUS,
    WRAPPER_CORE_POWER_CONTROL,
    WRAPPER_CORE_CLOCK_CONFIG,
    CPU_CS_VCICMD,
    CPU_CS_VMIMSGAG0,
    CPU_CS_VMIMSGAG1,
    CTRL_INIT,
    CTRL_STATUS,
    QTBL_INFO,
    QTBL_ADDR,
    CPU_CS_SCIACMDARG3,
    SFR_ADDR,
    MMAP_ADDR,
    UC_REGION_ADDR,
    UC_REGION_SIZE,
    CPU_CS_H2XSOFTINTEN,
    CPU_CS_X2RPMH,
    VCODEC_SS_IDLE_STATUSN,
};

enum {
    R_INTR_MASK = 3,
    R_CLOCK_CONFIG = 8,
    R_CTRL_STATUS = 13,
    R_QTBL_INFO = 14,
    R_QTBL_ADDR = 15,
    R_SFR = 17,
    R_UC_ADDR = 19,
    R_UC_SIZE = 20,
    R_H2X = 21,
    R_X2RPMH = 22
};

#define REG(r, snap, idx) ((r)->Regs[(snap) * REG_COUNT + (idx)])
/* Snapshots: 0 after the gate; 1 after AUTH; 2 after CTRL_INIT; 3 after the session; 4 after UNLOAD + restore. */

C_ASSERT(sizeof(((VD4_RESULT *)0)->Regs) == VD4_SNAP_COUNT * REG_COUNT * sizeof(ULONG));

#define SLOT(r, off) ((r)->Slots[(off) / sizeof(ULONG_PTR)])

typedef NTSTATUS(NTAPI *SET_POWER)(PVOID, BOOLEAN);
typedef NTSTATUS(NTAPI *GET_CONTEXTS)(PVOID, ULONG, PVOID);
typedef PVOID(NTAPI *VCM_CREATE)(ULONG_PTR, ULONG_PTR, ULONG_PTR);
typedef PVOID(NTAPI *VCM_RESERVE)(PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);
typedef PVOID(NTAPI *VCM_ASSOC)(PVOID, ULONG_PTR, ULONG_PTR);
typedef NTSTATUS(NTAPI *VCM_BACK)(PVOID, PMDL);
typedef NTSTATUS(NTAPI *VCM_ONE)(PVOID);
typedef ULONG_PTR(NTAPI *VCM_DEVADDR)(PVOID);

typedef struct {
    PVOID volatile File;
    volatile LONG RemovalSeen;
    volatile LONG Gate;
} TARGET_LIFETIME;

enum { TargetIdle, TargetQueryInFlight, TargetRemoving };

typedef struct { /* where ArenaUp records its results */
    int32_t *Back;
    uint64_t *DevAddr;
    uint32_t *Checked, *Matched, *WalkFail;
    int32_t *Map;
} ARENA_REC;

/* clean + invalidate one range. The lines of P are only ever clean after the first call (the CPU does not write there). */
void CacheSync(CTX *c, volatile UCHAR *va, ULONG bytes)
{
    ULONG line = c->cacheLine;
    ULONG64 at = (ULONG64)va & ~(ULONG64)(line - 1), end = (ULONG64)va + bytes;
    __asm__ volatile("dsb sy" ::: "memory");
    for (; at < end; at += line)
        __asm__ volatile("dc civac, %0" ::"r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static PUCHAR MapPage(ULONG64 pa)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
}

static ULONG RegRead(PUCHAR page, ULONG offset) { return READ_REGISTER_ULONG((volatile ULONG *)(page + offset)); }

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
        if (io->Page[i]) {
            MmUnmapIoSpace(io->Page[i], PAGE_SIZE);
            io->Page[i] = NULL;
        }
}

static void SnapshotRegs(VENUS_IO *io, VD4_RESULT *r, ULONG which)
{
    for (ULONG i = 0; i < REG_COUNT; ++i)
        REG(r, which, i) = ReadVenusReg(io, RegList[i]);
}

/* Check the clock and power gates without changing them. */
void PowerGate(VD4_RESULT *r)
{
    PUCHAR gcc = MapPage(GCC_VIDEO_PAGE);
    if (!gcc) {
        r->GateMask = 0x80000000u;
        return;
    }
    r->Power[0] = RegRead(gcc, 0x004); /* GCC_VIDEO_AHB_CLK  0x0b004 (gcc-sm8250.c:3647, always on) */
    r->Power[1] = RegRead(gcc, 0x024); /* GCC_VIDEO_AXI0_CLK 0x0b024 (:3186; venus "iface" clock) */
    r->Power[2] = RegRead(gcc, 0x03C); /* GCC_VIDEO_XO_CLK   0x0b03c (:3212) */
    MmUnmapIoSpace(gcc, PAGE_SIZE);
    if (r->Power[0] & CBCR_CLK_OFF)
        r->GateMask |= 0x1;
    if (r->Power[1] & CBCR_CLK_OFF)
        r->GateMask |= 0x2;
    if (r->Power[1] & CBCR_ARES)
        r->GateMask |= 0x4;
    if (r->GateMask & 0x1)
        return;
    PUCHAR vcc = MapPage(VIDEOCC_BASE);
    if (!vcc) {
        r->GateMask |= 0x40000000u;
        return;
    }
    r->Power[3] = RegRead(vcc, 0xE58); /* VIDEO_CC_AHB_CLK (videocc-sm8250.c:386-388) */
    r->Power[4] = RegRead(vcc, 0xEEC); /* VIDEO_CC_XO_CLK */
    r->Power[5] = RegRead(vcc, 0xBF8); /* MVS0C_GDSC gdscr (:273-274) */
    r->Power[6] = RegRead(vcc, 0xC34); /* VIDEO_CC_MVS0C_CLK cbcr (:202) = venus "core" */
    r->Power[7] = RegRead(vcc, 0xD18); /* MVS0_GDSC gdscr (:291-292), record only */
    r->Power[8] = RegRead(vcc, 0xD34); /* VIDEO_CC_MVS0_CLK cbcr (:220), record only */
    r->Power[9] = RegRead(vcc, 0xB98); /* video_cc_mvs0_clk_src CFG, record only */
    r->PllL = RegRead(vcc, 0x430);     /* video_pll0 + 4 = L_VAL (lucid), record only */
    r->MvsDiv = RegRead(vcc, 0xD54);   /* video_cc_mvs0_div_clk_src: divide by 1 + (value & 3) */
    MmUnmapIoSpace(vcc, PAGE_SIZE);
    if (r->Power[3] & CBCR_CLK_OFF)
        r->GateMask |= 0x8;
    if (!(r->Power[5] & GDSC_PWR_ON))
        r->GateMask |= 0x10;
    if (r->Power[6] & CBCR_CLK_OFF)
        r->GateMask |= 0x20;
    if (r->Power[6] & CBCR_ARES)
        r->GateMask |= 0x40;
    r->GateOk = r->GateMask == 0;
    if (r->GateOk)
        r->Flags |= F_GATE_OK;
}

static BOOLEAN GateRecheck(VD4_RESULT *r, ULONG shift)
{
    PUCHAR vcc = MapPage(VIDEOCC_BASE);
    if (!vcc) {
        r->RecheckMask |= 0x4u << shift;
        return FALSE;
    }
    ULONG gdscr = RegRead(vcc, 0xBF8), cbcr = RegRead(vcc, 0xC34);
    MmUnmapIoSpace(vcc, PAGE_SIZE);
    r->RecheckGdscr = gdscr;
    if (!(gdscr & GDSC_PWR_ON))
        r->RecheckMask |= 0x1u << shift;
    if (cbcr & (CBCR_CLK_OFF | CBCR_ARES))
        r->RecheckMask |= 0x2u << shift;
    return !(r->RecheckMask & (0xFFu << shift));
}

/* VCM mappings for HFI queues, session buffers and output pictures */
static ULONG64 ReadPhys64Ok(ULONG64 pa, BOOLEAN *ok)
{
    MM_COPY_ADDRESS src;
    SIZE_T copied = 0;
    ULONG64 out = 0;
    src.PhysicalAddress.QuadPart = (LONGLONG)pa;
    *ok = NT_SUCCESS(MmCopyMemory(&out, src, sizeof(out), MM_COPY_MEMORY_PHYSICAL, &copied)) && copied == sizeof(out);
    return out;
}

static ULONG64 WalkPageTable(ULONG64 ttbr0, ULONG tcr, BOOLEAN va64, ULONG64 va)
{
    ULONG vaBits;
    if (va64) {
        ULONG t0sz = tcr & 0x3f, tg0 = (tcr >> 14) & 3;
        if (tg0 != 0 || t0sz < 16 || t0sz > 39)
            return 0;
        vaBits = 64 - t0sz;
    } else {
        if (!(tcr & 0x80000000))
            return 0;
        vaBits = 32 - (tcr & 7);
    }
    if (vaBits < 25)
        return 0;
    ULONG level = vaBits > 39 ? 0 : vaBits > 30 ? 1 : 2;
    ULONG firstBits = vaBits - (12 + 9 * (3 - level));
    ULONG64 table = (ttbr0 & 0x0000FFFFFFFFFFFEULL) & ~((8ULL << firstBits) - 1);
    for (; level <= 3; ++level) {
        ULONG shift = 12 + 9 * (3 - level);
        BOOLEAN ok;
        ULONG64 desc = ReadPhys64Ok(table + ((va >> shift) & 0x1ff) * 8, &ok);
        if (!ok || !(desc & 1))
            return 0;
        ULONG64 out = desc & 0x0000FFFFFFFFF000ULL;
        if (level == 3)
            return (desc & 2) ? out | (va & 0xfff) : 0;
        if (!(desc & 2))
            return (out & ~((1ULL << shift) - 1)) | (va & ((1ULL << shift) - 1));
        table = out;
    }
    return 0;
}

/* Reserve + back + device address + stage-1 walk of 4 pages + CPU mapping with the requested cache policy. */
static BOOLEAN ArenaUp(VCM_STATE *v, VCM_ARENA *a, ULONG64 bytes, const ARENA_REC *rec, VD4_RESULT *r, ULONG mark,
                       MEMORY_CACHING_TYPE cache)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    a->Bytes = bytes;
    SetResultProgress(r, mark + 0, FALSE);
    a->Reservation = ((VCM_RESERVE)SLOT(f, 0x68))(v->Window, (ULONG_PTR)bytes, RESERVE_ALIGN, RESERVE_ATTR);
    if (!a->Reservation)
        return FALSE;
    PHYSICAL_ADDRESS low, high, skip;
    low.QuadPart = 0;
    high.QuadPart = -1;
    skip.QuadPart = 0;
    SetResultProgress(r, mark + 1, FALSE);
    a->Mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)bytes, cache, MM_ALLOCATE_FULLY_REQUIRED);
    if (!a->Mdl || MmGetMdlByteCount(a->Mdl) != bytes)
        return FALSE;
    SetResultProgress(r, mark + 2, FALSE);
    *rec->Back = ((VCM_BACK)SLOT(f, 0x90))(a->Reservation, a->Mdl);
    if (!NT_SUCCESS(*rec->Back))
        return FALSE;
    a->Backed = TRUE;
    ULONG_PTR dev = ((VCM_DEVADDR)SLOT(f, 0xC0))(a->Reservation);
    *rec->DevAddr = dev;
    if (dev == 1 || (dev >> 32) || dev < WINDOW_START || dev + bytes > WINDOW_START + WINDOW_BYTES || (dev & 0xFFF))
        return FALSE;
    a->Dev = dev;
    SetResultProgress(r, mark + 3, FALSE);
    PPFN_NUMBER pfn = MmGetMdlPfnArray(a->Mdl);
    ULONG n = (ULONG)(bytes >> PAGE_SHIFT);
    const ULONG pages[4] = {0, 1, n / 2, n - 1};
    for (ULONG k = 0; k < 4; ++k) {
        ULONG64 out = WalkPageTable(r->Ttbr0Active, r->TcrActive, (BOOLEAN)(r->Cba2rActive & 1),
                                    dev + (ULONG64)pages[k] * PAGE_SIZE);
        (*rec->Checked)++;
        if (out && out == ((ULONG64)pfn[pages[k]] << PAGE_SHIFT))
            (*rec->Matched)++;
        else if (!out)
            (*rec->WalkFail)++;
    }
    if (*rec->Matched != 4 || !(r->SctlrActive & 1))
        return FALSE;
    SetResultProgress(r, mark + 4, FALSE);
    a->Va =
        MmMapLockedPagesSpecifyCache(a->Mdl, KernelMode, cache, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
    *rec->Map = a->Va ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    return a->Va != NULL;
}

static void ArenaDown(VCM_STATE *v, VCM_ARENA *a, int32_t *unback, int32_t *unreserve, uint32_t *bits, ULONG shift)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    if (a->Va) {
        MmUnmapLockedPages((PVOID)a->Va, a->Mdl);
        a->Va = NULL;
        *bits |= 0x1u << shift;
    }
    BOOLEAN freePages = TRUE;
    if (a->Backed) {
        *unback = ((VCM_ONE)SLOT(f, 0x98))(a->Reservation);
        *bits |= 0x2u << shift;
        freePages = NT_SUCCESS(*unback); /* else the table may still point at the pages: keep them */
    }
    if (a->Mdl && freePages) {
        MmFreePagesFromMdl(a->Mdl);
        ExFreePool(a->Mdl);
        *bits |= 0x4u << shift;
    }
    if (a->Reservation) {
        *unreserve = ((VCM_ONE)SLOT(f, 0x78))(a->Reservation);
        *bits |= 0x8u << shift;
    }
    RtlZeroMemory(a, sizeof(*a));
}

/* Record Venus stream matches and routes to CB10 or the firmware bank.
   The EL2 firmware route uses SID 0x2102. */
#define FW_BANK 60 /* Op8El2Dxe VenusRoute: firmware SID 0x2102 -> bank 60 */

static void SmrDump(VD4_RESULT *r)
{
    PUCHAR g = MapPage(SMMU_BASE);
    if (!g)
        return;
    r->SmmuScr0 = RegRead(g, 0x000);
    r->SmmuIdr0 = RegRead(g, 0x020);
    ULONG n = r->SmmuIdr0 & 0xff;
    r->SmrTotal = n;
    r->SmrCount = 0;
    for (ULONG i = 0; i < n; ++i) {
        ULONG smr = RegRead(g, 0x800 + 4 * i);
        if (!(smr & 0x80000000u))
            continue;
        ULONG s2cr = RegRead(g, 0xC00 + 4 * i);
        ULONG id = smr & 0x7fff, cb = s2cr & 0xff, type = (s2cr >> 16) & 3;
        BOOLEAN venus = ((id & ~0x400u) & 0x7f00u) == 0x2100u;
        BOOLEAN ours = type == 0 && (cb == VIDEO_CB || cb == FW_BANK);
        if (!venus && !ours)
            continue;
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
    if (!buffer) {
        r->CbStatus = STATUS_INSUFFICIENT_RESOURCES;
        return FALSE;
    }
    RtlFillMemory(buffer, 4096, 0xa5);
    RtlZeroMemory(buffer, 0x128);
    SetResultProgress(r, 0x300, FALSE);
    r->CbStatus = ((GET_CONTEXTS)SLOT(f, 0x30))(v->Ctx, VIDEO_CLIENT, buffer);
    ULONG_PTR handle = 0;
    if (NT_SUCCESS(r->CbStatus)) {
        ULONGLONG count;
        RtlCopyMemory(&count, buffer, sizeof(count));
        r->CbCount = (ULONG)count;
        for (ULONG i = 0; i < 0x1000 - 0x128; ++i)
            if (buffer[0x128 + i] != 0xa5) {
                r->CbStatus = STATUS_BUFFER_OVERFLOW;
                break;
            }
        for (ULONG i = 0; NT_SUCCESS(r->CbStatus) && i < count && i < 12; ++i) {
            UCHAR *e = buffer + 8 + 24 * i;
            ULONG usage;
            RtlCopyMemory(&usage, e + 16, sizeof(usage));
            r->CtxList[i] = e[0] | (usage << 16);
            if (e[0] == VIDEO_CB) {
                r->CbFound = 1;
                r->CbUsage = usage;
                RtlCopyMemory(&handle, e + 8, sizeof(handle));
            }
        }
    }
    ExFreePool(buffer);
    if (!NT_SUCCESS(r->CbStatus) || !r->CbFound || r->CbUsage != VIDEO_USAGE || !handle)
        return FALSE;

    PUCHAR global = MapPage(SMMU_BASE);
    if (!global)
        return FALSE;
    r->Idr1 = RegRead(global, 0x24);
    MmUnmapIoSpace(global, PAGE_SIZE);
    r->NumPageNdxb = (r->Idr1 >> 28) & 7;
    r->NumCb = r->Idr1 & 0xff;
    if (r->Idr1 & 0x80000000 || r->NumCb <= VIDEO_CB)
        return FALSE;
    v->Cb = MapPage(SMMU_BASE + ((ULONG64)PAGE_SIZE << (r->NumPageNdxb + 1)) + VIDEO_CB * PAGE_SIZE);
    if (!v->Cb)
        return FALSE;
    v->Gr1 = MapPage(SMMU_BASE + PAGE_SIZE);

    SetResultProgress(r, 0x301, FALSE);
    r->PowerOn = ((SET_POWER)SLOT(f, 0x28))(v->Ctx, TRUE);
    if (!NT_SUCCESS(r->PowerOn))
        return FALSE;
    v->Powered = TRUE;
    SetResultProgress(r, 0x302, FALSE);
    v->Window = ((VCM_CREATE)SLOT(f, 0x50))(WINDOW_START, WINDOW_BYTES, VIDEO_USAGE);
    if (!v->Window)
        return FALSE;
    SetResultProgress(r, 0x303, FALSE);
    v->Avcm = ((VCM_ASSOC)SLOT(f, 0xA0))(v->Window, handle, 0);
    if (!v->Avcm)
        return FALSE;
    SetResultProgress(r, 0x304, FALSE);
    r->Activate = ((VCM_ONE)SLOT(f, 0xB0))(v->Avcm);
    if (!NT_SUCCESS(r->Activate))
        return FALSE;
    v->Active = TRUE;
    r->SctlrActive = RegRead(v->Cb, 0x00);
    r->TcrActive = RegRead(v->Cb, 0x30);
    r->Ttbr0Active = READ_REGISTER_ULONG64((volatile ULONG64 *)(v->Cb + 0x20));
    r->FsrActive = RegRead(v->Cb, 0x58);
    if (v->Gr1)
        r->Cba2rActive = RegRead(v->Gr1, 0x800 + 4 * VIDEO_CB);
    /* Record up to 12 client banks and keep the fault registers mapped for CTRL_INIT. */
    for (ULONG i = 0; i < r->CbCount && i < 12; ++i) {
        PUCHAR p = CbPage(r, r->CtxList[i] & 0xff);
        if (p) {
            r->CtxSctlr[i] = RegRead(p, 0x00);
            MmUnmapIoSpace(p, PAGE_SIZE);
        }
    }
    v->B60 = CbPage(r, FW_BANK);
    if (v->B60) {
        r->Bank60Sctlr = RegRead(v->B60, 0x00);
        r->Bank60Fsr = RegRead(v->B60, 0x58);
    }
    v->G0 = MapPage(SMMU_BASE);
    SmrDump(r);
    const ARENA_REC rec = {&r->Back, &r->DevAddr, &r->PagesChecked, &r->PagesMatched, &r->WalkFail, &r->MapStatus};
    return ArenaUp(v, &v->Q, QUEUE_BYTES, &rec, r, 0x310, MmWriteCombined);
}

static BOOLEAN BufferArenaUp(VCM_STATE *v, VD4_RESULT *r, ULONG64 bytes)
{
    const ARENA_REC rec = {&r->BufBack,         &r->BufDevAddr,  &r->BufPagesChecked,
                           &r->BufPagesMatched, &r->BufWalkFail, &r->BufMapStatus};
    r->BufBytes = (ULONG)bytes;
    return ArenaUp(v, &v->B, bytes, &rec, r, 0x320, MmWriteCombined);
}

static BOOLEAN PictureArenaUp(VCM_STATE *v, VD4_RESULT *r, ULONG64 bytes)
{
    const ARENA_REC rec = {&r->PicBack,         &r->PicDevAddr,  &r->PicPagesChecked,
                           &r->PicPagesMatched, &r->PicWalkFail, &r->PicMapStatus};
    r->PicBytes = (ULONG)bytes;
    return ArenaUp(v, &v->P, bytes, &rec, r, 0x330, MmCached);
}

static void VcmDown(VCM_STATE *v, VD4_RESULT *r)
{
    VIDEO_INTERFACE_V0 *f = v->If;
    SetResultProgress(r, 0x390, FALSE);
    /* VcmTeardown bits: 0x1-0x8 queue arena, 0x10-0x80 window/power, 0x100-0x800 buffer arena, 0x1000-0x8000 pictures */
    ArenaDown(v, &v->P, &r->PicUnback, &r->PicUnreserve, &r->VcmTeardown, 12);
    ArenaDown(v, &v->B, &r->BufUnback, &r->BufUnreserve, &r->VcmTeardown, 8);
    ArenaDown(v, &v->Q, &r->Unback, &r->Unreserve, &r->VcmTeardown, 0);
    if (v->Active) {
        r->Deactivate = ((VCM_ONE)SLOT(f, 0xB8))(v->Avcm);
        r->VcmTeardown |= 0x10;
    }
    if (v->Avcm) {
        r->Deassoc = ((VCM_ONE)SLOT(f, 0xA8))(v->Avcm);
        r->VcmTeardown |= 0x20;
    }
    if (v->Window) {
        r->Free = ((VCM_ONE)SLOT(f, 0x58))(v->Window);
        r->VcmTeardown |= 0x40;
    }
    if (v->Powered) {
        r->PowerOff = ((SET_POWER)SLOT(f, 0x28))(v->Ctx, FALSE);
        r->VcmTeardown |= 0x80;
    }
    if (v->Gr1)
        MmUnmapIoSpace(v->Gr1, PAGE_SIZE);
    if (v->B60)
        MmUnmapIoSpace(v->B60, PAGE_SIZE);
    if (v->G0)
        MmUnmapIoSpace(v->G0, PAGE_SIZE);
    if (v->Cb)
        MmUnmapIoSpace(v->Cb, PAGE_SIZE);
    RtlZeroMemory(v, sizeof(*v));
}

/* op8pil device access */
static NTSTATUS PilOpen(HANDLE *handle, VD4_RESULT *r)
{
    PWSTR list = NULL;
    UNICODE_STRING link;
    *handle = NULL;
    r->PilList = IoGetDeviceInterfaces(&Op8PilInterface, NULL, 0, &list);
    if (!NT_SUCCESS(r->PilList))
        return r->PilList;
    if (!list[0]) {
        ExFreePool(list);
        return r->PilList = STATUS_NO_SUCH_DEVICE;
    }
    RtlInitUnicodeString(&link, list);
    if (list[link.Length / sizeof(WCHAR) + 1] != 0) {
        ExFreePool(list);
        return r->PilList = STATUS_OBJECT_NAME_COLLISION;
    }
    OBJECT_ATTRIBUTES attrs;
    IO_STATUS_BLOCK io;
    InitializeObjectAttributes(&attrs, &link, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    r->PilOpen = ZwCreateFile(handle, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, &attrs, &io, NULL, 0,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    ExFreePool(list);
    if (!NT_SUCCESS(r->PilOpen))
        *handle = NULL;
    return r->PilOpen;
}

static NTSTATUS PilIoctl(HANDLE handle, ULONG code, PVOID in, ULONG inBytes, PVOID out, ULONG outBytes, uint32_t *info)
{
    IO_STATUS_BLOCK io;
    io.Status = STATUS_UNSUCCESSFUL;
    io.Information = 0;
    NTSTATUS s = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io, code, in, inBytes, out, outBytes);
    if (s == STATUS_PENDING)
        s = io.Status;
    if (info)
        *info = (ULONG)io.Information;
    return s;
}

/* Poll CB10, bank 60 and the global fault registers during CTRL_INIT.
   FSR bits 10:9 describe the format. With tracing enabled, flush on the
   first fault and at 100 ms intervals while waiting. */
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
    SetResultProgress(r, r->Stage, TRUE);
}

/* CTRL_INIT can survive between sessions. Clear stale state under reset,
   before AUTH and after UNLOAD, so firmware waits for a valid queue table. */
static VOID ClearCtrl(VENUS_IO *io)
{
    if (!ReadVenusReg(io, CTRL_INIT) && !ReadVenusReg(io, CTRL_STATUS))
        return;
    WriteVenusReg(io, CTRL_INIT, 0);
    WriteVenusReg(io, CTRL_STATUS, 0);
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

    if (!VenusMap(io)) {
        r->FailStep = 40;
        VenusUnmap(io);
        return FALSE;
    }
    r->Flags |= F_MMIO_MAPPED;
    SnapshotRegs(io, r, 0);
    if (REG(r, 0, R_CTRL_STATUS))
        r->Flags |= F_STALE_CTRL;
    c->rx = ExAllocatePool2(POOL_FLAG_NON_PAGED, VenusPacketMax, 'xdV8');
    c->tx = ExAllocatePool2(POOL_FLAG_NON_PAGED, 4096, 'tdV8');
    if (!c->rx || !c->tx) {
        r->FailStep = 42;
        goto unmap;
    }

    k = StepBegin(c, VD4_STEP_PIL_OPEN, TRUE);
    StepEnd(c, k, (ULONG)PilOpen(&pil, r), 0);
    if (!NT_SUCCESS(r->PilOpen)) {
        r->FailStep = 50;
        goto unmap;
    }
    r->Flags |= F_PIL_OPEN;
    if (!GateRecheck(r, 0)) {
        r->FailStep = 49;
        goto close;
    }

    { /* LOAD carries the subsystem GUID, PAS id and WCHAR path[260].
           op8pil maps this leaf to op8venus\venus-in2010.mbn. */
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
        if (!NT_SUCCESS(r->PilLoad)) {
            r->FailStep = 51;
            goto close;
        }
        r->Flags |= F_LOADED;
    }
    { /* Recheck power before AUTH. op8pil cannot unload unauthenticated Venus firmware. */
        ULONG scratch = 0, out = 0;
        k = StepBegin(c, VD4_STEP_PIL_AUTH, TRUE);
        if (!GateRecheck(r, 8)) {
            StepEnd(c, k, VD4_ST_SKIPPED, r->RecheckMask);
            r->FailStep = 48;
            goto close;
        }
        ClearCtrl(io);
        r->PilAuth = PilIoctl(pil, IOCTL_PIL_AUTH, &scratch, sizeof(scratch), &out, sizeof(out), &r->PilAuthInfo);
        r->PilAuthOut = out;
        StepEnd(c, k, (ULONG)r->PilAuth, out);
        if (!NT_SUCCESS(r->PilAuth)) {
            r->FailStep = 52;
            goto close;
        }
        r->Flags |= F_AUTHED;
        running = TRUE;
    }
    SnapshotRegs(io, r, 1);
    if (REG(r, 1, R_CTRL_STATUS))
        r->Flags |= F_STALE_CTRL;

    /* venus_run (hfi_venus.c:533-561) + venus_boot_core (:466-512), IRIS2 branch */
    k = StepBegin(c, VD4_STEP_CTRL_INIT, TRUE);
    {
        ULONG dev = (ULONG)v->Q.Dev;
        WriteVenusReg(io, WRAPPER_CORE_CLOCK_CONFIG, 0);
        WriteVenusReg(io, UC_REGION_ADDR, dev);
        WriteVenusReg(io, UC_REGION_SIZE, (ULONG)QUEUE_BYTES);
        WriteVenusReg(io, QTBL_ADDR, dev);
        WriteVenusReg(io, QTBL_INFO, 1);
        WriteVenusReg(io, SFR_ADDR, dev + VenusSfrOffset);
        WriteVenusReg(io, WRAPPER_INTR_MASK, REG(r, 1, R_INTR_MASK) & ~(INTR_A2HWD | INTR_A2HCPU));
        DSB();
        WriteVenusReg(io, CTRL_INIT, 1);
        ULONG64 start = NowUs();
        ULONG status = 0;
        c->watchFlushUs = start; /* start of the trace interval */
        for (;;) {
            status = ReadVenusReg(io, CTRL_STATUS);
            r->CtrlPolls++;
            Watch(c, start, status);
            if (status)
                break;
            if (NowUs() - start > 1000000)
                break;
            SleepMs(1);
        }
        r->CtrlElapsedUs = (ULONG)(NowUs() - start);
        r->CtrlStatus = status;
        r->WatchFlushes++;
        SetResultProgress(r, r->Stage, TRUE); /* the poll ended (status or 1 s timeout) */
        /* Any nonzero status ends the poll (Linux venus_boot_core); error bits [7:1] fail it. */
        if (!status)
            r->Flags |= F_CTRL_TIMEOUT;
        else if ((status & CTRL_ERROR_MASK) == 4)
            r->Flags |= F_CTRL_ERR4;
        else if (!(status & CTRL_ERROR_MASK))
            r->Flags |= F_CTRL_OK;
        WriteVenusReg(io, CPU_CS_H2XSOFTINTEN, 1);
        WriteVenusReg(io, CPU_CS_X2RPMH, 0);
        r->HwVersion = ReadVenusReg(io, WRAPPER_HW_VERSION);
        SnapshotRegs(io, r, 2);
        StepEnd(c, k, (r->Flags & F_CTRL_OK) ? 0 : VD4_ST_FAILED, status);
    }

    if (r->Flags & F_CTRL_OK) {
        SysInit(c);
        if ((r->Flags & F_INIT_DONE_OK) && !c->fatal) {
            SysProps(c);
            if (!c->fatal && (r->Flags2 & F2_BUF_ARENA))
                Session(c);
            else if (!c->fatal)
                StepSkip(c, VD4_STEP_SESSION_INIT, F2_BUF_ARENA);
        }
    }

    k = StepBegin(c, VD4_STEP_SNAPSHOT, FALSE);
    SnapshotRegs(io, r, 3);
    if (v->Cb) {
        r->Cb10FsrAfter = RegRead(v->Cb, 0x58); /* arm-smmu.h:200 FSR, :226 FAR, :228 FSYNR0 */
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
        for (ULONG j = 0; j < VenusHeaderWords; ++j)
            r->QueueHeaderEnd[i * VenusHeaderWords + j] = w[j];
    }
    { /* hfi_sfr {u32 buf_size; u8 data[]} (hfi_cmds.h:243-246, sfr_print hfi_venus.c:1049-1075) */
        volatile UCHAR *sfr = v->Q.Va + VenusSfrOffset;
        r->SfrBufSize = *(volatile ULONG *)sfr;
        for (ULONG i = 0; i < sizeof(r->SfrText); ++i)
            r->SfrText[i] = sfr[4 + i];
    }
    StepEnd(c, k, r->Cb10FsrAfter, r->SfrBufSize);

    /* PAS shutdown while the handle that owns it is still open (venus_shutdown, firmware.c:273-283) */
    k = StepBegin(c, VD4_STEP_PIL_UNLOAD, TRUE);
    {
        UCHAR in[sizeof(GUID)];
        ULONG out = 0;
        RtlCopyMemory(in, &VenusSubsystem, sizeof(GUID));
        r->PilUnload = PilIoctl(pil, IOCTL_PIL_UNLOAD, in, sizeof(in), &out, sizeof(out), &r->PilUnloadInfo);
        if (NT_SUCCESS(r->PilUnload)) {
            running = FALSE;
            r->Flags |= F_UNLOADED;
        }
        StepEnd(c, k, (ULONG)r->PilUnload, out);
    }
    if (!running) {
        k = StepBegin(c, VD4_STEP_RESTORE, FALSE);
        WriteVenusReg(io, CPU_CS_A2HSOFTINTCLR, 1);
        WriteVenusReg(io, CPU_CS_X2RPMH, REG(r, 1, R_X2RPMH));
        WriteVenusReg(io, CPU_CS_H2XSOFTINTEN, REG(r, 1, R_H2X));
        WriteVenusReg(io, WRAPPER_INTR_MASK, REG(r, 1, R_INTR_MASK));
        WriteVenusReg(io, SFR_ADDR, REG(r, 1, R_SFR));
        WriteVenusReg(io, QTBL_INFO, REG(r, 1, R_QTBL_INFO));
        WriteVenusReg(io, QTBL_ADDR, REG(r, 1, R_QTBL_ADDR));
        WriteVenusReg(io, UC_REGION_SIZE, REG(r, 1, R_UC_SIZE));
        WriteVenusReg(io, UC_REGION_ADDR, REG(r, 1, R_UC_ADDR));
        WriteVenusReg(io, WRAPPER_CORE_CLOCK_CONFIG, REG(r, 1, R_CLOCK_CONFIG));
        DSB();
        ClearCtrl(io);
        r->Flags |= F_REGS_RESTORED;
        SnapshotRegs(io, r, 4);
        StepEnd(c, k, 0, REG(r, 4, R_CTRL_STATUS));
    } else {
        leak = TRUE; /* the firmware may still DMA into the arenas: keep memory, mappings and VCM state */
    }
close:
    r->PilClose = ZwClose(pil);
unmap:
    VenusUnmap(io);
    if (c->rx)
        ExFreePool(c->rx);
    if (c->tx)
        ExFreePool(c->tx);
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
    if (r->Flags & F_QUEUE_STAGED) {
        k = StepBegin(c, VD4_STEP_VCM_BUFFERS, TRUE);
        if (BufferArenaUp(&v, r, c->arenaBytes))
            r->Flags2 |= F2_BUF_ARENA;
        if ((r->Flags2 & F2_BUF_ARENA) && !PictureArenaUp(&v, r, PlanPictures(c->codec, c->codedWidth, c->codedHeight)))
            r->Flags2 &= ~F2_BUF_ARENA; /* no session without it */
        StepEnd(c, k, (r->Flags2 & F2_BUF_ARENA) ? 0 : VD4_ST_FAILED, (ULONG)v.B.Dev);
    }
    if (r->GateOk && (r->Flags & F_QUEUE_STAGED)) {
        leak = BootVenus(c);
    } else if (r->GateOk) {
        VENUS_IO io = {0};
        if (VenusMap(&io)) {
            r->Flags |= F_MMIO_MAPPED;
            SnapshotRegs(&io, r, 0);
        }
        VenusUnmap(&io);
        r->FailStep = r->FailStep ? r->FailStep : 30;
    } else {
        r->FailStep = r->FailStep ? r->FailStep : 1;
    }
    if (leak) {
        r->Leaked = 1;
        r->Flags |= F_LEAKED;
        if (v.Gr1)
            MmUnmapIoSpace(v.Gr1, PAGE_SIZE);
        if (v.Cb)
            MmUnmapIoSpace(v.Cb, PAGE_SIZE);
    } else {
        k = StepBegin(c, VD4_STEP_VCM_DOWN, FALSE);
        VcmDown(&v, r);
        StepEnd(c, k, 0, r->VcmTeardown);
    }
    c->v = NULL;
    c->q = NULL;
    return leak;
}

/* Validate the provider and pin its interface for the session. */
static void CloseFile(TARGET_LIFETIME *life)
{
    PVOID file = InterlockedExchangePointer(&life->File, NULL);
    if (file)
        ObDereferenceObject(file);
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
    if (!reply) {
        r->QueryStatus = STATUS_INSUFFICIENT_RESOURCES;
        return FALSE;
    }
    PIRP irp = IoAllocateIrp(top->StackSize, FALSE);
    if (!irp) {
        ExFreePool(reply);
        r->QueryStatus = STATUS_INSUFFICIENT_RESOURCES;
        return FALSE;
    }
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
        static const USHORT used[] = {0x28, 0x30, 0x50, 0x58, 0x68, 0x78, 0x90, 0x98, 0xA0, 0xA8, 0xB0, 0xB8, 0xC0};
        for (ULONG i = 0; i < RTL_NUMBER_OF(used); ++i)
            if (header->Size == sizeof(*reply) && InProvider(top, SLOT(reply, used[i])))
                r->SlotMask |= 1u << i;
        UNICODE_STRING expected;
        RtlInitUnicodeString(&expected, L"\\Driver\\qcsmmu");
        if (header->Size == sizeof(*reply) && header->Version == 0 && header->Context &&
            *(ULONG *)&reply->Slots[4] == 0x49554d4d && r->SlotMask == (1u << RTL_NUMBER_OF(used)) - 1 &&
            RtlEqualUnicodeString(&top->DriverObject->DriverName, &expected, TRUE))
            leak = Run(reply, c);
        else
            r->QueryStatus = STATUS_REVISION_MISMATCH;
        if (!leak && header->InterfaceDereference)
            header->InterfaceDereference(header->Context);
    }
    if (!leak)
        ExFreePool(reply);
    return leak;
}

static NTSTATUS CheckInstance(PDEVICE_OBJECT top)
{
    WCHAR id[256];
    ULONG bytes = 0;
    DEVPROPTYPE type = 0;
    PDEVICE_OBJECT pdo = IoGetDeviceAttachmentBaseRef(top);
    NTSTATUS status =
        IoGetDevicePropertyData(pdo, &DEVPKEY_Device_InstanceId, LOCALE_NEUTRAL, 0, sizeof(id), id, &bytes, &type);
    ObDereferenceObject(pdo);
    if (!NT_SUCCESS(status))
        return status;
    if (type != DEVPROP_TYPE_STRING || bytes != InstanceId.Length + sizeof(WCHAR) ||
        id[InstanceId.Length / sizeof(WCHAR)] != L'\0')
        return STATUS_NO_SUCH_DEVICE;
    UNICODE_STRING actual = {InstanceId.Length, (USHORT)bytes, id};
    return RtlEqualUnicodeString(&actual, &InstanceId, TRUE) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

NTSTATUS Probe(PDRIVER_OBJECT driver, CTX *c)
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
    if (!NT_SUCCESS(status)) {
        StepEnd(c, k, (ULONG)status, 1);
        return status;
    }
    if (!interfaces[0]) {
        ExFreePool(interfaces);
        StepEnd(c, k, VD4_ST_FAILED, 2);
        return STATUS_NO_SUCH_DEVICE;
    }
    RtlInitUnicodeString(&link, interfaces);
    if (interfaces[link.Length / sizeof(WCHAR) + 1] != 0) {
        ExFreePool(interfaces);
        StepEnd(c, k, VD4_ST_FAILED, 3);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    status = IoGetDeviceObjectPointer(&link, FILE_READ_ATTRIBUTES, &file, &top);
    ExFreePool(interfaces);
    if (!NT_SUCCESS(status)) {
        StepEnd(c, k, (ULONG)status, 4);
        return status;
    }
    ObReferenceObject(top);
    ObReferenceObject(file);
    life.File = file;
    status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange, 0, file, driver, TargetChange, &life,
                                            &registration);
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
        IoUnregisterPlugPlayNotificationEx(registration); /* `life` is on this stack: always unregister */
    }
    if (k != NO_BUF)
        StepEnd(c, k, (ULONG)status, 5);
    if (!leak) {
        CloseFile(&life);
        ObDereferenceObject(top);
    }
    return status;
}
