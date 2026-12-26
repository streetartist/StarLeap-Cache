#include "storage.h"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>
#include <QVector>
#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <shellapi.h>
#include <wbemidl.h>
#include <setupapi.h>
#include <ntddstor.h>
#include <wrl/client.h>
#include <memory>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace {
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit Handle(HANDLE value) : h(value) {}
    Handle(const Handle &) = delete;
};
struct ComApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
QString sysError(unsigned long code) {
    wchar_t text[480]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,nullptr,code,0,text,480,nullptr);
    QString msg = QString::fromWCharArray(text).trimmed();
    return QString("%1 (0x%2)").arg(msg).arg(code,8,16,QChar('0'));
}
const wchar_t *ws(const QString &s) { return reinterpret_cast<const wchar_t *>(s.utf16()); }

struct Wmi {
    ComApartment apartment;
    ComPtr<IWbemServices> service;
    HRESULT connect() {
        if (FAILED(apartment.result)) return apartment.result;
        ComPtr<IWbemLocator> locator;
        HRESULT hr=CoCreateInstance(CLSID_WbemLocator,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&locator));
        if (FAILED(hr)) return hr;
        BSTR ns=SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
        hr=locator->ConnectServer(ns,nullptr,nullptr,nullptr,0,nullptr,nullptr,&service);
        SysFreeString(ns);
        if (FAILED(hr)) return hr;
        return CoSetProxyBlanket(service.Get(),RPC_C_AUTHN_WINNT,RPC_C_AUTHZ_NONE,nullptr,
            RPC_C_AUTHN_LEVEL_CALL,RPC_C_IMP_LEVEL_IMPERSONATE,nullptr,EOAC_NONE);
    }
    HRESULT query(const QString &command, ComPtr<IEnumWbemClassObject> &items) {
        BSTR lang=SysAllocString(L"WQL"), query=SysAllocString(ws(command));
        HRESULT hr=service->ExecQuery(lang,query,WBEM_FLAG_FORWARD_ONLY|WBEM_FLAG_RETURN_IMMEDIATELY|WBEM_FLAG_ENSURE_LOCATABLE,
                                     nullptr,&items);
        SysFreeString(query);
        SysFreeString(lang);
        return hr;
    }
};
QString property(IWbemClassObject *obj,const wchar_t *key) {
    VARIANT raw,cast;
    VariantInit(&raw);
    VariantInit(&cast);
    QString value;
    if (SUCCEEDED(obj->Get(key,0,&raw,nullptr,nullptr)) && raw.vt!=VT_NULL && raw.vt!=VT_EMPTY) {
        if(raw.vt==VT_BOOL) value=raw.boolVal ? "1" : "0";
        else if(SUCCEEDED(VariantChangeType(&cast,&raw,0,VT_BSTR))) value=QString::fromWCharArray(cast.bstrVal);
    }
    VariantClear(&raw);
    VariantClear(&cast);
    return value.trimmed();
}
QList<Disk> readDisks(Wmi &w,QString &error,int number=-1) {
    QString query="SELECT Number,FriendlyName,SerialNumber,UniqueId,Guid,Signature,Size,BusType,IsBoot,IsSystem,IsOffline FROM MSFT_Disk";
    if(number>=0) query+=" WHERE Number = "+QString::number(number);
    ComPtr<IEnumWbemClassObject> items;
    HRESULT hr=w.query(query,items);
    QList<Disk> disks;
    if(SUCCEEDED(hr)) for(;;) {
        ComPtr<IWbemClassObject> obj;
        ULONG count=0;
        hr=items->Next(30000,1,obj.GetAddressOf(),&count);
        if(hr==WBEM_S_TIMEDOUT) { hr=HRESULT_FROM_WIN32(ERROR_TIMEOUT); break; }
        if(FAILED(hr)||!count) break;
        Disk d;
        d.number=property(obj.Get(),L"Number").toInt();
        d.name=property(obj.Get(),L"FriendlyName");
        d.serial=property(obj.Get(),L"SerialNumber");
        d.unique=property(obj.Get(),L"UniqueId");
        d.gpt=property(obj.Get(),L"Guid").remove('{').remove('}').toLower();
        // WMI can expose CIM_UINT32 through a signed VT_I4.
        d.mbr=quint32(property(obj.Get(),L"Signature").toLongLong());
        d.bytes=property(obj.Get(),L"Size").toULongLong();
        d.bus=property(obj.Get(),L"BusType").toInt();
        d.boot=property(obj.Get(),L"IsBoot")!="0";
        d.system=property(obj.Get(),L"IsSystem")!="0";
        d.offline=property(obj.Get(),L"IsOffline")=="1";
        d.objectPath=property(obj.Get(),L"__PATH");
        disks.append(d);
    }
    if(FAILED(hr)) error="无法读取 Windows 磁盘信息。"+sysError(hr);
    return disks;
}

