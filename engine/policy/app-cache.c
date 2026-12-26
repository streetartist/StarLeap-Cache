/* User-mode ETW learning and read-only replay for the StarLeap WinSpd lab. */
#include "app-learning.h"
#include <evntrace.h>
#include <evntcons.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <rpc.h>

static const GUID disk_io = {0x3d6fa8d4,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
static const GUID thread_io = {0x3d6fa8d1,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
static const GUID file_io = {0x90cbdc39,0x4a3e,0x11d1,{0x84,0xf4,0x00,0x00,0xf8,0x04,0x64,0xe3}};

static const char signature[8] = "SLCAPP1";
static const char sample_signature[8] = "SLCSMP1";

uint32_t *find_line(struct capture *c, uint32_t line)
{
    unsigned bucket = (line * 2654435761u) % capture_buckets;
    while (c->index[bucket] && c->order[c->index[bucket]-1] != line)
        bucket = (bucket+1) % capture_buckets;
    return &c->index[bucket];
}

static DWORD sample_u32(const BYTE *data, size_t offset)
{
    DWORD value;
    memcpy(&value, data + offset, sizeof value);
    return value;
}

static uint64_t sample_u64(const BYTE *data, size_t offset)
{
    uint64_t value;
    memcpy(&value, data + offset, sizeof value);
    return value;
}

static BOOL owns_thread(const struct capture *capture, DWORD tid)
{
    for (unsigned i = 0; i < capture->threads; ++i)
        if (capture->tids[i] == tid)
            return TRUE;
    return FALSE;
}

static BOOL is_selected(const struct selection *selection, const wchar_t *path)
{
    if (!selection)
        return TRUE;
    if (!wcsncmp(path, L"\\??\\", 4))
        path += 4;
    return !_wcsnicmp(path, selection->folder, wcslen(selection->folder)) ||
           !_wcsnicmp(path, selection->device_folder, wcslen(selection->device_folder));
}

static void note_file_event(struct capture *c, const EVENT_RECORD *event)
{
    const BYTE *data = event->UserData;
    unsigned length = event->UserDataLength;
    unsigned opcode = event->EventHeader.EventDescriptor.Opcode;
    BOOL old = event->EventHeader.EventDescriptor.Version <= 2;
    if (opcode == 64) {
        unsigned path_offset = old ? 36 : 32;
        if (length < path_offset + sizeof(wchar_t) || !owns_thread(c, sample_u32(data, old ? 8 : 16)))
            return;
        uint64_t object = sample_u64(data, old ? 16 : 8);
        size_t available = (length - path_offset) / sizeof(wchar_t);
        wchar_t path[MAX_PATH];
        size_t units = available < _countof(path) ? available : _countof(path);
        memcpy(path, data + path_offset, units * sizeof(wchar_t));
        if (!wmemchr(path, 0, units))
            return;
        struct file_name *entry = NULL;
        for (unsigned i = 0; i < observed_files; ++i)
            if (c->names[i].object == object) {
                entry = &c->names[i];
                break;
            }
        if (!entry) {
            entry = &c->names[c->next_file];
            c->next_file = (c->next_file + 1) % observed_files;
        }
        entry->object = object;
        wcscpy(entry->path, path);
    } else if (opcode == 67) {
        if (length < (old ? 44 : 40))
            return;
        DWORD tid = sample_u32(data, old ? 16 : 32);
        if (!owns_thread(c, tid))
            return;
        c->pending[c->next_read] = (struct file_read){
            .irp = sample_u64(data, 8),
            .object = sample_u64(data, old ? 24 : 16),
            .key = sample_u64(data, old ? 32 : 24),
            .offset = sample_u64(data, 0),
            .time = event->EventHeader.TimeStamp.QuadPart,
            .tid = tid,
            .bytes = sample_u32(data, old ? 40 : 36),
        };
        c->next_read = (c->next_read + 1) % pending_file_reads;
    }
}

static const struct file_name *named_file(struct capture *c, uint64_t object)
{
    if (object)
        for (unsigned i = 0; i < observed_files; ++i)
            if (c->names[i].object == object)
                return &c->names[i];
    return NULL;
}

static BOOL match_file_read(struct capture *c, DWORD tid, uint64_t irp, uint64_t object,
        uint64_t disk_offset, DWORD bytes, LONGLONG time)
{
    for (unsigned i = 1; i <= pending_file_reads; ++i) {
        struct file_read *read = &c->pending[(c->next_read + pending_file_reads - i) % pending_file_reads];
        if (read->tid != tid || read->bytes != bytes || time < read->time ||
            time - read->time > 20000000 ||
            ((!irp || read->irp != irp) && (!object || (read->object != object && read->key != object))))
            continue;
        const struct file_name *name = named_file(c, read->object);
        read->bytes = 0;
        if (!name)
            return c->selection == NULL;
        if (c->selection && (!is_selected(c->selection, name->path) ||
            read->offset < c->selection->begin || read->offset >= c->selection->end ||
            bytes > c->selection->end - read->offset))
            return FALSE;
        ++c->joined;
        if (!c->quiet && c->joined <= 16) {
            char path[MAX_PATH * 3];
            if (WideCharToMultiByte(CP_UTF8, 0, name->path, -1, path, sizeof path, NULL, NULL))
                printf("APP-FILE pid=%lu offset=%llu bytes=%lu disk_offset=%llu path=%s\n",
                    c->pid, (unsigned long long)read->offset, bytes, (unsigned long long)disk_offset, path);
        }
        return TRUE;
    }
    return c->selection == NULL;
}

void capture_one(struct capture *c, EVENT_RECORD *event)
{
    const EVENT_HEADER *header = &event->EventHeader;
    const BYTE *data = event->UserData;
    const BYTE opcode = header->EventDescriptor.Opcode;
    if (IsEqualGUID(&header->ProviderId, &thread_io) && event->UserDataLength >= 8 &&
        (opcode == 1 || opcode == 2)) {
        DWORD pid = sample_u32(data, 0);
        DWORD tid = sample_u32(data, 4);
        for (unsigned i = 0; i < c->threads; ++i) {
            if (c->tids[i] != tid)
                continue;
            if (opcode == 2 || pid != c->pid)
                c->tids[i] = c->tids[--c->threads];
            return;
        }
        if (opcode == 1 && pid == c->pid) {
            if (c->threads == max_app_threads)
                c->overflow = TRUE;
            else
                c->tids[c->threads++] = tid;
        }
        return;
    }
    if ((header->Flags & EVENT_HEADER_FLAG_64_BIT_HEADER) && IsEqualGUID(&header->ProviderId, &file_io)) {
        note_file_event(c, event);
        return;
    }
    if (opcode != 10 || !IsEqualGUID(&header->ProviderId, &disk_io) ||
        header->EventDescriptor.Version < 3 || event->UserDataLength < 52 ||
        !(header->Flags & EVENT_HEADER_FLAG_64_BIT_HEADER) ||
        sample_u32(data, 0) != c->disk)
        return;
    /* DiskIo_TypeGroup1 v3 x64. Use the issuing thread, not the completion thread. */
    DWORD tid = sample_u32(data, 48);
    if (!owns_thread(c, tid))
        return;
    uint64_t offset = sample_u64(data, 16);
    DWORD bytes = sample_u32(data, 8);
    if (!bytes || offset >= c->capacity || bytes > c->capacity - offset)
        return;
    if (!match_file_read(c, tid, sample_u64(data, 32), sample_u64(data, 24), offset, bytes,
            header->TimeStamp.QuadPart))
        return;
    ++c->reads;
    uint64_t end = (offset + bytes - 1) / starleap_block_size;
    for (uint64_t line = offset / starleap_block_size; line <= end && c->lines < capture_limit; ++line) {
        uint32_t *index = find_line(c, (uint32_t)line);
        if (!*index) {
            c->order[c->lines] = line;
            *index = ++c->lines;
        }
    }
}

static void WINAPI collect(EVENT_RECORD *event)
{
    capture_one(event->UserContext, event);
}

struct trace_properties {
    EVENT_TRACE_PROPERTIES properties;
    wchar_t session[80];
    wchar_t file[MAX_PATH];
};

static BOOL start_app(const wchar_t *app, const wchar_t *arguments, DWORD flags,
        PROCESS_INFORMATION *child)
{
    STARTUPINFOW startup = {.cb = sizeof startup};
    wchar_t command[2048];
    int count = swprintf(command, _countof(command), L"\"%ls\" %ls", app, arguments);
    return count >= 0 && count < (int)_countof(command) &&
        CreateProcessW(app, command, NULL, NULL, FALSE, flags, NULL, NULL, &startup, child);
}

static int record_application(struct capture *capture, const wchar_t *app, const wchar_t *arguments,
        BOOL single_run)
{
    struct trace_properties t = {0};
    TRACEHANDLE trace = 0;
    wchar_t directory[MAX_PATH];
    DWORD length = GetCurrentDirectoryW(MAX_PATH, directory);
    if (!length || length >= MAX_PATH || !GetTempFileNameW(directory, L"slc", 0, t.file))
        return 0;
    swprintf(t.session, _countof(t.session), L"StarLeapApp-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    t.properties.Wnode.BufferSize = sizeof t;
    t.properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    t.properties.Wnode.ClientContext = 1;
    RPC_STATUS uuid = UuidCreate(&t.properties.Wnode.Guid);
    if (uuid != RPC_S_OK && uuid != RPC_S_UUID_LOCAL_ONLY) {
        DeleteFileW(t.file);
        return 0;
    }
    t.properties.LogFileMode = EVENT_TRACE_SYSTEM_LOGGER_MODE | EVENT_TRACE_FILE_MODE_SEQUENTIAL;
    t.properties.EnableFlags = EVENT_TRACE_FLAG_THREAD | EVENT_TRACE_FLAG_DISK_IO | EVENT_TRACE_FLAG_DISK_IO_INIT |
        EVENT_TRACE_FLAG_FILE_IO | EVENT_TRACE_FLAG_FILE_IO_INIT;
    t.properties.BufferSize = 64;
    t.properties.MaximumBuffers = 64;
    t.properties.MaximumFileSize = 32;
    t.properties.LoggerNameOffset = offsetof(struct trace_properties, session);
    t.properties.LogFileNameOffset = offsetof(struct trace_properties, file);
    wchar_t logfile[MAX_PATH];
    wcscpy(logfile, t.file);
    ULONG status = StartTraceW(&trace, t.session, &t.properties);
    if (status != ERROR_SUCCESS) {
        fprintf(stderr, "Cannot start app ETW session: %lu\n", status);
        DeleteFileW(logfile);
        return 0;
    }

    int success = 0;
    PROCESS_INFORMATION child = {0};
    if (start_app(app, arguments, CREATE_SUSPENDED, &child)) {
        capture->pid = child.dwProcessId;
        capture->tids[capture->threads++] = child.dwThreadId;
        DWORD exit_code;
        if (ResumeThread(child.hThread) == (DWORD)-1)
            TerminateProcess(child.hProcess, 1); /* This process never started running. */
        else {
            DWORD wait = WaitForSingleObject(child.hProcess, 20000);
            success = (single_run && wait == WAIT_TIMEOUT) ||
                (wait == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &exit_code) && exit_code == 0);
        }
    }
    status = ControlTraceW(trace, NULL, &t.properties, EVENT_TRACE_CONTROL_STOP);
    if (child.hThread)
        CloseHandle(child.hThread);
    if (child.hProcess)
        CloseHandle(child.hProcess);
    if (status != ERROR_SUCCESS || !success || t.properties.EventsLost || t.properties.LogBuffersLost) {
        fprintf(stderr, "App capture incomplete: launch=%d stop=%lu lost=%lu/%lu\n",
            success, status, t.properties.EventsLost, t.properties.LogBuffersLost);
        DeleteFileW(logfile);
        return 0;
    }

    EVENT_TRACE_LOGFILEW input = {0};
    input.LogFileName = logfile;
    input.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    input.EventRecordCallback = collect;
    input.Context = capture;
    TRACEHANDLE reader = OpenTraceW(&input);
    success = reader != INVALID_PROCESSTRACE_HANDLE;
    if (success) {
        status = ProcessTrace(&reader, 1, NULL, NULL);
        CloseTrace(reader);
        success = status == ERROR_SUCCESS && !input.LogfileHeader.EventsLost && !capture->overflow;
    }
    DeleteFileW(logfile);
    printf("APP-TRACE pid=%lu disk=%u reads=%u lines=%u file_matches=%u\n", capture->pid,
        capture->disk, capture->reads, capture->lines, capture->joined);
    return success && capture->lines != 0;
}

int get_app_version(const wchar_t *path, DWORD version[7])
{
    HANDLE app = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (app == INVALID_HANDLE_VALUE)
        return 0;
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok = GetFileInformationByHandle(app, &info);
    CloseHandle(app);
    if (!ok || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
        return 0;
    version[0] = info.dwVolumeSerialNumber;
    version[1] = info.nFileIndexHigh;
    version[2] = info.nFileIndexLow;
    version[3] = info.nFileSizeHigh;
    version[4] = info.nFileSizeLow;
    version[5] = info.ftLastWriteTime.dwHighDateTime;
    version[6] = info.ftLastWriteTime.dwLowDateTime;
    return 1;
}

static int save_profile(const wchar_t *file, const struct profile *profile)
{
    if (!profile->count)
        return 0;
    HANDLE output = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE)
        return 0;
    DWORD written;
    int ok = WriteFile(output, profile, sizeof *profile, &written, NULL) &&
        written == sizeof *profile && FlushFileBuffers(output);
    CloseHandle(output);
    if (!ok)
        DeleteFileW(file);
    return ok;
}

static int learn(unsigned disk, const wchar_t *file, const wchar_t *app, const wchar_t *arguments,
                 struct profile *profile, const struct selection *selection, BOOL single_run, uint64_t capacity)
{
    struct capture *first = calloc(1, sizeof *first);
    struct capture *second = single_run ? NULL : calloc(1, sizeof *second);
    int success = 0;
    if (!first || (!single_run && !second))
        goto out;
    first->disk = disk;
    first->capacity = capacity;
    first->selection = selection;
    if (!record_application(first, app, arguments, single_run))
        goto out;
    if (second) {
        second->disk = disk;
        second->capacity = capacity;
        second->selection = selection;
        if (!record_application(second, app, arguments, FALSE))
            goto out;
    }
    DWORD version[7];
    if (!get_app_version(app, version) || memcmp(version, profile->app_version, sizeof version))
        goto out;
    for (unsigned i = 0; i < first->lines && profile->count < max_plan_lines; ++i) {
        uint32_t line = first->order[i];
        if (!second || *find_line(second, line)) profile->lines[profile->count++] = line;
    }
    if (single_run)
        memcpy(profile->signature, sample_signature, sizeof profile->signature);
    success = save_profile(file, profile);
    if (success)
        printf("%s learned_lines=%u bytes=%u\n", single_run ? "APP-SAMPLE" : "APP-PROFILE", profile->count,
            profile->count * starleap_block_size);
out:
    free(second);
    free(first);
    return success;
}

int load_profile(const wchar_t *file, const struct profile *expected, struct profile *profile)
{
    HANDLE input = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (input == INVALID_HANDLE_VALUE)
        return 0;
    DWORD count;
    LARGE_INTEGER size;
    BY_HANDLE_FILE_INFORMATION info;
    int ok = GetFileInformationByHandle(input, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        GetFileSizeEx(input, &size) && size.QuadPart == sizeof *profile &&
        ReadFile(input, profile, sizeof *profile, &count, NULL) && count == sizeof *profile;
    CloseHandle(input);
    if (!ok || memcmp(profile->signature, expected->signature, sizeof profile->signature) ||
        memcmp(profile->serial, expected->serial, sizeof profile->serial) ||
        memcmp(profile->app_version, expected->app_version, sizeof profile->app_version) ||
        !profile->count || profile->count > max_plan_lines)
        return 0;
    return 1;
}

static int combine(const wchar_t *file, const wchar_t *first, const wchar_t *second, struct profile *profile)
{
    struct profile expected = *profile, a, b;
    memcpy(expected.signature, sample_signature, sizeof expected.signature);
    if (!_wcsicmp(first, second) || !load_profile(first, &expected, &a) || !load_profile(second, &expected, &b))
        return 0;
    qsort(b.lines, b.count, sizeof b.lines[0], compare_line);
    for (unsigned i = 0; i < a.count; ++i) {
        uint32_t line = a.lines[i];
        if (bsearch(&line, b.lines, b.count, sizeof line, compare_line)) {
            profile->lines[profile->count++] = line;
        }
    }
    if (!save_profile(file, profile))
        return 0;
    printf("APP-PROFILE learned_lines=%u bytes=%u\n", profile->count, profile->count * starleap_block_size);
    return 1;
}

static int warm(const wchar_t *file, const struct profile *expected, struct app_warm_request *request)
{
    struct profile profile;
    char pipe[app_pipe_name_size];
    if (!load_profile(file, expected, &profile) || !app_pipe_name(pipe, expected->serial))
        return 0;
    request->count = profile.count;
    memcpy(request->lines, profile.lines, profile.count * sizeof profile.lines[0]);
    struct app_warm_result result;
    DWORD returned;
    if (!CallNamedPipeA(pipe, request, sizeof *request, &result, sizeof result, &returned, 6000)) {
        fprintf(stderr, "App profile endpoint failed: %lu\n", GetLastError());
        return 0;
    }
    if (returned != sizeof result || result.error || result.accepted != request->count ||
        (!request->background && result.completed != request->count))
        return 0;
    printf("APP-WARM accepted=%u completed=%u yields=%u slot=%u\n",
        result.accepted, result.completed, result.yields, request->slot);
    return 1;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 4 && !wcscmp(argv[1], L"--observe")) {
        wchar_t *end;
        unsigned long number = wcstoul(argv[2], &end, 10);
        return *end || !number || number > 127 ? 2 : observe_apps((unsigned)number, argv[3]);
    }
#ifdef STARLEAP_PRODUCT
    if (argc < 2 || wcscmp(argv[1], L"--warm-background")) return 2;
#endif
    int record = argc >= 6 && !wcscmp(argv[1], L"--record");
    int training = (argc == 6 || argc == 7 || argc == 9) && (record || !wcscmp(argv[1], L"--learn"));
    int merging = argc == 7 && !wcscmp(argv[1], L"--combine");
    int launch = argc >= 6 && !wcscmp(argv[1], L"--launch");
    int background = argc >= 5 && !wcscmp(argv[1], L"--warm-background");
    int prewarm = argc >= 5 && (!wcscmp(argv[1], L"--warm") || background);
    int required = launch ? 6 : 5;
    if (!training && !merging && ((!prewarm && !launch) || (argc != required && argc != required + 3))) {
        fputs("Use --learn/--record disk profile-or-sample executable arguments [directory [from-byte end-byte]], --combine disk profile executable sample1 sample2, --warm disk profile executable [slot quota priority], or --launch disk profile executable arguments [slot quota priority].\n", stderr);
        return 2;
    }
    wchar_t *end;
    unsigned long number = wcstoul(argv[2], &end, 10);
    if (*end || number > 127 || wcslen(argv[4]) < 4 || argv[4][1] != L':' || argv[4][2] != L'\\')
        return 2;
    struct app_warm_request request = {.protocol = 1, .slot = 1, .quota = 10, .priority = 32, .background = launch || background};
    if (!training && argc == required + 3) {
        uint32_t *parameters[] = {&request.slot, &request.quota, &request.priority};
        for (unsigned i = 0; i < _countof(parameters); ++i) {
            unsigned long value = wcstoul(argv[required + i], &end, 10);
            if (end == argv[required + i] || *end || value > 254)
                return 2;
            *parameters[i] = value;
        }
    }
    struct profile profile = {0};
    memcpy(profile.signature, signature, sizeof signature);
    ULONGLONG capacity = 0;
    HANDLE disk = starleap_open_app_disk(number, profile.serial, &capacity);
    if (disk == INVALID_HANDLE_VALUE || capacity > ((uint64_t)UINT32_MAX+1) * starleap_block_size) {
        if (disk != INVALID_HANDLE_VALUE) CloseHandle(disk);
        fprintf(stderr, "Expected a StarLeap WinSpd lab disk: Win32=%lu\n", GetLastError());
        return 1;
    }
    struct selection selection = {.end = UINT64_MAX};
    int valid = 1;
    if (training && argc >= 7) {
        DWORD used = GetFullPathNameW(argv[6], _countof(selection.folder), selection.folder, NULL);
        DWORD attributes = GetFileAttributesW(argv[6]);
        valid = used >= 3 && used < _countof(selection.folder) - 1 &&
            selection.folder[1] == L':' && selection.folder[2] == L'\\' &&
            attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
        if (valid) {
            if (selection.folder[used - 1] != L'\\')
                wcscat(selection.folder, L"\\");
            wchar_t drive[] = {selection.folder[0], L':', 0};
            valid = QueryDosDeviceW(drive, selection.device_folder, _countof(selection.device_folder)) &&
                wcslen(selection.device_folder) + wcslen(selection.folder + 2) < _countof(selection.device_folder);
            if (valid)
                wcscat(selection.device_folder, selection.folder + 2);
        }
        if (valid && argc == 9) {
            selection.begin = wcstoull(argv[7], &end, 10);
            valid = end != argv[7] && !*end && argv[7][0] != L'-';
            selection.end = wcstoull(argv[8], &end, 10);
            valid = valid && end != argv[8] && !*end && argv[8][0] != L'-' && selection.end > selection.begin;
        }
    }
    int ok = valid && get_app_version(argv[4], profile.app_version);
    if (ok) {
        if (training)
            ok = learn(number, argv[3], argv[4], argv[5], &profile, argc >= 7 ? &selection : NULL, record, capacity);
        else if (merging)
            ok = combine(argv[3], argv[5], argv[6], &profile);
        else
            ok = warm(argv[3], &profile, &request);
    }
    CloseHandle(disk);
    if (launch && ok) {
        PROCESS_INFORMATION child;
        ok = start_app(argv[4], argv[5], 0, &child);
        if (ok) {
            printf("APP-LAUNCH pid=%lu\n", child.dwProcessId);
            fflush(stdout);
            CloseHandle(child.hThread);
            DWORD code;
            ok = WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(child.hProcess, &code) && code == 0;
            CloseHandle(child.hProcess);
        }
    }
    if (!ok)
        fputs("App cache operation failed; check the capture, profile, executable and disk identity.\n", stderr);
    return !ok;
}
