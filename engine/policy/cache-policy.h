#ifndef STARLEAP_CACHE_POLICY_H
#define STARLEAP_CACHE_POLICY_H
#include <ocf/ocf.h>

struct starleap_policy {
    bool readahead;
    bool nhit;
    uint64_t ram_mib, cache_mib;
    bool cache_mib_set;
    unsigned source_disk;
    DWORD owner_pid;
    bool override_policy;
    bool source_write;
    const char *expected_source;
    const char *source_volume;
};
int starleap_policy_parse(struct starleap_policy *policy, int argc, char **argv);
int starleap_policy_apply(ocf_cache_t cache, const struct starleap_policy *policy);
int starleap_policy_report(ocf_cache_t cache);
#endif
