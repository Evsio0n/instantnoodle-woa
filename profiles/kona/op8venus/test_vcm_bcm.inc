/* SPDX-License-Identifier: GPL-2.0-only */
/* Only in the host VCM harness.
 * The ACPI carrier, cmd-db rows and device registers are synthetic.
 * Exercise the actual Rpmh_Scan.inc path, intercept the final write. */
#include "Op8VcmTraffic.h"
typedef unsigned char UCHAR;
typedef void *WDFDEVICE;
#define UNALIGNED
#define MAXULONGLONG UINT64_MAX
#define OP8_RPMH_BCM 1
#define OP8_RSC_DRV 2
#define ACPI_METHOD_ARGUMENT_BUFFER 2
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define RtlCopyMemory memcpy
#define max(a,b) ((a)>(b)?(a):(b))
enum {TrafficPanel=0, TrafficRot=3, TrafficVed=4, TrafficPil=12, TrafficMmu1=13, TrafficSlots=14};
enum {OP8_RSC_OK=0, OP8_RSC_BAD_REQUEST=1, OP8_RSC_BUSY=3, OP8_RSC_TIMEOUT=5};
enum {IoDisk=8,IoAll=15};
typedef struct {ULONG Addr,Data;} OP8_RPMH_CMD;
typedef struct {ULONG Addr,AuxBytes;UCHAR Aux[8];} OP8_RPMH_ENTRY;
typedef struct {UCHAR *Cur,*End;} OP8_ARGS;
typedef struct {uint16_t Type,DataLength;UCHAR Data[72];} ACPI_METHOD_ARGUMENT;
static ULONG packet[18];
static ULONG railLock,railEnabled=1,railReady=1,fabricReady=1,freeze;
static struct {ULONG Broken,Context,AllowWrite,videoWait,videoStatus[5];} activeRsc={.Context=1,.AllowWrite=1};
static struct {ULONG known;} ufsBus;
static struct {ULONG physical,ready;} ioBus;
static int busy,timeout,badDb;
/* Simulated interrupt time over the 32-bit boundary. */
static ULONG64 stamp=UINT64_C(0xffffff80);
static ULONG64 KeQueryInterruptTime(void){return stamp+=100;}
static ULONG tx;
static OP8_RPMH_CMD sent[5];
static int InterlockedCompareExchange(ULONG *p,ULONG a,ULONG b){assert(a==b&&b==1);return *p;}
#if OP8_VCM_BW == 2
static int Op8VideoPinned(void){return pin;}
#endif
static int IoMinimum(ULONG i,ULONG base,ULONG mask,ULONG *word){
    assert(!mask && i<2); *word=base;return 1;
}
static int BeginActive(void){assert(!railLock);railLock=1;return 1;}
static void EndActive(void){assert(railLock);railLock=0;}
static int OtherTcsIdle(ULONG address){(void)address;return !busy;}
static int Op8AcpiEvaluate(WDFDEVICE device, ULONG method,UCHAR *dst,ULONG cap,ULONG *n){
    assert(device&&method=='2VWB'&&cap>=76);
    ACPI_METHOD_ARGUMENT m={2,72,{0}};
    memcpy(m.Data,packet,72);memcpy(dst,&m,sizeof m);*n=sizeof m;return 0;
}
static int Op8ArgsBegin(UCHAR *p,ULONG n,OP8_ARGS *a,ULONG *count){
    a->Cur=p;a->End=p+n;*count=1;return 0;
}
static ACPI_METHOD_ARGUMENT *Op8ArgsNext(OP8_ARGS *a){
    ACPI_METHOD_ARGUMENT *r=(void*)a->Cur;a->Cur=a->End;return r;
}
static int Op8CmdDbFind(const UCHAR *b,ULONG n,const char *name,ULONG type,OP8_RPMH_ENTRY *e){
    const char *keys[]={"MC0","SH0","MM0","MM1","ACV","MM2","MM3"};
    const ULONG unit[]={2700000,4000000,2090000,2090000,1,2090000,2090000};
    const UCHAR widths[]={16,64,64,32,0,64,32},vcd[]={0,1,4,4,11,4,4};
    assert(b && n && type==1);
    for(unsigned i=0;i<7;i++)if(!strcmp(name,keys[i])){
        e->Addr=packet[4+2*i];e->AuxBytes=8;memcpy(e->Aux,unit+i,4);
        e->Aux[4]=widths[i];e->Aux[6]=vcd[i];e->Aux[7]=badDb;return 1;
    }
    return 0;
}
static ULONG Op8RscScan(void *r,const OP8_RPMH_CMD *cmd,ULONG n){
    assert(r==&activeRsc && railLock && n==5 && pin && OP8_VCM_BW==2);
    for (unsigned i=0;i<5;i++) {
        static const unsigned order[]={0,1,5,6,4};
        assert(cmd[i].Addr==packet[4+order[i]*2]);
        assert(!!(cmd[i].Data&0x40000000u)==(i!=2));
    }
    memcpy(sent,cmd,sizeof sent);++tx;return timeout?OP8_RSC_TIMEOUT:0;
}
#include "../op8pep/src/Rpmh_Scan.inc"
static void PrepareSnapshot(ULONG mask){
    static const ULONG rows[18]={2,2,7,0,0x50000,0x20014003,0x50004,0x20020033,
       0x5009c,0,0x500a0,0,0x5007c,0x20000008,0x50094,0,0x50098,0x20004004};
    memcpy(packet,rows,sizeof rows);packet[3]=mask;
    memset(&scan,0,sizeof scan);memset(&vcmBus,0,sizeof vcmBus);railReady=1;tx=0;
    UCHAR b=1;ScanDb(&b,1);ScanInit(&b /* checked opaque device */);
}
static ULONG64 StampAt(const ULONG *v){
    return ((ULONG64)v[1]<<32)|v[0];
}
static void TestBcm(void){
    /* Restrict active sessions to known rates. */
    unsigned limits[]={0,240,337,338,339,366,444,445,587};
    for(unsigned j=0;j<sizeof(limits)/sizeof(*limits);j++){
        unsigned cap=limits[j];
        g_Op8Features.VideoRate=cap;
        assert(!!VcmBusProfile()==(cap==338 || cap==366 || cap==444));
    }
    g_Op8Features.VideoRate=338;
    PrepareSnapshot(0x73);assert(scan.db&&scan.ready);
    assert(!Op8MediaBandwidth(TrafficVed,OP8_VCM_UHD_BPS,OP8_VCM_UHD_BPS) && !tx);
    ULONG report[OP8_VCM_REPORT_WORDS];
    Op8VcmBusReport(report);
    assert(report[0]==1 && report[1]==OP8_VCM_BW && report[2] && report[3] && report[4]==0x73 && report[5]);
    assert(!report[6]&&!report[7]&&!report[11]&&!report[14]&&!report[16]);
    ULONG64 previous=StampAt(report+12);
    assert(previous<=UINT32_MAX);
    assert(!memcmp(report+18,report+23,5*sizeof(ULONG)));
    Op8VcmBusReport(report);
    assert(StampAt(report+12)>UINT32_MAX && StampAt(report+12)>previous);
    packet[0]=0;ScanInit(&packet);
    Op8VcmBusReport(report);assert(!report[4]&&!report[5]);
    for (unsigned i=18;i<28;i++)assert(!report[i]);
    badDb=1;PrepareSnapshot(0x73);assert(!scan.db&&!scan.ready);badDb=0;
    for (unsigned m=0;m<128;m++) {
        PrepareSnapshot(m); assert(scan.ready==(m==0x73));
#if OP8_VCM_BW == 2
        if(m!=0x73){pin=1;assert(!Op8VcmBandwidth(1)&&!tx);pin=0;}
#endif
    }
    PrepareSnapshot(0x73);
#if OP8_VCM_BW == 2
    assert(!Op8VcmBandwidth(1)&&!tx);
    pin=1;
    busy=1;assert(!Op8VcmBandwidth(1)&&!tx);busy=0;
    ioBus.physical=IoDisk;assert(!Op8VcmBandwidth(1)&&!tx);ioBus.physical=0;
    scan.base[0]=0x6fffc000;assert(!Op8VcmBandwidth(1)&&!tx);
    PrepareSnapshot(0x73);
    assert(Op8VcmBandwidth(1)&&tx==1);
    ULONG expected[]={890,601,1150,1150};
    ULONG order[]={0,1,5,6,4};
    for(unsigned i=0;i<4;i++){
        ULONG old=scan.base[order[i]],data=sent[i].Data;
        assert(((data>>14)&0x3fff)==((old>>14)&0x3fff)+expected[i]);
        assert((data&0x3fff)==(old&0x3fff));
    }
    assert(!Op8VcmBandwidth(1)&&tx==1);
    assert(Op8VcmBandwidth(0)&&tx==2);
    for(unsigned i=0;i<5;i++)assert(sent[i].Data==scan.base[order[i]]);
    assert(!Op8VcmBandwidth(0)&&tx==2);
    Op8VcmBusReport(report);
    assert(report[7]==2 && !report[10] && !report[11]);
    assert(StampAt(report+12)>StampAt(report+16) && StampAt(report+16)>StampAt(report+14));
    assert(!memcmp(report+18,report+23,20) && !memcmp(report+18,report+33,20));
    for(unsigned i=0;i<4;i++)assert(((report[28+i]>>14)&0x3fff)==((report[18+i]>>14)&0x3fff)+expected[i]);
    ULONG64 lastOk=StampAt(report+14);
    timeout=1;assert(!Op8VcmBandwidth(1)&&!scan.ready&&scan.pending&&!railReady);
    Op8VcmBusReport(report);
    assert(report[11]&&!report[5]&&StampAt(report+14)==lastOk);
    timeout=0;pin=0;
#endif
    PrepareSnapshot(0x73);
}

/* Let the offline reader consume real C report layouts. */
static void ReportSimulatedVcm(void){
    ULONG v[OP8_VCM_REPORT_WORDS];
    Op8VcmBusReport(v);
    printf("VcmBusV1");
    for(unsigned i=0;i<OP8_VCM_REPORT_WORDS;++i)printf(" %u",v[i]);
    puts("");
}
