/* SPDX-License-Identifier: GPL-2.0-only */
/* platform_internal.h -- constants and types of platform.c */
#pragma once

/* qcsmmu video client, context bank and device address window */
#define SMMU_BASE     0x15000000ULL
#define VIDEO_CLIENT  4
#define VIDEO_CB      10
#define VIDEO_USAGE   4
#define WINDOW_START  0x25800000ULL
#define WINDOW_BYTES  0xBA800000ULL
#define RESERVE_ALIGN 2
#define RESERVE_ATTR  0x1E1

/* ---- op8pil (drivers/platform/op8pil/src/op8pil.c) ---- */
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
#define REG_COUNT                       VD4_REG_COUNT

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

/* Record Venus stream matches and routes to CB10 or the firmware bank.
   The EL2 firmware route uses SID 0x2102. */
#define FW_BANK 60 /* Op8El2Dxe VenusRoute: firmware SID 0x2102 -> bank 60 */
