// SPDX-License-Identifier: MIT
//  ACPI0011; leave input policy to HidInterrupt.
#include <ntddk.h>
#include <wdf.h>
#include <gpioclx.h>
#include "pins.h"
static unsigned rd(BANK *b,unsigned k,unsigned reg){
    return READ_REGISTER_ULONG((volatile ULONG*)(b->base[k]+reg));
}
static void wr(BANK *b,unsigned k,unsigned reg,unsigned v){
    WRITE_REGISTER_ULONG((volatile ULONG*)(b->base[k]+reg),v);
}
static int transaction(BANK *b,unsigned k,unsigned reg,int write,unsigned char *v){
    if(!b->base[k]||KeGetCurrentIrql()!=PASSIVE_LEVEL)return 0;
    if(write)wr(b,k,16,*v);
    wr(b,k,0,(write?0:1u<<27)|(reg<<4));
    for(unsigned i=0;i<100;i++){
        unsigned st=rd(b,k,8);
        if(st&14)return 0;
        if(st&1){if(!write)*v=(unsigned char)rd(b,k,24);return 1;}
        KeStallExecutionProcessor(1);
    }
    return 0;
}
static void *map(ULONG addr,SIZE_T n){
    PHYSICAL_ADDRESS a={0};a.QuadPart=addr;
    return MmMapIoSpaceEx(a,n,PAGE_READWRITE|PAGE_NOCACHE);
}
static NTSTATUS stop(PVOID ctx,BOOLEAN save,WDF_POWER_DEVICE_STATE target){
    BANK *b=ctx; NTSTATUS st=STATUS_SUCCESS;
    b->resume=b->positive=b->masked=0;
    for(unsigned k=0;k<NKEY;k++){
        PIN *p=&b->pins[k];
        if(save&&p->owned&&!p->fault){
            b->resume|=1u<<k;
            if(p->high)b->positive|=1u<<k;
            if(p->masked)b->masked|=1u<<k;
        }
        if(!restore(b,k))st=STATUS_IO_DEVICE_ERROR;
    }
    return st;
}
static NTSTATUS release(WDFDEVICE dev,PVOID ctx){
    BANK *b=ctx;
    NTSTATUS st=stop(ctx,FALSE,WdfPowerDeviceD3);
    for(unsigned k=0;k<NKEY;k++)if(b->base[k]){
        MmUnmapIoSpace((PVOID)b->base[k],0x10c);b->base[k]=NULL;
    }
    return st;
}
static NTSTATUS prepare(WDFDEVICE dev,PVOID ctx,WDFCMRESLIST raw,WDFCMRESLIST trans){
    BANK *b=ctx; unsigned mem=0,irq=0;
    RtlZeroMemory(b,sizeof(*b));
    if(WdfCmResourceListGetCount(raw)!=WdfCmResourceListGetCount(trans))return STATUS_DEVICE_CONFIGURATION_ERROR;
    for(ULONG i=0;i<WdfCmResourceListGetCount(trans);i++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR a=WdfCmResourceListGetDescriptor(raw,i),t=WdfCmResourceListGetDescriptor(trans,i);
        if(!a||!t||a->Type!=t->Type)return STATUS_DEVICE_CONFIGURATION_ERROR;
        if(t->Type==CmResourceTypeMemory){
            if(mem>=NKEY||t->u.Memory.Start.QuadPart!=0xc600000+apid[mem]*65536u||
               a->u.Memory.Start.QuadPart!=t->u.Memory.Start.QuadPart||
               a->u.Memory.Length!=0x10c||t->u.Memory.Length!=0x10c)return STATUS_DEVICE_CONFIGURATION_ERROR;
            mem++;
        }else if(t->Type==CmResourceTypeInterrupt){
            if(a->u.Interrupt.Vector!=513||t->ShareDisposition!=CmResourceShareShared||
               (t->Flags&(CM_RESOURCE_INTERRUPT_LATCHED|CM_RESOURCE_INTERRUPT_MESSAGE)))return STATUS_DEVICE_CONFIGURATION_ERROR;
            irq++;
        }
    }
    if(mem!=NKEY||irq!=1)return STATUS_DEVICE_CONFIGURATION_ERROR;
    volatile UCHAR *core=map(0xc440000,8192),*cfg=map(0xc40a000,4096);
    BOOLEAN ok=core&&cfg&&(READ_REGISTER_ULONG((volatile ULONG*)core)>>28)==5;
    for(unsigned k=0;k<NKEY&&ok;k++){
        ULONG n=apid[k];
        ULONG part=READ_REGISTER_ULONG((volatile ULONG*)(core+0x900+n*4));
        ULONG who=READ_REGISTER_ULONG((volatile ULONG*)(cfg+0x700+n*4));
        ok=((part>>8)&4095)==ppid[k]&&!(who&7);
    }
    if(core)MmUnmapIoSpace((PVOID)core,8192);
    if(cfg)MmUnmapIoSpace((PVOID)cfg,4096);
    if(!ok)return STATUS_DEVICE_CONFIGURATION_ERROR;
    for(unsigned k=0;k<NKEY;k++)if(!(b->base[k]=map(0xc600000+apid[k]*65536u,0x10c))){
        release(dev,ctx);return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS start(PVOID ctx,BOOLEAN resume,WDF_POWER_DEVICE_STATE previous){
    BANK *b=ctx;
    if(resume)for(unsigned k=0;k<NKEY;k++)if(b->resume&(1u<<k)){
        b->pins[k].masked=!!(b->masked&(1u<<k));
        if(!configure(b,k,!!(b->positive&(1u<<k)),1)){
            stop(ctx,FALSE,WdfPowerDeviceD3);return STATUS_IO_DEVICE_ERROR;
        }
    }
    return STATUS_SUCCESS;
}
static NTSTATUS info(PVOID ctx,PCLIENT_CONTROLLER_BASIC_INFORMATION p){
    RtlZeroMemory(p,sizeof(*p));
    p->Version=GPIO_CONTROLLER_BASIC_INFORMATION_VERSION;p->Size=sizeof(*p);
    p->TotalPins=NKEY;p->NumberOfPinsPerBank=NKEY;
    p->Flags.FormatIoRequestsAsMasks=1;
    p->Flags.EmulateDebouncing=1;p->Flags.EmulateActiveBoth=1;
    return STATUS_SUCCESS;
}
static NTSTATUS irq(PVOID ctx,BANK_ID bank,PIN_NUMBER pin,KINTERRUPT_MODE mode,KINTERRUPT_POLARITY pol,int first){
    if(bank||pin>=NKEY||mode!=LevelSensitive||(pol!=InterruptActiveHigh&&pol!=InterruptActiveLow))return STATUS_NOT_SUPPORTED;
    return configure(ctx,pin,pol==InterruptActiveHigh,first)?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS openirq(PVOID ctx,PGPIO_ENABLE_INTERRUPT_PARAMETERS p){
    if(p->PullConfiguration!=GPIO_PIN_PULL_CONFIGURATION_DEFAULT||p->VendorDataLength)return STATUS_NOT_SUPPORTED;
    return irq(ctx,p->BankId,p->PinNumber,p->InterruptMode,p->Polarity,1);
}
static NTSTATUS polarity(PVOID ctx,PGPIO_RECONFIGURE_INTERRUPTS_PARAMETERS p){
    return irq(ctx,p->BankId,p->PinNumber,p->InterruptMode,p->Polarity,0);
}
static NTSTATUS closeirq(PVOID ctx,PGPIO_DISABLE_INTERRUPT_PARAMETERS p){
    if(p->BankId||p->PinNumber>=NKEY)return STATUS_INVALID_PARAMETER;
    return restore(ctx,p->PinNumber)?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS mask(PVOID ctx,PGPIO_MASK_INTERRUPT_PARAMETERS p){
    p->FailedMask=p->PinMask;
    if(!p->BankId)for(unsigned i=0;i<NKEY;i++)if((p->PinMask&(1u<<i))&&maskpin(ctx,i,1))p->FailedMask&=~(1ULL<<i);
    return p->FailedMask?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS unmask(PVOID ctx,PGPIO_ENABLE_INTERRUPT_PARAMETERS p){
    return !p->BankId&&p->PinNumber<NKEY&&maskpin(ctx,p->PinNumber,0)?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS getactive(PVOID ctx,PGPIO_QUERY_ACTIVE_INTERRUPTS_PARAMETERS p){
    if(p->BankId)return STATUS_INVALID_PARAMETER;
    p->ActiveMask=active(ctx,(unsigned)p->EnabledMask);return STATUS_SUCCESS;
}
static NTSTATUS getenabled(PVOID ctx,PGPIO_QUERY_ENABLED_INTERRUPTS_PARAMETERS p){
    if(p->BankId)return STATUS_INVALID_PARAMETER;
    p->EnabledMask=enabled(ctx);return STATUS_SUCCESS;
}
static NTSTATUS ackirq(PVOID ctx,PGPIO_CLEAR_ACTIVE_INTERRUPTS_PARAMETERS p){
    BANK *b=ctx;
    p->FailedClearMask=p->ClearActiveMask;
    if(!p->BankId)for(unsigned i=0;i<NKEY;i++)if((p->ClearActiveMask&(1u<<i))&&b->pins[i].owned){
        if(clear(b,i))p->FailedClearMask&=~(1ULL<<i);
        else { gate(b,i,0); b->pins[i].fault=1; }
    }
    return p->FailedClearMask?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS connect(PVOID ctx,PGPIO_CONNECT_IO_PINS_PARAMETERS p){
    if(p->BankId||p->ConnectMode!=ConnectModeInput||p->PullConfiguration||p->VendorDataLength)return STATUS_NOT_SUPPORTED;
    for(unsigned i=0;i<p->PinCount;i++)if(p->PinNumberTable[i]>=NKEY)return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}
static NTSTATUS disconnect(PVOID ctx,PGPIO_DISCONNECT_IO_PINS_PARAMETERS p){return STATUS_SUCCESS;}
static NTSTATUS readpins(PVOID ctx,PGPIO_READ_PINS_MASK_PARAMETERS p){
    if(p->BankId||!p->PinValues)return STATUS_INVALID_PARAMETER;
    unsigned v=0,bit;
    for(unsigned i=0;i<NKEY;i++){
        if(!sample(ctx,i,&bit))return STATUS_IO_DEVICE_ERROR;
        v|=bit<<i;
    }
    *p->PinValues=v;return STATUS_SUCCESS;
}
static NTSTATUS writepins(PVOID ctx,PGPIO_WRITE_PINS_MASK_PARAMETERS p){return STATUS_NOT_SUPPORTED;}
static EVT_WDF_DRIVER_DEVICE_ADD add;
static EVT_WDF_DRIVER_UNLOAD unload;
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    WDF_OBJECT_ATTRIBUTES attrs; WDFDEVICE dev;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    NTSTATUS s=GPIO_CLX_ProcessAddDevicePreDeviceCreate(driver,init,&attrs);
    if(NT_SUCCESS(s))s=WdfDeviceCreate(&init,&attrs,&dev);
    if(NT_SUCCESS(s))s=GPIO_CLX_ProcessAddDevicePostDeviceCreate(driver,dev);
    return s;
}
static void unload(WDFDRIVER driver){(void)GPIO_CLX_UnregisterClient(driver);}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT obj,PUNICODE_STRING path){
    WDF_DRIVER_CONFIG cfg;WDFDRIVER driver;
    WDF_DRIVER_CONFIG_INIT(&cfg,add);cfg.EvtDriverUnload=unload;
    NTSTATUS s=WdfDriverCreate(obj,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,&driver);
    if(!NT_SUCCESS(s))return s;
    GPIO_CLIENT_REGISTRATION_PACKET p={0};
    p.Version=GPIO_CLIENT_VERSION;p.Size=sizeof(p);p.ControllerContextSize=sizeof(BANK);
    p.CLIENT_PrepareController=prepare;p.CLIENT_ReleaseController=release;
    p.CLIENT_StartController=start;p.CLIENT_StopController=stop;
    p.CLIENT_QueryControllerBasicInformation=info;
    p.CLIENT_EnableInterrupt=openirq;p.CLIENT_DisableInterrupt=closeirq;
    p.CLIENT_MaskInterrupts=mask;p.CLIENT_UnmaskInterrupt=unmask;
    p.CLIENT_QueryActiveInterrupts=getactive;p.CLIENT_ClearActiveInterrupts=ackirq;
    p.CLIENT_QueryEnabledInterrupts=getenabled;p.CLIENT_ReconfigureInterrupt=polarity;
    p.CLIENT_ConnectIoPins=connect;p.CLIENT_DisconnectIoPins=disconnect;
    p.CLIENT_ReadGpioPinsUsingMask=readpins;p.CLIENT_WriteGpioPinsUsingMask=writepins;
    return GPIO_CLX_RegisterClient(driver,&p,path);
}
