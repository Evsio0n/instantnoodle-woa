/* SPDX-License-Identifier: MIT
 *  Application processor DRV2 display minimum.
 * Read RpmhDxe's cache, never infer a floor from a stale AMC packet.
 * This is a final board-handoff sample, not a permanent firmware lock.
 * No pointer is published. Opt-in only, for a sole Windows DRV2 voter.
 */
/* Only the exit587 BDS links this
 * explicit selection before recording its board handoff. */
#ifdef OP8_ROOT_SETS
VOID Op8SelectRootCache(VOID) {rootSelected=TRUE;}
#endif
#if defined(OP8_VIDEO_FLOOR_ONLY) && (!defined(OP8_SCAN_BCM) || defined(OP8_ROOT_SETS))
#error Video-only snapshot requires active BCM reads without sleep, wake or TCU selection
#endif
#ifdef OP8_SCAN_BCM
typedef EFI_STATUS (EFIAPI *FIND_COMMAND)(UINT32,VOID **);
typedef struct {
    EFI_MEMORY_DESCRIPTOR *data;
    UINTN bytes,stride;
} OP8_FW_MAP;
static BOOLEAN InDxeRange(CONST OP8_FW_MAP *map,UINTN p,UINTN len,BOOLEAN allowCode)
{
    if (!p || (p&7) || !len || p>MAX_UINTN-len) return FALSE;
    for (UINTN off=0;off<map->bytes;off+=map->stride) {
        EFI_MEMORY_DESCRIPTOR *d=(VOID *)((UINT8 *)map->data+off);
        if ((d->Type!=EfiBootServicesData && !(allowCode && d->Type==EfiBootServicesCode)) ||
            d->NumberOfPages>(MAX_UINTN>>12) ||
            p<d->PhysicalStart || (d->Attribute&EFI_MEMORY_RP)) continue;
        UINTN bytes=(UINTN)d->NumberOfPages<<12;
        if (len<=bytes && p-d->PhysicalStart<=bytes-len) return TRUE;
    }
    return FALSE;
}
/* RpmhDxe 166f49bd allocates the command
 * array (0x3270) and nodes (0x4bd4) through 0xa5bc. The DAL allocator
 * stores the size in a four-byte prefix and returns allocation + 4.
 * Only the cache payload may therefore be four bytes off an eight-byte
 * boundary. Keep descriptor type, extent and read protection checks.
 * A 24-byte command can be an interior array element, not a pool base. */
static BOOLEAN InPool(CONST OP8_FW_MAP *map,UINTN p,UINTN len)
{
#ifdef OP8_VIDEO_FLOOR_ONLY
    if ((p&7)==4) {
        if (p<=4 || len>MAX_UINTN-4 || !InDxeRange(map,p-4,len+4,FALSE)) return FALSE;
        if (len==0x48 && *(volatile UINT32 *)(p-4)!=0x48) return FALSE;
        return TRUE;
    }
#endif
    return InDxeRange(map,p,len,FALSE);
}
static BOOLEAN ReadDrvLink(UINTN ptr,UINTN *result)
{
    /* MS little-endian ARM64. Never dereference a misaligned UINTN.
     * Sample both halves twice at TPL_NOTIFY, then validate each target. */
    volatile CONST UINT32 *words=(volatile CONST UINT32 *)ptr;
    UINT32 lo=words[0],hi=words[1];
    if (words[0]!=lo || words[1]!=hi) return FALSE;
    *result=((UINTN)hi<<32)|lo;
    return TRUE;
}
enum {
    BwUnused, BwOk, BwFindError, BwAbsent, BwCommandRange, BwWrongKey,
    BwOtherDrv, BwNodeRange, BwDuplicate, BwPending, BwNoSent, BwNoActive,
    BwDirty, BwDifferent, BwListLimit, BwChanged, BwLinkChanged, BwControlMismatch
};
static BOOLEAN DrvResult(UINT8 *trace,UINT8 flags,UINT8 reason)
{
    if (trace) *trace=(UINT8)(flags|reason);
    return reason==BwOk;
}
#ifdef OP8_VIDEO_FLOOR_ONLY
/* BWD1 is separate from every input to Windows power policy. It contains
 * only version, progress, valid bits, and two result bytes per path. */
