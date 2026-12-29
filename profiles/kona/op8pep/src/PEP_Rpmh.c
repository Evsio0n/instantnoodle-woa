/* SPDX-License-Identifier: MIT */
/*
 * Votes for MMCX, the rail of the display and video blocks.
 *
 * On a OnePlus 8 the boot firmware leaves the rail's regulator (PM8150L S4) at 560 mV and the display clock at 300 MHz.
 * Linux asks for level 128 at that clock (dispcc-kona.c), which measures 612-616 mV; 192 is 676 mV, 256 is 720 mV and
 * 384 is 836 mV. op8pep holds level 128. Nothing in Windows changes the display clock, so the level is fixed.
 *
 * Nothing is sent when RpmhVote is 0, when the command database lacks the rail, or when the RSC is not the known
 * version. The outcome is saved as Status_RpmhV1.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8Island.h"
#include "Op8Rpmh.h"
#include "Op8RailClient.h"
#include "Op8DspPark.h"
#include "Op8MmuGate.h"
static PCALLBACK_OBJECT broker;
static PVOID subscription;
static OP8_RAIL_TABLE lcx,lmx;
/* These fields are level codes, not indexes. */
static ULONG minLmx,minLcx;
/* Logical operating minima are separate
 * from firmware requests (indexes). MX, CX, MMCX in dependency order. */
static struct {
    ULONG mol[3],prior[16],held[3];
    BOOLEAN known,valid;
} arcBoot;
static BOOLEAN AdoptArc(WDFDEVICE,OP8_RAIL *);
static struct {
    OP8_RAIL_TABLE table;
    BOOLEAN valid,requested;
    ULONG issued,wakes,failures,last;
    ULONG64 epoch;
} osc;
static VOID StartBroker(VOID);
#include "Op8KonaPort.h"
#include "Op8Bandwidth.h"
static OP8_RAIL_TABLE cxTable,mxTable;
static OP8_RAIL fabric[2];
static ULONG fabricState[FABRIC_WORDS];
static BOOLEAN fabricReady,railTables;
static VOID FabricSetup(OP8_RSC *r);
static VOID ScanDb(const UCHAR *db,ULONG bytes);
static VOID ScanInit(WDFDEVICE device);
static VOID TcuDb(const UCHAR *,ULONG);
static VOID TcuFloor(WDFDEVICE);
/* UFS private rows and shared
 * minimum-average fields. Configuration writes use the same mutex. */
static struct {
    ULONG base[3],floor[7],last,requests,changes,wakes,denied;
    BOOLEAN db,known,live,submitted;
} ufsBus;
/* Physical requests owned by DRV2,
 * not the D-state bitmap. Bits 0/1 match the SN12 radio mask.
 * The first wake transfer can temporarily request all enrolled paths. */
enum { IoRadio=3u,IoUsb=4u,IoDisk=8u,IoAll=15u };
static struct {
    BOOLEAN ready;
    ULONG physical,ever,usbRaises,usbDrops,missed,last,admission;
    ULONG usbAb[7],usbIb[7],radioAb[2][2],radioIb[2];
    ULONG submitted[8];
} ioBus;
static BOOLEAN IoMinimum(ULONG,ULONG,ULONG,ULONG *);
static ULONG StorageTransaction(ULONG,BOOLEAN,BOOLEAN);
static VOID StorageDb(const UCHAR *,ULONG);
static VOID RadioDb(const UCHAR *,ULONG);
static BOOLEAN RadioIdleLocked(VOID);
static VOID StorageFloor(WDFDEVICE);

#define RPMH_DISPLAY_USER  0u
#define RPMH_DISPLAY_LEVEL 128u /* 300 MHz */

/* Record states (Status_RpmhV1 word 1). */
enum { RpmhOff, RpmhNoMap, RpmhNoRail, RpmhWrongRsc, RpmhNotSent, RpmhVoted };

static ULONG g_RpmhRec[OP8_RPMH_STATUS_WORDS]; /* written once, before the first status is saved */

static ULONG RpmhRead(VOID *Context, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Context + Offset));
}

static VOID RpmhWrite(VOID *Context, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Context + Offset), Value);
}

static VOID RpmhWait(VOID *Context, ULONG Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    KeStallExecutionProcessor(Microseconds);
}

static PVOID RpmhMap(ULONG64 Address, ULONG Bytes, ULONG Protect)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)Address;
    return MmMapIoSpaceEx(pa, Bytes, Protect | PAGE_NOCACHE);
}

/* These declarations keep the
 * controller admission code independent of the traffic ledgers. */
