/* SPDX-License-Identifier: MIT */
/*
 * op8pep: platform extension plug-in (PEP) for Windows on the OnePlus 8 (Qualcomm SM8250).
 *
 * This header declares what the source files share. Each section belongs to the file it names; the comment at the top
 * of that file explains how it works.
 *
 * "qcpep" below is Qualcomm's PEP driver for a related chip. op8pep answers the same drivers (qcdx for the GPU and
 * display, qcsmmu for the SMMUs), so where its behaviour had to match, the comment says so.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <pepfx.h>
#include <acpiioct.h>
#include "Op8Resources.h"
#include "Op8Demand.h"
#include "Op8Thermal.h"
#include "Op8PowerGate.h"
#include "Op8Display.h"

#define OP8PEP_TAG 'pp8O'

#define OP8_OWN_DEVICES    3  /* \_SB.GPU0, \_SB.MMU0, \_SB.MMU1 */
#define OP8_MAX_COMPONENTS 16 /* per device; GPU0 has the most, 12 */

/* ---- PEP_Utilities.c: in-memory event log, saved as Status_Log ---- */

#define OP8LOG_ENTRIES 256
typedef struct _OP8LOG_ENTRY {
    ULONG64 Time; /* KeQueryInterruptTime */
    ULONG Code;   /* OP8EV_* */
    ULONG Status;
    ULONG64 A, B;
} OP8LOG_ENTRY;

typedef struct _OP8LOG {
    volatile LONG Next;
    OP8LOG_ENTRY Entry[OP8LOG_ENTRIES];
} OP8LOG;

extern OP8LOG g_Op8Log;
VOID Op8Log(ULONG Code, NTSTATUS Status, ULONG64 A, ULONG64 B);

/* Event numbers are stored in saved logs: append only. */
enum {
    OP8EV_DRIVER_ENTRY = 1,
    OP8EV_DEVICE_ADD,
    OP8EV_PEPH,       /* PEP0.PEPH was evaluated; A = bytes */
    OP8EV_PREPARE_HW, /* A = resource count at entry; A = 1 at exit */
    OP8EV_STND,       /* A = methods listed, B = devices found */
    OP8EV_STND_METHOD,
    OP8EV_STND_DEVICE,
    OP8EV_REGISTER,
    OP8EV_KERNEL_INFO, /* A = mask of callbacks PoFx did not fill in */
    OP8EV_DPM_PREPARE,
    OP8EV_DPM_REGISTER,
    OP8EV_DPM_OTHER,
    OP8EV_FEATURE, /* A = OwnDevices, B = EvaluateStnd */
    OP8EV_STATUS_SAVED,
    OP8EV_WD,             /* A = WdSkip reason (0 = joined), B = WDT_EN or the op8wd owner */
    OP8EV_GATE,           /* Status = evaluation of OP8A, A = its value, B = OwnDevices | 0x100 when OP8A is absent */
    OP8EV_DPM_ABANDON,    /* A = device index */
    OP8EV_DPM_UNREGISTER, /* A = device index */
    OP8EV_DPM_PERF_REGISTER, /* A = index << 32 | component, B = flags << 32 | set count */
    OP8EV_DPM_POWER_CONTROL, /* A = index << 32 | GUID Data1, B = in size << 32 | out size; Status = the answer */
    OP8EV_DPM_CRASHDUMP,     /* A = device index */
    OP8EV_SMMU_PROBE,        /* A = MMU0 links << 32 | MMU1 links */
    OP8EV_INTERFACE_WATCH,
    OP8EV_INTERFACE_ARRIVAL,
    OP8EV_INTERFACE_REMOVAL,
    OP8EV_INTERFACE_LIST,
    OP8EV_SMMC_PUBLISH,
    OP8EV_SMMC_QUERY,
    OP8EV_SMMC_REGISTER,
    OP8EV_PEP_ORDER, /* A = all links << 32 | active links, B = Op8FirstLinkState */
    OP8EV_OPEN_SEEN,
    OP8EV_SMMC_SEEN,
    OP8EV_BCM_SEEN,
    OP8EV_BCM_QUERY,
    OP8EV_BCM_COUNT,
    OP8EV_BCM_FILL,
    OP8EV_BCM_TRANSITION,
    OP8EV_PRIVATE_LINK,
    OP8EV_BCM_PUBLISH,
    OP8EV_EXT_SOURCE,  /* A = index << 56 | clock << 48 | corner << 32 | Hz,
                          B = 2D << 48 | N << 32 | M << 16 | divider << 8 | source; Status = the answer.
                          Bad buffer: A = index << 56 | 0xFFFF << 32, B = in size << 32 | out size */
    OP8EV_GMU_PREPARE, /* Status = record state, A = CBCR before << 32 | after, B = RCG CFG before << 32 | after */
    OP8EV_CPU_PPM,     /* Status = evaluation of OPPM, A = its value << 32 | table check, B = mode */
    OP8EV_ROT_PREPARE, /* Status = record state, A = rotator RCG CFG before << 32 | after, B = SF AXI CBCR likewise */
    OP8EV_RPMH         /* Status = record state, A = RSC check << 32 | vote result, B = corner sent */
};

