/* SPDX-License-Identifier: MIT
 *  DRV2 boot-time floor for the matched OS profile.
 * Keep this client alive. Never infer a transfer from an idle TCS slot.
 * Protocol declarations are taken from the board's CxVote.c at build time.
 */
#include "ArcProtocol.h"
#include "PepPublisher.h"
typedef struct {
    UINT32 address,corner,request;
} OP8_ARC_ROW;
typedef struct {
    UINT32 version,drv,complete,level;
    OP8_ARC_ROW cx,mx;
} OP8_ARC_STATE;
typedef char ARC_WIRE_SIZE[sizeof(OP8_ARC_STATE)==40?1:-1];
static OP8_ARC_STATE arc;
static BOOLEAN attempted;
/* ARV1 is immutable after the first hold.
 * The row order is MX, CX, MMCX like RSV3, not RHV1. */
static UINT32 priorArc[16];
CONST UINT32 *Op8ArcPrior(VOID) { return priorArc; }
#ifdef OP8_ROOT_SETS
static EFI_STATUS CollectPrior(EFI_BOOT_SERVICES *,Rpmh *,CmdDb *);
#endif
#ifdef OP8_ROOT_SETS
/* The MMU1 and TCU clock descriptors
 * both link to rail_xo. Command data is the cmd-db index, not the
 * clock driver's logical client request. Keep this client alive. */
static BOOLEAN rootSelected;
static OP8_ARC_ROW xo;
static BOOLEAN xoHeld;
BOOLEAN Op8XoReceipt(UINT32 *addr,UINT32 *index,UINT32 *request)
{
    if (!rootSelected || !xoHeld) return FALSE;
    *addr=xo.address;*index=xo.corner;*request=xo.request;
    return TRUE;
}
static EFI_STATUS ResolveXo(CmdDb *db)
{
    UINT8 data[32]={0},n=sizeof(data);
    UINT32 err=0;
    EFI_STATUS s=db->QueryAddr(db,"xo.lvl",&xo.address);
    if (EFI_ERROR(s)) return s;
    if (xo.address!=0x300a0u) return EFI_UNSUPPORTED;
    s=db->QueryAuxData(db,"xo.lvl",&n,data,&err);
    if (EFI_ERROR(s)) return s;
    if (err || n<8 || (n&1) || n>sizeof(data)) return EFI_COMPROMISED_DATA;
    static const UINT8 levels[]={0,0,32,0,80,0,128,0};
    for (UINTN i=0;i<n;i++)
        if (data[i]!=(i<sizeof(levels)?levels[i]:0)) return EFI_UNSUPPORTED;
    xo.corner=3;
    return EFI_SUCCESS;
}
#endif

static EFI_STATUS Resolve(CmdDb *db,CONST CHAR8 *name,OP8_ARC_ROW *row)
{
    UINT8 aux[64]={0},length=sizeof(aux);
    UINT32 err=0;
    EFI_STATUS s=db->QueryAddr(db,name,&row->address);
    if (EFI_ERROR(s)) return s;
    if ((row->address>>16)!=3 || (row->address&3) || row->address==0x30080)
        return EFI_UNSUPPORTED;
    s=db->QueryAuxData(db,name,&length,aux,&err);
    if (EFI_ERROR(s)) return s;
    if (err || length<12 || length>32 || (length&1) || aux[0] || aux[1])
        return EFI_COMPROMISED_DATA;
    UINT32 prior=0;
    BOOLEAN padding=FALSE;
    for (UINT32 i=1;i<length/2;i++) {
        UINT32 level=aux[2*i]|((UINT32)aux[2*i+1]<<8);
        if (!level) {padding=TRUE;continue;}
        if (padding || level<=prior) return EFI_COMPROMISED_DATA;
        if (level==arc.level) row->corner=i;
        prior=level;
    }
    return row->corner==5?EFI_SUCCESS:EFI_UNSUPPORTED;
}
static EFI_STATUS Hold(Rpmh *rpm,VOID *client,OP8_ARC_ROW *row)
{
    EFI_STATUS s=rpm->Issue(client,0,TRUE,row->address,row->corner,&row->request);
    if (EFI_ERROR(s)) return s;
    if (row->request) return rpm->Churn(client,row->request);
    return EFI_SUCCESS;
}
EFI_STATUS Op8HoldFabric(EFI_BOOT_SERVICES *bs)
{
    if (!bs || !bs->LocateProtocol) return EFI_INVALID_PARAMETER;
    if (attempted) return arc.complete==3?EFI_SUCCESS:EFI_ALREADY_STARTED;
    attempted=TRUE;
    CmdDb *db=NULL;
    Rpmh *rpm=NULL;
    VOID *client=NULL;
    BOOLEAN valid=FALSE;
    EFI_STATUS s=bs->LocateProtocol(&DbGuid,NULL,(VOID **)&db);
    if (EFI_ERROR(s)) return s;
    s=bs->LocateProtocol(&RpmGuid,NULL,(VOID **)&rpm);
    if (EFI_ERROR(s)) return s;
    if (!db || db->Revision!=0x10000 || !db->QueryAddr || !db->QueryAuxData ||
        !rpm || rpm->Revision!=0x10001 || !rpm->Valid || !rpm->Create ||
        !rpm->Issue || !rpm->Churn) return EFI_UNSUPPORTED;
    arc.version=1;arc.drv=2;arc.level=256;
    s=Resolve(db,"cx.lvl",&arc.cx);
    if (EFI_ERROR(s)) return s;
    s=Resolve(db,"mx.lvl",&arc.mx);
    if (EFI_ERROR(s)) return s;
    if (arc.cx.address!=0x30000 || arc.mx.address!=0x30010) return EFI_UNSUPPORTED;
    s=rpm->Valid(arc.drv,&valid);
    if (EFI_ERROR(s) || !valid) return EFI_UNSUPPORTED;
    s=rpm->Create(arc.drv,"op8_fabric",&client);
    if (EFI_ERROR(s) || !client) return EFI_DEVICE_ERROR;
#ifdef OP8_ROOT_SETS
    if (rootSelected) {
        s=CollectPrior(bs,rpm,db);
        if (EFI_ERROR(s)) return s;
        s=ResolveXo(db);
        if (EFI_ERROR(s)) return s;
        s=Hold(rpm,client,&xo);
        if (EFI_ERROR(s)) return s;
        xoHeld=TRUE;
    }
#endif
    s=Hold(rpm,client,&arc.mx);
    if (EFI_ERROR(s)) return s;
    arc.complete=2;
    s=Hold(rpm,client,&arc.cx);
    if (EFI_ERROR(s)) return s;
    arc.complete=3;
    return EFI_SUCCESS;
}
CONST VOID *Op8ArcHandoff(VOID)
{
    return arc.complete==3?&arc:NULL;
}

#include "DisplayFloor.inc"
