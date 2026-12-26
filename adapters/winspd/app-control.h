#ifndef STARLEAP_APP_CONTROL_H
#define STARLEAP_APP_CONTROL_H

#include <ocf/ocf.h>
#include "app-plan.h"

struct app_read_slot {
    uint32_t priority;
    unsigned count;
    uint32_t lines[max_plan_lines];
};

struct app_control {
    SRWLOCK lock;
    uint64_t ram_bytes;
    int (*warm_ram)(void *context, uint64_t offset);
    void *warm_context;
    struct app_read_slot slots[app_class_count];
    volatile LONG foreground;
    volatile LONG64 last_foreground;
};

int starleap_lab_io(ocf_core_t core, void *buffer, uint64_t offset, uint32_t length,
        int direction, uint32_t io_class, uint64_t flags, int *source_read, HANDLE event);
uint32_t starleap_app_class(struct app_control *control, uint64_t offset, uint32_t length);
BOOL starleap_app_control_wait(struct app_control *control, HANDLE stop, ocf_core_t core, GUID id);

#endif