/* ---- PEP_Feature.c: registry parameters and status values ---- */

typedef struct _OP8PEP_FEATURES {
    ULONG AcceptDevices; /* 1 = own GPU0, MMU0 and MMU1; decided by Op8ApplyAcpiGate, 0 until then */
    ULONG EvaluateStnd;  /* 1 = read PEP0.STND and its methods; owning devices needs it */
    ULONG GmuPrepare;    /* 1 = may switch the GMU clock on for GPU0, 0 = only record its state */
    ULONG RotPrepare;    /* 1 = may switch the rotator clocks on for GPU0, 0 = only record their state */
    ULONG RpmhVote;      /* 1 = hold the MMCX rail with a vote of our own */
    ULONG DpClocks;
    ULONG SmmuVotes,FabricVotes,DynamicBcm,EmbeddedGovernor,DirectAhit,SleepTcs,NativeGpu,TcuRetention,UfsPoFx,DisplayRate,VideoRate,DisplayBcm,DmaGuard,WakeGuard,RetainedLpi,MediaBcm,GpuEnvelope,SmmuBcm,DspIdle,ExitFence,VoicePath,RootSets,UfsBranch;
} OP8PEP_FEATURES;

extern OP8PEP_FEATURES g_Op8Features;
VOID Op8ReadFeatures(_In_ WDFDRIVER Driver);
VOID Op8ApplyAcpiGate(_In_ WDFDEVICE Device);
VOID Op8SaveStatus(_In_ WDFDRIVER Driver);
VOID PutBinary(WDFKEY Key, PCWSTR Name, const VOID *Data, ULONG Bytes);

/* ---- PEP_Driver.c ---- */

extern WDFDRIVER g_Driver;
extern PVOID volatile g_Op8PublishedDevice; /* the device once its PEP interface is enabled, else NULL */

/* ---- PEP_Links.c: the device interfaces qcdx and qcsmmu look for ---- */

typedef struct {
    PWSTR allocation;
    UNICODE_STRING name;
} OP8_EXISTING_LINK;

typedef struct {
    volatile LONG Prepared;
    OP8_EXISTING_LINK Existing; /* Op8PepInterface */
    OP8_EXISTING_LINK BcmLink;  /* Op8BcmClass */
} OP8_PEP_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OP8_PEP_CONTEXT, Op8PepContext)
extern const GUID Op8PepInterface;
NTSTATUS Op8ClaimLink(OP8_EXISTING_LINK *state, const GUID *type, PDEVICE_OBJECT pdo, BOOLEAN authorized,
                      BOOLEAN probeOnly);
NTSTATUS Op8DropLink(OP8_EXISTING_LINK *state, BOOLEAN removed);

/* ---- PEP_Monitor.c: thread that saves the status and watches device interfaces ---- */