QStringList volumeNames() {
    wchar_t value[MAX_PATH];
    HANDLE it=FindFirstVolumeW(value,MAX_PATH);
    QStringList names;
    if(it==INVALID_HANDLE_VALUE) return names;
    do { names.append(QString::fromWCharArray(value)); } while(FindNextVolumeW(it,value,MAX_PATH));
    FindVolumeClose(it);
    return names;
}
QList<int> extents(const QString &volume,qint64 *offset=nullptr) {
    QString name=volume;
    if(name.endsWith('\\')) name.chop(1);
    Handle file(CreateFileW(ws(name),0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));
    if(file.h==INVALID_HANDLE_VALUE) return {};
    std::vector<BYTE> data(1024);
    DWORD bytes=0;
    while(!DeviceIoControl(file.h,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,nullptr,0,
                           data.data(),DWORD(data.size()),&bytes,nullptr)) {
        if(GetLastError()!=ERROR_MORE_DATA || data.size()>=1024*1024) return {};
        data.resize(data.size()*2);
    }
    auto *e=reinterpret_cast<const VOLUME_DISK_EXTENTS *>(data.data());
    if(bytes<offsetof(VOLUME_DISK_EXTENTS,Extents) ||
       e->NumberOfDiskExtents>(bytes - offsetof(VOLUME_DISK_EXTENTS,Extents))/sizeof(DISK_EXTENT)) return {};
    QList<int> ids;
    if(offset&&e->NumberOfDiskExtents==1) *offset=e->Extents[0].StartingOffset.QuadPart;
    for(DWORD i=0;i<e->NumberOfDiskExtents;i++) ids.append(int(e->Extents[i].DiskNumber));
    return ids;
}
bool volumeInfo(const QString &root,Volume &v) {
    wchar_t label[MAX_PATH]{},fs[80]{};
    if(!GetVolumeInformationW(ws(root),label,MAX_PATH,nullptr,nullptr,nullptr,fs,80)) return false;
    DWORD sectors=0,sectorBytes=0,available=0,total=0,needed=0;
    ULARGE_INTEGER free{},size{};
    if(!GetDiskFreeSpaceExW(ws(root),nullptr,&size,&free) ||
       !GetDiskFreeSpaceW(ws(root),&sectors,&sectorBytes,&available,&total)) return false;
    std::vector<wchar_t> paths(512);
    if(!GetVolumePathNamesForVolumeNameW(ws(root),paths.data(),DWORD(paths.size()),&needed) &&
        GetLastError()==ERROR_MORE_DATA) {
        paths.resize(needed);
        GetVolumePathNamesForVolumeNameW(ws(root),paths.data(),needed,&needed);
    }
    QString drive=QString::fromWCharArray(paths.data());
    v.mountPath=drive;
    if(drive.endsWith('\\')) drive.chop(1);
    v.name=drive.isEmpty()?QString::fromWCharArray(label):"("+drive+")";
    if(!drive.isEmpty() && label[0]) v.name+="  "+QString::fromWCharArray(label);
    if(v.name.isEmpty()) v.name=root;
    v.filesystem=QString::fromWCharArray(fs);
    v.bytes=size.QuadPart;
    v.free=free.QuadPart;
    v.cluster=quint64(sectors)*sectorBytes;
    return true;
}
QString driverStatus() {
    SC_HANDLE scm=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT);
    if(!scm) return "状态未知";
    SC_HANDLE service=OpenServiceW(scm,L"WinSpd",SERVICE_QUERY_STATUS);
    QString state="未安装";
    if(service) {
        SERVICE_STATUS status{};
        state=QueryServiceStatus(service,&status) ?
            (status.dwCurrentState==SERVICE_RUNNING ? "运行中" : "已停止") : "状态未知";
        CloseServiceHandle(service);
    }
    CloseServiceHandle(scm);
    return state;
}
QList<int> pathDisks(QString path) {
    QFileInfo entry(path);
    while(!entry.exists()) {
        QString parent=entry.absolutePath();
        if(parent==entry.absoluteFilePath()) return {};
        entry=QFileInfo(parent);
    }
    wchar_t mount[32768]{},name[MAX_PATH]{};
    QString original=QDir::toNativeSeparators(entry.canonicalFilePath());
    if(!GetVolumePathNameW(ws(original),mount,32768) || !GetVolumeNameForVolumeMountPointW(mount,name,MAX_PATH)) return {};
    return extents(QString::fromWCharArray(name));
}
}

