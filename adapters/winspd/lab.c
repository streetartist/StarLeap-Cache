/* File-only WinSpd/OCF integration probe. No external backing paths. */
#include <ocf/ocf.h>
#include <rpc.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#include <winspd/winspd.h>
#pragma GCC diagnostic pop
#include "data.h"
#include "persistent-pair.h"
#include "app-control.h"
#include "app-io-flag.h"
#include "ram-cache.h"
#include "source-io.h"
#include "partition-source.h"
#include "kernel-l1.h"
#include "cache-capacity.h"

_Static_assert(sizeof(SPD_STORAGE_UNIT_PARAMS) == 128, "WinSpd x64 ABI");
_Static_assert(sizeof(SPD_STORAGE_UNIT_STATUS) == 32, "WinSpd x64 status ABI");

static const wchar_t stop_name[] = L"Local\\StarLeapWinSpdOcfLabStop";

int starleap_submit_io(ocf_core_t core, struct volume_data *data,
        uint64_t addr, uint64_t len, int dir, uint32_t io_class, uint64_t flags,
        void *completion_context, ocf_end_io_t cmpl);

struct bridge {
    ocf_core_t core;
#ifndef STARLEAP_PRODUCT
    volatile LONG reads_to_log;
#endif
    struct app_control apps;
    struct ram_cache ram;
    struct kernel_l1 kernel;
    struct file_volume *source;
    SRWLOCK io_lock;
    HANDLE stop, targeted, owner;
    bool profile_requests;
    LONG64 profile_sequence, profile_hits, profile_total, profile_copy, profile_checks;
    LARGE_INTEGER profile_clock;
    volatile LONG64 l2_hits, source_reads, writes, failed;
    volatile LONG64 l1_bytes, l2_bytes, source_bytes_read, write_bytes;
};

/* WinSpd allocates one buffer per dispatcher. Its completion event belongs to
 * that worker only and remains live until the final callback has returned. */
struct transfer_buffer {
    BYTE data[starleap_max_transfer];
    HANDLE completed;
};

static void *alloc_transfer_buffer(size_t bytes)
{
    if (bytes != starleap_max_transfer) return NULL;
    struct transfer_buffer *buf = VirtualAlloc(NULL, sizeof *buf, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    /* This is the sole foreground storage dispatcher. Keep background training
     * at its ordinary priority when the guest is busy launching applications. */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (buf && !(buf->completed = CreateEventW(NULL, FALSE, FALSE, NULL))) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return NULL;
    }
    return buf;
}

static void free_transfer_buffer(void *data)
{
    struct transfer_buffer *buf = data;
    if (buf) {
        CloseHandle(buf->completed);
        VirtualFree(buf, 0, MEM_RELEASE);
    }
}

struct lab_io_completion {
    HANDLE event;
    int error;
};

static void complete(ocf_io_t io, void *one, void *two, int error)
{
    struct lab_io_completion *c = one;
    c->error = error;
    ocf_io_put(io);
    SetEvent(c->event);
}

int starleap_lab_io(ocf_core_t core, void *buffer, uint64_t offset, uint32_t length,
        int direction, uint32_t io_class, uint64_t flags, int *source_read, HANDLE event)
{
    struct volume_data data = {.ptr = buffer};
    struct lab_io_completion completion = {.event = event};
    int error = starleap_submit_io(core, &data, offset, length, direction, io_class,
        flags, &completion, complete);
    if (error)
        return error;
    if (WaitForSingleObject(event, INFINITE) != WAIT_OBJECT_0)
        abort(); /* An outstanding OCF request still owns data and buffer. */
    if (source_read)
        *source_read = data.read_from_source;
    return completion.error;
}

