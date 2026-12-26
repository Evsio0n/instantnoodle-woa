/* SPDX-License-Identifier: MIT */
/* op8_bt.h -- constants and types of op8_bt.c */
#pragma once
#include <bthxddi.h>

#define IDLE_TOLERANCE_MS 10
#define IDLE_QUIET_POLLS  3
#define UART_BYTES        0x4000

enum {
    FW_REV = 0x68,
    GENI_STATE = 0x40,
    TX_LEN = 0x270,
    M_CMD = 0x600,
    M_STATUS = 0x610,
    M_CLEAR = 0x618,
    S_CLEAR = 0x648,
    TX_FIFO = 0x700,
    RX_FIFO = 0x780,
    TX_COUNT = 0x800,
    RX_COUNT = 0x804,
    IRQ_ROUTE = 0xe1c,
    DMA_MODE = 0x258
};

typedef struct {
    WDFREQUEST request;
    NTSTATUS status;
    size_t size;
} COMPLETION;

typedef struct {
    ULONG used;
    COMPLETION items[24];
} COMPLETIONS;
