/* SPDX-License-Identifier: MIT
 *  Point-to-point notifications in the kernel.
 * Integers only, no device pointers, MMIO requests or user interface. */
#pragma once
#define OP8_PON_EVENT L"\\Callback\\IN2010PonEvent1"
#define OP8_PON_PROBE L"\\Callback\\IN2010PonQuery1"
#define OP8_PON_MAGIC 0x504f4e31u
enum { PonMapped=1,PonEnabled=2,PonArmed=4,PonDark=8,PonTripped=16,
       PonRequired=PonMapped|PonEnabled|PonArmed|PonDark };
static inline PCALLBACK_OBJECT Op8KeyChannel(PCWSTR path)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attrs;
    PCALLBACK_OBJECT result=NULL;
    RtlInitUnicodeString(&name,path);
    InitializeObjectAttributes(&attrs,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    return ExCreateCallback(&result,&attrs,TRUE,FALSE)==STATUS_SUCCESS?result:NULL;
}
