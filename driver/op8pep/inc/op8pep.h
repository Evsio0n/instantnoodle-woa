/*
 * op8pep — our own PEP for the OnePlus 8 (SM8250 / Kona), written from scratch (2026-12-11).
 *
 * Layout follows the current qcpep (the SC8180X / QC8150 build).
 * qcpep's own source paths (from its assert strings, see project notes) are mirrored here:
 *   Framework/PEP/src/PEP_Driver.c        DriverEntry, EvtDeviceAdd, EvtDevicePrepareHardware (qcpep 0x20DD2C / 0x214C18)
 *   Framework/PEP/src/PEP_Main.c          PoFxRegisterPluginEx and the notify entry points
 *   Framework/PEP/src/PEP_DState_Mgmt.c   DPM notifications (devices, components, F-states)
 *   Framework/PEP/src/PEP_Feature.c       Parameters registry ("features")
 *   Framework/PEP/src/PEP_Utilities.c     log ring and small helpers
 *   Framework/PEP/src/acpi/AcpiObject.c   IOCTL_ACPI_EVAL_METHOD_EX on our own PDO and the AeoB walker
 *   Framework/PEP/src/acpi/Acpi_DeviceData.c  PEP0.STND and the per-device methods (G0MD ...)
 *   Framework/PEP/8250/                   platform layer (Linux SM8250 values) — empty in stage 1
 *
 * Stage 1 (project roadmap §3): register with PoFx, read PEP0 the way qcpep does, touch NO hardware, accept NO device,
 * no PPM handler (qcpep runs with EnableProcessorManagement=0 too), no ACPI handler (qcpep: NULL), no PPP/PMIC.
 * Unlike qcpep, nothing here calls KeBugCheckEx: every failure is logged and the step is skipped.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <pepfx.h>
#include <acpiioct.h>
#ifdef OP8_EBS_TRACE
#ifndef OP8_NATIVE_QCOM2519
#error Exit evidence needs the original PEP node
#endif
VOID Op8ExitReport(ULONG *out);
#ifdef OP8_BCL_DETAIL
BOOLEAN Op8ExitDetails(ULONG *out);
#endif
#endif

#define OP8PEP_TAG 'pp8O'

/* qcpep registers PEP_INFORMATION V2 (Size 32) and PEP_KERNEL_INFORMATION V2 (Size 0x58), Flags = 1
 * (project notes §1). The 26100 header only names V3, so the values are spelled out. */
#define OP8PEP_INFORMATION_VERSION        2
#define OP8PEP_INFORMATION_SIZE           32
#define OP8PEP_KERNEL_INFORMATION_VERSION 2
#define OP8PEP_KERNEL_INFORMATION_SIZE    0x58

/* ---- PEP_Utilities.c: in-memory log ring (read with KD: dt op8pep!g_Op8Log) ---- */
#define OP8LOG_ENTRIES 256
typedef struct _OP8LOG_ENTRY {
    ULONG64 Time;      /* KeQueryInterruptTime */
    ULONG   Code;      /* OP8EV_* */
    ULONG   Status;
    ULONG64 A, B;
} OP8LOG_ENTRY;
typedef struct _OP8LOG {
    volatile LONG Next;
    OP8LOG_ENTRY Entry[OP8LOG_ENTRIES];
} OP8LOG;
extern OP8LOG g_Op8Log;
VOID Op8Log(ULONG Code, NTSTATUS Status, ULONG64 A, ULONG64 B);