static int warm_ram(void *context, uint64_t offset)
{
    struct bridge *b = context;
    if (b->kernel.control) return kernel_l1_warm(&b->kernel, offset) ? 0 : -EIO;
    BYTE page[starleap_block_size];
    AcquireSRWLockShared(&b->io_lock);
    int error = starleap_pair_online() ? starleap_source_io(b->source, false, offset, sizeof page, page) : -ENODEV;
    if (!error && starleap_pair_online()) ram_fill(&b->ram, offset, sizeof page, page);
    else { error = -EIO; SetEvent(b->stop); }
    ReleaseSRWLockShared(&b->io_lock);
    return error;
}

static BOOLEAN transfer(SPD_STORAGE_UNIT *unit, void *buffer, UINT64 lba,
        UINT32 blocks, SPD_STORAGE_UNIT_STATUS *status, int direction)
{
    const uint64_t capacity = unit->StorageUnitParams.BlockCount;
    const unsigned sector_size = unit->StorageUnitParams.BlockLength;
    if (lba > capacity || blocks > capacity - lba || blocks > starleap_max_transfer / sector_size) {
        SpdStorageUnitStatusSetSense(status, SCSI_SENSE_ILLEGAL_REQUEST, SCSI_ADSENSE_ILLEGAL_BLOCK, NULL);
        return TRUE;
    }
    if (!blocks)
        return TRUE;
    struct bridge *b = unit->UserContext;
    bool sample = b->profile_requests && direction == OCF_READ && blocks * sector_size == 4096 &&
        !(InterlockedIncrement64(&b->profile_sequence) & 63);
    LARGE_INTEGER begin, copy_begin, copy_end, check_begin, check_end, end;
    if (sample) QueryPerformanceCounter(&begin);
    bool owner_gone = b->owner && WaitForSingleObject(b->owner, 0) != WAIT_TIMEOUT;
    if (owner_gone) starleap_pair_io_error(false, false);
    if (owner_gone || starleap_pair_lost()) {
        SetEvent(b->stop);
        SpdStorageUnitStatusSetSense(status, SCSI_SENSE_NOT_READY, 0x3a, NULL);
        return TRUE;
    }
    if (direction == OCF_WRITE && starleap_pair_readonly()) {
        SpdStorageUnitStatusSetSense(status, SCSI_SENSE_DATA_PROTECT, 0x27, NULL);
        return TRUE;
    }
    const uint64_t byte_address = lba * sector_size;
    const uint32_t bytes = blocks * sector_size;
    uint64_t volume_bytes=starleap_partition_length();
    if (direction==OCF_WRITE && volume_bytes &&
        (byte_address<SL_VIEW_GAP || byte_address-SL_VIEW_GAP>volume_bytes || bytes>volume_bytes-(byte_address-SL_VIEW_GAP))) {
        SpdStorageUnitStatusSetSense(status,SCSI_SENSE_DATA_PROTECT,0x27,NULL);
        return TRUE;
    }
#ifndef STARLEAP_PRODUCT
    bool probe = direction == OCF_READ &&
        (byte_address == 198ULL * 1024 * 1024 || byte_address == 196ULL * 1024 * 1024) &&
        blocks * sector_size == 4096;
#endif
    InterlockedIncrement(&b->apps.foreground);
    uint32_t io_class = 0;
    int source_read = 0, error = 0;
    bool write = direction == OCF_WRITE;
    /* Readers may overlap, including promotions. A write excludes both until
     * invalidation and the durable source write have finished. */
    if (write) AcquireSRWLockExclusive(&b->io_lock);
    else AcquireSRWLockShared(&b->io_lock);
    if (write ? !starleap_pair_online() : starleap_pair_lost()) error = -ENODEV;
    bool fenced = false;
    if (write && !error && b->kernel.control) {
        fenced = kernel_l1_write(&b->kernel, true, byte_address, bytes);
        if (!fenced) error = -EIO;
    }
    if (sample) QueryPerformanceCounter(&copy_begin);
    bool l1 = !error && !write && ram_read(&b->ram, byte_address, bytes, buffer);
    if (sample) QueryPerformanceCounter(&copy_end);
    if (!error && !l1) {
        if (direction == OCF_WRITE) ram_invalidate(&b->ram, byte_address, bytes);
        if (b->source) {
            source_read = direction == OCF_READ;
            error = starleap_source_io(b->source, !source_read, byte_address, bytes, buffer);
            if (!error && source_read) ram_fill(&b->ram, byte_address, bytes, buffer);
        } else {
            if (!write) io_class = starleap_app_class(&b->apps, byte_address, bytes);
            error = starleap_lab_io(b->core, buffer, byte_address, bytes, direction, io_class,
                io_class ? STARLEAP_IO_APP_CLASS : 0, &source_read, ((struct transfer_buffer *)buffer)->completed);
            if (!error && !write && !source_read) ram_fill(&b->ram, byte_address, bytes, buffer);
        }
    }
    /* A cached read still proves the original is present before publishing
     * data, even when device notifications are delayed or unavailable. */
    if (sample) QueryPerformanceCounter(&check_begin);
    bool served_from_cache = !write && !source_read && !error;
    owner_gone = b->owner && WaitForSingleObject(b->owner, 0) != WAIT_TIMEOUT;
    if (owner_gone) starleap_pair_io_error(false, false);
    if (owner_gone || !(served_from_cache ? starleap_pair_cached_read_online() : starleap_pair_online())) {
        SetEvent(b->stop);
        error = -ENODEV;
    }
    if (sample) QueryPerformanceCounter(&check_end);
    if (write) {
        if (error) starleap_pair_io_error(true, true);
        if (fenced && !kernel_l1_write(&b->kernel, false, 0, 0)) {
            starleap_pair_io_error(true, true);
            error = -EIO;
        }
        ReleaseSRWLockExclusive(&b->io_lock);
    } else ReleaseSRWLockShared(&b->io_lock);
    if (error) {
        InterlockedIncrement64(&b->failed);
    }
    else if (direction == OCF_WRITE) {
        InterlockedIncrement64(&b->writes);
        InterlockedAdd64(&b->write_bytes, bytes);
    }
    else if (source_read) {
        InterlockedIncrement64(&b->source_reads);
        InterlockedAdd64(&b->source_bytes_read, bytes);
    }
    else if (!l1) {
        InterlockedIncrement64(&b->l2_hits);
        InterlockedAdd64(&b->l2_bytes, bytes);
    }
    else InterlockedAdd64(&b->l1_bytes, bytes);
    InterlockedExchange64(&b->apps.last_foreground, GetTickCount64());
    InterlockedDecrement(&b->apps.foreground);
    if (sample && l1 && !error) {
        QueryPerformanceCounter(&end);
        InterlockedIncrement64(&b->profile_hits);
        InterlockedAdd64(&b->profile_copy, copy_end.QuadPart - copy_begin.QuadPart);
        InterlockedAdd64(&b->profile_checks, check_end.QuadPart - check_begin.QuadPart);
        InterlockedAdd64(&b->profile_total, end.QuadPart - begin.QuadPart);
    }
    if (error)
        SpdStorageUnitStatusSetSense(status, SCSI_SENSE_MEDIUM_ERROR,
            direction == OCF_READ ? SCSI_ADSENSE_UNRECOVERED_ERROR : SCSI_ADSENSE_WRITE_ERROR, NULL);
#ifndef STARLEAP_PRODUCT
    if (!error && probe)
        printf("LAB-%s-READ hit=%d\n", byte_address == 198ULL * 1024 * 1024 ? "TAIL" : "NHIT",
            !source_read);
    if (!error && probe) {
        printf("TIER offset=%" PRIu64 " from=%s\n", byte_address, l1 ? "L1" : source_read ? "source" : "L2");
        fflush(stdout);
    }
    if (!error && direction == OCF_READ && InterlockedCompareExchange(&b->reads_to_log,0,0) > 0 &&
            InterlockedDecrement(&b->reads_to_log) >= 0) {
        printf("LAB-READ offset=%" PRIu64 " bytes=%u hit=%d class=%u\n", byte_address,
            bytes, !source_read, io_class);
        fflush(stdout);
    }
#endif
    return TRUE;
}

