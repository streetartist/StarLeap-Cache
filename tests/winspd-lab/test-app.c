#include <windows.h>
#include <stdio.h>
#include <string.h>

static const unsigned positions[] = {19, 735, 127, 501, 92, 967, 377, 813};

int main(int argc, char **argv)
{
    unsigned run_ms = argc == 3 && !strcmp(argv[2], "--busy") ? 1500 : 0;
    BOOL bulk = argc == 3 && !strcmp(argv[2], "--bulk");
    BOOL hold = argc == 3 && !strcmp(argv[2], "--hold");
    if (argc != 2 && !run_ms && !bulk && !hold)
        return 2;
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL,
        OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return 1;
    int ok = 1;
    BYTE *bytes = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!bytes) {
        CloseHandle(file);
        return 1;
    }
    const unsigned count = sizeof positions / sizeof positions[0];
    const ULONGLONG deadline = GetTickCount64() + run_ms;
    unsigned reads = bulk ? 512 : count;
    for (unsigned i = 0; ok && (i < reads || GetTickCount64() < deadline); ++i) {
        unsigned block = bulk ? (i * 389 + 31) % 1024 : positions[i % count];
        LARGE_INTEGER offset = {.QuadPart = 4096LL * block};
        DWORD got;
        ok = SetFilePointerEx(file, offset, NULL, FILE_BEGIN) &&
            ReadFile(file, bytes, 4096, &got, NULL) && got == 4096;
        for (unsigned j = 0; ok && j < 4096; ++j)
            ok = bytes[j] == (bulk ? 0 : (BYTE)(block % 251 + 1));
    }
    if (hold) Sleep(1500);
    CloseHandle(file);
    VirtualFree(bytes, 0, MEM_RELEASE);
    if (!ok)
        fputs("Application could not validate the test file.\n", stderr);
    return !ok;
}