enum {
    OP8EV_DRIVER_ENTRY = 1, OP8EV_DEVICE_ADD, OP8EV_PEPH, OP8EV_PREPARE_HW, OP8EV_STND, OP8EV_STND_METHOD,
    OP8EV_STND_DEVICE, OP8EV_REGISTER, OP8EV_KERNEL_INFO, OP8EV_DPM_PREPARE, OP8EV_DPM_REGISTER, OP8EV_DPM_OTHER,
    OP8EV_FEATURE, OP8EV_STATUS_SAVED,
    OP8EV_WD,  /* 12-11: PEP_Wd.c, A = WdSkip reason (0 joined), B = WDT_EN or op8wd owner */
    /* 12-11 stage 2 (null owner, PEP_DState_Mgmt.c) */
    OP8EV_GATE,             /* A = PEP8.OP8A (or ~0 when not read), B = registry AcceptDevices; Status = evaluation */
    OP8EV_DPM_ABANDON,      /* A = owned index */
    OP8EV_DPM_UNREGISTER,   /* A = owned index */
    OP8EV_DPM_PERF_REGISTER,/* A = index << 32 | component, B = flags << 32 | set count */
    OP8EV_DPM_POWER_CONTROL,/* A = index << 32 | GUID Data1, B = in size << 32 | out size; Status = what we answered */
    OP8EV_DPM_CRASHDUMP,    /* A = owned index */
    OP8EV_SMMU_PROBE,       /* 12-11 run 10: Status = MMU0 open, A = MMU0 links << 32 | MMU1 links, B = MMU1 open */
    /* 2026-12-12: event numbers of run 10 kept. */
    OP8EV_INTERFACE_WATCH, OP8EV_INTERFACE_ARRIVAL, OP8EV_INTERFACE_REMOVAL, OP8EV_INTERFACE_LIST,
    OP8EV_SMMC_PUBLISH, OP8EV_SMMC_QUERY, OP8EV_SMMC_REGISTER,
    /* 2026-12-13: A = total<<32 | active, B = first-link state. */
    OP8EV_PEP_ORDER, OP8EV_OPEN_SEEN, OP8EV_SMMC_SEEN, OP8EV_BCM_SEEN,
    OP8EV_BCM_QUERY, OP8EV_BCM_COUNT, OP8EV_BCM_FILL, OP8EV_BCM_TRANSITION,
    OP8EV_PRIVATE_LINK, OP8EV_BCM_PUBLISH,
    /* 2026-12-14: qcdx Clock_SelectExternalSource (PEP_ExtSource.inc):
     * A = index << 56 | clock << 48 | corner << 32 | FreqHz, B = 2D << 48 | N << 32 | M << 16 | Divider << 8 | Source;
     * Status = what we answered. A bad buffer: A = index << 56 | 0xFFFF << 32, B = in size << 32 | out size. */
    OP8EV_EXT_SOURCE,
    /* 2026-12-15: GPU0 PREPARE GMU clock (PEP_GmuPrepare.inc):
     * Status = record state, A = CBCR before << 32 | after, B = RCG CFG before << 32 | after. */
    OP8EV_GMU_PREPARE,
    /* 2026-12-15: Stage 4a gate (PEP_CpuPpm.inc): Status = PEP0.OPPM evaluation,
     * A = OPPM value << 32 | table check, B = mode. */
    OP8EV_CPU_PPM
};
/* Status_GmuPrepareV1 words (PEP_GmuPrepare.inc). */
#define OP8_GMU_STATUS_WORDS 16
VOID Op8GmuPrepareStatus(ULONG *Out);
/* 2026-12-15: Status_CpuPpmV1 words and entry points (PEP_CpuPpm.inc, stage 4a). */
/* 2026-12-15: 1.2.12.0 (stage 4a #2) adds 8 words after the residency table: notification masks + feedback. */
/* 2026-12-15: 1.2.13.0 (stage 4b) adds 4 words: demand published to op8gov (PEP_CpuPpm.inc). */
#define OP8_CPU_STATUS_WORDS (32 + 3 * 32 + 28)     /* 2026-12-15, 1.2.14.0: was + 12 (1.2.13.0) */
#ifdef OP8_CPU_PPM
VOID Op8CpuGate(WDFDEVICE Device);
ULONG Op8CpuPpmMode(VOID);
BOOLEAN Op8CpuPpmDpm(ULONG Notification, PVOID Data, BOOLEAN *Result);
BOOLEAN Op8CpuPpmWork(PPEP_WORK Work, BOOLEAN *More);     /* 2026-12-15, 1.2.14.0, stage 5a */
VOID Op8CpuPpmStatus(ULONG *Out);
#endif
/* 2026-12-15: Stage 6a: Status_SleepV1 words and the once-a-minute writer (PEP_SleepStats.inc). */
#define OP8_SLEEP_STATUS_WORDS 40
#ifdef OP8_SLEEP_STATS
VOID Op8SleepSave(WDFDRIVER Driver);
#endif
/* Status_ExtSourceV1 words (PEP_ExtSource.inc). */
#define OP8_EXT_STATUS_WORDS (12 + 8 + 23 * 16)
VOID Op8ReadExtSource(ULONG *Out);