static BOOLEAN RootWriter(BOOLEAN);
static BOOLEAN RootStamp(LONG64);
static BOOLEAN RootRemoveLocked(VOID);
static VOID RootCacheRead(WDFDEVICE);
static VOID RootStopLocked(VOID);
#include "PEP_ExitFence.inc"
static BOOLEAN RpmhFindRail(const char *Name, OP8_RAIL_TABLE *Table)
{
    PUCHAR db = RpmhMap(OP8_CMDDB_PHYS, OP8_CMDDB_BYTES, PAGE_READONLY);
    PUCHAR copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_CMDDB_BYTES, OP8PEP_TAG);
    BOOLEAN found = FALSE;
    if (db && copy) {
        for (ULONG i = 0; i < OP8_CMDDB_BYTES; i += sizeof(ULONG))
            *(PULONG)(copy + i) = READ_REGISTER_ULONG((volatile ULONG *)(db + i));
        railTables=Op8CmdDbRail(copy,OP8_CMDDB_BYTES,"cx.lvl",&cxTable) &&
                   Op8CmdDbRail(copy,OP8_CMDDB_BYTES,"mx.lvl",&mxTable);
        if (!Op8CmdDbRail(copy,OP8_CMDDB_BYTES,"lcx.lvl",&lcx) ||
            !Op8CmdDbRail(copy,OP8_CMDDB_BYTES,"lmx.lvl",&lmx)) {
            lcx.Count=0;lmx.Count=0;
        }
        /* A firmware client can use 384
         * as its logical request. The physical XO table ends at 128. */
        RtlZeroMemory(&osc,sizeof(osc));
        osc.valid=Op8CmdDbRail(copy,OP8_CMDDB_BYTES,"xo.lvl",&osc.table) &&
            osc.table.Addr==XoAddr && osc.table.Count==4 &&
            osc.table.Level[1]==32 && osc.table.Level[2]==80 &&
            osc.table.Level[3]==XoLevel && Op8RailCorner(&osc.table,XoLevel)==XoCorner;
        RtlZeroMemory(&arcBoot,sizeof(arcBoot));
        arcBoot.known=Op8CmdDbSharedMinimum(copy,OP8_CMDDB_BYTES,arcBoot.mol);
        minLmx=minLcx=0;
        (void)Op8CmdDbDspMinimum(copy,OP8_CMDDB_BYTES,&minLmx,&minLcx);
        Op8BandwidthInit(copy,OP8_CMDDB_BYTES);
        ScanDb(copy,OP8_CMDDB_BYTES);
        TcuDb(copy,OP8_CMDDB_BYTES);
        StorageDb(copy,OP8_CMDDB_BYTES);
        RadioDb(copy,OP8_CMDDB_BYTES);
        found = Op8CmdDbRail(copy, OP8_CMDDB_BYTES, Name, Table);
    }
    if (copy)
        ExFreePoolWithTag(copy, OP8PEP_TAG);
    if (db)
        MmUnmapIoSpace(db, OP8_CMDDB_BYTES);
    return found;
}

/* A separate, acknowledged AMC
 * precedes the 16-word rail+BCM union on restore. Never evict
 * another command to make room. At boot this is the sole writer.
 * All subsequent uses are inside the normal railLock admission. */
static ULONG XoSubmit(OP8_RSC *r,BOOLEAN waking)
{
    if (!g_Op8Features.RootSets) return OP8_RSC_OK;
    if (!osc.valid || !edgeRsc.qualified || !r || !r->AllowWrite || r->Broken)
        return OP8_RSC_BAD_REQUEST;
    if (!StableController(r,FALSE)) return OP8_RSC_BUSY;
    OP8_RPMH_CMD xo={XoAddr,XoCorner};
    ULONG st=Op8RscSend(r,&xo,1);
    if (st==OP8_RSC_OK && (r->Broken || !StableController(r,FALSE))) {
        r->Broken=TRUE;st=OP8_RSC_STUCK;
    }
    osc.last=st;
    if (st==OP8_RSC_OK) {
        osc.requested=TRUE;osc.issued++;
        if (waking) osc.wakes++;
        osc.epoch=Op8LpiCheckEpoch();
    } else osc.failures++;
    return st;
}
static ULONG RpmhHoldMmcx(OP8_RSC *Rsc, OP8_RAIL *Rail)
{
    OP8_RAIL_TABLE table;
    if (!RpmhFindRail("mmcx.lvl", &table) || !Op8RailInit(Rail, &table, RPMH_DISPLAY_LEVEL))
        return RpmhNoRail;
    g_RpmhRec[2] = Op8RscInit(Rsc);
    if (g_RpmhRec[2] != OP8_RSC_OK)
        return RpmhWrongRsc;
    if (g_Op8Features.ExitFence && !StableController(Rsc,TRUE)) return RpmhWrongRsc;
    if (XoSubmit(Rsc,FALSE)!=OP8_RSC_OK) return RpmhNotSent;
    FabricSetup(Rsc);
    /* Start in parent order. A completed
     * RHV1 is not a completed Windows transaction. A new exit boot
     * must account for the inherited display rail BEFORE the first vote. */
    if (g_Op8Features.RootSets) {
        if (!fabricReady || !AdoptArc((WDFDEVICE)g_Op8PublishedDevice,Rail))
            return RpmhNotSent;
        for (ULONG i=0;i<2;i++) {
            g_RpmhRec[3]=Op8RailVote(&fabric[1-i],Rsc,0,0);
            if (g_RpmhRec[3]!=OP8_RSC_OK || Rsc->Broken) return RpmhNotSent;
        }
    }
    g_RpmhRec[3] = Op8RailVote(Rail, Rsc, RPMH_DISPLAY_USER, RPMH_DISPLAY_LEVEL);
    return g_RpmhRec[3] == OP8_RSC_OK ? RpmhVoted : RpmhNotSent;
}