#define OP8_SMMU_MAX       48
#define OP8_SMMU_NOT_TRIED 0x7FFFFFFF
typedef struct _OP8_SMMU_PROBE {
    ULONG Ms;           /* KeQueryInterruptTime / 10000 */
    LONG ListStatus[2]; /* IoGetDeviceInterfaces for MMU0, MMU1 (enabled interfaces only) */
    ULONG Links[2];     /* symbolic links returned */
    LONG OpenStatus[2]; /* always OP8_SMMU_NOT_TRIED: the links are listed, not opened */
} OP8_SMMU_PROBE;

typedef struct _OP8_SMMU_PROBES {
    volatile LONG Count;
    OP8_SMMU_PROBE Probe[OP8_SMMU_MAX];
    WCHAR Link[2][96]; /* first symbolic link seen per SMMU */
} OP8_SMMU_PROBES;

extern OP8_SMMU_PROBES g_Op8Smmu;
VOID Op8ProbeSmmu(VOID);
KSTART_ROUTINE Op8MonitorThread;

/* ---- PEP_Wd.c: keeps the SoC watchdog fed when the firmware left it on ---- */

VOID Op8WdJoin(_In_ WDFDRIVER Driver);

/* ---- Acpi_Object.c: method evaluation and a bounds-checked walk over the result ---- */

#define OP8_ACPI_OUT_BYTES 0x20000 /* large enough for STND and every method it lists */
typedef struct _OP8_ARGS {
    const UCHAR *Cur, *End;
} OP8_ARGS;

NTSTATUS Op8AcpiEvaluate(_In_ WDFDEVICE Device, _In_ ULONG NameSeg, _Out_writes_bytes_(OutBytes) PVOID Out,
                         _In_ ULONG OutBytes, _Out_ PULONG Returned);
NTSTATUS Op8ArgsBegin(_In_reads_bytes_(Bytes) const VOID *Out, _In_ ULONG Bytes, _Out_ OP8_ARGS *It,
                      _Out_ PULONG Count);
NTSTATUS Op8ArgsInPackage(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Package, _Out_ OP8_ARGS *It);
const ACPI_METHOD_ARGUMENT UNALIGNED *Op8ArgsNext(_Inout_ OP8_ARGS *It);
BOOLEAN Op8ArgIsString(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Arg, _In_z_ const char *Text);

/* ---- Acpi_DeviceData.c, Acpi_GpuStates.c: PEP0.STND and the 12 GPU0 component methods ---- */

#define OP8_MAX_STND 64
typedef struct _OP8_STND_DEVICE {
    ULONG Method;     /* name of the method that was evaluated */
    ULONG Components; /* number of COMPONENT packages */
    WCHAR Path[48];   /* "\_SB.GPU0" */
} OP8_STND_DEVICE;

typedef struct _OP8_STND {
    ULONG Listed;    /* entries STND returned */
    ULONG Evaluated; /* methods that returned something */
    ULONG Devices;
    OP8_STND_DEVICE Device[OP8_MAX_STND];
} OP8_STND;

extern OP8_STND g_Op8Stnd;
NTSTATUS Op8ReadStnd(_In_ WDFDEVICE Device);

/* Bit n = the definition of GPU0 component n is the expected one; bit 31 = the STND list itself is not. */
#define OP8_GPU_SCHEMA_VALID 0xfffu
extern volatile LONG g_Op8GpuSchema;

#define OP8_PSTATE_NONE     4095u /* "no state", the value qcpep uses */
#define OP8_GPU_PSTATE_SETS 8
typedef struct _OP8_GPU_PSTATE_SET {
    USHORT States;  /* number of PSTATE entries, numbered 0..States-1 */
    USHORT Init;    /* INIT_PSTATE or OP8_PSTATE_NONE */
    USHORT Prepare; /* PREPARE_PSTATE if it needs no ACPI action, else OP8_PSTATE_NONE */
    USHORT Reserved;
} OP8_GPU_PSTATE_SET;

typedef struct _OP8_GPU_PSTATE {
    ULONG Sets;
    OP8_GPU_PSTATE_SET Set[OP8_GPU_PSTATE_SETS];
} OP8_GPU_PSTATE;

