/* File-only Windows guest benchmark. The caller creates the disposable VHD. */
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

enum { page = 4096, mib = 1024 * 1024, file_bytes = 32 * mib, max_depth = 32 };
static bool verify_all;
struct request {
    OVERLAPPED op;
    BYTE *buffer;
    unsigned offset;
    bool outstanding;
};

static bool finish(HANDLE file, struct request *r, DWORD bytes, bool write, const BYTE *pattern)
{
    DWORD done;
    bool ok = GetOverlappedResult(file, &r->op, &done, TRUE) && done == bytes;
    r->outstanding = false;
    if (!ok || write) return ok;
    const BYTE *expected = pattern + r->offset;
    if (verify_all) return !memcmp(r->buffer, expected, bytes);
    return r->buffer[0] == expected[0] && r->buffer[bytes - 1] == expected[bytes - 1];
}

static bool run(HANDLE file, const char *name, DWORD bytes, unsigned depth, unsigned count,
    bool random, bool write, BYTE *pattern, bool report)
{
    struct request slots[max_depth] = {0};
    LARGE_INTEGER clock, begin, end;
    bool ok = false;
    for (unsigned i = 0; i < depth; ++i) {
        slots[i].op.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!write) slots[i].buffer = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!slots[i].op.hEvent || (!write && !slots[i].buffer)) goto out;
    }
    uint32_t seed = 0x8426bc91u;
    QueryPerformanceFrequency(&clock);
    QueryPerformanceCounter(&begin);
    for (unsigned i = 0; i < count + depth; ++i) {
        struct request *r = &slots[i % depth];
        if (r->outstanding && !finish(file, r, bytes, write, pattern)) goto out;
        if (i >= count) continue;
        seed = seed * 1664525u + 1013904223u;
        r->offset = ((random ? seed : i) % (file_bytes / bytes)) * bytes;
        HANDLE event = r->op.hEvent;
        r->op = (OVERLAPPED){.Offset = r->offset, .hEvent = event};
        ResetEvent(event);
        BOOL issued = write ? WriteFile(file, pattern + r->offset, bytes, NULL, &r->op)
                            : ReadFile(file, r->buffer, bytes, NULL, &r->op);
        if (!issued && GetLastError() != ERROR_IO_PENDING) goto out;
        r->outstanding = true;
    }
    QueryPerformanceCounter(&end);
    if (write && !FlushFileBuffers(file)) goto out;
    double seconds = (double)(end.QuadPart - begin.QuadPart) / clock.QuadPart;
    if (report) printf("BENCH %s %.3f MB/s\n", name, count * (double)bytes / seconds / 1000000.0);
    ok = true;
out:
    if (!ok) {
        fprintf(stderr, "%s: I/O or data verification failed, Win32=%lu\n", name, GetLastError());
        CancelIoEx(file, NULL);
    }
    for (unsigned i = 0; i < depth; ++i) {
        DWORD ignored;
        if (slots[i].outstanding) GetOverlappedResult(file, &slots[i].op, &ignored, TRUE);
        if (slots[i].op.hEvent) CloseHandle(slots[i].op.hEvent);
        if (slots[i].buffer) VirtualFree(slots[i].buffer, 0, MEM_RELEASE);
    }
    return ok;
}

static bool descriptor_text(const BYTE *data, DWORD bytes, DWORD offset, const char *name)
{
    size_t length = strlen(name);
    if (!offset || offset >= bytes || length >= bytes - offset) return false;
    return !memcmp(data + offset, name, length) &&
        (data[offset + length] == 0 || data[offset + length] == ' ');
}

/* Read-only latency reference through the mounted test virtual disk, bypassing NTFS.
 * The addresses are in the zero-filled gap before its selected data partition. */