static UINT8 videoTrace[20];
VOID Op8VideoTrace(UINT8 *to)
{
    for (UINTN k=0;k<sizeof(videoTrace);k++) to[k]=videoTrace[k];
}
#endif
/* XBL dcb92579, Find 1748 -> 2bfc. Per-DRV list at +8, next +40.
 * 4cf0 compares valid active and submitted requests, 4fd0 records
 * the last dispatch. A missing node is unknown, never an implicit zero. */
static BOOLEAN ReadDrVChecked(CONST OP8_FW_MAP *map,FIND_COMMAND find,UINT32 addr,UINT32 *value,UINT32 *retained,UINT32 *explicitRows,UINT8 *trace)
{
    VOID *cmd=NULL;
    UINT8 flags=0;
    if (find(addr,&cmd)!=EFI_SUCCESS) return DrvResult(trace,flags,BwFindError);
    if (!cmd) return DrvResult(trace,flags,BwAbsent);
    if (((UINTN)cmd&7)==4) flags|=0x40;
    if (!InPool(map,(UINTN)cmd,24)) return DrvResult(trace,flags,BwCommandRange);
    if (*(volatile UINT32 *)cmd!=addr) return DrvResult(trace,flags,BwWrongKey);
    UINTN node;
    if (!ReadDrvLink((UINTN)cmd+8,&node)) return DrvResult(trace,flags,BwLinkChanged);
    BOOLEAN found=FALSE;
    for (UINTN n=0;node && n<16;n++) {
        if ((node&7)==4) flags|=0x80;
        if (!InPool(map,node,0x48)) return DrvResult(trace,flags,BwNodeRange);
        volatile UINT32 *d=(volatile UINT32 *)node;
        if (d[0]==2) {
            if (found) return DrvResult(trace,flags,BwDuplicate);
            if (d[1]) return DrvResult(trace,flags,BwPending);
            if (*(volatile UINT8 *)(node+0x10)!=1) return DrvResult(trace,flags,BwNoSent);
            if (*(volatile UINT8 *)(node+0x1c)!=1) return DrvResult(trace,flags,BwNoActive);
            if (d[8]) return DrvResult(trace,flags,BwDirty);
            UINT32 sent=d[3];
            if (sent!=d[6]) return DrvResult(trace,flags,BwDifferent);
            *value=sent;
            if (retained) {
                /* XBL 4cf0 and 4f80. A valid
                 * sleep or wake row is not interchangeable with active.
                 * Reject special/indirect rows, never follow their pointers. */
                if (explicitRows) *explicitRows=0;
                retained[0]=retained[1]=*value;
                for (UINTN i=0;i<2;i++) {
                    volatile UINT32 *row=d+9+3*i;
                    UINT8 valid=*(volatile UINT8 *)(row+1);
                    UINT32 state=row[2];
                    if (valid>1 || state==1 || state==3 || state>4 ||
                        (state==4 && (i==0 || valid)) || (!valid && state==2)) return FALSE;
                    if (valid) {
                        retained[i]=row[0];
                        if (explicitRows) *explicitRows|=1u<<i;
                    }
                }
            }
            if (d[1] || d[6]!=*value || d[3]!=*value || d[8] ||
                *(volatile UINT8 *)(node+0x10)!=1 || *(volatile UINT8 *)(node+0x1c)!=1)
                return DrvResult(trace,flags,BwChanged);
            found=TRUE;
        }
        if (!ReadDrvLink(node+0x40,&node)) return DrvResult(trace,flags,BwLinkChanged);
    }
    return DrvResult(trace,flags,node?BwListLimit:found?BwOk:BwOtherDrv);
}
static BOOLEAN ReadDrV(CONST OP8_FW_MAP *map,FIND_COMMAND find,UINT32 addr,UINT32 *value,UINT32 *retained,UINT32 *explicitRows)
{
    return ReadDrVChecked(map,find,addr,value,retained,explicitRows,NULL);
}
static BOOLEAN ActiveDrV(CONST OP8_FW_MAP *map,FIND_COMMAND find,UINT32 addr,UINT32 *value,UINT32 *retained)
{
    return ReadDrV(map,find,addr,value,retained,NULL);
}
static BOOLEAN KnownRpm(Rpmh *rpm)
{
    /* Qualify the exact protocol layout as well as its revision. */
    UINTN base=(UINTN)rpm-0xe0d8;
    return rpm && !(base&0xfff) && rpm->Revision==0x10001 &&
        (UINTN)rpm->Init==base+0x15a4 && (UINTN)rpm->Valid==base+0x15bc &&
        (UINTN)rpm->Create==base+0x16bc && (UINTN)rpm->Find==base+0x1748 &&
        (UINTN)rpm->Churn==base+0x179c && (UINTN)rpm->Issue==base+0x1860;
}
/* Use only the known SM8250 RpmhDxe
 * layout (dcb92579). Validate the relocated pointers at every step.
 * An observed slot partition never establishes ownership of a slot. */
