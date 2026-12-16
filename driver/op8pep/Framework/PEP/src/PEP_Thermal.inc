/* 2026-12-13: Register only after PoFx
 * accepts this permanent plugin. No MMIO, I/O or allocations inside callbacks. */
static KSPIN_LOCK g_ThermalLock;
static Op8Thermal g_Thermal;
static volatile LONG g_ThermalAttached;
static PVOID g_ThermalSubscription;
static CALLBACK_FUNCTION Op8ThermalMessage;
static VOID Op8ThermalMessage(PVOID context,PVOID stamp,PVOID packet)
{
    KIRQL irql;
    UNREFERENCED_PARAMETER(context);
    KeAcquireSpinLock(&g_ThermalLock,&irql);
    Op8ReceiveThermal(&g_Thermal,KeQueryInterruptTime(),(ULONG_PTR)stamp,(ULONG_PTR)packet);
    KeReleaseSpinLock(&g_ThermalLock,irql);
}
static VOID Op8StartThermal(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb=NULL;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || InterlockedCompareExchange(&g_ThermalAttached,1,0)!=0)return;
    RtlInitUnicodeString(&name,OP8_THERMAL_NAME);
    KeInitializeSpinLock(&g_ThermalLock);
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE|OBJ_PERMANENT,NULL,NULL);
#if defined(OP8_ADMISSION_ONLY)
    /* 2026-12-13: Open an existing source only. */
    if(!NT_SUCCESS(ExCreateCallback(&cb,&oa,FALSE,FALSE)))return;
#else
    if(!NT_SUCCESS(ExCreateCallback(&cb,&oa,TRUE,FALSE)))return;
#endif
    g_ThermalSubscription=ExRegisterCallback(cb,Op8ThermalMessage,NULL);
    ObDereferenceObject(cb);
    if(g_ThermalSubscription)InterlockedExchange(&g_ThermalAttached,2);
}
#if defined(OP8_KONA_SUPPLY)
static ULONG Op8BclLimits(VOID);
static ULONG64 BclNow(VOID);
#endif
static ULONG64 Op8AdmissionTime(VOID)
{
#if defined(OP8_KONA_SUPPLY)
    return BclNow();
#else
    return KeQueryInterruptTime();
#endif
}
static VOID ReadPhysicalInputs(Op8ThermalRecord *out)
{
    KIRQL irql;
    RtlZeroMemory(out,sizeof(*out));
    out->version=1;
    if(InterlockedCompareExchange(&g_ThermalAttached,0,0)==2){
        KeAcquireSpinLock(&g_ThermalLock,&irql);
        out->sensor=g_Thermal;
        out->demand=Op8DemandSnapshot();
        out->now=Op8AdmissionTime();
        out->veto=Op8ThermalVeto(&out->sensor,out->now);
        if(out->veto & Op8Late)g_Thermal.latched|=Op8Late;
        KeReleaseSpinLock(&g_ThermalLock,irql);
    }else{
        out->now=Op8AdmissionTime();
        out->demand=Op8DemandSnapshot();
        out->veto=Op8NoSample;
    }
#if defined(OP8_KONA_SUPPLY)
    out->veto|=Op8BclLimits();
#endif
}
static VOID ReadThermalInputs(Op8ThermalRecord *out)
{
    ReadPhysicalInputs(out);
    if(!Op8DescribeDemand(out->demand).complete)out->veto|=Op8Incomplete;
#ifdef OP8_BOARD_OWNER
    if(Op8ResetEpoch()&1)out->veto|=Op8OwnershipLost;
#endif
    if(!g_Op8Registered || !g_Op8Features.AcceptDevices)out->veto|=Op8NotExclusive;
}
VOID Op8ThermalSnapshot(Op8ThermalRecord *out)
{
    ReadThermalInputs(out);
    /* No verified per-client power budget on this board yet. */
    out->veto|=Op8NoBudget;
}

/* 2026-12-13: Use the actual transaction
 * admission path for diagnostics. No device has supplied a trusted budget
 * or board backend. A status request must never execute a resource vote. */