static BOOLEAN read_blocks(SPD_STORAGE_UNIT *unit, void *buffer, UINT64 lba,
        UINT32 blocks, BOOLEAN fua, SPD_STORAGE_UNIT_STATUS *status)
{
    (void)fua;
    return transfer(unit, buffer, lba, blocks, status, OCF_READ);
}

static BOOLEAN write_blocks(SPD_STORAGE_UNIT *unit, void *buffer, UINT64 lba,
        UINT32 blocks, BOOLEAN fua, SPD_STORAGE_UNIT_STATUS *status)
{
    (void)fua;
    return transfer(unit, buffer, lba, blocks, status, OCF_WRITE);
}

static const SPD_STORAGE_UNIT_INTERFACE operations = {
    .Read = read_blocks,
    .Write = write_blocks,
};

static void stop_for_pid(wchar_t *name, size_t count, DWORD pid)
{
    swprintf(name, count, L"Local\\StarLeap-Stop-%lu", pid);
}

int starleap_stop(DWORD pid)
{
    wchar_t name[64];
    stop_for_pid(name, _countof(name), pid);
    HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, pid ? name : stop_name);
    if (!stop)
        return EXIT_FAILURE;
    BOOL ok = SetEvent(stop);
    CloseHandle(stop);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static void statistics(struct bridge *b)
{
    struct ocf_stats_usage usage = {0};
    struct ocf_stats_requests requests = {0};
    struct ocf_stats_errors errors = {0};
    struct ocf_stats_blocks blocks = {0};
    if (b->core && ocf_stats_collect_core(b->core, &usage, &requests, &blocks, &errors)) return;
    ocf_cache_t cache = b->core ? ocf_core_get_cache(b->core) : NULL;
    unsigned occupied[app_class_count] = {0}, quota[app_class_count] = {0}, prio[app_class_count] = {0};
    for (unsigned i = 0; cache && i < app_class_count; ++i) {
        struct ocf_io_class_info info;
        if (!ocf_cache_io_class_get_info(cache, i+1, &info)) {
            occupied[i] = info.curr_size;
            quota[i] = info.max_size;
            prio[i] = info.priority;
        }
    }
    AcquireSRWLockShared(&b->ram.lock);
    uint64_t used = b->ram.used * 4096ULL, hits = b->ram.hits, misses = b->ram.misses;
    ReleaseSRWLockShared(&b->ram.lock);
    if (b->kernel.stats.capacity) {
        kernel_l1_stats(&b->kernel);
        used = b->kernel.stats.used; hits = b->kernel.stats.hits; misses = b->kernel.stats.misses;
    }
    printf("STATS {\"l1_used\":%" PRIu64 ",\"l1_hits\":%" PRIu64 ",\"l1_misses\":%" PRIu64
        ",\"l2_hits\":%lld,\"source_reads\":%lld,\"writes\":%lld,\"failed\":%lld,"
        "\"l2_used\":%" PRIu64 ",\"l2_capacity\":%" PRIu64 ",\"ocf_reads\":%" PRIu64
        ",\"prefetch\":%" PRIu64 ",\"errors\":%" PRIu64 ",\"classes\":[%u,%u,%u,%u],"
        "\"quotas\":[%u,%u,%u,%u],\"priorities\":[%u,%u,%u,%u],"
        "\"l1_bytes\":%lld,\"l2_bytes\":%lld,\"source_bytes_read\":%lld,\"write_bytes\":%lld,"
        "\"ocf_cache_written\":%" PRIu64 "}\n",
        used,hits,misses,InterlockedCompareExchange64(&b->l2_hits,0,0),
        InterlockedCompareExchange64(&b->source_reads,0,0),InterlockedCompareExchange64(&b->writes,0,0),
        InterlockedCompareExchange64(&b->failed,0,0),usage.occupancy.value * (uint64_t)4096,
        cache ? (uint64_t)ocf_cache_get_line_count(cache) * ocf_cache_get_line_size(cache) : UINT64_C(0),
        requests.rd_total.value, requests.prefetch[ocf_pf_readahead].value, errors.total.value,
        occupied[0],occupied[1],occupied[2],occupied[3],quota[0],quota[1],quota[2],quota[3],
        prio[0],prio[1],prio[2],prio[3],b->kernel.stats.capacity ? (LONG64)b->kernel.stats.hit_bytes : InterlockedCompareExchange64(&b->l1_bytes,0,0),
        InterlockedCompareExchange64(&b->l2_bytes,0,0),InterlockedCompareExchange64(&b->source_bytes_read,0,0),
        InterlockedCompareExchange64(&b->write_bytes,0,0), blocks.cache_volume_wr.value*(uint64_t)4096);
    fflush(stdout);
}

