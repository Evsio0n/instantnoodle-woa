/* SPDX-License-Identifier: MIT
 *  Use actual
 * HFI indices from the current owner's programmed table, not XNU indices.
 * A successful decision gives the caller one command to enqueue. Only
 * matching ACK + observed frequency retires it. Failed epochs cannot retry.
 */
#include "op8pep.h"
#include "Op8Island.h"
#include "Op8Fabric.h"
#include "Op8GmuVote.h"
#include "Op8MmuGate.h"
static KMUTEX policy;
static PVOID volatile scheduler;
static KEVENT drainRequest,drained;
static ULONG online,pendingDrains;
#define REQUIRED_D0 (GateBoth | GMU_PEP_D0)
BOOLEAN Op8BcmHold(ULONG64);
VOID Op8BcmDrop(VOID);
ULONG64 Op8MatchBcm(const OP8_GMU_CONFIG *,OP8_GMU_OPP *,ULONG *);
ULONG64 Op8BcmEpoch(VOID);
static BOOLEAN Caller(VOID)
{
    PVOID owner=InterlockedCompareExchangePointer(&scheduler,NULL,NULL);
    return owner==KeGetCurrentThread();
}
static BOOLEAN Confirm(const ULONG *p,const ULONG *ack,ULONG id,ULONG count)
{
    return (p[0]&0xfffffu)==(id|(count<<8)) && (ack[0]&0xfffffu)==(0x10300u|id) &&
        ack[1]==p[0] && ack[2]==0;
}
static struct {
    OP8_GMU_CONFIG cfg;
    OP8_GMU_OPP table[4];
    ULONG count;
    ULONG row,requested,header,seq,up,down,committed,failed;
    ULONG64 sent,boost,lastEpoch,bcmEpoch,releaseAt;
    BOOLEAN active,blocked;
} gmu;
static VOID Enter(VOID) { KeWaitForSingleObject(&policy,Executive,KernelMode,FALSE,NULL); }
static VOID Leave(VOID) { KeReleaseMutex(&policy,FALSE); }
static NTSTATUS Block(VOID)
{
    gmu.blocked=TRUE;gmu.failed++;
    return STATUS_DEVICE_HARDWARE_ERROR;
}
static NTSTATUS Start(PVOID ctx,const OP8_GMU_CONFIG *cfg)
{
    /* No raw HFI writes on a native boot. */
    if (!Op8CooperativeHfi()) return STATUS_NOT_SUPPORTED;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !cfg || !cfg->epoch || !cfg->governorDisabled ||
        !cfg->ackChannelExclusive || !cfg->boardKnown || cfg->speedBin ||
        (cfg->ddrType!=7 && cfg->ddrType!=8)) return STATUS_INVALID_PARAMETER;
    if (!Caller() || cfg->lastSequence>4095 ||
        !Confirm(cfg->perf,cfg->perfAck,4,59) || !Confirm(cfg->bandwidth,cfg->bandwidthAck,3,160) ||
        (cfg->perf[1]!=5 && cfg->perf[1]!=6) || cfg->perf[2]!=3 || cfg->perf[5]!=0 ||
        cfg->perf[8]!=19200 || cfg->perf[52]!=0 || cfg->perf[54]!=200000 || cfg->perf[56]!=200000)
        return STATUS_DATA_ERROR;
    /* A complete pair of accepted tables is the
     * only source of HFI indices. Windows reserves off and 19.2 MHz. */
    ULONG current=MAXULONG,n=0;
    OP8_GMU_OPP table[4]={0};
    ULONG64 epoch=Op8MatchBcm(cfg,table,&n);
    for (ULONG i=0;i<n;i++) if (table[i].khz==cfg->currentKHz) current=i;
    if (current>2 || !epoch) return STATUS_DEVICE_NOT_READY;
    Enter();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    if (Caller() && online==REQUIRED_D0 && !KeReadStateEvent(&drainRequest) && !gmu.active && !gmu.blocked && ctx && ctx==g_Op8PublishedDevice && epoch==Op8BcmEpoch() && cfg->epoch>gmu.lastEpoch &&
        g_Op8Features.DynamicBcm && Op8BcmDynamicPublished() && Op8MmuReady() &&
        Op8SmmcState()==OP8_SMMC_ACCEPTED && Op8MmuPinGmu(TRUE)) {
        if (!Op8BcmHold(epoch)) {
            (void)Op8MmuPinGmu(FALSE);
            Leave();return STATUS_RETRY;
        }
        if (!Op8FabricVote(RailGpu,256,256,0)) {
            Op8BcmDrop();
            (void)Op8MmuPinGmu(FALSE);
            Leave();return STATUS_DEVICE_NOT_READY;
        }
        gmu.cfg=*cfg;gmu.count=n;RtlCopyMemory(gmu.table,table,sizeof(table));
        gmu.lastEpoch=cfg->epoch;gmu.row=current;
        gmu.seq=cfg->lastSequence;gmu.bcmEpoch=epoch;gmu.releaseAt=0;
        gmu.committed=0;
        gmu.up=gmu.down=gmu.header=0;gmu.blocked=FALSE;gmu.active=TRUE;
        st=STATUS_SUCCESS;
    }
    Leave();return st;
}
static NTSTATUS Decide(PVOID ctx,const OP8_GMU_SAMPLE *s,ULONG *out)
{
    if (!s || !out || KeGetCurrentIrql()!=PASSIVE_LEVEL || !Caller()) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(out,4*sizeof(*out));
    Enter();
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    ULONG64 now=KeQueryInterruptTime();
    if (!gmu.active || s->epoch!=gmu.cfg.epoch || gmu.blocked ||
        ctx!=g_Op8PublishedDevice) goto done;
    if (s->reset || !Op8MmuReady() || gmu.bcmEpoch!=Op8BcmEpoch() || !Op8BcmDynamicPublished()) {st=Block();goto done;}
    if (gmu.header) {st=(now-gmu.sent>1000000)?Block():STATUS_DEVICE_BUSY;goto done;}
    if (!s->active || !s->total || s->busy>s->total || s->total>MAXULONGLONG/100 ||
        s->observedKHz!=gmu.table[gmu.row].khz) goto done;
    Op8ThermalRecord t;
    Op8IslandThermal(&t);
    ULONG load=(ULONG)(s->busy*100/s->total);
    ULONG max=(gmu.count==4 && gmu.cfg.permit587 && s->bandwidthReady &&
               t.sensor.deciC<600 && now>=gmu.releaseAt && !t.veto)?3:2;
    if (t.veto || t.sensor.deciC>=700 || !s->bandwidthReady) max=0;
    else if (t.sensor.deciC>=650) max=1;
    ULONG want=gmu.row;
    gmu.up=(load>=85)?min(8u,gmu.up+1):0;
    gmu.down=(load<=35)?min(8u,gmu.down+1):0;
    if (want>max) want=max;
    else if (want==3 && (load<80 || now-gmu.boost>=2500000)) want=2;
    else if (want<max && gmu.up>=(want==2?5u:2u)) want++;
    else if (want && gmu.down>=3) want--;
    if (want==gmu.row) {st=STATUS_ALREADY_COMPLETE;goto done;}
    gmu.up=gmu.down=0;gmu.requested=want;
    gmu.seq=(gmu.seq+1)&4095u;
    out[0]=gmu.header=30u|(4u<<8)|(gmu.seq<<20);
    out[1]=1;
    out[2]=gmu.table[want].perfIndex;
    out[3]=gmu.table[want].bwIndex;
    gmu.sent=now;
    st=STATUS_SUCCESS;
done:
    Leave();return st;
}
static NTSTATUS Ack(PVOID ctx,ULONG64 epoch,const ULONG *words,ULONG count,ULONG observed)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !Caller() || !words || count!=3 || (words[0]&255)!=30 ||
        ((words[0]>>8)&255)!=count || ((words[0]>>16)&15)!=1) return STATUS_INVALID_PARAMETER;
    Enter();
    NTSTATUS st=STATUS_NOT_FOUND;
    if (ctx==g_Op8PublishedDevice && gmu.active && !gmu.blocked && epoch==gmu.cfg.epoch &&
        gmu.header && words[1]==gmu.header) {
        ULONG64 now=KeQueryInterruptTime();
        if (words[2] || observed!=gmu.table[gmu.requested].khz ||
            now-gmu.sent>1000000) st=Block();
        else {
            if (gmu.row==3 && gmu.requested<3) gmu.releaseAt=now+10000000ULL;
            gmu.row=gmu.requested;gmu.header=0;gmu.committed++;
            if (gmu.row==3) gmu.boost=now;
            st=STATUS_SUCCESS;
        }
    }
    Leave();return st;
}
#include "PEP_Hfi.inc"
/* A fault epoch keeps the pin until cold restart. */
static NTSTATUS End(PVOID ctx,ULONG64 epoch)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !Caller()) return STATUS_INVALID_DEVICE_STATE;
    Enter();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    if (ctx==g_Op8PublishedDevice && gmu.active && gmu.cfg.epoch==epoch &&
        !gmu.blocked && !gmu.header && gmu.row==0) {
        if (Op8FabricVote(RailGpu,0,0,0) && Op8MmuPinGmu(FALSE)) {
            Op8BcmDrop();
            gmu.active=FALSE;st=STATUS_SUCCESS;
        }
    }
    Leave();return st;
}
#include "PEP_GmuSchedule.inc"
/* Admission and drain share the policy
 * mutex. Neither the PnP path nor the owner may wait holding an SM lock.
 * The stop request remains signaled until the next admitted lease. */