#ifdef _KERNEL_MODE
#include "../../../inc/Op8Supply.h"
#else
#include "Op8Supply.h"
#endif
typedef struct {
    Op8ThermalRecord *out;
    const Op8SupplyView *view;
    ULONG veto;
} Op8AdmissionContext;
static int Op8SampleAdmission(void *context,Op8PowerSample *sample)
{
    ULONG64 before=Op8SmmcState();
    Op8AdmissionContext *input=(Op8AdmissionContext *)context;
    ReadThermalInputs(&sample->thermal);
    if(input->view)sample->budget=input->view->budget;
    if(!input->view || !sample->budget.verified)sample->thermal.veto|=Op8NoBudget;
    sample->thermal.veto|=input->veto;
    /* 2026-12-13: A match may only remove
     * this veto. Budget, registration, temperature and backend still apply. */
    if((ULONG)InterlockedCompareExchange(&g_Op8GpuSchema,0,0)!=OP8_GPU_SCHEMA_VALID)
        sample->thermal.veto|=Op8Incomplete;
    sample->registration=Op8SmmcState();
    sample->exclusive=g_Op8Registered && g_Op8Features.AcceptDevices;
    if(before!=sample->registration)sample->thermal.veto|=Op8NotExclusive;
    *input->out=sample->thermal;
    return 1;
}
/* 2026-12-14: A production provider must
 * be linked into this binary and own its resource lifetime. Builds without
 * one retain both NoBackend and NoBudget; the VM never gets an exception. */
#if defined(OP8_BOARD_SUPPLY)
#if !defined(OP8_NATIVE_QCOM2519) || defined(OP8_ADMISSION_ONLY)
#error A board supply requires the native exclusive driver
#endif
#if defined(OP8_KONA_SUPPLY)
#include "PEP_Kona.inc"
#else
extern const Op8SupplyPort *Op8BoardSupply(VOID);
#endif
#endif
#ifdef OP8_BOOT_RESERVATION
#include "PEP_BcmStartup.inc"
#endif
VOID Op8BeginSupply(Op8SupplyLease *lease)
{
    const Op8SupplyPort *port=NULL;
#if defined(OP8_BOARD_SUPPLY)
    if(KeGetCurrentIrql()<=APC_LEVEL && g_Op8Registered && !g_Op8KernelMissing &&
       g_Op8Features.AcceptDevices && Op8SmmcState()==0x100000002ULL &&
       g_Op8GpuSchema==OP8_GPU_SCHEMA_VALID)port=Op8BoardSupply();
#endif
    (void)Op8OpenSupply(lease,port);
}
VOID Op8InspectSupply(Op8SupplyLease *lease,Op8ThermalRecord *thermal,OP8_POWER_REPORT *report)
{
    Op8PowerCheck check={0};
    Op8Resources unbound={0};
    Op8SupplyView view={0};
    ULONG fail=Op8SupplyObserve(lease,&view);
#if defined(OP8_BOARD_SUPPLY)
    /* 2026-12-14: Repeat callback and
     * provider identity checks after observing the current lifetime. */
    if(!fail && (g_Op8KernelMissing || lease->port!=Op8BoardSupply()))
        fail=Op8OwnershipLost;
#endif
    Op8AdmissionContext ctx={thermal,fail?NULL:&view,fail&~Op8NoBackend};
    (void)Op8InspectPower(fail?&unbound:&view.state,fail?NULL:&lease->bound.io,
                          Op8SampleAdmission,&ctx,&check);
    report->demand=check.demand;
    report->registration=check.registration;
    report->stamp=thermal->sensor.stamp;
    report->version=1;
    report->veto=check.veto;
    report->requested=check.clients;
    report->required=check.required;
}

#ifdef OP8_DESKTOP_BCM_LINK
/* 2026-12-14: No transition or MMIO. Read the
 * original physical inputs and validate both MMUs and the prospective GPU
 * cost under the SAME live lease. A missing source is still a veto. */
