#include "cache-capacity.h"
#include "cache-policy.h"
#include <stdio.h>
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    struct starleap_policy policy = {0};
    char *valid[] = {"--ram-mib", "8192", "--l2-mib", "131072"};
    char *overflow[] = {"--l2-mib", "18446744073709551617"};
    char *negative[] = {"--ram-mib", "-1"};
    char *min[] = {"--l2-mib", "40"};
    char *tooSmall[] = {"--l2-mib", "39"};
    char *off[] = {"--ram-mib","0","--l2-mib","0"};
    CHECK(!starleap_policy_parse(&policy,0,NULL) && !policy.cache_mib_set);
    CHECK(!starleap_policy_parse(&policy,4,off) && policy.cache_mib_set && !policy.ram_mib && !policy.cache_mib);
    CHECK(!starleap_policy_parse(&policy, 4, valid) && policy.ram_mib == 8192 && policy.cache_mib == 131072);
    CHECK(starleap_policy_parse(&policy, 2, overflow));
    CHECK(starleap_policy_parse(&policy, 2, negative));
    CHECK(!starleap_policy_parse(&policy, 2, min));
    CHECK(starleap_policy_parse(&policy, 2, tooSmall));
    uint64_t memory = 32768 * SL_MIB, disk = 131072 * SL_MIB;
    CHECK(sl_ram_mib(memory) > 8192);
    CHECK(sl_after_ram(memory, sl_ram_mib(memory) + 1) == 0);
    CHECK(sl_l2_mib(disk, sl_after_ram(memory, 8192)) == 131072);
    CHECK(sl_cache_line(disk, sl_after_ram(memory, 8192)) == 4096);
    CHECK(sl_l2_mib(disk, 64 * SL_MIB) == 0);
    CHECK(sl_l2_mib(disk - 1, memory) == 131071);
    CHECK(sl_file_budget(disk, L"FAT32", 4096) / SL_MIB == 4095);
    CHECK(sl_file_budget(disk, L"NTFS", 4096) == disk);
    CHECK(!sl_format_fits(UINT64_MAX));
    uint64_t huge = UINT64_C(3) << 40;
    CHECK(sl_cache_line(huge, UINT64_MAX) == 8192);
    CHECK(sl_cache_line(disk, sl_index_bytes(disk, 65536)) == 65536);
    printf("PASS: 8 GiB L1 and 128 GiB L2, metadata, free space, FAT32, format and overflow boundaries.\n");
    return 0;
}
