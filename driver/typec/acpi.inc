/* SPDX-License-Identifier: MIT */
/* op8pd: tell qcdx about the external DisplayPort through ACPI. The board firmware adds GPU0.OPDN(event, cc, pin), which stores cc/pin for GPU0.DPCC/DPIN and does Notify(\_SB.GPU0, event). qcdxkm8250 DxgkDdiNotifyAcpiEvent
   (sub_140031F60): 0x92 = display 4 (external DP) plugged / HPD high, 0x94 = IRQ_HPD, 0x95 = unplugged.
   The method is evaluated on GPU0's own PDO (ACPI.sys owns it), found among \Driver\ACPI's bus-enumerated device objects by
   hardware ID ACPI\QCOM253A; the IRP goes to the PDO only, never through dxgkrnl/qcdx above it. */
#define OP_FILE_DEVICE_ACPI 0x32
#define OP_IOCTL_ACPI_EVAL_METHOD CTL_CODE(OP_FILE_DEVICE_ACPI, 1, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)   /* 0x32c004 */
#define OP_ACPI_EVAL_INPUT_COMPLEX 0x43696541u    /* 'CieA' */
#define OP_ACPI_EVAL_OUTPUT 0x426f6541u           /* 'BoeA' */
#pragma pack(push, 1)
typedef struct { USHORT Type; USHORT DataLength; ULONG Argument; } OP_ACPI_ARG;
typedef struct { ULONG Signature; ULONG MethodNameAsUlong; ULONG Size; ULONG ArgumentCount; OP_ACPI_ARG Argument[3]; } OP_ACPI_IN3;
typedef struct { ULONG Signature; ULONG Length; ULONG Count; OP_ACPI_ARG Argument[4]; } OP_ACPI_OUT;
#pragma pack(pop)
NTKERNELAPI NTSTATUS ObReferenceObjectByName(PUNICODE_STRING, ULONG, PACCESS_STATE, ACCESS_MASK, POBJECT_TYPE, KPROCESSOR_MODE, PVOID, PVOID *);
NTKERNELAPI NTSTATUS IoEnumerateDeviceObjectList(PDRIVER_OBJECT, PDEVICE_OBJECT *, ULONG, PULONG);
extern __declspec(dllimport) POBJECT_TYPE *IoDriverObjectType;

