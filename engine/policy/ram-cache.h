#ifndef STARLEAP_RAM_CACHE_H
#define STARLEAP_RAM_CACHE_H
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

/* The cache lock protects tags, data and telemetry. Only complete lines enter L1. */
struct ram_line { uint64_t tag, age; };
struct ram_cache {
    SRWLOCK lock;
    struct ram_line *lines;
    unsigned char *data;
    size_t sets, used;
    uint64_t clock, hits, misses;
};
bool ram_init(struct ram_cache *cache, uint64_t mib);
void ram_destroy(struct ram_cache *cache);
bool ram_read(struct ram_cache *cache, uint64_t offset, unsigned bytes, void *buffer);
void ram_fill(struct ram_cache *cache, uint64_t offset, unsigned bytes, const void *buffer);
void ram_invalidate(struct ram_cache *cache, uint64_t offset, unsigned bytes);
#endif
