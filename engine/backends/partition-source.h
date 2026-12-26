#ifndef STARLEAP_PARTITION_SOURCE_H
#define STARLEAP_PARTITION_SOURCE_H
#include "mobile-disk.h"

struct partition_id {
    GUID volume, partition;
    uint64_t offset, bytes;
    DWORD fs_serial;
};
bool partition_parse(const char *selection, struct partition_id *id);
HANDLE partition_open(struct partition_id *id, struct mobile_id *parent, bool known,
    bool writable, bool lock, const char *expected_disk, bool *device_write_through);
bool partition_present(HANDLE volume, const struct partition_id *id);
bool partition_on_disk(HANDLE volume, const struct partition_id *id, DWORD disk_number);
bool starleap_selected_source(const struct mobile_id *, const char *expected);

/* A single basic-data partition in an independent GPT presentation. */
#define SL_VIEW_GAP UINT64_C(1048576)
bool partition_view_init(GUID disk, unsigned sector, uint64_t length);
void partition_view_close(void);
void partition_view_read(uint64_t address, unsigned bytes, void *buffer);
#endif
