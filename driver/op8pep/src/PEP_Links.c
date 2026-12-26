/* SPDX-License-Identifier: MIT */
/*
 * Enabling the PEP device interfaces.
 *
 * Clients take the first link a class has. A stale or second link would send them to the wrong device, so an interface
 * is enabled only when the class has exactly one link in the whole system, it belongs to this device, and it is not
 * active. The INF registers the links; this file only switches them on and off. PASSIVE_LEVEL, PnP thread only.
 */
#include "op8pep.h"
#include "PEP_Links.h"

const GUID Op8PepInterface = { 0x55beca03, 0xba2c, 0x4fbc, { 0x9e, 0xfc, 0xee, 0x8e, 0xca, 0x56, 0xf0, 0xc7 } };

/* The only link of a class (pdo NULL) or of a class on one device. More than one is an error. */
static NTSTATUS Op8SoleLink(const GUID *type, PDEVICE_OBJECT pdo, ULONG flags, PWSTR *buffer, UNICODE_STRING *name)
{
    *buffer = NULL;
    NTSTATUS s = IoGetDeviceInterfaces(type, pdo, flags, buffer);
    if (s != STATUS_SUCCESS)
        return NT_SUCCESS(s) ? STATUS_UNSUCCESSFUL : s;
    if (!*buffer || !**buffer)
        return STATUS_NOT_FOUND;
    RtlInitUnicodeString(name, *buffer);
    if (name->Length >= 0xfffcu || (*buffer)[name->Length / sizeof(WCHAR) + 1])
        return STATUS_OBJECT_NAME_COLLISION;
    return STATUS_SUCCESS;
}

/* Disables the link. The string is kept when that fails, so it can be tried again. */
NTSTATUS Op8DropLink(OP8_EXISTING_LINK *state, BOOLEAN removed)
{
    if (!state || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!state->allocation)
        return STATUS_SUCCESS;
    NTSTATUS s = removed ? STATUS_SUCCESS : IoSetDeviceInterfaceState(&state->name, FALSE);
    if (NT_SUCCESS(s) || s == STATUS_OBJECT_NAME_NOT_FOUND || s == STATUS_NOT_FOUND) {
        ExFreePool(state->allocation);
        RtlZeroMemory(state, sizeof(*state));
        return STATUS_SUCCESS;
    }
    return s;
}

/* Checks the rules above and enables the link, then checks again. probeOnly stops after the first check. */
NTSTATUS Op8ClaimLink(OP8_EXISTING_LINK *state, const GUID *type, PDEVICE_OBJECT pdo, BOOLEAN authorized,
                      BOOLEAN probeOnly)
{
    PWSTR global = NULL, local = NULL, active = NULL, check = NULL;
    UNICODE_STRING allName, localName, checkName;
    const ULONG flags = DEVICE_INTERFACE_INCLUDE_NONACTIVE;
    NTSTATUS s;
    if (!state || !type || !pdo || !authorized || state->allocation || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    s = Op8SoleLink(type, NULL, flags, &global, &allName);
    if (s != STATUS_SUCCESS)
        goto done;
    s = Op8SoleLink(type, pdo, flags, &local, &localName);
    if (s != STATUS_SUCCESS)
        goto done;
    if (!RtlEqualUnicodeString(&allName, &localName, TRUE)) {
        s = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto done;
    }
    s = IoGetDeviceInterfaces(type, NULL, 0, &active);
    if (s != STATUS_SUCCESS) {
        if (NT_SUCCESS(s))
            s = STATUS_UNSUCCESSFUL;
        goto done;
    }
    if (!active || *active) {
        s = STATUS_DEVICE_BUSY;
        goto done;
    }

    if (probeOnly)
        goto done;
    s = IoSetDeviceInterfaceState(&localName, TRUE);
    if (s != STATUS_SUCCESS) {
        if (NT_SUCCESS(s))
            s = STATUS_DEVICE_BUSY;
        goto done;
    }
    state->allocation = local;
    state->name = localName;
    local = NULL;
    s = Op8SoleLink(type, NULL, flags, &check, &checkName);
    if (s != STATUS_SUCCESS || !RtlEqualUnicodeString(&allName, &checkName, TRUE)) {
        NTSTATUS undo = Op8DropLink(state, FALSE);
        s = NT_SUCCESS(undo) ? STATUS_DEVICE_CONFIGURATION_ERROR : undo;
    }
done:
    if (global)
        ExFreePool(global);
    if (local)
        ExFreePool(local);
    if (active)
        ExFreePool(active);
    if (check)
        ExFreePool(check);
    return s;
}
