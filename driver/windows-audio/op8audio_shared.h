// SPDX-License-Identifier: MIT
// Kernel-only protocol between the board WaveRT frontend and its ADSP backend.
#pragma once
#define OP8_AUDIO_CALLBACK L"\\Callback\\Op8Audio"
#define OP8_AUDIO_MAGIC 0x32413850u
enum { OP8_AUDIO_RUN = 1, OP8_AUDIO_STOP = 2, OP8_AUDIO_CAPTURE_RUN = 3, OP8_AUDIO_CAPTURE_STOP = 4 };
typedef struct {
    ULONG Magic, Size;
    UCHAR *Ring;
    ULONG RingBytes;
    volatile LONG State;
    volatile LONG Streaming;
    volatile ULONG ReadPos;
    volatile ULONG64 ReadTotal;
    volatile ULONG64 LastAdvance;
    volatile LONG Error;
    volatile LONG Accepted;
} OP8_AUDIO_SHARED;
// RUN and STOP notifications are synchronous and issued at PASSIVE_LEVEL.
// RUN sets Accepted to 1 after the backend owns the ring. STOP must drain
// every worker reference, detach the shared block and clear Accepted before
// returning. Backend unload must drain accepted rings before unregistering or
// releasing its last protections against a concurrent frontend STOP.
