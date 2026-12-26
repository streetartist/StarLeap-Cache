#ifndef STARLEAP_LAB_DISK_H
#define STARLEAP_LAB_DISK_H

#include <windows.h>

enum {
    starleap_block_size = 4096,
    starleap_disk_bytes = 200 * 1024 * 1024,
    starleap_serial_size = 128
};

HANDLE starleap_open_lab_disk(unsigned number, DWORD access, char *serial);
HANDLE starleap_open_app_disk(unsigned number, char *serial, ULONGLONG *bytes);

#endif
