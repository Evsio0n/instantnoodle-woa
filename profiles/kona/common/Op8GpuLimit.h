/* SPDX-License-Identifier: MIT
 *  The sampling application supplies observations
 * only. No input field selects voltage, clock, policy row or command.
 */
#pragma once
#define OP8_GPU_FILE L"\\\\.\\Op8GpuLoad"
#define OP8_GPU_VER 1u
#define OP8_GPU_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN,0x845,METHOD_BUFFERED,FILE_READ_ACCESS)
#define OP8_GPU_SAMPLE CTL_CODE(FILE_DEVICE_UNKNOWN,0x846,METHOD_BUFFERED,FILE_WRITE_ACCESS)
#define OP8_GPU_END CTL_CODE(FILE_DEVICE_UNKNOWN,0x847,METHOD_BUFFERED,FILE_WRITE_ACCESS)
#define OP8_GPU_VENDOR 0x4d4f4351u
#define OP8_GPU_CHIP 0x41333532u
typedef struct {
    ULONG version,load,low,high;
    ULONGLONG frequency,maximum;
} OP8_GPU_READING;
typedef struct {
    ULONG version,awake,connected,seen;
    ULONG requested,windows,effective,reason;
    ULONG samples,limited,peaks,expired;
    ULONGLONG frequency;
} OP8_GPU_ENVELOPE;
enum { CapIdle,CapLoad,CapWarm,CapThermal,CapStale,CapUnavailable,CapLost,CapMismatch };
#ifdef _KERNEL_MODE
#define OP8_LIMIT_NAME L"\\Callback\\IN2010AdrenoCoolingV1"
#define OP8_LIMIT_TAG 0x43415031u
enum { LimitInspect=1,LimitApply,LimitWithdraw };
typedef struct {
    ULONG operation,percentage;
    ULONGLONG deadline;
    NTSTATUS status;
    ULONG active,seen,os,effective,expired;
} OP8_COOL_MESSAGE;
static inline PCALLBACK_OBJECT Op8LimitLink(VOID)
{
    UNICODE_STRING name;OBJECT_ATTRIBUTES attr;PCALLBACK_OBJECT obj=NULL;
    RtlInitUnicodeString(&name,OP8_LIMIT_NAME);
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    if (ExCreateCallback(&obj,&attr,TRUE,FALSE)!=STATUS_SUCCESS) return NULL;
    return obj;
}
#endif
