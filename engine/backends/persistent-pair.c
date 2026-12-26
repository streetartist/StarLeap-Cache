/* The session marker and OCF storage live on the cache disk. A cold rebuild
 * gets a new cache file. The existing source and old generation are preserved. */
#include "persistent-pair.h"
#include "mobile-disk.h"
#include "partition-source.h"
#include "../policy/cache-capacity.h"
#include <winioctl.h>
#include <cfgmgr32.h>
#include <rpc.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define MIB (1024ULL * 1024)
#define NO_L2_FLAG 0x80000000u
static const wchar_t source_path[] = L"source.slc-fixture", state_path[] = L"pair.slc-state";
static const wchar_t pending_path[] = L"pair.slc-active";
static wchar_t cache_path[64];
static HANDLE files[] = {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
static HANDLE pending = INVALID_HANDLE_VALUE;
static volatile LONG lost, tainted;
static SRWLOCK presence_lock = SRWLOCK_INIT;
static volatile LONG64 checks_started;
static bool source_writable, device_write_through, has_media_count;
static DWORD media_count;
static HCMNOTIFICATION notification;
static HCMNOTIFICATION parent_notification;
static HANDLE parent_disk = INVALID_HANDLE_VALUE;
static DWORD source_number;
static HANDLE source_lost_event;
static wchar_t physical_name[40], object_name[256];

static void mark_lost(void)
{
    InterlockedExchange(&lost, 1);
    if (source_lost_event) SetEvent(source_lost_event);
}

static DWORD CALLBACK media_event(HCMNOTIFICATION handle, void *context, CM_NOTIFY_ACTION action,
    PCM_NOTIFY_EVENT_DATA data, DWORD size)
{
    if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVE || action == CM_NOTIFY_ACTION_DEVICEREMOVEPENDING ||
        action == CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE) mark_lost();
    return ERROR_SUCCESS;
}

static void watch_fixed_partition(DWORD number)
{
    if (!notification) return;
    wchar_t path[48];
    swprintf(path, _countof(path), L"\\\\.\\PhysicalDrive%lu", number);
    HANDLE parent = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (parent == INVALID_HANDLE_VALUE) return;
    STORAGE_PROPERTY_QUERY q = { .PropertyId = StorageDeviceProperty };
    union { STORAGE_DEVICE_DESCRIPTOR descriptor; BYTE bytes[4096]; } info;
    STORAGE_HOTPLUG_INFO hotplug = {0};
    STORAGE_DEVICE_NUMBER id;
    DWORD bytes;
    CM_NOTIFY_FILTER filter = { .cbSize = sizeof filter, .FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE };
    filter.u.DeviceHandle.hTarget = parent;
    if (DeviceIoControl(parent, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &id, sizeof id, &bytes, NULL) &&
        bytes >= sizeof id && id.DeviceNumber == number &&
        DeviceIoControl(parent, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &info, sizeof info, &bytes, NULL) &&
        bytes >= sizeof info.descriptor && !info.descriptor.RemovableMedia &&
        DeviceIoControl(parent, IOCTL_STORAGE_GET_HOTPLUG_INFO, NULL, 0, &hotplug, sizeof hotplug, &bytes, NULL) &&
        bytes >= sizeof hotplug && !hotplug.MediaRemovable &&
        CM_Register_Notification(&filter, NULL, media_event, &parent_notification) == CR_SUCCESS) {
        parent_disk = parent;
    } else CloseHandle(parent);
}

struct file_stamp { DWORD volume, index_high, index_low; FILETIME changed; };
struct legacy_state { DWORD magic; GUID disk; struct file_stamp source, cache; };
static struct pair_state {
    struct legacy_state pair;
    DWORD generation;
    uint64_t cache_bytes;
    struct mobile_id mobile;
    struct partition_id volume;
} state;

