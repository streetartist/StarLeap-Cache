#include "mobile-disk.h"
#include <winioctl.h>
#include <stdio.h>
#include <string.h>

/* This control and structure are absent from some MinGW SDK releases. */
#ifndef IOCTL_DISK_GET_DISK_ATTRIBUTES
#define IOCTL_DISK_GET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003c, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif
bool mobile_present(HANDLE disk)
{
    struct { DWORD version, reserved; ULONGLONG attributes; } attr;
    DWORD bytes;
    return DeviceIoControl(disk, IOCTL_DISK_GET_DISK_ATTRIBUTES, NULL, 0,
        &attr, sizeof attr, &bytes, NULL) && bytes >= sizeof attr && (attr.attributes & 1);
}

bool mobile_media_count(HANDLE disk, DWORD *count)
{
    DWORD bytes;
    return DeviceIoControl(disk, IOCTL_STORAGE_CHECK_VERIFY2, NULL, 0,
        count, sizeof *count, &bytes, NULL) && bytes == sizeof *count;
}

static bool supports_durable_writes(HANDLE file)
{
    STORAGE_PROPERTY_QUERY query = { .PropertyId = StorageDeviceWriteCacheProperty };
    STORAGE_WRITE_CACHE_PROPERTY cache = {0};
    DWORD bytes;
    return DeviceIoControl(file, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query,
               &cache, sizeof cache, &bytes, NULL) &&
           bytes >= sizeof cache && cache.Version >= sizeof cache && cache.Size >= sizeof cache &&
           cache.WriteCacheType != WriteCacheTypeUnknown && cache.WriteThroughSupported == WriteThroughSupported;
}

HANDLE mobile_open_data(const wchar_t *path, DWORD sharing, bool writable, bool *device_write_through)
{
    bool fua = false;
    if (writable) {
        HANDLE probe = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (probe != INVALID_HANDLE_VALUE) {
            fua = supports_durable_writes(probe);
            CloseHandle(probe);
        }
    }
    DWORD flags = writable ? FILE_FLAG_NO_BUFFERING : 0;
    if (fua) flags |= FILE_FLAG_WRITE_THROUGH;
    HANDLE file = CreateFileW(path, GENERIC_READ | (writable ? GENERIC_WRITE : 0), sharing,
        NULL, OPEN_EXISTING, flags, NULL);
    /* The final exclusive handle is the authority if a device changed during open.
     * Without confirmed FUA every write waits for one explicit device flush. */
    if (device_write_through)
        *device_write_through = file != INVALID_HANDLE_VALUE && fua && supports_durable_writes(file);
    return file;
}

HANDLE mobile_open(unsigned number, struct mobile_id *id, bool writable, bool *device_write_through)
{
    if (!number || number > 127) return INVALID_HANDLE_VALUE;
    wchar_t path[40];
    swprintf(path, _countof(path), L"\\\\.\\PhysicalDrive%u", number);
    /* Query the bus and offline attribute before opening any data handle.
     * By default the source is read-only. All sessions exclude other writers. */
    HANDLE disk = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (disk == INVALID_HANDLE_VALUE) return disk;
    STORAGE_PROPERTY_QUERY query = {.PropertyId = StorageDeviceProperty};
    union { STORAGE_DEVICE_DESCRIPTOR header; BYTE raw[4096]; } device;
    DWORD bytes;
    BOOL ok = DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query,
        &device, sizeof device, &bytes, NULL) && bytes >= sizeof device.header &&
        (device.header.BusType == BusTypeUsb || device.header.BusType == BusTypeFileBackedVirtual)
        && mobile_present(disk);
    CloseHandle(disk);
    if (!ok) return INVALID_HANDLE_VALUE;
    disk = mobile_open_data(path, FILE_SHARE_READ, writable, device_write_through);
    if (disk == INVALID_HANDLE_VALUE) return disk;
    /* Repeat all identity and policy checks on the handle actually used for reads. */
    struct mobile_id found = {0};
    if (!DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query,
            &device, sizeof device, &bytes, NULL) || bytes < sizeof device.header ||
        !mobile_present(disk)) goto refuse;
    found.bus = device.header.BusType;
    if (found.bus != BusTypeUsb && found.bus != BusTypeFileBackedVirtual) goto refuse;
    DWORD change;
    if (device.header.RemovableMedia && !mobile_media_count(disk, &change)) goto refuse;
    DWORD ignored;
    if (writable && !DeviceIoControl(disk, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0, &ignored, NULL)) goto refuse;
    DWORD serial = device.header.SerialNumberOffset;
    if (serial && serial < bytes) {
        const char *value = (const char *)device.raw + serial;
        const char *end = memchr(value, 0, bytes - serial);
        if (!end || end - value >= sizeof found.serial) goto refuse;
        while (end > value && end[-1] == ' ') --end;
        memcpy(found.serial, value, end - value);
    }
    DISK_GEOMETRY geometry;
    GET_LENGTH_INFORMATION length;
    if (!DeviceIoControl(disk, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &geometry,
            sizeof geometry, &bytes, NULL) ||
        !DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &length,
            sizeof length, &bytes, NULL)) goto refuse;
    found.sector = geometry.BytesPerSector;
    if ((found.sector != 512 && found.sector != 4096) || length.Length.QuadPart < 8192 ||
            length.Length.QuadPart % found.sector) goto refuse;
    found.bytes = length.Length.QuadPart;
    BYTE *header = VirtualAlloc(NULL, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!header) goto refuse;
    ok = ReadFile(disk, header, 8192, &bytes, NULL) && bytes == 8192 &&
        header[510] == 0x55 && header[511] == 0xaa;
    if (ok) {
        memcpy(&found.signature, header + 440, sizeof found.signature);
        if (!memcmp(header + found.sector, "EFI PART", 8))
            memcpy(&found.gpt, header + found.sector + 56, sizeof found.gpt);
        const GUID zero = {0};
        ok = memcmp(&found.gpt, &zero, sizeof zero) || (found.signature && found.serial[0]);
    }
    VirtualFree(header, 0, MEM_RELEASE);
    if (!ok) goto refuse;
    *id = found;
    return disk;
refuse:
    CloseHandle(disk);
    return INVALID_HANDLE_VALUE;
}
