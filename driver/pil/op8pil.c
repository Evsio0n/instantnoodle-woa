/* SPDX-License-Identifier: MIT */
/*
 * IN2010 PIL handles only the GPU zap shader (PAS 13) and Venus (PAS 9).
 * TrustZone authenticates both images. On EL2, Venus AUTH also requires
 * the local core start to succeed.
 *
 * qcdxkm8250 opens the PIL interface in sub_1402B5C80 and submits the GPU
 * image path in sub_1402B9068. For Venus, only the op8venus request name
 * selects the board's venus-in2010.mbn. BoardRegion checks Pas09Region
 * and Pas13Region under op8pil\Parameters against the board addresses.
 *
 * Load submits the ELF headers and hash segment, sets up the region and
 * copies the segments from a single file (Linux drivers/soc/qcom/mdt_loader.c).
 * Events go to the OP8H marker page and, at PASSIVE_LEVEL, \SystemRoot\op8pil.log.
 */
#include "venus_el2.h"

static const GUID VenusSubsystem = {0xa5fa4c42, 0x185d, 0x48e8, {0xbf, 0x69, 0x50, 0xce, 0xaa, 0x8e, 0x0d, 0x82}};
static const GUID GpuSubsystem = {0xc7e8fde3, 0x884c, 0x42c4, {0x82, 0x26, 0xbb, 0xd6, 0xaf, 0x3e, 0x22, 0x81}};
static const GUID GUID_OP8_PIL = {0xe2eb84c1, 0x4068, 0x4994, {0xa4, 0x8f, 0xf3, 0xac, 0x0d, 0x38, 0xdc, 0x29}};
#define IOCTL_PIL_LOAD    0x9C41241Cu // GUID, PAS id, WCHAR path[260]
#define IOCTL_PIL_AUTH    0x9C412410u // ULONG scratch value
#define IOCTL_PIL_UNLOAD  0x9C412408u // GUID (qcdx sub_1402B9598 on GPU power-down)
#define PIL_LOAD_IN_BYTES 540
#define PAS_MAX           64
#define PAS_VENUS         9
#define PAS_GPU           13
#define VENUS_BASE        0x8e800000ULL
#define GPU_BASE          0x8e21a000ULL
#define GPU_BYTES         0x2000ULL
#define IMAGE_MAX_BYTES   (16u * 1024 * 1024)

typedef struct {
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT Pdo;
    UNICODE_STRING Link;
    BOOLEAN LinkValid;
} OP8_EXT;

static KEVENT PilLock;              // synchronization event used as a PASSIVE_LEVEL lock
static UINT64 PasLoaded, PasAuthed; // bit per PAS id

// LOAD binds the file object to a PAS id. AUTH uses that binding.
typedef enum { PilIdle, PilLoaded, PilAuthenticated } PIL_PHASE;

typedef struct _PIL_SESSION {
    struct _PIL_SESSION *Next;
    PFILE_OBJECT File;
    ULONG64 Serial;
    ULONG Pas;
    PIL_PHASE Phase;
} PIL_SESSION;

static PIL_SESSION *Sessions;
static ULONG64 NextSerial, PasOwner[PAS_MAX]; // serials never name another live file
static PVOID PasMeta[PAS_MAX];                // metadata buffers kept until auth_and_reset
static ULONG PasMetaBytes[PAS_MAX];
static volatile LONG AddDeviceCalls;

// OP8H +36 points to the marker area. Offset 0x5400 holds the signature and
// count, followed by 31 circular entries of four 64-bit words each.
static volatile UINT64 *Marker;
static volatile LONG MarkerCount;

static VOID MapMarker(VOID)
{
    UCHAR table[44] = {0};
    ULONG length = 0;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) ||
        length != sizeof(table) || table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H')
        return;
    UINT64 address;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095))
        return;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)address + 0x5000;
    volatile UINT64 *m = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m)
        return;
    volatile UINT64 *h = m + 0x400 / 8;
    for (ULONG i = 0; i < 0x400 / 8; ++i)
        h[i] = 0;
    h[0] = 0x31304c4950385030ULL; // "0P8PIL01"
    Marker = h;
}

static VOID MarkerLog(const char *tag, ULONG64 a, ULONG64 b, ULONG64 c)
{
    if (!Marker)
        return;
    LONG n = InterlockedIncrement(&MarkerCount) - 1;
    volatile UINT64 *e = Marker + 2 + (n % 31) * 4;
    UINT64 t = 0;
    for (ULONG i = 0; i < 8 && tag[i]; ++i)
        t |= (UINT64)(UCHAR)tag[i] << (8 * i);
    e[0] = t;
    e[1] = a;
    e[2] = b;
    e[3] = c;
    KeMemoryBarrier();
    Marker[1] = (UINT64)(n + 1);
}