VOID Op8InspectBcmStart(Op8SupplyLease *lease,Op8ThermalRecord *thermal,OP8_POWER_REPORT *report)
{
    ULONG64 gate=Op8SmmcState();
    Op8SupplyView view={0};
#ifdef OP8_BOOT_RESERVATION
    ULONG fail=StartupObserve(lease,&view);
#else
    ULONG fail=Op8SupplyObserve(lease,&view);
#endif
    Op8PowerSample sample={0};
    ReadPhysicalInputs(&sample.thermal);
    sample.registration=Op8SmmcState();
    sample.exclusive=g_Op8Registered==1 && g_Op8Features.AcceptDevices==1;
    sample.thermal.veto|=fail;
#ifdef OP8_BOOT_RESERVATION
    if(fail || lease->bound.io.read || lease->bound.io.apply)
#else
    if(fail || !lease->bound.io.read || !lease->bound.io.apply)
#endif
        sample.thermal.veto|=Op8NoBackend;
    if(!fail)sample.budget=view.budget;
    if(gate!=sample.registration || g_Op8KernelMissing ||
       g_Op8GpuSchema!=OP8_GPU_SCHEMA_VALID || !g_Op8DefaultDevice ||
       g_Op8Own[0].Registered || g_Op8Own[0].Registrations ||
       g_Op8Own[1].Registered!=1 || g_Op8Own[2].Registered!=1 ||
       KeGetCurrentIrql()!=PASSIVE_LEVEL)
        sample.thermal.veto|=Op8OwnershipLost;
    Op8PowerCheck check={0};
    check.demand=sample.thermal.demand;
    check.clients=Op8DescribeDemand(check.demand).clients;
    check.required=Op8Graphics|Op8AppsMmu|Op8GpuMmu;
    check.registration=sample.registration;
    check.budgetEpoch=sample.budget.epoch;
    Op8CheckBcmStart(&sample,&check);
    *thermal=sample.thermal;
    *report=(OP8_POWER_REPORT){check.demand,check.registration,thermal->sensor.stamp,
                               1,check.veto,check.clients,check.required};
}
#endif
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal,OP8_POWER_REPORT *report)
{
    Op8SupplyLease lease={0};
    Op8BeginSupply(&lease);
    Op8InspectSupply(&lease,thermal,report);
    Op8CloseSupply(&lease);
}

#if defined(OP8_BOARD_SUPPLY)
/* 2026-12-14: Internal worker only.
 * No IOCTL, registry or PoFx callback directly invokes resource writes. */
typedef struct {
    const Op8SupplyPort *port;
    ULONG64 demand;
} Op8WorkerAdmission;
static int Op8ReadWorkerAdmission(void *source,const Op8SupplyView *view,Op8PowerSample *out)
{
    const Op8WorkerAdmission *owner=(const Op8WorkerAdmission *)source;
    Op8ThermalRecord thermal={0};
    Op8AdmissionContext ctx={&thermal,view,0};
    if(!Op8SampleAdmission(&ctx,out))return 0;
    if(g_Op8KernelMissing || owner->port!=Op8BoardSupply())out->thermal.veto|=Op8OwnershipLost;
    if(owner->demand!=out->thermal.demand)out->thermal.veto|=Op8DemandMoved;
    return 1;
}
static volatile LONG g_Op8WorkerBusy;
static BOOLEAN Op8WorkerAt(Op8Resources *state,ULONG64 expected,Op8PowerCheck *check)
{
    if(!check)return FALSE;
#if defined(OP8_KONA_SUPPLY)
    if(state!=&g_Kona.state){
        *check=(Op8PowerCheck){0};
        check->veto=Op8StateFault;
        return FALSE;
    }
#endif
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !g_Op8Registered ||
       !g_Op8Features.AcceptDevices || g_Op8KernelMissing ||
       Op8SmmcState()!=0x100000002ULL || g_Op8GpuSchema!=OP8_GPU_SCHEMA_VALID){
        *check=(Op8PowerCheck){0};
        check->veto=Op8NotExclusive;
        return FALSE;
    }
    if(InterlockedCompareExchange(&g_Op8WorkerBusy,1,0)!=0){
        *check=(Op8PowerCheck){0};
        check->veto=Op8NotExclusive;
        return FALSE;
    }
    Op8WorkerAdmission owner={0};
    owner.demand=expected;
    if(expected!=Op8DemandSnapshot()){
        *check=(Op8PowerCheck){0};
        check->veto=Op8DemandMoved;
        InterlockedExchange(&g_Op8WorkerBusy,0);
        return FALSE;
    }
    owner.port=Op8BoardSupply();
    BOOLEAN success=(BOOLEAN)Op8TransitionSupply(state,owner.port,Op8ReadWorkerAdmission,&owner,check);
#ifdef OP8_KONA_PLATFORM
    if(BclAtomic(&platform.frozen)){
        check->veto|=Op8NoBudget|Op8StateFault;
        success=FALSE;
    }
#endif
    InterlockedExchange(&g_Op8WorkerBusy,0);
    return success;
}
BOOLEAN Op8WorkerTransition(Op8Resources *state,Op8PowerCheck *check)
{
    return Op8WorkerAt(state,Op8DemandSnapshot(),check);
}
#ifdef OP8_POFX_KONA_WORKER
BOOLEAN Op8RunQueuedKona(ULONG64 expected,Op8PowerCheck *check)
{
    return Op8WorkerAt(&g_Kona.state,expected,check);
}
#endif
#endif

#if defined(OP8_KONA_SUPPLY)
BOOLEAN Op8RunKonaWorker(Op8PowerCheck *check)
{
    return Op8WorkerTransition(&g_Kona.state,check);
}
#endif
