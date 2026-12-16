/* 2026-12-14:
 * Read-only record of each GxMD PSTATE_SET: how many PSTATE entries it has, and its INIT_PSTATE and
 * PREPARE_PSTATE indexes. qcpep 39fafcd6 stores these per set (sub_1401EA8A8: type 0 INIT also sets the
 * current index, type 2 PREPARE goes to +64), applies PREPARE to every set at PREPARE_DEVICE (0x1400A0800 ->
 * 0x1400811C8 -> 0x1400ABBE0, which sets the current index) and answers QUERY_CURRENT_COMPONENT_PERF_STATE
 * with that index (0x1400B8C10). op8pep never runs ACPI actions, so a PREPARE target that has actions is
 * dropped here; nothing in this file evaluates or applies a state. Uses the helpers of GpuFState.inc. */
static BOOLEAN GpuIs(const ACPI_METHOD_ARGUMENT UNALIGNED *arg,const char *text)
{
    return arg && arg->Type==ACPI_METHOD_ARGUMENT_STRING && arg->DataLength==strlen(text)+1 &&
           Op8ArgIsString(arg,text);
}
static BOOLEAN GpuReadIndex(OP8_ARGS *it,ULONG *value)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg=Op8ArgsNext(it);
    ULONG64 v=0;
    if(!arg || arg->Type!=ACPI_METHOD_ARGUMENT_INTEGER || (arg->DataLength!=4 && arg->DataLength!=8))
        return FALSE;
    RtlCopyMemory(&v,(const VOID *)arg->Data,arg->DataLength);
    if(v>=OP8_PSTATE_NONE)return FALSE;
    *value=(ULONG)v;
    return TRUE;
}
/* One PSTATE_SET body after its number. PSTATE entries must be numbered 0,1,2,... like qcpep's array. */
static BOOLEAN GpuPstateSet(OP8_ARGS set,OP8_GPU_PSTATE_SET *out)
{
    ULONG states=0,init=OP8_PSTATE_NONE,prepare=OP8_PSTATE_NONE,acted[4]={0};
    BOOLEAN seenInit=FALSE,seenPrepare=FALSE;
    while(set.Cur!=set.End){
        OP8_ARGS entry;
        const ACPI_METHOD_ARGUMENT UNALIGNED *arg=Op8ArgsNext(&set),*name;
        ULONG v;
        if(!arg || arg->Type!=ACPI_METHOD_ARGUMENT_PACKAGE || !NT_SUCCESS(Op8ArgsInPackage(arg,&entry)))
            return FALSE;
        name=Op8ArgsNext(&entry);
        if(GpuIs(name,"PSTATE")){
            if(states>=128 || !GpuReadIndex(&entry,&v) || v!=states)return FALSE;
            if(entry.Cur!=entry.End)acted[v/32]|=1u<<(v%32);
            states++;
        }else if(GpuIs(name,"INIT_PSTATE") || GpuIs(name,"PREPARE_PSTATE")){
            BOOLEAN isInit=GpuIs(name,"INIT_PSTATE");
            if((isInit?seenInit:seenPrepare) || !GpuReadIndex(&entry,&v) || entry.Cur!=entry.End)return FALSE;
            if(isInit){seenInit=TRUE;init=v;}else{seenPrepare=TRUE;prepare=v;}
        }else if(!name || name->Type!=ACPI_METHOD_ARGUMENT_STRING){
            return FALSE;
        }
    }
    if(!states)return FALSE;
    /* qcpep applies PREPARE only when the index is inside the set (0x1400A0800: v21 != 4095 && v21 < count). */
    if(init>=states)init=OP8_PSTATE_NONE;
    if(prepare>=states || (acted[prepare/32]&(1u<<(prepare%32))))prepare=OP8_PSTATE_NONE;
    out->States=(USHORT)states;
    out->Init=(USHORT)init;
    out->Prepare=(USHORT)prepare;
    out->Reserved=0;
    return TRUE;
}
static BOOLEAN GpuPstateRecord(ULONG index,OP8_ARGS top,OP8_GPU_PSTATE *out)
{
    OP8_ARGS device,component;
    ULONG n=0;
    RtlZeroMemory(out,sizeof(*out));
    if(index>=12 || !GpuPackage(&top,&device) || !GpuText(&device,"DEVICE") || !GpuText(&device,"\\_SB.GPU0") ||
       !GpuPackage(&device,&component) || !GpuText(&component,"COMPONENT") || !GpuNumber(&component,index))
        return FALSE;
    while(component.Cur!=component.End){
        OP8_ARGS entry,probe;
        ULONG j;
        if(!GpuPackage(&component,&entry))return FALSE;
        probe=entry;
        if(!GpuIs(Op8ArgsNext(&probe),"PSTATE_SET"))continue;
        if(n>=OP8_GPU_PSTATE_SETS || !GpuReadIndex(&probe,&j) || j!=n || !GpuPstateSet(probe,&out->Set[n]))
            return FALSE;
        n++;
    }
    out->Sets=n;
    return n!=0;
}
