/* SPDX-License-Identifier: MIT */
/* Windows PnP/power owner for the IN2010 management device, ACPI\OPN0B08. */
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>

enum { OwnerEnter=1, OwnerPoll=2, OwnerExit=3 };
typedef struct {
    ULONG Signature, Version, Size, Operation;
    ULONG Online, Claimed, Holds, Entries, Samples, Exits;
    ULONG StopBefore, StopAfter, StopWrites, UsbOnline, ChargeState;
    ULONG VbusMv, BatteryMv, GaugeCurrentWord, TemperatureDeciK;
    ULONG InputLimitCode, ChargeEnable, OperationError;
} OWNER_REPORT;
C_ASSERT(sizeof(OWNER_REPORT)==88);

typedef struct {
    ULONG Version;
    NTSTATUS Evaluation;
    ULONG PowerState;
    ULONG Reserved;
    ULONGLONG InterruptTime;
    OWNER_REPORT Firmware;
} OWNER_EVENT;

typedef struct {
    WDFTIMER Timer;
    WDFWAITLOCK Lock;
    WDFKEY Log;
    BOOLEAN Online;
    BOOLEAN Polling;
#if defined(OP8_CHARGE_GAP_AFTER_POLL)
    BOOLEAN GapArmed;
    BOOLEAN GapTaken;
#endif
} OWNER_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OWNER_CONTEXT, OwnerContext)

static NTSTATUS Evaluate(WDFDEVICE Device, ULONG Operation, OWNER_REPORT *Report)
{
    ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_V1 input = {0};
    union {
        ULONG Alignment;
        UCHAR Bytes[FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument) +
                    FIELD_OFFSET(ACPI_METHOD_ARGUMENT_V1, Data) + sizeof(OWNER_REPORT)];
    } output = {0};
    WDF_MEMORY_DESCRIPTOR inMemory, outMemory;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR returned = 0;

    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE_V1;
    RtlCopyMemory(input.MethodName, "CCTL", sizeof(input.MethodName));
    input.IntegerArgument = Operation;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inMemory, &input, sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outMemory, output.Bytes, sizeof(output.Bytes));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT |
                                            WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_SEC(2));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
        IOCTL_ACPI_EVAL_METHOD, &inMemory, &outMemory, &options, &returned);
    if (!NT_SUCCESS(status)) return status;
    PACPI_EVAL_OUTPUT_BUFFER_V1 result = (PACPI_EVAL_OUTPUT_BUFFER_V1)output.Bytes;
    if (returned != sizeof(output.Bytes) || result->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1 ||
        result->Length != returned || result->Count != 1 || result->Argument[0].Type != ACPI_METHOD_ARGUMENT_BUFFER ||
        result->Argument[0].DataLength != sizeof(*Report)) return STATUS_DATA_ERROR;

    RtlCopyMemory(Report, output.Bytes + FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument) +
                          FIELD_OFFSET(ACPI_METHOD_ARGUMENT_V1, Data), sizeof(*Report));
    if (Report->Signature != 0x5043384Fu || Report->Version != 1 || Report->Size != sizeof(*Report) ||
        Report->Operation != Operation) return STATUS_REVISION_MISMATCH;
    if (Report->OperationError || Report->Online != (ULONG)(Operation != OwnerExit))
        return STATUS_DEVICE_HARDWARE_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS Record(WDFDEVICE Device, ULONG Operation, WDF_POWER_DEVICE_STATE State, PCUNICODE_STRING Name)
{
    OWNER_EVENT event = {0};
    event.Version = 1;
    event.PowerState = (ULONG)State;
    event.Evaluation = Evaluate(Device, Operation, &event.Firmware);
    event.InterruptTime = KeQueryInterruptTime();
    WdfRegistryAssignValue(OwnerContext(Device)->Log, Name, REG_BINARY, sizeof(event), &event);
#if defined(OP8_CHARGE_GAP_AFTER_POLL)
    OWNER_CONTEXT *ctx = OwnerContext(Device);
    if (Operation == OwnerPoll && !ctx->GapTaken && NT_SUCCESS(event.Evaluation) &&
        event.Firmware.Claimed && !event.Firmware.Holds && !event.Firmware.ChargeEnable &&
        event.Firmware.ChargeState == 7 && event.Firmware.GaugeCurrentWord == 0) {
        DECLARE_CONST_UNICODE_STRING(armed, L"LastGapArm");
        ctx->GapArmed = NT_SUCCESS(WdfRegistryAssignValue(ctx->Log, &armed, REG_BINARY,
                                                         sizeof(event), &event));
    }
#endif
    return event.Evaluation;
}

