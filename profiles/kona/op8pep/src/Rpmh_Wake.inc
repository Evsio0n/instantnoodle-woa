/* SPDX-License-Identifier: MIT
 *  The Windows LPI epoch invalidates
 * cached ARC/BCM state even when GCC's TCU bit remained asserted.
 * Callers hold railLock AND an LPI reference. Never take smLock here.
 * No PDC or sleep-slot rights are inferred from an active transfer.
 */
static struct {
    ULONG64 committed;
    ULONG attempts,done,refused,commands,bcms,local,code,force;
} wakeSet;

static BOOLEAN AddWakePaths(OP8_RPMH_CMD *out,ULONG *used)
{
    /* VCD 0,1,3,4,5,11. SN11 and CN0 precede GR0 access.
     * The corresponding muxed component may be entirely absent.
     * Never copy an unsubmitted display table entry from XBL. */
    enum { Sn11=8, Cn0=9, Sn12=10 };
    static const UCHAR order[]={0,1,7,Sn11,Sn12,2,3,5,6,Cn0,4};
    _Static_assert(RTL_NUMBER_OF(order)+5<=OP8_RSC_CMDS, "IN2010 DRV2 wake layout");
    ULONG selected=scan.submitted;
    if (selected && (!scan.ready || (selected&~scan.present) ||
        (selected&0x13u)!=0x13u || selected>=256u)) return FALSE;
    if (!tcuBus.known || !tcuBus.db) return FALSE;
    /* Keep MC0, SH0, ACV, CN0 and
     * SN11 at the same provisional demand in both wake batches. */
    OP8_RPMH_CMD io[UsRows];
    if (ufsBus.submitted && !IoWords(IoWakeMask(),io)) return FALSE;
    ULONG first=*used,prior=MAXULONG;
    for (ULONG k=0;k<RTL_NUMBER_OF(order);k++) {
        ULONG i=order[k],vcd,addr,data;
        if (i==Sn12) {
            /* SN12 may be the 16th command
             * including both local DSP rails. Issue it with SN11. */
            if (!rfBus.submitted) continue;
            if (!rfBus.known || (rfBus.live!=RadioWord(rfBus.clients) &&
                rfBus.live!=RadioWord(3))) return FALSE;
            vcd=3;addr=RadioSn12;data=RadioWord(3);
        } else if (i==Sn11 || i==Cn0) {
            vcd=i==Sn11?3u:5u;
            addr=tcuAddr[i-Sn11];
            data=ufsBus.submitted?io[UsSn11+i-Sn11].Data:tcuBus.active[i-Sn11];
        } else {
            if (!(selected&(1u<<i))) continue;
            vcd=path[i].vcd;addr=path[i].addr;data=scan.live[i];
            if (ufsBus.submitted && (i<2 || i==4))
                data=io[i==4?UsAcv:i].Data;
        }
        if (*used>=OP8_RSC_CMDS || !TcuWord(data) ||
            (*used!=first && vcd<prior)) return FALSE;
        if (*used!=first && prior==vcd) out[*used-1].Data&=~0x40000000u;
        out[*used]=(OP8_RPMH_CMD){addr,data|0x40000000u};
        (*used)++;prior=vcd;
    }
    return TRUE;
}
static BOOLEAN WakeReplayLocked(BOOLEAN force)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    ULONG64 epoch=Op8LpiCheckEpoch();
    if (!edgeRsc.qualified || !railEnabled || freeze || stageGeneration ||
        !railReady || !fabricReady || activeRsc.Broken || !activeRsc.Context ||
        !activeRsc.AllowWrite || scan.pending) return FALSE;
    if (!force && wakeSet.committed==epoch && (!g_Op8Features.RootSets ||
        (osc.requested && osc.epoch==epoch && osc.last==OP8_RSC_OK))) return TRUE;
    if (!RootRemoveLocked()) return FALSE;
    OP8_RAIL *ordered[]={&fabric[1],&fabric[0],&activeRail};
    static const ULONG address[]={0x30010,0x30000,0x30080};
    OP8_RPMH_CMD cmd[OP8_RSC_CMDS]={0};
    ULONG count=0,result=OP8_RSC_BAD_REQUEST;
    wakeSet.attempts++;
    if (force) wakeSet.force++;
    InterlockedIncrement(&edgeRsc.floorAttempts);
    for (ULONG i=0;i<RTL_NUMBER_OF(ordered);i++) {
        const OP8_RAIL *r=ordered[i];
        ULONG requested=r->Floor;
        for (ULONG j=0;j<OP8_RAIL_USERS;j++) requested=max(requested,r->Want[j]);
        if (!requested || requested>=r->Table.Count || r->Table.Addr!=address[i] ||
            r->Sent!=requested || r->Table.Level[requested]<(i==2?128u:256u)) goto done;
        cmd[count++]=(OP8_RPMH_CMD){address[i],requested};
    }
    /* The local DSP rails are lifetime holds. Restore both only after
     * the original command completed and a client took that hold. */
    if (fabricState[30]) {
        if (!fabricState[32] || fabricState[32]>3 || lmx.Addr!=0x30040 ||
            lcx.Addr!=0x30030 || lmx.Count!=5 || lcx.Count!=7 ||
            lmx.Level[4]!=384 || lcx.Level[6]!=384) goto done;
        cmd[count++]=(OP8_RPMH_CMD){lmx.Addr,4};
        cmd[count++]=(OP8_RPMH_CMD){lcx.Addr,6};
    }
    if (!AddWakePaths(cmd,&count)) goto done;
    /* Keep the same active minimum
     * when the root wake set has already raised both PCIe requests.
     * The next explicit client update recomputes the runtime target. */
    wakeSet.commands=count;wakeSet.bcms=scan.submitted;wakeSet.local=fabricState[32];
    if (!StableController(&activeRsc,FALSE) || epoch!=Op8LpiCheckEpoch()) {
        result=OP8_RSC_BUSY;goto done;
    }
    /* Replay XO before the dependent
     * clocks. A later failure keeps this stronger supply requested. */
    result=XoSubmit(&activeRsc,TRUE);
    if (result!=OP8_RSC_OK) goto done;
    if (epoch!=Op8LpiCheckEpoch()) {result=OP8_RSC_BUSY;goto done;}
    result=Op8RscWakeSet(&activeRsc,cmd,count);
    /* The full union can span 18
     * commands. Keep VCD groups together in two ordered batches.
     * No DMA admission between these transactions. */
    if (result==OP8_RSC_OK && ufsBus.submitted) {
        result=StorageTransaction(IoWakeMask(),TRUE,ioBus.ready && rfBus.submitted);
        ufsBus.last=result;
        if (result!=OP8_RSC_OK) {
            ufsBus.denied++;
            activeRsc.Broken=TRUE;result=OP8_RSC_STUCK;
        }
    }
    if (result==OP8_RSC_OK) {
        /* Do not trust a cached IRQ, a changed controller or a new epoch. */
        if (activeRsc.Broken || !StableController(&activeRsc,FALSE) ||
            epoch!=Op8LpiCheckEpoch() || !edgeRsc.qualified) {
            activeRsc.Broken=TRUE;result=OP8_RSC_STUCK;
        } else {
            if (rfBus.submitted) {rfBus.wakes++;rfBus.live=RadioWord(3);}
            wakeSet.committed=epoch;wakeSet.done++;
            tcuBus.held=TRUE;
            InterlockedIncrement(&edgeRsc.floorRestored);
        }
    }