static DWORD WINAPI monitor(void *arg)
{
    struct bridge *b = arg;
    HANDLE events[] = {b->stop, b->targeted, b->owner};
    for (;;) {
        DWORD w = WaitForMultipleObjects(b->owner?3:2, events, FALSE, 750);
        if (w==WAIT_OBJECT_0+2) {
            starleap_pair_io_error(false,false);
            puts("OWNER-LOST");
            break;
        }
        if (w != WAIT_TIMEOUT) break;
        if (!starleap_pair_online()) break;
        statistics(b);
    }
    SetEvent(b->stop);
    return 0;
}

static bool attach_kernel_l1(struct bridge *b, GUID guid, uint64_t ram_mib)
{
    DWORD number = 0;
    HANDLE control = kernel_l1_find(guid, &number);
    /* No source write can cross the instant the kernel starts admitting lines.
     * Enumeration and normal disk I/O run outside this lock. */
    AcquireSRWLockExclusive(&b->io_lock);
    bool bound = kernel_l1_bind(&b->kernel, control, ram_mib * SL_MIB, b->stop, b->owner);
    bool ok = bound || ram_init(&b->ram, ram_mib);
    ReleaseSRWLockExclusive(&b->io_lock);
    if (bound) kernel_l1_open_warmer(&b->kernel, number);
    else if (control != INVALID_HANDLE_VALUE) CloseHandle(control);
    fprintf(stderr, "L1-BACKEND %s\n", bound ? "kernel" : "user-fallback");
    return ok;
}

