/* SPDX-License-Identifier: MIT */
#include <ntddk.h>
#include <wdf.h>

/* Preserve the PnP filter position during the no-instrumentation test.
 * Without an I/O queue KMDF forwards the filtered device's requests. */
EVT_WDF_DRIVER_DEVICE_ADD Op8AddDevice;

NTSTATUS Op8AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, Op8AddDevice);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
