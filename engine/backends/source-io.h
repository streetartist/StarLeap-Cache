#ifndef STARLEAP_SOURCE_IO_H
#define STARLEAP_SOURCE_IO_H
#include <stdint.h>
#include <stdbool.h>

/* WinSpd pins this entire buffer even for a 4 KiB read. Keep the limit
 * shared with the raw backend and its sector-aligned scratch buffer. */
enum { starleap_max_transfer = 128 * 1024 };

struct file_volume;
struct file_volume *starleap_source_open(void);
int starleap_source_io(struct file_volume *, bool write, uint64_t offset, unsigned size, void *buffer);
void starleap_source_close(struct file_volume *);
#endif