Inventory inventory() {
    Inventory result;
    result.driver=driverStatus();
    Wmi w;
    HRESULT hr=w.connect();
    if(FAILED(hr)) { result.error="Windows 存储服务不可用。"+sysError(hr); return result; }
    result.disks=readDisks(w,result.error);
    QHash<QPair<int,qint64>,QPair<int,quint64>> partitions;
    ComPtr<IEnumWbemClassObject> items;
    if(SUCCEEDED(w.query("SELECT DiskNumber,PartitionNumber,Offset,Size,IsBoot,IsSystem,IsHidden,IsActive,GptType,MbrType FROM MSFT_Partition",items))) for(;;) {
        ComPtr<IWbemClassObject> obj; ULONG count=0;
        if(items->Next(30000,1,obj.GetAddressOf(),&count)!=S_OK || !count) break;
        if(property(obj.Get(),L"IsBoot")!="0" || property(obj.Get(),L"IsSystem")!="0" ||
            property(obj.Get(),L"IsHidden")!="0") continue;
        if(property(obj.Get(),L"IsActive")=="1"){
            int owner=property(obj.Get(),L"DiskNumber").toInt();
            if(std::none_of(result.disks.cbegin(),result.disks.cend(),[owner](const Disk &d){return d.number==owner&&d.mobile();}))continue;
        }
        auto gpt=property(obj.Get(),L"GptType").remove('{').remove('}').toLower();
        auto mbr=property(obj.Get(),L"MbrType").toUInt();
        if(gpt!="ebd0a0a2-b9e5-4433-87c0-68b6b72699c7" && mbr!=7 && mbr!=6 && mbr!=11 && mbr!=12 && mbr!=14) continue;
        partitions.insert({property(obj.Get(),L"DiskNumber").toInt(),property(obj.Get(),L"Offset").toLongLong()},
            {property(obj.Get(),L"PartitionNumber").toInt(),property(obj.Get(),L"Size").toULongLong()});
    }
    for(const auto &volume:volumeNames()) {
        Volume v; v.volumePath=volume;
        auto owner=extents(volume,&v.startOffset);
        if(owner.size()!=1) continue;
        for(auto &d:result.disks) {
            if(d.number!=owner.front() || d.offline) continue;
            auto part=partitions.value({d.number,v.startOffset});
            if(!d.frontend() && (!part.first || d.selectionId().isEmpty() ||
                !QList<int>{1,3,7,8,10,11,15,17}.contains(d.bus))) break;
            if(volumeInfo(volume,v) && (d.frontend() || QStringList{"NTFS","exFAT","FAT32","FAT"}.contains(v.filesystem,Qt::CaseInsensitive))) {
                v.partitionNumber=part.first; v.partitionBytes=part.second; d.volumes.append(v);
            }
            break;
        }
    }
    return result;
}

