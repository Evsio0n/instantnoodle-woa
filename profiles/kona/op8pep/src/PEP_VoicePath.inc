/* SPDX-License-Identifier: MIT
 *  Verify the specific nonsecure banks
 * programmed for IN2010 by StreamRoutes and HostRoutes. No translation
 * writes. The owner of the physical allocation separately pins each page.
 */
#include "Op8VoiceRoute.h"
static BOOLEAN VoiceControlWord(ULONG offset,ULONG *value)
{
    if (offset<4096 || offset>0x100000-4 || (offset&3u)) return FALSE;
    PHYSICAL_ADDRESS address;
    address.QuadPart=0x15000000ULL+offset;
    PULONG p=MmMapIoSpaceEx(address,sizeof(*p),PAGE_READONLY|PAGE_NOCACHE);
    if (!p) return FALSE;
    *value=READ_REGISTER_ULONG(p);
    MmUnmapIoSpace(p,sizeof(*p));
    return *value!=MAXULONG;
}
static BOOLEAN VoiceSnapshot(OP8_VOICE_ROUTE *v,ULONG64 key)
{
    static const ULONG sid[]={0x1801,0x1d00,0x1d01};
    APP_ROUTES table;
    if (!routes.page || routes.epoch || routes.owner!=tcu.owner ||
        !VideoPathLocked() || ReadRoutes(&table)!=RouteOk || table.id0!=0x7c017e96u ||
        !(table.scr&(1u<<10)) || (table.id1&(1u<<31))) return FALSE;
    ULONG cb0=4096u*(2u<<((table.id1>>28)&7u));
    if (cb0!=0x80000u) return FALSE;
    v->modem=key;v->apps=tcu.owner;
    for (ULONG i=0;i<RTL_NUMBER_OF(sid);i++) {
        ULONG j=0;
        while (j<RTL_NUMBER_OF(appSid) && appSid[j]!=sid[i]) j++;
        if (j==RTL_NUMBER_OF(appSid) || !(table.matched&(1u<<j))) return FALSE;
        ULONG slot=table.stream[j].slot,bank=table.stream[j].s2cr&255u;
        if (slot<64 || slot>126 || bank<57 || bank>61 ||
            table.stream[j].smr!=(0x80000000u|sid[i]) ||
            (table.stream[j].s2cr&0x300ffu)!=bank) return FALSE;
        ULONG cbar,sctlr;
        if (!VoiceControlWord(4096+bank*4,&cbar) ||
            cbar!=(i?0x1f300u:0x1f000u) ||
            !VoiceControlWord(cb0+bank*4096,&sctlr) ||
            sctlr!=(i?0x009f0000u:0xe0u) ||
            Global(0x800+slot*4)!=table.stream[j].smr ||
            Global(0xc00+slot*4)!=table.stream[j].s2cr) return FALSE;
        v->slot[i]=slot;v->bank[i]=bank;
    }
    return v->bank[1]==v->bank[2] && v->bank[0]!=v->bank[1] &&
        GlobalQuiet() && TcuOn() && Global(0)==table.scr;
}
static NTSTATUS VoiceRouteRead(PVOID ctx,ULONG64 key,OP8_VOICE_ROUTE *out)
{
    if (!out || !key || KeGetCurrentIrql()!=PASSIVE_LEVEL || !g_Op8Features.VoicePath)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(out,sizeof(*out));
    if (!Op8LpiAcquire()) return STATUS_DEVICE_BUSY;
    OP8_VOICE_ROUTE a={0},b={0};
    NTSTATUS result=STATUS_DEVICE_NOT_READY;
    EnterSm();
    if (MasterBound(ctx,DmaModem,key) && ctx==g_Op8PublishedDevice &&
        (dma.awake&(1u<<DmaModem)) && !dma.reservation && !dma.restarting &&
        !sm.fault && !tcu.active && !Op8FabricFrozen() &&
        VoiceSnapshot(&a,key) && VoiceSnapshot(&b,key) &&
        RtlEqualMemory(&a,&b,sizeof(a))) {
        *out=a;result=STATUS_SUCCESS;
    }
    LeaveSm();Op8LpiRelease();
    return result;
}
