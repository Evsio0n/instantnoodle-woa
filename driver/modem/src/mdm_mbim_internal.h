/* SPDX-License-Identifier: MIT */
/* mdm_mbim_internal.h -- constants and types of mdm_mbim.c */
#pragma once

enum { OPEN = 1, CLOSE = 2, COMMAND = 3, HOST_ERROR = 4 };

#define OPEN_DONE      0x80000001u
#define CLOSE_DONE     0x80000002u
#define COMMAND_DONE   0x80000003u
#define FUNCTION_ERROR 0x80000004u
#define INDICATE       0x80000007u

enum { ERR_OUT_OF_SEQUENCE = 2, ERR_LENGTH = 3, ERR_NOT_OPENED = 5, ERR_UNKNOWN = 6, ERR_MAX_TRANSFER = 8 };

enum {
    ST_OK = 0,
    ST_FAILURE = 2,
    ST_NO_SIM = 3,
    ST_BAD_SIM = 4,
    ST_PIN_REQUIRED = 5,
    ST_NOT_REGISTERED = 7,
    ST_NO_SUPPORT = 9,
    ST_DETACHED = 12,
    ST_MAX_CONTEXTS = 13,
    ST_NOT_INITIALIZED = 14,
    ST_NOT_ACTIVATED = 16,
    ST_BAD_ACCESS_STRING = 18,
    ST_BAD_USER = 19,
    ST_RADIO_OFF = 20,
    ST_BAD_PARAMETERS = 21,
    ST_READ_FAILURE = 22,
    ST_TOO_LONG = 26,
};

enum { ST_BAD_INDEX = 30, ST_SMS_TIMEOUT = 101, ST_SMS_FORMAT = 104 };

/* the message service's commands (MBIM 1.0, 10.5.13 to 10.5.17) */
enum { SMS_CONFIGURATION = 1, SMS_READ = 2, SMS_SEND = 3, SMS_DELETE = 4, SMS_STATUS = 5 };

#define SMS_EVENTS (1u << SMS_CONFIGURATION | 1u << SMS_READ | 1u << SMS_STATUS)

enum {
    CID_CAPS = 1,
    CID_READY = 2,
    CID_RADIO = 3,
    CID_PIN = 4,
    CID_PIN_LIST = 5,
    CID_HOME = 6,
    CID_REGISTER = 9,
    CID_PACKET = 10,
    CID_SIGNAL = 11,
    CID_CONNECT = 12,
    CID_CONTEXTS = 13,
    CID_IP = 15,
    CID_SERVICES = 16,
    CID_SUBSCRIBE = 19,
    CID_STATISTICS = 20,
};

#define ALL_EVENTS                                                                                  \
    (1u << CID_READY | 1u << CID_RADIO | 1u << CID_REGISTER | 1u << CID_PACKET | 1u << CID_SIGNAL | \
     1u << CID_CONNECT | 1u << CID_IP)

enum { EX_SYSTEM = 5, EX_CAPS = 6, EX_MAPPING = 7, EX_SLOT = 8, EX_VERSION = 15 };

#define EX_EVENTS (1u << EX_SLOT)

enum { ST_BUSY_CALL = 15 };

/* An information buffer being written: `fixed` bytes of fields, then the strings they point at. */
struct info {
    uint8_t *b;
    uint32_t size, n;
    bool short_buffer;
};
