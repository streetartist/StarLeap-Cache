#include "window.h"
#include "capacity.h"
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QSystemTrayIcon>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {
const QString engineFile="StarLeapEngine.exe";
QString program(const QString &name) { return QDir(QCoreApplication::applicationDirPath()).filePath(name); }
QString normalize(const QString &path) { return QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath())); }
template<class Json> QString encoded(const Json &value) { return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact)); }
QJsonDocument stored(QSettings &s,const QString &key) { return QJsonDocument::fromJson(s.value(key).toString().toUtf8()); }
bool same(const QString &s,const QString &t) { return s.compare(t,Qt::CaseInsensitive)==0; }
bool confirm(QWidget *parent,const QString &title,const QString &text,const QString &label) {
    QMessageBox box(QMessageBox::Question,title,text,QMessageBox::NoButton,parent);
    box.setOption(QMessageBox::Option::DontUseNativeDialog);
    auto *proceed=box.addButton(label,QMessageBox::AcceptRole);
    auto *cancel=box.addButton("取消",QMessageBox::RejectRole); box.setDefaultButton(cancel); box.setEscapeButton(cancel);
    box.exec(); return box.clickedButton()==proceed;
}
}
MainWindow::MainWindow(const QString &workspace) {
    setWindowTitle("星跃缓存 · StarLeap Cache"); setWindowIcon(icon("task"));
    auto *menu=menuBar()->addMenu("程序");
    auto *openWindow=menu->addAction("打开主窗口",this,&MainWindow::restoreWindow);
    auto *hideOnClose=menu->addAction("关闭窗口时留在通知区域");
    hideOnClose->setCheckable(true);hideOnClose->setChecked(store.value("close_to_tray",true).toBool());
    connect(hideOnClose,&QAction::toggled,this,[this](bool on){store.setValue("close_to_tray",on);store.sync();});
    menu->addSeparator();
    auto *quit=menu->addAction("停止任务并退出",this,[this]{quitting=true;close();});
    quit->setShortcut(QKeySequence("Ctrl+Q"));
    tray=new QSystemTrayIcon(windowIcon(),this);
    auto *trayMenu=new QMenu(this);trayMenu->addAction(openWindow);trayMenu->addAction(hideOnClose);
    trayMenu->addSeparator();trayMenu->addAction(quit);
    tray->setContextMenu(trayMenu);tray->setToolTip("星跃缓存");tray->show();
    connect(tray,&QSystemTrayIcon::activated,this,[this](QSystemTrayIcon::ActivationReason why){
        if(why==QSystemTrayIcon::Trigger||why==QSystemTrayIcon::DoubleClick)restoreWindow();
    });
    resize(1040,700); setMinimumSize(720,480);
    if(auto *screen=QApplication::primaryScreen()) resize(size().boundedTo(screen->availableGeometry().size()));
    learning=new AutoLearning(this);
    learning->log=[this](const QString &s){append(s);};
    learning->changed=[this]{ if(!dir.isEmpty())store.setValue(group+"learning_status",encoded(learning->progress));
        if(apps)apps->updateProgress(learning->progress,ready&&front&&!front->offline,learningEnabled());};
    display=new TaskDisplay; setCentralWidget(display);
    bar=addToolBar("缓存任务操作"); bar->setMovable(false); bar->setFloatable(false);
    bar->setIconSize(QSize(32,32)); bar->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    action("new","新建","新建缓存任务","选择缓存目录、加速对象和缓存容量",[this]{configure(true);},"Ctrl+N");
    action("open","打开","打开已有任务","从原缓存目录恢复任务",[this]{openTask();},"Ctrl+O");
    action("remove","移除","移除任务记录","从列表移除记录，保留源盘和缓存文件",[this]{forget();});
    bar->addSeparator();
    action("start","启动","启动缓存","启动所选任务或确认重接",[this]{requestStart();},"F6");
    action("stop","停止","停止缓存","刷新并卸载当前任务的虚拟磁盘",[this]{stop();},"Shift+F6");
    action("disk","释放源盘","释放移动源盘","停止缓存后，将绑定的移动源盘交回 Windows 直接访问",[this]{releaseSource();});
    bar->addSeparator();
    action("config","设置","任务设置","磁盘与内存容量、源盘写入、预读及准入策略",[this]{configure(false);},"Alt+Return");
    action("apps","应用加速","应用加速","添加游戏和程序，查看自动学习进度",[this]{appDialog();});
    action("log","日志","运行日志","查看或导出本次运行日志",[this]{logDialog();});
    action("refresh","刷新","刷新设备","重新检测磁盘、卷和可用空间",[this]{onlineAttempted=false;attemptedLetters.clear();scan();},"F5");
    bar->addSeparator();
    action("admin","提权","以管理员身份重启","请求 Windows 管理员权限",[this]{elevateWindow();});
    action("info","关于","关于星跃缓存","版本和后端信息",[this]{
        QMessageBox::about(this,"关于星跃缓存","<b>星跃缓存 0.1.4</b> · StarLeap Cache<p>Qt "+QString(qVersion())+
            " · Open CAS Framework · Windows ETW</p><p>WinSpd - Windows Storage Proxy Driver, Copyright (C) Bill Zissimopoulos<br>"
            "<a href=\"https://github.com/winfsp/winspd\">WinSpd 项目主页</a></p>");});
    logsDialog=new QDialog(this); logsDialog->setWindowTitle("运行日志"); logsDialog->resize(710,430);
    auto *logLayout=new QVBoxLayout(logsDialog); logs=new QPlainTextEdit; logs->setReadOnly(true); logs->setMaximumBlockCount(2400);
    logs->setAccessibleName("运行日志"); logLayout->addWidget(logs);
    auto *buttons=new QDialogButtonBox; auto *exportBtn=buttons->addButton("导出日志…",QDialogButtonBox::ActionRole);
    connect(exportBtn,&QPushButton::clicked,this,[this]{
        auto file=QFileDialog::getSaveFileName(logsDialog,"导出运行日志","StarLeap.log","日志 (*.log *.txt)");
        if(file.isEmpty()) return; QSaveFile out(file); auto data=logs->toPlainText().toUtf8();
        if(!out.open(QIODevice::WriteOnly)||out.write(data)!=data.size()||!out.commit()) problem("日志保存失败。"+out.errorString());
    });
    connect(buttons->addButton("关闭",QDialogButtonBox::RejectRole),&QPushButton::clicked,logsDialog,&QDialog::hide);
    logLayout->addWidget(buttons);
    notice=new QLabel; notice->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    driver=new QLabel; memory=new QLabel; statusBar()->addWidget(notice,1); statusBar()->addPermanentWidget(driver); statusBar()->addPermanentWidget(memory);
    connect(display->tree,&QTreeWidget::currentItemChanged,this,[this](QTreeWidgetItem *item){
        if(!item||engine||changing) return; if(item->parent()) item=item->parent();
        auto path=item->data(0,Qt::UserRole).toString(); if(!same(path,dir)) select(path);
    });
    display->tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(display->tree,&QTreeWidget::itemDoubleClicked,this,[this](QTreeWidgetItem *item){
        if(item && !item->parent() && !changing && !describing) configure(false);
        else if(item && item->parent()) {
            auto path=item->data(0,Qt::UserRole+1).toString();
            if(!path.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        }
    });
    connect(display->tree,&QTreeWidget::customContextMenuRequested,this,[this](const QPoint &pos){
        if(auto *it=display->tree->itemAt(pos)) display->tree->setCurrentItem(it);
        QMenu menu; for(const auto &key:{"new","open","start","stop","config","apps","remove"}) menu.addAction(actions[key]);
        menu.exec(display->tree->viewport()->mapToGlobal(pos));
    });
    for(auto v:stored(store,"task_directories").array()) if(v.isString()) tasks<<v.toString();
    ids=stored(store,"task_guids").object();
    QString prev=workspace.isEmpty()?store.value("last_workspace").toString():workspace;
    if(prev.isEmpty()&&!tasks.isEmpty()) prev=tasks.front();
    select(prev);
    auto *timer=new QTimer(this); connect(timer,&QTimer::timeout,this,[this]{
        memory->setText(memoryText()); ++tick;
        if(tick%5==0 || waiting || (ready&&!front)) scan();
    }); timer->start(1000); memory->setText(memoryText()); scan();
}
MainWindow::~MainWindow() {
    // Auxiliary process completion can emit signals while QObject deletes its children.
    for(auto *child:findChildren<QObject *>()) QObject::disconnect(child,nullptr,this,nullptr);
    learning->changed={};learning->log={};
}
void MainWindow::action(const QString &key,const QString &text,const QString &label,const QString &tip,
                        std::function<void()> fn,const QString &shortcut) {
    auto *act=bar->addAction(icon(key),text); actions[key]=act;
    act->setToolTip(tip); if(!shortcut.isEmpty()) act->setShortcut(QKeySequence(shortcut));
    bar->widgetForAction(act)->setAccessibleName(label);
    connect(act,&QAction::triggered,this,[fn]{fn();});
}
void MainWindow::controls() {
    bool idle=!engine&&!changing;
    for(const auto &key:{"new","open"}) actions[key]->setEnabled(idle);
    bool has=!dir.isEmpty(), bound=manifest();
    actions["remove"]->setEnabled(idle&&has);
    actions["config"]->setEnabled(has&&!changing&&!describing);
    actions["apps"]->setEnabled(has&&!changing);
    actions["start"]->setEnabled(idle&&has&&!describing);
    actions["start"]->setText(bound?"重接":"启动");
    bar->widgetForAction(actions["start"])->setAccessibleName(bound?"重接缓存":"启动缓存");
    actions["stop"]->setEnabled(ready&&!stopping&&!changing);
    bool releasable=false;
    for(const auto &d:devices.disks) if(d.offline&&matchesSource(d,binding)) {releasable=true;break;}
    actions["disk"]->setVisible(binding.value("mobile").toInt()!=0 && binding.value("source_volume").toString().isEmpty());
    actions["disk"]->setEnabled(idle&&releasable&&!describing);
    actions["admin"]->setVisible(!administrator()); actions["admin"]->setEnabled(idle);
    display->tasks(tasks,dir,!idle,ids);
    if(apps) apps->updateProgress(learning->progress,ready&&front&&!front->offline&&!stopping,learningEnabled());
}
bool MainWindow::manifest() const { return !dir.isEmpty()&&QFileInfo::exists(QDir(dir).filePath("pair.slc-state")); }
void MainWindow::select(const QString &folder) {
    if(engine||changing) return;
    if(apps) { delete apps.data(); apps.clear(); }
    dir=folder.isEmpty()?QString():normalize(folder);
    for(const auto &candidate:tasks) if(same(normalize(candidate),dir)) {dir=candidate;break;}
    if(!dir.isEmpty()&&!tasks.contains(dir)) tasks<<dir;
    auto hash=QCryptographicHash::hash(dir.toLower().toUtf8(),QCryptographicHash::Sha256).toHex().left(24);
    group="sessions/"+QString::fromLatin1(hash)+"/";
    config=stored(store,group+"config").object();library=stored(store,group+"applications").object();
    if(!store.contains(group+"applications")) {
        for(const auto &entry:stored(store,group+"profiles").object()) {
            auto before=entry.toObject();QString exe=before["exe_path"].toString();
            if(!exe.isEmpty()&&QFileInfo(exe).isFile())library[normalize(exe).toLower()]=before;
        }
    }
    learning->restore(stored(store,group+"learning_status").object());
    store.setValue("last_workspace",dir); store.setValue("task_directories",encoded(QJsonArray::fromStringList(tasks)));
    waiting=false; probing=false; describing=false; ready=false; front.reset(); binding={}; device={}; stats={};
    display->clearDetails();
    if(dir.isEmpty()) { setState("尚无任务"); notice->setText("点击“新建”创建缓存任务，或“打开”已有缓存目录。"); }
    else { setState(manifest()?"待确认重接":"未启动"); notice->setText(dir); display->configured(config.value("ram").toInteger(64),config.value("l2").toInteger(256),config.value("readahead").toBool(),config.value("nhit").toBool()); }
    controls(); describe();syncLearning();
}
void MainWindow::persist() {
    if(dir.isEmpty()) return;
    store.setValue(group+"config",encoded(config)); store.setValue(group+"applications",encoded(library)); store.sync();
}
void MainWindow::rememberGuid(const QString &guid) {
    if(!guid.isEmpty()&&ids.value(dir).toString()!=guid) { ids.insert(dir,guid); store.setValue("task_guids",encoded(ids)); }
}
void MainWindow::describe() {
    if(!manifest()||describing) return;
    describing=true; controls(); QString at=dir;
    smallJob(engineFile,{"--describe"},[this,at](int code,const QString &out){
        if(dir!=at) return; describing=false;
        auto info=QJsonDocument::fromJson(out.toUtf8()).object();
        if(code||info.isEmpty()) { append("读取缓存绑定失败　"+out.trimmed()); }
        else { binding=info; config["source"]=info["mobile"].toInt()?1:0;
            if(!config.contains("l2"))config["l2"]=info["cache_mib"];
            auto file=info["cache_file"].toString();
            display->value("cacheFile",file.isEmpty()?"关闭":QDir::toNativeSeparators(QDir(dir).filePath(file)));
            if(!engine)display->configured(config.value("ram").toInteger(64),config.value("l2").toInteger(),config.value("readahead").toBool(),config.value("nhit").toBool());
            rememberGuid(info["guid"].toString()); }
        controls();
    });
}
void MainWindow::setState(const QString &s) { state=s; display->value("state",s); tray->setToolTip("星跃缓存 · "+s); }
void MainWindow::append(const QString &line) { qInfo().noquote()<<line; logs->appendPlainText(QTime::currentTime().toString("HH:mm:ss")+"  "+line); }
void MainWindow::problem(const QString &text) {
    append(text); notice->setText(text); notice->setToolTip(text);
    auto *box=new QMessageBox(QMessageBox::Warning,"星跃缓存",text,QMessageBox::Ok,this);
    box->button(QMessageBox::Ok)->setText("确定"); box->setAttribute(Qt::WA_DeleteOnClose); box->open();
}
void MainWindow::configure(bool create) {
    QString path=dir;
    if(create) {
        path=QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath("StarLeap Cache/"+
               QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
    }
    TaskForm form(this,path,create?QJsonObject():config,create?QJsonObject():binding,devices,create,engine!=nullptr);
    if(form.exec()!=QDialog::Accepted) return;
    auto updated=form.values();
    if(create) select(form.directory());
    config=updated;persist();attemptedLetters.clear(); if(!config.value("keep_letters").toBool())releaseLetters(ids.value(dir).toString());syncLearning();
    if(!engine) display->configured(config.value("ram").toInteger(64),config.value("l2").toInteger(binding.value("cache_mib").toInteger(256)),config.value("readahead").toBool(),config.value("nhit").toBool());
    notice->setText(engine?"配置已保存，下次启动时应用。":"已保存缓存任务配置。");
    controls(); if(create) requestStart();
}
void MainWindow::openTask() {
    auto path=QFileDialog::getExistingDirectory(this,"打开已有缓存任务",dir);
    if(path.isEmpty()) return;
    if(!QFileInfo::exists(QDir(path).filePath("pair.slc-state"))) return problem("所选目录中找不到缓存绑定文件 pair.slc-state。");
    select(path);
}
void MainWindow::forget() {
    if(engine||dir.isEmpty()) return;
    if(!confirm(this,"移除任务记录","从列表移除这个任务？\n缓存文件和源盘数据会保留。\n"+dir,"移除记录")) return;
    releaseLetters(ids.value(dir).toString());tasks.removeAll(dir); ids.remove(dir); store.setValue("task_guids",encoded(ids));
    select(tasks.isEmpty()?QString():tasks.front());
}
void MainWindow::logDialog() { logsDialog->show(); logsDialog->raise(); logsDialog->activateWindow(); }
void MainWindow::appDialog() {
    if(!apps) apps=new AppsForm(this,library,[this](const QJsonObject &a){library=a;persist();syncLearning();});
    apps->updateProgress(learning->progress,ready&&front&&!front->offline,learningEnabled());
    apps->show();apps->raise();apps->activateWindow();
}
bool MainWindow::learningEnabled() const {
    bool cache=(!engine || device.isEmpty()) ? (config.value("ram").toInteger(64)>0 || config.value("l2").toInteger(256)>0) :
        (device.value("ram_mib").toInteger()>0 || device.value("cache_bytes").toInteger()>0);
    return cache && config.value("learn_apps").toBool(true);
}
void MainWindow::syncLearning() {
    bool enabled=learningEnabled();
    bool active=enabled&&engine&&ready&&!stopping&&front&&!front->offline&&!binding.isEmpty();
    learning->setTarget(active?front->number:-1,active?device.value("guid").toString():QString(),dir,binding.value("cache_file").toString(),library);
    if(dir.isEmpty()) return;
    display->value("appFeature",enabled?QString("开启 · %1 个应用").arg(library.size()):"关闭");
    if(!detachedLetters.contains(ids.value(dir).toString()))
        display->value("letterPolicy",config.value("keep_letters").toBool()?"断开时保留":"断开时释放");
}
void MainWindow::elevateWindow() {
    if(engine||changing)return;persist();setEnabled(false);if(ownership)ownership->release();
    QString error=elevate(dir);if(error.isEmpty()){quitting=true;close();return;}
    if(ownership){if(ownership->acquire()!=SingleInstance::Primary){quitting=true;close();return;}ownership->attach(this);}setEnabled(true);problem(error);
}
void MainWindow::requestStart() {
    if(engine||changing||dir.isEmpty()) return; if(!administrator()) return elevateWindow();
    if(!retiringGuid.isEmpty()){notice->setText("正在等待 Windows 完成上一次卸载。");scan();return;}
    if(manifest()) askReconnect(); else if(config.value("source_uid").toString().isEmpty()) configure(false); else prepare("--create");
}
void MainWindow::askReconnect() {
    if(reconnect) { reconnect->raise(); return; }
    auto *box=new QMessageBox(this); reconnect=box; box->setWindowTitle("重接原缓存");
    box->setOption(QMessageBox::Option::DontUseNativeDialog);
    bool interrupted=QFileInfo::exists(QDir(dir).filePath("pair.slc-active"));
    auto saved=binding.value("cache_mib").toInteger(), desired=config.value("l2").toInteger(saved);
    if(!saved||desired!=saved) {
        box->setWindowTitle("连接加速对象");
        box->setText(!desired?"连接后直接从源数据读取，二级缓存已关闭。":"连接时将按新容量建立二级缓存。");
        box->setInformativeText(!desired ? (config.value("ram").toInteger(64)?"一级缓存将从空内存开始学习。":"两级缓存均已关闭，虚拟盘以直通模式运行。") :
            "以前的缓存文件会保留，本次将从源数据重新填充。");
        auto *connectButton=box->addButton("连接",QMessageBox::AcceptRole);
        auto *cancel=box->addButton("取消",QMessageBox::RejectRole);box->setDefaultButton(cancel);
        connect(box,&QMessageBox::finished,this,[this,box,connectButton,interrupted,saved,desired]{
            bool go=box->clickedButton()==connectButton;reconnect.clear();waiting=false;box->deleteLater();
            if(go)prepare(interrupted||saved!=desired?"--reattach-cold":"--reattach-confirmed");
        });box->open();return;
    }
    box->setText(interrupted?"上次会话没有完整提交。":"移动硬盘在断开期间是否修改过？");
    box->setInformativeText(interrupted?"冷重建会保留源数据，重新学习缓存。":"确认未修改后，星跃会核对设备身份，再使用原二级缓存。");
    auto *reuse=box->addButton("确认未修改，复用缓存",QMessageBox::AcceptRole); reuse->setEnabled(!interrupted);
    auto *cold=box->addButton("已修改或不确定，冷重建",QMessageBox::ActionRole);
    auto *cancel=box->addButton("暂不连接",QMessageBox::RejectRole); box->setDefaultButton(cancel); box->setEscapeButton(cancel);
    connect(box,&QMessageBox::finished,this,[this,box,reuse,cold](int){ auto *clicked=box->clickedButton();
        reconnect.clear(); waiting=false; box->deleteLater();
        if(clicked==reuse) prepare("--reattach-confirmed"); else if(clicked==cold) prepare("--reattach-cold");
    }); box->open();
}
void MainWindow::prepare(const QString &mode) {
    if(engine||changing) return;
    if(!QFileInfo(program(engineFile)).isFile()) return problem("缺少星跃缓存引擎，请完整解压程序包。");
    if(!QDir().mkpath(dir)) return problem("无法创建缓存目录。");
    bool creating=mode=="--create";
    bool newFile=mode!="--reattach-confirmed";
    auto diskMiB=newFile?config.value("l2").toInteger(256):binding.value("cache_mib").toInteger();
    auto capacityError=Capacity(dir).problem(config.value("ram").toInteger(64),diskMiB,newFile);
    if(!capacityError.isEmpty()) return problem(capacityError);
    std::optional<Disk> match;
    auto volume=(creating?config:binding).value("source_volume").toString();
    for(const auto &d:devices.disks) {
        if(d.frontend() || (volume.isEmpty()&&!d.mobile()))continue;
        if(creating) {
            const auto uid=config.value("source_uid").toString();
            if(uid.isEmpty() || (uid!=d.selectionId() && uid!=d.unique && uid!="GPT/"+d.gpt &&
                uid!=QString("MBR/%1/%2/%3").arg(d.mbr).arg(d.bytes).arg(d.serial)))continue;
            if(!volume.isEmpty() && std::none_of(d.volumes.cbegin(),d.volumes.cend(),[&](const Volume &v){
                return v.id()==volume && v.startOffset==config["volume_offset"].toInteger() &&
                    v.partitionBytes==quint64(config["volume_bytes"].toInteger());}))continue;
        } else if(!matchesSource(d,binding))continue;
        if(match)return problem("旧任务的设备标识对应多个磁盘。请打开任务设置，重新选择带盘符和分区号的加速对象。");
        match=d;
    }
    if(!volume.isEmpty()) {
        if(!match)return problem("找不到已选的数据分区，请连接原盘并刷新。");
        if(!confirm(this,"连接数据分区",QString("将通过星跃虚拟盘访问 %1。请先关闭这个分区上的文件。其他分区可继续使用。")
            .arg(config.value("disk_label").toString("选定分区")),"连接分区"))return;
        return start(mode,match);
    }
    if(!match) {
        if(!creating) return start(mode);
        return problem("找不到所选的移动磁盘。请刷新设备，并在任务设置中重新选择。");
    }
    if(!match->offline) {
        QString text=QString("将磁盘 %1（%2，%3）设为脱机，并通过星跃虚拟磁盘访问？\n请先关闭此盘上打开的文件。")
                      .arg(match->number).arg(match->name,sizeText(match->bytes));
        if(!confirm(this,"准备移动硬盘",text,"脱机并连接")) return;
    }
    transition(*match,false,[this,mode,match](const QString &err){ if(err.isEmpty()) start(mode,match); else problem(err); });
}

void MainWindow::start(const QString &mode,const std::optional<Disk> &source) {
    if(engine||changing) return;
    QStringList args={mode,"--ram-mib",QString::number(config.value("ram").toInteger(64)),
        "--owner-pid",QString::number(QCoreApplication::applicationPid())};
    if(mode!="--reattach-confirmed") args<<"--l2-mib"<<QString::number(config.value("l2").toInteger(256));
    if(mode!="--reattach-confirmed"||config.value("override").toBool()) {
        if(mode=="--reattach-confirmed") args<<"--set-policy";
        if(config.value("nhit").toBool()) args<<"--nhit";
        if(config.value("readahead").toBool()) args<<"--readahead";
    }
    if(mode=="--create") {
        if(!source) return problem("请选择并确认移动源盘。");
        auto volume=config.value("source_volume").toString();
        if(volume.isEmpty())args<<"--source-disk"<<QString::number(source->number);
        else args<<"--source-volume"<<QString("%1,%2,%3").arg(volume).arg(config["volume_offset"].toInteger()).arg(config["volume_bytes"].toInteger());
        args<<"--expected-source"<<source->engineId();
    }
    if(config.value("source").toInt()&&config.value("writable").toBool()) args<<"--source-write-through";
    attemptedLetters.clear();reserveError.clear();namedSerial.clear(); persist(); device={}; stats={}; display->clearDetails(); display->volumes(dir,{});
    display->configured(config.value("ram").toInteger(64),config.value("l2").toInteger(256),config.value("readahead").toBool(),config.value("nhit").toBool());
    front.reset(); pending.clear(); engineProblem.clear(); lost=waiting=ready=onlineAttempted=stopping=false;
    engine=new QProcess(this); auto *p=engine; p->setProcessChannelMode(QProcess::MergedChannels); p->setWorkingDirectory(dir);
    auto drain=[this,p](bool final){
        if(engine!=p) return; pending+=p->readAllStandardOutput();
        qsizetype end;
        while((end=pending.indexOf('\n'))>=0) { auto entry=pending.left(end); pending.remove(0,end+1); line(QString::fromUtf8(entry).trimmed()); }
        if(final&&!pending.isEmpty()) { line(QString::fromUtf8(pending).trimmed()); pending.clear(); }
    };
    connect(p,&QProcess::readyReadStandardOutput,this,[drain]{drain(false);});
    auto finished=[this,p,drain,source](int code) {
        if(engine!=p) return; drain(true); bool clean=code==0,closingNow=closing;
        retiringGuid=device.value("guid").toString();engine=nullptr; ready=stopping=closing=false; front.reset(); display->volumes(dir,{}); display->value("number","—");scan();
        waiting=lost&&manifest(); learning->drain();
        const QString owner=ids.value(dir).toString();
        if(waiting && config.value("keep_letters").toBool() && !owner.isEmpty()) {
            QStringList letters;
            const auto remembered=config.value("last_letters").toObject();
            for(const auto &value:remembered) if(!value.toString().isEmpty())letters.append(value.toString());
            if(!letters.isEmpty())detachedLetters.insert(owner,letters);
            reserveLetters();
        } else releaseLetters(owner);
        p->deleteLater();
        setState(waiting?"等待原盘":(clean?"已停止":"启动或运行失败"));
        QString message=waiting?"源盘已断开。重新接入后可确认是否复用缓存。":(clean?"已停止缓存，可安全断开源盘。":"引擎退出，请查看运行日志。");
        if(!clean && !engineProblem.isEmpty())message=engineProblem;
        append(message+QString("（退出码 %1）").arg(code)); notice->setText(message); controls(); describe();
        if(!clean&&!lost) {
            quitting=closingNow=false;
            if(source && config.value("source_volume").toString().isEmpty() && binding.value("source_volume").toString().isEmpty() && !source->offline && retiringGuid.isEmpty()) {
                transition(*source,true,[this](const QString &error){
                    append(error.isEmpty()?"连接未完成，原移动硬盘已交回 Windows。":"恢复原盘联机失败。"+error);
                    scan();
                });
            }
            if(!engineProblem.isEmpty())problem(engineProblem);else logDialog();
        }
        if(closingNow) QTimer::singleShot(0,this,&QWidget::close);
    };
    connect(p,&QProcess::finished,this,[finished](int code,QProcess::ExitStatus){finished(code);});
    connect(p,&QProcess::errorOccurred,this,[this,p,finished](QProcess::ProcessError err){ if(err==QProcess::FailedToStart){append(p->errorString());finished(-1);} });
    setState("启动中"); notice->setText("正在连接缓存和虚拟磁盘。"); append("正在连接加速对象。");
    p->start(program(engineFile),args); controls();
}
void MainWindow::line(const QString &text) {
    if(text.isEmpty()) return;
    if(text.startsWith("STATS ")) {
        auto next=QJsonDocument::fromJson(text.mid(6).toUtf8()).object();
        if(!next.isEmpty()) { stats=next; display->stats(stats,device);  }
        return;
    }
    if(text.startsWith("VOLUME-BUSY"))engineProblem="所选分区正在使用。请关闭该盘上打开的文件和程序，再连接。";
    if(text=="CAPACITY-RAM") append("Windows 当前可分配内存不足，请减少一级缓存后重试。");
    if(text=="CAPACITY-INDEX"||text.contains("Not enough free RAM",Qt::CaseInsensitive)) append("二级缓存索引需要更多可用内存，请减少缓存容量。");
    if(text=="CAPACITY-DISK") append("所选位置没有足够的可用空间，或文件系统无法容纳该大小的缓存文件。");
    if(text=="ENGINE-BUSY") append("已有星跃缓存引擎正在运行。");
    if(text.startsWith("SOURCE-REFUSED")||text.contains("refused",Qt::CaseInsensitive)) append("无法确认源盘或缓存身份，请核对设备及上次停止状态。");
    if(text.startsWith("DEVICE ")) {
        device=QJsonDocument::fromJson(text.mid(7).toUtf8()).object(); display->device(device);
        rememberGuid(device.value("guid").toString()); releaseLetters(device.value("guid").toString()); controls(); describe();
    } else if(text.startsWith("OCF-POLICY ")) {
        auto number=[&](const QString &key){return QRegularExpression("\\b"+key+"=(\\d+)").match(text).captured(1).toInt();};
        int n=number("nhit_reads"); display->value("ahead",(number("readahead")?QString("64 KiB"):QString("关闭"))+" / "+(n?QString::number(n)+" 次":"关闭"));
    } else if(text.startsWith("READY:")) {
        ready=true;config["override"]=false;persist();setState("运行中"); notice->setText("正在监测前台读写。"); controls(); scan();
    } else if(text.startsWith("SOURCE-LOST")) { lost=true; setState("源盘已断开");append("源盘已断开，正在结束本次连接。"); }
}
void MainWindow::scan() {
    if(scanning||changing) return; scanning=true;
    auto *watcher=new QFutureWatcher<Inventory>(this);
    connect(watcher,&QFutureWatcher<Inventory>::finished,this,[this,watcher]{
        scanning=false; auto next=watcher->result(); watcher->deleteLater();
        if(!next.error.isEmpty()&&next.error!=devices.error) append(next.error);
        devices=next; driver->setText("WinSpd　"+devices.driver); if(!changing) applyScan();
    }); watcher->setFuture(QtConcurrent::run(inventory));
}
void MainWindow::applyScan() {
    if(!devices.error.isEmpty()) return;
    if(!retiringGuid.isEmpty()) {
        bool present=false;for(const auto &d:devices.disks)if(d.frontend()&&same(d.serial,retiringGuid))present=true;
        if(!present)retiringGuid.clear();
    }
    if(!detachedLetters.isEmpty())reserveLetters();
    if(engine&&ready&&!stopping) {
        QString guid=device.value("guid").toString(); std::optional<Disk> found;
        for(const auto &d:devices.disks) if(d.frontend()&&!d.system&&!d.boot&&d.number>0&&!guid.isEmpty()&&same(d.serial,guid)) {
            if(found) {append("多个虚拟盘具有相同序列号，已放弃联机。");return;} found=d;
        }
        front=found;
        if(front) {
            if(namedSerial!=guid){auto error=namePresentation(*front,guid);if(error.isEmpty())namedSerial=guid;}
            display->value("number",QString::number(front->number)+(front->offline?"（脱机）":"")); display->volumes(dir,front->volumes);
            if(front->offline&&!onlineAttempted) {
                onlineAttempted=true; transition(*front,true,[this](const QString &error){
                    if(!error.isEmpty()) problem("虚拟磁盘联机失败。"+error);
                    else scan();
                });
            }
            if(!front->offline&&!changing)syncLetters();
        } else { display->value("number","正在识别…"); display->volumes(dir,{}); }
    } else if(!engine&&waiting&&!probing&&!reconnect&&config.value("auto_prompt").toBool(true)) {
        for(const auto &d:devices.disks) if(matchesSource(d,binding)) {waiting=false;askReconnect();break;}
        if(waiting&&binding.value("mobile").toInt()) {
            probing=true; QString at=dir;
            smallJob(engineFile,{"--probe-source"},[this,at](int code,const QString &){
                if(dir!=at) return; probing=false;
                if(!code&&!engine&&waiting&&!reconnect&&config.value("auto_prompt").toBool(true)) { waiting=false; askReconnect(); }
            });
        }
    }
    syncLearning();controls();
}
void MainWindow::transition(const Disk &disk,bool online,std::function<void(const QString &)> done) {
    if(changing) {done("磁盘状态正在变化，请稍后重试。");return;}
    changing=true; controls(); QString cacheDir=dir;
    auto *watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcher<QString>::finished,this,[this,watcher,done]{
        QString error=watcher->result(); watcher->deleteLater(); changing=false; controls(); done(error);
    });
    watcher->setFuture(QtConcurrent::run([disk,online,cacheDir]{return setDiskOnline(disk,online,cacheDir);}));
}
void MainWindow::smallJob(const QString &file,const QStringList &args,std::function<void(int,const QString &)> done,bool stream) {
    auto *p=new QProcess(this); if(!dir.isEmpty()) p->setWorkingDirectory(dir); p->setProcessChannelMode(QProcess::MergedChannels);
    auto bytes=std::make_shared<QByteArray>();
    auto drain=[this,p,bytes,stream]{ auto chunk=p->readAllStandardOutput(); bytes->append(chunk);
        if(stream&&!chunk.trimmed().isEmpty()) append(QString::fromUtf8(chunk).trimmed()); };
    connect(p,&QProcess::readyReadStandardOutput,this,drain);
    auto complete=[p,bytes,drain,done](int code){
        if(p->property("completed").toBool()) return; p->setProperty("completed",true); drain();
        QString out=QString::fromUtf8(*bytes); if(code<0&&out.isEmpty()) out=p->errorString(); done(code,out); p->deleteLater();
    };
    connect(p,&QProcess::finished,this,[complete](int code,QProcess::ExitStatus){complete(code);});
    connect(p,&QProcess::errorOccurred,this,[complete](QProcess::ProcessError e){if(e==QProcess::FailedToStart) complete(-1);});
    p->start(program(file),args);
}
void MainWindow::stop() {
    if(!engine||stopping) return; if(changing||!ready) {closing=false;return problem("请等待当前操作完成后再停止缓存。");}
    auto *running=engine; stopping=true;controls();setState("停止中");
    learning->drain([this,running]{if(engine!=running)return;
    auto reject=[this](const QString &message){quitting=stopping=closing=false;restoreWindow();setState("运行中");controls();problem(message);};
    auto signal=[this,running,reject](const QString &error){
        if(engine!=running) return; if(!error.isEmpty()) return reject(error);
        smallJob(engineFile,{"--stop",QString::number(running->processId())},[this,running,reject](int code,const QString &out){
            if(code&&engine==running) reject("引擎未能处理停止请求。"+out.trimmed());
        });
    };
    if(device.value("readonly").toInt()==0) {
        if(!front || !same(front->serial,device.value("guid").toString())) return reject("虚拟磁盘仍在识别。请刷新设备，稍后再停止。");
        notice->setText("正在刷新并卸载虚拟磁盘。"); transition(*front,false,signal);
    } else signal({});
    });
}
void MainWindow::releaseSource() {
    if(engine||changing||!manifest()||!binding.value("source_volume").toString().isEmpty()) return;
    if(!administrator()) return elevateWindow();
    std::optional<Disk> found;
    for(const auto &d:devices.disks) if(matchesSource(d,binding)) {
        if(found) return problem("发现多个身份相同的源盘，请仅保留目标设备。"); found=d;
    }
    if(!found||!found->offline) return problem("无法找到已脱机的原移动硬盘。");
    if(!confirm(this,"释放移动源盘",QString("将磁盘 %1（%2）交回 Windows 直接访问？\n如果在盘上写入，下次连接缓存时请选择冷重建。")
        .arg(found->number).arg(found->name),"交回 Windows")) return;
    waiting=false;releaseLetters(ids.value(dir).toString());
    transition(*found,true,[this](const QString &error){ if(!error.isEmpty()) problem(error);
        else { notice->setText("源盘已交回 Windows。"); scan(); } });
}
void MainWindow::releaseLetters(const QString &owner) {
    detachedLetters.remove(owner);
    reservations.release(owner);
}
void MainWindow::reserveLetters() {
    for(auto it=detachedLetters.cbegin();it!=detachedLetters.cend();++it) {
        QStringList held;
        for(const auto &letter:it.value()) {
            if(reservations.holds(it.key(),letter)) held<<letter+":";
        }
        if(!held.isEmpty()&&it.key()==ids.value(dir).toString()){
            display->value("letterPolicy","已保留 "+held.join("、"));
        }
    }
}
void MainWindow::syncLetters() {
    if(!front||front->volumes.isEmpty())return;
    auto volumes=front->volumes;std::sort(volumes.begin(),volumes.end(),[](const Volume &a,const Volume &b){return a.startOffset<b.startOffset;});
    const QString owner=device.value("guid").toString();auto remembered=config.value("last_letters").toObject(),next=remembered;
    for(int i=0;i<volumes.size();++i) {
        const auto &v=volumes[i];if(v.startOffset<0)continue;
        QString part=QString::number(v.startOffset);
        QString current=v.mountPath.size()==3&&v.mountPath[1]==':'?v.mountPath.left(1).toUpper():QString();
        QString want=i==0?config.value("letter").toString():QString();
        if(want.isEmpty()&&config.value("keep_letters").toBool())want=remembered[part].toString();
        const QString attempt=part+"/"+want;
        if(!want.isEmpty()&&want!=current&&!attemptedLetters.contains(attempt)) {
            attemptedLetters.insert(attempt);reservations.release(owner,want);if(!current.isEmpty())reservations.release(owner,current);
            changing=true;controls();auto *job=new QFutureWatcher<QString>(this);
            connect(job,&QFutureWatcher<QString>::finished,this,[this,job]{auto err=job->result();job->deleteLater();changing=false;
                if(!err.isEmpty()){notice->setText(err);append(err);}controls();scan();});
            job->setFuture(QtConcurrent::run(assignLetter,*front,v,want));return;
        }
        if(!current.isEmpty()){
            next[part]=current;
            if(config.value("keep_letters").toBool()){
                auto error=reservations.retain(owner,*front,v,current);
                if(!error.isEmpty()&&error!=reserveError){reserveError=error;append(error);}
            }
        }
    }
    if(next!=remembered){config["last_letters"]=next;persist();}
}
void MainWindow::restoreWindow() {
    if(isMinimized())showNormal();else show();
    raise();activateWindow();
    if(auto *modal=QApplication::activeModalWidget()){modal->raise();modal->activateWindow();}
}
void MainWindow::closeEvent(QCloseEvent *event) {
    if(!quitting && store.value("close_to_tray",true).toBool() && QSystemTrayIcon::isSystemTrayAvailable()){
        event->ignore();hide();
        if(!store.value("tray_hint_seen",false).toBool()){
            tray->showMessage("星跃缓存正在后台运行","点击通知区域中的星跃图标可打开主窗口。");
            store.setValue("tray_hint_seen",true);
        }
        return;
    }
    if(changing || (engine && !ready)) {quitting=false;event->ignore();restoreWindow();notice->setText("请等待当前磁盘操作完成后退出。");return;}
    quitting=true;
    if(engine) {event->ignore();closing=true;stop();return;}
    persist(); event->accept();
}
