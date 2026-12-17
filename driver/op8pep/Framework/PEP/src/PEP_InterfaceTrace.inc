/* 2026-12-13: Observe requests on this device
 * before KMDF interface matching. Do not publish a link, open another stack,
 * return an interface, change status, or retain caller memory. */
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS Op8TraceRequest;
static NTSTATUS Op8TraceRequest(WDFDEVICE device,PIRP irp)
{
    PIO_STACK_LOCATION stack=IoGetCurrentIrpStackLocation(irp);
    ULONG event=0;
    ULONG64 details=0;
    if(stack->MajorFunction==IRP_MJ_CREATE){
        event=OP8EV_OPEN_SEEN;
        details=irp->RequestorMode==KernelMode;
    }else if(stack->MajorFunction==IRP_MJ_PNP && stack->MinorFunction==IRP_MN_QUERY_INTERFACE &&
             irp->RequestorMode==KernelMode){
        const GUID *type=stack->Parameters.QueryInterface.InterfaceType;
        static const GUID bcm={0x99f8bbdb,0x5b65,0x444b,{0xad,0xbe,0x5b,0x87,0xef,0xed,0xd7,0x6c}};
        if(type && RtlEqualMemory(type,&ResourceType,sizeof(*type)))event=OP8EV_SMMC_SEEN;
        if(type && RtlEqualMemory(type,&bcm,sizeof(*type)))event=OP8EV_BCM_SEEN;
        details=((ULONG64)stack->Parameters.QueryInterface.Size<<32)|stack->Parameters.QueryInterface.Version;
    }
    if(event)Op8Log(event,STATUS_SUCCESS,details,Op8SmmcState());
    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(device,irp);
}
NTSTATUS Op8TraceInit(PWDFDEVICE_INIT init)
{
    UCHAR minor=IRP_MN_QUERY_INTERFACE;
    NTSTATUS st=WdfDeviceInitAssignWdmIrpPreprocessCallback(init,Op8TraceRequest,IRP_MJ_PNP,&minor,1);
    if(!NT_SUCCESS(st))return st;
    return WdfDeviceInitAssignWdmIrpPreprocessCallback(init,Op8TraceRequest,IRP_MJ_CREATE,NULL,0);
}
