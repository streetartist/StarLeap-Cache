#include "lab-disk.h"
#include <winioctl.h>
#include <stdio.h>
#include <string.h>

static const char *descriptor_string(const BYTE *bytes, DWORD size, DWORD offset)
{
    if (!offset || offset >= size || !memchr(bytes + offset, '\0', size - offset))
        return NULL;
    return (const char *)bytes + offset;
}

static int matches(const char *value, const char *expected)
{
    if (!value)
        return 0;
    size_t len = strlen(expected);
    return !_strnicmp(value, expected, len) && value[len + strspn(value + len, " ")] == '\0';
}

static HANDLE open_disk(unsigned number, DWORD access, char *serial, ULONGLONG *capacity)
{
    if (!number || number > 127)
        return INVALID_HANDLE_VALUE;
    char path[32];
    snprintf(path, sizeof path, "\\\\.\\PhysicalDrive%u", number);
    HANDLE disk = CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (disk == INVALID_HANDLE_VALUE)
        return disk;

    STORAGE_PROPERTY_QUERY query = {0};
    union { STORAGE_DEVICE_DESCRIPTOR d; BYTE bytes[1024]; } info;
    GET_LENGTH_INFORMATION length;
    DWORD bytes;
    if (!DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query,
            &info, sizeof info, &bytes, NULL) || bytes < sizeof info.d)
        goto refuse;
    if (!matches(descriptor_string(info.bytes, bytes, info.d.VendorIdOffset), "WinSpd") ||
        !(matches(descriptor_string(info.bytes, bytes, info.d.ProductIdOffset), "StarLeap Cache")
#ifndef STARLEAP_PRODUCT
          || matches(descriptor_string(info.bytes, bytes, info.d.ProductIdOffset), "StarLeapOCF")
#endif
        ))
        goto refuse;
    if (serial) {
        const char *value = descriptor_string(info.bytes, bytes, info.d.SerialNumberOffset);
        if (!value || !*value || strlen(value) >= starleap_serial_size)
            goto refuse;
        strcpy(serial, value);
    }
    if (DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
            &length, sizeof length, &bytes, NULL) && length.Length.QuadPart > 0 &&
        (capacity || length.Length.QuadPart == starleap_disk_bytes)) {
        if (capacity) *capacity = length.Length.QuadPart;
        return disk;
    }
refuse:
    CloseHandle(disk);
    SetLastError(ERROR_BAD_DEVICE);
    return INVALID_HANDLE_VALUE;
}

HANDLE starleap_open_lab_disk(unsigned number, DWORD access, char *serial)
{
    return open_disk(number, access, serial, NULL);
}

HANDLE starleap_open_app_disk(unsigned number, char *serial, ULONGLONG *bytes)
{
    return open_disk(number, GENERIC_READ, serial, bytes);
}
