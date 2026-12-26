#include "ram-cache.h"
#include "cache-capacity.h"
#include <stdlib.h>
#include <string.h>

enum { line_size = SL_RAM_LINE_BYTES, ways = 4 };
_Static_assert(sizeof(struct ram_line) == SL_RAM_TAG_BYTES, "RAM metadata budget");

bool ram_init(struct ram_cache *cache, uint64_t mib)
{
    *cache = (struct ram_cache){0};
    InitializeSRWLock(&cache->lock);
    if (!mib) return true;
    if (mib > SIZE_MAX / SL_MIB || mib > sl_ram_mib(sl_available_memory())) return false;
    size_t bytes = (size_t)(mib * SL_MIB);
    cache->lines = calloc(bytes / line_size, sizeof *cache->lines);
    cache->data = VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!cache->lines || !cache->data) {
        ram_destroy(cache);
        return false;
    }
    cache->sets = bytes / (line_size * ways);
    return true;
}

void ram_destroy(struct ram_cache *cache)
{
    if (cache->data) VirtualFree(cache->data, 0, MEM_RELEASE);
    free(cache->lines);
    *cache = (struct ram_cache){0};
}

static size_t slot_for(struct ram_cache *cache, uint64_t tag, size_t set)
{
    size_t first = set * ways, oldest = first;
    for (size_t i = first; i < first + ways; ++i) {
        if (cache->lines[i].age && cache->lines[i].tag == tag) return i;
        if (cache->lines[i].age < cache->lines[oldest].age) oldest = i;
    }
    return oldest;
}

/* Keep the tags for one set together, and the payload for consecutive disk
 * lines together within a way. Most sequential hits then use one memcpy. */
static unsigned char *line_data(const struct ram_cache *cache, size_t slot)
{
    return cache->data + ((slot % ways) * cache->sets + slot / ways) * line_size;
}

bool ram_read(struct ram_cache *cache, uint64_t offset, unsigned bytes, void *buffer)
{
    if (!cache->sets || !bytes) return false;
    unsigned char *out = buffer;
    const unsigned char *run = NULL;
    size_t pending = 0;
    uint64_t tag = offset / line_size;
    size_t set = tag % cache->sets;
    unsigned start = offset % line_size;
    AcquireSRWLockExclusive(&cache->lock);
    while (bytes) {
        size_t i = slot_for(cache, tag, set);
        if (!cache->lines[i].age || cache->lines[i].tag != tag) {
            ++cache->misses;
            ReleaseSRWLockExclusive(&cache->lock);
            return false; /* Caller replaces the entire result from L2/source. */
        }
        unsigned chunk = line_size - start;
        if (chunk > bytes) chunk = bytes;
        const unsigned char *src = line_data(cache, i) + start;
        if (pending && src != run + pending) {
            memcpy(out, run, pending);
            out += pending;
            pending = 0;
        }
        if (!pending) run = src;
        pending += chunk;
        cache->lines[i].age = ++cache->clock;
        bytes -= chunk;
        start = 0;
        ++tag;
        if (++set == cache->sets) set = 0;
    }
    memcpy(out, run, pending);
    ++cache->hits;
    ReleaseSRWLockExclusive(&cache->lock);
    return true;
}

void ram_fill(struct ram_cache *cache, uint64_t offset, unsigned bytes, const void *buffer)
{
    if (!cache->sets) return;
    const unsigned char *data = buffer;
    unsigned skip = (line_size - offset % line_size) % line_size;
    if (bytes < skip + line_size) return;
    uint64_t tag = (offset + skip) / line_size;
    size_t set = tag % cache->sets;
    AcquireSRWLockExclusive(&cache->lock);
    for (unsigned pos = skip; bytes - pos >= line_size; pos += line_size) {
        size_t i = slot_for(cache, tag, set);
        if (!cache->lines[i].age) ++cache->used;
        memcpy(line_data(cache, i), data + pos, line_size);
        cache->lines[i] = (struct ram_line){tag, ++cache->clock};
        ++tag;
        if (++set == cache->sets) set = 0;
    }
    ReleaseSRWLockExclusive(&cache->lock);
}

void ram_invalidate(struct ram_cache *cache, uint64_t offset, unsigned bytes)
{
    if (!cache->sets || !bytes) return;
    AcquireSRWLockExclusive(&cache->lock);
    uint64_t last = (offset + bytes - 1) / line_size;
    size_t set = (offset / line_size) % cache->sets;
    for (uint64_t tag = offset / line_size; tag <= last; ++tag) {
        size_t i = slot_for(cache, tag, set);
        if (cache->lines[i].age && cache->lines[i].tag == tag) {
            cache->lines[i].age = 0;
            --cache->used;
        }
        if (++set == cache->sets) set = 0;
    }
    ReleaseSRWLockExclusive(&cache->lock);
}
