/* SPDX-License-Identifier: MIT */
/* The power key wakes the screen; the volume keys (volhid.c, volbus.c) are a HID device of their own.
   ACPI\OPN0B09 supplies the PM8150 PON channel and the interrupt all three keys share. The same key press also reaches Windows as an ACPI
   button event, some 50 ms after the release: that event wakes a dark screen and turns off a lit one. So nothing is reported here until the
   event has had its time, and only if the screen is still dark then: reported at once, the event that
   follows turns the screen off again. The screen must have been dark for more than a second. Write PnP status to the device key and counters to Parameters.
   No driver-specific settings. */
#include <ntddk.h>
#include <wdf.h>
#include "volhid.h"

typedef struct {
    volatile ULONG *channel;
    volatile LONG releases, darkReleases, displayOn, displayOff, wakeTriggers, display, wakesSent;
    volatile LONG64 offSince;
    PVOID displaySubscription;
    WDFWORKITEM persist;
    WDFTIMER wake;
    NTSTATUS sxStatus;
    BOOLEAN gateOwned;
    BOOLEAN leafOwned;
    VOLUME volume;
} PON_WAKE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PON_WAKE, WakeContext);

enum { STATUS = 0x08 / 4, WDATA = 0x10 / 4, ACC_ENABLE = 0x100 / 4, IRQ_STATUS = 0x104 / 4, IRQ_CLEAR = 0x108 / 4 };

enum { CLEAR_POWER_LATCH = 0x14, ENABLE_POWER = 0x15, DISABLE_POWER = 0x16 };

#define CHANNEL_ADDRESS 0x0c6d0000UL
#define CHANNEL_BYTES   0x10cUL
#define POWER_KEY       1UL
#define BUTTON_EVENT_MS 250

static const GUID ConsoleDisplayState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

static VOID SaveCounters(WDFDEVICE device)
{
    PON_WAKE *c = WakeContext(device);
    WDFKEY key;
    NTSTATUS status =
        WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(device), KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return;
    DECLARE_CONST_UNICODE_STRING(keys, L"PhysicalReleases");
    DECLARE_CONST_UNICODE_STRING(dark, L"ReleasesWhileDark");
    DECLARE_CONST_UNICODE_STRING(on, L"DisplayOnEvents");
    DECLARE_CONST_UNICODE_STRING(off, L"DisplayOffEvents");
    DECLARE_CONST_UNICODE_STRING(wake, L"WakeTriggers");
    DECLARE_CONST_UNICODE_STRING(policy, L"SxWakeStatus");
    DECLARE_CONST_UNICODE_STRING(sent, L"WakesSent");
    DECLARE_CONST_UNICODE_STRING(volumeStatus, L"VolumeStatus");
    DECLARE_CONST_UNICODE_STRING(volumePresses, L"VolumePresses");
    DECLARE_CONST_UNICODE_STRING(volumeFaults, L"VolumeFaults");
    WdfRegistryAssignULong(key, &keys, (ULONG)c->releases);
    WdfRegistryAssignULong(key, &dark, (ULONG)c->darkReleases);
    WdfRegistryAssignULong(key, &on, (ULONG)c->displayOn);
    WdfRegistryAssignULong(key, &off, (ULONG)c->displayOff);
    WdfRegistryAssignULong(key, &wake, (ULONG)c->wakeTriggers);
    WdfRegistryAssignULong(key, &policy, (ULONG)c->sxStatus);
    WdfRegistryAssignULong(key, &sent, (ULONG)c->wakesSent);
    WdfRegistryAssignULong(key, &volumeStatus, (ULONG)c->volume.status);
    WdfRegistryAssignULong(key, &volumePresses, (ULONG)c->volume.presses);
    WdfRegistryAssignULong(key, &volumeFaults, c->volume.bus.faults);
    WdfRegistryClose(key);
}

static EVT_WDF_WORKITEM PersistCounters;

static VOID PersistCounters(WDFWORKITEM item) { SaveCounters((WDFDEVICE)WdfWorkItemGetParentObject(item)); }