/* ---- PEP_Feature.c ---- */
typedef struct _OP8PEP_FEATURES {
    ULONG AcceptDevices;   /* 0 = decline every device (stage 1). Later stages: 1 = accept STND devices. */
                           /* Stage 2: 1 = own \_SB.GPU0/MMU0/MMU1 (null owner); needs registry OwnDevices != 0 (default 1)
                            * AND PEP8.OP8A = 1, which only images that hide PEP0 carry (PEP_Driver.c, PepExtra.asl). */
    ULONG EvaluateStnd;    /* 1 = read PEP0.STND and its methods (default 1) */
    /* 2026-12-15: Registry GmuPrepare (default 1): GPU0 PREPARE may switch the
     * GMU clock on when it is off; 0 = record only (PEP_GmuPrepare.inc). */
    ULONG GmuPrepare;
} OP8PEP_FEATURES;
extern OP8PEP_FEATURES g_Op8Features;
VOID Op8ReadFeatures(_In_ WDFDRIVER Driver);
VOID Op8ApplyAcpiGate(_In_ WDFDEVICE Device);   /* stage 2: AcceptDevices &= PEP8.OP8A */
VOID Op8SaveStatus(_In_ WDFDRIVER Driver);

/* ---- PEP_Wd.c (12-11): join the EL2 test image's APSS watchdog (common/op8wd.h) so test boots can be read ---- */
VOID Op8WdJoin(_In_ WDFDRIVER Driver);

/* ---- acpi/AcpiObject.c ---- */
#define OP8_ACPI_OUT_BYTES 0x20000   /* qcpep uses one 128 KB buffer for STND and every listed method */
NTSTATUS Op8AcpiEvaluate(_In_ WDFDEVICE Device, _In_ ULONG NameSeg, _Out_writes_bytes_(OutBytes) PVOID Out,
                         _In_ ULONG OutBytes, _Out_ PULONG Returned);
/* Bounds-checked walk over the top-level arguments of an AeoB buffer. */
typedef struct _OP8_ARGS {
    const UCHAR *Cur, *End;
} OP8_ARGS;
NTSTATUS Op8ArgsBegin(_In_reads_bytes_(Bytes) const VOID *Out, _In_ ULONG Bytes, _Out_ OP8_ARGS *It, _Out_ PULONG Count);
NTSTATUS Op8ArgsInPackage(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Package, _Out_ OP8_ARGS *It);
const ACPI_METHOD_ARGUMENT UNALIGNED *Op8ArgsNext(_Inout_ OP8_ARGS *It);
BOOLEAN Op8ArgIsString(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Arg, _In_z_ const char *Text);

/* ---- acpi/Acpi_DeviceData.c ---- */
#define OP8_MAX_STND 64
typedef struct _OP8_STND_DEVICE {
    ULONG  Method;          /* NameSeg actually evaluated (bytes of the STND string reversed) */
    ULONG  Components;      /* number of COMPONENT packages */
    WCHAR  Path[48];        /* "\_SB.GPU0" ... */
} OP8_STND_DEVICE;
typedef struct _OP8_STND {
    ULONG Listed;           /* strings STND returned */
    ULONG Evaluated;        /* methods that evaluated with Count != 0 */
    ULONG Devices;
    OP8_STND_DEVICE Device[OP8_MAX_STND];
} OP8_STND;
extern OP8_STND g_Op8Stnd;
/* 2026-12-13: Bits 0..11 are verified GxMD
 * definitions. Bit 31 rejects an incomplete or duplicate STND list. */