int starleap_serve(ocf_core_t core, uint64_t ram_mib, HANDLE owner)
{
    HMODULE dll = NULL;
    SPD_STORAGE_UNIT *unit = NULL;
    int result = EXIT_FAILURE;
    if (owner && WaitForSingleObject(owner,0)!=WAIT_TIMEOUT) return result;
    struct bridge b = { .core = core, .owner=owner };
    b.profile_requests = GetEnvironmentVariableW(L"STARLEAP_PROFILE_IO", NULL, 0) > 0 &&
        QueryPerformanceFrequency(&b.profile_clock);
    InitializeSRWLock(&b.apps.lock);
    InitializeSRWLock(&b.io_lock);
#ifndef STARLEAP_PRODUCT
    if (getenv("STARLEAP_LAB_LOG_READS"))
        b.reads_to_log = 10000;
#endif
    HANDLE stop = CreateEventW(NULL, TRUE, FALSE, stop_name);
    if (!stop)
        return result;
    if (GetLastError() == ERROR_ALREADY_EXISTS)
        goto out;
    b.stop = stop;
    wchar_t target[64];
    stop_for_pid(target, _countof(target), GetCurrentProcessId());
    b.targeted = CreateEventW(NULL, TRUE, FALSE, target);
    if (!b.targeted) goto out;
    bool try_kernel = ram_mib && kernel_l1_available();
    if (ram_mib > sl_ram_mib(sl_available_memory()) || !ram_init(&b.ram, try_kernel ? 0 : ram_mib)) {
        fputs("CAPACITY-RAM\n", stderr);
        goto out;
    }
    if (!core) {
        b.source = starleap_source_open();
        if (!b.source) goto out;
        b.apps.ram_bytes = ram_mib * UINT64_C(1048576);
        b.apps.warm_ram = ram_mib ? warm_ram : NULL;
        b.apps.warm_context = &b;
    }
    wchar_t installed[32768], dll_path[32768];
    DWORD path_bytes = sizeof installed;
    LONG path_status = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WinSpd", L"InstallDir",
            RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, installed, &path_bytes);
    const wchar_t *suffix = L"sys\\winspd-x64.dll";
    if (path_status != ERROR_SUCCESS) {
        path_bytes = sizeof installed;
        path_status = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
                L"ProgramFilesDir (x86)", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, installed, &path_bytes);
        suffix = L"WinSpd\\sys\\winspd-x64.dll";
    }
    if (path_status != ERROR_SUCCESS || !*installed) goto out;
    const wchar_t *separator = installed[wcslen(installed) - 1] == L'\\' ? L"" : L"\\";
    if (swprintf(dll_path, _countof(dll_path), L"%ls%ls%ls", installed, separator, suffix) < 0)
        goto out;
    dll = LoadLibraryExW(dll_path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) {
        fprintf(stderr, "Cannot load installed WinSpd DLL, Win32=%lu\n", (unsigned long)GetLastError());
        goto out;
    }
    __typeof__(&SpdStorageUnitCreate) create = (__typeof__(create))GetProcAddress(dll, "SpdStorageUnitCreate");
    __typeof__(&SpdStorageUnitDelete) destroy = (__typeof__(destroy))GetProcAddress(dll, "SpdStorageUnitDelete");
    __typeof__(&SpdStorageUnitStartDispatcher) start = (__typeof__(start))GetProcAddress(dll, "SpdStorageUnitStartDispatcher");
    __typeof__(&SpdStorageUnitShutdown) shutdown = (__typeof__(shutdown))GetProcAddress(dll, "SpdStorageUnitShutdown");
    __typeof__(&SpdStorageUnitWaitDispatcher) wait = (__typeof__(wait))GetProcAddress(dll, "SpdStorageUnitWaitDispatcher");
    if (!create || !destroy || !start || !shutdown || !wait)
        goto out;
    SPD_STORAGE_UNIT_PARAMS params = {0};
    params.Guid = starleap_pair_guid();
    params.BlockLength = starleap_pair_sector();
    params.BlockCount = starleap_pair_bytes(true) / params.BlockLength;
    params.WriteProtected = starleap_pair_readonly();
    params.MaxTransferLength = starleap_max_transfer;
