/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
#include "channel.h"
static struct aq_channel Qr;
static ULONG QrObservedTick, QrPublished;
static ULONG QrLastPackets, QrLastFrames, QrLastInvalid, QrLastDrop;
static ULONGLONG QrSessionTime;
static bool QrEmit(void *p,uint16_t c,uint16_t id,uint32_t arg,const void *body,unsigned len)
{
    UNREFERENCED_PARAMETER(p);
    /* Keep room for a maximum APR transfer (1000-byte payload) and
       its control/credit frames. Retry QRTR work on the next RX-pump tick. */
    ULONG h=S32(LinkDesc+4), t=S32(LinkDesc);
    if (!RingOk(LinkTxSize,h,t) || LinkTxSize-RingUsed(LinkTxSize,h,t)<1152+((8+len+7)&~7u))
        return false;
    return GlEmit(c,id,arg,body,len)!=FALSE;
}
/* Only the boot/service loop calls this; ring/PCM period completions do not
 * synchronously write registry telemetry. All fields describe this edge. */
static VOID QrPublish(BOOLEAN force)
{
#ifdef OP8_QRTR_EDGE
    struct qr_snapshot view;
    if(!QrApi.snapshot(QrToken,&view))return;
#define QR_DIRECTORY view
#else
#define QR_DIRECTORY Qr.directory
#endif
    if(!force && QrPublished==Qr.changed && QrLastPackets==Qr.packets && QrLastFrames==Qr.sent &&
       QrLastInvalid==Qr.invalid && QrLastDrop==QR_DIRECTORY.dropped) return;
    typedef struct {
        ULONG version, size;
        ULONGLONG sessionTime, measuredTime;
        ULONG generation, up, closing, opensLost, local, remote, peerNode;
        ULONG live, changes, dropped, invalid, rx, tx, resumes, announces;
        struct { ULONG service, instance, node, port; } servers[OP8_QRTR_SERVERS];
    } QR_STATS;
    QR_STATS data={0};
    LARGE_INTEGER t; KeQuerySystemTimePrecise(&t);
    if (!QrSessionTime) QrSessionTime=(ULONGLONG)t.QuadPart;
    data.version=1;data.sessionTime=QrSessionTime;data.measuredTime=(ULONGLONG)t.QuadPart;
    data.generation=Qr.generation;data.up=Qr.up;data.closing=Qr.closing;data.opensLost=Qr.closes;
    data.local=Qr.lcid;data.remote=Qr.rcid;data.peerNode=Qr.peer_node;
    data.changes=QR_DIRECTORY.changes;data.dropped=QR_DIRECTORY.dropped;data.invalid=Qr.invalid;
    data.rx=Qr.packets;data.tx=Qr.sent;data.resumes=Qr.resumes;data.announces=Qr.announces;
    for(unsigned i=0;i<OP8_QRTR_SERVERS;++i) {
        const struct op8_qrtr_server *r=&QR_DIRECTORY.servers[i];
        if(!r->present)continue;
        ULONG ix=data.live++;
        data.servers[ix].service=r->service;data.servers[ix].instance=r->instance;
        data.servers[ix].node=r->node;data.servers[ix].port=r->port;
    }
    data.size=FIELD_OFFSET(QR_STATS,servers)+data.live*sizeof(data.servers[0]);
    if(NT_SUCCESS(RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE,ServiceKey->Buffer,L"QrtrDirectoryV1",
                                         REG_BINARY,&data,data.size))) {
        QrPublished=Qr.changed; QrLastPackets=Qr.packets;QrLastFrames=Qr.sent;
        QrLastInvalid=Qr.invalid;QrLastDrop=QR_DIRECTORY.dropped;
    }
#undef QR_DIRECTORY
}
static VOID QrObserve(VOID)
{
    ULONG now=Ms();
    if ((LONG)(now-QrObservedTick)<0) return;
    QrObservedTick=now+1000;
    ULONG recycle=0,zero=0;
    RTL_QUERY_REGISTRY_TABLE query[2]={0};
    query[0].Flags=RTL_QUERY_REGISTRY_DIRECT|RTL_QUERY_REGISTRY_TYPECHECK;
    query[0].Name=L"QrtrCloseGeneration";query[0].EntryContext=&recycle;
    query[0].DefaultType=(REG_DWORD<<RTL_QUERY_REGISTRY_TYPECHECK_SHIFT)|REG_DWORD;
    query[0].DefaultData=&zero;query[0].DefaultLength=sizeof(zero);
    if(NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE,ServiceKey->Buffer,query,NULL,NULL)) &&
       recycle && Qr.up && recycle==Qr.generation) {
        Put(L"QrtrCloseGeneration",0); aq_close(&Qr);
    }
    if(G.broken && Qr.up)aq_close(&Qr);
    QrPublish(FALSE);
}
static VOID QrEnd(VOID)
{
    if(!Qr.emit)return;
    Qr.up=false;Qr.closing=false;Qr.peer_node=0;
    op8_qrtr_forget(&Qr.directory,0,true);++Qr.changed;
    QrPublish(TRUE);
}