extern volatile LONG g_Op8GpuSchema;
#define OP8_GPU_SCHEMA_VALID 0xfffu
NTSTATUS Op8ReadStnd(_In_ WDFDEVICE Device);
/* 2026-12-14: GxMD PSTATE_SET facts for the current perf state, as qcpep
 * 39fafcd6 keeps them (Acpi_DeviceData.c augmentations, table 0x140235000: INIT 0, PRELOAD 1, PREPARE 2,
 * ABANDON 3). Only state counts and the INIT/PREPARE indexes; 4095 is qcpep's "no state" value. A PREPARE
 * target that carries ACPI actions is not kept, because op8pep never runs ACPI actions. */
#define OP8_PSTATE_NONE 4095u
#define OP8_GPU_PSTATE_SETS 8
typedef struct _OP8_GPU_PSTATE_SET {
    USHORT States;   /* number of PSTATE entries, numbered 0..States-1 */
    USHORT Init;     /* INIT_PSTATE or OP8_PSTATE_NONE */
    USHORT Prepare;  /* PREPARE_PSTATE without actions, or OP8_PSTATE_NONE */
    USHORT Reserved;
} OP8_GPU_PSTATE_SET;
typedef struct _OP8_GPU_PSTATE {
    ULONG Sets;
    OP8_GPU_PSTATE_SET Set[OP8_GPU_PSTATE_SETS];
} OP8_GPU_PSTATE;
extern OP8_GPU_PSTATE g_Op8GpuPstate[12];
extern volatile LONG g_Op8GpuPstateReady;   /* 1 after all 12 GxMD methods were recorded with a valid schema */

/* ---- PEP_Main.c ---- */
NTSTATUS Op8RegisterPlugin(VOID);
BOOLEAN Op8CpuDevice(ULONG Notification,PVOID Data);
VOID Op8PpmStop(VOID);
extern PEP_KERNEL_INFORMATION g_Op8Kernel;
#if defined(OP8_POFX_KONA_WORKER)
#if !defined(OP8_KONA_PLATFORM) || !defined(OP8_NATIVE_QCOM2519) || defined(OP8_POFX_HOLD_WORKER) || defined(OP8_ADMISSION_ONLY)
#error Kona scheduling requires the native exclusive platform build only
#endif
/* 2026-12-14: No pointers in the worker receipt. */
typedef struct {
    ULONG version,seen,attempted,committed,blocked,stale,retired,stopping;
    ULONG lastQueued,lastCurrent,lastVeto,lastOutcome;
} OP8_SWITCH_STATS;
C_ASSERT(sizeof(OP8_SWITCH_STATS)==48);
VOID Op8ReadSwitchQueue(OP8_SWITCH_STATS *out);
BOOLEAN Op8SwitchOpen(VOID);
#endif
#if defined(OP8_POFX_HOLD_WORKER) || defined(OP8_POFX_KONA_WORKER)
/* 2026-12-14: No handles or pointers in this record. */
typedef struct {
    ULONG version,queued,completed,retired,depth,maximum,running,empty;
    ULONG up,down,synchronous,superseded,observed,denied,veto,stopping;
} OP8_WORK_STATS;
C_ASSERT(sizeof(OP8_WORK_STATS)==64);
VOID Op8InitIdleQueue(VOID);
VOID Op8StopIdleQueue(VOID);
VOID Op8ReadIdleQueue(OP8_WORK_STATS *out);
#endif
extern volatile LONG g_Op8Registered;
#ifdef OP8_GRAPHICS_DEFAULTS
/* 2026-12-14: Only the native PnP owner
 * publishes the completion gate. No device pointer escapes to diagnostics. */
