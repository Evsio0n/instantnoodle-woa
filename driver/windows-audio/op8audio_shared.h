/* SPDX-License-Identifier: MIT */
/* op8audio.sys (PortCls WaveRT miniport) <-> op8adsp.sys (ADSP / APR / amplifiers): one shared block per direction,
   handed over through the kernel callback object \Callback\Op8Audio (OBJ_PERMANENT; whichever driver comes first
   creates it).
   ExNotifyCallback(obj, (PVOID)op, shared): op 1 RUN (ring filled in, consume it), 2 STOP (returns once op8adsp no
   longer touches the ring, or after 100 ms; capture STOP after 300 ms). The playback ring is the WaveRT buffer: 48
   kHz, 16-bit, 2 channels, written by the audio engine ahead of ReadPos; op8adsp copies one DSP period (240 frames,
   5 ms) at a time and advances ReadPos (bytes, modulo RingBytes). */
#pragma once
#define OP8_AUDIO_CALLBACK L"\\Callback\\Op8Audio"
#define OP8_AUDIO_MAGIC    0x4f413850u /* 'P8AO' */

enum { OP8_AUDIO_RUN = 1, OP8_AUDIO_STOP = 2, OP8_AUDIO_CAPTURE_RUN = 3, OP8_AUDIO_CAPTURE_STOP = 4 };

/* capture: the same block, ReadPos is where op8adsp has written up to (48 kHz, 16-bit, 1 channel) */
typedef struct {
    ULONG Magic, Size;
    UCHAR *Ring;
    ULONG RingBytes;
    volatile LONG State;          /* 0 stopped, 1 run asked */
    volatile LONG Streaming;      /* op8adsp: 1 from stream start-up until it stops using the ring */
    volatile ULONG ReadPos;       /* bytes, modulo RingBytes */
    volatile ULONG64 ReadTotal;   /* bytes since RUN */
    volatile ULONG64 LastAdvance; /* KeQueryInterruptTime() of the last advance */
    volatile LONG Error;          /* op8adsp: why it could not stream (0 none) */
} OP8_AUDIO_SHARED;