VOID Op8GmuPolicyInit(VOID)
{
    KeInitializeMutex(&policy,0);
    KeInitializeEvent(&drainRequest,NotificationEvent,FALSE);
    KeInitializeEvent(&drained,NotificationEvent,TRUE);
}
VOID Op8GmuPower(ULONG bit,BOOLEAN on)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !(bit&REQUIRED_D0) || (bit&~REQUIRED_D0)) return;
    Enter();
    if (on) online|=bit;
    else online&=~bit;
    BOOLEAN wait=!on && scheduler && !Caller();
    if (wait) pendingDrains++;
    if (!on) KeSetEvent(&drainRequest,IO_NO_INCREMENT,FALSE);
    Leave();
    if (wait) {
        KeWaitForSingleObject(&drained,Executive,KernelMode,FALSE,NULL);
        Enter();pendingDrains--;Leave();
    }
}
static VOID RefPolicy(PVOID device) { WdfObjectReference((WDFDEVICE)device); }
static VOID DerefPolicy(PVOID device) { WdfObjectDereference((WDFDEVICE)device); }
NTSTATUS Op8GmuVotePublish(WDFDEVICE device)
{
    OP8_GMU_INTERFACE v={0};
    v.iface.Size=sizeof(v);v.iface.Version=OP8_GMU_VERSION;v.iface.Context=device;
    v.iface.InterfaceReference=RefPolicy;
    v.iface.InterfaceDereference=DerefPolicy;
    v.govern=Govern;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.iface,&Op8GmuVoteGuid,NULL);
    return WdfDeviceAddQueryInterface(device,&cfg);
}
BOOLEAN Op8GmuQuiet(VOID)
{
    Enter();
    BOOLEAN quiet=!scheduler && !gmu.active && !gmu.header && !gmu.blocked;
    Leave();
    return quiet;
}