/* Keep the driver's original rail
 * ledger for its entire lifetime. The scanout floor belongs to slot 0.
 * The existing firmware client is never borrowed as a writable slot. */
static OP8_RAIL activeRail;
static OP8_RSC activeRsc;
static ULONG wants[OP8_RAIL_USERS];
static volatile LONG railEnabled;
static KMUTEX railLock;
static BOOLEAN railReady;
/* Stop active writers under the rail mutex
 * between the retention snapshot and the completed wake reconciliation. */
static volatile LONG freeze;
static OP8_RSC_PAIR staged;
static ULONG64 stageGeneration;
static ULONG retention[12]={1};
/* Serialize the first post-LPI transfer
 * against all other DRV2 users, including cached and DSP requests. */
static BOOLEAN BeginActive(VOID);
static VOID EndActive(VOID);
BOOLEAN Op8FabricFrozen(VOID) { return InterlockedCompareExchange(&freeze,0,0)!=0; }
ULONG Op8MmcxClient(ULONG client,ULONG level)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !client || client>=OP8_RAIL_USERS ||
        (level && level!=RPMH_DISPLAY_LEVEL) || !InterlockedCompareExchange(&railEnabled,1,1))
        return OP8_RSC_BAD_REQUEST;
    if (!BeginActive()) return OP8_RSC_BUSY;
    ULONG result=OP8_RSC_BAD_REQUEST;
    if (railReady && !freeze && !activeRsc.Broken && client==1) {
        result=Op8RailVote(&activeRail,&activeRsc,client,level);
        if (result==OP8_RSC_OK) wants[client]=level;
        if (activeRsc.Broken || result>=OP8_RSC_TIMEOUT) railReady=FALSE;
    }
    EndActive();
    return result;
}
BOOLEAN Op8MmcxRead(ULONG client,ULONG *level)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !level || client>=OP8_RAIL_USERS ||
        !InterlockedCompareExchange(&railEnabled,1,1)) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=railReady && !activeRsc.Broken;
    if (ok) *level=wants[client];
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
VOID Op8MmcxStop(VOID)
{
    if (subscription) {ExUnregisterCallback(subscription);subscription=NULL;}
    if (broker) {ObDereferenceObject(broker);broker=NULL;}
    if (!InterlockedExchange(&railEnabled,0)) {
        InterlockedExchange(&edgeRsc.qualified,0);return;
    }
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    RootStopLocked();
    InterlockedExchange(&edgeRsc.qualified,0);
    railReady=FALSE;
    fabricReady=FALSE;
    if (activeRsc.Context) MmUnmapIoSpace(activeRsc.Context,OP8_RSC_BYTES);
    activeRsc.Context=NULL;
    KeReleaseMutex(&railLock,FALSE);
}

/* The resource is granted to QCOM2519.
 * Only the paired IN2010 raw/translated range is valid. PnP assignment
 * cannot independently confer firmware TCS or PDC ownership. */
