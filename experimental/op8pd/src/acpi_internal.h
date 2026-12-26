/* SPDX-License-Identifier: MIT */
/* acpi_internal.h -- constants and types of acpi.c */
#pragma once

#define OP_FILE_DEVICE_ACPI 0x32

#define OP_IOCTL_ACPI_EVAL_METHOD \
    CTL_CODE(OP_FILE_DEVICE_ACPI, 1, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS) /* 0x32c004 */
#define OP_ACPI_EVAL_INPUT_COMPLEX 0x43696541u                                              /* 'CieA' */
#define OP_ACPI_EVAL_OUTPUT        0x426f6541u                                              /* 'BoeA' */
#pragma pack(push, 1)

typedef struct {
    USHORT Type;
    USHORT DataLength;
    ULONG Argument;
} OP_ACPI_ARG;

typedef struct {
    ULONG Signature;
    ULONG MethodNameAsUlong;
    ULONG Size;
    ULONG ArgumentCount;
    OP_ACPI_ARG Argument[3];
} OP_ACPI_IN3;

typedef struct {
    ULONG Signature;
    ULONG Length;
    ULONG Count;
    OP_ACPI_ARG Argument[4];
} OP_ACPI_OUT;

#pragma pack(pop)
