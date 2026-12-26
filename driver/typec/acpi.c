/* SPDX-License-Identifier: MIT */
/* HPD requires firmware with GPU0.OPDN(event, cc, pin). Send the request
 * directly to the ACPI\QCOM253A PDO, bypassing the display driver stack.
 * OPDN supplies DPCC/DPIN and notifies GPU0. qcdxkm8250 DxgkDdiNotifyAcpiEvent
 * (sub_140031F60) uses 0x92 for HPD high, 0x94 for IRQ and 0x95 for low. */
#include "op8pd.h"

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
NTKERNELAPI NTSTATUS ObReferenceObjectByName(PUNICODE_STRING, ULONG, PACCESS_STATE, ACCESS_MASK, POBJECT_TYPE,
                                             KPROCESSOR_MODE, PVOID, PVOID *);
NTKERNELAPI NTSTATUS IoEnumerateDeviceObjectList(PDRIVER_OBJECT, PDEVICE_OBJECT *, ULONG, PULONG);
extern __declspec(dllimport) POBJECT_TYPE *IoDriverObjectType;

static PDEVICE_OBJECT GpuPdo; /* referenced while the driver runs */

static PDEVICE_OBJECT FindGpuPdo(VOID)
{
    if (GpuPdo)
        return GpuPdo;
    UNICODE_STRING n;
    PDRIVER_OBJECT acpi = NULL;
    RtlInitUnicodeString(&n, L"\\Driver\\ACPI");
    if (!NT_SUCCESS(ObReferenceObjectByName(&n, OBJ_CASE_INSENSITIVE, NULL, 0, *IoDriverObjectType, KernelMode, NULL,
                                            (PVOID *)&acpi))) {
        LogPrint("acpi: no \\Driver\\ACPI\n");
        return NULL;
    }
    ULONG count = 0;
    IoEnumerateDeviceObjectList(acpi, NULL, 0, &count);
    PDEVICE_OBJECT *list =
        count ? ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PDEVICE_OBJECT) * (count + 8), 'dp8o') : NULL;
    if (list && NT_SUCCESS(IoEnumerateDeviceObjectList(acpi, list, sizeof(PDEVICE_OBJECT) * (count + 8), &count))) {
        for (ULONG i = 0; i < count; i++) {
            if (!GpuPdo && (list[i]->Flags & DO_BUS_ENUMERATED_DEVICE)) {
                /* REG_MULTI_SZ: ACPI\VEN_QCOM&DEV_253A&REV_..., ACPI\VEN_QCOM&DEV_253A, ACPI\QCOM253A, *QCOM253A */
                WCHAR id[256];
                ULONG len = 0;
                RtlZeroMemory(id, sizeof(id));
                if (NT_SUCCESS(IoGetDeviceProperty(list[i], DevicePropertyHardwareID, sizeof(id) - 4, id, &len)))
                    for (PWCHAR p = id; *p && p < id + 250; p += wcslen(p) + 1)
                        if (!_wcsicmp(p, L"ACPI\\QCOM253A")) {
                            GpuPdo = list[i];
                            ObReferenceObject(GpuPdo);
                            break;
                        }
            }
            ObDereferenceObject(list[i]);
        }
    }
    if (list)
        ExFreePoolWithTag(list, 'dp8o');
    ObDereferenceObject(acpi);
    LogPrint("[%5lu] acpi: %lu ACPI device objects, GPU0 PDO %p\n", NowMs() - T0, count, GpuPdo);
    return GpuPdo;
}

/* GPU0.OPDN(event, cc, pin); returns the NTSTATUS of the evaluation */
NTSTATUS GpuNotify(ULONG event, ULONG cc, ULONG pin)
{
    PDEVICE_OBJECT pdo = FindGpuPdo();
    if (!pdo)
        return STATUS_NOT_FOUND;
    OP_ACPI_IN3 in;
    OP_ACPI_OUT out;
    KEVENT ev;
    IO_STATUS_BLOCK io;
    RtlZeroMemory(&in, sizeof(in));
    RtlZeroMemory(&out, sizeof(out));
    in.Signature = OP_ACPI_EVAL_INPUT_COMPLEX;
    in.MethodNameAsUlong = 'O' | 'P' << 8 | 'D' << 16 | (ULONG)'N' << 24;
    in.Size = sizeof(in.Argument);
    in.ArgumentCount = 3;
    ULONG v[3] = {event, cc, pin};
    for (ULONG i = 0; i < 3; i++) {
        in.Argument[i].Type = 0;
        in.Argument[i].DataLength = sizeof(ULONG);
        in.Argument[i].Argument = v[i];
    }
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    PIRP irp = IoBuildDeviceIoControlRequest(OP_IOCTL_ACPI_EVAL_METHOD, pdo, &in, sizeof(in), &out, sizeof(out), FALSE,
                                             &ev, &io);
    if (!irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS s = IoCallDriver(pdo, irp);
    if (s == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        s = io.Status;
    }
    LogPrint("[%5lu] acpi: GPU0.OPDN(%#lx, %lu, %lu) -> %08lx (returned %lu objects, first %lx)\n", NowMs() - T0, event,
             cc, pin, (ULONG)s, out.Signature == OP_ACPI_EVAL_OUTPUT ? out.Count : 0, out.Argument[0].Argument);
    return s;
}

VOID GpuRelease(VOID)
{
    if (GpuPdo) {
        ObDereferenceObject(GpuPdo);
        GpuPdo = NULL;
    }
}
