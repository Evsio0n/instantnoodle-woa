/* SPDX-License-Identifier: MIT
 *  Display boundaries only; AOSS residency is independent of display state.
 * Do not program sleep TCS from a screen notification. No register writes here.
 */
#include "op8pep.h"
#include "Op8Island.h"
#include "Op8Fabric.h"

static const GUID screenGuid={0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
static PVOID cookie;
static KMUTEX reader;
static volatile LONG dark;
static ULONG before[OP8_SLEEP_STATUS_WORDS];
static ULONG64 since;
typedef struct {
    ULONG version, sequence, valid, badSamples;
    ULONG64 window100ns;
    ULONG count[3], entries, exits;
    ULONG64 ticks19m2[3];
    NTSTATUS listener;
} OP8_RESIDENCY;
static OP8_RESIDENCY last;
/* Associate only the same display-off
 * interval with OS completions and firmware counters. Keep the two
 * sources independent and do not infer a failed boot from no samples. */
static ULONG64 beginLpi;
static ULONG beginTrip,beginArm;
static ULONG interval[12];
static ULONG64 Pair(const ULONG *a) { return a[0]|((ULONG64)a[1]<<32); }
static BOOLEAN Shape(const ULONG *v)
{
    return v[0]==1 && v[1]==1 && v[4]!=0 &&
        v[16]==0x64736f61 && v[24]==0x64737863 &&
        (v[32]==0x00726464 || v[32]==0x20726464);
}
static POWER_SETTING_CALLBACK Screen;
static NTSTATUS Screen(LPCGUID setting,PVOID value,ULONG bytes,PVOID context)
{
    UNREFERENCED_PARAMETER(setting); UNREFERENCED_PARAMETER(context);
    if (!value || bytes!=sizeof(ULONG) || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    ULONG state;
    RtlCopyMemory(&state,value,sizeof(state));
    if (state>2) return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&reader,Executive,KernelMode,FALSE,NULL);
    if (state==0 && !dark) {
        ULONG pon[16];
        Op8SleepStatus(before);
        Op8KeyReport(pon);
        beginArm=pon[7];beginTrip=pon[8];
        beginLpi=Op8LpiWakes();
        since=KeQueryInterruptTime();
        last.entries++;
        InterlockedExchange(&dark,1);
    } else if (state!=0 && dark) {
        InterlockedExchange(&dark,0);
        Op8LpiResumeBoundary();
        ULONG after[OP8_SLEEP_STATUS_WORDS];
        Op8SleepStatus(after);
        ULONG64 now=KeQueryInterruptTime();
        last.sequence++;last.exits++;last.valid=0;
        last.window100ns=now>=since?now-since:0;
        BOOLEAN valid=Shape(before)&&Shape(after)&&after[4]>before[4] &&
            last.window100ns!=0 && after[2]==before[2] && after[3]==before[3];
        for (ULONG i=0;i<3;i++) {
            ULONG pos=16+i*8;
            ULONG64 a=Pair(before+pos+6),b=Pair(after+pos+6);
            last.count[i]=after[pos+1]-before[pos+1];
            last.ticks19m2[i]=b-a;
            if (b<a || after[pos+1]<before[pos+1]) valid=FALSE;
        }
        if (valid) last.valid=1;
        else {
            last.badSamples++;
            RtlZeroMemory(last.count,sizeof(last.count));
            RtlZeroMemory(last.ticks19m2,sizeof(last.ticks19m2));
        }
        ULONG pon[16];
        Op8KeyReport(pon);
        ULONG64 n=Op8LpiWakes()-beginLpi;
        ULONG w[]={1,last.sequence,(ULONG)n,(ULONG)(n>>32),pon[7]-beginArm,
            pon[8]-beginTrip,last.valid,last.count[0],last.count[1],last.count[2],
            (ULONG)last.window100ns,(ULONG)(last.window100ns>>32)};
        RtlCopyMemory(interval,w,sizeof(w));
    }
    KeReleaseMutex(&reader,FALSE);
    Op8StorageChanged();
    return STATUS_SUCCESS;
}
VOID Op8ResidencyStart(WDFDEVICE dev)
{
    KeInitializeMutex(&reader,0);
    last.version=1;
    last.listener=PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev),
        &screenGuid,Screen,NULL,&cookie);
}
VOID Op8ResidencyStop(VOID)
{
    PVOID handle=InterlockedExchangePointer(&cookie,NULL);
    if (handle) PoUnregisterPowerSettingCallback(handle);
    InterlockedExchange(&dark,0);
}
BOOLEAN Op8DisplayDark(VOID)
{
    return InterlockedCompareExchange(&dark,0,0)!=0;
}
VOID Op8ResidencySave(WDFKEY key,const ULONG *sleep)
{
    UNREFERENCED_PARAMETER(sleep);
    OP8_RESIDENCY copy;
    if (!last.version) return;
    KeWaitForSingleObject(&reader,Executive,KernelMode,FALSE,NULL);
    ULONG window[12];
    copy=last;
    RtlCopyMemory(window,interval,sizeof(window));
    KeReleaseMutex(&reader,FALSE);
    if (window[0]) PutBinary(key,L"Status_LpiWindowV1",window,sizeof(window));
    PutBinary(key,L"Status_ResidencyV1",&copy,sizeof(copy));
}
