#include "app-control.h"
#include "app-io-flag.h"
#include "persistent-pair.h"
#include <sddl.h>

static BOOL included(const struct app_read_slot *slot, unsigned line)
{
    return bsearch(&line, slot->lines, slot->count, sizeof line, compare_line) != NULL;
}

uint32_t starleap_app_class(struct app_control *control, uint64_t offset, uint32_t length)
{
    uint64_t first = offset / starleap_block_size;
    uint64_t last = (offset + length - 1) / starleap_block_size;
    if (last > UINT32_MAX)
        return 0;
    uint32_t best = 0;
    unsigned priority = OCF_IO_CLASS_PRIO_LOWEST;
    AcquireSRWLockShared(&control->lock);
    for (unsigned i = 0; i < app_class_count; ++i) {
        const struct app_read_slot *slot = &control->slots[i];
        if (slot->priority >= priority)
            continue;
        uint64_t line = first;
        while (line <= last && included(slot, line))
            ++line;
        if (line > last) {
            best = i + 1;
            priority = slot->priority;
        }
    }
    ReleaseSRWLockShared(&control->lock);
    return best;
}

static BOOL set_class(ocf_cache_t cache, const struct app_warm_request *request)
{
    struct ocf_mngt_io_classes_config config = {0};
    struct ocf_io_class_info current[OCF_USER_IO_CLASS_MAX] = {0};
    char name[OCF_IO_CLASS_NAME_MAX];
    uint32_t limit = ((uint64_t)ocf_cache_get_line_count(cache) * request->quota + 99) / 100;
    struct ocf_io_class_info previous;
    if (!ocf_cache_io_class_get_info(cache, request->slot, &previous) && previous.curr_size > limit) {
        fprintf(stderr, "App slot %u already holds %u cache lines; requested limit is %u.\n",
            request->slot, previous.curr_size, limit);
        return FALSE;
    }
    snprintf(name, sizeof name, "StarLeap App %u", request->slot);
    for (unsigned i = 0; i < OCF_USER_IO_CLASS_MAX; ++i) {
        config.config[i].class_id = i;
        if (i == request->slot) {
            config.config[i].name = name;
            config.config[i].prio = request->priority;
            config.config[i].max_size = request->quota;
            config.config[i].cache_mode = ocf_cache_mode_max;
        } else if (!ocf_cache_io_class_get_info(cache, i, &current[i])) {
            config.config[i].name = current[i].name;
            config.config[i].prio = current[i].priority;
            config.config[i].max_size = current[i].max_size;
            config.config[i].cache_mode = current[i].cache_mode;
        }
    }
    return !ocf_mngt_cache_io_classes_configure(cache, &config);
}

static BOOL install_plan(struct app_control *control, ocf_core_t core, const struct app_warm_request *request)
{
    if (request->protocol != 1 || !request->slot || request->slot > app_class_count ||
        !request->quota || request->quota > 25 || request->priority >= OCF_IO_CLASS_PRIO_LOWEST ||
        !request->count || request->count > max_plan_lines || request->background > 1)
        return FALSE;
    struct app_read_slot map = {.priority = request->priority, .count = request->count};
    memcpy(map.lines, request->lines, request->count * sizeof map.lines[0]);
    qsort(map.lines, map.count, sizeof map.lines[0], compare_line);
    uint64_t capacity = starleap_pair_bytes(true);
    for (unsigned i = 0; i < request->count; ++i) {
        uint32_t line = map.lines[i];
        if (line >= capacity / starleap_block_size || (i && line == map.lines[i-1]))
            return FALSE;
    }
    if (!core) return control->warm_ram != NULL;
    if (!set_class(ocf_core_get_cache(core), request))
        return FALSE;
    AcquireSRWLockExclusive(&control->lock);
    control->slots[request->slot - 1] = map;
    ReleaseSRWLockExclusive(&control->lock);
    printf("APP-CLASS slot=%u priority=%u quota_pct=%u lines=%u\n",
        request->slot, request->priority, request->quota, request->count);
    return TRUE;
}

