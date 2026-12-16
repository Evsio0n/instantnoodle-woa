/* 2026-12-14: Private linked-owner contract.
 * Attach once before PoFx registration, after exclusive ownership is proven.
 * Keep the port, provider, table and callbacks resident for plugin lifetime.
 * Stop closes transport admission; Drained only covers mapped EPSS access,
 * not PPM callbacks or unrelated users of the underlying resources. */
#pragma once
#ifdef _KERNEL_MODE
#include <ntddk.h>
#include <wdf.h>
#include <pepfx.h>
#include "../epss/epss-ppm.h"
#include "Op8EpssPolicy.h"
#endif

typedef struct {
    IN2010_EPSS_THRESHOLDS limits;
    ULONG latency100ns,overhead100ns;
} OP8_CPU_BOUNDS;
typedef struct {
    const IN2010_EPSS_TABLE *table;
    OP8_CPU_BOUNDS bounds[3];
    ULONG64 epoch;
    PVOID context;
    NTSTATUS (*Sample)(PVOID,ULONG,OP8_CPU_SAMPLE *,ULONG *);
    NTSTATUS (*Submit)(PVOID,const OP8_CPU_CHOICE *);
} OP8_CPU_PROVIDER;

#ifdef OP8_EPSS_TRANSPORT
typedef struct {
    ULONG64 start;
    ULONG length;
    volatile ULONG *base;
} OP8_EPSS_REGION;
typedef struct {
    OP8_EPSS_REGION region[3];
    PVOID owner;
    NTSTATUS (*Enter)(PVOID,ULONG,OP8_CPU_SAMPLE *);
    VOID (*Leave)(PVOID,ULONG);
    OP8_CPU_PROVIDER provider;
    volatile LONG fault;
} OP8_EPSS_PORT;

NTSTATUS Op8EpssAttach(OP8_EPSS_PORT *port,WDFCMRESLIST raw,WDFCMRESLIST translated);
VOID Op8PpmStop(VOID);
BOOLEAN Op8EpssDrained(VOID);

/* 2026-12-14: One zero-initialized resident
 * owner per dedicated PDO. Serialize Prepare/Release with PEP registration.
 * Claim must exclude op8gov and all other writers for this entire epoch.
 * Release returning busy requires retry before returning PnP resources. */
typedef struct {
    OP8_EPSS_PORT port;
    NTSTATUS (*Claim)(PVOID,ULONG64);
    VOID (*Drop)(PVOID,ULONG64);
    volatile LONG state;
} OP8_EPSS_OWNER;
NTSTATUS Op8EpssPrepareOwner(OP8_EPSS_OWNER *,WDFCMRESLIST,WDFCMRESLIST);
NTSTATUS Op8EpssReleaseOwner(OP8_EPSS_OWNER *);
#ifdef _KERNEL_MODE
NTSTATUS Op8EpssCreateDevice(PWDFDEVICE_INIT,OP8_EPSS_OWNER *);
#endif
#endif
