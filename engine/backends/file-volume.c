/* StarLeap Cache: disposable regular-file backend for OCF tests only. */
#include <ocf/ocf.h>
#include <winioctl.h>
#include "ctx.h"
#include "data.h"
#include "volume.h"
#include "source-io.h"
#ifdef STARLEAP_WINSPD_LAB
#include "persistent-pair.h"
#include "partition-source.h"
#endif

#define TEST_SIZE (200ULL * 1024 * 1024)
struct file_volume {
    HANDLE file;
    char path[MAX_PATH];
    CRITICAL_SECTION lock;
    bool sync_writes, source, raw, device_write_through;
    uint64_t bytes;
    BYTE *aligned;
    uintptr_t alignment_mask;
#ifdef STARLEAP_WINSPD_LAB
    LARGE_INTEGER profile_clock;
    uint64_t write_sequence, samples, write_ticks, flush_ticks;
#endif
};

#ifdef STARLEAP_REOPEN_TEST
bool starleap_reopen;
bool starleap_simulate_source_missing;

#ifndef STARLEAP_WINSPD_LAB
static int open_fixture(struct file_volume *v, bool source)
{
    if (source && starleap_simulate_source_missing)
        return -ENODEV;
    const char *name = source ? "source.slc-fixture" : "cache.slc-fixture";
    DWORD access = GENERIC_READ | GENERIC_WRITE;
    if (starleap_reopen && source)
        access = GENERIC_READ;
    v->file = CreateFileA(name, access, 0, NULL,
        starleap_reopen ? OPEN_EXISTING : CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (v->file == INVALID_HANDLE_VALUE)
        return -EIO;
    LARGE_INTEGER size = { .QuadPart = TEST_SIZE };
    BOOL ok;
    if (starleap_reopen) {
        BY_HANDLE_FILE_INFORMATION info;
        ok = GetFileInformationByHandle(v->file, &info) &&
             !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
             GetFileSizeEx(v->file, &size) && size.QuadPart == TEST_SIZE;
    } else {
        DWORD ignored;
        DeviceIoControl(v->file, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &ignored, NULL);
        ok = SetFilePointerEx(v->file, size, NULL, FILE_BEGIN) && SetEndOfFile(v->file);
    }
    if (!ok) {
        CloseHandle(v->file);
        return -EIO;
    }
    v->sync_writes = source;
    InitializeCriticalSection(&v->lock);
    return 0;
}
#endif
#endif

#ifdef STARLEAP_WINSPD_LAB
static int open_bound_volume(struct file_volume *v, bool source)
{
    /* WinSpd 1.0B1 can acknowledge a whole-disk flush without forwarding it.
     * Keep source writes synchronous to storage before acknowledging them. */
    v->source = source;
    v->raw = v->source && starleap_pair_mobile();
    v->sync_writes = v->source && !starleap_pair_readonly();
    v->bytes = starleap_pair_bytes(v->source);
    v->file = starleap_pair_volume(v->source);
    if (v->file == INVALID_HANDLE_VALUE)
        return -EIO;
    if (v->raw) {
        v->device_write_through = v->sync_writes && starleap_pair_device_write_through();
        if (v->sync_writes && GetEnvironmentVariableW(L"STARLEAP_PROFILE_IO", NULL, 0))
            QueryPerformanceFrequency(&v->profile_clock);
        if (v->sync_writes)
            fprintf(stderr, "SOURCE-DURABILITY %s\n", v->device_write_through ? "device-write-through" : "explicit-flush");
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        v->alignment_mask = info.dwAllocationGranularity - 1;
        v->aligned = VirtualAlloc(NULL, starleap_max_transfer, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!v->aligned) {
            CloseHandle(v->file);
            return -ENOMEM;
        }
    }
    InitializeCriticalSection(&v->lock);
    return 0;
}
#endif

static int file_open(ocf_volume_t volume, void *params)
{
    struct file_volume *v = ocf_volume_get_priv(volume);
    v->sync_writes = false;
    v->bytes = TEST_SIZE;
#ifdef STARLEAP_WINSPD_LAB
    return open_bound_volume(v, strcmp(ocf_uuid_to_str(ocf_volume_get_uuid(volume)), "core") == 0);
#elif defined(STARLEAP_REOPEN_TEST)
    return open_fixture(v, strcmp(ocf_uuid_to_str(ocf_volume_get_uuid(volume)), "core") == 0);
#else
    /* GetTempFileName creates a new unique empty file in the test working directory.
     * No caller-provided paths, raw devices, or existing user files are accepted. */
    if (!GetTempFileNameA(".", "slc", 0, v->path)) return -EIO;
    v->file = CreateFileA(v->path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (v->file == INVALID_HANDLE_VALUE) { DeleteFileA(v->path); return -EIO; }
    /* Sparse files keep the nominal test capacity without reserving it all. */
    DWORD ignored;
    DeviceIoControl(v->file, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &ignored, NULL);
    LARGE_INTEGER end = {.QuadPart = TEST_SIZE};
    if (!SetFilePointerEx(v->file, end, NULL, FILE_BEGIN) || !SetEndOfFile(v->file)) {
        fprintf(stderr, "Unable to size test file: Win32=%lu\n", (unsigned long)GetLastError());
        CloseHandle(v->file); return -EIO;
    }
    InitializeCriticalSection(&v->lock);
    return 0;
#endif
}
static void close_volume(struct file_volume *v)
{
#ifdef STARLEAP_WINSPD_LAB
    if (v->samples) {
        double tick = 1000000.0 / ((double)v->profile_clock.QuadPart * v->samples);
        fprintf(stderr, "PROFILE writes=%llu write_us=%.3f flush_us=%.3f\n",
            (unsigned long long)v->samples, v->write_ticks * tick, v->flush_ticks * tick);
    }
#endif
    CloseHandle(v->file);
    if (v->aligned) VirtualFree(v->aligned, 0, MEM_RELEASE);
    DeleteCriticalSection(&v->lock);
}
static void file_close(ocf_volume_t volume)
{
    close_volume(ocf_volume_get_priv(volume));
}

static int physical_io(struct file_volume *v, int dir, uint64_t addr, uint64_t bytes, void *buffer)
{
    int error = -EIO;
    if (addr <= v->bytes && bytes <= v->bytes - addr && bytes <= MAXDWORD &&
        (!v->raw || ((dir == OCF_READ || v->sync_writes) && bytes <= starleap_max_transfer))) {
        OVERLAPPED pos = { .Offset = (DWORD)addr, .OffsetHigh = (DWORD)(addr >> 32) };
        DWORD done = 0;
        void *data = v->raw && ((uintptr_t)buffer & v->alignment_mask) ? v->aligned : buffer;
        EnterCriticalSection(&v->lock);
#ifdef STARLEAP_WINSPD_LAB
        bool sample = dir == OCF_WRITE && v->profile_clock.QuadPart && !(++v->write_sequence & 31);
        LARGE_INTEGER begin, written, flushed;
        if (sample) QueryPerformanceCounter(&begin);
#endif
        if (data != buffer && dir == OCF_WRITE) memcpy(data, buffer, bytes);
        BOOL ok = dir == OCF_WRITE
            ? WriteFile(v->file, data, (DWORD)bytes, &done, &pos)
            : ReadFile(v->file, data, (DWORD)bytes, &done, &pos);
        if (data != buffer && dir == OCF_READ && ok && done == bytes)
            memcpy(buffer, data, done);
#ifdef STARLEAP_WINSPD_LAB
        if (sample) QueryPerformanceCounter(&written);
#endif
        if (ok && done == bytes &&
            (dir != OCF_WRITE || !v->sync_writes || v->device_write_through || FlushFileBuffers(v->file)))
            error = 0;
#ifdef STARLEAP_WINSPD_LAB
        if (sample && !error) {
            QueryPerformanceCounter(&flushed);
            ++v->samples;
            v->write_ticks += written.QuadPart - begin.QuadPart;
            v->flush_ticks += flushed.QuadPart - written.QuadPart;
        }
#endif
        LeaveCriticalSection(&v->lock);
    }
#ifdef STARLEAP_WINSPD_LAB
    if (error) starleap_pair_io_error(v->source, dir == OCF_WRITE);
#endif
    return error;
}

static int transfer_file(struct file_volume *v, int dir, uint64_t addr, uint64_t bytes, void *buffer)
{
#ifdef STARLEAP_WINSPD_LAB
    uint64_t span = v->source ? starleap_partition_length() : 0;
    if (span) {
        if (addr>v->bytes || bytes>v->bytes-addr || bytes>starleap_max_transfer) return -EINVAL;
        const uint64_t end=SL_VIEW_GAP+span;
        if (dir==OCF_WRITE && (addr<SL_VIEW_GAP || addr>end || bytes>end-addr)) return -EROFS;
        BYTE *cursor=buffer;
        while (bytes) {
            uint64_t take=bytes;
            if (addr<SL_VIEW_GAP || addr>=end) {
                if (addr<SL_VIEW_GAP && take>SL_VIEW_GAP-addr) take=SL_VIEW_GAP-addr;
                partition_view_read(addr,(unsigned)take,cursor);
            } else {
                if (take>end-addr) take=end-addr;
                int error=physical_io(v,dir,addr-SL_VIEW_GAP,take,cursor);
                if (error) return error;
            }
            addr+=take; cursor+=take; bytes-=take;
        }
        return 0;
    }
#endif
    return physical_io(v,dir,addr,bytes,buffer);
}

#ifdef STARLEAP_WINSPD_LAB
struct file_volume *starleap_source_open(void)
{
    struct file_volume *source = calloc(1, sizeof *source);
    if (source && open_bound_volume(source, true)) {
        free(source);
        return NULL;
    }
    return source;
}

int starleap_source_io(struct file_volume *source, bool write, uint64_t offset, unsigned size, void *buffer)
{
    if (write && starleap_pair_readonly()) return -EROFS;
    return transfer_file(source, write ? OCF_WRITE : OCF_READ, offset, size, buffer);
}

void starleap_source_close(struct file_volume *source)
{
    close_volume(source);
    free(source);
}
#endif

static void file_io(ocf_volume_t volume, ocf_forward_token_t token,
        int dir, uint64_t addr, uint64_t bytes, uint64_t offset)
{
    struct file_volume *v = ocf_volume_get_priv(volume);
    struct volume_data *data = ocf_forward_get_data(token);
    int error = transfer_file(v, dir, addr, bytes, (char *)data->ptr + offset);
#ifdef STARLEAP_WINSPD_LAB
    if (dir == OCF_READ && v->source)
        data->read_from_source = 1;
#endif
    ocf_forward_end(token, error);
}
static void file_flush(ocf_volume_t volume, ocf_forward_token_t token)
{
    struct file_volume *v = ocf_volume_get_priv(volume);
    EnterCriticalSection(&v->lock);
    BOOL ok = (v->raw && !v->sync_writes) || FlushFileBuffers(v->file);
    LeaveCriticalSection(&v->lock);
#ifdef STARLEAP_WINSPD_LAB
    if (!ok) starleap_pair_io_error(v->source, true);
#endif
    ocf_forward_end(token, ok ? 0 : -EIO);
}
static void file_discard(ocf_volume_t volume, ocf_forward_token_t token,
        uint64_t addr, uint64_t bytes)
{
    /* Regular-file backend does not advertise successful discard. */
    ocf_forward_end(token, -ENOTSUP);
}
static unsigned file_max_io(ocf_volume_t volume) { return starleap_max_transfer; }
static uint64_t file_length(ocf_volume_t volume)
{
    struct file_volume *v = ocf_volume_get_priv(volume);
    return v->bytes;
}
static const struct ocf_volume_properties props = {
    .name = "StarLeap disposable file", .volume_priv_size = sizeof(struct file_volume),
    .ops = {.open=file_open, .close=file_close, .forward_io=file_io,
        .forward_flush=file_flush, .forward_discard=file_discard,
        .get_max_io_size=file_max_io, .get_length=file_length}
};
int volume_init(ocf_ctx_t ctx) { return ocf_ctx_register_volume_type(ctx, VOL_TYPE, &props); }
void volume_cleanup(ocf_ctx_t ctx) { ocf_ctx_unregister_volume_type(ctx, VOL_TYPE); }
