/*
 * AcpiObject.c — evaluating PEP0 methods (qcpep: Framework\PEP\src\acpi\AcpiObject.c, the 0x32C018 helper
 * sub_140209A90 and the output parser sub_1401FA4D0).
 *
 * qcpep has no ACPI notification handler; it sends IOCTL_ACPI_EVAL_METHOD_EX ('AieA' + method name, evaluated in
 * PEP0's scope) down its own device stack and parses the 'BoeA' output. We do the same through the KMDF default
 * I/O target (the ACPI PDO of ACPI\QCOM2519). Every read of the output is bounds-checked against Length.
 */
#include "../../../../inc/op8pep.h"

NTSTATUS Op8AcpiEvaluate(WDFDEVICE Device, ULONG NameSeg, PVOID Out, ULONG OutBytes, PULONG Returned)
{
    ACPI_EVAL_INPUT_BUFFER_V1_EX in;
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    WDF_REQUEST_SEND_OPTIONS opt;
    ULONG_PTR got = 0;
    NTSTATUS st;

    *Returned = 0;
    RtlZeroMemory(&in, sizeof(in));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE_V1_EX;
    RtlCopyMemory(in.MethodName, &NameSeg, 4);         /* 'DNTS' in memory is "STND" */
    RtlZeroMemory(Out, OutBytes);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, Out, OutBytes);
    /* 12-11: the local I/O target is not started until EvtDevicePrepareHardware returns (and not at all in
     * EvtDeviceAdd), so the request must ignore the target state; 10 s timeout so a stuck evaluation cannot hold PnP. */
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE | WDF_REQUEST_SEND_OPTION_TIMEOUT);
    opt.Timeout = WDF_REL_TIMEOUT_IN_SEC(10);
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL, IOCTL_ACPI_EVAL_METHOD_EX,
                                           &inDesc, &outDesc, &opt, &got);
    *Returned = (ULONG)got;
    return st;
}

NTSTATUS Op8ArgsBegin(const VOID *Out, ULONG Bytes, OP8_ARGS *It, PULONG Count)
{
    const ACPI_EVAL_OUTPUT_BUFFER_V1 UNALIGNED *o = (const ACPI_EVAL_OUTPUT_BUFFER_V1 UNALIGNED *)Out;
    ULONG len;

    It->Cur = It->End = NULL;
    *Count = 0;
    if (Bytes < FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument))
        return STATUS_BUFFER_TOO_SMALL;
    if (o->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1)
        return (NTSTATUS)0xC014000F;                  /* what qcpep returns for a bad signature */
    len = o->Length;
    if (len > Bytes || len < FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument))
        return STATUS_INVALID_BUFFER_SIZE;
    It->Cur = (const UCHAR *)o->Argument;
    It->End = (const UCHAR *)Out + len;
    *Count = o->Count;
    return o->Count ? STATUS_SUCCESS : STATUS_NO_MORE_ENTRIES;
}

NTSTATUS Op8ArgsInPackage(const ACPI_METHOD_ARGUMENT UNALIGNED *Package, OP8_ARGS *It)
{
    It->Cur = It->End = NULL;
    if (Package->Type != ACPI_METHOD_ARGUMENT_PACKAGE && Package->Type != ACPI_METHOD_ARGUMENT_PACKAGE_EX)
        return STATUS_OBJECT_TYPE_MISMATCH;
    It->Cur = (const UCHAR *)Package->Data;
    It->End = It->Cur + Package->DataLength;
    return STATUS_SUCCESS;
}

/* Returns the next argument, or NULL at the end or when the next one would cross the end. */
const ACPI_METHOD_ARGUMENT UNALIGNED *Op8ArgsNext(OP8_ARGS *It)
{
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    SIZE_T step;

    if (!It->Cur || It->Cur + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > It->End)
        return NULL;
    a = (const ACPI_METHOD_ARGUMENT UNALIGNED *)It->Cur;
    step = FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) + max(sizeof(ULONG), (SIZE_T)a->DataLength);
    if (It->Cur + step > It->End)
        return NULL;
    It->Cur += step;
    return a;
}

BOOLEAN Op8ArgIsString(const ACPI_METHOD_ARGUMENT UNALIGNED *Arg, const char *Text)
{
    SIZE_T n = strlen(Text);
    if (Arg->Type != ACPI_METHOD_ARGUMENT_STRING || Arg->DataLength < n)
        return FALSE;
    if (RtlCompareMemory((const VOID *)Arg->Data, Text, n) != n)
        return FALSE;
    return Arg->DataLength == n || Arg->Data[n] == 0;
}
