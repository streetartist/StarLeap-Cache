#ifndef STARLEAP_CACHE_CAPACITY_H
#define STARLEAP_CACHE_CAPACITY_H
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define SL_MIB UINT64_C(1048576)
/* OCF 26.09 ocf_def.h and ocf_mngt_cache.c. The engine checks these
 * format constants against its headers at build time. All budgets are bytes. */
#define SL_OCF_MIN_MIB 40
#define SL_OCF_MAX_LINES ((UINT64_C(1) << 29) - 2)
#define SL_RAM_LINE_BYTES 4096u
#define SL_RAM_TAG_BYTES 16u

static inline uint64_t sl_min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
static inline uint64_t sl_memory_budget(const MEMORYSTATUSEX *m)
{
    return sl_min64(sl_min64(m->ullAvailPhys, m->ullAvailPageFile), m->ullAvailVirtual);
}
static inline uint64_t sl_available_memory(void)
{
    MEMORYSTATUSEX m = {0};
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? sl_memory_budget(&m) : 0;
}
static inline uint64_t sl_ram_mib(uint64_t budget)
{
    return budget / (SL_MIB + (SL_MIB / SL_RAM_LINE_BYTES) * SL_RAM_TAG_BYTES);
}
static inline uint64_t sl_after_ram(uint64_t budget, uint64_t ram_mib)
{
    if (ram_mib > sl_ram_mib(budget)) return 0;
    return budget - ram_mib * (SL_MIB + (SL_MIB / SL_RAM_LINE_BYTES) * SL_RAM_TAG_BYTES);
}
static inline bool sl_format_fits(uint64_t bytes)
{
    return bytes >= SL_OCF_MIN_MIB * SL_MIB && bytes <= INT64_MAX &&
        bytes % SL_MIB == 0 && bytes / 65536 <= SL_OCF_MAX_LINES;
}
static inline uint64_t sl_index_bytes(uint64_t bytes, uint32_t line)
{
    return (100 * SL_MIB + (bytes / line) * (68 + 2 * (line / 4096))) * 11 / 10;
}
static inline uint32_t sl_cache_line(uint64_t bytes, uint64_t index_budget)
{
    if (!sl_format_fits(bytes)) return 0;
    for (uint32_t line = 4096; line <= 65536; line *= 2)
        if (bytes / line <= SL_OCF_MAX_LINES && sl_index_bytes(bytes, line) <= index_budget)
            return line;
    return 0;
}
static inline uint64_t sl_l2_mib(uint64_t file_budget, uint64_t index_budget)
{
    uint64_t lo = 0, hi = sl_min64(file_budget / SL_MIB, SL_OCF_MAX_LINES * 65536 / SL_MIB);
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo + 1) / 2;
        if (sl_index_bytes(mid * SL_MIB, 65536) <= index_budget) lo = mid;
        else hi = mid - 1;
    }
    return lo >= SL_OCF_MIN_MIB ? lo : 0;
}
static inline uint64_t sl_file_budget(uint64_t free_bytes, const wchar_t *filesystem, uint64_t cluster)
{
    if (!_wcsicmp(filesystem, L"FAT32") || !_wcsicmp(filesystem, L"FAT"))
        return sl_min64(free_bytes, UINT32_MAX);
    if (cluster && cluster <= UINT32_MAX && !_wcsicmp(filesystem, L"NTFS"))
        return sl_min64(free_bytes, cluster * UINT64_C(0xffffffff));
    return sl_min64(free_bytes, INT64_MAX);
}
/* Use the quota of this user on the volume containing this directory,
 * including directory-mounted volumes. The supplied directory must exist. */
static inline bool sl_storage_budget(const wchar_t *directory, uint64_t *available, uint64_t *file_budget)
{
    wchar_t root[32768], filesystem[64];
    ULARGE_INTEGER free_bytes;
    DWORD sectors, sector_bytes, unused1, unused2;
    if (!GetVolumePathNameW(directory, root, 32768) ||
        !GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, filesystem, 64) ||
        !GetDiskFreeSpaceExW(directory, &free_bytes, NULL, NULL) ||
        !GetDiskFreeSpaceW(root, &sectors, &sector_bytes, &unused1, &unused2)) return false;
    *available = free_bytes.QuadPart;
    *file_budget = sl_file_budget(*available, filesystem, (uint64_t)sectors * sector_bytes);
    return true;
}
#endif