static int transport_reference(wchar_t letter)
{
    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\%lc:", letter);
    HANDLE volume = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (volume == INVALID_HANDLE_VALUE) return 1;
    VOLUME_DISK_EXTENTS map;
    DWORD bytes;
    bool selected = DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0,
        &map, sizeof map, &bytes, NULL) && bytes >= sizeof map && map.NumberOfDiskExtents == 1 &&
        map.Extents[0].StartingOffset.QuadPart == mib && map.Extents[0].ExtentLength.QuadPart == 128 * mib;
    CloseHandle(volume);
    if (!selected) return 1;
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%lu", map.Extents[0].DiskNumber);
    HANDLE disk = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (disk == INVALID_HANDLE_VALUE) return 1;
    union {STORAGE_DEVICE_DESCRIPTOR storage; BYTE raw[2048];} id;
    STORAGE_PROPERTY_QUERY query = { .PropertyId = StorageDeviceProperty };
    GET_LENGTH_INFORMATION length;
    BYTE *data = VirtualAlloc(NULL, page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = data && DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
        &length, sizeof length, &bytes, NULL) && length.Length.QuadPart == 130 * mib &&
        DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &id, sizeof id, &bytes, NULL) &&
        bytes >= sizeof id.storage && descriptor_text(id.raw, bytes, id.storage.VendorIdOffset, "WinSpd") &&
        descriptor_text(id.raw, bytes, id.storage.ProductIdOffset, "StarLeap Cache");
    const unsigned count = 16384, warm = 128;
    LARGE_INTEGER freq, begin, end;
    QueryPerformanceFrequency(&freq);
    uint32_t rng = 7;
    for (unsigned i = 0; ok && i < count + warm; ++i) {
        if (i == warm) QueryPerformanceCounter(&begin);
        rng = rng * 1664525u + 1013904223u;
        OVERLAPPED at = { .Offset = (32 + (i < warm ? i : rng % warm)) * page };
        ok = ReadFile(disk, data, page, &bytes, &at) && bytes == page && !data[0] && !data[page-1];
    }
    if (ok) {
        QueryPerformanceCounter(&end);
        double us = (end.QuadPart - begin.QuadPart) * 1000000.0 / (freq.QuadPart * (double)count);
        printf("TRANSPORT raw4k_q1_us=%.3f MBps=%.3f\n", us, page / us);
    }
    if (data) VirtualFree(data, 0, MEM_RELEASE);
    CloseHandle(disk);
    return ok ? 0 : 1;
}

