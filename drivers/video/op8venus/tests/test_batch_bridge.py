# SPDX-License-Identifier: GPL-2.0-only
"""Run both sides of the opt-in Windows pair call.
Use the real UMD serialization and driver dispatch bodies, not another
wire format. test_sim.c separately tests HFI and the two NV12 images.
No Windows handles or actual driver are used here.
"""
import subprocess
from pathlib import Path
import tempfile
home=Path(__file__).resolve().parents[1]
dxv=home.parent/'op8dxv/src'
def function(path,name):
    text=path.read_text()
    begin=text.index(name)
    finish=text.index("\n}",begin)
    return text[begin:finish+2]+"\n"

preamble=r"""
#include "venus.h"
#include "stream.h"
#include "common/venus_pair.h"
#include "core/counters.h"
#include "core/defer.h"
#include <assert.h>
#include <stdio.h>
#define STATUS_INVALID_DEVICE_STATE (-10)
#define STATUS_INVALID_PARAMETER (-11)
#define STATUS_BUFFER_TOO_SMALL (-12)
#define STATUS_INSUFFICIENT_RESOURCES (-13)
#define STATUS_DEVICE_NOT_READY (-14)
#define NT_SUCCESS(v) ((v)>=0)
#define IO_NO_INCREMENT 0
#define MmGetMdlByteCount(mdl) ((void)(mdl),mapped)
#define MmGetSystemAddressForMdlSafe(mdl,opts) (want_null?NULL:mdl)
#define KeClearEvent(e) ((void)(e))
#define KeSetEvent(e,inc,wait) ((void)(e))
typedef void *PFILE_OBJECT;
typedef int BOOL;
typedef uint32_t UINT, DWORD;
typedef uint8_t BYTE;
typedef int64_t LONG64;
typedef uint64_t UINT64;
static ULONG mapped, calls;
static int want_null, mode;
static OP8_VENUS_COUNTERS Counts;
static unsigned ActiveCodec=OP8V_CODEC_VP9;
static struct {
    void *Thread, *Owner;
    int Done, Work, Primed;
    ULONG Width,Height,Codec,InputMax;
    SRV_REQ Req;
} S;
static uint64_t clocktime;
static uint64_t NowUs(void) {return ++clocktime;}
static int WaitOrGone(int *pt) {
    assert(pt==&S.Done);
    SRV_REQ *r=&S.Req;
    ++calls;
    assert(r->packets==3 && r->showByte==0x8a && r->data[0]==0x84 && r->size==3);
    assert(r->nextSize==4 && !memcmp(r->nextData,"\x86\x0a\x43\x01",4));
    size_t bytes=(size_t)r->pitch*3240u;
    assert(r->pitch==3840 && r->nextOut==r->out+bytes);
    r->out[0]=0xaa;r->out[bytes-1]=0x12;r->nextOut[0]=0xcc;r->nextOut[bytes-1]=0x21;
    r->picture=mode!=1;
    r->nextPicture=mode!=2;
    r->corrupt=mode==3;
    r->nextCorrupt=mode==4;
    r->seen=mode==5?3:7;
    r->status=mode==6?STATUS_UNSUCCESSFUL:STATUS_SUCCESS;
    clocktime+=99;
    return mode!=7;
}
"""
shim=r"""
typedef struct {
    int Failed,BatchAble;
    void *Dev;
    UINT MaxFrame,W,H;
    BYTE *BatchIn,*BatchOut;
    SIZE_T BatchInCap, BatchOutCap;
    UINT Done,Batches,Damaged,Missing,InARow;
    LONG64 SumUs,MaxUs;
} DEC;
#define TICKS_TO_US(x) (x)
#define ReadTimer NowUs
static BOOL GrowBuffer(BYTE **data,size_t *cap,size_t n,BOOL pages){
    (void)pages;
    if(*cap<n){
        *data=realloc(*data,n);
        assert(*data);
        *cap=n;
    }
    return TRUE;
}
static int DeviceIoControl(void *owner,UINT code,BYTE *in,UINT n,BYTE *out,UINT size, DWORD *got,void *unused){
    assert(code==IOCTL_OP8V_PAIR && !unused);
    ULONG_PTR done=0;
    NTSTATUS s=DecodeTwo(owner,(const OP8V_PAIR_IN*)in,n,out,size,&done);
    *got=(UINT)done;
    if(mode==8)(*got)--;
    if(mode==9)out[size-1]=1;
    return NT_SUCCESS(s);
}
"""
cases=r"""
int main(void){
    struct { OP8V_DECODE h;BYTE data[4]; }
        hidden={{OP8V_VERSION,3,2,3840,{0}},{0x84,0,0x80}},
        visible={{OP8V_VERSION,4,OP8V_NO_SLOT,3840,{0}},{0x86,10,0x43,1}};
    PIC a={.W=3840,.H=2160,.Req=(BYTE*)&hidden,.ReqCap=sizeof hidden};
    PIC b={.W=3840,.H=2160,.Req=(BYTE*)&visible,.ReqCap=sizeof visible};
    DEC d={.Dev=&d,.BatchAble=1,.W=3840,.H=2160,.MaxFrame=4096};
    S.Width=d.W;S.Height=d.H;S.InputMax=d.MaxFrame;S.Thread=&S;S.Owner=&d;S.Codec=HFI_VIDEO_CODEC_VP9;
    mapped=op8v_pair_output(op8v_pair_image(d.W,d.H));
    for(mode=0;mode<=9;mode++){
        S.Primed=1;d.Failed=0;calls=0;
        a.BatchView=b.BatchView=NULL;
        memset(&Counts,0,sizeof Counts);
        unsigned expected=mode>=5?0:mode==1?2:mode==2?1:3;
        unsigned valid=DecodeBatch(&d,&a,&b);
        assert(valid==expected && calls==1 && d.Failed==(mode>=5));
        assert(!S.Req.out && !S.Req.nextOut && !S.Req.data && !S.Req.nextData);
        assert(Counts.Requests==2 && Counts.ElapsedUs==100);
        if(mode==1 || mode==2)assert(Counts.Missing==1 && Counts.VP9==1);
        if(mode==3 || mode==4)assert(Counts.Bad==1 && Counts.VP9==1);
        if(mode>=5 && mode<=7)assert(!S.Primed && Counts.Failed==2);
        if(valid&1)assert(a.BatchView[0]==0xaa && a.BatchView[3840*3240-1]==0x12);
        else assert(!a.BatchView);
        if(valid&2)assert(b.BatchView[0]==0xcc && b.BatchView[3840*3240-1]==0x21);
        else assert(!b.BatchView);
    }
    calls=0;
    S.Primed=1;d.Failed=0;
    ULONG_PTR done=0;
    OP8V_PAIR_IN *h=(OP8V_PAIR_IN*)d.BatchIn;
    UINT len=sizeof(*h)+7;
    assert(DecodeTwo(NULL,h,len,d.BatchOut,mapped,&done)==STATUS_INVALID_DEVICE_STATE);
    S.Primed=0;
    assert(DecodeTwo(&d,h,len,d.BatchOut,mapped,&done)==STATUS_INVALID_DEVICE_STATE);
    S.Primed=1;
    assert(DecodeTwo(&d,h,len-1,d.BatchOut,mapped,&done)==STATUS_INVALID_PARAMETER);
    assert(DecodeTwo(&d,h,len,d.BatchOut,mapped-1,&done)==STATUS_BUFFER_TOO_SMALL);
    mapped--;
    assert(DecodeTwo(&d,h,len,d.BatchOut,mapped+1,&done)==STATUS_BUFFER_TOO_SMALL);
    mapped++;want_null=1;
    assert(DecodeTwo(&d,h,len,d.BatchOut,mapped,&done)==STATUS_INSUFFICIENT_RESOURCES);
    want_null=0;h->ShowSlot=3;
    assert(DecodeTwo(&d,h,len,d.BatchOut,mapped,&done)==STATUS_INVALID_PARAMETER);
    hidden.h.ShowSlot=3;
    assert(DecodeBatch(&d,&a,&b)==OP8_BATCH_NOT_SENT && calls==0 && !done);
    free(d.BatchIn);free(d.BatchOut);
    puts("PASS: both driver functions, status by output, stale/short reply, no repeated submission");
}
"""
program=preamble+function(home/'src/op8venus.c','static NTSTATUS DecodeTwo(')+shim+function(dxv/'op8dxv.c','static unsigned DecodeBatch(void *arg,PIC *a,PIC *b)\n{')+cases
with tempfile.TemporaryDirectory() as folder:
    exe=Path(folder)/'pair_bridge'
    subprocess.run(['clang','-std=c11','-O1','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-DOP8_VP9_BATCH','-DOP8_DXV_VP9_PAIR','-I'+str(home/'src'),'-I'+str(dxv),
                    '-I'+str(home.parents[1]),'-x','c','-','-o',str(exe)],input=program,text=True,check=True)
    subprocess.run([exe],check=True)