static BOOLEAN TcuLayout(CONST OP8_FW_MAP *map,Rpmh *rpm,UINT32 *out)
{
    UINTN b=(UINTN)rpm-0xe0d8;
    if (!KnownRpm(rpm) || b>MAX_UINTN-0xf000 ||
        !InDxeRange(map,b+0xbed0,0x40,TRUE) || !InDxeRange(map,b+0xe1d0,0x38,TRUE) ||
        !InDxeRange(map,b+0xe5f8,0x38,TRUE) ||
        *(volatile UINTN *)(b+0xbef8)!=b+0xbed0 || *(volatile UINT32 *)(b+0xbed0)!=1 ||
        *(volatile UINTN *)(b+0xbef0)!=b+0xe1d8 || *(volatile UINTN *)(b+0xe200)!=b+0xe1d0 ||
        *(volatile UINTN *)(b+0xe1d0)!=b+0xbf00 || *(volatile UINT8 *)(b+0xe620)) return FALSE;
    volatile UINT32 *desc=(volatile UINT32 *)(b+0xe1d8);
    volatile UINT32 *slots=(volatile UINT32 *)(b+0xbf00);
    if (desc[0]!=2 || desc[1]!=2 || desc[6]!=8 || desc[7]!=16 || desc[8]!=1 ||
        slots[0]!=2 || slots[1]!=5 || slots[2]!=2) return FALSE;
    out[0]=1;out[1]=desc[0];out[2]=desc[6];out[3]=desc[7];
    out[4]=slots[2];out[5]=slots[1];
    return TRUE;
}
/* Each capture gets its own memory map.
 * Allocate before raising TPL and never reuse an earlier pool pointer. */
static BOOLEAN OpenDxeMap(EFI_BOOT_SERVICES *bs,OP8_FW_MAP *out)
{
    if (!bs || !bs->GetMemoryMap || !bs->AllocatePool || !bs->FreePool ||
        !bs->RaiseTPL || !bs->RestoreTPL) return FALSE;
    OP8_FW_MAP map={0};
    UINTN key=0;
    UINT32 version=0;
    if (bs->GetMemoryMap(&map.bytes,NULL,&key,&map.stride,&version)!=EFI_BUFFER_TOO_SMALL ||
        !map.bytes || map.bytes>0x80000 || map.stride<sizeof(EFI_MEMORY_DESCRIPTOR) ||
        map.stride>256) return FALSE;
    UINTN cap=map.bytes+16*map.stride;
    if (EFI_ERROR(bs->AllocatePool(EfiBootServicesData,cap,(VOID **)&map.data))) return FALSE;
    map.bytes=cap;
    if (bs->GetMemoryMap(&map.bytes,map.data,&key,&map.stride,&version)==EFI_SUCCESS &&
        map.bytes<=cap && map.stride>=sizeof(EFI_MEMORY_DESCRIPTOR) && !(map.stride&7) &&
        map.bytes && !(map.bytes%map.stride) && version==EFI_MEMORY_DESCRIPTOR_VERSION) {
        *out=map;
        return TRUE;
    }
    (void)bs->FreePool(map.data);
    return FALSE;
}
#ifdef OP8_ROOT_SETS
/* IN2010 cmd-db. An index is local to a
 * table. In particular 384 is index 5 for MMCX but index 7 for MX. */
