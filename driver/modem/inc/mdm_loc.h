/* SPDX-License-Identifier: MIT */
/*
 * mdm_loc.h -- the modem's satellite receiver (QMI LOC, service 0x10): its reports taken apart.
 * The messages are libqmi's (data/qmi-service-loc.json); this modem takes a start with client type 1 only (else the
 * receiver answers "locked"). No floating point: numbers stay the bits of IEEE doubles. Where the phone is goes to
 * Windows' location service only; the log gets counts and qualities.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define MDM_SKY        64u
#define MDM_LOC_REPORT 0x0024u
#define MDM_LOC_SKY    0x0025u

enum {
    MDM_FIX_LATITUDE,
    MDM_FIX_LONGITUDE,
    MDM_FIX_ERROR,
    MDM_FIX_ERROR_MINOR,
    MDM_FIX_ERROR_MAJOR,
    MDM_FIX_ERROR_ANGLE,
    MDM_FIX_SPEED,
    MDM_FIX_SPEED_ERROR,
    MDM_FIX_ELLIPSOID,
    MDM_FIX_ALTITUDE,
    MDM_FIX_ALTITUDE_ERROR,
    MDM_FIX_HEADING,
    MDM_FIX_HEADING_ERROR,
    MDM_FIX_PDOP,
    MDM_FIX_HDOP,
    MDM_FIX_VDOP,
    MDM_FIX_NUMBERS
};

struct mdm_sky {
    uint32_t n, signals; /* satellites kept, and of them with a signal */
    uint32_t best;       /* the strongest, in tenths of a dB-Hz */

    struct {
        uint16_t id;
        bool used;
        uint64_t elevation, azimuth, signal;
    } sat[MDM_SKY]; /* doubles */
};

struct mdm_fix {
    uint32_t serial;                          /* counts the reports with a place */
    uint32_t status;                          /* 0 a fix, 1 on its way to one, else the receiver's reason for none */
    uint32_t has;                             /* bit n: number[n] is there */
    uint64_t number[MDM_FIX_NUMBERS];         /* doubles: degrees, metres, metres per second */
    uint32_t confidence, altitude_confidence; /* percent, 0 not said */
    uint32_t used;                            /* satellites in it */
    uint64_t utc_ms;                          /* since 1970, 0 not said */
    struct mdm_sky sky;
};

/* a float's bits as a double's; NaN and infinity: false */
bool mdm_loc_double(uint32_t bits, uint64_t *out);
/* tenths of a not negative float, capped; 0xffffffff for what is none */
uint32_t mdm_loc_tenths(uint32_t bits);
/* A position report's TLVs into *f (its sky's marks of used satellites too); true: it has a place. */
bool mdm_loc_report(struct mdm_fix *f, const uint8_t *b, uint32_t n);
/* The satellites' TLVs into *s; false: the list has another shape. */
bool mdm_loc_sky(struct mdm_sky *s, const uint8_t *b, uint32_t n);
/* The requests this driver sends, into t (its size returned): the time (ms since 1970), what to hear of, start,
 * stop. */
uint32_t mdm_loc_time(uint8_t t[24], uint64_t utc_ms);
uint32_t mdm_loc_events(uint8_t t[24], bool on);
uint32_t mdm_loc_start(uint8_t t[32], uint32_t interval_ms);
uint32_t mdm_loc_stop(uint8_t t[8]);
/* whether a request is one of these and nothing else */
bool mdm_loc_allowed(uint16_t message, const uint8_t *t, uint32_t n);