extern PVOID volatile g_Op8DefaultDevice;
#endif

/* ---- PEP_DState_Mgmt.c ---- */
BOOLEAN Op8AcceptDeviceNotification(_In_ ULONG Notification, _In_ PVOID Data);
typedef struct _OP8_DPM_STATS {
    volatile LONG Prepare, PrepareAccepted, Register, RegisterAccepted, Other;
    volatile LONG ByCode[0x30];
} OP8_DPM_STATS;
extern OP8_DPM_STATS g_Op8Dpm;

/* Stage 2: the devices op8pep owns as a null owner (fixed slots; the slot address is the PEPHANDLE). */
#define OP8_OWN_DEVICES 3          /* \_SB.GPU0, \_SB.MMU0, \_SB.MMU1 */
#define OP8_OWN_MAGIC   'nwO8'
typedef struct _OP8_OWNED {
    ULONG Magic;                   /* OP8_OWN_MAGIC once registered */
    ULONG Index;
    POHANDLE KernelHandle;
    ULONG Components;              /* PEP_DEVICE_REGISTER_V2.ComponentCount */
    volatile LONG Registered, Registrations, Unhandled, PowerControls;
    volatile LONG DState;          /* last DEVICE_POWER_STATE: D | 0x100 complete | 0x200 system transition */
    volatile LONG FState[16];      /* last idle state per component */
    volatile LONG PerfSets[16];    /* REGISTER_COMPONENT_PERF_STATES set count per component (-1 = no info) */
    volatile LONG PerfLast[16];    /* last request: 0x40000000 | set << 16 | index */
    GUID PowerControlGuid[8];      /* first power control requests, in order */
    volatile LONG ByCode[0x30];    /* notifications for this device */
} OP8_OWNED;
extern OP8_OWNED g_Op8Own[OP8_OWN_DEVICES];
/* 12-11 run 10: the DeviceId texts PoFx offered (PREPARE Kind 1, REGISTER Kind 3; | 0x100 accepted; REGISTER | components << 16). */
#define OP8_IDS_MAX   64
#define OP8_IDS_CHARS 120
typedef struct _OP8_IDS {
    volatile LONG Count;
    struct { ULONG Kind; ULONG Bytes; WCHAR Text[OP8_IDS_CHARS]; } Entry[OP8_IDS_MAX];
} OP8_IDS;
extern OP8_IDS g_Op8Ids;

/* 12-11 run 10: qcdx's InitSMMUDisplay waits up to 30 s per SMMU client for the SMMU device interface and then opens it
 * (IoGetDeviceInterfaces, IoGetDeviceObjectPointer GENERIC_READ | GENERIC_WRITE, WDF I/O target by name). In run 9
 * (no qcpep) all four waits (MMU1 once, MMU0 three times) timed out although op8qrtr saw MMU0's interface at 25.8 s,
 * and the start then failed (code 2157, STATUS_INVALID_PARAMETER) into the 0xA teardown. op8pep repeats the same
 * list and open on every status save so the next run shows which step fails. */
#define OP8_SMMU_MAX 48
#define OP8_SMMU_NOT_TRIED 0x7FFFFFFF
typedef struct _OP8_SMMU_PROBE {
    ULONG Ms;              /* KeQueryInterruptTime / 10000, the clock of op8qrtr's stamps */
    LONG  ListStatus[2];   /* IoGetDeviceInterfaces (enabled interfaces only): MMU0, MMU1 */
    ULONG Links[2];        /* symbolic links returned */
    LONG  OpenStatus[2];   /* IoGetDeviceObjectPointer on the first link; OP8_SMMU_NOT_TRIED when there was none */
} OP8_SMMU_PROBE;
typedef struct _OP8_SMMU_PROBES {
    volatile LONG Count;
    OP8_SMMU_PROBE Probe[OP8_SMMU_MAX];
    WCHAR Link[2][96];     /* first symbolic link seen per interface */
} OP8_SMMU_PROBES;
extern OP8_SMMU_PROBES g_Op8Smmu;
VOID Op8ProbeSmmu(VOID);

