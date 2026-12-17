/* SPDX-License-Identifier: MIT */
// Board-specific H4 transport for the powered, firmware-initialized QCA6390 on QUP0 SE6.
/* 2026-12-15 (PEP stage 6b-1): idle back-off. A WPR trace of one
   power-key standby showed this driver's 1 ms high-resolution passive timer waking the platform
   520-980 times a second (each tick is a system work item), while the device stays in D0 through standby. The
   QCA in-band sleep protocol makes a slower poll safe only while the controller is asleep: after it sends 0xFE
   (sleep), anything it wants to send starts with 0xFD (wake) and waits for our 0xFC. So: while the controller is
   asleep and the last IDLE_QUIET_POLLS polls read nothing, poll on a second, normal-resolution coalescable timer every
   IDLE_POLL_MS; any received byte, or a host write, goes back to the 1 ms high-resolution timer. While the controller
   is awake the RX FIFO is 32 words, so the 1 ms poll stays. The snapshot is written only when it changes, plus the
   poll counters (Op8BtPollV1) once a minute: that also stops the registry write every 5 s. */
#define IDLE_POLL_MS 20
#define IDLE_TOLERANCE_MS 10
#define IDLE_QUIET_POLLS 3
#include <ntddk.h>
#include <wdf.h>
#include <bthxddi.h>
#define MAX_BODY 1025
#define RING_SIZE 12
#define UART_BYTES 0x4000
enum { FW_REV=0x68,GENI_STATE=0x40,TX_LEN=0x270,M_CMD=0x600,M_STATUS=0x610,M_CLEAR=0x618,
       S_CLEAR=0x648,TX_FIFO=0x700,RX_FIFO=0x780,TX_COUNT=0x800,RX_COUNT=0x804,IRQ_ROUTE=0xe1c,DMA_MODE=0x258 };