LetterReservations::~LetterReservations() {
    for(const auto &e:entries) CloseHandle(e.handle);
}
QString namePresentation(const Disk &disk,const QString &serial) {
    if(!disk.frontend()||disk.system||disk.boot||disk.number<=0||serial.isEmpty()||disk.serial.compare(serial,Qt::CaseInsensitive)!=0)return "设备身份不匹配。";
    HDEVINFO devices=SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK,nullptr,nullptr,DIGCF_DEVICEINTERFACE|DIGCF_PRESENT);
    if(devices==INVALID_HANDLE_VALUE)return sysError(GetLastError());
    QString result="虚拟设备尚未出现。";SP_DEVICE_INTERFACE_DATA iface{sizeof iface};
    for(DWORD index=0;SetupDiEnumDeviceInterfaces(devices,nullptr,&GUID_DEVINTERFACE_DISK,index,&iface);++index) {
        DWORD needed=0;SetupDiGetDeviceInterfaceDetailW(devices,&iface,nullptr,0,&needed,nullptr);if(!needed)continue;
        std::vector<BYTE> bytes(needed);auto *detail=reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(bytes.data());detail->cbSize=sizeof *detail;
        SP_DEVINFO_DATA data{sizeof data};if(!SetupDiGetDeviceInterfaceDetailW(devices,&iface,detail,needed,nullptr,&data))continue;
        Handle h(CreateFileW(detail->DevicePath,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));if(h.h==INVALID_HANDLE_VALUE)continue;
        STORAGE_DEVICE_NUMBER num{};DWORD got=0;
        if(!DeviceIoControl(h.h,IOCTL_STORAGE_GET_DEVICE_NUMBER,nullptr,0,&num,sizeof num,&got,nullptr)||num.DeviceNumber!=DWORD(disk.number))continue;
        STORAGE_PROPERTY_QUERY q{};q.PropertyId=StorageDeviceProperty;q.QueryType=PropertyStandardQuery;
        alignas(STORAGE_DEVICE_DESCRIPTOR) BYTE raw[4096]{};
        if(!DeviceIoControl(h.h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof q,raw,sizeof raw,&got,nullptr)||got<sizeof(STORAGE_DEVICE_DESCRIPTOR))continue;
        auto *desc=reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR *>(raw);
        auto str=[&](DWORD off){if(!off||off>=got||!memchr(raw+off,0,got-off))return QString();return QString::fromLatin1(reinterpret_cast<char *>(raw+off)).trimmed();};
        if(str(desc->VendorIdOffset)!="WinSpd"||str(desc->ProductIdOffset)!="StarLeap Cache"||str(desc->SerialNumberOffset).compare(serial,Qt::CaseInsensitive)!=0)continue;
        const wchar_t name[]=L"StarLeap Cache Virtual Disk";wchar_t old[256]{};
        bool already=SetupDiGetDeviceRegistryPropertyW(devices,&data,SPDRP_FRIENDLYNAME,nullptr,reinterpret_cast<PBYTE>(old),sizeof old,nullptr)&&!wcscmp(old,name);
        result=(already||SetupDiSetDeviceRegistryPropertyW(devices,&data,SPDRP_FRIENDLYNAME,reinterpret_cast<const BYTE *>(name),sizeof name))?QString():sysError(GetLastError());break;
    }
    SetupDiDestroyDeviceInfoList(devices);return result;
}
bool LetterReservations::holds(const QString &owner,const QString &letter) const {
    return entries.contains(letter)&&entries.value(letter).owner==owner;
}
void LetterReservations::release(const QString &owner,const QString &letter) {
    for(const auto &l:entries.keys()) if((letter.isEmpty()||l==letter)&&entries[l].owner==owner)
        CloseHandle(entries.take(l).handle);
}
QString LetterReservations::retain(const QString &owner,const Disk &disk,const Volume &volume,const QString &letter) {
    if(holds(owner,letter))return {};
    if(letter.size()!=1||letter[0]<'D'||letter[0]>'Z'||!disk.frontend()||disk.boot||disk.system||
       disk.serial.compare(owner,Qt::CaseInsensitive)||volume.startOffset<0)return "无法核对盘符归属。";
    QString mount=letter+":\\";
    wchar_t guid[MAX_PATH]{},target[32768]{};
    qint64 offset=-1;
    if(!GetVolumeNameForVolumeMountPointW(ws(mount),guid,MAX_PATH)||
       volume.volumePath.compare(QString::fromWCharArray(guid),Qt::CaseInsensitive)||
       extents(volume.volumePath,&offset)!=QList<int>{disk.number}||offset!=volume.startOffset)
        return "卷已变化，请刷新后重试。";
    auto device=volume.volumePath.mid(4);if(device.endsWith('\\'))device.chop(1);
    if(!QueryDosDeviceW(ws(device),target,32768))return sysError(GetLastError());
    // Open the existing mount manager link with query access only. Keeping
    // its handle while the target is absent reserves the original name.
    using OpenLink=NTSTATUS(NTAPI *)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES);
    using QueryLink=NTSTATUS(NTAPI *)(HANDLE,PUNICODE_STRING,PULONG);
    auto module=GetModuleHandleW(L"ntdll.dll");
    auto open=reinterpret_cast<OpenLink>(GetProcAddress(module,"NtOpenSymbolicLinkObject"));
    auto query=reinterpret_cast<QueryLink>(GetProcAddress(module,"NtQuerySymbolicLinkObject"));
    if(!open||!query)return "当前 Windows 无法保留盘符。";
    QString object="\\GLOBAL??\\"+letter+":";
    UNICODE_STRING name{};name.Length=USHORT(object.size()*sizeof(wchar_t));name.MaximumLength=name.Length;
    name.Buffer=reinterpret_cast<PWSTR>(object.data());OBJECT_ATTRIBUTES attributes{};
    InitializeObjectAttributes(&attributes,&name,OBJ_CASE_INSENSITIVE,nullptr,nullptr);
    HANDLE handle=nullptr;auto status=open(&handle,1,&attributes);
    if(status<0)return QString("无法保留 %1:（0x%2）。").arg(letter).arg(quint32(status),8,16,QChar('0'));
    wchar_t actual[MAX_PATH]{};UNICODE_STRING dest{};dest.Buffer=actual;dest.MaximumLength=sizeof actual;
    if(query(handle,&dest,nullptr)<0||QString::fromWCharArray(actual,dest.Length/sizeof(wchar_t)).compare(QString::fromWCharArray(target),Qt::CaseInsensitive)){
        CloseHandle(handle);return "盘符目标已变化。";
    }
    entries.insert(letter,{owner,handle});return {};
}
QString assignLetter(const Disk &expected,const Volume &v,const QString &letter) {
    if(letter.size()!=1||letter[0]<'D'||letter[0]>'Z'||!expected.frontend()||expected.boot||expected.system||expected.number<=0||v.startOffset<0) return "卷或盘符无效。";
    Wmi w;QString error;if(FAILED(w.connect())) return "无法验证当前磁盘。";
    auto actual=readDisks(w,error,expected.number);qint64 position=-1;
    if(!error.isEmpty()||actual.size()!=1||actual[0].serial!=expected.serial||!actual[0].frontend()||actual[0].boot||actual[0].system||
        extents(v.volumePath,&position)!=QList<int>{expected.number}||position!=v.startOffset)return "卷身份已变化。";
    const QString mount=letter+":\\";
    auto pointsHere=[&](const QString &path) {
        wchar_t current[MAX_PATH]{};
        return GetVolumeNameForVolumeMountPointW(ws(path),current,MAX_PATH) &&
            v.volumePath.compare(QString::fromWCharArray(current),Qt::CaseInsensitive)==0;
    };
    auto available=[](const QString &root) {
        wchar_t target[32768];
        if(QueryDosDeviceW(ws(root.left(2)),target,32768)) return false;
        DWORD code=GetLastError();
        return code==ERROR_FILE_NOT_FOUND||code==ERROR_PATH_NOT_FOUND;
    };
    const bool hasOld=v.mountPath.size()==3&&v.mountPath[1]==':'&&v.mountPath.endsWith('\\')&&
        v.mountPath.compare(mount,Qt::CaseInsensitive)!=0&&pointsHere(v.mountPath);
    if(!pointsHere(mount)) {
        if(!available(mount)) return letter+": 已被其他设备占用，保留当前盘符。";
        if(!SetVolumeMountPointW(ws(mount),ws(v.volumePath))) {
            DWORD first=GetLastError();
            // Windows mount manager normally permits only one drive letter per volume.
            if(!hasOld || (first!=ERROR_INVALID_PARAMETER&&first!=ERROR_DIR_NOT_EMPTY&&first!=ERROR_ALREADY_ASSIGNED) ||
               !available(mount)||!pointsHere(v.mountPath)||!DeleteVolumeMountPointW(ws(v.mountPath)))
                return "未能分配 "+letter+":　"+sysError(first);
            if(!SetVolumeMountPointW(ws(mount),ws(v.volumePath))) {
                DWORD error=GetLastError();
                if(!pointsHere(v.mountPath) && (!available(v.mountPath)||!SetVolumeMountPointW(ws(v.mountPath),ws(v.volumePath))))
                    return "目标盘符和原盘符均无法连接，可在磁盘管理中为该卷分配空闲盘符。"+sysError(error);
                return "未能更换盘符，原盘符已恢复。"+sysError(error);
            }
        }
    }
    if(hasOld&&pointsHere(v.mountPath)&&!DeleteVolumeMountPointW(ws(v.mountPath)))
        return "新盘符已连接，旧挂载点仍在使用。";
    return {};
}
QString Disk::selectionId() const {
    if(!QUuid(gpt).isNull() || mbr) return engineId();
    return {};
}
QString Disk::engineId() const {
    QString layout=QUuid(gpt).isNull() ? "m"+QString::number(mbr) : "g"+gpt.toLower();
    return QString("%1:%2:%3:%4").arg(bus).arg(bytes).arg(layout,QString::fromLatin1(serial.trimmed().toLatin1().toHex()));
}
QString Volume::id() const {
    auto start=volumePath.indexOf('{'),end=volumePath.indexOf('}',start+1);
    if(start<0 || end<0) return {};
    QUuid guid(volumePath.mid(start,end-start+1));
    return guid.isNull()?QString():guid.toString(QUuid::WithoutBraces).toLower();
}
bool matchesSource(const Disk &d,const QJsonObject &b) {
    auto volume=b.value("source_volume").toString();
    if(d.frontend() || (volume.isEmpty()&&!d.mobile()) || !b.value("mobile").toInt() ||
        d.bytes!=quint64(b.value("disk_bytes").toInteger(b.value("bytes").toInteger()))) return false;
    if(!volume.isEmpty() && std::none_of(d.volumes.cbegin(),d.volumes.cend(),[&](const Volume &v){
        return v.id()==volume && v.startOffset==b["volume_offset"].toInteger() && v.partitionBytes==quint64(b["volume_bytes"].toInteger());})) return false;
    QString serial=b.value("serial").toString();
    if(!serial.isEmpty() && serial.compare(d.serial,Qt::CaseInsensitive)!=0) return false;
    QString guid=b.value("gpt").toString();
    if(!guid.isEmpty() && guid!="00000000-0000-0000-0000-000000000000")
        return guid.compare(d.gpt,Qt::CaseInsensitive)==0;
    return d.mbr && d.mbr==quint32(b.value("mbr").toInteger()) && (!volume.isEmpty()||!serial.isEmpty());
}