static void run_warm(struct app_control *control, ocf_core_t core, HANDLE stop,
        const struct app_warm_request *request, struct app_warm_result *result)
{
    HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!done) {
        result->error = GetLastError();
        return;
    }
    BYTE buffer[starleap_block_size];
    ULONGLONG deadline = GetTickCount64() + 4000;
    unsigned count = request->count;
    if (!core) {
        uint64_t limit = (control->ram_bytes / starleap_block_size * request->quota + 99) / 100;
        if (limit < count) count = (unsigned)limit;
    }
    while (result->completed < count) {
        DWORD wait = WaitForSingleObject(stop, result->completed % 4 == 0 ? 1 : 0);
        if (wait != WAIT_TIMEOUT || GetTickCount64() >= deadline) {
            result->error = wait == WAIT_OBJECT_0 ? ERROR_CANCELLED : ERROR_TIMEOUT;
            break;
        }
        LONG64 since = GetTickCount64() - InterlockedCompareExchange64(&control->last_foreground, 0, 0);
        if (InterlockedCompareExchange(&control->foreground, 0, 0) || since < 12) {
            ++result->yields;
            WaitForSingleObject(stop, 2);
            continue;
        }
        uint64_t offset = (uint64_t)request->lines[result->completed] * starleap_block_size;
        int error = core ? starleap_lab_io(core, buffer, offset, sizeof buffer, OCF_READ,
                starleap_app_class(control, offset, sizeof buffer), STARLEAP_IO_APP_WARM | STARLEAP_IO_APP_CLASS, NULL, done) :
                control->warm_ram(control->warm_context, offset);
        if (error) {
            result->error = ERROR_READ_FAULT;
            break;
        }
        ++result->completed;
    }
    CloseHandle(done);
    if (!core) return;
    struct ocf_io_class_info info;
    ocf_cache_t cache = ocf_core_get_cache(core);
    if (!ocf_cache_io_class_get_info(cache, request->slot, &info)) {
        unsigned limit = ((uint64_t)ocf_cache_get_line_count(cache) * info.max_size + 99) / 100;
        printf("APP-WARM slot=%u completed=%u yields=%u class_lines=%u limit=%u error=%u\n",
            request->slot, result->completed, result->yields, info.curr_size, limit, result->error);
    }
    fflush(stdout);
}

static BOOL wait_pipe(HANDLE pipe, OVERLAPPED *operation, HANDLE stop, DWORD timeout, DWORD *bytes)
{
    HANDLE wait_for[] = {stop, operation->hEvent};
    if (WaitForMultipleObjects(2, wait_for, FALSE, timeout) == WAIT_OBJECT_0 + 1)
        return GetOverlappedResult(pipe, operation, bytes, FALSE);
    CancelIoEx(pipe, operation);
    GetOverlappedResult(pipe, operation, bytes, TRUE);
    return FALSE;
}

static BOOL pipe_message(HANDLE pipe, HANDLE event, HANDLE stop, BOOL write,
        void *buffer, DWORD size)
{
    OVERLAPPED operation = {.hEvent = event};
    DWORD bytes = 0;
    ResetEvent(event);
    BOOL ok = write ? WriteFile(pipe, buffer, size, &bytes, &operation) :
                      ReadFile(pipe, buffer, size, &bytes, &operation);
    if (!ok && GetLastError() == ERROR_IO_PENDING)
        ok = wait_pipe(pipe, &operation, stop, 1000, &bytes);
    return ok && bytes == size;
}

BOOL starleap_app_control_wait(struct app_control *control, HANDLE stop, ocf_core_t core, GUID id)
{
    char serial[37], name[app_pipe_name_size];
    snprintf(serial, sizeof serial, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        (unsigned long)id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1],
        id.Data4[2], id.Data4[3], id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]);
    PSECURITY_DESCRIPTOR descriptor;
    if (!app_pipe_name(name, serial) ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;;GA;;;SY)(A;;GA;;;BA)",
            SDDL_REVISION_1, &descriptor, NULL))
        return FALSE;
    SECURITY_ATTRIBUTES security = {sizeof security, descriptor, FALSE};
    HANDLE pipe = CreateNamedPipeA(name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1,
        sizeof(struct app_warm_result), sizeof(struct app_warm_request), 1000, &security);
    LocalFree(descriptor);
    if (pipe == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Could not start the app profile endpoint: %lu\n", GetLastError());
        return FALSE;
    }
    HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!event) {
        CloseHandle(pipe);
        return FALSE;
    }
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        OVERLAPPED operation = {.hEvent = event};
        DWORD bytes;
        ResetEvent(event);
        if (!ConnectNamedPipe(pipe, &operation)) {
            DWORD status = GetLastError();
            if (status == ERROR_IO_PENDING) {
                if (!wait_pipe(pipe, &operation, stop, INFINITE, &bytes))
                    break;
            } else if (status != ERROR_PIPE_CONNECTED) {
                fprintf(stderr, "App profile endpoint connection failed: %lu\n", status);
                break;
            }
        }
        struct app_warm_request request;
        if (pipe_message(pipe, event, stop, FALSE, &request, sizeof request)) {
            struct app_warm_result result = {.error = ERROR_INVALID_DATA};
            if (install_plan(control, core, &request)) {
                result.error = 0;
                result.accepted = request.count;
                if (!request.background)
                    run_warm(control, core, stop, &request, &result);
            }
            BOOL delivered = pipe_message(pipe, event, stop, TRUE, &result, sizeof result);
            if (delivered) {
                /* CallNamedPipe closes its handle after consuming the reply. */
                BYTE extra;
                pipe_message(pipe, event, stop, FALSE, &extra, sizeof extra);
            }
            DisconnectNamedPipe(pipe);
            if (delivered && !result.error && request.background)
                run_warm(control, core, stop, &request, &result);
        } else {
            DisconnectNamedPipe(pipe);
        }
    }
    CloseHandle(event);
    CloseHandle(pipe);
    return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0;
}
