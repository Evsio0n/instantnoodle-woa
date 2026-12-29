/* SPDX-License-Identifier: MIT
 *  A GMU owner calls this from its serialized
 * scheduler. No direct access to QCDX rings or unrelated IRQ bits.
 */
#pragma once
#define OP8_GMU_VERSION 2
typedef struct {
    ULONG khz,level,perfIndex,bwIndex,ibMBps;
} OP8_GMU_OPP;
typedef struct {
    ULONG64 epoch;
    ULONG currentKHz,lastSequence;
    /* Only use identified memory and fuse bins. */
    ULONG ddrType,speedBin;
    BOOLEAN boardKnown;
    BOOLEAN governorDisabled,ackChannelExclusive,permit587;
    /* Retained input from the two successful
     * init transactions, not stale ring memory after wraparound. */
    ULONG perf[59],bandwidth[160];
    ULONG perfAck[3],bandwidthAck[3];
} OP8_GMU_CONFIG;
typedef struct {
    ULONG64 epoch,busy,total;
    ULONG observedKHz;
    BOOLEAN active,reset,bandwidthReady;
} OP8_GMU_SAMPLE;
typedef struct {
    ULONG64 generation,until;
    PVOID owner;
    BOOLEAN (*held)(PVOID,ULONG64);
    ULONG (*measureKHz)(PVOID);
    volatile ULONG *table,*regs;
    ULONG bytes,tableIova,regBytes;
    BOOLEAN noncached,exclusive;
    /* The owner holds a passive, non-recursive window during each
     * sample. Counter units must match and both are monotonic. */
    BOOLEAN (*counters)(PVOID,ULONG64 *,ULONG64 *);
    BOOLEAN (*bandwidthReady)(PVOID);
    PKEVENT stop;
} OP8_GMU_WINDOW;
/* A synchronous lease does not let a caller
 * detach the counter loop, send a naked command or acknowledge it early.
 * The owner resumes normal TX with lastSequence only on clean return. */
typedef struct {
    ULONG64 generation;
    ULONG lastSequence,committed,finalKHz;
    BOOLEAN entered,returned,recoveryRequired;
} OP8_GMU_RESULT;
typedef struct {
    INTERFACE iface;
    NTSTATUS (*govern)(PVOID,const OP8_GMU_CONFIG *,const OP8_GMU_WINDOW *,OP8_GMU_RESULT *);
} OP8_GMU_INTERFACE;
static const GUID Op8GmuVoteGuid={0x06168b61,0xef67,0x4c47,{0x8e,0xbe,0xf8,0xb7,0x22,0xb3,0x3d,0x11}};
