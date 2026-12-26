#include "ram-cache.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"Failed at line %d: %s\n",__LINE__,#expr); return 1; } } while (0)
int main(void)
{
    struct ram_cache cache;
    unsigned char data[3*4096], readback[sizeof data];
    for (unsigned i=0; i<sizeof data; ++i) data[i] = (i/512 + i) % 251;
    CHECK(ram_init(&cache, 0));
    ram_fill(&cache, 0, sizeof data,data);
    CHECK(!ram_read(&cache,0,512,readback));
    ram_destroy(&cache);
    CHECK(ram_init(&cache,1));
    ram_fill(&cache,512,sizeof data-1024,data+512);
    CHECK(cache.used == 1);
    CHECK(!ram_read(&cache,0,512,readback));
    CHECK(ram_read(&cache,4096+512,1024,readback) && !memcmp(readback,data+4608,1024));
    ram_fill(&cache,0,sizeof data,data);
    CHECK(ram_read(&cache,3584,5120,readback) && !memcmp(readback,data+3584,5120));
    ram_invalidate(&cache,4096-512,1024);
    CHECK(cache.used == 1 && !ram_read(&cache,0,4096,readback) && !ram_read(&cache,4096,512,readback));
    CHECK(ram_read(&cache,8192,4096,readback));
    /* Five tags share one four-way set. Re-reading the first keeps it resident. */
    uint64_t stride = (uint64_t)cache.sets * 4096;
    for (unsigned i=0;i<4;++i) ram_fill(&cache,stride*i,4096,data);
    CHECK(ram_read(&cache,0,512,readback));
    ram_fill(&cache,4*stride,4096,data);
    CHECK(!ram_read(&cache,stride,4096,readback) && ram_read(&cache,0,512,readback));
    ram_destroy(&cache);
    CHECK(ram_init(&cache,3));
    stride = (uint64_t)cache.sets * 4096;
    ram_fill(&cache,0,4096,data+8192);
    ram_fill(&cache,stride-4096,sizeof data,data);
    CHECK(ram_read(&cache,stride-512,8192,readback) && !memcmp(readback,data+3584,8192));
    CHECK(ram_read(&cache,0,4096,readback) && !memcmp(readback,data+8192,4096));
    ram_invalidate(&cache,stride-1,2);
    CHECK(!ram_read(&cache,stride,512,readback) && ram_read(&cache,stride+4096,4096,readback));
    ram_destroy(&cache);
    return 0;
}