#define OP8_SMMC_BYTES 618
/* 2026-12-13: Private device lifetime only. */
/* 2026-12-13: An optional native
 * build can reuse an existing interface only on the original PDO. */
typedef struct {PWSTR allocation; UNICODE_STRING name;} OP8_EXISTING_LINK;
#define OP8_EXISTING_LINK_DEFINED 1
extern volatile LONG g_Op8KernelMissing;
#ifdef OP8_DESKTOP_BCM_LINK
#if !defined(OP8_NATIVE_QCOM2519) || !defined(OP8_POFX_HOLD_WORKER) || defined(OP8_ADMISSION_ONLY)
#error Dedicated BCM link requires native firmware-held desktop
#endif
extern const GUID Op8BcmClass;
#endif
typedef struct { volatile LONG Prepared; OP8_EXISTING_LINK Existing;
#ifdef OP8_DESKTOP_BCM_LINK
    OP8_EXISTING_LINK BcmLink;
#endif
} OP8_PEP_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OP8_PEP_CONTEXT,Op8PepContext)
ULONG64 Op8SmmcState(VOID);
BOOLEAN Op8SmmcBegin(VOID);
VOID Op8SmmcEnd(VOID);
NTSTATUS Op8ValidateSmmc(const VOID *Data, ULONG Length);
NTSTATUS Op8AddResourceInterface(WDFDEVICE Device);

/* 2026-12-13: Demand snapshot, not hardware state. */
#include "Op8Resources.h"
#include "Op8Demand.h"
C_ASSERT(sizeof(Op8Demand) == 64);
C_ASSERT(OP8_OWN_DEVICES == 3);
ULONG64 Op8DemandSnapshot(VOID);
#ifdef OP8_BOARD_OWNER
ULONG64 Op8ResetEpoch(VOID);
VOID Op8ResetReject(VOID);
BOOLEAN Op8ResetResume(ULONG64);
#endif

#include "Op8Thermal.h"
C_ASSERT(sizeof(Op8ThermalRecord)==56);
VOID Op8ThermalSnapshot(Op8ThermalRecord *out);

#include "Op8PowerGate.h"
typedef struct {
    ULONG64 demand, registration, stamp;
    ULONG version, veto, requested, required;
} OP8_POWER_REPORT;
C_ASSERT(sizeof(OP8_POWER_REPORT)==40);
#ifdef OP8_DESKTOP_GCC
VOID Op8DesktopGccRun(ULONG64 queued,const OP8_POWER_REPORT *report);
VOID Op8DesktopGccStatus(ULONG *out);
VOID Op8DesktopGccNow(const OP8_POWER_REPORT *report,ULONG *out);
#endif
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal,OP8_POWER_REPORT *report);
NTSTATUS Op8TraceInit(PWDFDEVICE_INIT init);
NTSTATUS Op8AddBcmInterface(WDFDEVICE device);

/* 2026-12-14: Pointer-free evidence of the
 * first eight Fill calls. No admission is inferred from later telemetry. */
typedef struct {
    ULONG64 tick,demand,registration;
    ULONG path,count,hash,status;
    ULONG veto,thermal,requested,flags;
    ULONG postVeto,postFlags;
} OP8_FILL_DECISION;
C_ASSERT(sizeof(OP8_FILL_DECISION)==64);
typedef struct {
    ULONG version,bytes,count,dropped;
    OP8_FILL_DECISION records[8];
} OP8_FILL_HISTORY;
C_ASSERT(sizeof(OP8_FILL_HISTORY)==528);
BOOLEAN Op8FillHistory(OP8_FILL_HISTORY *out);

/* 2026-12-14: Private driver-internal
 * API. There is no externally registered callback or user-mode setter. */
