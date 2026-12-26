/* SPDX-License-Identifier: MIT */
/*
 * What the modem's driver (op8mdm.sys) and the audio DSP's driver (op8adsp.sys) say to each other for a call's sound,
 * through the kernel callback object \Callback\Op8Voice (either driver creates it, both register). A notification runs
 * the other side's function in the notifier's thread before it returns, so the structure handed over also carries the
 * answer back. Each side ignores the operations it sends itself.
 *
 * The DSP talks to the modem by itself (MHI channels of its own). This side only carries the messages of the DSP's
 * GLINK channel "mhi_sat" between the DSP's driver, which owns GLINK, and the modem's driver, which owns MHI; and the
 * modem's driver says when a call wants its sound, which the DSP's driver then sets up (drivers/audio/op8adsp/src/voice.c).
 */
#pragma once

#define OP8_VOICE_CALLBACK L"\\Callback\\Op8Voice"
#define OP8_VOICE_MAGIC    0x3156384fu
#define OP8_VOICE_BYTES    1024u

enum {
    OP8_VOICE_TO_MODEM =
        1, /* DSP's driver -> modem's: a message of the DSP's (OP8_VOICE_MESSAGE); Taken set by the modem's */
    OP8_VOICE_TO_DSP =
        2, /* modem's driver -> DSP's: a message for the DSP (OP8_VOICE_MESSAGE); Taken set by the DSP's */
    OP8_VOICE_MODEM =
        3 /* modem's driver -> DSP's: OP8_VOICE_STATE, the first half filled; the DSP's fills the second */
};

typedef struct {
    ULONG Magic;
    ULONG Length;
    ULONG Taken;
    UCHAR Data[OP8_VOICE_BYTES];
} OP8_VOICE_MESSAGE;

typedef struct {
    ULONG Magic;
    /* the modem's driver says */
    ULONG Run;     /* which run of the modem this is; 0: the modem is not up */
    ULONG Call;    /* not 0 while a call wants its sound: 1 a call of the modem's first subscription, 2 of the second
                      (each has a voice of its own name at the DSP) */
    ULONG Speaker; /* 1: on the loudspeakers, 0: on the earpiece */
    /* the DSP's driver answers */
    ULONG DspOpen; /* the DSP's "mhi_sat" channel is open both ways */
    ULONG Mailbox; /* the run of the modem the DSP was told the mailbox for; 0 none */
    ULONG Sound;   /* 0 down, 1 coming up, 2 up, 3 could not be brought up */
    ULONG Step;    /* where the last bring-up stopped, 0 nowhere */
    ULONG Status;  /* the DSP's status there */
    ULONG Route;   /* where the call's sound is now: 0 nowhere, 1 the earpiece, 2 hands-free (both speakers) */
} OP8_VOICE_STATE;
