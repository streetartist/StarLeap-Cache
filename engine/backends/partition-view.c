#include "partition-source.h"
#include <string.h>

#pragma pack(push,1)
struct gpt_header {
    char signature[8];
    uint32_t revision, size, checksum, reserved;
    uint64_t self, other, first, last;
    GUID guid;
    uint64_t entries;
    uint32_t count, entry_size, entry_crc;
};
struct gpt_entry {
    GUID type, id;
    uint64_t first, last, attributes;
    WCHAR name[36];
};
#pragma pack(pop)
_Static_assert(sizeof(struct gpt_header)==92 && sizeof(struct gpt_entry)==128,"GPT ABI");
static BYTE *head,*tail;
static uint64_t tail_start;

static uint32_t crc32(const void *data, size_t bytes)
{
    uint32_t crc=UINT32_MAX;
    const BYTE *p=data;
    while(bytes--) {
        crc^=*p++;
        for(unsigned bit=0;bit<8;++bit) crc=(crc>>1) ^ (0xedb88320u & (0u-(crc&1u)));
    }
    return ~crc;
}

bool partition_view_init(GUID disk, unsigned sector, uint64_t length)
{
    if ((sector!=512 && sector!=4096) || !length || length%sector || length>INT64_MAX-2*SL_VIEW_GAP) return false;
    head=VirtualAlloc(NULL,2*SL_VIEW_GAP,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    if (!head) return false;
    tail=head+SL_VIEW_GAP; tail_start=SL_VIEW_GAP+length;
    uint64_t blocks=(tail_start+SL_VIEW_GAP)/sector, last=blocks-1;
    const size_t table_bytes=128*sizeof(struct gpt_entry);
    uint32_t span=last>UINT32_MAX?UINT32_MAX:(uint32_t)last, start=1;
    BYTE *mbr=head+446;
    mbr[2]=2; mbr[4]=0xee; mbr[5]=mbr[6]=mbr[7]=0xff;
    memcpy(mbr+8,&start,4); memcpy(mbr+12,&span,4); head[510]=0x55;head[511]=0xaa;
    struct gpt_entry e={.type={0xebd0a0a2,0xb9e5,0x4433,{0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7}},
        .id=disk,.first=SL_VIEW_GAP/sector,.last=tail_start/sector-1,.name=L"StarLeap"};
    e.id.Data1^=0x53746172u;
    memcpy(head+2*sector,&e,sizeof e);
    memcpy(tail+SL_VIEW_GAP-sector-table_bytes,head+2*sector,table_bytes);
    struct gpt_header g={.signature="EFI PART",.revision=0x10000,.size=sizeof g,.self=1,.other=last,
        .first=2+table_bytes/sector,.last=last-1-table_bytes/sector,.guid=disk,.entries=2,
        .count=128,.entry_size=sizeof e,.entry_crc=crc32(head+2*sector,table_bytes)};
    g.checksum=crc32(&g,sizeof g);memcpy(head+sector,&g,sizeof g);
    g.self=last;g.other=1;g.entries=last-table_bytes/sector;g.checksum=0;
    g.checksum=crc32(&g,sizeof g);memcpy(tail+SL_VIEW_GAP-sector,&g,sizeof g);
    return true;
}

void partition_view_close(void)
{
    if(head) VirtualFree(head,0,MEM_RELEASE);
    head=tail=NULL;
}

void partition_view_read(uint64_t address,unsigned bytes,void *buffer)
{
    const BYTE *src=address<SL_VIEW_GAP?head+address:tail+(address-tail_start);
    memcpy(buffer,src,bytes);
}