EVT_WDF_TIMER ChargeTick;
VOID ChargeTick(WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    OWNER_CONTEXT *ctx = OwnerContext(device);
    DECLARE_CONST_UNICODE_STRING(sample, L"LastPoll");
    DECLARE_CONST_UNICODE_STRING(stop, L"LastFaultStop");
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Polling) {
        NTSTATUS status = Record(device, OwnerPoll, WdfPowerDeviceD0, &sample);
        if (NT_SUCCESS(status)) {
            ULONG seconds = 2;
#if defined(OP8_CHARGE_GAP_AFTER_POLL)
            if (ctx->GapArmed && !ctx->GapTaken) {
                ctx->GapTaken = TRUE;
                seconds = 16;
            }
#endif
            WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_SEC(seconds));
        } else {
            ctx->Polling = FALSE;
            /* Keep Online set so D0Exit still checks the stop result. */
            Record(device, OwnerExit, WdfPowerDeviceD0, &stop);
        }
    }
    WdfWaitLockRelease(ctx->Lock);
}

EVT_WDF_DEVICE_D0_ENTRY ChargeEnter;
NTSTATUS ChargeEnter(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    OWNER_CONTEXT *ctx = OwnerContext(Device);
    DECLARE_CONST_UNICODE_STRING(entry, L"LastEnter");
    DECLARE_CONST_UNICODE_STRING(stop, L"LastEntryCleanup");
    WdfWaitLockAcquire(ctx->Lock, NULL);
    NTSTATUS status = Record(Device, OwnerEnter, Previous, &entry);
    ctx->Online = NT_SUCCESS(status);
    ctx->Polling = ctx->Online;
#if defined(OP8_CHARGE_GAP_AFTER_POLL)
    ctx->GapArmed = ctx->GapTaken = FALSE;
#endif
    if (ctx->Online) {
#if defined(OP8_CHARGE_GAP_TEST)
        /* ABI 1 has only an inhibit actuator. Deliberately miss its 8 s lease
           on this separately packaged commissioning driver, while still in D0. */
        WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_SEC(16));
#else
        WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_MS(100));
#endif
    } else if (status != STATUS_OBJECT_NAME_NOT_FOUND && status != STATUS_NOT_SUPPORTED &&
               status != STATUS_INVALID_DEVICE_REQUEST) {
        Record(Device, OwnerExit, Previous, &stop);
    }
    WdfWaitLockRelease(ctx->Lock);
    /* Daily firmware from before CCTL still provides CmBatt independently. */
    return STATUS_SUCCESS;
}

EVT_WDF_DEVICE_D0_EXIT ChargeExit;
NTSTATUS ChargeExit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    OWNER_CONTEXT *ctx = OwnerContext(Device);
    DECLARE_CONST_UNICODE_STRING(exitName, L"LastExit");
    NTSTATUS status = STATUS_SUCCESS;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->Polling = FALSE;
    WdfWaitLockRelease(ctx->Lock);
    WdfTimerStop(ctx->Timer, TRUE);
    if (ctx->Online) {
        status = Record(Device, OwnerExit, Target, &exitName);
        ctx->Online = FALSE;
    }
    return status;
}

EVT_WDF_DRIVER_DEVICE_ADD ChargeAdd;
NTSTATUS ChargeAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = ChargeEnter;
    power.EvtDeviceD0Exit = ChargeExit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &power);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, OWNER_CONTEXT);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    attr.SynchronizationScope = WdfSynchronizationScopeNone;
    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&Init, &attr, &device);
    if (!NT_SUCCESS(status)) return status;
    OWNER_CONTEXT *ctx = OwnerContext(device);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    status = WdfWaitLockCreate(&attr, &ctx->Lock);
    if (!NT_SUCCESS(status)) return status;
    WDFKEY hardware;
    status = WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_CREATE_SUB_KEY,
                                      WDF_NO_OBJECT_ATTRIBUTES, &hardware);
    if (!NT_SUCCESS(status)) return status;
    DECLARE_CONST_UNICODE_STRING(keyName, L"ChargeRuntime");
    status = WdfRegistryCreateKey(hardware, &keyName, KEY_SET_VALUE, REG_OPTION_VOLATILE,
                                  NULL, &attr, &ctx->Log);
    WdfRegistryClose(hardware);
    if (!NT_SUCCESS(status)) return status;

    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, ChargeTick);
    timer.AutomaticSerialization = FALSE;
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timer, &attr, &ctx->Timer);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, ChargeAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
