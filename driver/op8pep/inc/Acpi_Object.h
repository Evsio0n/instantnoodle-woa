/* SPDX-License-Identifier: MIT */
/* Acpi_Object.h -- method evaluation and a bounds-checked walk over the result */
#pragma once
#include "op8pep.h"

#define OP8_ACPI_OUT_BYTES 0x20000 /* large enough for STND and every method it lists */
typedef struct _OP8_ARGS {
    const UCHAR *Cur, *End;
} OP8_ARGS;

NTSTATUS Op8AcpiEvaluate(_In_ WDFDEVICE Device, _In_ ULONG NameSeg, _Out_writes_bytes_(OutBytes) PVOID Out,
                         _In_ ULONG OutBytes, _Out_ PULONG Returned);
NTSTATUS Op8ArgsBegin(_In_reads_bytes_(Bytes) const VOID *Out, _In_ ULONG Bytes, _Out_ OP8_ARGS *It,
                      _Out_ PULONG Count);
NTSTATUS Op8ArgsInPackage(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Package, _Out_ OP8_ARGS *It);
const ACPI_METHOD_ARGUMENT UNALIGNED *Op8ArgsNext(_Inout_ OP8_ARGS *It);
BOOLEAN Op8ArgIsString(_In_ const ACPI_METHOD_ARGUMENT UNALIGNED *Arg, _In_z_ const char *Text);