static bool regular(HANDLE file, BY_HANDLE_FILE_INFORMATION *info)
{
    return GetFileInformationByHandle(file, info) && info->nNumberOfLinks == 1 &&
        !(info->dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

static bool stamp(HANDLE file, uint64_t bytes, struct file_stamp *result)
{
    BY_HANDLE_FILE_INFORMATION info;
    LARGE_INTEGER size;
    if (!regular(file, &info) || !GetFileSizeEx(file, &size) || size.QuadPart != bytes) return false;
    *result = (struct file_stamp){info.dwVolumeSerialNumber, info.nFileIndexHigh,
        info.nFileIndexLow, info.ftLastWriteTime};
    return true;
}

static bool same_file(const struct file_stamp *a, const struct file_stamp *b)
{
    return a->volume == b->volume && a->index_high == b->index_high && a->index_low == b->index_low;
}

static bool same_stamp(const struct file_stamp *a, const struct file_stamp *b)
{
    return same_file(a,b) && CompareFileTime(&a->changed, &b->changed) == 0;
}

static bool write_state(void)
{
    wchar_t tmp[MAX_PATH];
    if (!GetTempFileNameW(L".", L"slm", 0, tmp)) return false;
    HANDLE file = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD bytes;
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok = file != INVALID_HANDLE_VALUE && regular(file, &info) &&
        WriteFile(file, &state, sizeof state, &bytes, NULL) && bytes == sizeof state && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (ok) ok = MoveFileExW(tmp, state_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    return !!ok;
}

static bool read_state(void)
{
    HANDLE file = CreateFileW(state_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    BY_HANDLE_FILE_INFORMATION info;
    DWORD bytes;
    memset(&state, 0, sizeof state);
    BOOL ok = regular(file, &info) && GetFileSizeEx(file, &size) &&
        (size.QuadPart == sizeof state || size.QuadPart == offsetof(struct pair_state,volume) || size.QuadPart == sizeof state.pair) &&
        ReadFile(file, &state, sizeof state, &bytes, NULL) && bytes == size.QuadPart;
    CloseHandle(file);
    if (!ok) return false;
    if (bytes == sizeof state.pair && state.pair.magic == 0x31504c53) {
        state.pair.magic = 0x32504c53;
        state.cache_bytes = 200 * MIB;
        return true;
    }
    DWORD format = state.pair.magic & ~NO_L2_FLAG;
    return (bytes == sizeof state || bytes == offsetof(struct pair_state,volume)) &&
        (format == 0x32504c53 || format == 0x33504c53) &&
        (!state.volume.bytes || (state.mobile.bytes && state.volume.bytes<=INT64_MAX-2*SL_VIEW_GAP &&
        state.volume.offset<=state.mobile.bytes && state.volume.bytes<=state.mobile.bytes-state.volume.offset)) &&
        ((state.pair.magic & NO_L2_FLAG) ? state.cache_bytes == 0 : sl_format_fits(state.cache_bytes));
}

uint64_t starleap_pair_saved_bytes(void)
{
    return read_state() ? state.cache_bytes : 0;
}

static void cache_name(void)
{
    if (!state.cache_bytes) {
        cache_path[0] = L'\0';
        return;
    }
    if (state.pair.magic == 0x33504c53) {
        if (state.generation) swprintf(cache_path, _countof(cache_path), L"StarLeap-%08lx.cache", state.generation);
        else wcscpy(cache_path, L"StarLeap.cache");
        return;
    }
    if (state.generation)
        swprintf(cache_path, _countof(cache_path), L"cache-%08lx.slc-fixture", state.generation);
    else wcscpy(cache_path, L"cache.slc-fixture");
}

int starleap_pair_describe(void)
{
    if (!read_state()) return 1;
#ifdef STARLEAP_PRODUCT
    if (!state.mobile.bytes) return 1;
#endif
    cache_name();
    RPC_CSTR volume_id = NULL;
    if (state.volume.bytes && UuidToStringA(&state.volume.volume,&volume_id)!=RPC_S_OK) return 1;
    RPC_CSTR gpt = NULL, virtual_id = NULL;
    if (UuidToStringA(&state.mobile.gpt, &gpt) != RPC_S_OK) return 1;
    if (UuidToStringA(&state.pair.disk, &virtual_id) != RPC_S_OK) { RpcStringFreeA(&gpt); return 1; }
    printf("{\"source_volume\":\"%s\",\"volume_offset\":%llu,\"volume_bytes\":%llu,\"disk_bytes\":%llu,",
        volume_id?(const char *)volume_id:"",(unsigned long long)state.volume.offset,
        (unsigned long long)state.volume.bytes,(unsigned long long)state.mobile.bytes);
    if (volume_id) RpcStringFreeA(&volume_id);
    printf("\"mobile\":%u,\"sector\":%u,\"bytes\":%llu,\"cache_mib\":%llu,"
        "\"cache_file\":\"%ls\",\"guid\":\"%s\",\"gpt\":\"%s\",\"mbr\":%lu,\"serial\":\"",
        starleap_pair_mobile(), starleap_pair_sector(), (unsigned long long)starleap_pair_bytes(true),
        (unsigned long long)(state.cache_bytes / MIB),cache_path,virtual_id,gpt,state.mobile.signature);
    for (const unsigned char *p = (const unsigned char *)state.mobile.serial; *p; ++p)
        printf("\\u%04x", *p);
    puts("\"}");
    RpcStringFreeA(&gpt);
    RpcStringFreeA(&virtual_id);
    return 0;
}

static HANDLE open_file(const wchar_t *path, bool create, uint64_t bytes)
{
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | (create ? DELETE : 0), 0, NULL,
        create ? CREATE_NEW : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE || !create) return file;
    DWORD unused;
    LARGE_INTEGER end = {.QuadPart = bytes};
    DeviceIoControl(file, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &unused, NULL);
    if (SetFilePointerEx(file, end, NULL, FILE_BEGIN) && SetEndOfFile(file)) return file;
    DWORD error = GetLastError();
    FILE_DISPOSITION_INFO discard = {TRUE};
    SetFileInformationByHandle(file, FileDispositionInfo, &discard, sizeof discard);
    CloseHandle(file);
    SetLastError(error);
    return INVALID_HANDLE_VALUE;
}

static HANDLE matching_disk(unsigned number)
{
    unsigned last = number ? number : 127;
    HANDLE match = INVALID_HANDLE_VALUE;
    for (unsigned i = number ? number : 1; i <= last; ++i) {
        struct mobile_id current = {0};
        HANDLE disk = mobile_open(i, &current, false, NULL);
        if (disk == INVALID_HANDLE_VALUE) continue;
        if (current.bytes == state.mobile.bytes && current.sector == state.mobile.sector &&
            current.bus == state.mobile.bus && current.signature == state.mobile.signature &&
            !memcmp(&current.gpt, &state.mobile.gpt, sizeof current.gpt) &&
            !strcmp(current.serial, state.mobile.serial)) {
            if (match != INVALID_HANDLE_VALUE) {
                CloseHandle(match);
                CloseHandle(disk);
                return INVALID_HANDLE_VALUE;
            }
            if (source_writable) {
                CloseHandle(disk);
                struct mobile_id writer = {0};
                disk = mobile_open(i, &writer, true, &device_write_through);
                if (disk == INVALID_HANDLE_VALUE) continue;
                if (current.bytes != writer.bytes || current.sector != writer.sector || current.bus != writer.bus ||
                    current.signature != writer.signature || memcmp(&current.gpt,&writer.gpt,sizeof current.gpt) ||
                    strcmp(current.serial,writer.serial)) {
                    CloseHandle(disk);
                    continue;
                }
            }
            match = disk;
            continue;
        }
        CloseHandle(disk);
    }
    return match;
}

int starleap_pair_probe(void)
{
    if (!read_state() || !state.mobile.bytes) return 1;
    HANDLE disk = state.volume.bytes ? partition_open(&state.volume,&state.mobile,true,false,false,NULL,NULL) : matching_disk(0);
    if (disk == INVALID_HANDLE_VALUE) return 1;
    CloseHandle(disk);
    return 0;
}

static void close_files(void)
{
    partition_view_close();
    if (parent_notification) {
        CM_Unregister_Notification(parent_notification);
        parent_notification = NULL;
    }
    if (parent_disk != INVALID_HANDLE_VALUE) {
        CloseHandle(parent_disk);
        parent_disk = INVALID_HANDLE_VALUE;
    }
    if (notification) {
        CM_Unregister_Notification(notification);
        notification = NULL;
    }
    if (source_lost_event) { CloseHandle(source_lost_event); source_lost_event = NULL; }
    for (int i = 0; i < 2; ++i) {
        if (files[i] != INVALID_HANDLE_VALUE) CloseHandle(files[i]);
        files[i] = INVALID_HANDLE_VALUE;
    }
}

static bool close_marker(bool remove)
{
    FILE_DISPOSITION_INFO disposition = {TRUE};
    BOOL ok = !remove || SetFileInformationByHandle(pending, FileDispositionInfo, &disposition, sizeof disposition);
    CloseHandle(pending);
    pending = INVALID_HANDLE_VALUE;
    return !!ok;
}

bool starleap_selected_source(const struct mobile_id *id, const char *expected)
{
    GUID zero = {0};
    char layout[48], identity[640], serial[sizeof id->serial * 2 + 1] = {0};
    if (memcmp(&id->gpt, &zero, sizeof zero)) {
        RPC_CSTR uuid = NULL;
        if (UuidToStringA((GUID *)&id->gpt, &uuid) != RPC_S_OK) return false;
        snprintf(layout, sizeof layout, "g%s", (const char *)uuid);
        RpcStringFreeA(&uuid);
    } else {
        snprintf(layout, sizeof layout, "m%lu", (unsigned long)id->signature);
    }
    for (size_t i = 0; i < sizeof id->serial && id->serial[i]; ++i)
        snprintf(serial + 2*i, 3, "%02x", (unsigned char)id->serial[i]);
    snprintf(identity, sizeof identity, "%lu:%llu:%s:%s", (unsigned long)id->bus,
        (unsigned long long)id->bytes, layout, serial);
    return !strcmp(identity, expected);
}

int starleap_pair_start(enum pair_mode mode, unsigned disk, uint64_t cache_mib, bool allow_writes,
    const char *expected_source, const char *partition)
{
    if ((expected_source && ((!disk && !partition) || mode != PAIR_CREATE)) ||
        (partition && (disk || !expected_source || mode!=PAIR_CREATE))) return -EINVAL;
    pending = CreateFileW(pending_path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL,
        CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, NULL);
    bool new_marker = pending != INVALID_HANDLE_VALUE;
    if (!new_marker && mode == PAIR_COLD && (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS))
        pending = CreateFileW(pending_path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (pending == INVALID_HANDLE_VALUE) {
        fputs("Refusing a busy or previously interrupted cache pair.\n", stderr);
        return -EBUSY;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!regular(pending, &info) || info.nFileSizeLow || info.nFileSizeHigh) goto refuse;
    bool create = mode == PAIR_CREATE;
    source_writable = allow_writes;
    if (create) {
        if (GetFileAttributesW(state_path) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND)
            goto refuse;
#ifdef STARLEAP_PRODUCT
        if ((!disk && !partition) || !expected_source) goto refuse;
        state.pair.magic = 0x33504c53;
#else
        state.pair.magic = 0x32504c53;
#endif
        if (UuidCreate(&state.pair.disk) != RPC_S_OK) goto refuse;
        if (partition && !partition_parse(partition,&state.volume)) goto refuse;
    } else if (!read_state()) goto refuse;
#ifdef STARLEAP_PRODUCT
    if (!create && !state.mobile.bytes) goto refuse;
#endif
    if (disk && !create && !state.mobile.bytes) goto refuse;
    if (cache_mib == PAIR_SAVED_CAPACITY) {
        if (create) state.cache_bytes = 200 * MIB;
    } else {
        if (cache_mib > INT64_MAX / MIB ||
            (mode == PAIR_REUSE && cache_mib * MIB != state.cache_bytes)) goto refuse;
        state.cache_bytes = cache_mib * MIB;
    }
    if (state.cache_bytes) state.pair.magic &= ~NO_L2_FLAG;
    else state.pair.magic |= NO_L2_FLAG;
    if (mode != PAIR_REUSE && state.cache_bytes) {
        wchar_t dir[32768];
        uint64_t available, limit;
        DWORD n = GetCurrentDirectoryW(_countof(dir), dir);
        if (!n || n >= _countof(dir) || !sl_format_fits(state.cache_bytes) ||
            !sl_storage_budget(dir, &available, &limit) || state.cache_bytes > limit) {
            fputs("CAPACITY-DISK\n", stderr);
            goto close_pair;
        }
    }
    struct file_stamp current;
    if (disk || state.mobile.bytes || state.volume.bytes) {
        if (state.volume.bytes) {
            files[0]=partition_open(&state.volume,&state.mobile,!create,source_writable,true,expected_source,&device_write_through);
            if (files[0]!=INVALID_HANDLE_VALUE &&
                !partition_view_init(state.pair.disk,state.mobile.sector,state.volume.bytes)) goto refuse;
        } else files[0] = create ? mobile_open(disk, &state.mobile, source_writable, &device_write_through) : matching_disk(disk);
        if (files[0] == INVALID_HANDLE_VALUE) {
            fputs("SOURCE-REFUSED expected the same offline USB or file-backed virtual disk with a stable identity.\n", stderr);
            goto refuse;
        }
        if (expected_source && !starleap_selected_source(&state.mobile, expected_source)) {
            fputs("SOURCE-REFUSED the selected disk changed before the handle opened.\n", stderr);
            goto refuse;
        }
        has_media_count = !state.volume.bytes && mobile_media_count(files[0], &media_count);
        STORAGE_DEVICE_NUMBER number;
        DWORD bytes;
        if (!DeviceIoControl(files[0], IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &number, sizeof number, &bytes, NULL)) goto refuse;
        source_number = number.DeviceNumber;
        swprintf(physical_name, _countof(physical_name), L"PhysicalDrive%lu", number.DeviceNumber);
        if (!QueryDosDeviceW(physical_name, object_name, _countof(object_name))) goto refuse;
        CM_NOTIFY_FILTER filter = {.cbSize = sizeof filter, .FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE};
        source_lost_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!source_lost_event) goto refuse;
        filter.u.DeviceHandle.hTarget = files[0];
        if (CM_Register_Notification(&filter, NULL, media_event, &notification) != CR_SUCCESS && !state.volume.bytes) goto refuse;
        if (state.volume.bytes) watch_fixed_partition(source_number);
        if (!starleap_pair_online()) goto refuse;
        if (GetEnvironmentVariableW(L"STARLEAP_PROFILE_IO", NULL, 0))
            fprintf(stderr, "SOURCE-VALIDATION %s\n", parent_notification ? "locked-extent-and-device-events" : "full-identity");
    } else {
        if (allow_writes) goto refuse;
        files[0] = open_file(source_path, create, 200 * MIB);
        if (files[0] == INVALID_HANDLE_VALUE || !stamp(files[0], 200 * MIB, &current) ||
            (!create && !same_file(&state.pair.source, &current)) ||
            (mode == PAIR_REUSE && state.cache_bytes && !same_stamp(&state.pair.source, &current))) goto refuse;
        state.pair.source = current;
    }
    cache_name();
    if (!state.cache_bytes) {
        memset(&state.pair.cache, 0, sizeof state.pair.cache);
    } else if (mode == PAIR_COLD) {
        do {
            if (state.generation == MAXDWORD) goto refuse;
            ++state.generation;
            cache_name();
            files[1] = open_file(cache_path, true, state.cache_bytes);
        } while (files[1] == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS);
    } else files[1] = open_file(cache_path, create, state.cache_bytes);
    if (state.cache_bytes) {
        if (files[1] == INVALID_HANDLE_VALUE || !stamp(files[1], state.cache_bytes, &current) ||
            (mode == PAIR_REUSE && !same_stamp(&state.pair.cache, &current))) goto refuse;
        state.pair.cache = current;
    }
    if (mode != PAIR_REUSE && !write_state()) goto refuse;
    return 0;
refuse:
    fputs("Cache pair refused: files or clean state do not match. No disk was exposed.\n", stderr);
close_pair:
    close_files();
    close_marker(new_marker);
    return -EINVAL;
}

HANDLE starleap_pair_volume(bool source)
{
    HANDLE duplicate;
    return DuplicateHandle(GetCurrentProcess(), files[source ? 0 : 1], GetCurrentProcess(), &duplicate,
        0, FALSE, DUPLICATE_SAME_ACCESS) ? duplicate : INVALID_HANDLE_VALUE;
}

GUID starleap_pair_guid(void) { return state.pair.disk; }
uint64_t starleap_partition_length(void) { return state.volume.bytes; }
bool starleap_pair_mobile(void) { return state.mobile.bytes != 0; }
bool starleap_pair_device_write_through(void) { return device_write_through; }
bool starleap_pair_readonly(void) { return state.mobile.bytes && !source_writable; }
unsigned starleap_pair_sector(void) { return state.mobile.bytes ? state.mobile.sector : 512; }
uint64_t starleap_pair_bytes(bool source)
{
    if (source && state.volume.bytes) return state.volume.bytes+2*SL_VIEW_GAP;
    return source ? (state.mobile.bytes ? state.mobile.bytes : 200 * MIB) : state.cache_bytes;
}

bool starleap_pair_lost(void)
{
    return InterlockedCompareExchange(&lost, 0, 0) != 0;
}

bool starleap_pair_online(void)
{
    if (!state.mobile.bytes) return true;
    if (starleap_pair_lost()) return false;
    LONG64 observed = InterlockedCompareExchange64(&checks_started, 0, 0);
    AcquireSRWLockExclusive(&presence_lock);
    /* Concurrent callers can share a probe only if it started after they
     * arrived here. An idle gap never grants a lease on previously read data. */
    if (!starleap_pair_lost() && observed == checks_started) {
        InterlockedIncrement64(&checks_started);
        DWORD count;
        wchar_t current[256];
        if (!QueryDosDeviceW(physical_name, current, _countof(current)) || wcscmp(current, object_name) ||
            !(state.volume.bytes ? partition_on_disk(files[0], &state.volume, source_number) : mobile_present(files[0])) ||
            (has_media_count && (!mobile_media_count(files[0], &count) || count != media_count)))
            mark_lost();
    }
    bool online = !starleap_pair_lost();
    ReleaseSRWLockExclusive(&presence_lock);
    return online;
}

bool starleap_pair_cached_read_online(void)
{
    /* Each response queries the exclusive original volume handle. The physical
     * and volume removal callbacks latch even if the drive number is recycled.
     * Changeable media and devices without both subscriptions keep the full check. */
    if (!parent_notification) return starleap_pair_online();
    if (starleap_pair_lost()) return false;
    if (!partition_on_disk(files[0], &state.volume, source_number)) mark_lost();
    return !starleap_pair_lost();
}

void starleap_pair_io_error(bool source, bool write)
{
    if (source && state.mobile.bytes) mark_lost();
    if (!source || write) InterlockedExchange(&tainted, 1);
}

bool starleap_pair_kernel_source(HANDLE *volume, HANDLE *parent, HANDLE *lost_event)
{
    if (!notification || !parent_notification || !state.volume.bytes || starleap_pair_lost()) return false;
    *volume = files[0]; *parent = parent_disk; *lost_event = source_lost_event;
    return true;
}

int starleap_pair_finish(bool clean)
{
    clean = clean && !InterlockedCompareExchange(&tainted, 0, 0);
    if (clean) clean = (state.mobile.bytes || FlushFileBuffers(files[0])) &&
        (!state.cache_bytes || FlushFileBuffers(files[1]));
    close_files();
    for (int i = state.mobile.bytes ? 1 : 0; clean && i < (state.cache_bytes ? 2 : 1); ++i) {
        HANDLE file = CreateFileW(i ? cache_path : source_path, GENERIC_READ, 0, NULL, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        struct file_stamp current, *record = i ? &state.pair.cache : &state.pair.source;
        clean = file != INVALID_HANDLE_VALUE && stamp(file, starleap_pair_bytes(!i), &current) &&
            same_file(record, &current);
        if (clean) *record = current;
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    clean = clean && write_state();
    if (close_marker(clean) && clean) {
        puts("PASS: clean cache pair committed.");
        return 0;
    }
    fputs("Cache pair not committed; cold cache recovery required.\n", stderr);
    return -EIO;
}
