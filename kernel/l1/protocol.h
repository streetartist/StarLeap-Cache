#ifndef STARLEAP_L1_PROTOCOL_H
#define STARLEAP_L1_PROTOCOL_H

/* Buffered, fixed-width ABI. The disk stack retains all original write I/O. */
#define SL_L1_CTL(n) CTL_CODE(FILE_DEVICE_DISK, (n), METHOD_BUFFERED, FILE_READ_ACCESS)
#define SL_L1_BIND         SL_L1_CTL(0xb60)
#define SL_L1_BEGIN_WRITE  SL_L1_CTL(0xb61)
#define SL_L1_END_WRITE    SL_L1_CTL(0xb62)
#define SL_L1_RETIRE       SL_L1_CTL(0xb63)
#define SL_L1_QUERY        SL_L1_CTL(0xb64)
#define SL_L1_VERSION 1u

typedef struct {
    ULONG version, reserved;
    ULONGLONG bytes, disk_bytes, source_handle, parent_handle, lost_handle, stop_handle, gui_process;
} SL_L1_BINDING;
typedef struct { ULONGLONG offset, bytes; } SL_L1_RANGE;
typedef struct { ULONGLONG capacity, used, hits, misses, hit_bytes, invalidations; } SL_L1_STATS;
#endif