BOOLEAN Op8RscAssigned(WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    WDFCMRESLIST list[]={raw,tr};
    /* A second table shape appends only
     * individually assigned GCC words. No access to adjacent commands. */
    if (!raw || !tr || WdfCmResourceListGetCount(raw)!=WdfCmResourceListGetCount(tr)) return FALSE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    for (ULONG k=0;k<2;k++) {
        ULONG n=WdfCmResourceListGetCount(list[k]);
        if (n!=19 && n!=19+UcWords && n!=19+UcWords+PcWords) return FALSE;
        if (n==19 && g_Op8Features.UfsBranch) return FALSE;
        for (ULONG i=19;i<n;i++) {
            ULONG j=i-19;
            PCM_PARTIAL_RESOURCE_DESCRIPTOR w=WdfCmResourceListGetDescriptor(list[k],i);
            /* The two PCIe root GDSCs are
             * read-only prerequisites, never clock control resources. */
            ULONG addr=j<UcWords?Op8UfsWordAddress(j):Op8PcieAddress(j-UcWords);
            ULONG writable=j<UcWords?(UcVotes&(1u<<j)):(j-UcWords<2);
            ULONG access=writable?CM_RESOURCE_MEMORY_READ_WRITE:CM_RESOURCE_MEMORY_READ_ONLY;
            if (!w || w->Type!=CmResourceTypeMemory || w->Flags!=access ||
                w->ShareDisposition!=CmResourceShareDeviceExclusive || w->u.Memory.Length!=4 ||
                !addr || w->u.Memory.Start.QuadPart!=addr) return FALSE;
        }
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d=WdfCmResourceListGetDescriptor(list[k],18);
        if (!d || d->Type!=CmResourceTypeMemory ||
            d->ShareDisposition!=CmResourceShareDeviceExclusive ||
            d->Flags!=CM_RESOURCE_MEMORY_READ_WRITE ||
            d->u.Memory.Start.QuadPart!=OP8_RSC_PHYS ||
            d->u.Memory.Length!=OP8_RSC_BYTES) return FALSE;
    }
    return TRUE;
}
/* Once, from PrepareHardware (PASSIVE_LEVEL). */
VOID Op8RpmhStart(WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    OP8_RAIL rail = { 0 };
    OP8_RSC rsc = { 0 };
    ULONG state = RpmhOff;
    /* With the 19-entry list the RSC belongs to this device and stays mapped for later votes. Without it only the
     * display vote is sent, once, as 1.2.18.0 does. */
    BOOLEAN assigned = Op8MmuList(raw, tr);
    if (g_Op8Features.RpmhVote && !Op8FabricFrozen() && (assigned || !Op8NeedsOwnership())) {
        state = RpmhNoMap;
        rsc.Context = RpmhMap(OP8_RSC_PHYS, OP8_RSC_BYTES, PAGE_READWRITE); /* the assigned range, see Op8RscAssigned */
        rsc.Read = RpmhRead;
        rsc.Write = RpmhWrite;
        rsc.Wait = RpmhWait;
        rsc.AllowWrite = TRUE;
        if (rsc.Context) {
            state = RpmhHoldMmcx(&rsc, &rail);
            if (state==RpmhVoted && assigned && Op8NeedsOwnership()) {
                KeInitializeMutex(&railLock,0);
                activeRail=rail;
                activeRsc=rsc;
                wants[0]=RPMH_DISPLAY_LEVEL;
                railReady=TRUE;
                InterlockedExchange(&railEnabled,1);
                StartBroker();
            } else MmUnmapIoSpace(rsc.Context, OP8_RSC_BYTES);
        }
    }
    g_RpmhRec[0] = 1;
    g_RpmhRec[1] = state;
    g_RpmhRec[4] = rsc.Id;
    g_RpmhRec[5] = rsc.Config;
    g_RpmhRec[6] = rail.Table.Addr;
    g_RpmhRec[7] = rail.Table.Count;
    g_RpmhRec[8] = state == RpmhVoted ? rail.Sent : OP8_CORNER_NONE;
    g_RpmhRec[9] = rsc.LastUs;
    g_RpmhRec[10] = rsc.Broken;
    g_RpmhRec[11] = (ULONG)(KeQueryInterruptTime() / 10000);
    Op8Log(OP8EV_RPMH, (NTSTATUS)state, (ULONG64)g_RpmhRec[2] << 32 | g_RpmhRec[3], g_RpmhRec[8]);
}

VOID Op8RpmhStatus(ULONG *Out)
{
    RtlCopyMemory(Out, g_RpmhRec, sizeof(g_RpmhRec));
}
/* The last idle TCS is a
 * compatibility check, not the aggregated vote. Never go below the
 * shared firmware/DSP 256 floor. Other boot layouts stay with firmware.
 * Never seed Sent from a stale descriptor. */
