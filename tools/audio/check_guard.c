// SPDX-License-Identifier: MIT
// Offline regression for the digital limit used by the IN2010 render backend.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int64_t LONG64;
typedef uint64_t ULONG64;
typedef int16_t SHORT;
typedef void VOID;
#define RtlZeroMemory(address, length) memset(address, 0, length)
#include "../../driver/adsp/guard.inc"

static int exercise(unsigned channel, int input_peak, int gain_db)
{
    // A 1 kHz square wave at 48 kHz; keep the opposite channel silent.
    SHORT block[2 * 240];
    unsigned peak = 0;
    GuardReset(gain_db);
    for (unsigned period = 0; period < 400; ++period) {
        memset(block, 0, sizeof(block));
        for (unsigned i = 0; i < 240; ++i)
            block[2 * i + channel] = (SHORT)(i % 48 < 24 ? input_peak : -input_peak);
        GuardProcess(block, 240);
        for (unsigned i = 0; i < 240; ++i) {
            if (block[2 * i + (1 - channel)] != 0)
                return 1;
            int sample = block[2 * i + channel];
            unsigned level = (unsigned)(sample < 0 ? -sample : sample);
            if (level > peak)
                peak = level;
        }
    }
    printf("channel %u, input peak %d, gain %d dB: output peak %u\n", channel, input_peak, gain_db, peak);
    // Q15 ceiling at -3 dBFS, allowing one count for fixed-point rounding.
    return (input_peak == 0) != (peak == 0) || peak > 23200;
}

int main(void)
{
    return exercise(0, 0, 0) || exercise(0, 32767, 0) ||
           exercise(1, 32767, 0) || exercise(0, 32767, 12) || exercise(1, 3000, 0);
}