// Dispatch and watchdog threads can append concurrently.
VOID LogLine(const char *tag, ULONG64 a, ULONG64 b, ULONG64 c, ULONG64 d)
{
    MarkerLog(tag, a, b, c ^ (d << 32));
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    char line[160];
    ULONG n = 0;
    LARGE_INTEGER t;
    KeQuerySystemTimePrecise(&t);
    ULONG64 v[5] = {(ULONG64)t.QuadPart, a, b, c, d};
    for (ULONG i = 0; i < 5; ++i) {
        if (i == 1) {
            line[n++] = ' ';
            for (const char *p = tag; *p && n < 60; ++p)
                line[n++] = *p;
        }
        line[n++] = ' ';
        for (int s = 60; s >= 0; s -= 4)
            line[n++] = "0123456789abcdef"[(v[i] >> s) & 15];
    }
    line[n++] = '\r';
    line[n++] = '\n';
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\op8pil.log");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    HANDLE h;
    IO_STATUS_BLOCK io;
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return;
    LARGE_INTEGER end;
    end.HighPart = -1;
    end.LowPart = FILE_WRITE_TO_END_OF_FILE;
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, n, &end, NULL);
    ZwClose(h);
}

// ARM SMCCC SMC64 SiP calls. See Linux qcom_scm-smc.c for interruption and busy handling.
typedef struct {
    UINT64 a0, a1, a2, a3;
} SCM_RES;

static __declspec(noinline) SCM_RES ScmRaw(UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 *x6io)
{
    register UINT64 r0 __asm__("x0") = x0;
    register UINT64 r1 __asm__("x1") = x1;
    register UINT64 r2 __asm__("x2") = x2;
    register UINT64 r3 __asm__("x3") = x3;
    register UINT64 r4 __asm__("x4") = x4;
    register UINT64 r5 __asm__("x5") = 0;
    register UINT64 r6 __asm__("x6") = *x6io;
    register UINT64 r7 __asm__("x7") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    *x6io = r6;
    SCM_RES r = {r0, r1, r2, r3};
    return r;
}

static SCM_RES ScmCall(UINT32 svc, UINT32 cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2)
{
    const UINT64 fn = 0x42000000ULL | ((UINT64)(svc & 0xff) << 8) | (cmd & 0xff);
    SCM_RES r;
    for (ULONG busy = 0;; ++busy) {
        UINT64 id = fn, x6 = 0;
        for (ULONG spins = 0;; ++spins) {
            r = ScmRaw(id, arginfo, a0, a1, a2, &x6);
            if (r.a0 != 1 || spins > 100000) // QCOM_SCM_INTERRUPTED: resume with x0 = 1 and TZ's x6
                break;
            id = 1;
        }
        if ((INT64)r.a0 != -12 || busy >= 20) // QCOM_SCM_V2_EBUSY
            break;
        LARGE_INTEGER delay;
        delay.QuadPart = -30 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return r;
}

#define PAS_SVC            2
#define PAS_INIT_IMAGE     1
#define PAS_MEM_SETUP      2
#define PAS_AUTH_AND_RESET 5
#define PAS_IS_SUPPORTED   7

// Require an explicit pil_video_mem address. The GPU defaults to pil_gpu_region.
static UINT64 BoardRegion(ULONG pas, ULONG setting)
{
    if (pas == PAS_VENUS && setting == VENUS_BASE)
        return VENUS_BASE;
    if (pas == PAS_GPU && (!setting || setting == GPU_BASE))
        return GPU_BASE;
    return 0;
}

static UINT64 PasRegion(ULONG pas)
{
    ULONG value = 0;
    WCHAR name[] = L"Pas00Region";
    name[3] = (WCHAR)(L'0' + pas / 10 % 10);
    name[4] = (WCHAR)(L'0' + pas % 10);
    RTL_QUERY_REGISTRY_TABLE q[2];
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = name;
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    NTSTATUS query = RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"op8pil\\Parameters", q, NULL, NULL);
    return BoardRegion(pas, NT_SUCCESS(query) ? value : 0);
}

