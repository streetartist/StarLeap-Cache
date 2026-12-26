#include "cache-policy.h"
#include "cache-capacity.h"
#include <errno.h>

_Static_assert(SL_OCF_MIN_MIB * SL_MIB == OCF_CACHE_SIZE_MIN && SL_OCF_MAX_LINES == OCF_CACHE_LINE_MAX,
    "Capacity calculations must match the selected OCF format");

int starleap_policy_parse(struct starleap_policy *policy, int argc, char **argv)
{
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--readahead") && !policy->readahead) {
            policy->readahead = true;
        } else if (!strcmp(argv[i], "--nhit") && !policy->nhit) {
            policy->nhit = true;
        } else if (!strcmp(argv[i], "--set-policy") && !policy->override_policy) {
            policy->override_policy = true;
        } else if (!strcmp(argv[i], "--source-write-through") && !policy->source_write) {
            policy->source_write = true;
        } else if (!strcmp(argv[i], "--expected-source") && !policy->expected_source && i+1 < argc) {
            policy->expected_source = argv[++i];
        } else if (!strcmp(argv[i], "--source-volume") && !policy->source_volume && i+1 < argc) {
            policy->source_volume = argv[++i];
        } else if (i+1 < argc && (!strcmp(argv[i], "--ram-mib") ||
                    !strcmp(argv[i], "--l2-mib") || !strcmp(argv[i], "--source-disk") || !strcmp(argv[i],"--owner-pid"))) {
            const char *option = argv[i++], *arg = argv[i];
            if (!*arg || strspn(arg, "0123456789") != strlen(arg)) return -EINVAL;
            errno = 0;
            uint64_t value = strtoull(arg, NULL, 10);
            if (errno == ERANGE || value > INT64_MAX / SL_MIB) return -ERANGE;
            if (!strcmp(option, "--ram-mib")) policy->ram_mib = value;
            else if (!strcmp(option,"--owner-pid") && value && value<=MAXDWORD && !policy->owner_pid) policy->owner_pid=(DWORD)value;
            else if (!strcmp(option, "--l2-mib") && (!value || sl_format_fits(value * SL_MIB))) {
                policy->cache_mib = value;
                policy->cache_mib_set = true;
            }
            else if (!strcmp(option, "--source-disk") && value && value <= 127) policy->source_disk = value;
            else return -EINVAL;
        } else {
            fprintf(stderr, "Unknown or repeated policy option: %s\n", argv[i]);
            return -EINVAL;
        }
    }
    return 0;
}

int starleap_policy_apply(ocf_cache_t cache, const struct starleap_policy *policy)
{
    int error = ocf_mngt_cache_promotion_set_policy(cache,
        policy->nhit ? ocf_promotion_nhit : ocf_promotion_always);
    if (error) return error;
    if (policy->nhit) {
        error = ocf_mngt_cache_promotion_set_param(cache, ocf_promotion_nhit,
            ocf_nhit_insertion_threshold, OCF_NHIT_THRESHOLD_DEFAULT);
        if (error) return error;
        /* This opt-in profile filters cold scans from the start. */
        error = ocf_mngt_cache_promotion_set_param(cache, ocf_promotion_nhit,
            ocf_nhit_trigger_threshold, 0);
        if (error) return error;
    }
    if (policy->readahead) {
        error = ocf_mngt_cache_prefetch_set_param(cache, ocf_pf_readahead,
            ocf_readahead_threshold, OCF_PF_READAHEAD_DEFAULT_THRESHOLD);
        if (error) return error;
    }
    return ocf_mngt_cache_prefetch_set_policy(cache, policy->readahead ? 1u << ocf_pf_readahead : 0);
}

int starleap_policy_report(ocf_cache_t cache)
{
    ocf_pf_mask_t mask;
    ocf_promotion_t promotion;
    uint32_t threshold = 0, required_reads = 0, trigger = 0;
    int error = ocf_mngt_cache_prefetch_get_policy(cache, &mask);
    if (error) return error;
    error = ocf_mngt_cache_promotion_get_policy(cache, &promotion);
    if (error) return error;
    if (mask & (1u << ocf_pf_readahead)) {
        error = ocf_mngt_cache_prefetch_get_param(cache, ocf_pf_readahead,
            ocf_readahead_threshold, &threshold);
        if (error) return error;
    }
    if (promotion == ocf_promotion_nhit) {
        error = ocf_mngt_cache_promotion_get_param(cache, promotion,
            ocf_nhit_insertion_threshold, &required_reads);
        if (error) return error;
        error = ocf_mngt_cache_promotion_get_param(cache, promotion,
            ocf_nhit_trigger_threshold, &trigger);
        if (error) return error;
    }
    printf("OCF-POLICY readahead=%d threshold_bytes=%u nhit_reads=%u nhit_trigger_pct=%u\n",
        !!(mask & (1u << ocf_pf_readahead)), threshold, required_reads, trigger);
    return 0;
}
