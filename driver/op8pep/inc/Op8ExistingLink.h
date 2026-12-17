/* 2026-12-13:
 * For a serialized PASSIVE_LEVEL PnP owner only. No interface registration,
 * no name parsing. Both global and PDO-specific enumerations must resolve
 * to the same sole, inactive instance. Caller must separately verify policy.
 * Link storage stays owned until disable succeeds or PnP removes the device. */
#pragma once
#ifndef OP8_EXISTING_LINK_DEFINED
typedef struct {
    PWSTR allocation;
    UNICODE_STRING name;
} OP8_EXISTING_LINK;
#endif
static NTSTATUS Op8SoleLink(const GUID *type,PDEVICE_OBJECT pdo,ULONG flags,
                            PWSTR *buffer,UNICODE_STRING *name)
{
    *buffer=NULL;
    NTSTATUS s=IoGetDeviceInterfaces(type,pdo,flags,buffer);
    if(s!=STATUS_SUCCESS)return NT_SUCCESS(s)?STATUS_UNSUCCESSFUL:s;
    if(!*buffer || !**buffer)return STATUS_NOT_FOUND;
    RtlInitUnicodeString(name,*buffer);
    if(name->Length>=0xfffcu || (*buffer)[name->Length/sizeof(WCHAR)+1])
        return STATUS_OBJECT_NAME_COLLISION;
    return STATUS_SUCCESS;
}
static NTSTATUS Op8DropLink(OP8_EXISTING_LINK *state,BOOLEAN removed)
{
    if(!state || KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    if(!state->allocation)return STATUS_SUCCESS;
    NTSTATUS s=removed?STATUS_SUCCESS:IoSetDeviceInterfaceState(&state->name,FALSE);
    if(NT_SUCCESS(s) || s==STATUS_OBJECT_NAME_NOT_FOUND || s==STATUS_NOT_FOUND){
        ExFreePool(state->allocation);RtlZeroMemory(state,sizeof(*state));
        return STATUS_SUCCESS;
    }
    return s;
}
static NTSTATUS Op8ClaimLink(OP8_EXISTING_LINK *state,const GUID *type,PDEVICE_OBJECT pdo,BOOLEAN authorized,BOOLEAN probeOnly)
{
    PWSTR global=NULL,local=NULL,active=NULL,check=NULL;
    UNICODE_STRING allName,localName,checkName;
    const ULONG flags=DEVICE_INTERFACE_INCLUDE_NONACTIVE;
    NTSTATUS s;
    if(!state || !type || !pdo || !authorized || state->allocation ||
       KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    s=Op8SoleLink(type,NULL,flags,&global,&allName);
    if(s!=STATUS_SUCCESS)goto done;
    s=Op8SoleLink(type,pdo,flags,&local,&localName);
    if(s!=STATUS_SUCCESS)goto done;
    if(!RtlEqualUnicodeString(&allName,&localName,TRUE)){s=STATUS_DEVICE_CONFIGURATION_ERROR;goto done;}
    s=IoGetDeviceInterfaces(type,NULL,0,&active);
    if(s!=STATUS_SUCCESS){if(NT_SUCCESS(s))s=STATUS_UNSUCCESSFUL;goto done;}
    if(!active || *active){s=STATUS_DEVICE_BUSY;goto done;}
    /* 2026-12-13: Preflight before irreversible
     * registration. The real claim repeats all checks after registration. */
    if(probeOnly)goto done;
    s=IoSetDeviceInterfaceState(&localName,TRUE);
    if(s!=STATUS_SUCCESS){
        if(NT_SUCCESS(s))s=STATUS_DEVICE_BUSY;
        goto done;
    }
    state->allocation=local;state->name=localName;local=NULL;
    s=Op8SoleLink(type,NULL,flags,&check,&checkName);
    if(s!=STATUS_SUCCESS || !RtlEqualUnicodeString(&allName,&checkName,TRUE)){
        NTSTATUS undo=Op8DropLink(state,FALSE);
        s=NT_SUCCESS(undo)?STATUS_DEVICE_CONFIGURATION_ERROR:undo;
    }
done:
    if(global)ExFreePool(global);
    if(local)ExFreePool(local);
    if(active)ExFreePool(active);
    if(check)ExFreePool(check);
    return s;
}
