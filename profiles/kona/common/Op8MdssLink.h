/* SPDX-License-Identifier: MIT
 *  IN2010 only.
 * Passed by the GPU lower filter. No user IOCTL and no register addresses
 * from clients. The PEP validates both descriptors before mapping subranges.
 */
#pragma once
typedef struct {
    CM_PARTIAL_RESOURCE_DESCRIPTOR raw, translated;
} OP8_MDSS_GRANT;
typedef struct {
    INTERFACE header;
    NTSTATUS (*attach)(PVOID,PDEVICE_OBJECT,const OP8_MDSS_GRANT *,ULONG64 *);
    NTSTATUS (*down)(PVOID,ULONG64);
    NTSTATUS (*up)(PVOID,ULONG64);
    NTSTATUS (*detach)(PVOID,ULONG64,BOOLEAN);
} OP8_MDSS_LINK;
static const GUID Op8MdssGuid={0x14a51977,0x6661,0x4cd4,{0x91,0x61,0xb2,0xe6,0xf5,0x9c,0x68,0x5b}};
#define OP8_MDSS_BASE 0x0ae00000u
#define OP8_MDSS_SIZE 0x00140000u
static inline BOOLEAN Op8MdssDescriptor(const CM_PARTIAL_RESOURCE_DESCRIPTOR *r)
{
    return r && r->Type==CmResourceTypeMemory &&
        (r->ShareDisposition==CmResourceShareDeviceExclusive ||
         r->ShareDisposition==CmResourceShareDriverExclusive) &&
        !(r->Flags&(CM_RESOURCE_MEMORY_READ_ONLY|CM_RESOURCE_MEMORY_WRITE_ONLY)) &&
        r->u.Memory.Start.QuadPart==OP8_MDSS_BASE && r->u.Memory.Length==OP8_MDSS_SIZE;
}
