/* SPDX-License-Identifier: MIT
 *  Decoder thread to the board power provider.
 * No I/O request from user mode can specify the clock or an MMIO address.
 */
#pragma once
#define OP8_VIDEO_CHANNEL L"\\Callback\\Op8In2010VideoPowerV1"
#define OP8_VIDEO_TAG 0x56433031u
enum { VcAcquire=1,VcLoaded,VcRelease,VcQuarantine,VcFrame,VcBaseline,VcConfirmed,VcCheck };
typedef struct {
    ULONG64 lease;
    ULONG size,operation,width,height,rate;
    NTSTATUS status;
} OP8_VIDEO_POWER;