#include "Op8Supply.h"
VOID Op8BeginSupply(Op8SupplyLease *lease);
#ifdef OP8_BOOT_RESERVATION
BOOLEAN Op8AttachStartupSource(const Op8SupplyPort *port);
VOID Op8BeginStartup(Op8SupplyLease *);
VOID Op8EndStartup(Op8SupplyLease *);
BOOLEAN Op8StartupLive(const Op8SupplyLease *);
#endif
#ifdef OP8_DESKTOP_BCM_LINK
VOID Op8InspectBcmStart(Op8SupplyLease *,Op8ThermalRecord *,OP8_POWER_REPORT *);
#endif
#if defined(OP8_KONA_PLATFORM) && !defined(OP8_KONA_SUPPLY)
#error A Kona provider requires the Kona supply
#endif
#if defined(OP8_KONA_SUPPLY)
#if !defined(OP8_BOARD_SUPPLY)
#error The Kona supply requires native board supply support
#endif
BOOLEAN Op8RunKonaWorker(Op8PowerCheck *check);
#ifdef OP8_POFX_KONA_WORKER
BOOLEAN Op8RunQueuedKona(ULONG64 expected,Op8PowerCheck *check);
#endif
#ifdef OP8_KONA_PLATFORM
#include "Op8Platform.h"
#ifndef OP8_BOARD_OWNER
BOOLEAN Op8PlatformBind(const Op8PlatformBinding *binding);
#endif
VOID Op8PlatformStop(VOID);
VOID Op8PlatformReport(ULONG *out);
VOID Op8BudgetCarryReport(ULONG *out);
#ifdef OP8_FABRIC_CLOCKS
VOID Op8FabricReport(ULONG *out);
#ifdef OP8_GPU0_CX
VOID Op8CxOwnerReport(ULONG *out);
#ifdef OP8_MMU_GCC
VOID Op8MmuGccReport(ULONG *out);
#ifdef OP8_BOARD_OWNER
VOID Op8MmuPeerReport(ULONG *out);
VOID Op8GdsEdgeReport(ULONG *out);
#endif
#ifdef OP8_GMU_LOCAL
VOID Op8GmuLocalReport(ULONG *out);
#endif
#endif
#endif
#endif
#ifdef OP8_M1_PARENT
VOID Op8M1AssignedReport(ULONG *out);
#ifdef OP8_M1_LOCAL
VOID Op8M1LocalReport(ULONG *out);
#endif
#endif
#endif
#include "Op8SpmiParent.h"
#ifdef OP8_BCL_V5
#include "Op8SpmiV5.h"
#endif
/* 2026-12-14: Private observer API.
 * Only the resource owner calls ConnectLine after successful IRQ registration.
 * Disconnect before releasing any route. Stop is a passive PnP operation. */
/* 2026-12-14: One shared SPMI
 * parent. ConfirmBank requires an existing live subscription. */
BOOLEAN Op8BclBindAssigned(const OP8_SPMI_PARENT *parent,WDFDEVICE device,WDFINTERRUPT irq,
                           const Op8SpmiInventory *src,void *context,Op8BclReadByte read);
BOOLEAN Op8BclConfirmBank(ULONG64 generation,ULONG apid,ULONG ppid,ULONG enabled);
VOID Op8BclDispatch(ULONG64 generation,ULONG apid,ULONG ppid,ULONG pending);
BOOLEAN Op8BclPollBus(ULONG64 generation,void *context,Op8BclReadByte read);
VOID Op8BclDisconnect(ULONG64 generation);
VOID Op8BclRouteReport(ULONG *out);
VOID Op8BclReport(ULONG *out);
VOID Op8BclStop(VOID);
#endif
#if defined(OP8_BOARD_SUPPLY)
BOOLEAN Op8WorkerTransition(Op8Resources *state,Op8PowerCheck *check);
#endif
VOID Op8InspectSupply(Op8SupplyLease *lease,Op8ThermalRecord *thermal,OP8_POWER_REPORT *report);
