/* SPDX-License-Identifier: MIT */
/* Only two exact DSP request pairs. No generic
 * address/value interface. Execute synchronously at PASSIVE_LEVEL. */
#pragma once
#define KONA_RAIL_CHANNEL L"\\Callback\\Op8DspRailsV1"
typedef struct {
    ULONG client,addr[2],corner[2];
    NTSTATUS result;
} KONA_DSP_VOTE;
#ifdef OP8_DSP_CLIENT
static BOOLEAN RpmhVote(const ULONG *a,const ULONG *v,ULONG n)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !a || !v || n!=2) return FALSE;
    KONA_DSP_VOTE msg={OP8_DSP_CLIENT,{a[0],a[1]},{v[0],v[1]},STATUS_DEVICE_NOT_READY};
    UNICODE_STRING name;
    RtlInitUnicodeString(&name,KONA_RAIL_CHANNEL);
    OBJECT_ATTRIBUTES attr;
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    PCALLBACK_OBJECT ch=NULL;
    if (!NT_SUCCESS(ExCreateCallback(&ch,&attr,FALSE,FALSE))) return FALSE;
    ExNotifyCallback(ch,(PVOID)(ULONG_PTR)0x44535031,&msg);
    ObDereferenceObject(ch);
    return msg.result==STATUS_SUCCESS;
}
#endif
