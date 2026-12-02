static void snapshotTransport(WDFDEVICE device) {
    RADIO *r = GetRadio(device);
    ULONG values[20] = {2};
    WdfWaitLockAcquire(r->lock, NULL);
    for (ULONG i = 0; i < 5; ++i) values[i+1] = r->calls[i];
    values[6] = r->commands; values[7] = r->events; values[8] = r->aclTx; values[9] = r->aclRx;
    values[10] = r->parseErrors; values[11] = r->lastControl; values[12] = r->lastStatus;
    values[13] = r->lastOp; values[14] = r->lastEventOp; values[15] = r->lastHciStatus;
    values[16] = r->denied; values[17] = r->delivered; values[18] = r->sawGetCaps;
    values[19] = r->firstFailure;
    WdfWaitLockRelease(r->lock);
    WDFKEY key;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                                WDF_NO_OBJECT_ATTRIBUTES, &key))) return;
    DECLARE_CONST_UNICODE_STRING(name, L"Op8HciStartup");
    WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(values), values);
    WdfRegistryClose(key);
}
