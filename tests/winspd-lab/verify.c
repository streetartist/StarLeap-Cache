/* Verify driver-to-OCF I/O with Windows buffering disabled. */
#include "lab-disk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { block_size = 4096, mib = 1024 * 1024 };

static int transfer(HANDLE disk, BYTE *buffer, LONGLONG offset, BOOL write)
{
    LARGE_INTEGER position = { .QuadPart = offset };
    DWORD done = 0;
    if (!SetFilePointerEx(disk, position, NULL, FILE_BEGIN))
        return 0;
    BOOL ok = write ? WriteFile(disk, buffer, block_size, &done, NULL)
                    : ReadFile(disk, buffer, block_size, &done, NULL);
    return ok && done == block_size;
}

static int read_expected(HANDLE disk, BYTE *data, LONGLONG offset, BYTE expected)
{
    memset(data, expected ^ 0xff, block_size);
    if (!transfer(disk, data, offset, FALSE))
        return 0;
    for (size_t byte = 0; byte < block_size; ++byte) {
        if (data[byte] != expected) {
            SetLastError(ERROR_INVALID_DATA);
            return 0;
        }
    }
    return 1;
}

static int policy_probe(HANDLE disk, BYTE *data)
{
    /* All addresses are outside the partition, in the fresh zero-filled source. */
    for (int i = 0; i < 8; ++i)
        if (!read_expected(disk, data, 196 * mib, 0))
            return 0;
    for (int i = 0; i < 128; ++i)
        if (!read_expected(disk, data, 188 * mib + i * block_size, 0))
            return 0;
    puts("PASS: repeated and sequential uncached Windows reads returned expected bytes.");
    return 1;
}

int main(int argc, char **argv)
{
    char *end;
    if (argc < 2 || argc > 4)
        return 2;
    BOOL read_last = argc == 3 && !strcmp(argv[2], "--read-last");
    BOOL warm_last = argc == 3 && !strcmp(argv[2], "--warm-last");
    BOOL probe = argc == 3 && !strcmp(argv[2], "--policy-probe");
    BOOL expect = argc == 4 && !strcmp(argv[2], "--expect-tail");
    if (argc == 4 && !expect) return 2;
    if (argc == 3 && !read_last && !warm_last && !probe)
        return 2;
    BOOL read_only = argc != 2;
    long disk_number = strtol(argv[1], &end, 10);
    if (*end || disk_number < 1 || disk_number > 127)
        return 2;
    HANDLE disk = starleap_open_lab_disk(disk_number,
        GENERIC_READ | (read_only ? 0 : GENERIC_WRITE), NULL);
    if (disk == INVALID_HANDLE_VALUE) {
        fputs("Could not open the expected WinSpd test disk.\n", stderr);
        return 3;
    }
    int result = 1;
    BYTE *data = NULL;
    data = VirtualAlloc(NULL, block_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!data)
        goto out;
    if (expect) {
        long value = strtol(argv[3], &end, 10);
        if (end == argv[3] || *end || value < 0 || value > 255) goto out;
        for (int i = 0; i < 4; ++i)
            if (!read_expected(disk, data, 198 * mib, (BYTE)value)) goto out;
        result = 0;
        goto out;
    }
    if (probe) {
        result = !policy_probe(disk, data);
        goto out;
    }
    for (unsigned generation = read_only ? 16 : 1; generation <= 16; ++generation) {
        if (!read_only) {
            memset(data, generation, block_size);
            if (!transfer(disk, data, 198 * mib, TRUE))
                goto out;
        }
        for (int i = 0; i < (warm_last ? 5 : (read_last ? 1 : 3)); ++i)
            if (!read_expected(disk, data, 198 * mib, generation))
                goto out;
    }
    if (read_last)
        puts("PASS: recovered raw block content through WinSpd.");
    else if (!read_only)
        puts("PASS: 16 direct overwrites, 48 direct reads through WinSpd and OCF.");
    result = 0;
out:
    if (result)
        fprintf(stderr, "Raw-disk test failed, Win32=%lu\n", (unsigned long)GetLastError());
    if (data) VirtualFree(data, 0, MEM_RELEASE);
    CloseHandle(disk);
    return result;
}