#ifdef STARLEAP_PRODUCT
    memcpy(params.ProductId, "StarLeap Cache", sizeof("StarLeap Cache") - 1);
#else
    memcpy(params.ProductId, "StarLeapOCF", sizeof("StarLeapOCF") - 1);
#endif
    memcpy(params.ProductRevisionLevel, "0.1", sizeof("0.1") - 1);
    /* CacheSupported and UnmapSupported stay off. Every source write is durable
     * before completion; the OCF store holds only disposable read copies. */
    DWORD error = create(NULL, &params, &operations, &unit);
    if (error) {
        fprintf(stderr, "WinSpd storage creation failed: %lu\n", (unsigned long)error);
        goto out;
    }
    unit->UserContext = &b;
    SpdStorageUnitSetBufferAllocator(unit, alloc_transfer_buffer, free_transfer_buffer);
    error = start(unit, 1);
    if (!error) {
        GUID g = params.Guid;
        if (try_kernel && !attach_kernel_l1(&b, g, ram_mib)) {
            fputs("CAPACITY-RAM\n", stderr);
            shutdown(unit); wait(unit); destroy(unit);
            goto out;
        }
        if (!try_kernel && b.profile_requests) fputs("L1-BACKEND user\n", stderr);
        fflush(stderr);
        printf("DEVICE {\"guid\":\"%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x\","
            "\"source_bytes\":%" PRIu64 ",\"cache_bytes\":%" PRIu64 ",\"ram_mib\":%" PRIu64 ",\"line_bytes\":%u,"
            "\"sector\":%u,\"mobile\":%u,\"readonly\":%u,\"l1_backend\":\"%s\"}\n",g.Data1,g.Data2,g.Data3,g.Data4[0],g.Data4[1],
            g.Data4[2],g.Data4[3],g.Data4[4],g.Data4[5],g.Data4[6],g.Data4[7],
            starleap_pair_bytes(true),starleap_pair_bytes(false),ram_mib,core ? (unsigned)ocf_cache_get_line_size(ocf_core_get_cache(core)) : ram_mib ? 4096u : 0u,params.BlockLength,starleap_pair_mobile(),starleap_pair_readonly(),
            b.kernel.control ? "kernel" : ram_mib ? "user" : "off");
        puts("READY: StarLeapOCF disk with synchronous source writes.");
        fflush(stdout);
        HANDLE thread = CreateThread(NULL, 0, monitor, &b, 0, NULL);
        BOOL stopped = thread && (core || ram_mib ? starleap_app_control_wait(&b.apps, stop, core, params.Guid) :
            WaitForSingleObject(stop, INFINITE) == WAIT_OBJECT_0);
        SetEvent(stop);
        if (thread) {
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
        }
        AcquireSRWLockExclusive(&b.io_lock);
        kernel_l1_stats(&b.kernel);
        struct kernel_l1 retired = b.kernel;
        b.kernel.control = NULL;
        ReleaseSRWLockExclusive(&b.io_lock);
        kernel_l1_close(&retired);
        shutdown(unit);
        wait(unit);
        statistics(&b);
        if (b.profile_requests && b.profile_hits) {
            double tick = 1000000.0 / ((double)b.profile_clock.QuadPart * b.profile_hits);
            printf("PROFILE hot4k_samples=%lld callback_us=%.3f l1_us=%.3f validation_us=%.3f\n",
                b.profile_hits, b.profile_total * tick, b.profile_copy * tick, b.profile_checks * tick);
        }
        if (!starleap_pair_online()) puts("SOURCE-LOST waiting for reconnection and user confirmation.");
        struct ocf_stats_requests stats;
        struct ocf_stats_blocks blocks;
        if (!core) result = stopped ? EXIT_SUCCESS : EXIT_FAILURE;
        else if (!ocf_stats_collect_core(core, NULL, &stats, &blocks, NULL)) {
            printf("OCF read requests=%" PRIu64 ", cache hits=%" PRIu64 "\n",
                   stats.rd_total.value, stats.rd_hits.value);
            printf("OCF-READAHEAD requests=%" PRIu64 " source_4k=%" PRIu64 " cache_4k=%" PRIu64 "\n",
                stats.prefetch[ocf_pf_readahead].value, blocks.prefetch_core_rd[ocf_pf_readahead].value,
                blocks.prefetch_cache_wr[ocf_pf_readahead].value);
            result = stopped ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    } else {
        fprintf(stderr, "WinSpd dispatcher start failed: %lu\n", (unsigned long)error);
    }
    destroy(unit);
out:
    if (b.source) starleap_source_close(b.source);
    ram_destroy(&b.ram);
    if (b.targeted) CloseHandle(b.targeted);
    if (dll) FreeLibrary(dll);
    CloseHandle(stop);
    return result;
}