extern OP8_GPU_PSTATE g_Op8GpuPstate[12];
extern volatile LONG g_Op8GpuPstateReady; /* 1 once all 12 components were recorded */
ULONG GpuIndex(ULONG method);
BOOLEAN GpuDefinition(ULONG index, OP8_ARGS top);
BOOLEAN GpuPstateRecord(ULONG index, OP8_ARGS top, OP8_GPU_PSTATE *out);

/* ---- PEP_Main.c: registration with PoFx ---- */

/* Version 2 of the PEP_INFORMATION pair, as qcpep registers. The 26100 header only names version 3. */
#define OP8PEP_INFORMATION_VERSION        2
#define OP8PEP_INFORMATION_SIZE           32
#define OP8PEP_KERNEL_INFORMATION_VERSION 2
#define OP8PEP_KERNEL_INFORMATION_SIZE    0x58
extern PEP_KERNEL_INFORMATION g_Op8Kernel;
extern volatile LONG g_Op8Registered;
extern volatile LONG g_Op8KernelMissing; /* mask of kernel callbacks that are NULL; 0 = usable */
NTSTATUS Op8RegisterPlugin(VOID);

/* ---- PEP_DState_Mgmt.c: device power management notifications ---- */

typedef struct _OP8_DPM_STATS {
    volatile LONG Prepare, PrepareAccepted, Register, RegisterAccepted, Other;
    volatile LONG ByCode[0x30];
} OP8_DPM_STATS;

extern OP8_DPM_STATS g_Op8Dpm;

/* Device ids PoFx offered. Kind: 1 = PREPARE, 3 = REGISTER; | 0x100 = one of our devices; REGISTER also | components
 * << 16. */
#define OP8_IDS_MAX   64
#define OP8_IDS_CHARS 120
typedef struct _OP8_IDS {
    volatile LONG Count;
    struct {
        ULONG Kind;
        ULONG Bytes;
        WCHAR Text[OP8_IDS_CHARS];
    } Entry[OP8_IDS_MAX];
} OP8_IDS;

extern OP8_IDS g_Op8Ids;
BOOLEAN Op8AcceptDeviceNotification(_In_ ULONG Notification, _In_ PVOID Data);

/* ---- PEP_Owner.c: the devices op8pep owns, their handles and the idle state each component is in ---- */

#define OP8_OWN_MAGIC 'nwO8'
typedef struct _OP8_OWNED {
    ULONG Magic; /* OP8_OWN_MAGIC once registered */
    ULONG Index;
    POHANDLE KernelHandle;
    ULONG Components;
    volatile LONG Registered, Registrations, Unhandled, PowerControls;
    volatile LONG DState; /* last DEVICE_POWER_STATE: D | 0x100 complete | 0x200 system transition */
    volatile LONG FState[OP8_MAX_COMPONENTS];   /* filled in from the demand word when the status is saved */
    volatile LONG PerfSets[OP8_MAX_COMPONENTS]; /* performance state sets registered per component */
    volatile LONG PerfLast[OP8_MAX_COMPONENTS];
    GUID PowerControlGuid[8];   /* first power control requests, in order */
    volatile LONG ByCode[0x30]; /* notifications for this device */
} OP8_OWNED;

extern OP8_OWNED g_Op8Own[OP8_OWN_DEVICES];
extern volatile LONG64 g_Lifetime[OP8_OWN_DEVICES];
PEPHANDLE ReserveOwner(ULONG Index);
VOID PublishOwner(OP8_OWNED *Owner, PEPHANDLE Handle);
OP8_OWNED *Op8Own(PEPHANDLE Handle);
VOID CloseOwner(OP8_OWNED *Owner);
VOID ReleaseOwner(OP8_OWNED *Owner);
VOID SetDemandOwner(ULONG index, BOOLEAN live);
BOOLEAN RecordDemand(OP8_OWNED *owner, ULONG component, ULONG idle);
ULONG64 Op8DemandSnapshot(VOID);

/* ---- PEP_IdleWork.c: F-state changes, completed from the PoFx worker ---- */