static NTSTATUS ReadImage(PCWSTR path, PUCHAR *data, ULONG *bytes)
{
    *data = NULL;
    *bytes = 0;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    HANDLE h;
    IO_STATUS_BLOCK io;
    NTSTATUS s = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                              FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(s))
        return s;
    FILE_STANDARD_INFORMATION info;
    s = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(s) && (info.EndOfFile.QuadPart < 0x34 || info.EndOfFile.QuadPart > IMAGE_MAX_BYTES))
        s = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(s)) {
        ULONG size = (ULONG)info.EndOfFile.QuadPart;
        PUCHAR buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, 'liPO');
        if (!buf) {
            s = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            LARGE_INTEGER at = {0};
            s = ZwReadFile(h, NULL, NULL, NULL, &io, buf, size, &at, NULL);
            if (NT_SUCCESS(s) && io.Information != size)
                s = STATUS_END_OF_FILE;
            if (NT_SUCCESS(s)) {
                *data = buf;
                *bytes = size;
            } else {
                ExFreePoolWithTag(buf, 'liPO');
            }
        }
    }
    ZwClose(h);
    return s;
}

// ELF32 and ELF64 program headers read into one form; offsets, addresses and sizes as 64-bit.
typedef struct {
    ULONG type, flags;
    ULONG64 offset, paddr, filesz, memsz;
} PHDR;

#define MDT_TYPE(f)     (((f) >> 24) & 7)
#define MDT_TYPE_HASH   2
#define MDT_RELOCATABLE (1u << 27)

static ULONG ElfPhdrs(PUCHAR img, ULONG bytes, PHDR *ph, ULONG max)
{
    if (bytes < 0x34 || *(UINT32 *)img != 0x464c457f || (img[4] != 1 && img[4] != 2) || img[5] != 1 || img[6] != 1)
        return 0;
    BOOLEAN is64 = img[4] == 2;
    if (is64 && bytes < 0x40)
        return 0;
    ULONG64 phoff = is64 ? *(UINT64 *)(img + 0x20) : *(UINT32 *)(img + 0x1c);
    ULONG entsize = *(UINT16 *)(img + (is64 ? 0x36 : 0x2a));
    ULONG num = *(UINT16 *)(img + (is64 ? 0x38 : 0x2c));
    if (!num || num > max || entsize < (is64 ? 56u : 32u) || phoff > bytes || (ULONG64)num * entsize > bytes - phoff)
        return 0;
    for (ULONG i = 0; i < num; ++i) {
        PUCHAR p = img + phoff + (ULONG64)i * entsize;
        if (is64) {
            ph[i].type = *(UINT32 *)p;
            ph[i].flags = *(UINT32 *)(p + 4);
            ph[i].offset = *(UINT64 *)(p + 8);
            ph[i].paddr = *(UINT64 *)(p + 24);
            ph[i].filesz = *(UINT64 *)(p + 32);
            ph[i].memsz = *(UINT64 *)(p + 40);
        } else {
            UINT32 *w = (UINT32 *)p;
            ph[i].type = w[0];
            ph[i].offset = w[1];
            ph[i].paddr = w[3];
            ph[i].filesz = w[4];
            ph[i].memsz = w[5];
            ph[i].flags = w[6];
        }
    }
    // The metadata passed to PAS must actually contain the parsed program header table.
    if (ph[0].offset != 0 || ph[0].filesz < phoff + (ULONG64)num * entsize)
        return 0;
    return num;
}

static BOOLEAN Loadable(const PHDR *p) { return p->type == 1 && MDT_TYPE(p->flags) != MDT_TYPE_HASH && p->memsz; }

typedef struct {
    ULONG Hash;
    ULONG64 Base, Size;
} IMAGE_LAYOUT;

