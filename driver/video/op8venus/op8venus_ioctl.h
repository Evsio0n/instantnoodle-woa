/* SPDX-License-Identifier: MIT */
#pragma once
/* 2026-12-16: the interface of op8venus.sys, shared by the driver, the test tool and later the
   D3D11 video shim. Device \\.\Op8Venus, one decoder at a time.
     OPEN    in OP8V_OPEN, out OP8V_OPENED. Starts Venus and a VP9 or H.264 session for this size (about 0.3 s). The handle owns the decoder
             until CLOSE or until the handle goes away. Another caller gets STATUS_DEVICE_BUSY.
     DECODE  in OP8V_DECODE followed by one VP9 frame (a superframe must be split first: refused), out the picture. Returns when the
             picture is there. Output = linear NV12: OutPitch * Height luma bytes, then OutPitch * Height / 2 chroma bytes.
             ShowSlot: OP8V_NO_SLOT for a shown frame. For a hidden one (show_frame = 0) a slot this frame refreshes: the driver then
             adds a show_existing_frame packet, because Venus never gives out a hidden picture by itself.
             H.264 (v3): one access unit in Annex B, SPS and PPS in the first one, 8-bit 4:2:0, progressive; Width and Height of OPEN are
             the coded size (multiples of 16); ShowSlot = OP8V_NO_SLOT. Pictures come back in decode order, one per DECODE.
             An error ends the decoder: CLOSE and OPEN again.
     CLOSE   ends the session and stops Venus.
   v2: opened by administrators and by ordinary users down to low integrity (a browser's GPU process); see Protect() in op8venus.c. */
#include <stdint.h>
#define OP8V_VERSION 1u
#define OP8V_CODEC_VP9 0x30395056u          /* 'VP90' */
#define OP8V_CODEC_H264 0x34363248u         /* 'H264' */
#define OP8V_NO_SLOT 0xFFFFFFFFu
#define OP8V_CTL(n, m) ((0x22u << 16) | (3u << 14) | ((0x900u + (n)) << 2) | (m))      /* FILE_DEVICE_UNKNOWN, read + write access */
#define IOCTL_OP8V_OPEN   OP8V_CTL(0, 0)    /* METHOD_BUFFERED */
#define IOCTL_OP8V_DECODE OP8V_CTL(1, 2)    /* METHOD_OUT_DIRECT */
#define IOCTL_OP8V_CLOSE  OP8V_CTL(2, 0)
typedef struct { uint32_t Version, Codec, Width, Height, Reserved[4]; } OP8V_OPEN;
typedef struct { uint32_t Version, MaxFrameBytes, StartUs, Reserved; } OP8V_OPENED;
typedef struct { uint32_t Version, FrameBytes, ShowSlot, OutPitch, Reserved[4]; } OP8V_DECODE;