QString setDiskOnline(const Disk &expected,bool online,const QString &cacheDir) {
    Handle pairLock(INVALID_HANDLE_VALUE);
    if(online && !expected.frontend()) {
        QString marker=QDir::toNativeSeparators(QDir(cacheDir).filePath("pair.slc-active"));
        pairLock.h=CreateFileW(ws(marker),GENERIC_READ|DELETE,0,nullptr,CREATE_NEW,
                              FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
        if(pairLock.h==INVALID_HANDLE_VALUE && GetLastError()==ERROR_FILE_EXISTS)
            pairLock.h=CreateFileW(ws(marker),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(pairLock.h==INVALID_HANDLE_VALUE) return "该缓存任务仍在使用，无法释放源盘。";
    }
    Wmi w;
    HRESULT hr=w.connect();
    if(FAILED(hr)) return sysError(hr);
    QString error;
    auto disks=readDisks(w,error,expected.number);
    if(!error.isEmpty()) return error;
    if(disks.size()!=1) return "设备已移除，请刷新后重试。";
    const Disk &actual=disks.front();
    if(online && !expected.frontend()) {
        auto current=readDisks(w,error);
        if(!error.isEmpty()) return error;
        for(const auto &d:current) if(d.frontend()) return "请先停止正在运行的星跃虚拟磁盘。";
    }
    bool guarded=actual.number>0 && !actual.boot && !actual.system && actual.bytes==expected.bytes &&
        actual.name==expected.name && actual.serial==expected.serial && actual.unique==expected.unique &&
        (expected.frontend() ? actual.frontend() && !actual.serial.isEmpty() :
         actual.mobile() && !actual.selectionId().isEmpty() && actual.gpt==expected.gpt && actual.mbr==expected.mbr);
    if(!guarded) return "设备身份已变化或设备属于系统，已取消操作。";
    if(actual.offline==!online) return {};
    std::vector<std::unique_ptr<Handle>> lockedVolumes;
    if(!online) {
        if(!actual.frontend()) {
            const auto owners=pathDisks(cacheDir);
            if(owners.isEmpty() || owners.contains(actual.number)) return "请将缓存目录放在另一块可识别的在线磁盘。";
        }
        for(const auto &volume:volumeNames()) {
            auto owners=extents(volume);
            if(!owners.contains(actual.number))continue;
            if(owners!=QList<int>{actual.number})return "此卷跨越多个磁盘，无法独占整盘。";
            Volume info;
            volumeInfo(volume,info);
            QString path=volume.chopped(1);
            auto file=std::make_unique<Handle>(CreateFileW(ws(path),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                                          nullptr,OPEN_EXISTING,0,nullptr));
            DWORD bytes=0;
            // Windows flushes the filesystem on a successful lock. Keep every
            // lock until Offline completes so no process can reopen a sibling.
            if(file->h==INVALID_HANDLE_VALUE || !DeviceIoControl(file->h,FSCTL_LOCK_VOLUME,nullptr,0,nullptr,0,&bytes,nullptr))
                return QString("无法独占 %1，请关闭该卷上的文件和程序再重试。").arg(info.name.isEmpty()?volume:info.name)+sysError(GetLastError());
            lockedVolumes.push_back(std::move(file));
        }
    }
    BSTR obj=SysAllocString(ws(actual.objectPath)),method=SysAllocString(online?L"Online":L"Offline");
    ComPtr<IWbemClassObject> reply;
    hr=w.service->ExecMethod(obj,method,0,nullptr,nullptr,&reply,nullptr);
    SysFreeString(method);
    SysFreeString(obj);
    if(FAILED(hr) || !reply) return sysError(FAILED(hr)?hr:E_UNEXPECTED);
    QString code=property(reply.Get(),L"ReturnValue");
    return code=="0" ? QString() : QString("Windows 存储服务返回 %1。").arg(code);
}

bool administrator() {
    SID_IDENTIFIER_AUTHORITY nt=SECURITY_NT_AUTHORITY;
    PSID sid=nullptr;
    BOOL member=FALSE;
    if(AllocateAndInitializeSid(&nt,2,SECURITY_BUILTIN_DOMAIN_RID,DOMAIN_ALIAS_RID_ADMINS,0,0,0,0,0,0,&sid)) {
        CheckTokenMembership(nullptr,sid,&member);
        FreeSid(sid);
    }
    return bool(member);
}
QString elevate(const QString &directory) {
    wchar_t exe[32768]{};
    if(!GetModuleFileNameW(nullptr,exe,32768)) return sysError(GetLastError());
    QString args=directory.isEmpty()?QString():"--workspace \""+QDir::toNativeSeparators(directory)+ "\"";
    SHELLEXECUTEINFOW op{sizeof op};
    op.lpVerb=L"runas"; op.lpFile=exe; op.lpParameters=ws(args); op.nShow=SW_SHOWNORMAL;
    return ShellExecuteExW(&op)?QString():sysError(GetLastError());
}
QString sizeText(quint64 bytes) {
    static const char *units[]={"B","KiB","MiB","GiB","TiB","PiB"};
    double n=double(bytes);
    int i=0;
    while(n>=1024 && i<5) { n/=1024; ++i; }
    QString value=QString::number(n,'f',2);
    while(value.endsWith('0')) value.chop(1);
    if(value.endsWith('.')) value.chop(1);
    return value+' '+units[i];
}
QString memoryText() {
    MEMORYSTATUSEX info{sizeof info};
    if(!GlobalMemoryStatusEx(&info)) return "物理内存　—";
    return "物理内存　可用 / 总量　"+sizeText(info.ullAvailPhys)+" / "+sizeText(info.ullTotalPhys);
}