static PDEVICE_OBJECT GpuPdo;   /* referenced while the driver runs */
static PDEVICE_OBJECT FindGpuPdo(VOID)
{
    if (GpuPdo) return GpuPdo;
    UNICODE_STRING n; PDRIVER_OBJECT acpi = NULL; RtlInitUnicodeString(&n, L"\\Driver\\ACPI");
    if (!NT_SUCCESS(ObReferenceObjectByName(&n, OBJ_CASE_INSENSITIVE, NULL, 0, *IoDriverObjectType, KernelMode, NULL, (PVOID *)&acpi))) { Say("acpi: no \\Driver\\ACPI\n"); return NULL; }
    ULONG count = 0; IoEnumerateDeviceObjectList(acpi, NULL, 0, &count);
    PDEVICE_OBJECT *list = count ? ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PDEVICE_OBJECT) * (count + 8), 'dp8o') : NULL;
    if (list && NT_SUCCESS(IoEnumerateDeviceObjectList(acpi, list, sizeof(PDEVICE_OBJECT) * (count + 8), &count))) {
        for (ULONG i = 0; i < count; i++) {
            if (!GpuPdo && (list[i]->Flags & DO_BUS_ENUMERATED_DEVICE)) {
                /* REG_MULTI_SZ: ACPI\VEN_QCOM&DEV_253A&REV_..., ACPI\VEN_QCOM&DEV_253A, ACPI\QCOM253A, *QCOM253A */
                WCHAR id[256]; ULONG len = 0; RtlZeroMemory(id, sizeof(id));
                if (NT_SUCCESS(IoGetDeviceProperty(list[i], DevicePropertyHardwareID, sizeof(id) - 4, id, &len)))
                    for (PWCHAR p = id; *p && p < id + 250; p += wcslen(p) + 1)
                        if (!_wcsicmp(p, L"ACPI\\QCOM253A")) { GpuPdo = list[i]; ObReferenceObject(GpuPdo); break; }
            }
            ObDereferenceObject(list[i]);
        }
    }
    if (list) ExFreePoolWithTag(list, 'dp8o');
    ObDereferenceObject(acpi);
    Say("[%5lu] acpi: %lu ACPI device objects, GPU0 PDO %p\n", Now() - T0, count, GpuPdo);
    return GpuPdo;
}
/* GPU0.OPDN(event, cc, pin); returns the NTSTATUS of the evaluation */
static NTSTATUS GpuNotify(ULONG event, ULONG cc, ULONG pin)
{
    PDEVICE_OBJECT pdo = FindGpuPdo(); if (!pdo) return STATUS_NOT_FOUND;
    OP_ACPI_IN3 in; OP_ACPI_OUT out; KEVENT ev; IO_STATUS_BLOCK io; RtlZeroMemory(&in, sizeof(in)); RtlZeroMemory(&out, sizeof(out));
    in.Signature = OP_ACPI_EVAL_INPUT_COMPLEX; in.MethodNameAsUlong = 'O' | 'P' << 8 | 'D' << 16 | (ULONG)'N' << 24;
    in.Size = sizeof(in.Argument); in.ArgumentCount = 3;
    ULONG v[3] = { event, cc, pin };
    for (ULONG i = 0; i < 3; i++) { in.Argument[i].Type = 0; in.Argument[i].DataLength = sizeof(ULONG); in.Argument[i].Argument = v[i]; }
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    PIRP irp = IoBuildDeviceIoControlRequest(OP_IOCTL_ACPI_EVAL_METHOD, pdo, &in, sizeof(in), &out, sizeof(out), FALSE, &ev, &io);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS s = IoCallDriver(pdo, irp);
    if (s == STATUS_PENDING) { KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL); s = io.Status; }
    Say("[%5lu] acpi: GPU0.OPDN(%#lx, %lu, %lu) -> %08lx (returned %lu objects, first %lx)\n", Now() - T0, event, cc, pin, (ULONG)s,
        out.Signature == OP_ACPI_EVAL_OUTPUT ? out.Count : 0, out.Argument[0].Argument);
    return s;
}

/* Mode 11 test: evaluate GPU0.<name>(a, b, c) and dump what ACPI returned */
static VOID GpuEvalTest(ULONG name, ULONG nargs, ULONG a, ULONG b, ULONG c)
{
    PDEVICE_OBJECT pdo = FindGpuPdo(); if (!pdo) return;
    OP_ACPI_IN3 in; UCHAR out[256]; KEVENT ev; IO_STATUS_BLOCK io; RtlZeroMemory(&in, sizeof(in)); RtlZeroMemory(out, sizeof(out)); RtlZeroMemory(&io, sizeof(io));
    in.Signature = OP_ACPI_EVAL_INPUT_COMPLEX; in.MethodNameAsUlong = name; in.ArgumentCount = nargs; in.Size = nargs * sizeof(OP_ACPI_ARG);
    ULONG v[3] = { a, b, c };
    for (ULONG i = 0; i < 3; i++) { in.Argument[i].Type = 0; in.Argument[i].DataLength = sizeof(ULONG); in.Argument[i].Argument = v[i]; }
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    PIRP irp = IoBuildDeviceIoControlRequest(OP_IOCTL_ACPI_EVAL_METHOD, pdo, &in, FIELD_OFFSET(OP_ACPI_IN3, Argument) + in.Size, out, sizeof(out), FALSE, &ev, &io);
    if (!irp) return;
    NTSTATUS s = IoCallDriver(pdo, irp);
    if (s == STATUS_PENDING) { KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL); s = io.Status; }
    Say("eval %.4s/%lu args: call %08lx iosb %08lx info %lu out:", (PCSTR)&name, nargs, (ULONG)s, (ULONG)io.Status, (ULONG)io.Information);
    for (ULONG i = 0; i < 32; i++) Say(" %02x", out[i]);
    Say("\n");
}
