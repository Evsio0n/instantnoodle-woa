/* SPDX-License-Identifier: MIT */
/* volbus.h -- the volume keys on the PM8150: GPIO 6 (up) and GPIO 7 (down), low while pressed.
 * PASSIVE_LEVEL only. */
#pragma once
#include <ntddk.h>

#define VOLUME_KEYS 2u
#define VOLUME_UP   1u /* bit 0 of a key mask, and of the HID report */
#define VOLUME_DOWN 2u

typedef struct {
    volatile UCHAR *page[VOLUME_KEYS]; /* this processor's own channel of the SPMI arbiter */
    BOOLEAN armed[VOLUME_KEYS];
    ULONG faults;                      /* keys switched off because the power chip did not answer */
    FAST_MUTEX busy;                   /* one transfer at a time on a channel */
} VOLUME_BUS;

NTSTATUS VolumeBusOpen(VOLUME_BUS *b);      /* finds the channels, checks that both pins are inputs; changes nothing */
VOID VolumeBusClose(VOLUME_BUS *b);
BOOLEAN VolumeBusArm(VOLUME_BUS *b);        /* an interrupt at every press and release */
VOID VolumeBusDisarm(VOLUME_BUS *b);
BOOLEAN VolumeBusInterrupt(VOLUME_BUS *b);  /* TRUE: one of the keys caused it, and it is cleared */
UCHAR VolumeBusPressed(VOLUME_BUS *b);      /* key mask; a key that cannot be read counts as released */
