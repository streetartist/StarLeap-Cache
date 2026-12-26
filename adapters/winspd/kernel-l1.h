#ifndef STARLEAP_KERNEL_L1_H
#define STARLEAP_KERNEL_L1_H
#include <windows.h>
#include <winioctl.h>
#include <stdbool.h>
#include <stdint.h>
#include "../../kernel/l1/protocol.h"

struct kernel_l1 { HANDLE control, warmer; SL_L1_STATS stats; };
bool kernel_l1_available(void);
HANDLE kernel_l1_find(GUID guid, DWORD *number);
bool kernel_l1_bind(struct kernel_l1 *l1, HANDLE control, uint64_t bytes, HANDLE stop, HANDLE gui);
void kernel_l1_open_warmer(struct kernel_l1 *l1, DWORD number);
bool kernel_l1_write(struct kernel_l1 *l1, bool begin, uint64_t offset, unsigned bytes);
bool kernel_l1_warm(struct kernel_l1 *l1, uint64_t offset);
void kernel_l1_stats(struct kernel_l1 *l1);
void kernel_l1_close(struct kernel_l1 *l1);
#endif
