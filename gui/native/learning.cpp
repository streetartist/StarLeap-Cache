#include "learning.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTimer>

namespace {
QString helper() { return QDir(QCoreApplication::applicationDirPath()).filePath("StarLeapApplications.exe"); }
QString digest(const QByteArray &value) { return QString::fromLatin1(QCryptographicHash::hash(value,QCryptographicHash::Sha256).toHex()); }
QString idFor(const QString &key,const QJsonObject &c) {
    QByteArray identity=key.toUtf8();
    for(const auto &field:{"folder","begin","end"}) { identity.append('\0'); identity.append(c[field].toString().trimmed().toLower().toUtf8()); }
    return digest(identity);
}
QByteArray encodedPath(const QString &p) {return QDir::toNativeSeparators(p).toUtf8().toHex();}
}
AutoLearning::AutoLearning(QObject *parent):QObject(parent) {}
void AutoLearning::restore(const QJsonObject &previous) {
    progress=previous;
    for(auto it=previous.begin();it!=previous.end();++it) {
        auto s=it.value().toObject(); s["state"]="PAUSED";progress[it.key()]=s;
    }
}
void AutoLearning::setTarget(int number,const QString &guid,const QString &directory,const QString &generation,const QJsonObject &apps) {
    if(draining) return;
    QString target=number<0?QString():QDir(directory).filePath("Applications/"+digest((guid+"/"+generation).toUtf8()).left(24));
    bool moved=number!=disk||serial!=guid||folder!=target;
    disk=number;serial=guid;folder=target;registrations=apps;
    if(moved) { retryAfter=0; if(observer) {closeObserver();return;} }
    sync();
}
void AutoLearning::sync() {
    if(stopping||draining) return;
    QHash<QString,QString> wanted;
    for(auto it=registrations.begin();it!=registrations.end();++it) if(it.value().toObject()["enabled"].toBool(true))
        wanted.insert(idFor(it.key(),it.value().toObject()),it.key());
    if(disk<0||wanted.isEmpty()) {if(observer) closeObserver();return;}
    if(!observer) {
        if(QDateTime::currentMSecsSinceEpoch()<retryAfter) return;
        if(!QDir().mkpath(folder)) {
            retryAfter=QDateTime::currentMSecsSinceEpoch()+30000;
            if(log) log("无法创建应用学习目录。"); return;
        }
        auto *p=new QProcess(this);observer=p;ready=false;sent.clear();owners.clear();buffer.clear();
        p->setWorkingDirectory(folder);
        connect(p,&QProcess::readyReadStandardOutput,this,[this,p]{
            buffer+=p->readAllStandardOutput();qsizetype pos;
            while((pos=buffer.indexOf('\n'))>=0) {auto line=buffer.left(pos).trimmed();buffer.remove(0,pos+1);received(line);}
        });
        auto end=[this,p](int code){
            if(observer!=p) return;observer=nullptr;ready=false;
            bool intentional=stopping;stopping=false;sent.clear();owners.clear();p->deleteLater();
            if(!intentional&&disk>=0) {
                retryAfter=QDateTime::currentMSecsSinceEpoch()+15000;
                if(log) log(QString("应用监测暂时中断，系统将重试（%1）。").arg(code));
            }
            for(auto it=registrations.begin();it!=registrations.end();++it) {
                auto s=progress.value(it.key()).toObject();s["state"]=intentional?"PAUSED":"UNAVAILABLE";progress[it.key()]=s;
            }
            if(changed) changed();drained();if(!draining) sync();
        };
        connect(p,&QProcess::finished,this,[end](int code,QProcess::ExitStatus){end(code);});
        connect(p,&QProcess::errorOccurred,this,[end](QProcess::ProcessError e){if(e==QProcess::FailedToStart)end(-1);});
        p->start(helper(),{"--observe",QString::number(disk),serial});return;
    }
    if(!ready) return;
    for(const auto &old:sent.keys()) if(!wanted.contains(old)) {
        observer->write("DROP "+old.toLatin1()+"\n");sent.remove(old);
    }
    owners=wanted;
    for(auto i=wanted.begin();i!=wanted.end();++i) {
        if(sent.contains(i.key())) continue;
        const auto c=registrations[i.value()].toObject();QString exe=c["exe_path"].toString(),scope=c["folder"].toString().trimmed();
        QByteArray begin=c["begin"].toString().trimmed().toLatin1(),end=c["end"].toString().trimmed().toLatin1();
        observer->write("SET "+i.key().toLatin1()+" "+encodedPath(exe)+" "+(scope.isEmpty()?QByteArray("-"):encodedPath(scope))+
            " "+(begin.isEmpty()?QByteArray("0"):begin)+" "+(end.isEmpty()?QByteArray("18446744073709551615"):end)+"\n");
        sent.insert(i.key(),i.value());
    }
}
void AutoLearning::received(const QByteArray &line) {
    auto words=line.split(' ');
    if(line=="OBS READY") {ready=true;sync();return;}
    if(line.startsWith("OBS ERROR")) {if(log) log("Windows 应用监测服务未就绪，系统将自动重试。");return;}
    if(words.size()!=5||words[0]!="AUTO"||stopping) return;
    QString id=QString::fromLatin1(words[1]),owner=owners.value(id);
    if(owner.isEmpty()||!registrations.contains(owner)) return;
    if(words[2]=="WARM") {warm(id,owner);return;}
    auto s=progress[owner].toObject();s["state"]=QString::fromLatin1(words[2]);s["seen"]=words[3].toInt();s["blocks"]=words[4].toInt();
    progress[owner]=s;
    if(changed) changed();
}
void AutoLearning::warm(const QString &id,const QString &owner) {
    if(warming.contains(id)||disk<0||stopping) return;
    auto c=registrations[owner].toObject();
    if(!c["warm"].toBool(true)) return;
    auto *p=new QProcess(this);warmers.insert(p);warming.insert(id);
    auto finished=[this,p,id,owner](int code){
        if(!warmers.remove(p)) return;warming.remove(id);p->deleteLater();
        if(disk>=0&&!stopping&&owners.value(id)==owner) {
            auto s=progress[owner].toObject();if(!code) s["warms"]=s["warms"].toInt()+1;progress[owner]=s;
            if(code&&log) log("本次应用预热未完成："+QFileInfo(registrations[owner].toObject()["exe_path"].toString()).fileName());
            if(changed) changed();
        }
        drained();
    };
    connect(p,&QProcess::finished,this,[finished](int c,QProcess::ExitStatus){finished(c);});
    connect(p,&QProcess::errorOccurred,this,[finished](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finished(-1);});
    p->start(helper(),{"--warm-background",QString::number(disk),QDir::toNativeSeparators(QDir(folder).filePath(id+".profile")),
        c["exe_path"].toString(),QString::number(c["slot"].toInt(1)),QString::number(c["quota"].toInt(10)),QString::number(c["priority"].toInt(32))});
}
void AutoLearning::closeObserver() {
    if(!observer||stopping) return;
    stopping=true;observer->closeWriteChannel();
}
void AutoLearning::drain(std::function<void()> done) {
    disk=-1;serial.clear();folder.clear();draining=std::move(done);closeObserver();drained();
}
void AutoLearning::drained() {
    if(!observer&&warmers.isEmpty()&&draining) {auto done=std::move(draining);draining={};QTimer::singleShot(0,this,std::move(done));}
}
