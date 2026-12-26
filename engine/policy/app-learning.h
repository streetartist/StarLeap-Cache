#ifndef STARLEAP_APP_LEARNING_H
#define STARLEAP_APP_LEARNING_H
#include "app-plan.h"
#include <evntrace.h>
#include <evntcons.h>
enum {
    max_app_threads = 1024,
    observed_files = 256,
    pending_file_reads = 256,
    capture_limit = 65536,
    capture_buckets = 2 * capture_limit
};

struct file_name {
    uint64_t object;
    wchar_t path[MAX_PATH];
};

struct file_read {
    uint64_t irp, object, key, offset;
    LONGLONG time;
    DWORD tid, bytes;
};

struct selection {
    wchar_t folder[MAX_PATH];
    wchar_t device_folder[MAX_PATH];
    uint64_t begin, end;
};

struct capture {
    unsigned disk;
    DWORD pid;
    DWORD tids[max_app_threads];
    unsigned threads;
    unsigned reads;
    unsigned lines;
    uint64_t capacity;
    uint32_t order[capture_limit], index[capture_buckets];
    BOOL overflow, quiet;
    const struct selection *selection;
    struct file_name names[observed_files];
    struct file_read pending[pending_file_reads];
    unsigned next_file, next_read;
    unsigned joined;
};

struct profile {
    char signature[8];
    char serial[starleap_serial_size];
    DWORD app_version[7];
    uint32_t count;
    uint32_t lines[max_plan_lines];
};


void capture_one(struct capture *, EVENT_RECORD *);
uint32_t *find_line(struct capture *, uint32_t);
int get_app_version(const wchar_t *,DWORD [7]);
int load_profile(const wchar_t *,const struct profile *,struct profile *);
int observe_apps(unsigned disk,const wchar_t *expected_serial);
#endif
