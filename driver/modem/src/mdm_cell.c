/* SPDX-License-Identifier: MIT */
/*
 * How the modem's answers become what Windows is told: the card's and the subscriber's numbers out of the card's
 * files, a network's code, the signal on MBIM's scale, the radio's data class. Nothing here logs: the numbers only
 * ever go into struct mdm_cell, and from there into MBIM answers for Windows (mdm_mbim.c).
 *
 * Sources: 3GPP TS 31.102 (EF ICCID 2FE2, EF IMSI 6F07: swapped BCD), MBIM 1.0 section 10.5 (the signal scale is that
 * of 3GPP TS 27.007 +CSQ: 0 = -113 dBm or less, 31 = -51 dBm or more, 99 unknown), libqmi's radio interface numbers.
 */
#include "mdm.h"
#include "mdm_cell.h"

uint32_t mdm_bcd_text(const uint8_t *d, uint32_t n, char *out, uint32_t size)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < n * 2; i++) {
        uint8_t nibble = i & 1 ? d[i / 2] >> 4 : d[i / 2] & 15u;
        if (nibble == 15)
            break; /* the filler at the end */
        if (k + 1 >= size)
            return 0;
        /* (some cards carry the values 10..14 in their number: written as A..E, as ModemManager does) */
        out[k++] = (char)(nibble < 10 ? '0' + nibble : 'A' + nibble - 10);
    }
    if (size)
        out[k] = 0;
    return k;
}

uint32_t mdm_imsi_text(const uint8_t *d, uint32_t n, char *out, uint32_t size)
{
    uint32_t k = 0, used;
    if (n < 2 || d[0] < 1 || d[0] > 8 || d[0] + 1u > n)
        return 0;
    used = d[0];
    /* the first byte's low half says odd or even; the digits start in its high half */
    for (uint32_t i = 1; i < used * 2; i++) {
        uint8_t nibble = i & 1 ? d[1 + i / 2] >> 4 : d[1 + i / 2] & 15u;
        if (nibble == 15)
            break;
        if (nibble > 9 || k + 1 >= size)
            return 0;
        out[k++] = (char)('0' + nibble);
    }
    if (k < 6 || k > 15)
        return 0;
    out[k] = 0;
    return k;
}

uint32_t mdm_digits_text(const uint8_t *d, uint32_t n, char *out, uint32_t size)
{
    if (n == 0 || n + 1 > size)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        if (d[i] < '0' || d[i] > '9')
            return 0;
        out[i] = (char)d[i];
    }
    out[n] = 0;
    return n;
}

uint32_t mdm_plmn_text(uint32_t mcc, uint32_t mnc, bool three, char *out, uint32_t size)
{
    if (mcc > 999 || mnc > 999 || (!three && mnc > 99) || size < 7)
        return 0;
    return (uint32_t)snprintf_mdm(out, size, three ? "%03u%03u" : "%03u%02u", mcc, mnc);
}

uint32_t mdm_name_text(const uint8_t *d, uint32_t n, char *out, uint32_t size)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < n && k + 1 < size; i++)
        if (d[i] >= 0x20 && d[i] < 0x7f)
            out[k++] = (char)d[i];
    if (size)
        out[k] = 0;
    return k;
}

/* 3GPP TS 31.102, 4.2.18: byte 4 of EF AD, its low half: 2 or 3 digits of network code after the country's 3 */
uint32_t mdm_home_text(const uint8_t *ad, uint32_t n, const char *subscriber, char *out, uint32_t size)
{
    uint32_t want = n >= 4 ? (uint32_t)(ad[3] & 0x0f) : 0;
    if ((want != 2 && want != 3) || strlen(subscriber) < 3 + want || size < 4 + want)
        return 0;
    memcpy(out, subscriber, 3 + want);
    out[3 + want] = 0;
    return 3 + want;
}

/* 4.2.12: a byte of flags, then 16 bytes of name, unused ones ff. The GSM alphabet's letters, digits and most signs are
   ASCII's; a name with any other character is left out whole (no wrong name is shown). */
uint32_t mdm_spn_text(const uint8_t *spn, uint32_t n, char *out, uint32_t size)
{
    uint32_t k = 0;
    if (!size)
        return 0;
    for (uint32_t i = 1; i < n && spn[i] != 0xff; i++) {
        uint8_t c = spn[i];
        bool same = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= ' ' && c <= '?' && c != '$');
        if (!same || k + 1 >= size) {
            out[0] = 0;
            return 0;
        }
        out[k++] = (char)c;
    }
    out[k] = 0;
    return k;
}

uint32_t mdm_rssi_code(int32_t dbm)
{
    if (dbm >= 0 || dbm < -140)
        return 99;
    if (dbm <= -113)
        return 0;
    if (dbm >= -51)
        return 31;
    return (uint32_t)(dbm + 113) / 2;
}

uint32_t mdm_data_class(uint32_t radio)
{
    switch (radio) {
    case 4:
        return MDM_CLASS_GPRS; /* GSM */
    case 5:
        return MDM_CLASS_UMTS;
    case 8:
        return MDM_CLASS_LTE;
    case 12:
        return MDM_CLASS_SA; /* 5G NR; with LTE as its anchor the serving radio is LTE (8) */
    default:
        return 0;
    }
}

uint32_t mdm_rsrp_code(int32_t dbm)
{
    return dbm == -32768 ? MDM_RSRP_UNKNOWN : dbm < -156 ? 0 : dbm >= -31 ? 126 : (uint32_t)(dbm + 157);
}

uint32_t mdm_snr_code(int32_t tenths)
{
    return tenths == -32768 ? MDM_SNR_UNKNOWN
           : tenths < -230  ? 0
           : tenths >= 400  ? 127
                            : (uint32_t)(tenths + 230) / 5 + 1;
}
