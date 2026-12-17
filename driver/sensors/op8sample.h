/* SPDX-License-Identifier: MIT */
/* Shared between op8slpi.sys (producer) and op8sens.sys (consumer): one sample per ExNotifyCallback on
   \Callback\Op8Sensors, Argument1 = const OP8_SAMPLE *, Argument2 = NULL, at PASSIVE_LEVEL. Values are the SEE
   sensor's own (Android axes), in fixed point. */
#pragma once
#define OP8_SAMPLE_CALLBACK L"\\Callback\\Op8Sensors"
enum { OP8_ACCEL = 1,   /* v[0..2] m/s^2 x 1000 */
       OP8_GYRO = 2,    /* v[0..2] rad/s x 1000 */
       OP8_MAG = 3,     /* v[0..2] uT x 100 (uncalibrated) */
       OP8_PROX = 4,    /* v[0] near 1 / far 0, v[1] raw ADC */
       OP8_ALS = 5 };   /* v[0] lux x 100 */
typedef struct { ULONG kind, status; ULONG64 ticks; LONG v[4]; } OP8_SAMPLE;
