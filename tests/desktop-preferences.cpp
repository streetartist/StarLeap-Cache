#include "../gui/native/storage.h"
#include "../gui/native/forms.h"
#include "../gui/native/capacity.h"
#include <QApplication>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QPushButton>
#include <cstring>
#include <future>
#include <windows.h>
#include <QCoreApplication>
#include <QSettings>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>
// Test-only helper. It writes to an explicitly supplied private INI directory.
int main(int argc,char **argv) {
    if(argc==3 && !std::strcmp(argv[1],"formcheck")) {
        QApplication app(argc,argv);
        QString path=app.arguments()[2];
        Inventory inventory;
        Disk source;source.bus=7;source.number=12;source.name="Removable";source.unique="bridge";source.mbr=17;source.serial="USB";source.bytes=UINT64_C(8)<<30;
        Volume v;v.volumePath=R"(\\?\Volume{31415926-5358-4979-8323-846264338327}\)";v.name="(E:) Games";v.partitionNumber=1;v.startOffset=1048576;v.partitionBytes=32*1048576;
        source.volumes.append(v);
        inventory.disks.append(source);
        TaskForm form(nullptr,path,{}, {},inventory,true,false);
        QDoubleSpinBox *ram=nullptr,*l2=nullptr;
        for(auto *field:form.findChildren<QDoubleSpinBox *>()){
            if(field->accessibleName()=="分配内存")ram=field;
            if(field->accessibleName()=="磁盘缓存上限")l2=field;
        }
        QPushButton *save=nullptr;
        for(auto *button:form.findChildren<QPushButton *>())if(button->text()=="创建并启用")save=button;
        if(!ram||!l2||!save||form.values().value("source_uid").toString()!=source.selectionId()||
            form.values()["source_volume"].toString()!=v.id())return 1;
        Disk second=source;second.mbr+=1;second.number+=1;
        if(source.selectionId()==second.selectionId())return 1;
        for(int ramMiB:{0,4})for(int diskMiB:{0,40}) {
            ram->setValue(ramMiB);l2->setValue(diskMiB);
            if(!save->isEnabled()||form.values()["l2"].toInteger()!=diskMiB||form.values()["ram"].toInteger()!=ramMiB)return 1;
        }
        l2->setValue(39);if(save->isEnabled())return 1;
        Capacity available(path);
        ram->setValue(0);l2->setValue(17408);
        if(available.maxDisk(0)>=17408 && (!save->isEnabled()||form.values().value("l2").toInteger()!=17408))return 1;
        auto tooMuch=sl_ram_mib(available.memoryBudget())+4096;
        ram->setValue(double(tooMuch));
        if(save->isEnabled()||form.values().value("ram").toInteger()!=qint64(tooMuch))return 1;
        ram->setValue(0);
        l2->setValue(double(available.fileLimit/SL_MIB+2048));
        if(save->isEnabled())return 1;
        return 0;
    }
    QCoreApplication app(argc,argv);
    if(argc==2 && !std::strcmp(argv[1],"targets")){
        auto devices=std::async(std::launch::async,inventory).get();
        if(!devices.error.isEmpty())fprintf(stderr,"%s\n",devices.error.toUtf8().constData());
        for(const auto &disk:devices.disks)for(const auto &v:disk.volumes)
            printf("disk=%d partition=%d volume=%s id=%s bytes=%llu\n",disk.number,v.partitionNumber,
                v.name.toUtf8().constData(),v.id().toUtf8().constData(),(unsigned long long)v.partitionBytes);
        return !devices.error.isEmpty();
    }
    const auto a=app.arguments(); if(a.size()<4)return 2;
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,a[2]);
    QSettings s(QSettings::IniFormat,QSettings::UserScope,"StarLeap","CacheConsole");
    auto dir=QDir::toNativeSeparators(a[3]);auto group="sessions/"+QString::fromLatin1(QCryptographicHash::hash(dir.toLower().toUtf8(),QCryptographicHash::Sha256).toHex().left(24))+"/";
    if(a[1]=="seed-volume"&&a.size()==8){
        auto device=std::async(std::launch::async,inventory).get();auto id=a[4];
        for(const auto &disk:device.disks)for(const auto &v:disk.volumes)if(v.id()==id){
            QJsonObject c{{"source",1},{"source_uid",disk.selectionId()},{"source_volume",id},{"volume_offset",v.startOffset},
                {"volume_bytes",qint64(v.partitionBytes)},{"disk_label",v.name},{"ram",a[5].toLongLong()},
                {"l2",a[6].toLongLong()},{"writable",a[7]=="write"},{"letter","R"},{"learn_apps",false}};
            s.setValue(group+"config",QString::fromUtf8(QJsonDocument(c).toJson(QJsonDocument::Compact)));s.sync();return s.status()!=QSettings::NoError;
        }
        return 1;
    }
    if(a[1]=="seed"&&(a.size()==6||a.size()==7)) {
        s.setValue("close_to_tray",false);
        QJsonObject c{{"source",1},{"source_uid",a[4]},{"ram",16},{"l2",a.size()==7?a[6].toLongLong():256},{"readahead",true},{"letter",a[5]},{"keep_letters",true},{"auto_prompt",true},{"learn_apps",true},{"writable",false}};
        s.setValue(group+"config",QString::fromUtf8(QJsonDocument(c).toJson(QJsonDocument::Compact)));s.sync();return s.status()!=QSettings::NoError;
    }
    if(a[1]=="apps"&&a.size()==6) {
        QJsonObject apps;
        for(int i=4;i<6;i++){auto exe=QDir::toNativeSeparators(a[i]);apps[exe.toLower()]=QJsonObject{{"exe_path",exe},{"slot",i-3},{"enabled",true},{"warm",true}};}
        s.setValue(group+"applications",QString::fromUtf8(QJsonDocument(apps).toJson(QJsonDocument::Compact)));s.sync();return s.status()!=QSettings::NoError;
    }
    if(a[1]=="config"){auto b=s.value(group+"config","{}").toString().toUtf8();puts(b.constData());return 0;}
    if(a[1]=="status"){auto b=s.value(group+"learning_status","{}").toString().toUtf8();puts(b.constData());return 0;}
    if(a[1]=="library"){auto b=s.value(group+"applications","{}").toString().toUtf8();puts(b.constData());return 0;}
    return 2;
}
