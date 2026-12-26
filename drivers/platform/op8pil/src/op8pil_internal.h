/* SPDX-License-Identifier: MIT */
/* op8pil_internal.h -- constants and types of op8pil.c */
#pragma once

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

// LOAD binds the file object to a PAS id. AUTH uses that binding.
typedef enum { PilIdle, PilLoaded, PilAuthenticated } PIL_PHASE;

typedef struct _PIL_SESSION {
    struct _PIL_SESSION *Next;
    PFILE_OBJECT File;
    ULONG64 Serial;
    ULONG Pas;
    PIL_PHASE Phase;
} PIL_SESSION;

// ARM SMCCC SMC64 SiP calls. See Linux qcom_scm-smc.c for interruption and busy handling.
typedef struct {
    UINT64 a0, a1, a2, a3;
} SCM_RES;

#define PAS_SVC            2
#define PAS_INIT_IMAGE     1
#define PAS_MEM_SETUP      2
#define PAS_AUTH_AND_RESET 5
#define PAS_IS_SUPPORTED   7

// ELF32 and ELF64 program headers read into one form; offsets, addresses and sizes as 64-bit.
typedef struct {
    ULONG type, flags;
    ULONG64 offset, paddr, filesz, memsz;
} PHDR;

#define MDT_TYPE(f)     (((f) >> 24) & 7)
#define MDT_TYPE_HASH   2
#define MDT_RELOCATABLE (1u << 27)

typedef struct {
    ULONG Hash;
    ULONG64 Base, Size;
} IMAGE_LAYOUT;
