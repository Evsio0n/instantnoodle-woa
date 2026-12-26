/* SPDX-License-Identifier: MIT */
#pragma once
/* \\.\Op8Venus accepts one decoder owner at a time. All reserved fields must be zero.
   OPEN takes OP8V_OPEN and returns OP8V_OPENED. The file object owns the
   decoder until CLOSE or cleanup. Another owner receives STATUS_DEVICE_BUSY.
   DECODE takes OP8V_DECODE followed by FrameBytes bytes and returns linear NV12.
   OutPitch is the byte stride for Height luma rows and Height/2 chroma rows.
   VP9 profile 0 takes one frame without a superframe index. Use OP8V_NO_SLOT
   for a visible frame or a refreshed slot (0..7) to show a hidden frame.
   H.264 takes one progressive 8-bit 4:2:0 Annex B access unit in decode order.
   Include SPS/PPS at startup, use coded dimensions and set ShowSlot to OP8V_NO_SLOT.
   HEVC takes the same with VPS, SPS and PPS: Main profile, 8-bit 4:2:0, coded dimensions in multiples of 8.
   STATUS_DATA_ERROR returns a damaged picture. STATUS_NO_DATA_DETECTED returns
   no picture. Neither result alone ends the session. CLOSE waits for teardown. */
#include <stdint.h>

#define OP8V_VERSION    1u
#define OP8V_CODEC_VP9  0x30395056u /* 'VP90' */
#define OP8V_CODEC_H264 0x34363248u /* 'H264' */
#define OP8V_CODEC_HEVC 0x43564548u /* 'HEVC' */
#define OP8V_NO_SLOT    0xFFFFFFFFu
#define OP8V_CTL(n, m) \
    ((0x22u << 16) | (3u << 14) | ((0x900u + (n)) << 2) | (m)) /* FILE_DEVICE_UNKNOWN, read + write access */
#define IOCTL_OP8V_OPEN   OP8V_CTL(0, 0)                       /* METHOD_BUFFERED */
#define IOCTL_OP8V_DECODE OP8V_CTL(1, 2)                       /* METHOD_OUT_DIRECT */
#define IOCTL_OP8V_CLOSE  OP8V_CTL(2, 0)

typedef struct {
    uint32_t Version, Codec, Width, Height, Reserved[4];
} OP8V_OPEN;

typedef struct {
    uint32_t Version, MaxFrameBytes, StartUs, Reserved;
} OP8V_OPENED;

typedef struct {
    uint32_t Version, FrameBytes, ShowSlot, OutPitch, Reserved[4];
} OP8V_DECODE;
