#include "partition-source.h"
#include <winioctl.h>
#include <rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static const GUID basic_data = {0xebd0a0a2,0xb9e5,0x4433,{0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7}};

bool partition_parse(const char *selection, struct partition_id *id)
{
    if (!selection || strlen(selection) < 40 || selection[36] != ',') return false;
    char uuid[37]; memcpy(uuid, selection, 36); uuid[36] = 0;
    if (UuidFromStringA((RPC_CSTR)uuid, &id->volume) != RPC_S_OK) return false;
    const char *offset = selection + 37;
    size_t digits = strspn(offset, "0123456789");
    if (!digits || offset[digits] != ',') return false;
    const char *size = offset + digits + 1;
    if (!*size || strspn(size,"0123456789") != strlen(size)) return false;
    errno = 0; id->offset = strtoull(offset, NULL, 10); id->bytes = strtoull(size, NULL, 10);
    return errno != ERANGE && id->offset && id->bytes && id->bytes <= INT64_MAX - 2 * SL_VIEW_GAP;
}

static bool extent(HANDLE h, DISK_EXTENT *out)
{
    VOLUME_DISK_EXTENTS e = {0}; DWORD n;
    if (!DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &e, sizeof e, &n, NULL) ||
        n < sizeof e || e.NumberOfDiskExtents != 1) return false;
    *out = e.Extents[0];
    return true;
}

bool partition_on_disk(HANDLE volume, const struct partition_id *id, DWORD disk_number)
{
    DISK_EXTENT e;
    return extent(volume,&e) && (disk_number == MAXDWORD || e.DiskNumber == disk_number) &&
        e.StartingOffset.QuadPart == id->offset && e.ExtentLength.QuadPart == id->bytes;
}

bool partition_present(HANDLE volume, const struct partition_id *id)
{
    return partition_on_disk(volume, id, MAXDWORD);
}

static bool identify_disk(const DISK_EXTENT *e, struct mobile_id *id, GUID *part, bool writable)
{
    wchar_t path[48]; swprintf(path,_countof(path),L"\\\\.\\PhysicalDrive%lu",e->DiskNumber);
    HANDLE disk = CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    if (disk == INVALID_HANDLE_VALUE) return false;
    DWORD n; bool ok = false;
    STORAGE_PROPERTY_QUERY query = {.PropertyId=StorageDeviceProperty};
    union { STORAGE_DEVICE_DESCRIPTOR desc; BYTE raw[4096]; } dev;
    DISK_GEOMETRY_EX geo;
    DRIVE_LAYOUT_INFORMATION_EX *layout = NULL;
    if (!DeviceIoControl(disk,IOCTL_STORAGE_QUERY_PROPERTY,&query,sizeof query,&dev,sizeof dev,&n,NULL) ||
        n < sizeof dev.desc) goto done;
    id->bus = dev.desc.BusType;
    if (id->bus != BusTypeUsb && id->bus != BusTypeFileBackedVirtual && id->bus != BusTypeNvme &&
        id->bus != BusTypeAta && id->bus != BusTypeSata && id->bus != BusTypeScsi && id->bus != BusTypeSas &&
        id->bus != BusTypeRAID) goto done;
    DWORD pos = dev.desc.SerialNumberOffset;
    if (pos && pos < n) {
        char *start = (char *)dev.raw + pos, *end = memchr(start,0,n-pos);
        if (!end || end-start >= sizeof id->serial) goto done;
        while (start < end && *start == ' ') ++start;
        while (end > start && end[-1] == ' ') --end;
        memcpy(id->serial,start,end-start);
    }
    /* Never bind our own virtual frontend as a source. */
    pos = dev.desc.VendorIdOffset;
    if (pos && pos < n && n-pos >= 6 && !_strnicmp((char *)dev.raw+pos,"WinSpd",6)) goto done;
    if (!DeviceIoControl(disk,IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,NULL,0,&geo,sizeof geo,&n,NULL)) goto done;
    id->bytes=geo.DiskSize.QuadPart; id->sector=geo.Geometry.BytesPerSector;
    if ((id->sector!=512 && id->sector!=4096) || e->StartingOffset.QuadPart<=0 ||
        e->ExtentLength.QuadPart<=0 || e->StartingOffset.QuadPart%id->sector || e->ExtentLength.QuadPart%id->sector ||
        (uint64_t)e->StartingOffset.QuadPart>id->bytes || (uint64_t)e->ExtentLength.QuadPart>id->bytes-e->StartingOffset.QuadPart) goto done;
    for (DWORD size=4096; size<=1048576; size*=2) {
        free(layout); layout=malloc(size);
        if (!layout) goto done;
        if (DeviceIoControl(disk,IOCTL_DISK_GET_DRIVE_LAYOUT_EX,NULL,0,layout,size,&n,NULL)) break;
        if (GetLastError()!=ERROR_INSUFFICIENT_BUFFER && GetLastError()!=ERROR_MORE_DATA) goto done;
        if (size==1048576) goto done;
    }
    size_t head=offsetof(DRIVE_LAYOUT_INFORMATION_EX,PartitionEntry);
    if (n<head || layout->PartitionCount>(n-head)/sizeof(PARTITION_INFORMATION_EX)) goto done;
    if (layout->PartitionStyle==PARTITION_STYLE_GPT) id->gpt=layout->Gpt.DiskId;
    else if (layout->PartitionStyle==PARTITION_STYLE_MBR && layout->Mbr.Signature) id->signature=layout->Mbr.Signature;
    else goto done;
    for (DWORD i=0;i<layout->PartitionCount;++i) {
        const PARTITION_INFORMATION_EX *p=&layout->PartitionEntry[i];
        if (p->StartingOffset.QuadPart!=e->StartingOffset.QuadPart || p->PartitionLength.QuadPart!=e->ExtentLength.QuadPart ||
            p->PartitionStyle!=layout->PartitionStyle) continue;
        if (p->PartitionStyle==PARTITION_STYLE_GPT) {
            if (memcmp(&p->Gpt.PartitionType,&basic_data,sizeof basic_data) ||
                (p->Gpt.Attributes & (UINT64_C(0x6000000000000001) | (writable?UINT64_C(0x1000000000000000):0)))) goto done;
            *part=p->Gpt.PartitionId;
        } else {
            BYTE type=p->Mbr.PartitionType;
            if ((p->Mbr.BootIndicator && id->bus!=BusTypeUsb && id->bus!=BusTypeFileBackedVirtual) ||
                (type!=7 && type!=6 && type!=0xb && type!=0xc && type!=0xe)) goto done;
        }
        ok=true; break;
    }
done:
    free(layout); CloseHandle(disk); return ok;
}

