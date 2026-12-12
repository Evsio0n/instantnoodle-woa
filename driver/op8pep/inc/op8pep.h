/*
 * op8pep — our own PEP for the OnePlus 8 (SM8250 / Kona), written from scratch (2026-12-11).
 *
 * Layout follows the current qcpep (the SC8180X / QC8150 build the development phone runs).
 * qcpep's own source paths (from its assert strings) are mirrored here:
 *   Framework/PEP/src/PEP_Driver.c        DriverEntry, EvtDeviceAdd, EvtDevicePrepareHardware (qcpep 0x20DD2C / 0x214C18)
 *   Framework/PEP/src/PEP_Main.c          PoFxRegisterPluginEx and the notify entry points
 *   Framework/PEP/src/PEP_DState_Mgmt.c   DPM notifications (devices, components, F-states)
 *   Framework/PEP/src/PEP_Feature.c       Parameters registry ("features")
 *   Framework/PEP/src/PEP_Utilities.c     log ring and small helpers
 *   Framework/PEP/src/acpi/AcpiObject.c   IOCTL_ACPI_EVAL_METHOD_EX on our own PDO and the AeoB walker
 *   Framework/PEP/src/acpi/Acpi_DeviceData.c  PEP0.STND and the per-device methods (G0MD ...)
 *   Framework/PEP/8250/                   platform layer (Linux SM8250 values) — empty in stage 1
 *
 * Stage 1: register with PoFx, read PEP0 the way qcpep does, touch NO hardware, accept NO device,
 * no PPM handler (qcpep runs with EnableProcessorManagement=0 too), no ACPI handler (qcpep: NULL), no PPP/PMIC.
 * Unlike qcpep, nothing here calls KeBugCheckEx: every failure is logged and the step is skipped.
 */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <pepfx.h>
#include <acpiioct.h>

#define OP8PEP_TAG 'pp8O'

/* qcpep registers PEP_INFORMATION V2 (Size 32) and PEP_KERNEL_INFORMATION V2 (Size 0x58), Flags = 1
 * (as read from qcpep's registration call). The 26100 header only names V3, so the values are spelled out. */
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
    OP8EV_SMMU_PROBE        /* 12-11 run 10: Status = MMU0 open, A = MMU0 links << 32 | MMU1 links, B = MMU1 open */
};

/* ---- PEP_Feature.c ---- */
typedef struct _OP8PEP_FEATURES {
    ULONG AcceptDevices;   /* 0 = decline every device (stage 1). Later stages: 1 = accept STND devices. */
                           /* Stage 2: 1 = own \_SB.GPU0/MMU0/MMU1 (null owner); needs registry OwnDevices != 0 (default 1)
                            * AND PEP8.OP8A = 1, which only images that hide PEP0 carry (PEP_Driver.c, PepExtra.asl). */
    ULONG EvaluateStnd;    /* 1 = read PEP0.STND and its methods (default 1) */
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
NTSTATUS Op8ReadStnd(_In_ WDFDEVICE Device);

/* ---- PEP_Main.c ---- */
NTSTATUS Op8RegisterPlugin(VOID);
extern PEP_KERNEL_INFORMATION g_Op8Kernel;
extern volatile LONG g_Op8Registered;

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