static VOID FabricSetup(OP8_RSC *r)
{
    ULONG snap[OP8_RSC_SNAP_WORDS];
    fabricReady=FALSE;
    RtlZeroMemory(fabricState,sizeof(fabricState));
    fabricState[0]=1;
    /* Supersede the historical TCS compatibility
     * heuristic above. Slot contents can change before the Windows boot.
     * Slot idle is still required. Only this boot's two completed requests
     * authorize the new shared broker, never a leftover address/data pair. */
    /* The order is board-specific. A
     * different MX target is not interchangeable even on a non-root boot. */
    if (!g_Op8Features.FabricVotes || !railTables || cxTable.Addr!=0x30000 ||
        mxTable.Addr!=0x30010 ||
        cxTable.Count<6 || mxTable.Count<6 || cxTable.Level[5]!=256 || mxTable.Level[5]!=256 ||
        !Op8RailInit(&fabric[0],&cxTable,256) || !Op8RailInit(&fabric[1],&mxTable,256)) return;
    WDFDEVICE device=(WDFDEVICE)g_Op8PublishedDevice;
    if (!device) return;
    ULONG got=0,count=0,msg[10]={0};
    OP8_ARGS args;
    UCHAR *buf=ExAllocatePool2(POOL_FLAG_NON_PAGED,256,OP8PEP_TAG);
    if (!buf) return;
    NTSTATUS s=Op8AcpiEvaluate(device,'1VHR',buf,256,&got);
    fabricState[33]=(ULONG)s;
    if (s==STATUS_SUCCESS && got<=256 && Op8ArgsBegin(buf,got,&args,&count)==STATUS_SUCCESS &&
        count==1) {
        const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&args);
        if (a && a->Type==ACPI_METHOD_ARGUMENT_BUFFER && a->DataLength==sizeof(msg) &&
            args.Cur==args.End && args.End==buf+got) RtlCopyMemory(msg,(const VOID *)a->Data,sizeof(msg));
    }
    ExFreePoolWithTag(buf,OP8PEP_TAG);
    if (msg[0]!=1 || msg[1]!=OP8_RSC_DRV || msg[2]!=3 || msg[3]!=256 ||
        msg[4]!=cxTable.Addr || msg[7]!=mxTable.Addr ||
        msg[5]<fabric[0].Floor || msg[5]>=cxTable.Count ||
        msg[8]<fabric[1].Floor || msg[8]>=mxTable.Count ||
        mxTable.Level[msg[8]]<cxTable.Level[msg[5]] ||
        (!g_Op8Features.RootSets && (msg[5]!=5 || msg[8]!=5))) {
        if (s==STATUS_SUCCESS) fabricState[33]=(ULONG)STATUS_DATA_ERROR;
        return;
    }
    fabricState[34]=msg[6];fabricState[35]=msg[9];
    fabric[0].Floor=msg[5];fabric[1].Floor=msg[8];
    Op8RscSnapshot(r,0,snap);
    if (!(snap[2]&1) || snap[2]==MAXULONG || snap[3]) {
        fabricState[33]=(ULONG)STATUS_DEVICE_BUSY;return;
    }
    fabricReady=TRUE;
    fabricState[1]=1;
    ScanInit(device);
    TcuFloor(device);
    StorageFloor(device);
    RootCacheRead(device);
}
static BOOLEAN Exact(const OP8_RAIL *r,ULONG level)
{
    if (!level) return TRUE;
    ULONG c=Op8RailCorner(&r->Table,level);
    return c!=OP8_CORNER_NONE && r->Table.Level[c]==level;
}
static BOOLEAN OtherTcsIdle(ULONG address)
{
    if (!RootRemoveLocked()) return FALSE;
    ULONG snap[OP8_RSC_SNAP_WORDS];
    for (ULONG j=1;j<OP8_RSC_TCS_COUNT;j++) {
        Op8RscSnapshot(&activeRsc,j,snap);
        if (snap[3]==MAXULONG) return FALSE;
        for (ULONG k=0;k<OP8_RSC_CMDS;k++)
            if ((snap[3]&(1u<<k)) && snap[4+k*3]==address) return FALSE;
    }
    return TRUE;
}
#include "Rpmh_Scan.inc"
#include "Rpmh_Tcu.inc"
#include "Rpmh_Radio.inc"
#include "Rpmh_Storage.inc"
#include "Rpmh_Root.inc"
#include "Rpmh_Wake.inc"
BOOLEAN Op8FabricVote(ULONG user,ULONG cx,ULONG mx,ULONG mmcx)
{
    if (user>=RailUsers || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !InterlockedCompareExchange(&railEnabled,1,1) || cx>256 || mx>256 || mmcx>256 ||
        (cx && !mx)) return FALSE;
    ULONG slot=user+2;
    OP8_RAIL *rails[]={&fabric[1],&fabric[0],&activeRail};
    ULONG next[]={mx,cx,mmcx},old[3];
    BOOLEAN ok=FALSE;
    if (!BeginActive()) return FALSE;
    if (freeze || !railReady || activeRsc.Broken || (activeRail.Table.Addr!=0x30080)) goto done;
    if (!fabricReady && (cx || mx)) goto done;
    /* IN2010 supplies both CX and
     * MMCX through MX. Compare levels, then round the parent up
     * in its own table. Do not infer a sibling corner by index. */
    if (fabricReady) {
        ULONG parent=Op8RailCorner(&mxTable,max(mx,max(cx,mmcx)));
        if (parent>=mxTable.Count || !Exact(&fabric[1],mx)) goto done;
        next[0]=mxTable.Level[parent];
    }
    for (ULONG i=0;i<3;i++) {
        old[i]=fabricState[8+3*user+i];
        if (!Exact(rails[i],next[i])) goto done;
    }
    /* MX before CX on entry, reverse on release. A partly successful
     * transaction retains the stronger votes and records actual ownership. */
    for (ULONG pass=0;pass<2;pass++) for (ULONG j=0;j<3;j++) {
        ULONG i=pass?2-j:j;
        if (old[i]==next[i] || (next[i]<old[i])!=!!pass) continue;
        OP8_RAIL *r=rails[i];
        if (!OtherTcsIdle(r->Table.Addr)) {fabricState[4]=OP8_RSC_BUSY;goto done;}
        ULONG st=Op8RailVote(r,&activeRsc,slot,next[i]);
        fabricState[4]=st;fabricState[5]=r->Table.Addr;
        if (st!=OP8_RSC_OK) {
            if (activeRsc.Broken || st>=OP8_RSC_TIMEOUT) railReady=FALSE;
            goto done;
        }
        fabricState[8+3*user+i]=next[i];
        if (i==2) wants[slot]=next[i];
    }
    ok=TRUE;
done:
    fabricState[ok?2:3]++;
    EndActive();
    return ok;
}
/* Retain every live minimum. Client removal
 * never grants permission to lower a firmware floor. The coordinator pins
 * the PDC and both command sets during staging and disarming. */
