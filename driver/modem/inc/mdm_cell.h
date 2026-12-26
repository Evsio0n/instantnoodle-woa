/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_cell.h -- the card's files, network codes and the signal as Windows is told them */
#pragma once
#include "mdm.h"

/* MBIM 1.0's numbers for the states Windows is told */
enum {
    MDM_READY_OFF,
    MDM_READY_INITIALIZED,
    MDM_READY_NO_SIM,
    MDM_READY_BAD_SIM,
    MDM_READY_FAILURE,
    MDM_READY_NOT_ACTIVATED,
    MDM_READY_LOCKED
};

enum {
    MDM_REG_UNKNOWN,
    MDM_REG_DEREGISTERED,
    MDM_REG_SEARCHING,
    MDM_REG_HOME,
    MDM_REG_ROAMING,
    MDM_REG_PARTNER,
    MDM_REG_DENIED
};

enum { MDM_PACKET_UNKNOWN, MDM_PACKET_ATTACHING, MDM_PACKET_ATTACHED, MDM_PACKET_DETACHING, MDM_PACKET_DETACHED };

enum { MDM_ACT_UNKNOWN, MDM_ACT_ACTIVATED, MDM_ACT_ACTIVATING, MDM_ACT_DEACTIVATED, MDM_ACT_DEACTIVATING };

#define MDM_CLASS_GPRS   0x01u
#define MDM_CLASS_UMTS   0x04u
#define MDM_CLASS_LTE    0x20u
#define MDM_CLASS_NSA    0x40u /* 5G beside LTE, and 5G on its own (MBIM's extensions 2.0) */
#define MDM_CLASS_SA     0x80u
#define MDM_RSRP_UNKNOWN 127u
#define MDM_SNR_UNKNOWN  128u

/*
 * What Windows is told about the modem, the card and the network. mdm_run.c keeps it up to date from the modem's QMI
 * answers; mdm_mbim.c reads it. The identifiers in it (the device's, the card's and the subscriber's numbers, the
 * networks' codes and names, the access point's name, the session's addresses) are for Windows alone: they are never
 * logged and never put in the result, which only says how long each is.
 */
struct mdm_cell {
    bool modem;         /* the modem answered: its DMS service is there */
    char device_id[16]; /* IMEI */
    char firmware[31], hardware[31];
    uint32_t ready; /* MDM_READY_* */
    uint32_t pin;   /* what the card waits for: 0 nothing, 1 PIN1, 2 PUK1 */
    char subscriber_id[16], iccid[21];
    bool radio; /* online */
    /* Windows' switch is off and the modem stays online for
       calls and messages: Windows is told of a radio that is off, with no network and no data */
    bool data_off;
    bool sms_road; /* a network or the IMS of the card messages go out by stands, whatever the switch says */
    char home_id[7], home_name[21];
    uint32_t reg, packet; /* MDM_REG_*, MDM_PACKET_* */
    uint32_t data_class;  /* MDM_CLASS_* of the serving radio */
    uint32_t classes;     /* what the cell offers: data_class, and 5G beside it when it says so */
    uint32_t nr_rsrp,
        nr_snr; /* the 5G signal on MBIM's scales, MDM_RSRP_UNKNOWN and MDM_SNR_UNKNOWN when not measured */
    uint32_t slot, slot_state[2]; /* the slot in use (1, 2; 0 none), the two slots as MBIM's UICC slot states */
    char serving_id[7], serving_name[21];
    uint32_t rssi;      /* 0..31, 99 unknown */
    bool sms_ims;       /* the modem's IMS carries messages now, over Wi-Fi: no cellular network is needed */
    bool wifi_calls;    /* the card's IMS stands and its voice goes over Wi-Fi */
    uint32_t slot_kept; /* the slot chosen before; Windows' question at the start can come before the card is read */
    uint64_t up_bps, down_bps;                    /* the channel's highest rates, 0 unknown */
    uint32_t activation;                          /* MDM_ACT_* of the one session */
    uint32_t nw_error;                            /* the network's cause when the last start was refused, 0 none */
    uint32_t address, gateway, mask, dns[2], mtu; /* a.b.c.d as a << 24 | b << 16 | c << 8 | d */
    bool profile;                                 /* the modem's default profile was read */
    char apn[101];
    uint32_t profile_auth; /* MBIM: 0 none, 1 PAP, 2 CHAP */
    uint64_t in_octets, in_packets, out_octets, out_packets;
    uint32_t in_discards, out_discards;
};

/* Digits of a card file in swapped BCD up to the filler (the card's number, EF 2FE2); their count, 0 when `size` is
   too small. */
uint32_t mdm_bcd_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* The subscriber's number out of EF 6F07 (a length byte, then swapped BCD after a parity half); 0 when it is not
 * one. */
uint32_t mdm_imsi_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* `n` bytes copied as text when all are digits; else 0. */
uint32_t mdm_digits_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* A network's code, "46000" or "310260" (`three`: its second part has three digits); 0 when out of range. */
uint32_t mdm_plmn_text(uint32_t mcc, uint32_t mnc, bool three, char *out, uint32_t size);
/* The printable ASCII of a name, at most size - 1 characters. */
uint32_t mdm_name_text(const uint8_t *d, uint32_t n, char *out, uint32_t size);
/* the card's own network out of the card: EF AD (6FAD, how many of the subscriber's digits name the network) with
   the subscriber's number, and EF SPN (6F46, the operator's name; only its plain letters). 0: the card does not say. */
uint32_t mdm_home_text(const uint8_t *ad, uint32_t n, const char *subscriber, char *out, uint32_t size);
uint32_t mdm_spn_text(const uint8_t *spn, uint32_t n, char *out, uint32_t size);
/* dBm on MBIM's scale: 0 (-113 or less) .. 31 (-51 or more), 99 unknown. */
uint32_t mdm_rssi_code(int32_t dbm);
/* a 5G cell's strength (dBm) and signal to noise (tenths of a dB) on the scales of MBIM's extensions 2.0:
   0 (below -156) .. 126 (-31 or more); 0 (below -23) .. 127 (40 or more); -32768: unknown. */
uint32_t mdm_rsrp_code(int32_t dbm);
uint32_t mdm_snr_code(int32_t tenths);
/* QMI's radio interface as an MBIM data class, 0 when there is none for it. */
uint32_t mdm_data_class(uint32_t radio_interface);