typedef struct {USHORT length;UCHAR body[MAX_BODY];} H4_FRAME;
typedef struct {H4_FRAME frames[RING_SIZE];ULONG first,count;} FRAME_RING;
typedef struct {
 volatile ULONG *uart;
 WDFWAITLOCK lock;WDFTIMER poll;WDFDEVICE child;WDFQUEUE reads[2];
 WDFTIMER idle;BOOLEAN ctrlSleeping,slowArmed;ULONG rxBytes,quietPolls,pollStats[10],lastSnap[20];ULONGLONG nextStats;   /* 6b-1 */
 BOOLEAN running,asleep,failed;
 UCHAR type;USHORT used,expected;UCHAR partial[MAX_BODY];FRAME_RING inbox[2];
 ULONG commands,events,aclTx,aclRx,parseErrors;
 ULONG calls[5],lastControl,lastStatus,lastOp,lastEventOp,lastHciStatus,denied,delivered,sawGetCaps,firstFailure;
 ULONGLONG nextSnapshot;
} RADIO;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RADIO,GetRadio);
#include "Handshake.inc"
static ULONG regRead(RADIO *r,ULONG offset){return READ_REGISTER_ULONG(r->uart+offset/4);}
static void regWrite(RADIO *r,ULONG offset,ULONG value){WRITE_REGISTER_ULONG(r->uart+offset/4,value);}
static void pauseTx(void){LARGE_INTEGER delay;delay.QuadPart=-5000;KeDelayExecutionThread(KernelMode,FALSE,&delay);}
static BOOLEAN tx(RADIO *r,const UCHAR *bytes,ULONG n){
 if(!n||n>MAX_BODY+1)return FALSE;
 regWrite(r,M_CLEAR,0x31);regWrite(r,TX_LEN,n);regWrite(r,M_CMD,1UL<<27);
 ULONG i=0;ULONGLONG end=KeQueryInterruptTime()+2500000;
 while(KeQueryInterruptTime()<end){
  ULONG occupied=regRead(r,TX_COUNT)&0x0fffffff;
  if(occupied>16)break;
  for(ULONG free=16-occupied;free&&i<n;free--){ULONG v=0;for(ULONG k=0;k<4&&i<n;k++,i++)v|=(ULONG)bytes[i]<<(8*k);regWrite(r,TX_FIFO,v);}
  if(i==n&&(regRead(r,M_STATUS)&1)){regWrite(r,M_CLEAR,1);return TRUE;}
  if(n<12)KeStallExecutionProcessor(3);else pauseTx();
 }
 return FALSE;
}
typedef struct {WDFREQUEST request;NTSTATUS status;size_t size;} COMPLETION;
typedef struct {ULONG used;COMPLETION items[24];} COMPLETIONS;
static void finish(COMPLETIONS *c){
 for(ULONG i=0;i<c->used;i++)WdfRequestCompleteWithInformation(c->items[i].request,c->items[i].status,c->items[i].size);
}
static void deliver(RADIO *r,ULONG ix,COMPLETIONS *complete){
 FRAME_RING *q=&r->inbox[ix];
 while(q->count&&complete->used<RTL_NUMBER_OF(complete->items)){
  WDFREQUEST request;
  if(!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[ix],&request)))return;
  H4_FRAME *frame=&q->frames[q->first];size_t size=FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT,Data)+frame->length;
  PBTHX_HCI_READ_WRITE_CONTEXT dst=NULL;
  NTSTATUS st=WdfRequestRetrieveOutputBuffer(request,size,(PVOID*)&dst,NULL);
  if(!NT_SUCCESS(st)){complete->items[complete->used++]=(COMPLETION){request,st,0};continue;}
  dst->Type=(UCHAR)(ix?HciPacketAclData:HciPacketEvent);dst->DataLen=frame->length;RtlCopyMemory(dst->Data,frame->body,frame->length);
  q->first=(q->first+1)%RING_SIZE;q->count--;r->delivered++;complete->items[complete->used++]=(COMPLETION){request,STATUS_SUCCESS,size};
 }
}
static BOOLEAN consume(RADIO *r,UCHAR b,COMPLETIONS *complete){
 r->rxBytes++;   /* 6b-1: any byte keeps the 1 ms poll */
 if(!r->type){
  if(b==0xfe){r->asleep=TRUE;r->ctrlSleeping=TRUE;r->pollStats[3]++;return TRUE;}
  r->ctrlSleeping=FALSE;
  if(b==0xfd){r->pollStats[4]++;UCHAR ack=0xfc;return tx(r,&ack,1);}
  if(b==0xfc){r->asleep=FALSE;r->pollStats[5]++;return TRUE;}
  if(b!=HciPacketEvent&&b!=HciPacketAclData)return FALSE;
  r->type=b;r->used=0;r->expected=0;return TRUE;
 }
 if(r->used>=MAX_BODY)return FALSE;
 r->partial[r->used++]=b;
 if(r->type==HciPacketEvent&&r->used==2)r->expected=2+r->partial[1];
 if(r->type==HciPacketAclData&&r->used==4){
  ULONG length=4UL+r->partial[2]+((ULONG)r->partial[3]<<8);if(length>MAX_BODY)return FALSE;r->expected=(USHORT)length;
 }
 if(r->expected&&r->used==r->expected){
  ULONG ix=r->type==HciPacketAclData;FRAME_RING *q=&r->inbox[ix];deliver(r,ix,complete);if(q->count>=RING_SIZE)return FALSE;
  H4_FRAME *f=&q->frames[(q->first+q->count)%RING_SIZE];f->length=r->used;RtlCopyMemory(f->body,r->partial,r->used);q->count++;
  if(ix)r->aclRx++;else{
   r->events++;if(r->used>=6 && r->partial[0]==0x0e){r->lastEventOp=r->partial[3]|((ULONG)r->partial[4]<<8);r->lastHciStatus=r->partial[5];}
  }r->type=0;deliver(r,ix,complete);
 }
 return TRUE;
}
static BOOLEAN pump(RADIO *r,COMPLETIONS *complete){
 for(ULONG batch=0;batch<4;batch++){
  ULONG flags=regRead(r,RX_COUNT),words=flags&0x01ffffff;
  if(!words)return TRUE;if(words>32)return FALSE;
  for(ULONG j=0;j<words;j++){
   ULONG v=regRead(r,RX_FIFO),n=4;if(j+1==words&&(flags>>31)&&((flags>>28)&7))n=(flags>>28)&7;
   if(n>4)return FALSE;for(ULONG k=0;k<n;k++)if(!consume(r,(UCHAR)(v>>(8*k)),complete))return FALSE;
  }
  regWrite(r,S_CLEAR,(1UL<<26)|(1UL<<27));
 }
 return TRUE;
}
static void rejectReads(RADIO *r,NTSTATUS st){
 for(ULONG i=0;i<2;i++){WDFREQUEST req;while(r->reads[i]&&NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[i],&req)))WdfRequestComplete(req,st);}
}
/* 6b-1: arm the next poll, lock held. Slow only while the controller is asleep and nothing came in lately. */
static void arm(RADIO *r){
 BOOLEAN slow=r->ctrlSleeping&&r->quietPolls>=IDLE_QUIET_POLLS;r->slowArmed=slow;
 if(slow){r->pollStats[2]++;WdfTimerStart(r->idle,WDF_REL_TIMEOUT_IN_MS(IDLE_POLL_MS));}
 else{r->pollStats[1]++;WdfTimerStart(r->poll,WDF_REL_TIMEOUT_IN_MS(1));}
}
EVT_WDF_TIMER Poll;
VOID Poll(WDFTIMER timer){
 COMPLETIONS complete={0};RADIO *r=GetRadio((WDFDEVICE)WdfTimerGetParentObject(timer));WdfWaitLockAcquire(r->lock,NULL);
 ULONG seen=r->rxBytes;
 if(r->running&&!r->failed){deliver(r,0,&complete);deliver(r,1,&complete);if(!pump(r,&complete)){r->failed=TRUE;r->parseErrors++;}}
 if(r->rxBytes!=seen)r->quietPolls=0;else if(r->quietPolls<0xffffffffUL)r->quietPolls++;
 ULONGLONG now=KeQueryInterruptTime();BOOLEAN save=now>=r->nextSnapshot;
 if(save)r->nextSnapshot=now+50000000;
 BOOLEAN again=r->running&&!r->failed,failed=r->failed;WdfWaitLockRelease(r->lock);finish(&complete);if(failed)rejectReads(r,STATUS_DEVICE_DATA_ERROR);
 if(save||failed)snapshotTransport((WDFDEVICE)WdfTimerGetParentObject(timer));
 if(again){WdfWaitLockAcquire(r->lock,NULL);if(r->running&&!r->failed)arm(r);WdfWaitLockRelease(r->lock);}   /* 6b-1: was WdfTimerStart(timer,1 ms) */
}
static NTSTATUS writePacket(RADIO *r,WDFREQUEST request,SIZE_T *info,COMPLETIONS *complete){
 PBTHX_HCI_READ_WRITE_CONTEXT src=NULL;size_t n=0,off=FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT,Data);ULONG *out=NULL;
 NTSTATUS st=WdfRequestRetrieveInputBuffer(request,off+1,(PVOID*)&src,&n);if(!NT_SUCCESS(st))return st;
 st=WdfRequestRetrieveOutputBuffer(request,sizeof(ULONG),(PVOID*)&out,NULL);if(!NT_SUCCESS(st))return st;
 if(src->DataLen>MAX_BODY||src->DataLen>n-off)return STATUS_INVALID_BUFFER_SIZE;
 ULONG bytes=src->DataLen;UCHAR pkt[MAX_BODY+1];pkt[0]=src->Type;RtlCopyMemory(pkt+1,src->Data,bytes);
 if(pkt[0]==HciPacketCommand){if(bytes<3||bytes!=3UL+pkt[3])return STATUS_INVALID_PARAMETER;}
 else if(pkt[0]==HciPacketAclData){if(bytes<4||bytes!=4UL+pkt[3]+((ULONG)pkt[4]<<8))return STATUS_INVALID_PARAMETER;}
 else return STATUS_INVALID_PARAMETER;
 if(r->asleep){
  UCHAR wake=0xfd;BOOLEAN awake=FALSE;
  for(ULONG ntry=0;ntry<8&&!awake;ntry++){
   if(!tx(r,&wake,1))break;ULONGLONG end=KeQueryInterruptTime()+200000;
   while(KeQueryInterruptTime()<end){if(!pump(r,complete))return STATUS_DEVICE_DATA_ERROR;if(!r->asleep){awake=TRUE;break;}pauseTx();}
  }
  if(!awake)return STATUS_IO_TIMEOUT;
 }
 if(!tx(r,pkt,bytes+1))return STATUS_IO_TIMEOUT;
 if(r->slowArmed&&WdfTimerStop(r->idle,FALSE)){r->pollStats[6]++;r->quietPolls=0;arm(r);}   /* 6b-1: the reply comes soon */
 if(pkt[0]==HciPacketCommand){r->commands++;r->lastOp=pkt[1]|((ULONG)pkt[2]<<8);}else r->aclTx++;*out=bytes;*info=sizeof(*out);return STATUS_SUCCESS;
}
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL HciIo;
VOID HciIo(WDFQUEUE queue,WDFREQUEST request,size_t outSize,size_t inSize,ULONG code){
 UNREFERENCED_PARAMETER(outSize);UNREFERENCED_PARAMETER(inSize);

 COMPLETIONS pending={0};COMPLETIONS *complete=&pending;WDFDEVICE child=WdfIoQueueGetDevice(queue);RADIO *r=GetRadio(WdfPdoGetParent(child));NTSTATUS st=STATUS_INVALID_DEVICE_REQUEST;size_t info=0;
 WdfWaitLockAcquire(r->lock,NULL);
 if(WdfRequestGetRequestorMode(request)!=KernelMode){r->denied++;st=STATUS_ACCESS_DENIED;goto done;}
 r->lastControl=code;
 switch(code){case IOCTL_BTHX_GET_VERSION:r->calls[0]++;break;case IOCTL_BTHX_SET_VERSION:r->calls[1]++;break;case IOCTL_BTHX_QUERY_CAPABILITIES:r->calls[2]++;break;case IOCTL_BTHX_WRITE_HCI:r->calls[3]++;break;case IOCTL_BTHX_READ_HCI:r->calls[4]++;break;}
 if(!r->running||r->failed){st=STATUS_DEVICE_NOT_READY;goto done;}
 switch(code){
 case IOCTL_BTHX_GET_VERSION:{PBTHX_VERSION v;st=WdfRequestRetrieveOutputBuffer(request,sizeof(*v),(PVOID*)&v,NULL);if(NT_SUCCESS(st)){v->Version=BTHX_DDI_VERSION_1;info=sizeof(*v);}break;}
 case IOCTL_BTHX_SET_VERSION:{PBTHX_VERSION v;st=WdfRequestRetrieveInputBuffer(request,sizeof(*v),(PVOID*)&v,NULL);if(NT_SUCCESS(st)&&v->Version!=BTHX_DDI_VERSION_1)st=STATUS_REVISION_MISMATCH;break;}
 case IOCTL_BTHX_QUERY_CAPABILITIES:{PBTHX_CAPABILITIES cap;st=WdfRequestRetrieveOutputBuffer(request,sizeof(*cap),(PVOID*)&cap,NULL);if(NT_SUCCESS(st)){RtlZeroMemory(cap,sizeof(*cap));cap->MaxAclTransferInSize=MAX_BODY;// The board routes SCO through its Q6 audio path; UART transports commands, events and ACL.
   cap->ScoSupport=ScoSupportHCIBypass;cap->MaxScoChannels=1;r->sawGetCaps=1;info=sizeof(*cap);}break;}
 case IOCTL_BTHX_WRITE_HCI:st=writePacket(r,request,&info,complete);break;
 case IOCTL_BTHX_READ_HCI:{
  BTHX_HCI_PACKET_TYPE *type;st=WdfRequestRetrieveInputBuffer(request,sizeof(*type),(PVOID*)&type,NULL);if(!NT_SUCCESS(st))break;
  if(*type!=HciPacketAclData&&*type!=HciPacketEvent){st=STATUS_INVALID_PARAMETER;break;}
  ULONG ix=(*type==HciPacketAclData);st=WdfRequestForwardToIoQueue(request,r->reads[ix]);if(!NT_SUCCESS(st))break;
  deliver(r,ix,complete);WdfWaitLockRelease(r->lock);finish(complete);return;
 }
 }
done:r->lastStatus=st;if(!NT_SUCCESS(st)&&!r->firstFailure)r->firstFailure=st;WdfWaitLockRelease(r->lock);finish(complete);WdfRequestCompleteWithInformation(request,st,info);
}
static NTSTATUS createRadio(WDFDEVICE device,RADIO *r){
 DECLARE_CONST_UNICODE_STRING(hardware,L"OP8BTH\\QCA6390");DECLARE_CONST_UNICODE_STRING(compat,L"MS_BTHX_BTHMINI");DECLARE_CONST_UNICODE_STRING(instance,L"1");
 PWDFDEVICE_INIT init=WdfPdoInitAllocate(device);if(!init)return STATUS_INSUFFICIENT_RESOURCES;
 WdfDeviceInitSetDeviceType(init,FILE_DEVICE_BLUETOOTH);
 NTSTATUS st=WdfPdoInitAssignDeviceID(init,&hardware);if(NT_SUCCESS(st))st=WdfPdoInitAddHardwareID(init,&hardware);
 if(NT_SUCCESS(st))st=WdfPdoInitAddCompatibleID(init,&compat);if(NT_SUCCESS(st))st=WdfPdoInitAssignInstanceID(init,&instance);
 WDF_OBJECT_ATTRIBUTES attrs;WDF_OBJECT_ATTRIBUTES_INIT(&attrs);attrs.ExecutionLevel=WdfExecutionLevelPassive;
 WDFDEVICE child=NULL;if(NT_SUCCESS(st))st=WdfDeviceCreate(&init,&attrs,&child);
 if(!NT_SUCCESS(st)){if(init)WdfDeviceInitFree(init);return st;}
 WDF_IO_QUEUE_CONFIG cfg;
 for(ULONG i=0;i<2&&NT_SUCCESS(st);i++){WDF_IO_QUEUE_CONFIG_INIT(&cfg,WdfIoQueueDispatchManual);cfg.PowerManaged=WdfFalse;st=WdfIoQueueCreate(child,&cfg,WDF_NO_OBJECT_ATTRIBUTES,&r->reads[i]);}
 if(NT_SUCCESS(st)){
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&cfg,WdfIoQueueDispatchParallel);cfg.PowerManaged=WdfFalse;cfg.EvtIoDeviceControl=HciIo;cfg.EvtIoInternalDeviceControl=HciIo;
  st=WdfIoQueueCreate(child,&cfg,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE);
 }
 if(NT_SUCCESS(st)){
  WDF_DEVICE_PNP_CAPABILITIES caps;WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
  caps.Removable=WdfFalse;caps.SurpriseRemovalOK=WdfTrue;caps.Address=1;caps.UINumber=1;
  WdfDeviceSetPnpCapabilities(child,&caps);
 }
 if(NT_SUCCESS(st))st=WdfFdoAddStaticChild(device,child);
 if(!NT_SUCCESS(st)){WdfObjectDelete(child);return st;}r->child=child;return STATUS_SUCCESS;
}
EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
NTSTATUS Prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST resources){
 UNREFERENCED_PARAMETER(raw);RADIO *r=GetRadio(dev);
 if(WdfCmResourceListGetCount(resources)!=1)return STATUS_DEVICE_CONFIGURATION_ERROR;
 PCM_PARTIAL_RESOURCE_DESCRIPTOR m=WdfCmResourceListGetDescriptor(resources,0);
 if(!m||m->Type!=CmResourceTypeMemory||m->u.Memory.Start.QuadPart!=0x00998000||m->u.Memory.Length!=UART_BYTES)return STATUS_DEVICE_CONFIGURATION_ERROR;
 r->uart=MmMapIoSpaceEx(m->u.Memory.Start,UART_BYTES,PAGE_READWRITE|PAGE_NOCACHE);return r->uart?STATUS_SUCCESS:STATUS_INSUFFICIENT_RESOURCES;
}
EVT_WDF_DEVICE_D0_ENTRY Start;
NTSTATUS Start(WDFDEVICE dev,WDF_POWER_DEVICE_STATE prev){
 UNREFERENCED_PARAMETER(prev);RADIO *r=GetRadio(dev);
 if(((regRead(r,FW_REV)>>8)&255)!=2 || !(regRead(r,GENI_STATE)&(1u<<12)) || regRead(r,DMA_MODE)&1 || regRead(r,IRQ_ROUTE)!=0)return STATUS_DEVICE_NOT_READY;
 WdfWaitLockAcquire(r->lock,NULL);r->running=TRUE;r->failed=FALSE;r->slowArmed=FALSE;r->quietPolls=0;WdfWaitLockRelease(r->lock);
 NTSTATUS st=r->child?STATUS_SUCCESS:createRadio(dev,r);
 if(NT_SUCCESS(st))WdfTimerStart(r->poll,WDF_REL_TIMEOUT_IN_MS(1));else r->running=FALSE;return st;
}
EVT_WDF_DEVICE_D0_EXIT Stop;
NTSTATUS Stop(WDFDEVICE dev,WDF_POWER_DEVICE_STATE next){
 UNREFERENCED_PARAMETER(next);RADIO *r=GetRadio(dev);WdfWaitLockAcquire(r->lock,NULL);r->running=FALSE;WdfWaitLockRelease(r->lock);
 WdfTimerStop(r->poll,TRUE);WdfTimerStop(r->idle,TRUE);   /* 6b-1: both timers */
 for(ULONG i=0;i<2;i++)if(r->reads[i]){WDFREQUEST q;while(NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[i],&q)))WdfRequestComplete(q,STATUS_DEVICE_NOT_READY);}
 return STATUS_SUCCESS;
}
EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
NTSTATUS Release(WDFDEVICE dev,WDFCMRESLIST res){UNREFERENCED_PARAMETER(res);RADIO *r=GetRadio(dev);if(r->uart){MmUnmapIoSpace((PVOID)r->uart,UART_BYTES);r->uart=NULL;}return STATUS_SUCCESS;}
EVT_WDF_DRIVER_DEVICE_ADD Add;
NTSTATUS Add(WDFDRIVER driver,PWDFDEVICE_INIT init){
 UNREFERENCED_PARAMETER(driver);WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);cb.EvtDevicePrepareHardware=Prepare;cb.EvtDeviceReleaseHardware=Release;cb.EvtDeviceD0Entry=Start;cb.EvtDeviceD0Exit=Stop;WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
 WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,RADIO);a.ExecutionLevel=WdfExecutionLevelPassive;WDFDEVICE d;NTSTATUS st=WdfDeviceCreate(&init,&a,&d);if(!NT_SUCCESS(st))return st;
 static const GUID serialBus={0x4D36E978,0xE325,0x11CE,{0xBF,0xC1,0x08,0x00,0x2B,0xE1,0x03,0x18}};
 PNP_BUS_INFORMATION bus={0};bus.BusTypeGuid=serialBus;bus.LegacyBusType=PNPBus;bus.BusNumber=0;WdfDeviceSetBusInformationForChildren(d,&bus);
 RADIO *r=GetRadio(d);WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=d;st=WdfWaitLockCreate(&a,&r->lock);if(!NT_SUCCESS(st))return st;
 WDF_TIMER_CONFIG tc;WDF_TIMER_CONFIG_INIT(&tc,Poll);tc.AutomaticSerialization=FALSE;tc.UseHighResolutionTimer=WdfTrue;
 a.ExecutionLevel=WdfExecutionLevelPassive;st=WdfTimerCreate(&tc,&a,&r->poll);if(!NT_SUCCESS(st))return st;
 /* 6b-1: the idle poll, normal resolution and coalescable, so it does not hold the system clock at its fastest rate */
 WDF_TIMER_CONFIG_INIT(&tc,Poll);tc.AutomaticSerialization=FALSE;tc.TolerableDelay=IDLE_TOLERANCE_MS;
 return WdfTimerCreate(&tc,&a,&r->idle);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING path){WDF_DRIVER_CONFIG c;WDF_DRIVER_CONFIG_INIT(&c,Add);return WdfDriverCreate(driver,path,WDF_NO_OBJECT_ATTRIBUTES,&c,WDF_NO_HANDLE);}
