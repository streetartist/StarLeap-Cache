#include <ntifs.h>
#include <wdf.h>
#include <wdmguid.h>
#include "protocol.h"

#define SL_TAG '1LcS'
#define SL_LINE 4096u
#define SL_WAYS 4u
#define SL_STRIPES 64u
#define SL_SLAB_BYTES (16u * 1024u * 1024u)

typedef struct { ULONGLONG key, age; } LINE;
typedef struct { PMDL pages; PUCHAR data; } SLAB;
typedef struct {
    EX_RUNDOWN_REF rundown;
    WDFWAITLOCK control;
    KSPIN_LOCK stripes[SL_STRIPES];
    volatile LONG armed, retired, released, writing;
    volatile LONG64 sequence, clock, used, hits, misses, hit_bytes, invalidations;
    SIZE_T sets;
    ULONGLONG disk_bytes;
    SLAB *slabs;
    SIZE_T slab_count;
    LINE *tags;
    PEPROCESS owner, gui;
    PKEVENT lost, stop;
    PFILE_OBJECT source, parent;
    PVOID source_watch, parent_watch;
} DISK;
typedef struct { LONGLONG seq; ULONGLONG offset; ULONG length; PUCHAR mapped; } READ_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DISK, DiskContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(READ_CONTEXT, ReadContext)
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD SlAddDevice;
EVT_WDF_IO_QUEUE_IO_READ SlRead;
EVT_WDF_REQUEST_COMPLETION_ROUTINE SlReadComplete;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS SlControl;
EVT_WDF_DEVICE_SURPRISE_REMOVAL SlSurprise;
EVT_WDF_DEVICE_D0_EXIT SlD0Exit;
EVT_WDF_DEVICE_RELEASE_HARDWARE SlRelease;

static void retire(DISK *d)
{
    InterlockedExchange(&d->retired, 1);
    InterlockedIncrement64(&d->sequence);
}

static BOOLEAN ready(DISK *d, LONGLONG seq)
{
    LARGE_INTEGER zero = {0};
    return d->armed && !d->retired && !d->writing && d->sequence == seq &&
        !KeReadStateEvent(d->lost) && !KeReadStateEvent(d->stop) &&
        KeWaitForSingleObject(d->owner, Executive, KernelMode, FALSE, &zero) == STATUS_TIMEOUT &&
        (!d->gui || KeWaitForSingleObject(d->gui, Executive, KernelMode, FALSE, &zero) == STATUS_TIMEOUT);
}

static NTSTATUS source_change(PVOID information, PVOID context)
{
    PTARGET_DEVICE_REMOVAL_NOTIFICATION change = information;
    if (IsEqualGUID(&change->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE) ||
        IsEqualGUID(&change->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE))
        retire(context);
    return STATUS_SUCCESS;
}

static void free_binding(DISK *d)
{
    if (d->parent_watch) IoUnregisterPlugPlayNotificationEx(d->parent_watch);
    if (d->source_watch) IoUnregisterPlugPlayNotificationEx(d->source_watch);
    if (d->parent) ObDereferenceObject(d->parent);
    if (d->source) ObDereferenceObject(d->source);
    if (d->stop) ObDereferenceObject(d->stop);
    if (d->lost) ObDereferenceObject(d->lost);
    if (d->gui) ObDereferenceObject(d->gui);
    if (d->owner) ObDereferenceObject(d->owner);
    if (d->slabs) {
        for (SIZE_T i = 0; i < d->slab_count; ++i) {
            SLAB *s = &d->slabs[i];
            if (s->data) MmUnmapLockedPages(s->data, s->pages);
            if (s->pages) { MmFreePagesFromMdl(s->pages); ExFreePool(s->pages); }
        }
        ExFreePoolWithTag(d->slabs, SL_TAG);
    }
    if (d->tags) ExFreePoolWithTag(d->tags, SL_TAG);
    d->parent_watch = d->source_watch = NULL;
    d->parent = d->source = NULL;
    d->gui = d->owner = NULL;
    d->lost = d->stop = NULL; d->slabs = NULL; d->slab_count = 0; d->tags = NULL;
}