static BOOLEAN ImageLayout(const PHDR *ph, ULONG num, ULONG bytes, ULONG64 region, ULONG64 limit, IMAGE_LAYOUT *layout)
{
    if (num < 2 || ph[0].offset || !ph[0].filesz || ph[0].filesz > bytes)
        return FALSE;
    ULONG hash = num;
    ULONG64 lo = ~0ULL, hi = 0;
    BOOLEAN reloc = FALSE;
    for (ULONG i = 0; i < num; ++i) {
        const PHDR *p = &ph[i];
        if (p->offset > bytes || p->filesz > bytes - p->offset)
            return FALSE;
        if (MDT_TYPE(p->flags) == MDT_TYPE_HASH) {
            if (hash != num || !p->filesz)
                return FALSE;
            hash = i;
        }
        if (p->type == 1 && MDT_TYPE(p->flags) != MDT_TYPE_HASH && p->filesz > p->memsz)
            return FALSE;
        if (!Loadable(p))
            continue;
        if (p->memsz > ~0ULL - p->paddr)
            return FALSE;
        for (ULONG j = 0; j < i; ++j) {
            if (Loadable(&ph[j]) && p->paddr < ph[j].paddr + ph[j].memsz && ph[j].paddr < p->paddr + p->memsz)
                return FALSE;
        }
        if (p->flags & MDT_RELOCATABLE)
            reloc = TRUE;
        if (p->paddr < lo)
            lo = p->paddr;
        if (p->paddr + p->memsz > hi)
            hi = p->paddr + p->memsz;
    }
    if (hash == num || ph[hash].offset < ph[0].filesz || !hi)
        return FALSE;
    ULONG64 base = reloc ? lo : region;
    if (lo < base || hi <= base || hi - base > limit)
        return FALSE;
    ULONG64 size = (hi - base + 0xfff) & ~0xfffULL;
    if (!size || size > limit)
        return FALSE;
    layout->Base = base;
    layout->Size = size;
    layout->Hash = hash;
    return TRUE;
}

