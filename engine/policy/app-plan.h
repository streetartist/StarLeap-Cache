#ifndef STARLEAP_APP_PLAN_H
#define STARLEAP_APP_PLAN_H

#include "lab-disk.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum {
    max_plan_lines = 2 * 1024 * 1024 / starleap_block_size,
    app_class_count = 4,
    app_pipe_name_size = 64
};

static inline int compare_line(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

struct app_warm_request {
    uint32_t protocol;
    uint32_t slot;
    uint32_t quota;
    uint32_t priority;
    uint32_t count;
    uint32_t background;
    uint32_t lines[max_plan_lines];
};

struct app_warm_result {
    uint32_t error;
    uint32_t accepted;
    uint32_t completed;
    uint32_t yields;
};

static inline int app_pipe_name(char name[app_pipe_name_size], const char *serial)
{
    if (strlen(serial) != 36)
        return 0;
    char lower[37];
    for (unsigned i = 0; i < 36; ++i) {
        const unsigned char c = serial[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return 0;
        } else if (!isxdigit(c)) {
            return 0;
        }
        lower[i] = tolower(c);
    }
    lower[36] = 0;
    snprintf(name, app_pipe_name_size, "\\\\.\\pipe\\StarLeap-%s", lower);
    return 1;
}

#endif
