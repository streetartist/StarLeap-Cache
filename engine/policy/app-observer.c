/* One real-time, process-scoped ETW consumer per active cache. The application
 * list is updated over the parent's standard input. Registered programs are
 * never launched, suspended, or terminated by this observer. */
#include "app-learning.h"
#include <rpc.h>
#include <tdh.h>
#include <wchar.h>
#include <stddef.h>

enum { key_len=64, active_limit=16, pending_limit=128, path_chars=2048 };
static const GUID process_guid={0x3d6fa8d0,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
static const GUID thread_guid={0x3d6fa8d1,0xfe05,0x11d0,{0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
static const GUID image_guid={0x2cb15d1d,0x5fc1,0x11d2,{0xab,0xe1,0x00,0xa0,0xc9,0x11,0xf5,0x18}};
static const GUID loss_guid={0x6a399ae0,0x4bc6,0x4de9,{0x87,0x0b,0x36,0x57,0xf8,0x94,0x7e,0x7e}};

struct observed_app {
    struct observed_app *next;
    char key[key_len+1];
    wchar_t exe[path_chars],nt[path_chars],sample[96],plan[96];
    struct selection filter;
    struct profile identity;
    DWORD seen,learned;
};
struct run {
    struct capture *capture;
    struct observed_app *app;
    DWORD version[7];
    ULONGLONG started,ended,finish_at;
};
struct pending {
    DWORD pid,tids[32],count;
    ULONGLONG latest;
    BOOL born;
    wchar_t basename[MAX_PATH];
    struct observed_app *image;
};
struct prior_header {
    char magic[8],serial[starleap_serial_size];
    DWORD version[7],seen,lines;
};
struct session_properties { EVENT_TRACE_PROPERTIES info; wchar_t name[128]; };
struct observer {
    CRITICAL_SECTION lock;
    HANDLE quit;
    TRACEHANDLE trace,reader;
    struct session_properties properties;
    DWORD session;
    unsigned disk;
    uint64_t capacity;
    char serial[starleap_serial_size];
    struct observed_app *apps;
    struct run runs[active_limit];
    struct pending pids[pending_limit];
    ULONG losses;
    BOOL stopping;
};
static DWORD u32(const BYTE *p) { DWORD v;memcpy(&v,p,4);return v; }
static ULONGLONG wall_time(void) {
    FILETIME t; GetSystemTimeAsFileTime(&t); return ((ULONGLONG)t.dwHighDateTime<<32)|t.dwLowDateTime;
}
static int hex_digit(char c) {
    if(c>='0'&&c<='9') return c-'0';
    if(c>='a'&&c<='f') return c-'a'+10;
    return -1;
}
static BOOL decode(const char *hex,wchar_t *out,int size) {
    char buffer[path_chars*4]; size_t n=strlen(hex);
    if(!n||(n&1)||n/2>=sizeof buffer) return FALSE;
    for(size_t i=0;i<n;i+=2) {
        int a=hex_digit(hex[i]),b=hex_digit(hex[i+1]);
        if(a<0||b<0||!(a||b)) return FALSE;
        buffer[i/2]=(char)(a*16+b);
    }
    buffer[n/2]=0;
    return MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,buffer,-1,out,size)>0;
}
static BOOL valid_key(const char *key) {
    return key&&strlen(key)==key_len&&strspn(key,"0123456789abcdef")==key_len;
}
static const wchar_t *base(const wchar_t *s) { const wchar_t *p=wcsrchr(s,L'\\');return p?p+1:s; }
static void state(const struct observed_app *a,const char *status) {
    printf("AUTO %s %s %lu %lu\n",a->key,status,a->seen,a->learned);
}
static BOOL transfer(HANDLE h,void *data,DWORD bytes,BOOL write) {
    DWORD done=0; BOOL ok=write?WriteFile(h,data,bytes,&done,NULL):ReadFile(h,data,bytes,&done,NULL);
    return ok&&done==bytes;
}
/* Publish files in the private generation directory only after successful flushing. */
static BOOL publish(const wchar_t *file,const void *head,DWORD head_size,const void *tail,DWORD tail_size) {
    wchar_t tmp[MAX_PATH];
    if(!GetTempFileNameW(L".",L"sla",0,tmp)) return FALSE;
    HANDLE h=CreateFileW(tmp,GENERIC_WRITE,0,NULL,TRUNCATE_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    BOOL ok=h!=INVALID_HANDLE_VALUE;
    if(ok) {
        ok=transfer(h,(void *)head,head_size,TRUE)&&(!tail_size||transfer(h,(void *)tail,tail_size,TRUE))&&FlushFileBuffers(h);
        CloseHandle(h);
    }
    if(ok) ok=MoveFileExW(tmp,file,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
    if(!ok) DeleteFileW(tmp);
    return ok;
}
static BOOL previous(const struct observed_app *a,struct prior_header *h,uint32_t **lines) {
    HANDLE file=CreateFileW(a->sample,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(file==INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER size; BY_HANDLE_FILE_INFORMATION info;
    BOOL ok=GetFileInformationByHandle(file,&info)&&!(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))&&
        GetFileSizeEx(file,&size)&&transfer(file,h,sizeof *h,FALSE)&&!memcmp(h->magic,"SLCAUTO1",8)&&
        !memcmp(h->serial,a->identity.serial,sizeof h->serial)&&!memcmp(h->version,a->identity.app_version,sizeof h->version)&&
        h->lines&&h->lines<=capture_limit&&size.QuadPart==(LONGLONG)(sizeof *h+h->lines*sizeof(uint32_t));
    if(ok&&lines) {
        *lines=malloc(h->lines*sizeof **lines);
        ok=*lines&&transfer(file,*lines,h->lines*sizeof **lines,FALSE);
        if(!ok) {free(*lines);*lines=NULL;}
    }
    CloseHandle(file); return ok;
}
static BOOL version(struct observed_app *a) {
    DWORD v[7]; if(!get_app_version(a->exe,v)) return FALSE;
    if(memcmp(v,a->identity.app_version,sizeof v)) {
        memcpy(a->identity.app_version,v,sizeof v);
        struct prior_header h;struct profile plan;
        a->seen=previous(a,&h,NULL)?h.seen:0;
        a->learned=load_profile(a->plan,&a->identity,&plan)?plan.count:0;
    }
    return TRUE;
}
static BOOL save_run(struct run *run) {
    struct capture *c=run->capture;struct observed_app *a=run->app;
    if(c->overflow||!c->lines||!version(a)||memcmp(run->version,a->identity.app_version,sizeof run->version)) return FALSE;
    struct prior_header h={0}; uint32_t *lines=NULL;
    struct profile p=a->identity;
    if(previous(a,&h,&lines)) {
        for(DWORD i=0;i<h.lines&&p.count<max_plan_lines;i++)
            if(*find_line(c,lines[i])) p.lines[p.count++]=lines[i];
        free(lines);
    }
    memcpy(h.magic,"SLCAUTO1",8);memcpy(h.serial,p.serial,sizeof h.serial);memcpy(h.version,p.app_version,sizeof h.version);
    h.lines=c->lines;h.seen=a->seen==MAXDWORD?MAXDWORD:a->seen+1;
    if(!publish(a->sample,&h,sizeof h,c->order,h.lines*sizeof c->order[0])) return FALSE;
    a->seen=h.seen;
    if(p.count) { if(!publish(a->plan,&p,sizeof p,NULL,0)) return FALSE; a->learned=p.count; }
    return TRUE;
}
static void finish(struct run *r,BOOL valid) {
    if(!r->capture) return;
    BOOL empty=!r->capture->lines;
    BOOL ok=valid&&save_run(r);
    state(r->app,ok?"SAVED":(valid&&empty?"EMPTY":"RETRY"));
    free(r->capture);memset(r,0,sizeof *r);
}
static struct pending *pid_entry(struct observer *o,DWORD pid,BOOL create,ULONGLONG timestamp) {
    struct pending *oldest=&o->pids[0];
    for(unsigned i=0;i<pending_limit;i++) {
        if(o->pids[i].pid==pid) return &o->pids[i];
        if(o->pids[i].latest<oldest->latest) oldest=&o->pids[i];
    }
    if(!create) return NULL;
    memset(oldest,0,sizeof *oldest);oldest->pid=pid;oldest->latest=timestamp;return oldest;
}
static void begin(struct observer *o,struct pending *p,struct observed_app *a,ULONGLONG time) {
    if(!p->born||_wcsicmp(base(a->exe),p->basename)) return;
    struct run *slot=NULL;
    for(unsigned i=0;i<active_limit;i++) {
        struct run *r=&o->runs[i];
        if(r->capture&&r->capture->pid==p->pid) {
            if(!r->ended) return;
            finish(r,TRUE);
        }
        if(!r->capture&&!slot) slot=r;
    }
    if(!slot||!version(a)) {state(a,"RETRY");return;}
    slot->capture=calloc(1,sizeof *slot->capture);if(!slot->capture) {state(a,"RETRY");return;}
    slot->app=a;slot->started=time;memcpy(slot->version,a->identity.app_version,sizeof slot->version);
    struct capture *c=slot->capture;c->disk=o->disk;c->pid=p->pid;c->capacity=o->capacity;c->quiet=TRUE;
    c->selection=a->filter.folder[0]?&a->filter:NULL;
    memcpy(c->tids,p->tids,p->count*sizeof p->tids[0]);c->threads=p->count;
    if(a->learned) state(a,"WARM");
    state(a,"RUN");p->pid=0;p->latest=0;
}
static BOOL process_name(EVENT_RECORD *event,wchar_t *name,size_t size) {
    PROPERTY_DATA_DESCRIPTOR prop={.PropertyName=(ULONGLONG)(ULONG_PTR)L"ImageFileName",.ArrayIndex=ULONG_MAX};
    ULONG bytes=0; char image[path_chars*2]={0};
    if(TdhGetPropertySize(event,0,NULL,1,&prop,&bytes)!=ERROR_SUCCESS||!bytes||bytes>=sizeof image||
       TdhGetProperty(event,0,NULL,1,&prop,bytes,(PBYTE)image)!=ERROR_SUCCESS) return FALSE;
    return MultiByteToWideChar(CP_ACP,0,image,-1,name,(int)size)>0;
}
static BOOL same_path(const struct observed_app *a,const wchar_t *path) {
    if(!_wcsnicmp(path,L"\\??\\",4)||!_wcsnicmp(path,L"\\\\?\\",4)) path+=4;
    return !_wcsicmp(a->exe,path)||!_wcsicmp(a->nt,path);
}
static void process_event(struct observer *o,EVENT_RECORD *e,unsigned op,int pointer,ULONGLONG at) {
    if(e->UserDataLength<pointer+12) return;
    const BYTE *d=e->UserData;DWORD pid=u32(d+pointer);
    if(u32(d+pointer+8)!=o->session||!pid) return;
    if(op==2) {
        for(unsigned i=0;i<active_limit;i++) {
            struct run *r=&o->runs[i];
            if(r->capture&&r->capture->pid==pid) {r->ended=at;r->finish_at=GetTickCount64()+1100;}
        }
        struct pending *p=pid_entry(o,pid,FALSE,at);if(p) memset(p,0,sizeof *p);
        return;
    }
    if(op!=1) return;
    wchar_t image[path_chars];
    if(!process_name(e,image,_countof(image))) return;
    const wchar_t *filename=base(image);
    for(struct observed_app *a=o->apps;a;a=a->next) if(!_wcsicmp(filename,base(a->exe))) {
        struct pending *p=pid_entry(o,pid,TRUE,at);p->born=TRUE;p->latest=at;
        if(wcslen(filename)>=_countof(p->basename)) return;
        wcscpy(p->basename,filename);
        if(p->image) {begin(o,p,p->image,at);return;}
        wchar_t path[path_chars]={0};DWORD len=_countof(path);
        HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
        if(h) {
            FILETIME birth,exit,kernel,user;
            if(GetProcessTimes(h,&birth,&exit,&kernel,&user)&&((((ULONGLONG)birth.dwHighDateTime<<32)|birth.dwLowDateTime)<=at+100000)&&
                QueryFullProcessImageNameW(h,0,path,&len)) { /* verify the running executable's full path */ }
            else path[0]=0;
            CloseHandle(h);
        }
        for(struct observed_app *m=o->apps;m;m=m->next) if(same_path(m,image)||(path[0]&&same_path(m,path))) {begin(o,p,m,at);break;}
        break;
    }
}
static void WINAPI event_callback(EVENT_RECORD *e) {
    struct observer *o=e->UserContext; unsigned op=e->EventHeader.EventDescriptor.Opcode;
    ULONGLONG at=e->EventHeader.TimeStamp.QuadPart;
    int pointer=(e->EventHeader.Flags&EVENT_HEADER_FLAG_32_BIT_HEADER)?4:8;
    EnterCriticalSection(&o->lock);
    if(o->stopping||!o->apps) goto done;
    if(IsEqualGUID(&e->EventHeader.ProviderId,&process_guid)) {
        process_event(o,e,op,pointer,at);goto done;
    }
    const BYTE *d=e->UserData;
    if(IsEqualGUID(&e->EventHeader.ProviderId,&image_guid)) {
        size_t offset=3*pointer+32;
        if(op!=10||e->EventHeader.EventDescriptor.Version<2||e->UserDataLength<offset+2) goto done;
        const wchar_t *file=(const wchar_t *)(d+offset);
        if(!wmemchr(file,0,(e->UserDataLength-offset)/2)) goto done;
        for(struct observed_app *a=o->apps;a;a=a->next) if(same_path(a,file)) {
            DWORD pid=u32(d+2*pointer);
            for(unsigned i=0;i<active_limit;i++) if(o->runs[i].capture&&o->runs[i].capture->pid==pid&&!o->runs[i].ended) goto done;
            struct pending *p=pid_entry(o,pid,TRUE,at);p->image=a;p->latest=at;begin(o,p,a,at);break;
        }
        goto done;
    }
    if(IsEqualGUID(&e->EventHeader.ProviderId,&loss_guid)) {
        for(unsigned i=0;i<active_limit;i++) finish(&o->runs[i],FALSE);
        goto done;
    }
    if(IsEqualGUID(&e->EventHeader.ProviderId,&thread_guid)&&op==1&&e->UserDataLength>=8) {
        struct pending *p=pid_entry(o,u32(d),FALSE,at);
        if(p&&p->count<_countof(p->tids)) p->tids[p->count++]=u32(d+4);
    }
    for(unsigned i=0;i<active_limit;i++) {
        struct run *r=&o->runs[i];
        if(r->capture&&at>=r->started&&at-r->started<=200000000ULL&&(!r->ended||at<=r->ended)) capture_one(r->capture,e);
    }
done:
    LeaveCriticalSection(&o->lock);
}
static DWORD WINAPI consume(void *context) {
    struct observer *o=context;
    ULONG status=ProcessTrace(&o->reader,1,NULL,NULL);
    if(status!=ERROR_SUCCESS&&status!=ERROR_CANCELLED) printf("OBS ERROR %lu\n",status);
    return status;
}
static DWORD WINAPI monitor(void *context) {
    struct observer *o=context;
    while(WaitForSingleObject(o->quit,700)==WAIT_TIMEOUT) {
        struct session_properties q={0};q.info.Wnode.BufferSize=sizeof q;q.info.LoggerNameOffset=offsetof(struct session_properties,name);
        ULONG status=ControlTraceW(o->trace,NULL,&q.info,EVENT_TRACE_CONTROL_QUERY);
        ULONGLONG now=GetTickCount64(),wall=wall_time();
        EnterCriticalSection(&o->lock);
        ULONG lost=q.info.EventsLost+q.info.RealTimeBuffersLost;
        BOOL valid=status==ERROR_SUCCESS&&lost==o->losses;
        if(status==ERROR_SUCCESS) o->losses=lost;
        for(unsigned i=0;i<active_limit;i++) {
            struct run *r=&o->runs[i];if(!r->capture) continue;
            if(!valid||(r->finish_at&&now>=r->finish_at)||wall>r->started+225000000ULL) finish(r,valid);
        }
        LeaveCriticalSection(&o->lock);
    }
    return 0;
}
static void drop(struct observer *o,const char *key) {
    struct observed_app **p=&o->apps;
    while(*p&&strcmp((*p)->key,key)) p=&(*p)->next;
    if(!*p) return;struct observed_app *a=*p;
    for(unsigned i=0;i<active_limit;i++) if(o->runs[i].app==a) finish(&o->runs[i],FALSE);
    for(unsigned i=0;i<pending_limit;i++) if(o->pids[i].image==a) memset(&o->pids[i],0,sizeof o->pids[i]);
    *p=a->next;free(a);
}
static BOOL add(struct observer *o,const char *key,char *exe,char *folder,char *start,char *end) {
    if(!valid_key(key)||!exe||!folder||!start||!end) return FALSE;
    struct observed_app *a=calloc(1,sizeof *a);if(!a) return FALSE;
    wchar_t *path=a->exe;
    if(!decode(exe,path,path_chars)||path[1]!=L':'||path[2]!=L'\\') goto fail;
    if(strcmp(folder,"-")) {
        struct selection *s=&a->filter;
        if(!decode(folder,s->folder,MAX_PATH-1)||wcslen(s->folder)<3||s->folder[1]!=L':') goto fail;
        if(s->folder[wcslen(s->folder)-1]!=L'\\') wcscat(s->folder,L"\\");
        wchar_t drive[]={s->folder[0],L':',0};
        if(!QueryDosDeviceW(drive,s->device_folder,MAX_PATH)||wcslen(s->device_folder)+wcslen(s->folder+2)>=MAX_PATH) goto fail;
        wcscat(s->device_folder,s->folder+2);
        char *tail;s->begin=strtoull(start,&tail,10);if(*tail) goto fail;
        s->end=strtoull(end,&tail,10);if(*tail||s->end<=s->begin) goto fail;
    }
    HANDLE h=CreateFileW(path,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
    if(h==INVALID_HANDLE_VALUE) goto fail;
    DWORD n=GetFinalPathNameByHandleW(h,a->nt,path_chars,VOLUME_NAME_NT);CloseHandle(h);
    if(!n||n>=path_chars) goto fail;
    strcpy(a->key,key);memcpy(a->identity.signature,"SLCAPP1",8);strcpy(a->identity.serial,o->serial);
    swprintf(a->sample,_countof(a->sample),L"%hs.sample",key);swprintf(a->plan,_countof(a->plan),L"%hs.profile",key);
    if(!version(a)) goto fail;
    drop(o,key);a->next=o->apps;o->apps=a;state(a,"IDLE");return TRUE;
fail:
    free(a);return FALSE;
}
int observe_apps(unsigned disk,const wchar_t *expected_serial) {
    setvbuf(stdout,NULL,_IONBF,0);
    struct observer *o=calloc(1,sizeof *o);if(!o) return 1;
    HANDLE d=starleap_open_app_disk(disk,o->serial,&o->capacity);
    if(d==INVALID_HANDLE_VALUE) {free(o);return 1;}
    CloseHandle(d);
    wchar_t serial[starleap_serial_size];swprintf(serial,_countof(serial),L"%hs",o->serial);
    if(_wcsicmp(serial,expected_serial)||o->capacity>((uint64_t)UINT32_MAX+1)*starleap_block_size) {free(o);return 1;}
    o->disk=disk;ProcessIdToSessionId(GetCurrentProcessId(),&o->session);InitializeCriticalSection(&o->lock);
    o->quit=CreateEventW(NULL,TRUE,FALSE,NULL);
    struct session_properties *p=&o->properties;
    swprintf(p->name,_countof(p->name),L"StarLeap-Auto-%ls",serial);
    p->info.Wnode.BufferSize=sizeof *p;p->info.Wnode.Flags=WNODE_FLAG_TRACED_GUID;p->info.Wnode.ClientContext=1;
    UuidCreate(&p->info.Wnode.Guid);
    p->info.LogFileMode=EVENT_TRACE_SYSTEM_LOGGER_MODE|EVENT_TRACE_REAL_TIME_MODE;
    p->info.EnableFlags=EVENT_TRACE_FLAG_PROCESS|EVENT_TRACE_FLAG_IMAGE_LOAD|EVENT_TRACE_FLAG_THREAD|EVENT_TRACE_FLAG_DISK_IO|
        EVENT_TRACE_FLAG_DISK_IO_INIT|EVENT_TRACE_FLAG_FILE_IO|EVENT_TRACE_FLAG_FILE_IO_INIT;
    p->info.BufferSize=64;p->info.MinimumBuffers=8;p->info.MaximumBuffers=96;p->info.FlushTimer=1;
    p->info.LoggerNameOffset=offsetof(struct session_properties,name);
    HANDLE reader=NULL,timer=NULL;int result=1;
    ULONG code=StartTraceW(&o->trace,p->name,&p->info);
    if(code) {printf("OBS ERROR %lu\n",code);goto out;}
    EVENT_TRACE_LOGFILEW input={0};input.LoggerName=p->name;input.ProcessTraceMode=PROCESS_TRACE_MODE_REAL_TIME|PROCESS_TRACE_MODE_EVENT_RECORD;
    input.EventRecordCallback=event_callback;input.Context=o;
    o->reader=OpenTraceW(&input);
    if(o->reader==INVALID_PROCESSTRACE_HANDLE) goto stop;
    reader=CreateThread(NULL,0,consume,o,0,NULL);timer=CreateThread(NULL,0,monitor,o,0,NULL);
    if(!reader||!timer) goto stop;
    puts("OBS READY");
    char command[49152];
    while(fgets(command,sizeof command,stdin)) {
        command[strcspn(command,"\r\n")]=0;
        char *verb=strtok(command," "),*key=strtok(NULL," ");
        if(!verb||!strcmp(verb,"STOP")) break;
        if(!valid_key(key)) continue;
        EnterCriticalSection(&o->lock);
        if(!strcmp(verb,"DROP")) drop(o,key);
        else if(!strcmp(verb,"SET")) {
            char *exe=strtok(NULL," "),*folder=strtok(NULL," "),*start=strtok(NULL," "),*end=strtok(NULL," ");
            if(!add(o,key,exe,folder,start,end)) printf("AUTO %s MISSING 0 0\n",key);
        }
        LeaveCriticalSection(&o->lock);
    }
    result=0;
stop:
    EnterCriticalSection(&o->lock);o->stopping=TRUE;LeaveCriticalSection(&o->lock);
    SetEvent(o->quit);
    ControlTraceW(o->trace,NULL,&p->info,EVENT_TRACE_CONTROL_STOP);
    if(o->reader!=INVALID_PROCESSTRACE_HANDLE) CloseTrace(o->reader);
    if(reader) {WaitForSingleObject(reader,INFINITE);CloseHandle(reader);}
    if(timer) {WaitForSingleObject(timer,INFINITE);CloseHandle(timer);}
out:
    while(o->apps) drop(o,o->apps->key);
    if(o->quit) CloseHandle(o->quit);
    DeleteCriticalSection(&o->lock);free(o);return result;
}