typedef struct {
    ULONG version, queued, completed, retired, depth, maximum, running, empty;
    ULONG up, down, synchronous, superseded, observed, denied, veto, stopping;
} OP8_WORK_STATS;

extern OP8_WORK_STATS g_Op8WorkStats;
VOID Op8InitIdleQueue(VOID);
VOID Op8StopIdleQueue(VOID);
VOID Op8ReadIdleQueue(OP8_WORK_STATS *out);
BOOLEAN Op8HoldIdle(OP8_OWNED *o, PPEP_NOTIFY_COMPONENT_IDLE_STATE p);
BOOLEAN Op8RunIdle(PPEP_WORK work);

/* ---- PEP_Perf.c: component performance states ---- */

#define OP8_MAX_SETS 8
typedef struct {
    PEP_PERF_STATE_TYPE Type;
    ULONG64 Minimum, Maximum;
    ULONG64 Requested;
} OP8_PERF_SET;

typedef struct {
    volatile LONG Busy; /* taken with an interlocked exchange; a second caller is refused, never waits */
    ULONG Count;
    ULONG RequestedMask;
    BOOLEAN Defaults; /* the sets are the GRAPHICS ones whose default states need no hardware action */
    OP8_PERF_SET Sets[OP8_MAX_SETS];
} OP8_PERF_COMPONENT;

extern OP8_PERF_COMPONENT g_Perf[OP8_OWN_DEVICES][OP8_MAX_COMPONENTS];
BOOLEAN RegisterPerf(OP8_OWNED *Owner, PPEP_REGISTER_COMPONENT_PERF_STATES Registration);
NTSTATUS CapturePerf(OP8_OWNED *Owner, PPEP_REQUEST_COMPONENT_PERF_STATE Request, BOOLEAN *empty);
BOOLEAN Op8QueryCurrentPerf(OP8_OWNED *Owner, PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE Query);

/* ---- PEP_DisplayRequest.c: what qcdx asks for on the display components (recorded, not applied) ---- */

typedef struct {
    PEPHANDLE handle;
    DisplayPerf perf;
    BOOLEAN registered;
} DisplayBridge;

extern DisplayBridge g_DisplaySlot[12];
extern volatile LONG64 g_DisplayRequest[12];
BOOLEAN Op8DisplayRegister(DisplayBridge *, OP8_OWNED *, const PEP_REGISTER_COMPONENT_PERF_STATES *);
BOOLEAN Op8DisplayRequest(DisplayBridge *, OP8_OWNED *, const PEP_REQUEST_COMPONENT_PERF_STATE *);
VOID DisplayPublish(ULONG c);
VOID Op8ReadDisplayDemand(ULONG64 *out);

/* ---- PEP_ExtSource.c: qcdx's display clock source requests ---- */

#define OP8_EXT_STATUS_WORDS (12 + 8 + 23 * 16) /* Status_ExtSourceV1 */
BOOLEAN Op8ExtIsRequest(const GUID *Code);
VOID Op8ExtSource(OP8_OWNED *o, PPEP_POWER_CONTROL_REQUEST p);
VOID Op8ReadExtSource(ULONG *Out);

/* ---- PEP_GmuPrepare.c: the GPU management unit's clock ---- */

#define OP8_GMU_STATUS_WORDS 16 /* Status_GmuPrepareV1 */
VOID Op8GmuPrepare(VOID);
VOID Op8GmuPrepareStatus(ULONG *Out);

/* ---- PEP_RotPrepare.c: the display rotator's clocks ---- */

#define OP8_ROT_STATUS_WORDS 16 /* Status_RotPrepareV1 */
VOID Op8RotPrepare(VOID);
VOID Op8RotPrepareStatus(ULONG *Out);

/* ---- PEP_Rpmh.c: the vote for the display and video rail ---- */