static NTSTATUS bind_disk(WDFDEVICE device, DISK *d, const SL_L1_BINDING *b)
{
    if (d->armed || d->retired || d->released) return STATUS_INVALID_DEVICE_STATE;
    if (b->version != SL_L1_VERSION || b->reserved || b->bytes < SL_LINE * SL_WAYS ||
        b->bytes % (SL_LINE * SL_WAYS) || b->bytes > MAXLONGLONG || !b->disk_bytes || b->disk_bytes > MAXLONGLONG)
        return STATUS_INVALID_PARAMETER;
    LUID manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);
    if (!SeSinglePrivilegeCheck(manage, UserMode)) return STATUS_PRIVILEGE_NOT_HELD;
    NTSTATUS status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)b->source_handle,
        FILE_READ_DATA, *IoFileObjectType, UserMode, (PVOID *)&d->source, NULL);
    if (!NT_SUCCESS(status)) goto fail;
    status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)b->parent_handle, 0,
        *IoFileObjectType, UserMode, (PVOID *)&d->parent, NULL);
    if (!NT_SUCCESS(status)) goto fail;
    status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)b->stop_handle, SYNCHRONIZE,
        *ExEventObjectType, UserMode, (PVOID *)&d->stop, NULL);
    if (!NT_SUCCESS(status)) goto fail;
    status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)b->lost_handle, SYNCHRONIZE,
        *ExEventObjectType, UserMode, (PVOID *)&d->lost, NULL);
    if (!NT_SUCCESS(status)) goto fail;
    if (b->gui_process) {
        status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)b->gui_process, SYNCHRONIZE,
            *PsProcessType, UserMode, (PVOID *)&d->gui, NULL);
        if (!NT_SUCCESS(status)) goto fail;
    }
    PDRIVER_OBJECT driver = WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(device));
    status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange, 0, d->source,
        driver, source_change, d, &d->source_watch);
    if (!NT_SUCCESS(status)) goto fail;
    status = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange, 0, d->parent,
        driver, source_change, d, &d->parent_watch);
    if (!NT_SUCCESS(status)) goto fail;
    PHYSICAL_ADDRESS low = {0}, high = {0}, skip = {0};
    high.QuadPart = MAXLONGLONG;
    d->slab_count = (SIZE_T)((b->bytes - 1) / SL_SLAB_BYTES + 1);
    d->slabs = ExAllocatePool2(POOL_FLAG_NON_PAGED, d->slab_count * sizeof(SLAB), SL_TAG);
    if (!d->slabs) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    SIZE_T remaining = (SIZE_T)b->bytes;
    for (SIZE_T i = 0; i < d->slab_count; ++i) {
        SIZE_T bytes = min(remaining, SL_SLAB_BYTES);
        SLAB *s = &d->slabs[i];
        s->pages = MmAllocatePagesForMdlEx(low, high, skip, bytes, MmCached,
            MM_ALLOCATE_FULLY_REQUIRED | MM_ALLOCATE_NO_WAIT);
        if (!s->pages) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
        s->data = MmMapLockedPagesSpecifyCache(s->pages, KernelMode, MmCached, NULL, FALSE,
            NormalPagePriority | MdlMappingNoExecute);
        if (!s->data) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
        remaining -= bytes;
    }
    d->sets = (SIZE_T)b->bytes / (SL_LINE * SL_WAYS);
    d->tags = ExAllocatePool2(POOL_FLAG_NON_PAGED, d->sets * SL_WAYS * sizeof(LINE), SL_TAG);
    if (!d->tags) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    d->disk_bytes = b->disk_bytes;
    d->owner = PsGetCurrentProcess(); ObReferenceObject(d->owner);
    if (d->retired || KeReadStateEvent(d->lost) || KeReadStateEvent(d->stop)) { status = STATUS_DEVICE_NOT_READY; goto fail; }
    InterlockedExchange(&d->armed, 1);
    return STATUS_SUCCESS;
