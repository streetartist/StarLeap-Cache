#ifndef STARLEAP_MOBILE_DISK_H
#define STARLEAP_MOBILE_DISK_H
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

struct mobile_id {
    uint64_t bytes;
    DWORD sector, bus, signature;
    GUID gpt;
    char serial[256];
};
HANDLE mobile_open_data(const wchar_t *path, DWORD sharing, bool writable, bool *device_write_through);
HANDLE mobile_open(unsigned number, struct mobile_id *id, bool writable, bool *device_write_through);
bool mobile_present(HANDLE disk);
bool mobile_media_count(HANDLE disk, DWORD *count);
#endif