static int acknowledged_sector(const wchar_t *path, bool verify)
{
    HANDLE file = CreateFileW(path, GENERIC_READ | (verify ? 0 : GENERIC_WRITE), FILE_SHARE_READ,
        NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return 1;
    LARGE_INTEGER size;
    BY_HANDLE_FILE_INFORMATION info;
    BYTE *data = VirtualAlloc(NULL, 2 * page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = data && GetFileSizeEx(file, &size) && size.QuadPart == 2 * page &&
        GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    DWORD done = 0;
    if (ok && verify) {
        ok = ReadFile(file, data, 2 * page, &done, NULL) && done == 2 * page;
        for (unsigned i = 0; ok && i < page; ++i)
            ok = data[i] == 0 && data[page + i] == (BYTE)(37 * i + 17);
    } else if (ok) {
        OVERLAPPED at = { .Offset = page };
        for (unsigned i = 0; i < page; ++i) data[i] = (BYTE)(37 * i + 17);
        ok = WriteFile(file, data, page, &done, &at) && done == page;
        if (ok) {
            puts("WRITE-ACK"); fflush(stdout);
            /* Keep the file open across engine termination. This test does not
             * issue an application flush or allow close to provide a barrier. */
            char reply[16];
            ok = fgets(reply, sizeof reply, stdin) != NULL;
        }
    }
    CloseHandle(file);
    if (data) VirtualFree(data, 0, MEM_RELEASE);
    return ok ? 0 : 1;
}

static int read_across_detach(const wchar_t *path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
        FILE_FLAG_NO_BUFFERING | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return 1;
    BYTE *data = VirtualAlloc(NULL, page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD bytes;
    bool ok = data != NULL;
    for (unsigned i = 0; ok && i < 3; ++i) {
        OVERLAPPED at = {0};
        ok = ReadFile(file, data, page, &bytes, &at) && bytes == page;
    }
    if (ok) {
        puts("READ-HOT"); fflush(stdout);
        char reply[16];
        OVERLAPPED at = {0};
        ok = fgets(reply, sizeof reply, stdin) && !ReadFile(file, data, page, &bytes, &at);
    }
    CloseHandle(file);
    if (data) VirtualFree(data, 0, MEM_RELEASE);
    return ok ? 0 : 1;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 3 || wcslen(argv[2]) < 4 || argv[2][1] != L':') return 2;
    wchar_t root[] = {argv[2][0], L':', L'\\', 0}, label[64];
    if (!GetVolumeInformationW(root, label, 64, NULL, NULL, NULL, NULL, 0) ||
        wcscmp(label, L"QA-Selected")) return 2;
    if (!wcscmp(argv[1], L"detach") && !wcscmp(argv[2]+2,L"\\proof.bin"))
        return read_across_detach(argv[2]);
    if (!wcscmp(argv[2] + 2, L"\\acked-sector.bin")) {
        if (!wcscmp(argv[1], L"ack")) return acknowledged_sector(argv[2], false);
        if (!wcscmp(argv[1], L"check-ack")) return acknowledged_sector(argv[2], true);
        return 2;
    }
    if (wcscmp(argv[2] + 2, L"\\StarLeapPerf.bin")) return 2;
    if (!wcscmp(argv[1], L"transport")) return transport_reference(argv[2][0]);
    bool seed = !wcscmp(argv[1], L"seed");
    verify_all = !wcscmp(argv[1], L"verify");
    if (!seed && !verify_all && wcscmp(argv[1], L"measure")) return 2;
    HANDLE file = CreateFileW(argv[2], GENERIC_READ | (verify_all ? 0 : GENERIC_WRITE), FILE_SHARE_READ, NULL,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_NO_BUFFERING |
        FILE_FLAG_OVERLAPPED | FILE_FLAG_WRITE_THROUGH, NULL);
    if (file == INVALID_HANDLE_VALUE) return 1;
    LARGE_INTEGER size;
    BY_HANDLE_FILE_INFORMATION info;
    bool ok = false;
    BYTE *pattern = VirtualAlloc(NULL, file_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!pattern || !GetFileSizeEx(file, &size) || size.QuadPart != file_bytes ||
        !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) goto out;
    uint32_t value = 0xced13649u;
    for (unsigned i = 0; i < file_bytes; ++i) {
        value = value * 1664525u + 1013904223u;
        pattern[i] = value >> 24;
    }
    if (seed) ok = run(file, "seed", mib, 1, file_bytes / mib, false, true, pattern, false);
    else if (verify_all) ok = run(file, "verify-large", mib, 8, file_bytes / mib, false, false, pattern, false) &&
        run(file, "verify-random", page, 32, 1024, true, false, pattern, false);
    else ok = run(file, "warm", mib, 1, 2 * file_bytes / mib, false, false, pattern, false) &&
        run(file, "read-1M-Q1", mib, 1, 512, false, false, pattern, true) &&
        run(file, "read-1M-Q8", mib, 8, 512, false, false, pattern, true) &&
        run(file, "read-4K-Q1", page, 1, 16384, true, false, pattern, true) &&
        run(file, "read-4K-Q32", page, 32, 32768, true, false, pattern, true) &&
        run(file, "write-1M-Q1", mib, 1, 32, false, true, pattern, true) &&
        run(file, "write-1M-Q8", mib, 8, 32, false, true, pattern, true) &&
        run(file, "write-4K-Q1", page, 1, 512, true, true, pattern, true) &&
        run(file, "write-4K-Q32", page, 32, 512, true, true, pattern, true);
    if (ok && !seed && !verify_all) {
        /* Cache the old lines, overwrite them, then issue overlapping reads
         * on multiple queues after completion. Restore the original fixture. */
        ok = run(file, "prime", page, 8, 16, false, false, pattern, false);
        for (unsigned change = 0; ok && change < 2; ++change) {
            for (unsigned i = 0; i < 16 * page; ++i) pattern[i] ^= 0x5a;
            ok = run(file, "overwrite", page, 8, 16, false, true, pattern, false) &&
                 run(file, "read-after-write", page, 8, 16, false, false, pattern, false);
        }
    }
out:
    if (pattern) VirtualFree(pattern, 0, MEM_RELEASE);
    CloseHandle(file);
    return ok ? 0 : 1;
}