fail:
    free_binding(d);
    return status;
}

static SIZE_T slot_for(DISK *d, ULONGLONG line, SIZE_T set)
{
    SIZE_T first = set * SL_WAYS, victim = first;
    for (SIZE_T i = first; i < first + SL_WAYS; ++i) {
        if (d->tags[i].key == line + 1) return i;
        if (d->tags[i].age < d->tags[victim].age) victim = i;
    }
    return victim;
}

static PUCHAR line_data(DISK *d, SIZE_T slot)
{
    SIZE_T byte = ((slot % SL_WAYS) * d->sets + slot / SL_WAYS) * SL_LINE;
    return d->slabs[byte / SL_SLAB_BYTES].data + byte % SL_SLAB_BYTES;
}

/* The engine brackets each actual write, including SCSI requests that bypass
 * disk.sys. An overlapping read already in flight cannot refill old bytes. */
static NTSTATUS begin_write(DISK *d, const SL_L1_RANGE *range)
{
    if (!range->bytes || range->offset > d->disk_bytes || range->bytes > d->disk_bytes - range->offset)
        return STATUS_INVALID_PARAMETER;
    if (d->writing) return STATUS_DEVICE_BUSY;
    InterlockedExchange(&d->writing, 1);
    InterlockedIncrement64(&d->sequence);
    ULONGLONG first = range->offset / SL_LINE, last = (range->offset + range->bytes - 1) / SL_LINE;
    SIZE_T sets = (SIZE_T)min(last - first + 1, d->sets);
    for (SIZE_T n = 0; n < sets; ++n) {
        SIZE_T set = (SIZE_T)((first + n) % d->sets);
        KIRQL irql;
        KeAcquireSpinLock(&d->stripes[set % SL_STRIPES], &irql);
        for (SIZE_T i = set * SL_WAYS; i < (set + 1) * SL_WAYS; ++i) {
            ULONGLONG key = d->tags[i].key;
            if (key > first && key <= last + 1) {
                d->tags[i] = (LINE){0}; InterlockedDecrement64(&d->used);
            }
        }
        KeReleaseSpinLock(&d->stripes[set % SL_STRIPES], irql);
    }
    InterlockedIncrement64(&d->invalidations);
    return STATUS_SUCCESS;
}

