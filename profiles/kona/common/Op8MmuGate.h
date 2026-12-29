/* SPDX-License-Identifier: MIT
 *  Cross-stack admission for one GPU and its
 * translation unit. No borrowed MMIO pointers, no MMU0 filter.
 */
#pragma once
enum { GateGpu=0, GateApps=1, GateMmu1=2, GateBoth=(1u<<GateGpu)|(1u<<GateMmu1) };
typedef struct {
    INTERFACE header;
    NTSTATUS (*join)(PVOID,PDEVICE_OBJECT,ULONG,ULONG64 *);
    NTSTATUS (*enter)(PVOID,ULONG,ULONG64);
    NTSTATUS (*leave)(PVOID,ULONG,ULONG64,BOOLEAN);
    VOID (*drop)(PVOID,ULONG,ULONG64,BOOLEAN);
} OP8_MMU_GATE;
static const GUID Op8MmuGateGuid={0x4dc27960,0x8683,0x4a46,{0x8f,0xb1,0xe4,0x46,0xdd,0x8b,0x34,0x1d}};
/* A separate MMU0 match never grants
 * register access. The lower filter observes the power boundary only. */
static inline BOOLEAN Op8IsMmuMemory(const CM_PARTIAL_RESOURCE_DESCRIPTOR *r,ULONG role)
{
    return r && r->Type==CmResourceTypeMemory &&
        (r->ShareDisposition==CmResourceShareDeviceExclusive ||
         r->ShareDisposition==CmResourceShareDriverExclusive) &&
        !(r->Flags&(CM_RESOURCE_MEMORY_READ_ONLY|CM_RESOURCE_MEMORY_WRITE_ONLY)) &&
        ((role==GateMmu1 && r->u.Memory.Start.QuadPart==0x03da0000 && r->u.Memory.Length==0x10000) ||
         (role==GateApps && r->u.Memory.Start.QuadPart==0x15000000 && r->u.Memory.Length==0x100000));
}

/* A separate, read-only GR0 resource
 * confirmation for the matching MMU0 lower device. Not a write grant.
 * A v1 lower filter can still enter D0, but cannot offer this proof. */
typedef struct {
    INTERFACE header;
    NTSTATUS (*bind)(PVOID,PDEVICE_OBJECT,ULONG64,const CM_PARTIAL_RESOURCE_DESCRIPTOR *,
                     const CM_PARTIAL_RESOURCE_DESCRIPTOR *);
} OP8_TCU_OBSERVER;
static const GUID Op8TcuObserverGuid={0x9f904e31,0xc8a2,0x4914,{0xaa,0x24,0x56,0xe8,0x1c,0x04,0x5e,0x19}};

/* GPU0 offers only its clock controller.
 * MMU1 offers only its GR0. Each reference expires with that PDO.
 * No address is passed as a live mapping or exposed to user mode. */
static inline BOOLEAN Op8GpuClockResource(const CM_PARTIAL_RESOURCE_DESCRIPTOR *r)
{
    return r && r->Type==CmResourceTypeMemory &&
        (r->ShareDisposition==CmResourceShareDeviceExclusive ||
         r->ShareDisposition==CmResourceShareDriverExclusive) &&
        !(r->Flags&(CM_RESOURCE_MEMORY_READ_ONLY|CM_RESOURCE_MEMORY_WRITE_ONLY|
                    CM_RESOURCE_MEMORY_PREFETCHABLE)) &&
        r->u.Memory.Start.QuadPart==0x03d90000 && r->u.Memory.Length==0x9000;
}
typedef struct {
    INTERFACE header;
    NTSTATUS (*bind)(PVOID,PDEVICE_OBJECT,ULONG,ULONG64,
                     const CM_PARTIAL_RESOURCE_DESCRIPTOR *,const CM_PARTIAL_RESOURCE_DESCRIPTOR *);
    VOID (*lost)(PVOID,ULONG,ULONG64);
} OP8_GPU_OBSERVER;
static const GUID Op8GpuObserverGuid={0x31fe87e3,0x027c,0x4281,{0xbb,0xf3,0x47,0x5d,0x79,0x09,0xc1,0x9a}};
