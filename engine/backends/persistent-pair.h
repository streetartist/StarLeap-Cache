#ifndef STARLEAP_PERSISTENT_PAIR_H
#define STARLEAP_PERSISTENT_PAIR_H
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

enum pair_mode { PAIR_CREATE, PAIR_REUSE, PAIR_COLD };
#define PAIR_SAVED_CAPACITY UINT64_MAX
int starleap_pair_start(enum pair_mode mode, unsigned disk, uint64_t cache_mib, bool allow_writes,
    const char *expected_source, const char *partition);
uint64_t starleap_partition_length(void);
int starleap_pair_finish(bool clean);
HANDLE starleap_pair_volume(bool source);
GUID starleap_pair_guid(void);
uint64_t starleap_pair_bytes(bool source);
unsigned starleap_pair_sector(void);
bool starleap_pair_mobile(void);
bool starleap_pair_device_write_through(void);
bool starleap_pair_readonly(void);
bool starleap_pair_lost(void);
bool starleap_pair_online(void);
bool starleap_pair_cached_read_online(void);
bool starleap_pair_kernel_source(HANDLE *volume, HANDLE *parent, HANDLE *lost_event);
void starleap_pair_io_error(bool source, bool write);
int starleap_pair_probe(void);
int starleap_pair_describe(void);
uint64_t starleap_pair_saved_bytes(void);
#endif