static NTSTATUS PasLoad(ULONG pas, PCWSTR path)
{
    UINT64 region = PasRegion(pas);
    if (!region)
        return STATUS_NOT_SUPPORTED;
    if (pas == PAS_VENUS && (PasLoaded & (1ULL << pas)))
        return STATUS_DEVICE_BUSY;
    if (PasAuthed & (1ULL << pas)) {
        LogLine("load-already-up", pas, 0, 0, 0);
        return STATUS_SUCCESS;
    }
    PUCHAR img;
    ULONG bytes;
    NTSTATUS s = ReadImage(path, &img, &bytes);
    LogLine("read", pas, (ULONG)s, bytes, 0);
    if (!NT_SUCCESS(s))
        return s;
    PHDR ph[64];
    ULONG num = ElfPhdrs(img, bytes, ph, 64);
    IMAGE_LAYOUT layout;
    if (!ImageLayout(ph, num, bytes, region, pas == PAS_VENUS ? VENUS_BYTES : GPU_BYTES, &layout)) {
        LogLine("elf-bad", pas, bytes, num, 0);
        ExFreePoolWithTag(img, 'liPO');
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    ULONG64 size = layout.Size;
    ULONG hash = layout.Hash;
    if (pas == PAS_VENUS)
        VenusEl2Window(img, bytes, layout.Base);
    ULONG64 ehdr = ph[0].filesz, hashsz = ph[hash].filesz;
    PHYSICAL_ADDRESS low = {0}, high, bound = {0};
    high.QuadPart = 0xffffffffLL;
    ULONG metaBytes = (ULONG)(ehdr + hashsz);
    PUCHAR meta = MmAllocateContiguousMemorySpecifyCache(metaBytes, low, high, bound, MmNonCached);
    if (!meta) {
        ExFreePoolWithTag(img, 'liPO');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(meta, img, (SIZE_T)ehdr);
    RtlCopyMemory(meta + ehdr, img + ph[hash].offset, (SIZE_T)hashsz);
    KeMemoryBarrier();
    UINT64 metaPa = (UINT64)MmGetPhysicalAddress(meta).QuadPart;
    SCM_RES r = ScmCall(PAS_SVC, PAS_IS_SUPPORTED, 1, pas, 0, 0);
    LogLine("is-supported", pas, r.a0, r.a1, 0);
    r = ScmCall(PAS_SVC, PAS_INIT_IMAGE, 0x82, pas, metaPa, 0); // QCOM_SCM_ARGS(2, VAL, RW)
    LogLine("init-image", pas, r.a0, r.a1, metaPa);
    if (r.a0 || r.a1) {
        MmFreeContiguousMemorySpecifyCache(meta, metaBytes, MmNonCached);
        ExFreePoolWithTag(img, 'liPO');
        return STATUS_UNSUCCESSFUL;
    }
    r = ScmCall(PAS_SVC, PAS_MEM_SETUP, 3, pas, region, size);
    LogLine("mem-setup", pas, r.a0, r.a1, region | (size << 40));
    if (r.a0 || r.a1) {
        MmFreeContiguousMemorySpecifyCache(meta, metaBytes, MmNonCached);
        ExFreePoolWithTag(img, 'liPO');
        return STATUS_UNSUCCESSFUL;
    }
    PHYSICAL_ADDRESS rp;
    rp.QuadPart = (LONGLONG)region;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)size, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!dst) {
        MmFreeContiguousMemorySpecifyCache(meta, metaBytes, MmNonCached);
        ExFreePoolWithTag(img, 'liPO');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ULONG64 base = layout.Base;
    for (ULONG i = 0; i < num; ++i) {
        if (!Loadable(&ph[i]))
            continue;
        ULONG64 off = ph[i].paddr - base;
        for (ULONG64 k = 0; k < ph[i].filesz; ++k)
            ((volatile UCHAR *)dst)[off + k] = img[ph[i].offset + k];
        for (ULONG64 k = ph[i].filesz; k < ph[i].memsz; ++k)
            ((volatile UCHAR *)dst)[off + k] = 0;
        LogLine("segment", i, off, ph[i].filesz, ph[i].memsz);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    MmUnmapIoSpace(dst, (SIZE_T)size); // unmapped before TZ takes the region
    ExFreePoolWithTag(img, 'liPO');
    if (PasMeta[pas])
        MmFreeContiguousMemorySpecifyCache(PasMeta[pas], PasMetaBytes[pas], MmNonCached);
    PasMeta[pas] = meta;
    PasMetaBytes[pas] = metaBytes;
    PasLoaded |= 1ULL << pas;
    return STATUS_SUCCESS;
}

// Under PilLock. Keep PAS 9 reserved if TrustZone cannot stop the firmware.
static NTSTATUS ReleaseVenus(VOID)
{
    const UINT64 bit = 1ULL << PAS_VENUS;
    BOOLEAN authed = (PasAuthed & bit) != 0;
    if (authed) {
        SCM_RES r = ScmCall(PAS_SVC, 6 /* PAS_SHUTDOWN */, 1, PAS_VENUS, 0, 0);
        LogLine("venus-shutdown", PAS_VENUS, r.a0, r.a1, PasOwner[PAS_VENUS]);
        if (r.a0 || r.a1)
            return STATUS_UNSUCCESSFUL;
    } else if (PasMeta[PAS_VENUS]) {
        MmFreeContiguousMemorySpecifyCache(PasMeta[PAS_VENUS], PasMetaBytes[PAS_VENUS], MmNonCached);
        PasMeta[PAS_VENUS] = NULL;
    }
    PasLoaded &= ~bit;
    PasAuthed &= ~bit;
    PasOwner[PAS_VENUS] = 0;
    if (authed)
        VenusEl2Halt();
    return STATUS_SUCCESS;
}

static NTSTATUS PasAuth(ULONG pas)
{
    if (pas >= PAS_MAX)
        return STATUS_INVALID_PARAMETER;
    if (PasAuthed & (1ULL << pas)) {
        LogLine("auth-already-up", pas, 0, 0, 0);
        return STATUS_SUCCESS;
    }
    if (!(PasLoaded & (1ULL << pas)))
        return STATUS_INVALID_DEVICE_STATE;
    SCM_RES r = ScmCall(PAS_SVC, PAS_AUTH_AND_RESET, 1, pas, 0, 0);
    LogLine("auth-and-reset", pas, r.a0, r.a1, 0);
    if (PasMeta[pas]) {
        MmFreeContiguousMemorySpecifyCache(PasMeta[pas], PasMetaBytes[pas], MmNonCached);
        PasMeta[pas] = NULL;
    }
    if (r.a0 || r.a1) {
        PasLoaded &= ~(1ULL << pas);
        return STATUS_UNSUCCESSFUL;
    }
    PasAuthed |= 1ULL << pas;
    if (pas == PAS_VENUS) {
        NTSTATUS s = VenusEl2Start();
        if (!NT_SUCCESS(s)) {
            ReleaseVenus(); // Close retries if PAS shutdown failed.
            return s;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS Complete(PIRP irp, NTSTATUS s, ULONG_PTR info)
{
    irp->IoStatus.Status = s;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return s;
}

static ULONG GuidPas(const GUID *guid)
{
    if (!guid)
        return PAS_MAX;
    if (RtlEqualMemory(guid, &VenusSubsystem, sizeof(GUID)))
        return PAS_VENUS;
    if (RtlEqualMemory(guid, &GpuSubsystem, sizeof(GUID)))
        return PAS_GPU;
    return PAS_MAX;
}

static BOOLEAN LeafIs(PCWSTR leaf, PCWSTR name, ULONG chars)
{
    for (ULONG i = 0; i < chars; ++i) {
        WCHAR c = leaf[i];
        if (c >= L'A' && c <= L'Z')
            c += L'a' - L'A';
        if (c != name[i])
            return FALSE;
    }
    return TRUE;
}

// Match the entire final component, including its terminator. Log qcdx requests even when rejected.
static PCWSTR BoardImagePath(ULONG pas, PCWSTR requested)
{
    if (pas == PAS_GPU)
        return requested;
    if (pas != PAS_VENUS || !requested)
        return NULL;
    PCWSTR leaf = requested;
    for (PCWSTR c = requested; *c; ++c)
        if (*c == L'\\' || *c == L'/')
            leaf = c + 1;
    static const WCHAR qcdx[] = L"qcvss8280.mbn";
    static const WCHAR native[] = L"op8vd-venus.mbn";
    BOOLEAN isQcdx = LeafIs(leaf, qcdx, sizeof(qcdx) / sizeof(qcdx[0]));
    BOOLEAN isNative = LeafIs(leaf, native, sizeof(native) / sizeof(native[0]));
    LogLine("venus-native", 1, isQcdx, isNative, 0);
    if (!isNative)
        return NULL;
    return L"\\SystemRoot\\System32\\drivers\\op8venus\\venus-in2010.mbn";
}

static BOOLEAN RouteRequest(ULONG code, const PIL_SESSION *file, ULONG pas, ULONG guidPas, ULONG inputBytes,
                            ULONG64 owner, BOOLEAN loaded, BOOLEAN authed)
{
    if (!file || (pas != PAS_VENUS && pas != PAS_GPU) || (file->Pas && pas != file->Pas))
        return FALSE;
    if (code == IOCTL_PIL_LOAD) {
        if (guidPas != pas || inputBytes < PIL_LOAD_IN_BYTES || file->Phase == PilLoaded)
            return FALSE;
        if (pas == PAS_VENUS)
            return file->Phase == PilIdle && !loaded && !authed;
        return !loaded || authed || owner == file->Serial;
    }
    if (pas != file->Pas || !loaded)
        return FALSE;
    if (code == IOCTL_PIL_AUTH) {
        if (inputBytes < sizeof(ULONG))
            return FALSE;
        if (pas == PAS_VENUS)
            return owner == file->Serial && file->Phase == PilLoaded && !authed;
        return (authed || owner == file->Serial) && file->Phase != PilIdle;
    }
    if (code == IOCTL_PIL_UNLOAD && inputBytes >= sizeof(GUID) && guidPas == pas) {
        if (pas == PAS_GPU)
            return authed || owner == file->Serial;
        return owner == file->Serial && file->Phase == PilAuthenticated && authed;
    }
    return FALSE;
}

static PIL_SESSION **FindSession(PFILE_OBJECT file)
{
    PIL_SESSION **cursor = &Sessions;
    while (*cursor && (*cursor)->File != file)
        cursor = &(*cursor)->Next;
    return cursor;
}

static NTSTATUS DispatchCreateClose(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = st->FileObject;
    if (!file)
        return Complete(irp, STATUS_SUCCESS, 0); // No per-file session to manage.
    NTSTATUS s = STATUS_SUCCESS;
    KeWaitForSingleObject(&PilLock, Executive, KernelMode, FALSE, NULL);
    PIL_SESSION **slot = FindSession(file);
    if (st->MajorFunction == IRP_MJ_CREATE && !*slot) {
        PIL_SESSION *entry = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*entry), 'slPO');
        if (entry) {
            entry->Serial = ++NextSerial;
            entry->File = file;
            entry->Phase = PilIdle;
            entry->Pas = 0;
            entry->Next = NULL;
            *slot = entry;
            LogLine("file-open", entry->Serial, 0, 0, 0);
        } else {
            s = STATUS_INSUFFICIENT_RESOURCES;
        }
    } else if (st->MajorFunction != IRP_MJ_CREATE && *slot) {
        PIL_SESSION *entry = *slot;
        *slot = entry->Next;
        if (entry->Pas == PAS_VENUS && PasOwner[PAS_VENUS] == entry->Serial)
            s = ReleaseVenus();
        LogLine("file-end", entry->Serial, entry->Pas, entry->Phase, 0);
        ExFreePoolWithTag(entry, 'slPO');
    }
    KeSetEvent(&PilLock, IO_NO_INCREMENT, FALSE);
    return Complete(irp, s, 0);
}

static NTSTATUS DispatchIoctl(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(irp);
    if (irp->RequestorMode != KernelMode)
        return Complete(irp, STATUS_ACCESS_DENIED, 0);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return Complete(irp, STATUS_INVALID_DEVICE_STATE, 0);
    ULONG code = st->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = st->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = st->Parameters.DeviceIoControl.OutputBufferLength;
    PUCHAR buf = irp->AssociatedIrp.SystemBuffer; // all three IOCTLs are METHOD_BUFFERED
    NTSTATUS s = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;
    if (code != IOCTL_PIL_LOAD && code != IOCTL_PIL_AUTH && code != IOCTL_PIL_UNLOAD)
        return Complete(irp, s, 0);

    KeWaitForSingleObject(&PilLock, Executive, KernelMode, FALSE, NULL);
    PIL_SESSION *file = *FindSession(st->FileObject);
    ULONG pas = file ? file->Pas : 0;
    ULONG guidPas = PAS_MAX;
    if (code != IOCTL_PIL_AUTH && buf && inLen >= sizeof(GUID))
        guidPas = GuidPas((const GUID *)buf);
    if (code == IOCTL_PIL_LOAD && buf && inLen >= PIL_LOAD_IN_BYTES)
        pas = *(ULONG *)(buf + sizeof(GUID));
    ULONG64 serial = file ? file->Serial : 0;
    ULONG phase = file ? file->Phase : PilIdle;
    ULONG64 bit = pas < PAS_MAX ? 1ULL << pas : 0;
    if (!buf || (code != IOCTL_PIL_UNLOAD && outLen < sizeof(ULONG))) {
        s = STATUS_BUFFER_TOO_SMALL;
    } else if (!RouteRequest(code, file, pas, guidPas, inLen, pas < PAS_MAX ? PasOwner[pas] : 0, (PasLoaded & bit) != 0,
                             (PasAuthed & bit) != 0)) {
        s = STATUS_INVALID_DEVICE_STATE;
    } else if (code == IOCTL_PIL_LOAD) {
        WCHAR requested[261];
        RtlCopyMemory(requested, buf + 20, 520);
        requested[260] = 0;
        PCWSTR image = BoardImagePath(pas, requested);
        s = image ? PasLoad(pas, image) : STATUS_OBJECT_NAME_INVALID;
        if (NT_SUCCESS(s)) {
            PasOwner[pas] = serial;
            file->Pas = pas;
            file->Phase = PilLoaded;
            info = outLen < 8 ? outLen : 8;
            RtlZeroMemory(buf, info);
            *(ULONG *)buf = pas;
        }
    } else if (code == IOCTL_PIL_AUTH) {
        // The caller's scratch word is diagnostic only.
        LogLine("auth-in", *(ULONG *)buf, pas, serial, file->Phase);
        s = PasAuth(pas);
        if (NT_SUCCESS(s)) {
            file->Phase = PilAuthenticated;
            *(ULONG *)buf = 0;
            info = 4;
        } else if (!(PasLoaded & bit)) {
            file->Phase = PilIdle;
            PasOwner[pas] = 0;
        }
    } else {
        // The authenticated GPU zap remains loaded on GPU power collapse.
        s = pas == PAS_VENUS ? ReleaseVenus() : STATUS_SUCCESS;
        if (NT_SUCCESS(s)) {
            file->Phase = PilIdle;
            if (outLen >= 4) {
                *(ULONG *)buf = 0;
                info = 4;
            }
        }
    }
    LogLine("pil-txn", serial, code, ((ULONG64)phase << 32) | (file ? file->Phase : PilIdle), (ULONG)s);
    KeSetEvent(&PilLock, IO_NO_INCREMENT, FALSE);
    return Complete(irp, s, info);
}

static NTSTATUS DispatchPnp(PDEVICE_OBJECT dev, PIRP irp)
{
    OP8_EXT *x = dev->DeviceExtension;
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(irp);
    UCHAR minor = st->MinorFunction;
    NTSTATUS s;
    switch (minor) {
    case IRP_MN_START_DEVICE:
        s = IoForwardIrpSynchronously(x->Lower, irp) ? irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
        if (NT_SUCCESS(s) && x->LinkValid)
            s = IoSetDeviceInterfaceState(&x->Link, TRUE);
        LogLine("pnp-start", (ULONG)s, 0, 0, 0);
        return Complete(irp, s, irp->IoStatus.Information);
    case IRP_MN_SURPRISE_REMOVAL:
        if (x->LinkValid)
            IoSetDeviceInterfaceState(&x->Link, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    case IRP_MN_REMOVE_DEVICE: {
        if (x->LinkValid) {
            IoSetDeviceInterfaceState(&x->Link, FALSE);
            RtlFreeUnicodeString(&x->Link);
            x->LinkValid = FALSE;
        }
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        s = IoCallDriver(x->Lower, irp);
        IoDetachDevice(x->Lower);
        IoDeleteDevice(dev);
        return s;
    }
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
    case IRP_MN_STOP_DEVICE:
        // PIL has no stop or removal veto. Pass the request down the stack.
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(x->Lower, irp);
}

static NTSTATUS DispatchPower(PDEVICE_OBJECT dev, PIRP irp)
{
    OP8_EXT *x = dev->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(x->Lower, irp);
}

static NTSTATUS DispatchOther(PDEVICE_OBJECT dev, PIRP irp)
{
    OP8_EXT *x = dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(x->Lower, irp);
}

static NTSTATUS AddDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    InterlockedIncrement(&AddDeviceCalls);
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\Op8Pil");
    PDEVICE_OBJECT fdo;
    NTSTATUS s = IoCreateDevice(drv, sizeof(OP8_EXT), &name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(s)) {
        LogLine("add-create-fail", (ULONG)s, 0, 0, 0);
        return s;
    }
    OP8_EXT *x = fdo->DeviceExtension;
    RtlZeroMemory(x, sizeof(*x));
    x->Pdo = pdo;
    x->Lower = IoAttachDeviceToDeviceStack(fdo, pdo);
    if (!x->Lower) {
        IoDeleteDevice(fdo);
        LogLine("add-attach-fail", 0, 0, 0, 0);
        return STATUS_NO_SUCH_DEVICE;
    }
    s = IoRegisterDeviceInterface(pdo, &GUID_OP8_PIL, NULL, &x->Link);
    x->LinkValid = NT_SUCCESS(s);
    fdo->Flags |= DO_BUFFERED_IO | (x->Lower->Flags & DO_POWER_PAGABLE);
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    LogLine("add-device", (ULONG)s, 0, AddDeviceCalls, 0);
    // The FDO stays attached on registration failure. START_DEVICE skips the invalid link.
    return STATUS_SUCCESS;
}

// 8 s after this thread starts, if AddDevice has never been called,
// report a root device once and attach the FDO here.
static PDRIVER_OBJECT Driver;

static VOID LateCheck(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    LARGE_INTEGER delay;
    delay.QuadPart = -8 * 10000000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    LogLine("late", AddDeviceCalls, 0, 0, 0);
    if (AddDeviceCalls == 0) {
        PDEVICE_OBJECT pdo = NULL;
        NTSTATUS s =
            IoReportDetectedDevice(Driver, InterfaceTypeUndefined, (ULONG)-1, (ULONG)-1, NULL, NULL, FALSE, &pdo);
        LogLine("report", (ULONG)s, 0, 0, 0);
        if (NT_SUCCESS(s)) {
            s = AddDevice(Driver, pdo);
            LogLine("rep-add", (ULONG)s, 0, 0, 0);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    Driver = drv;
    VenusDriver = drv;
    UNREFERENCED_PARAMETER(reg);
    KeInitializeEvent(&PilLock, SynchronizationEvent, TRUE);
    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i)
        drv->MajorFunction[i] = DispatchOther;
    drv->MajorFunction[IRP_MJ_CREATE] = DispatchCreateClose;
    drv->MajorFunction[IRP_MJ_CLOSE] = DispatchCreateClose;
    drv->MajorFunction[IRP_MJ_CLEANUP] = DispatchCreateClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchIoctl;
    drv->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = DispatchIoctl;
    drv->MajorFunction[IRP_MJ_PNP] = DispatchPnp;
    drv->MajorFunction[IRP_MJ_POWER] = DispatchPower;
    drv->DriverExtension->AddDevice = AddDevice;
    MapMarker();
    PWSTR list = NULL;
    NTSTATUS s = IoGetDeviceInterfaces(&GUID_OP8_PIL, NULL, DEVICE_INTERFACE_INCLUDE_NONACTIVE, &list);
    BOOLEAN known = NT_SUCCESS(s) && list && list[0];
    if (list)
        ExFreePool(list);
    LogLine("entry", (ULONG)s, known, 0, 0);
    HANDLE t;
    s = PsCreateSystemThread(&t, THREAD_ALL_ACCESS, NULL, NULL, NULL, LateCheck, NULL);
    if (NT_SUCCESS(s))
        ZwClose(t);
    LogLine("thread", (ULONG)s, 0, 0, 0);
    // Normal PnP enumeration does not depend on the fallback thread.
    return STATUS_SUCCESS;
}