VOID Op8FabricSleepReport(ULONG *out)
{
    RtlZeroMemory(out,sizeof(retention));
    if (!InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    RtlCopyMemory(out,retention,sizeof(retention));
    KeReleaseMutex(&railLock,FALSE);
}
NTSTATUS Op8FabricRetention(ULONG64 generation,BOOLEAN enter)
{
    if (!generation || enter>1 || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !g_Op8Features.SleepTcs || !InterlockedCompareExchange(&railEnabled,1,1))
        return STATUS_INVALID_DEVICE_STATE;
    if (enter && g_Op8Features.TcuRetention && !Op8TcuBusActivate()) return STATUS_DEVICE_NOT_READY;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    if (!railReady || !fabricReady || activeRsc.Broken || !activeRsc.Context) goto done;
    if (enter) {
        if (freeze || stageGeneration || Op8VideoPinned() || scan.pending || scan.consumers) { st=STATUS_DEVICE_BUSY;goto done; }
        RtlZeroMemory(&staged,sizeof(staged));
        staged.count=g_Op8Features.TcuRetention?5:3;
        if (staged.count==5) {
            if (!tcuBus.known || !tcuBus.held) goto done;
            for (ULONG i=0;i<2;i++) {
                staged.wake[3+i]=(OP8_RPMH_CMD){tcuAddr[i],tcuBus.active[i]};
                staged.sleep[1-i]=(OP8_RPMH_CMD){tcuAddr[i],tcuBus.low[i]};
            }
        }
        OP8_RAIL *list[]={&fabric[1],&fabric[0],&activeRail};
        for (ULONG i=0;i<3;i++) {
            OP8_RAIL *r=list[i];
            ULONG peak=r->Floor;
            for (ULONG j=0;j<OP8_RAIL_USERS;j++) peak=max(peak,r->Want[j]);
            if (!peak || peak!=r->Sent || peak>=r->Table.Count) goto done;
            staged.wake[i]=(OP8_RPMH_CMD){r->Table.Addr,peak};
            staged.sleep[staged.count-1-i]=staged.wake[i];
            retention[6+i]=peak;
        }
        InterlockedExchange(&freeze,1);
        if (Op8VideoPinned()) {InterlockedExchange(&freeze,0);st=STATUS_DEVICE_BUSY;goto done;}
        stageGeneration=generation;
        retention[9]=(ULONG)generation;retention[10]=(ULONG)(generation>>32);
    } else if (!freeze || generation!=stageGeneration || retention[1]!=1) goto done;
    ULONG result=Op8RscRetention(&activeRsc,&staged,enter);
    retention[2]=result;
    if (result!=OP8_RSC_OK) {
        retention[5]++;
        if (enter && !activeRsc.Broken) {
            stageGeneration=0;InterlockedExchange(&freeze,0);
            st=STATUS_DEVICE_BUSY;goto done;
        }
        goto fault;
    }
    if (enter) {
        retention[1]=1;retention[3]++;
    } else {
        /* A completed sleep program does not prove the wake requests
         * reached ARC. Re-establish the very same active minima on TCS0. */
        for (ULONG i=0;i<staged.count;i++) if (!OtherTcsIdle(staged.wake[i].Addr)) goto fault;
        retention[11]=Op8RscSend(&activeRsc,staged.wake,staged.count);
        if (retention[11]!=OP8_RSC_OK || activeRsc.Broken) goto fault;
        stageGeneration=0;
        retention[1]=0;retention[4]++;
        InterlockedExchange(&freeze,0);
    }
    st=STATUS_SUCCESS;goto done;
fault:
    retention[1]=2;
    railReady=FALSE;
    st=STATUS_DEVICE_HARDWARE_ERROR;
done:
    KeReleaseMutex(&railLock,FALSE);
    return st;
}
/* Actual ARC completions from this boot. */
/* A live video or display client can
 * raise a rail above the floor without preventing GPU admission. */
static BOOLEAN ArcReady(VOID)
{
    const OP8_RAIL *list[]={&fabric[1],&fabric[0],&activeRail};
    ULONG level[3];
    for (ULONG i=0;i<3;i++) {
        const OP8_RAIL *r=list[i];
        ULONG peak=r->Floor;
        for (ULONG j=0;j<OP8_RAIL_USERS;j++) peak=max(peak,r->Want[j]);
        if (!peak || peak>=r->Table.Count || r->Sent!=peak) return FALSE;
        level[i]=r->Table.Level[peak];
    }
    return level[0]>=max(level[1],level[2]) && level[1]>=256 && level[2]>=128;
}
BOOLEAN Op8FabricGpuReady(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1))
        return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=(!g_Op8Features.ExitFence || wakeSet.committed==Op8LpiCheckEpoch()) &&
        !freeze && railReady && fabricReady && !activeRsc.Broken &&
        activeRsc.Context && ArcReady() &&
        fabricState[8+3*RailSmmu]==256 && fabricState[9+3*RailSmmu]==256;
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
/* A peer can already hold a higher MMCX
 * level. Validate the shared ARC requests and the current voted corner. */