static bool path_volume(const wchar_t *path, wchar_t *volume)
{
    wchar_t root[32768];
    return GetVolumePathNameW(path,root,_countof(root)) && GetVolumeNameForVolumeMountPointW(root,volume,MAX_PATH);
}

HANDLE partition_open(struct partition_id *id, struct mobile_id *parent, bool known,
    bool writable, bool lock, const char *expected_disk, bool *device_write_through)
{
    RPC_WSTR uuid=NULL;
    if (UuidToStringW(&id->volume,&uuid)!=RPC_S_OK) return INVALID_HANDLE_VALUE;
    wchar_t path[MAX_PATH], system[MAX_PATH], cwd[32768], owner[MAX_PATH], fs[40];
    swprintf(path,_countof(path),L"\\\\?\\Volume{%ls}\\",uuid); RpcStringFreeW(&uuid);
    DWORD serial,n,cwd_len=GetCurrentDirectoryW(_countof(cwd),cwd);
    if (!GetWindowsDirectoryW(system,_countof(system)) || !path_volume(system,owner) || !_wcsicmp(path,owner) ||
        !cwd_len || cwd_len>=_countof(cwd) || !path_volume(cwd,owner) || !_wcsicmp(path,owner) ||
        !GetVolumeInformationW(path,NULL,0,&serial,NULL,NULL,fs,_countof(fs)) ||
        (_wcsicmp(fs,L"NTFS") && _wcsicmp(fs,L"exFAT") && _wcsicmp(fs,L"FAT32") && _wcsicmp(fs,L"FAT"))) return INVALID_HANDLE_VALUE;
    path[wcslen(path)-1]=0;
    HANDLE h=mobile_open_data(path, FILE_SHARE_READ | FILE_SHARE_WRITE, writable, device_write_through);
    if (h==INVALID_HANDLE_VALUE) return h;
    DISK_EXTENT e; struct mobile_id actual={0}; GUID part={0};
    if (!extent(h,&e) || e.StartingOffset.QuadPart!=id->offset || e.ExtentLength.QuadPart!=id->bytes ||
        !identify_disk(&e,&actual,&part,writable) || (expected_disk && !starleap_selected_source(&actual,expected_disk)) ||
        (known && (serial!=id->fs_serial || memcmp(&id->partition,&part,sizeof part) || actual.bytes!=parent->bytes ||
        actual.bus!=parent->bus || actual.sector!=parent->sector || actual.signature!=parent->signature ||
        memcmp(&actual.gpt,&parent->gpt,sizeof actual.gpt) || strcmp(actual.serial,parent->serial)))) goto refuse;
    if (lock) {
        if (!DeviceIoControl(h,FSCTL_LOCK_VOLUME,NULL,0,NULL,0,&n,NULL)) {
            fprintf(stderr,"VOLUME-BUSY win32=%lu\n",GetLastError()); goto refuse;
        }
        if (!partition_present(h,id) || !DeviceIoControl(h,FSCTL_DISMOUNT_VOLUME,NULL,0,NULL,0,&n,NULL) ||
            !DeviceIoControl(h,FSCTL_ALLOW_EXTENDED_DASD_IO,NULL,0,NULL,0,&n,NULL)) goto refuse;
    }
    id->partition=part; id->fs_serial=serial; *parent=actual; return h;
refuse:
    CloseHandle(h); return INVALID_HANDLE_VALUE;
}
