/* SPDX-License-Identifier: MIT
 *  Board EL2 profile. The host firmware
 * owns USB0 and PCIe2 together, and Pcie0Hold owns a separate Wi-Fi
 * bank. Never program SMMU state or accept an arbitrary bank. Derive
 * pages from MMU0's PnP resource. All callers serialize under smLock.
 */
#include "Op8DmaBoundary.h"
enum { HrUsb=1u<<DmaUsb,HrWifi=1u<<DmaWifi,HrModem=1u<<DmaModem,
       HrRadios=HrWifi|HrModem,HrClients=HrRadios|HrUsb,HrCore=16,HrUpper=32 };
enum { HrOk,HrNotReady,HrNoStream,HrWrongSlot,HrWrongBank,HrForeign,
       HrChanged,HrMap,HrFault,HrUnpaired,HrGone };
typedef struct {
    ULONG slot[4],bank[2],cbar[2],attr[2],sctlr[2],actlr[2];
} HOST_ROUTES;
static struct {
    HOST_ROUTES saved;
    ULONG64 ticket[DmaClients],upper,owner;
    ULONG pending,reason,arms,skipped,lost,checked,early,lower,core,upperDone;
    BOOLEAN before;
} hr;
static ULONG64 CurrentDmaTicket(ULONG);
static BOOLEAN HrEnabled(VOID)
{
    return g_Op8Features.UfsBranch && g_Op8Features.ExitFence;
}
static VOID HrLost(ULONG why)
{
    hr.reason=why;hr.lost++;
    sm.reason=26;sm.fault=TRUE;
}
static VOID HrClear(VOID)
{
    if (hr.pending) HrLost(HrGone);
    hr.pending=0;hr.owner=0;hr.upper=0;hr.before=FALSE;
    RtlZeroMemory(&hr.saved,sizeof(hr.saved));
    RtlZeroMemory(hr.ticket,sizeof(hr.ticket));
}
static ULONG HrBank(const APP_ROUTES *a,HOST_ROUTES *s,ULONG i)
{
    ULONG bank=s->bank[i];
    if (bank<57 || bank>(i?63u:61u) || bank>=(a->id1&255u) ||
        bank==a->stream[0].s2cr || bank==a->stream[1].s2cr) return HrWrongBank;
    ULONG cbar=0x1000+bank*4,attr=0x1800+bank*4;
    s->cbar[i]=Global(cbar);s->attr[i]=Global(attr);
    if (s->cbar[i]!=0x1f300u || s->attr[i]==MAXULONG) return HrWrongBank;
    ULONG start=PAGE_SIZE*(2u<<((a->id1>>28)&7u));
    if (start!=routes.bytes/2 || bank>=(routes.bytes-start)/PAGE_SIZE) return HrMap;
    PHYSICAL_ADDRESS pa=routes.base;
    pa.QuadPart+=start+bank*PAGE_SIZE;
    volatile ULONG *page=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
    if (!page) return HrMap;
    ULONG why=HrChanged;
    if (TcuOn() && GlobalQuiet() && Global(cbar)==s->cbar[i] && Global(attr)==s->attr[i]) {
        s->sctlr[i]=UfsBankWord(page,0);s->actlr[i]=UfsBankWord(page,4);
        KeMemoryBarrier();
        if (s->sctlr[i]!=0x009f0000u || s->actlr[i]==MAXULONG) why=HrWrongBank;
        else if (!UfsQuiet(page)) why=HrFault;
        else if (UfsBankWord(page,0)==s->sctlr[i] && Global(cbar)==s->cbar[i] &&
                 Global(attr)==s->attr[i]) why=HrOk;
    }
    MmUnmapIoSpace((PVOID)page,PAGE_SIZE);
    return why;
}
static ULONG HrRead(const APP_ROUTES *a,HOST_ROUTES *s)
{
    static const ULONG sid[]={0,0x1d00,0x1d01,0x1c00,0x1c01};
    static const ULONG rule[]={0x80000000u,0x80001d00u,0x80001d01u,0x807f1c00u};
    if (!UfsPaired() || routes.bytes!=0x100000 || PAGE_SIZE!=4096 || !Op8TcuBusHeld() ||
        !TcuOn() || !GlobalQuiet() || a->id0!=0x7c017e96u || a->id1!=0x6000005fu ||
        (a->scr&9u) || !(a->scr&(1u<<10)) || Global(0)!=a->scr) return HrNotReady;
    RtlZeroMemory(s,sizeof(*s));
    for (ULONG k=0;k<RTL_NUMBER_OF(sid);k++) {
        ULONG n=0;
        while (n<RTL_NUMBER_OF(appSid) && appSid[n]!=sid[k]) n++;
        if (n==RTL_NUMBER_OF(appSid) || !(a->matched&(1u<<n))) return HrNoStream;
        ULONG slot=a->stream[n].slot,bank=a->stream[n].s2cr;
        if (a->stream[n].smr!=rule[min(k,3u)] || slot>=(a->id0&255u) ||
            (k<3 && (slot<64 || slot>126)) || (k==4 && slot!=s->slot[3])) return HrWrongSlot;
        if (!k || k==3) s->bank[k==3]=bank;
        if (bank!=s->bank[k>=3] || bank<57 || bank>63) return HrWrongBank;
        if (k<4) s->slot[k]=slot;
    }
    if (s->bank[0]==s->bank[1]) return HrWrongBank;
    /* Reject another stream reaching either bank, including a
     * conflicting subrange hidden by the Wi-Fi mask. */
    ULONG found=0;
    for (ULONG k=0;k<(a->id0&255u);k++) {
        ULONG m=Global(0x800+4*k);
        if (m==MAXULONG) return HrChanged;
        if (!(m&0x80000000u)) continue;
        ULONG b=Global(0xc00+4*k);
        if (b==MAXULONG || Global(0x800+4*k)!=m) return HrChanged;
        ULONG j=0;
        while (j<4 && s->slot[j]!=k) j++;
        if (j<4) {
            if (m!=rule[j] || b!=s->bank[j==3]) return HrChanged;
            found|=1u<<j;
        } else if ((b&0x300ffu)==s->bank[0] || (b&0x300ffu)==s->bank[1] ||
                   !((m^0x1c00u)&~((m>>16)|0x7fu)&0x7fffu)) return HrForeign;
    }
    if (found!=15) return HrNoStream;
    for (ULONG i=0;i<2;i++) {
        ULONG why=HrBank(a,s,i);
        if (why!=HrOk) return why;
    }
    KeMemoryBarrier();
    if (!TcuOn() || !GlobalQuiet() || Global(0)!=a->scr || Global(0x20)!=a->id0)
        return HrChanged;
    KeMemoryBarrier();
    return HrOk;
}
static BOOLEAN HrCollect(const APP_ROUTES *known,BOOLEAN establish)
{
    APP_ROUTES a;
    HOST_ROUTES first,again;
    ULONG why=HrNotReady;
    if (!HrEnabled()) return TRUE;
    if (sm.fault || tcu.active || tcReq.debt || !Op8LpiAcquire()) goto done;
    if (known || ReadRoutes(&a)==RouteOk) {
        why=HrRead(known?known:&a,&first);
        if (why==HrOk) {
            why=ReadRoutes(&a)==RouteOk?HrRead(&a,&again):HrChanged;
            if (why==HrOk && !RtlEqualMemory(&first,&again,sizeof(first))) why=HrChanged;
        }
    }
    if (why==HrOk) {
        BOOLEAN compare=hr.pending || hr.before || !establish;
        if (compare && (hr.upper!=storageCb.ticket || hr.owner!=routes.owner ||
            !RtlEqualMemory(&hr.saved,&first,sizeof(first)))) why=HrChanged;
        if (why==HrOk && !compare) {
            hr.saved=first;hr.upper=storageCb.ticket;hr.owner=routes.owner;
        }
    }
    Op8LpiRelease();
done:
    hr.reason=why;
    if (why==HrOk) {hr.checked++;return TRUE;}
    if (hr.pending) HrLost(why);
    else hr.skipped++;
    return FALSE;
}
static BOOLEAN HrPrepare(const APP_ROUTES *a,ULONG clients)
{
    if (!HrEnabled()) return TRUE;
    for (ULONG i=DmaUsb;i<DmaClients;i++) if (clients&(1u<<i)) {
        ULONG64 key=CurrentDmaTicket(i);
        if (!key || ((hr.pending&(1u<<i)) && key!=hr.ticket[i])) {
            if (hr.pending&(1u<<i)) HrLost(HrUnpaired);
            else {hr.reason=HrUnpaired;hr.skipped++;}
            return FALSE;
        }
        hr.ticket[i]=key;
    }
    return HrCollect(a,TRUE);
}
static VOID HrArm(ULONG bits)
{
    if (HrEnabled()) {hr.pending|=bits;hr.arms++;}
}
static BOOLEAN HrCheck(ULONG bit,const APP_ROUTES *a,BOOLEAN consume)
{
    if (!(hr.pending&bit)) return TRUE;
    for (ULONG i=DmaUsb;i<DmaClients;i++) if (bit==(1u<<i) && hr.ticket[i]!=CurrentDmaTicket(i)) {
        HrLost(HrUnpaired);return FALSE;
    }
    if (!HrCollect(a,FALSE)) return FALSE;
    if (!consume) {hr.early++;return TRUE;}
    hr.pending&=~bit;
    if (bit==HrCore) hr.core++;
    else if (bit==HrUpper) hr.upperDone++;
    else hr.lower++;
    return TRUE;
}
VOID Op8HostRouteReport(ULONG *out)
{
    EnterSm();
    ULONG r[]={1,HrEnabled(),hr.before,hr.pending,hr.reason,hr.arms,hr.checked,
        hr.skipped,hr.lost,hr.early,hr.core,hr.upperDone,hr.lower};
    RtlCopyMemory(out,r,sizeof(r));
    LeaveSm();
}