BOOLEAN Op8FabricMediaReady(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1))
        return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=(!g_Op8Features.ExitFence || wakeSet.committed==Op8LpiCheckEpoch()) &&
        !freeze && railReady && fabricReady && !activeRsc.Broken &&
        activeRsc.Context && ArcReady() &&
        fabricState[8+3*RailSmmu]==256 && fabricState[9+3*RailSmmu]==256;
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
VOID Op8FabricReport(ULONG *out)
{
    RtlZeroMemory(out,FABRIC_WORDS*sizeof(*out));
    if (!InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    RtlCopyMemory(out,fabricState,sizeof(fabricState));
    out[26]=fabric[0].Sent;out[27]=fabric[1].Sent;
    out[28]=activeRail.Sent;out[29]=activeRsc.Broken;
    KeReleaseMutex(&railLock,FALSE);
}
/* Keep the DSP's local parents on for its
 * whole lifetime. Do not infer a safe release from a client disappearing. */
static CALLBACK_FUNCTION DspVote;
static VOID DspVote(PVOID ctx,PVOID tag,PVOID data)
{
    UNREFERENCED_PARAMETER(ctx);
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    /* No new DSP start may race an
     * existing clock loan. A stopped worker requests passive recovery. */
    if ((ULONG_PTR)tag==OP8_WAKE_TAG) {
        Op8DspIdleEvent(OP8_WAKE_TAG);
        Op8DmaRevoke();return;
    }
    if ((ULONG_PTR)tag==OP8_QUIET_TAG || (ULONG_PTR)tag==OP8_PARK_ACK_TAG) {
        Op8DspIdleEvent((ULONG)(ULONG_PTR)tag);return;
    }
    if ((ULONG_PTR)tag!=0x44535031 || !data) return;
    KONA_DSP_VOTE *p=data;
    if (p->client<1 || p->client>2 || !g_Op8PublishedDevice || !g_Op8Features.AcceptDevices)
        return;
    if (p->addr[0]==cxTable.Addr && p->addr[1]==mxTable.Addr &&
        p->corner[0]==5 && p->corner[1]==5) {
        p->result=Op8FabricVote(p->client==1?RailAdsp:RailSlpi,256,256,0)?
            STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
        return;
    }
    if (p->addr[0]!=0x30030 || p->addr[1]!=0x30040 || p->corner[0]!=6 || p->corner[1]!=4 ||
        lcx.Addr!=p->addr[0] || lmx.Addr!=p->addr[1] || lcx.Count!=7 || lmx.Count!=5 ||
        lcx.Level[6]!=384 || lmx.Level[4]!=384) return;
    if (!BeginActive()) return;
    if (!freeze && railReady && fabricReady && !activeRsc.Broken) {
        if (!fabricState[30] && OtherTcsIdle(lmx.Addr) && OtherTcsIdle(lcx.Addr)) {
            OP8_RPMH_CMD local[2]={{lmx.Addr,4},{lcx.Addr,6}};
            ULONG st=Op8RscSend(&activeRsc,local,2);
            fabricState[31]=st;
            if (st==OP8_RSC_OK && !activeRsc.Broken) fabricState[30]=1;
            if (activeRsc.Broken) railReady=FALSE;
        }
        if (fabricState[30]) {
            fabricState[32]|=1u<<(p->client-1);p->result=STATUS_SUCCESS;
        }
    }
    EndActive();
}
static VOID StartBroker(VOID)
{
    if (!fabricReady || !railReady) return;
    UNICODE_STRING name;OBJECT_ATTRIBUTES attr;
    RtlInitUnicodeString(&name,KONA_RAIL_CHANNEL);
    InitializeObjectAttributes(&attr,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE|OBJ_PERMANENT,NULL,NULL);
    if (NT_SUCCESS(ExCreateCallback(&broker,&attr,TRUE,FALSE)))
        subscription=ExRegisterCallback(broker,DspVote,NULL);
}

/* Parked clients wake via this channel. */
BOOLEAN Op8DspBrokerReady(VOID)
{
    return broker && subscription && g_Op8Features.FabricVotes;
}

/* Passive preparation, never MMIO in
 * the high-IRQL PRE_EXECUTE or COMPLETE notification. Any later writer
 * invalidates the stamp even if it returns without touching hardware. */
BOOLEAN Op8ExitRefresh(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !edgeRsc.qualified ||
        !InterlockedCompareExchange(&railEnabled,1,1) || !Op8LpiAcquire()) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG64 after=Op8LpiCheckEpoch();
    LONG64 stamp=InterlockedCompareExchange64(&edgeRsc.serial,0,0);
    BOOLEAN ok=stamp && !edgeRsc.users && !freeze && railReady && fabricReady && Op8MmuEdgesDone() &&
        wakeSet.committed==after && !tcuBus.held && !ufsBus.live && !ioBus.physical &&
        !stageGeneration && !scan.pending && !scan.consumers && !Op8VideoPinned() &&
        RootStageLocked(stamp,after) && !edgeRsc.users && after==Op8LpiCheckEpoch() &&
        stamp==InterlockedCompareExchange64(&edgeRsc.serial,0,0);
    if (!ok) (void)RootRemoveLocked();
    if (ok) InterlockedExchange64(&edgeRsc.verifiedLpi,(LONG64)after);
    InterlockedExchange64(&edgeRsc.ready,ok?stamp:0);
    if (ok) InterlockedIncrement(&edgeRsc.confirmed);
    else InterlockedIncrement(&edgeRsc.late);
    KeReleaseMutex(&railLock,FALSE);
    Op8LpiRelease();
    return ok && Op8ExitReady();
}