NTSTATUS SlControl(WDFDEVICE device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    if (code != SL_L1_BIND && code != SL_L1_BEGIN_WRITE && code != SL_L1_END_WRITE &&
        code != SL_L1_QUERY && code != SL_L1_RETIRE) {
        IoSkipCurrentIrpStackLocation(irp);
        return WdfDeviceWdmDispatchPreprocessedIrp(device, irp);
    }
    NTSTATUS status = STATUS_ACCESS_DENIED;
    ULONG_PTR bytes = 0;
    DISK *d = DiskContext(device);
    if (irp->RequestorMode == UserMode && KeGetCurrentIrql() == PASSIVE_LEVEL &&
        IoGetRequestorProcess(irp) == PsGetCurrentProcess() && ExAcquireRundownProtection(&d->rundown)) {
        WdfWaitLockAcquire(d->control, NULL);
        PVOID buffer = irp->AssociatedIrp.SystemBuffer;
        ULONG in = stack->Parameters.DeviceIoControl.InputBufferLength;
        ULONG out = stack->Parameters.DeviceIoControl.OutputBufferLength;
        if (code == SL_L1_BIND) {
            status = in == sizeof(SL_L1_BINDING) && buffer ? bind_disk(device, d, buffer) : STATUS_INVALID_PARAMETER;
        } else if (d->armed && d->owner == PsGetCurrentProcess()) {
            status = STATUS_INVALID_PARAMETER;
            if (code == SL_L1_QUERY && buffer && out >= sizeof(SL_L1_STATS)) {
                SL_L1_STATS stats = {d->sets * SL_WAYS * SL_LINE, d->used * SL_LINE, d->hits,
                    d->misses, d->hit_bytes, d->invalidations};
                RtlCopyMemory(buffer, &stats, sizeof stats); bytes = sizeof stats; status = STATUS_SUCCESS;
            } else if (code == SL_L1_RETIRE) {
                retire(d); status = STATUS_SUCCESS;
            } else if (code == SL_L1_BEGIN_WRITE && in == sizeof(SL_L1_RANGE) && buffer) {
                status = begin_write(d, buffer);
            } else if (code == SL_L1_END_WRITE && d->writing) {
                InterlockedIncrement64(&d->sequence);
                InterlockedExchange(&d->writing, 0);
                status = STATUS_SUCCESS;
            }
        }
        WdfWaitLockRelease(d->control);
        ExReleaseRundownProtection(&d->rundown);
    }
    irp->IoStatus.Status = status; irp->IoStatus.Information = bytes;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static PUCHAR output_for(WDFREQUEST request, ULONG length)
{
    PMDL mdl;
    if (!NT_SUCCESS(WdfRequestRetrieveOutputWdmMdl(request, &mdl)) || mdl->Next ||
        MmGetMdlByteCount(mdl) < length) return NULL;
    return MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
}

static void forward(WDFDEVICE device, WDFREQUEST request)
{
    WDF_REQUEST_SEND_OPTIONS options;
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(device), &options))
        WdfRequestComplete(request, WdfRequestGetStatus(request));
}

VOID SlRead(WDFQUEUE queue, WDFREQUEST request, size_t length)
{
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    DISK *d = DiskContext(device);
    if (!d->armed || !length || length > MAXULONG || !ExAcquireRundownProtection(&d->rundown)) {
        forward(device, request); return;
    }
    WDF_REQUEST_PARAMETERS args;
    WDF_REQUEST_PARAMETERS_INIT(&args); WdfRequestGetParameters(request, &args);
    ULONGLONG start = (ULONGLONG)args.Parameters.Read.DeviceOffset;
    LONGLONG seq = InterlockedCompareExchange64(&d->sequence, 0, 0);
    PUCHAR out = NULL;
    if (start <= d->disk_bytes && length <= d->disk_bytes - start && ready(d, seq))
        out = output_for(request, (ULONG)length);
    if (!out) {
        ExReleaseRundownProtection(&d->rundown); forward(device, request); return;
    }
    size_t pos = 0;
    while (pos < length) {
        ULONGLONG at = start + pos, line = at / SL_LINE;
        SIZE_T set = (SIZE_T)(line % d->sets), within = (SIZE_T)(at % SL_LINE);
        SIZE_T take = min(length - pos, SL_LINE - within);
        KIRQL irql;
        KeAcquireSpinLock(&d->stripes[set % SL_STRIPES], &irql);
        SIZE_T i = slot_for(d, line, set);
        BOOLEAN hit = d->tags[i].key == line + 1;
        if (hit) {
            RtlCopyMemory(out + pos, line_data(d, i) + within, take);
            d->tags[i].age = InterlockedIncrement64(&d->clock);
        }
        KeReleaseSpinLock(&d->stripes[set % SL_STRIPES], irql);
        if (!hit) break;
        pos += take;
    }
    if (pos == length && ready(d, seq)) {
        InterlockedIncrement64(&d->hits); InterlockedAdd64(&d->hit_bytes, length);
        ExReleaseRundownProtection(&d->rundown);
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, length);
        return;
    }
    InterlockedIncrement64(&d->misses);
    READ_CONTEXT *r = ReadContext(request);
    r->offset = start; r->length = (ULONG)length; r->seq = seq; r->mapped = out;
    WdfRequestFormatRequestUsingCurrentType(request);
    WdfRequestSetCompletionRoutine(request, SlReadComplete, d);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(device), WDF_NO_SEND_OPTIONS)) {
        ExReleaseRundownProtection(&d->rundown);
        WdfRequestComplete(request, WdfRequestGetStatus(request));
    }
}

