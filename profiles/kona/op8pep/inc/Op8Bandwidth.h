/* SPDX-License-Identifier: MIT
 *  Inputs in bytes/s, prior to conversion to ICC kB/s.
 * No GMU ownership implied. This builds a candidate, never sends an RPMh transaction.
 */
#pragma once
#include "Op8Bcm.h"
typedef struct { ULONG unit,width; } KONA_BCM_AUX;
typedef struct {
    ULONG version,valid,dbReady,samples;
    KONA_BCM_AUX aux[3];
    Op8Command candidate[MaxCommands];
} KONA_BW_RECORD;
VOID Op8BandwidthInit(const UCHAR *db,ULONG size);
VOID Op8BandwidthSave(WDFKEY key);
BOOLEAN Op8BandwidthReady(VOID);
BOOLEAN Op8BandwidthCapture(const Op8Bw *levels,ULONG n,Op8Command *stage);