static EFI_STATUS CollectPrior(EFI_BOOT_SERVICES *bs,Rpmh *rpm,CmdDb *db)
{
    static CONST UINT32 addrs[]={0x30010,0x30000,0x30080};
    static CONST CHAR8 names[][9]={"mx.lvl","cx.lvl","mmcx.lvl"};
    static CONST UINT16 levels[3][9]={
        {0,16,128,192,224,256,320,384,416},
        {0,16,64,128,192,256,320,384,416},
        {0,64,128,192,256,384}
    };
    static CONST UINT32 count[]={9,9,6};
    if (!KnownRpm(rpm) || arc.mx.address!=addrs[0] || arc.cx.address!=addrs[1])
        return EFI_UNSUPPORTED;
    for (UINTN i=0;i<3;i++) {
        UINT32 addr=0,err=0;
        UINT8 aux[32]={0},n=sizeof(aux);
        if (EFI_ERROR(db->QueryAddr(db,names[i],&addr)) || addr!=addrs[i] ||
            EFI_ERROR(db->QueryAuxData(db,names[i],&n,aux,&err)) ||
            err || n<count[i]*2 || (n&1) || n>sizeof(aux)) return EFI_UNSUPPORTED;
        for (UINTN j=0;j<n/2;j++) {
            UINT32 level=aux[j*2]|((UINT32)aux[j*2+1]<<8);
            if (level!=(j<count[i]?levels[i][j]:0)) return EFI_UNSUPPORTED;
        }
    }
    OP8_FW_MAP map={0};
    if (!OpenDxeMap(bs,&map)) return EFI_NOT_READY;
    UINT32 value[16]={1,2,3,7},layout[6]={0},peak[3]={0};
    EFI_TPL tpl=bs->RaiseTPL(TPL_NOTIFY);
    BOOLEAN ok=TcuLayout(&map,rpm,layout);
    for (UINTN pass=0;ok && pass<2;pass++) for (UINTN i=0;i<3;i++) {
        UINT32 row[4]={addrs[i],0,0,0},mask=0,*to=value+4+4*i;
        if (!ReadDrV(&map,(FIND_COMMAND)rpm->Find,addrs[i],row+1,row+2,&mask)) {
            ok=FALSE;break;
        }
        /* Do not turn an absent sleep row (filled with ACTIVE) into
         * permission to release any part of the running request. */
        if (!pass) value[3]|=mask<<(8+2*i);
        else if (((value[3]>>(8+2*i))&3u)!=mask) ok=FALSE;
        for (UINTN k=0;k<4;k++) {
            if ((k && row[k]>=count[i]) || (pass && row[k]!=to[k])) {
                ok=FALSE;break;
            }
            to[k]=row[k];
            if (k && peak[i]<row[k]) peak[i]=row[k];
        }
        if (!ok) break;
    }
    bs->RestoreTPL(tpl);
    (void)bs->FreePool(map.data);
    if (!ok) return EFI_NOT_READY;
    for (UINTN i=0;i<16;i++) priorArc[i]=value[i];
    if (arc.cx.corner<peak[1]) arc.cx.corner=peak[1];
    if (arc.mx.corner<peak[0]) arc.mx.corner=peak[0];
    while (arc.mx.corner<count[0] &&
          (levels[0][arc.mx.corner]<levels[1][arc.cx.corner] ||
           levels[0][arc.mx.corner]<levels[2][peak[2]])) arc.mx.corner++;
    return arc.mx.corner<count[0]?EFI_SUCCESS:EFI_UNSUPPORTED;
}
#endif
static VOID TcuCache(CONST OP8_FW_MAP *map,Rpmh *rpm,UINT32 *out)
{
    UINT32 value[14]={0};
    if (!TcuLayout(map,rpm,value)) return;
    for (UINTN pass=0;pass<2;pass++) for (UINTN i=0;i<2;i++) {
        UINT32 address=i?0x50074:0x500a4,active=0,pair[2];
        UINT32 *p=value+6+4*i;
        if (!ActiveDrV(map,(FIND_COMMAND)rpm->Find,address,&active,pair)) return;
        if (pass && (active!=p[1] || pair[0]!=p[2] || pair[1]!=p[3])) return;
        p[0]=address;p[1]=active;p[2]=pair[0];p[3]=pair[1];
    }
    for (UINTN i=0;i<14;i++) out[i]=value[i];
}
/* UFS uses SN7/SN0 to GEM_NOC and
 * SH4 for its AP configuration path. MC0, SH0, ACV, SN11 and CN0
 * are already sampled at this TPL. Never borrow another DRV. */