VOID SlReadComplete(WDFREQUEST request, WDFIOTARGET target, PWDF_REQUEST_COMPLETION_PARAMS result,
    WDFCONTEXT context)
{
    UNREFERENCED_PARAMETER(target);
    DISK *d = context; READ_CONTEXT *r = ReadContext(request);
    ULONG_PTR done = result->IoStatus.Information;
    if (NT_SUCCESS(result->IoStatus.Status) && done <= r->length && done >= SL_LINE && ready(d, r->seq)) {
        PUCHAR out = r->mapped;
        SIZE_T pos = (SIZE_T)((SL_LINE - r->offset % SL_LINE) % SL_LINE);
        for (; out && pos + SL_LINE <= done; pos += SL_LINE) {
            ULONGLONG line = (r->offset + pos) / SL_LINE;
            SIZE_T set = (SIZE_T)(line % d->sets);
            KIRQL irql;
            KeAcquireSpinLock(&d->stripes[set % SL_STRIPES], &irql);
            BOOLEAN current = d->sequence == r->seq && !d->writing && !d->retired;
            if (current) {
                SIZE_T i = slot_for(d, line, set);
                if (!d->tags[i].key) InterlockedIncrement64(&d->used);
                RtlCopyMemory(line_data(d, i), out + pos, SL_LINE);
                d->tags[i].key = line + 1; d->tags[i].age = InterlockedIncrement64(&d->clock);
            }
            KeReleaseSpinLock(&d->stripes[set % SL_STRIPES], irql);
            if (!current) break;
        }
    }
    ExReleaseRundownProtection(&d->rundown);
    WdfRequestCompleteWithInformation(request, result->IoStatus.Status, done);
}

VOID SlSurprise(WDFDEVICE device) { retire(DiskContext(device)); }
NTSTATUS SlD0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    DISK *d = DiskContext(device);
    if (d->armed) retire(d);
    return STATUS_SUCCESS;
}
NTSTATUS SlRelease(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    DISK *d = DiskContext(device);
    if (!InterlockedExchange(&d->released, 1)) {
        retire(d); ExWaitForRundownProtectionRelease(&d->rundown);
        free_binding(d);
    }
    return STATUS_SUCCESS;
}

NTSTATUS SlAddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceSurpriseRemoval = SlSurprise; pnp.EvtDeviceD0Exit = SlD0Exit;
    pnp.EvtDeviceReleaseHardware = SlRelease; WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    NTSTATUS status = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, SlControl, IRP_MJ_DEVICE_CONTROL, NULL, 0);
    if (!NT_SUCCESS(status)) return status;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, READ_CONTEXT);
    WdfDeviceInitSetRequestAttributes(init, &attr);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DISK);
    WDFDEVICE device;
    status = WdfDeviceCreate(&init, &attr, &device);
    if (!NT_SUCCESS(status)) return status;
    DISK *d = DiskContext(device);
    ExInitializeRundownProtection(&d->rundown);
    for (ULONG i = 0; i < SL_STRIPES; ++i) KeInitializeSpinLock(&d->stripes[i]);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr); attr.ParentObject = device;
    status = WdfWaitLockCreate(&attr, &d->control);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG config;
    WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchParallel);
    config.EvtIoRead = SlRead;
    WDFQUEUE reads;
    status = WdfIoQueueCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &reads);
    if (!NT_SUCCESS(status)) return status;
    return WdfDeviceConfigureRequestDispatching(device, reads, WdfRequestTypeRead);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, SlAddDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