#define OP8_RPMH_STATUS_WORDS 12 /* Status_RpmhV1 */
VOID Op8RpmhStart(WDFCMRESLIST raw,WDFCMRESLIST tr);
BOOLEAN Op8NeedsOwnership(VOID); /* PEP_Feature.c */
BOOLEAN Op8DropOwnership(VOID);
BOOLEAN Op8GivesClocksUp(VOID);
VOID Op8RpmhStatus(ULONG *Out);

/* ---- PEP_CpuPpm.c: processor performance states ---- */

#define OP8_CPU_STATUS_WORDS (32 + 3 * 32 + 28) /* Status_CpuPpmV1 */
PEPCALLBACKNOTIFYPPM Op8CpuPpmNotify;
VOID Op8CpuGate(WDFDEVICE Device);
ULONG Op8CpuPpmMode(VOID);
BOOLEAN Op8CpuPpmDpm(ULONG Notification, PVOID Data, BOOLEAN *Result);
BOOLEAN Op8CpuPpmWork(PPEP_WORK Work, BOOLEAN *More);
VOID Op8CpuPpmStatus(ULONG *Out);

/* ---- PEP_SleepStats.c: the always-on subsystem's count of deep sleeps ---- */

#define OP8_SLEEP_STATUS_WORDS 40 /* Status_SleepV1 */
VOID Op8SleepStatus(ULONG *Out);
VOID Op8SleepSave(WDFDRIVER Driver);

/* ---- PEP_ResourceInterface.c, Acpi_SmmuResources.c: the interface qcsmmu registers its resources through ---- */

#define OP8_SMMC_BYTES    618            /* size of the SMMU resource description */
#define OP8_SMMC_WAITING  0x100000001ULL /* Op8SmmcState: first opening, no description yet */
#define OP8_SMMC_ACCEPTED 0x100000002ULL /* Op8SmmcState: the description was accepted */
ULONG64 Op8SmmcState(VOID);
BOOLEAN Op8SmmcBegin(VOID);
VOID Op8SmmcEnd(VOID);
NTSTATUS Op8ValidateSmmc(const VOID *Data, ULONG Length);
NTSTATUS Op8AddResourceInterface(WDFDEVICE Device);
NTSTATUS Op8TraceInit(PWDFDEVICE_INIT init);

/* ---- PEP_Bcm.c: the bandwidth table qcdx hands to the GMU ---- */

typedef struct {
    ULONG64 tick, demand, registration;
    ULONG path, count, hash, status;
    ULONG veto, thermal, requested, flags;
    ULONG postVeto, postFlags;
} OP8_FILL_DECISION;

typedef struct {
    ULONG version, bytes, count, dropped;
    OP8_FILL_DECISION records[8]; /* the first eight calls that could be recorded */
} OP8_FILL_HISTORY;

extern const GUID Op8BcmClass;
NTSTATUS Op8AddBcmInterface(WDFDEVICE device);
BOOLEAN Op8FillHistory(OP8_FILL_HISTORY *out);

/* ---- PEP_Thermal.c, PEP_GccReport.c: diagnostic reports, nothing in the driver depends on them ---- */

typedef struct {
    ULONG64 demand, registration, stamp;
    ULONG version, veto, requested, required;
} OP8_POWER_REPORT;

VOID Op8StartThermal(VOID);
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal, OP8_POWER_REPORT *report);
VOID Op8GccPrepare(WDFCMRESLIST raw, WDFCMRESLIST tr);
VOID Op8GccStop(VOID);
VOID Op8GccRun(ULONG64 queued, const OP8_POWER_REPORT *report);
VOID Op8GccNow(const OP8_POWER_REPORT *report, ULONG *out);
VOID Op8GccStatus(ULONG *out);

/* Records written to the registry: their layout is fixed. */
C_ASSERT(sizeof(OP8_WORK_STATS) == 64);
C_ASSERT(sizeof(Op8Demand) == 64);
C_ASSERT(sizeof(Op8ThermalRecord) == 56);
C_ASSERT(sizeof(OP8_POWER_REPORT) == 40);
C_ASSERT(sizeof(OP8_FILL_DECISION) == 64);
C_ASSERT(sizeof(OP8_FILL_HISTORY) == 528);