static NTSTATUS DisplayNotice(LPCGUID setting, PVOID value, ULONG size, PVOID userdata)
{
    UNREFERENCED_PARAMETER(setting);
    if (!value || size != sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;
    PON_WAKE *c = userdata;
    LONG mode = (LONG) * (ULONG *)value;
    if (mode < 0 || mode > 2)
        return STATUS_INVALID_PARAMETER;
    // Windows defines 0 off, 1 on, 2 dimmed. Time is in 100-ns interrupt-time units.
    if (mode == 0)
        InterlockedExchange64(&c->offSince, (LONG64)KeQueryInterruptTime());
    LONG previous = InterlockedExchange(&c->display, mode);
    if (previous != mode) {
        if (mode == 0)
            InterlockedIncrement(&c->displayOff);
        if (mode == 1)
            InterlockedIncrement(&c->displayOn);
        WdfWorkItemEnqueue(c->persist);
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_WAKE_FROM_S0_TRIGGERED FromS0;

static VOID FromS0(WDFDEVICE device)
{
    PON_WAKE *c = WakeContext(device);
    InterlockedIncrement(&c->wakeTriggers);
    WdfWorkItemEnqueue(c->persist);
}

static EVT_WDF_DEVICE_WAKE_FROM_SX_TRIGGERED FromSx;

static VOID FromSx(WDFDEVICE device) { FromS0(device); }

static EVT_WDF_OBJECT_CONTEXT_CLEANUP ReleaseNotifications;

static VOID ReleaseNotifications(WDFOBJECT object)
{
    PON_WAKE *c = WakeContext((WDFDEVICE)object);
    if (c->displaySubscription)
        PoUnregisterPowerSettingCallback(c->displaySubscription);
    if (c->persist)
        WdfWorkItemFlush(c->persist);
    VolumeDelete(&c->volume);
}

static BOOLEAN PowerBitOnce(PON_WAKE *context, ULONG operation)
{
    // Each operation is a one-bit W1C/W1S command on PM8150 PON. No public I/O interface.
    WRITE_REGISTER_ULONG(context->channel + WDATA, POWER_KEY);
    WRITE_REGISTER_ULONG(context->channel, operation << 4);
    for (ULONG attempt = 0; attempt < 1000; attempt++) {
        ULONG value = READ_REGISTER_ULONG(context->channel + STATUS);
        if (value & 0xe)
            return FALSE;
        if (value & 1)
            return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN PowerBitCommand(PON_WAKE *context, ULONG operation)
{
    // About 1 in 200 transfers is dropped on this phone. Doing one of these twice changes nothing.
    for (ULONG attempt = 0; attempt < 8; attempt++)
        if (PowerBitOnce(context, operation))
            return TRUE;
    return FALSE;
}

static NTSTATUS CloseRoute(PON_WAKE *context)
{
    if (!context->channel)
        return STATUS_SUCCESS;
    NTSTATUS result = STATUS_SUCCESS;
    if (context->leafOwned) {
        if (PowerBitCommand(context, DISABLE_POWER))
            context->leafOwned = FALSE;
        else
            result = STATUS_IO_DEVICE_ERROR;
    }
    if (context->gateOwned) {
        // Gate 13 belongs to PON. Never mask another pending source on the channel.
        if (READ_REGISTER_ULONG(context->channel + IRQ_STATUS) & ~POWER_KEY)
            return STATUS_DEVICE_BUSY;
        WRITE_REGISTER_ULONG(context->channel + ACC_ENABLE, 0);
        if (READ_REGISTER_ULONG(context->channel + ACC_ENABLE) & 1)
            return STATUS_IO_DEVICE_ERROR;
        context->gateOwned = FALSE;
    }
    return result;
}

static EVT_WDF_INTERRUPT_ENABLE EnablePowerInterrupt;

static NTSTATUS EnablePowerInterrupt(WDFINTERRUPT interrupt, WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(interrupt);
    PON_WAKE *context = WakeContext(device);
    if (!context->channel)
        return STATUS_DEVICE_NOT_READY;
    VolumeArm(&context->volume);
    if (context->gateOwned && context->leafOwned)
        return STATUS_SUCCESS;
    if ((READ_REGISTER_ULONG(context->channel + ACC_ENABLE) & 1) || READ_REGISTER_ULONG(context->channel + IRQ_STATUS))
        return STATUS_DEVICE_BUSY;
    if (!PowerBitCommand(context, CLEAR_POWER_LATCH))
        return STATUS_IO_DEVICE_ERROR;
    context->leafOwned = TRUE;
    if (!PowerBitCommand(context, ENABLE_POWER)) {
        CloseRoute(context);
        return STATUS_IO_DEVICE_ERROR;
    }
    context->gateOwned = TRUE;
    WRITE_REGISTER_ULONG(context->channel + ACC_ENABLE, 1);
    if (!(READ_REGISTER_ULONG(context->channel + ACC_ENABLE) & 1)) {
        CloseRoute(context);
        return STATUS_IO_DEVICE_ERROR;
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_INTERRUPT_DISABLE DisablePowerInterrupt;

static NTSTATUS DisablePowerInterrupt(WDFINTERRUPT interrupt, WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(interrupt);
    VolumeDisarm(&WakeContext(device)->volume);
    return CloseRoute(WakeContext(device));
}

// The button event has had its time: one activity pulse if it did not wake the screen.
static EVT_WDF_TIMER WakeIfDark;

static VOID WakeIfDark(WDFTIMER timer)
{
    PON_WAKE *context = WakeContext((WDFDEVICE)WdfTimerGetParentObject(timer));
    if (InterlockedCompareExchange(&context->display, 0, 0) != 0)
        return;
    InterlockedIncrement(&context->wakesSent);
    PoSetSystemState(ES_USER_PRESENT | ES_DISPLAY_REQUIRED);
    WdfWorkItemEnqueue(context->persist);
}

static EVT_WDF_INTERRUPT_ISR KeyInterrupt;

static BOOLEAN KeyInterrupt(WDFINTERRUPT interrupt, ULONG messageId)
{
    UNREFERENCED_PARAMETER(messageId);
    PON_WAKE *context = WakeContext(WdfInterruptGetDevice(interrupt));
    BOOLEAN volume = VolumeInterrupt(&context->volume);
    if (volume)
        WdfWorkItemEnqueue(context->persist);
    if (!context->channel || !context->gateOwned || !(READ_REGISTER_ULONG(context->channel + IRQ_STATUS) & POWER_KEY))
        return volume;
    if (!PowerBitCommand(context, CLEAR_POWER_LATCH)) {
        // Contain a stuck power-key source in the channel we exclusively acquired.
        CloseRoute(context);
        return TRUE;
    }
    WRITE_REGISTER_ULONG(context->channel + IRQ_CLEAR, POWER_KEY);
    InterlockedIncrement(&context->releases);
    LONG64 off = InterlockedCompareExchange64(&context->offSince, 0, 0);
    if (InterlockedCompareExchange(&context->display, 0, 0) == 0 && off > 0 &&
        (LONG64)KeQueryInterruptTime() - off > 10000000) {
        InterlockedIncrement(&context->darkReleases);
        WdfTimerStart(context->wake, WDF_REL_TIMEOUT_IN_MS(BUTTON_EVENT_MS));
    }
    WdfWorkItemEnqueue(context->persist);
    return TRUE;
}

static VOID PnpStatus(WDFDEVICE device, ULONG phase, NTSTATUS status, ULONG irqFlags)
{
    WDFKEY key;
    if (NT_SUCCESS(
            WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        DECLARE_CONST_UNICODE_STRING(step, L"PonWakePhase");
        DECLARE_CONST_UNICODE_STRING(code, L"PonWakeStatus");
        DECLARE_CONST_UNICODE_STRING(flags, L"PonWakeIrqFlags");
        WdfRegistryAssignULong(key, &step, phase);
        WdfRegistryAssignULong(key, &code, (ULONG)status);
        WdfRegistryAssignULong(key, &flags, irqFlags);
        WdfRegistryClose(key);
    }
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE MapPon;

static NTSTATUS MapPon(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    PON_WAKE *context = WakeContext(device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memory = NULL, rawIrq = NULL, translatedIrq = NULL;
    ULONG count = WdfCmResourceListGetCount(translated), interrupts = 0;
    if (count != WdfCmResourceListGetCount(raw))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(translated, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(raw, i);
        if (!t || !r || t->Type != r->Type)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (t->Type == CmResourceTypeMemory) {
            if (memory || t->u.Memory.Start.QuadPart != CHANNEL_ADDRESS || t->u.Memory.Length != CHANNEL_BYTES ||
                r->u.Memory.Start.QuadPart != CHANNEL_ADDRESS || r->u.Memory.Length != CHANNEL_BYTES)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            memory = t;
        } else if (t->Type == CmResourceTypeInterrupt) {
            if (r->u.Interrupt.Vector != 513 || t->ShareDisposition != CmResourceShareShared ||
                (t->Flags & (CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE)))
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            rawIrq = r;
            translatedIrq = t;
            interrupts++;
        }
    }
    PnpStatus(device, 2, STATUS_SUCCESS, rawIrq ? rawIrq->Flags : 0);
    if (!memory || interrupts != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    context->channel = MmMapIoSpaceEx(memory->u.Memory.Start, CHANNEL_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!context->channel)
        return STATUS_INSUFFICIENT_RESOURCES;
    WDF_INTERRUPT_CONFIG irq;
    WDF_INTERRUPT_CONFIG_INIT(&irq, KeyInterrupt, NULL);
    irq.CanWakeDevice = TRUE;
    irq.PassiveHandling = TRUE; /* ShareVector is inherited from the assigned ACPI resource in PrepareHardware. */
    irq.EvtInterruptEnable = EnablePowerInterrupt;
    irq.EvtInterruptDisable = DisablePowerInterrupt;
    irq.InterruptRaw = rawIrq;
    irq.InterruptTranslated = translatedIrq;
    WDFINTERRUPT interrupt;
    NTSTATUS status = WdfInterruptCreate(device, &irq, WDF_NO_OBJECT_ATTRIBUTES, &interrupt);
    PnpStatus(device, 3, status, translatedIrq->Flags);
    if (!NT_SUCCESS(status)) {
        MmUnmapIoSpace((PVOID)context->channel, CHANNEL_BYTES);
        context->channel = NULL;
    } else
        VolumeMap(&context->volume);
    return status;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE UnmapPon;

static NTSTATUS UnmapPon(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    PON_WAKE *context = WakeContext(device);
    WdfTimerStop(context->wake, TRUE); /* the interrupt that starts it is off by now */
    VolumeUnmap(&context->volume);
    NTSTATUS result = CloseRoute(context);
    if (context->channel) {
        MmUnmapIoSpace((PVOID)context->channel, CHANNEL_BYTES);
        context->channel = NULL;
    }
    return result;
}

static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT StartVolume;

static NTSTATUS StartVolume(WDFDEVICE device)
{
    PON_WAKE *context = WakeContext(device);
    VolumeStart(&context->volume);
    WdfWorkItemEnqueue(context->persist);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_SELF_MANAGED_IO_SUSPEND SuspendVolume;

static NTSTATUS SuspendVolume(WDFDEVICE device)
{
    VolumeSuspend(&WakeContext(device)->volume);
    return STATUS_SUCCESS;
}

static EVT_WDF_DRIVER_DEVICE_ADD AddPon;

static NTSTATUS AddPon(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS cb;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware = MapPon;
    cb.EvtDeviceReleaseHardware = UnmapPon;
    cb.EvtDeviceSelfManagedIoInit = StartVolume;
    cb.EvtDeviceSelfManagedIoSuspend = SuspendVolume;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &cb);
    WDF_POWER_POLICY_EVENT_CALLBACKS pp;
    WDF_POWER_POLICY_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDeviceWakeFromS0Triggered = FromS0;
    pp.EvtDeviceWakeFromSxTriggered = FromSx;
    WdfDeviceInitSetPowerPolicyEventCallbacks(init, &pp);
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, PON_WAKE);
    attrs.EvtCleanupCallback = ReleaseNotifications;
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&init, &attrs, &device);
    if (!NT_SUCCESS(status))
        return status;
    PON_WAKE *context = WakeContext(device);
    context->display = -1;
    VolumeCreate(&context->volume, device);
    WDF_WORKITEM_CONFIG wi;
    WDF_WORKITEM_CONFIG_INIT(&wi, PersistCounters);
    WDF_OBJECT_ATTRIBUTES workAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&workAttrs);
    workAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&wi, &workAttrs, &context->persist);
    if (!NT_SUCCESS(status))
        return status;
    WDF_TIMER_CONFIG tc;
    WDF_TIMER_CONFIG_INIT(&tc, WakeIfDark);
    tc.AutomaticSerialization = FALSE;
    tc.UseHighResolutionTimer = TRUE;
    WDF_OBJECT_ATTRIBUTES timerAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
    timerAttrs.ParentObject = device;
    timerAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
    status = WdfTimerCreate(&tc, &timerAttrs, &context->wake);
    if (!NT_SUCCESS(status))
        return status;
    status = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(device), &ConsoleDisplayState, DisplayNotice,
                                            context, &context->displaySubscription);
    if (!NT_SUCCESS(status))
        return status;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS idle;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idle, IdleCanWakeFromS0);
    idle.ExcludeD3Cold = WdfTrue;
    idle.IdleTimeoutType = SystemManagedIdleTimeout;
    status = WdfDeviceAssignS0IdleSettings(device, &idle);
    PnpStatus(device, 1, status, 0);
    if (!NT_SUCCESS(status))
        return status;
    WDF_DEVICE_POWER_POLICY_WAKE_SETTINGS wake;
    WDF_DEVICE_POWER_POLICY_WAKE_SETTINGS_INIT(&wake);
    wake.Enabled = WdfTrue;
    wake.UserControlOfWakeSettings = WakeAllowUserControl;
    context->sxStatus = WdfDeviceAssignSxWakeSettings(device, &wake);
    WdfWorkItemEnqueue(context->persist);
    // S0 device wake remains available when the bus has no additional Sx wake capability.
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING key)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddPon);
    return WdfDriverCreate(driver, key, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