/* A missing GCC vote after a real wake
 * makes the old software cache insufficient. Replay the full active
 * minima, in parent-first order, under the one APSS writer. No PDC
 * trigger, sleep array or unverified lower request is touched here.
 * Caller holds smLock and an LPI reference through the GCC readback. */
BOOLEAN Op8RestoreTcuFloor(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (!edgeRsc.qualified || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !InterlockedCompareExchange(&railEnabled,1,1)) return FALSE;
    if (!Op8LpiAcquire()) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=WakeReplayLocked(TRUE);
    EndActive();
    return ok;
}

/* Called only from PASSIVE under
 * smLock. This does not issue a fresh command on a status read. */
BOOLEAN Op8XoCurrent(VOID)
{
    if (!g_Op8Features.RootSets) return TRUE;
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=railEnabled && railReady && fabricReady && !activeRsc.Broken &&
        osc.requested && osc.last==OP8_RSC_OK && osc.epoch==Op8LpiCheckEpoch() &&
        wakeSet.committed==osc.epoch;
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
VOID Op8XoReport(ULONG *out)
{
    RtlZeroMemory(out,11*sizeof(ULONG));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG r[]={1,g_Op8Features.RootSets,osc.valid,osc.requested,osc.issued,
        osc.wakes,osc.failures,osc.last,(ULONG)osc.epoch,(ULONG)wakeSet.committed,
        (ULONG)Op8LpiCheckEpoch()};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseMutex(&railLock,FALSE);
}
