/* SPDX-License-Identifier: MIT
 *  under APSS DRV2 only MC0/SH0/ACV exist.
 * The RAM trial can request the board's PIL peak without changing shared
 * MC0/SH0/ACV. No zero-vote inference, no handoff from unconfirmed writes.
 * The firmware owns this explicit minimum for this boot only.
 */
#if !defined(OP8_VIDEO_FLOOR_ONLY) || !defined(OP8_SCAN_BCM) || defined(OP8_ROOT_SETS)
#error Requires the video-only DRV2 handoff
#endif
typedef struct { UINT32 addr,data; UINT8 completion,pad[3]; } OP8_PIL_CMD;
typedef struct { UINT32 set,count,reserved; OP8_PIL_CMD items[16]; } OP8_PIL_SET;
typedef char OP8_CHECK_SET[sizeof(OP8_PIL_SET)==204?1:-1];
typedef EFI_STATUS (EFIAPI *OP8_PIL_ISSUE)(VOID *,OP8_PIL_SET *,UINT32 *);
enum { PilSkipped=0, PilReady=1, PilProtocol=2, PilDb=3, PilBusy=4,
       PilClient=5, PilRequest=6, PilCompletion=7, PilNotConfirmed=8 };
static BOOLEAN pilTried;
static VOID *pilClient;

static BOOLEAN Op8PilMissing(const UINT32 *m)
{
    if (m[0]!=2 || m[1]!=2 || m[2]!=7 || m[3]!=0x13 || videoTrace[1]!=3 ||
        videoTrace[2]!=0x13 || videoTrace[3]!=0x13 || videoTrace[4]!=0x13 ||
        m[4]!=0x50000 || m[6]!=0x50004 || m[12]!=0x5007c ||
        m[14]!=0x50094 || m[16]!=0x50098 || m[13]!=0x60000008u ||
        (m[5]&0xf0000000u)!=0x60000000u || (m[7]&0xf0000000u)!=0x60000000u)
        return FALSE;
    for (UINTN pass=0;pass<2;pass++) for (UINTN j=0;j<7;j++) {
        UINT8 code=videoTrace[6+7*pass+j];
        if (j==2 || j==3) { if (code!=BwAbsent) return FALSE; }
        else if ((code&63)!=BwOk) return FALSE;
    }
    return TRUE;
}

static BOOLEAN Op8PilWord(CmdDb *db,const CHAR8 *name,UINT32 address,UINT32 width,UINT32 *word)
{
    UINT32 actual=0,err=0;
    UINT8 data[32]={0},n=sizeof(data);
    if (db->QueryAddr(db,name,&actual)!=EFI_SUCCESS || actual!=address ||
        db->QueryAuxData(db,name,&n,data,&err)!=EFI_SUCCESS || err || n!=8) return FALSE;
    UINT32 unit=(UINT32)data[0]|((UINT32)data[1]<<8)|((UINT32)data[2]<<16)|((UINT32)data[3]<<24);
    if (unit!=2090000 || data[4]!=width || data[5]!=0 || data[6]!=4 || data[7]) return FALSE;
    /* r10-board.dts:7841. pil-venus peak 0x4a380 kB/s, AB=0.
     * Width of both interconnect links is 32. Commit at the end of VCD 4. */
    UINT64 divisor=(UINT64)unit*32;
    UINT32 y=(UINT32)((304000000ULL*width+divisor-1)/divisor);
    if (!y || y>0x3fff) return FALSE;
    *word=0x20000000u|y;
    return TRUE;
}
static UINT8 Op8PilStart(EFI_BOOT_SERVICES *bs,UINT32 *expected)
{
    Rpmh *rpm=NULL; CmdDb *db=NULL;
    BOOLEAN valid=FALSE;
    if (bs->LocateProtocol(&RpmGuid,NULL,(VOID **)&rpm)!=EFI_SUCCESS || !KnownRpm(rpm) ||
        (UINTN)rpm->IssueSet!=(UINTN)rpm-0xe0d8+0x17e4 ||
        rpm->Valid(2,&valid)!=EFI_SUCCESS || !valid) return PilProtocol;
    if (bs->LocateProtocol(&DbGuid,NULL,(VOID **)&db)!=EFI_SUCCESS || !db ||
        db->Revision!=0x10000 || !db->QueryAddr || !db->QueryAuxData ||
        !Op8PilWord(db,"MM2",0x50094,64,&expected[0]) ||
        !Op8PilWord(db,"MM3",0x50098,32,&expected[1])) return PilDb;
    expected[1]|=0x40000000u;
    if (expected[0]!=0x20000123u || expected[1]!=0x60000092u) return PilDb;
    if (rpm->Create(2,"op8_pil_video",&pilClient)!=EFI_SUCCESS || !pilClient) return PilClient;
    OP8_PIL_SET set={0};
    set.count=2;
    for (UINTN i=0;i<2;i++) {
        VOID *present=NULL;
        set.items[i].addr=i?0x50098:0x50094;
        set.items[i].data=expected[i];
        set.items[i].completion=(UINT8)i;
        if (((FIND_COMMAND)rpm->Find)(set.items[i].addr,&present)!=EFI_SUCCESS || present)
            return PilBusy;
    }
    UINT32 req=0;
    if (((OP8_PIL_ISSUE)rpm->IssueSet)(pilClient,&set,&req)!=EFI_SUCCESS || !req)
        return PilRequest;
    if (rpm->Churn(pilClient,req)!=EFI_SUCCESS) return PilCompletion;
    return PilReady;
}

VOID Op8VideoPilFloor(EFI_BOOT_SERVICES *bs,UINT32 *mixed)
{
    if (pilTried || !Op8PilMissing(mixed))return;
    pilTried=TRUE;
    UINT32 expected[2]={0};
    UINT8 status=Op8PilStart(bs,expected);
    if (status==PilReady) {
        /* IssueSet can reallocate the cache. Re-open the memory map and
         * repeat the full two-pass read from scratch at the usual TPL. */
        UINT32 first[14],again[18],tcu[14],gpu[20],ufs[16],root[64];
        UINT8 saved[20];
        bs->CopyMem(saved,videoTrace,sizeof(saved));
        Op8DisplayFloor(bs,first,again,tcu,gpu,ufs,root);
        if (again[3]==0x73 && again[5]==mixed[5] && again[7]==mixed[7] && again[13]==mixed[13] &&
            again[15]==expected[0] && again[17]==expected[1] &&
            (videoTrace[11]&63)==BwOk && (videoTrace[12]&63)==BwOk &&
            (videoTrace[18]&63)==BwOk && (videoTrace[19]&63)==BwOk)
            bs->CopyMem(mixed,again,sizeof(again));
        else {
            bs->CopyMem(videoTrace,saved,sizeof(saved));
            status=PilNotConfirmed;
        }
    }
    videoTrace[5]=status;
}
