/* SPDX-License-Identifier: MIT */
/* Optional Windows service, separate from PonWake. Poll BoardKeys.asl via WMI,
   send volume transitions to the GPIO button interface and save buttons.state
   for the desktop fallback. ACPI handles power notifications. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <wmistr.h>
#include <stdio.h>
#include <stddef.h>
#include <wchar.h>

static const GUID keyData = {0xa43e03d1, 0x9848, 0x46f3, {0x91, 0xc0, 0x89, 0x1c, 0x15, 0x9b, 0x7f, 0xa7}};
static const GUID gpioNotify = {0x30ebfbf8, 0xdf5f, 0x4d4d, {0x9f, 0xc5, 0xa2, 0x6c, 0x7f, 0xd1, 0xdf, 0x4a}};
typedef ULONG(WINAPI *OpenBlock)(const GUID *, ULONG, HANDLE *);
typedef ULONG(WINAPI *ReadBlock)(HANDLE, ULONG *, void *);
typedef ULONG(WINAPI *CloseBlock)(HANDLE);
static const WCHAR statePath[] = L"C:\\Program Files\\OP8Board\\buttons.state";
static SERVICE_STATUS_HANDLE serviceHandle;
static SERVICE_STATUS serviceStatus;
static HANDLE stopEvent;

typedef struct {
    DWORD magic, epoch, serial, stable, valid, native, up, down, power, errors;
} State;

static HANDLE OpenButtons(void)
{
    HDEVINFO list = SetupDiGetClassDevsW(&gpioNotify, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA id = {.cbSize = sizeof(id)};
    HANDLE file = INVALID_HANDLE_VALUE;

    union {
        ULONGLONG align;
        BYTE bytes[2048];
    } buf;

    SP_DEVICE_INTERFACE_DETAIL_DATA_W *path = (void *)buf.bytes;
    path->cbSize = sizeof(*path);
    if (SetupDiEnumDeviceInterfaces(list, NULL, &gpioNotify, 0, &id) &&
        SetupDiGetDeviceInterfaceDetailW(list, &id, path, sizeof(buf.bytes), NULL, NULL))
        file = CreateFileW(path->DevicePath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    SetupDiDestroyDeviceInfoList(list);
    return file;
}

static BOOL ReadKeyState(ReadBlock query, HANDLE block, DWORD *valid, DWORD *bits)
{
    union {
        ULONGLONG align;
        BYTE data[2048];
    } buf;

    ULONG size = sizeof(buf.data);
    if (query(block, &size, buf.data) != ERROR_SUCCESS || size < offsetof(WNODE_ALL_DATA, FixedInstanceSize) + 4 ||
        size > sizeof(buf.data))
        return FALSE;
    WNODE_ALL_DATA *w = (void *)buf.data;
    if (w->InstanceCount != 1 || w->WnodeHeader.BufferSize > size)
        return FALSE;
    ULONG offset, length;
    if (w->WnodeHeader.Flags & WNODE_FLAG_FIXED_INSTANCE_SIZE) {
        offset = w->DataBlockOffset;
        length = w->FixedInstanceSize;
    } else {
        if (size < offsetof(WNODE_ALL_DATA, OffsetInstanceDataAndLength) + sizeof(OFFSETINSTANCEDATAANDLENGTH))
            return FALSE;
        offset = w->OffsetInstanceDataAndLength[0].OffsetInstanceData;
        length = w->OffsetInstanceDataAndLength[0].LengthInstanceData;
    }
    if (offset > size || length != 4 || length > size - offset)
        return FALSE;
    BYTE *d = buf.data + offset;
    if (d[0] != 0x4f || d[1] != 0x38 || (d[2] & ~7) || (d[3] & ~d[2]))
        return FALSE;
    *valid = d[2];
    *bits = d[3];
    return TRUE;
}

static void SaveState(HANDLE f, State *s)
{
    DWORD n;
    s->serial++;
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    WriteFile(f, s, sizeof(*s), &n, NULL);
}

static DWORD WINAPI ServiceControl(DWORD code, DWORD type, void *data, void *ctx)
{
    (void)type;
    (void)data;
    (void)ctx;
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        SetEvent(stopEvent);
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

static VOID WINAPI ServiceMain(DWORD argc, WCHAR **argv)
{
    (void)argc;
    (void)argv;
    serviceHandle = RegisterServiceCtrlHandlerExW(L"OP8BoardKeys", ServiceControl, NULL);
    if (!serviceHandle)
        return;
    serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    serviceStatus.dwCurrentState = SERVICE_START_PENDING;
    serviceStatus.dwWaitHint = 3000;
    SetServiceStatus(serviceHandle, &serviceStatus);
    stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE f = CreateFileW(statePath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    HMODULE a = LoadLibraryW(L"advapi32.dll");
    OpenBlock open = (OpenBlock)(void *)GetProcAddress(a, "WmiOpenBlock");
    ReadBlock query = (ReadBlock)(void *)GetProcAddress(a, "WmiQueryAllDataW");
    CloseBlock close = (CloseBlock)(void *)GetProcAddress(a, "WmiCloseBlock");
    State s = {.magic = 0x324b384f, .epoch = GetTickCount()};
    HANDLE block = NULL, buttons = INVALID_HANDLE_VALUE;
    if (!stopEvent || f == INVALID_HANDLE_VALUE || !open || !query || !close) {
        serviceStatus.dwWin32ExitCode = ERROR_PROC_NOT_FOUND;
        goto done;
    }
    serviceStatus.dwCurrentState = SERVICE_RUNNING;
    serviceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(serviceHandle, &serviceStatus);
    DWORD prev = 0, previousValid = 0, armed = 0, ticks = 0, sent = 0;
    SaveState(f, &s);
    while (WaitForSingleObject(stopEvent, 25) == WAIT_TIMEOUT) {
        ticks++;
        if (!block) {
            if (open(&keyData, 1, &block) != 0) {
                block = NULL;
                s.errors++;
                SaveState(f, &s);
                if (WaitForSingleObject(stopEvent, 900) != WAIT_TIMEOUT)
                    break;
                continue;
            }
        }
        DWORD bits = 0, valid = 0;
        if (!ReadKeyState(query, block, &valid, &bits)) {
            close(block);
            block = NULL;
            previousValid = 0;
            s.valid = 0;
            s.errors++;
            SaveState(f, &s);
            if (WaitForSingleObject(stopEvent, 200) != WAIT_TIMEOUT)
                break;
            continue;
        }
        if (buttons == INVALID_HANDLE_VALUE && !(s.stable & 6) && (ticks % 100 == 1)) {
            buttons = OpenButtons();
            s.native = buttons != INVALID_HANDLE_VALUE;
            SaveState(f, &s);
        }
        DWORD original = s.stable, oldValid = s.valid;
        for (DWORD k = 0; k < 3; k++) {
            DWORD mask = 1u << k;
            if (!(valid & mask)) {
                armed &= ~mask;
                continue;
            }
            if (!(previousValid & mask) || ((prev ^ bits) & mask))
                continue;
            if (!(bits & mask))
                armed |= mask;
            if (!(armed & mask))
                continue;
            if ((bits ^ s.stable) & mask) {
                s.stable = (s.stable & ~mask) | (bits & mask);
                if (bits & mask) {
                    if (k == 0)
                        s.power++;
                    else if (k == 1)
                        s.up++;
                    else
                        s.down++;
                }
            }
            // Power is delivered by the ACPI control-method button, once on physical release.
            if (k && buttons != INVALID_HANDLE_VALUE && ((sent ^ s.stable) & mask)) {
                BYTE action = (BYTE)(k + 1);
                DWORD written = 0;
                if (WriteFile(buttons, &action, 1, &written, NULL) && written == 1)
                    sent ^= mask;
                else {
                    CloseHandle(buttons);
                    buttons = INVALID_HANDLE_VALUE;
                    s.native = 0;
                    sent = 0;
                    s.errors++;
                }
            }
        }
        s.valid = valid;
        prev = bits;
        previousValid = valid;
        if (original != s.stable || oldValid != valid || ticks % 80 == 0)
            SaveState(f, &s);
    }
done:
    if (block && close)
        close(block);
    if (buttons != INVALID_HANDLE_VALUE) {
        for (BYTE k = 2; k <= 3; k++)
            if (sent & (1u << (k - 1))) {
                DWORD out;
                WriteFile(buttons, &k, 1, &out, NULL);
            }
        CloseHandle(buttons);
    }
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    if (stopEvent)
        CloseHandle(stopEvent);
    serviceStatus.dwControlsAccepted = 0;
    serviceStatus.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(serviceHandle, &serviceStatus);
}

static void SendKey(WORD vk, BOOL up)
{
    INPUT in = {0};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(in));
}

static void RunDesktopHelper(void)
{
    DWORD prev = 0, epoch = 0, sent = 0;
    for (;;) {
        State s = {0};
        DWORD n = 0;
        HANDLE f = CreateFileW(statePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            ReadFile(f, &s, sizeof(s), &n, NULL);
            CloseHandle(f);
        }
        if (n != sizeof(s) || s.magic != 0x324b384f || s.native || s.epoch != epoch) {
            for (DWORD k = 1; k <= 2; k++)
                if (sent & (1u << k))
                    SendKey(k == 1 ? VK_VOLUME_UP : VK_VOLUME_DOWN, TRUE);
            sent = 0;
            prev = s.stable;
            epoch = s.epoch;
        } else {
            for (DWORD k = 1; k <= 2; k++) {
                DWORD mask = 1u << k;
                WORD vk = k == 1 ? VK_VOLUME_UP : VK_VOLUME_DOWN;
                if (!(s.valid & mask)) {
                    if (sent & mask) {
                        SendKey(vk, TRUE);
                        sent &= ~mask;
                    }
                    continue;
                }
                if ((prev ^ s.stable) & mask) {
                    if (s.stable & mask) {
                        SendKey(vk, FALSE);
                        sent |= mask;
                    } else if (sent & mask) {
                        SendKey(vk, TRUE);
                        sent &= ~mask;
                    }
                }
            }
            prev = s.stable;
        }
        Sleep(20);
    }
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 2 && wcscmp(argv[1], L"--desktop") == 0)
        RunDesktopHelper();
    else {
        SERVICE_TABLE_ENTRYW table[] = {{L"OP8BoardKeys", ServiceMain}, {NULL, NULL}};
        StartServiceCtrlDispatcherW(table);
    }
    return 0;
}
