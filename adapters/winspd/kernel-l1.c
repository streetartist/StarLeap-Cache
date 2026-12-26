#include "kernel-l1.h"
#include "persistent-pair.h"
#include "lab-disk.h"
#include <rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool kernel_l1_available(void)
{
    HANDLE source, parent, event;
    if (!starleap_pair_kernel_source(&source, &parent, &event)) return false;
    wchar_t mode[16];
    DWORD length = GetEnvironmentVariableW(L"STARLEAP_L1_BACKEND", mode, _countof(mode));
    if (length && length < _countof(mode)) {
        if (!_wcsicmp(mode, L"user")) return false;
        if (!_wcsicmp(mode, L"kernel")) return true;
    }
    HKEY service;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\StarLeapL1",
        0, KEY_QUERY_VALUE, &service) != ERROR_SUCCESS) return false;
    RegCloseKey(service);
    return true;
}

HANDLE kernel_l1_find(GUID guid, DWORD *number)
{
    RPC_CSTR uuid = NULL;
    if (UuidToStringA(&guid, &uuid) != RPC_S_OK) return INVALID_HANDLE_VALUE;
    HANDLE disk = INVALID_HANDLE_VALUE;
    ULONGLONG end = GetTickCount64() + 7000;
    do {
        for (DWORD i = 1; i < 128; ++i) {
            char serial[starleap_serial_size]; ULONGLONG bytes;
            disk = starleap_open_app_disk(i, serial, &bytes);
            if (disk == INVALID_HANDLE_VALUE) continue;
            if (!_stricmp(serial, (char *)uuid) && bytes == starleap_pair_bytes(true)) {
                *number = i; goto done;
            }
            CloseHandle(disk); disk = INVALID_HANDLE_VALUE;
        }
        Sleep(100);
    } while (GetTickCount64() < end && !starleap_pair_lost());
done:
    RpcStringFreeA(&uuid);
    return disk;
}

bool kernel_l1_bind(struct kernel_l1 *l1, HANDLE control, uint64_t bytes, HANDLE stop, HANDLE gui)
{
    HANDLE source, parent, event, token = NULL;
    if (control == INVALID_HANDLE_VALUE || !starleap_pair_kernel_source(&source, &parent, &event)) return false;
    if (!ImpersonateSelf(SecurityImpersonation)) return false;
    bool ok = false;
    TOKEN_PRIVILEGES priv = { .PrivilegeCount = 1 };
    priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, TRUE, &token) &&
        LookupPrivilegeValueW(NULL, L"SeManageVolumePrivilege", &priv.Privileges[0].Luid) &&
        AdjustTokenPrivileges(token, FALSE, &priv, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS) {
        SL_L1_BINDING spec = {SL_L1_VERSION, 0, bytes, starleap_pair_bytes(true),
            (ULONG_PTR)source, (ULONG_PTR)parent, (ULONG_PTR)event, (ULONG_PTR)stop, (ULONG_PTR)gui};
        DWORD done;
        ok = DeviceIoControl(control, SL_L1_BIND, &spec, sizeof spec, NULL, 0, &done, NULL);
        if (!ok) fprintf(stderr, "KERNEL-L1 bind win32=%lu\n", GetLastError());
    }
    if (token) CloseHandle(token);
    if (!RevertToSelf()) abort();
    if (ok) {
        l1->control = control;
        l1->warmer = INVALID_HANDLE_VALUE;
        l1->stats.capacity = bytes;
    }
    return ok;
}

void kernel_l1_open_warmer(struct kernel_l1 *l1, DWORD number)
{
    /* A distinct file object prevents control I/O from waiting behind a
     * prefetch read on the dispatcher's own virtual disk. */
    char serial[starleap_serial_size]; ULONGLONG size;
    l1->warmer = starleap_open_app_disk(number, serial, &size);
    GUID disk_guid = starleap_pair_guid(), actual;
    if (l1->warmer != INVALID_HANDLE_VALUE && (size != starleap_pair_bytes(true) ||
        UuidFromStringA((RPC_CSTR)serial, &actual) != RPC_S_OK || memcmp(&disk_guid, &actual, sizeof actual))) {
        CloseHandle(l1->warmer); l1->warmer = INVALID_HANDLE_VALUE;
    }
}

bool kernel_l1_write(struct kernel_l1 *l1, bool begin, uint64_t offset, unsigned bytes)
{
    SL_L1_RANGE range = {offset, bytes};
    DWORD done;
    return DeviceIoControl(l1->control, begin ? SL_L1_BEGIN_WRITE : SL_L1_END_WRITE,
        begin ? &range : NULL, begin ? sizeof range : 0, NULL, 0, &done, NULL);
}

bool kernel_l1_warm(struct kernel_l1 *l1, uint64_t offset)
{
    if (l1->warmer == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED at = { .Offset = (DWORD)offset, .OffsetHigh = (DWORD)(offset >> 32) };
    _Alignas(4096) BYTE page[4096];
    DWORD done;
    return ReadFile(l1->warmer, page, sizeof page, &done, &at) && done == sizeof page;
}

void kernel_l1_stats(struct kernel_l1 *l1)
{
    SL_L1_STATS stats; DWORD bytes;
    if (l1->control && DeviceIoControl(l1->control, SL_L1_QUERY, NULL, 0, &stats, sizeof stats, &bytes, NULL) &&
        bytes == sizeof stats) l1->stats = stats;
}

void kernel_l1_close(struct kernel_l1 *l1)
{
    if (!l1->control) return;
    DWORD done;
    DeviceIoControl(l1->control, SL_L1_RETIRE, NULL, 0, NULL, 0, &done, NULL);
    if (l1->warmer != INVALID_HANDLE_VALUE) CloseHandle(l1->warmer);
    CloseHandle(l1->control); l1->control = NULL;
}