done:
    if (activeRsc.Broken || result>=OP8_RSC_TIMEOUT) railReady=FALSE;
    if (result!=OP8_RSC_OK) wakeSet.refused++;
    wakeSet.code=result;
    InterlockedExchange(&edgeRsc.lastFloor,result);
    return result==OP8_RSC_OK;
}
/* A cache hit is a power decision too. Cover unchanged requests, not
 * just calls that eventually reach the RSC. Leave read-only status
 * requests outside the replay path: diagnostics must never raise rails. */
static BOOLEAN BeginActive(VOID)
{
    if (g_Op8Features.ExitFence && !Op8LpiAcquire()) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    if (railEnabled && WakeReplayLocked(FALSE)) return TRUE;
    EndActive();
    return FALSE;
}
static VOID EndActive(VOID)
{
    KeReleaseMutex(&railLock,FALSE);
    if (g_Op8Features.ExitFence) Op8LpiRelease();
}
BOOLEAN Op8ResumeFabric(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !railEnabled || !BeginActive()) return FALSE;
    EndActive();
    return TRUE;
}
VOID Op8WakeSetReport(ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG64 epoch=Op8LpiCheckEpoch();
    ULONG v[]={1,g_Op8Features.ExitFence,wakeSet.attempts,wakeSet.done,wakeSet.refused,
        wakeSet.commands,wakeSet.bcms,wakeSet.local,wakeSet.code,wakeSet.force,
        (ULONG)wakeSet.committed,(ULONG)epoch};
    RtlCopyMemory(out,v,sizeof(v));
    KeReleaseMutex(&railLock,FALSE);
}