static VOID UfsCache(CONST OP8_FW_MAP *map,Rpmh *rpm,UINT32 *out)
{
    static CONST UINT32 addr[]={0x50014,0x50028,0x50044};
    UINT32 value[16]={1,2,3,7};
    for (UINTN pass=0;pass<2;pass++) for (UINTN i=0;i<3;i++) {
        UINT32 active=0,pair[2],*p=value+4+4*i;
        if (!ActiveDrV(map,(FIND_COMMAND)rpm->Find,addr[i],&active,pair)) return;
        if (pass && (active!=p[1] || pair[0]!=p[2] || pair[1]!=p[3])) return;
        p[0]=addr[i];p[1]=active;p[2]=pair[0];p[3]=pair[1];
    }
    for (UINTN j=0;j<16;j++) out[j]=value[j];
}
/* Distinguish a missing entry from a
 * submitted zero. Reuse the already checked per-DRV cache layout.
 * Same order as the Windows ARC triple followed by the BWV3 rows. */
static VOID RootCache(CONST OP8_FW_MAP *map,Rpmh *rpm,CONST UINT32 *path,UINT32 *out)
{
    static CONST UINT32 rails[]={0x30010u,0x30000u,0x30080u};
    UINT32 value[64]={0};
    if (!TcuLayout(map,rpm,value)) return;
    /* Preserve the active, sleep and wake
     * rows of the SN12 request shared by the two PCIe roots. */
    /* The Q6 proxy corner may be borrowed
     * for sleep only when both APSS pre-authentication floors are known. */
    static CONST UINT32 last[]={0x50088u,0x30040u,0x30030u};
    value[0]=3;value[6]=14;
    for (UINTN pass=0;pass<2;pass++) for (UINTN i=0;i<14;i++) {
        UINT32 addr=i<3?rails[i]:i>=11?last[i-11]:path[i-3],active=0,pair[2];
        UINT32 *row=value+8+4*i;
        BOOLEAN known=ActiveDrV(map,(FIND_COMMAND)rpm->Find,addr,&active,pair);
        if (!pass) {
            row[0]=addr;
            if (known) {
                row[1]=active;row[2]=pair[0];row[3]=pair[1];value[7]|=1u<<i;
            }
        } else if (!known || row[1]!=active || row[2]!=pair[0] || row[3]!=pair[1]) {
            row[1]=row[2]=row[3]=0;value[7]&=~(1u<<i);
        }
    }
    for (UINTN i=0;i<64;i++) out[i]=value[i];
}
#endif
VOID Op8DisplayFloor(EFI_BOOT_SERVICES *bs,UINT32 *out,UINT32 *mixed,UINT32 *tcu,UINT32 *gpu,UINT32 *ufs,UINT32 *root)
{
    for (UINTN k=0;k<64;k++) root[k]=0;
    for (UINTN k=0;k<16;k++) ufs[k]=0;
    for (UINTN k=0;k<14;k++) tcu[k]=0;
    for (UINTN k=0;k<18;k++) mixed[k]=0;
    for (UINTN k=0;k<20;k++) gpu[k]=0;
    for (UINTN k=0;k<14;k++) out[k]=0;
#ifdef OP8_SCAN_BCM
    static CONST UINT32 addr[]={0x50000,0x50004,0x5009c,0x500a0,0x5007c,0x50094,0x50098,0x5000c};
    Rpmh *rpm=NULL;
#ifdef OP8_VIDEO_FLOOR_ONLY
    for (UINTN k=0;k<sizeof(videoTrace);k++) videoTrace[k]=0;
    videoTrace[0]=1;videoTrace[1]=1;
#endif
    if (!bs || !bs->GetMemoryMap || !bs->AllocatePool || !bs->FreePool ||
        !bs->RaiseTPL || !bs->RestoreTPL ||
        EFI_ERROR(bs->LocateProtocol(&RpmGuid,NULL,(VOID **)&rpm)) || !KnownRpm(rpm)) return;
    OP8_FW_MAP map={0};
#ifdef OP8_VIDEO_FLOOR_ONLY
    videoTrace[1]=2;
#endif
    if (!OpenDxeMap(bs,&map)) return;
    {
        /* High-frequency and system-fabric
         * consumers share MC0, SH0 and ACV. Snapshot all at one TPL.
         * No invented zero when the firmware never registered a route. */
        /* Collect SH2 in the same epoch
         * as the LLCC and DDR floors. Keep the old BWV2 length and mask. */
        UINT32 capture[20]={3,2,8,0};
        EFI_TPL tpl=bs->RaiseTPL(TPL_NOTIFY);
#ifndef OP8_VIDEO_FLOOR_ONLY
        TcuCache(&map,rpm,tcu);
        if (tcu[0]==1) UfsCache(&map,rpm,ufs);
#endif
        for (UINTN pass=0;pass<2;pass++) for (UINTN i=0;i<8;i++) {
            UINT32 v=0,bit=1u<<i;
#ifdef OP8_VIDEO_FLOOR_ONLY
            /* IN2010 Preserve the existing
             * BWV2 ABI, but only sample MC0, SH0, ACV, MM2 and MM3.
             * A completely absent row is never an implicit zero. */
            capture[4+i*2]=addr[i];
            if (!(bit&0x73u)) continue;
            static CONST UINT8 traceIndex[]={0,1,0,0,4,2,3,0};
            UINT8 *reason=videoTrace+6+7*pass+traceIndex[i];
            BOOLEAN ok=ReadDrVChecked(&map,(FIND_COMMAND)rpm->Find,addr[i],&v,NULL,NULL,reason);
            if (ok) videoTrace[2+pass]|=(UINT8)bit;
            if (pass && ok && (capture[3]&bit) && v!=capture[5+i*2])
                *reason=(UINT8)((*reason&0xc0)|BwChanged);
#else
            BOOLEAN ok=ActiveDrV(&map,(FIND_COMMAND)rpm->Find,addr[i],&v,NULL);
#endif
            capture[4+i*2]=addr[i];
            if (!pass && ok) {capture[3]|=bit;capture[5+i*2]=v;}
            if (pass && (!ok || v!=capture[5+i*2])) {
                capture[3]&=~bit;capture[5+i*2]=0;
            }
        }
#ifdef OP8_ROOT_SETS
        if (rootSelected && tcu[0]==1) RootCache(&map,rpm,addr,root);
#else
        (void)RootCache;
#endif
#ifdef OP8_VIDEO_FLOOR_ONLY
        /* RHV1 confirmed MX and CX were already held at corner 5.
         * Read only those two existing requests. A shared rail can have
         * a different aggregate. Never use the controls as video votes. */
        for (UINTN pass=0;pass<2;pass++) for (UINTN j=0;j<2;j++) {
            UINT32 v=0;
            UINT8 *reason=videoTrace+11+7*pass+j;
            if (ReadDrVChecked(&map,(FIND_COMMAND)rpm->Find,j?0x30000:0x30010,&v,NULL,NULL,reason)
                    && v!=5) *reason=(UINT8)((*reason&0xc0)|BwControlMismatch);
        }
        videoTrace[4]=(UINT8)(capture[3]&0x73);
        videoTrace[1]=3;
#endif
        bs->RestoreTPL(tpl);
#ifndef OP8_VIDEO_FLOOR_ONLY
        bs->CopyMem(gpu,capture,sizeof(capture));
#endif
        capture[0]=2;capture[2]=7;capture[3]&=127;
        bs->CopyMem(mixed,capture,18*sizeof(*mixed));
#ifndef OP8_VIDEO_FLOOR_ONLY
        if ((capture[3]&31)==31) {
            bs->CopyMem(out,capture,14*sizeof(*out));
            out[0]=1;out[2]=5;out[3]=31;
        }
#endif
    }
    (void)bs->FreePool(map.data);
#else
    (void)bs;
#endif
}
