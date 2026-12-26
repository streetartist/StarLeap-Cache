#include "forms.h"
#include "capacity.h"
#include <QDoubleSpinBox>
#include <QTimer>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStorageInfo>
#include <QTableWidget>
#include <QVBoxLayout>
#include <windows.h>

namespace {
QLabel *hint(const QString &text) { auto *l=new QLabel(text);l->setWordWrap(true);l->setStyleSheet("color:#465767;");return l; }
QSpinBox *spin(int minimum,int maximum,int value,const QString &unit={}) {
    auto *b=new QSpinBox;b->setRange(minimum,maximum);b->setValue(value);b->setSuffix(unit);return b;
}
QDoubleSpinBox *mibField(qint64 minimum,qint64 value) {
    auto *input=new QDoubleSpinBox;
    input->setDecimals(0);
    input->setRange(double(minimum),double(INT64_MAX / SL_MIB));
    input->setSuffix(" MiB");
    input->setValue(double(value));
    input->setKeyboardTracking(false);
    return input;
}
QWidget *buttons(QWidget *field,QPushButton *button) {
    auto *w=new QWidget;auto *l=new QHBoxLayout(w);l->setContentsMargins(0,0,0,0);l->addWidget(field,1);l->addWidget(button);return w;
}
QStorageInfo storageFor(QString path) {
    QFileInfo f(path);while(!f.exists()&&f.absolutePath()!=f.absoluteFilePath()) f=QFileInfo(f.absolutePath());
    return QStorageInfo(f.absoluteFilePath());
}
QString formatMiB(qint64 count) {return sizeText(qMax<qint64>(0,count)*1048576);}
}
TaskForm::TaskForm(QWidget *parent,const QString &directory,const QJsonObject &config,const QJsonObject &bound,
        const Inventory &devices,bool isNew,bool active):QDialog(parent),original(config),binding(bound),creating(isNew),running(active) {
    setWindowTitle(isNew?"新建缓存任务":"缓存配置");resize(755,525);
    auto *layout=new QVBoxLayout(this);
    auto *target=new QGroupBox("加速对象");auto *tf=new QFormLayout(target);layout->addWidget(target);
    disks=new QComboBox; disks->setAccessibleName("目标分区"); disks->addItem("选择要加速的分区…","");
    int prior=-1, preferred=-1, volumeCount=0, legacyMatches=0;
    auto savedVolume=config.value("source_volume").toString(bound.value("source_volume").toString());
    auto savedDisk=config.value("source_uid").toString();
    auto addTarget=[&](const Disk &d,const Volume *v){
        QString uid=d.selectionId(),volume=v?v->id():QString();
        if(uid.isEmpty() || (v && volume.isEmpty()))return;
        auto label=v?QString("%1　%2　·　磁盘 %3 分区 %4　·　%5").arg(v->name,sizeText(v->partitionBytes))
            .arg(d.number).arg(v->partitionNumber).arg(d.name):
            QString("整盘（所有分区）　%1　·　磁盘 %2　·　%3").arg(d.name).arg(d.number).arg(sizeText(d.bytes));
        disks->addItem(label,uid);
        int row=disks->count()-1; disks->setItemData(row,d.number,Qt::UserRole+1);
        disks->setItemData(row,volume,Qt::UserRole+2);
        if(v){disks->setItemData(row,v->startOffset,Qt::UserRole+3);disks->setItemData(row,qint64(v->partitionBytes),Qt::UserRole+4);preferred=row;++volumeCount;}
        if(!savedVolume.isEmpty()&&volume==savedVolume&&(savedDisk.isEmpty()||savedDisk==uid))prior=row;
        if(savedVolume.isEmpty()&&!v&&!savedDisk.isEmpty()&&(savedDisk==uid||savedDisk==d.unique||
            savedDisk=="GPT/"+d.gpt||savedDisk==QString("MBR/%1/%2/%3").arg(d.mbr).arg(d.bytes).arg(d.serial))){prior=row;++legacyMatches;}
    };
    for(const auto &d:devices.disks) if(!d.frontend())for(const auto &v:d.volumes)addTarget(d,&v);
    for(const auto &d:devices.disks) if(d.mobile()&&!d.frontend())addTarget(d,nullptr);
    if(legacyMatches>1)prior=-1;
    if(prior>0)disks->setCurrentIndex(prior);
    else if(bound.isEmpty()&&savedDisk.isEmpty()&&savedVolume.isEmpty()&&(volumeCount==1||disks->count()==2))
        disks->setCurrentIndex(volumeCount==1?preferred:1);
    if(!bound.isEmpty()&&prior<=0){disks->addItem(config["disk_label"].toString(savedVolume.isEmpty()?"已绑定的磁盘":"已绑定的分区"));disks->setCurrentIndex(disks->count()-1);}
    disks->setEnabled(bound.isEmpty()&&!active);tf->addRow("加速对象",disks);
    letters=new QComboBox;letters->setAccessibleName("虚拟盘符");letters->addItem("由 Windows 分配","");
    for(char letter='D';letter<='Z';++letter) letters->addItem(QString(QChar(letter))+":",QString(QChar(letter)));
    letters->setCurrentIndex(qMax(0,letters->findData(config["letter"].toString())));
    retain=new QCheckBox("原盘断开时保留已用盘符");retain->setChecked(config["keep_letters"].toBool());
    retain->setToolTip("保留期间盘符不可访问。确认重接后恢复原卷。多个数据卷分别记住各自的盘符。");
    auto *lr=new QHBoxLayout;lr->addWidget(letters);lr->addWidget(retain);lr->addStretch();tf->addRow("首个数据卷盘符",lr);
    auto *panels=new QHBoxLayout;layout->addLayout(panels,1);auto *left=new QVBoxLayout;panels->addLayout(left,3);
    Capacity budget(directory);
    auto *l1box=new QGroupBox("一级缓存 · 内存");auto *lf=new QFormLayout(l1box);left->addWidget(l1box);
    qint64 suggested=qint64(sl_ram_mib(budget.memoryBudget())/16/16)*16;
    ram=mibField(0,config["ram"].toInteger(suggested));ram->setAccessibleName("分配内存");ram->setSpecialValueText("关闭");
    lf->addRow("分配内存",ram);ramBudget=hint({});lf->addRow(ramBudget);
    auto *l2box=new QGroupBox("二级缓存 · 磁盘文件");auto *df=new QFormLayout(l2box);left->addWidget(l2box,1);
    stores=new QComboBox;stores->setAccessibleName("缓存存储盘");
    QString selectedRoot=storageFor(directory).rootPath();
    for(const auto &s:QStorageInfo::mountedVolumes()) if(s.isValid()&&s.isReady()&&!s.isReadOnly() &&
        GetDriveTypeW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(s.rootPath()).utf16()))==DRIVE_FIXED) {
        stores->addItem(QDir::toNativeSeparators(s.rootPath())+"　"+s.name()+"　"+sizeText(s.bytesAvailable())+" 可用",s.rootPath());
    }
    stores->setCurrentIndex(stores->findData(selectedRoot));stores->setEnabled(isNew);df->addRow("存储盘",stores);
    path=new QLineEdit(QDir::toNativeSeparators(directory));path->setAccessibleName("缓存目录");path->setReadOnly(!isNew);
    auto *browse=new QPushButton("浏览…");browse->setEnabled(isNew);df->addRow("缓存目录",buttons(path,browse));
    auto limit=budget.maxDisk(qint64(ram->value()));
    qint64 suggestedDisk=limit?qMax<qint64>(SL_OCF_MIN_MIB,limit/8):0;
    l2=mibField(0,config["l2"].toInteger(bound["cache_mib"].toInteger(suggestedDisk)));
    l2->setSpecialValueText("关闭");
    l2->setAccessibleName("磁盘缓存上限");auto *max=new QPushButton("使用上限");df->addRow("容量上限",buttons(l2,max));
    diskBudget=hint({});fileName=hint({});fileName->setTextInteractionFlags(Qt::TextSelectableByMouse);df->addRow(diskBudget);df->addRow("缓存文件",fileName);
    auto *policy=new QGroupBox("功能与策略");auto *features=new QVBoxLayout(policy);panels->addWidget(policy,2);
    auto check=[&](const QString &name,const char *key,bool initial){auto *b=new QCheckBox(name);b->setChecked(config[key].toBool(initial));features->addWidget(b);return b;};
    ahead=check("顺序读取时提前预读","readahead",true);nhit=check("重复读取后再缓存（N-hit）","nhit",false);
    apps=check("学习已添加应用的启动读取","learn_apps",true);prompt=check("原盘返回时提醒确认重接","auto_prompt",true);
    allowWrite=check("允许同步写回原盘","writable",false);features->addWidget(hint("关闭同步写回时，虚拟磁盘只读。二级索引按容量和可用内存自动选择粒度。"));features->addStretch();
    validation=hint({});layout->addWidget(validation);auto *bottom=new QDialogButtonBox;
    save=bottom->addButton(isNew?"创建并启用":"保存设置",QDialogButtonBox::AcceptRole);bottom->addButton("取消",QDialogButtonBox::RejectRole);layout->addWidget(bottom);
    connect(bottom,&QDialogButtonBox::rejected,this,&QDialog::reject);
    connect(bottom,&QDialogButtonBox::accepted,this,[this]{capacity();if(save->isEnabled())accept();});
    connect(stores,&QComboBox::activated,this,[this,directory](int){auto root=stores->currentData().toString();path->setText(QDir::toNativeSeparators(QDir(root).filePath("StarLeap Cache/"+QFileInfo(directory).fileName())));});
    connect(browse,&QPushButton::clicked,this,[this]{auto chosen=QFileDialog::getExistingDirectory(this,"选择二级缓存目录",path->text());if(!chosen.isEmpty())path->setText(QDir::toNativeSeparators(chosen));});
    connect(max,&QPushButton::clicked,this,[this]{if(maximumDisk>=SL_OCF_MIN_MIB)l2->setValue(double(maximumDisk));});
    connect(path,&QLineEdit::textChanged,this,[this]{capacity();});connect(l2,&QDoubleSpinBox::valueChanged,this,[this]{capacity();});
    connect(ram,&QDoubleSpinBox::valueChanged,this,[this]{capacity();});connect(disks,&QComboBox::currentIndexChanged,this,[this]{capacity();});
    auto *refresh=new QTimer(this);connect(refresh,&QTimer::timeout,this,&TaskForm::capacity);refresh->start(3000);capacity();
}
QString TaskForm::directory() const {return QDir::toNativeSeparators(QDir::cleanPath(path->text().trimmed()));}
void TaskForm::capacity() {
    auto target=storageFor(directory());Capacity budget(directory());
    qint64 ramMiB=qint64(ram->value()),diskMiB=qint64(l2->value());
    maximumDisk=qint64(budget.maxDisk(ramMiB));
    QSignalBlocker block(stores);stores->setCurrentIndex(stores->findData(target.rootPath()));
    auto bytes=uint64_t(diskMiB)*SL_MIB;
    auto index=sl_format_fits(bytes)?sl_index_bytes(bytes,65536):0;
    auto maxRam=sl_ram_mib(budget.memoryBudget()>index?budget.memoryBudget()-index:0);
    ramBudget->setText(QString("物理内存可用 %1 / %2；当前配置可分配至 %3。").arg(sizeText(budget.memory.ullAvailPhys),sizeText(budget.memory.ullTotalPhys),formatMiB(maxRam)));
    diskBudget->setText(budget.hasDirectory?QString("卷可用 %1，可新建至 %2。").arg(sizeText(budget.available),formatMiB(maximumDisk)):"请选择可用的存储位置。");
    const auto savedFile=binding["cache_file"].toString();
    fileName->setText(!diskMiB ? "关闭 · 不创建二级缓存文件" : !binding.isEmpty() && diskMiB!=binding["cache_mib"].toInteger() ?
        "下次连接时新建缓存文件" : QDir::toNativeSeparators(QDir(directory()).filePath(savedFile.isEmpty()?"StarLeap.cache":savedFile)));
    ahead->setEnabled(diskMiB>0);nhit->setEnabled(diskMiB>0);apps->setEnabled(diskMiB>0||ramMiB>0);
    ahead->setToolTip("使用二级缓存时生效。");nhit->setToolTip(ahead->toolTip());
    fileName->setToolTip(fileName->text());QString why;
    if(binding.isEmpty() && (disks->currentIndex()<1||disks->currentData().toString().isEmpty())) why="请选择要加速的数据分区或移动硬盘。";
    else if(!QDir::isAbsolutePath(path->text().trimmed())||!budget.hasDirectory||target.isReadOnly()) why="请选择可写的本地缓存目录。";
    else if(creating&&QFileInfo::exists(QDir(directory()).filePath("pair.slc-state"))) why="该目录已有任务，可从主窗口打开。";
    else if(!running || ramMiB!=original["ram"].toInteger() || diskMiB!=binding["cache_mib"].toInteger())
        why=budget.problem(ramMiB,diskMiB,binding.isEmpty()||diskMiB!=binding["cache_mib"].toInteger());
    save->setEnabled(why.isEmpty());validation->setText(why.isEmpty()?(binding.isEmpty()?
        (!diskMiB ? (ramMiB?"仅使用内存缓存，停止后释放。":"两级均已关闭，虚拟盘将直接访问源数据。") :
        "请将缓存文件放在加速对象以外的存储位置。"):"新设置在下次连接时生效。"):why);
}
QJsonObject TaskForm::values() const {
    auto c=original;c["source"]=1;c["ram"]=qint64(ram->value());c["l2"]=qint64(l2->value());
    c["override"]=binding.isEmpty()||original["override"].toBool()||ahead->isChecked()!=original["readahead"].toBool()||nhit->isChecked()!=original["nhit"].toBool();
    c["readahead"]=ahead->isChecked();c["nhit"]=nhit->isChecked();c["writable"]=allowWrite->isChecked();c["auto_prompt"]=prompt->isChecked();c["learn_apps"]=apps->isChecked();
    c["letter"]=letters->currentData().toString();c["keep_letters"]=retain->isChecked();
    if(binding.isEmpty()) {c["source_uid"]=disks->currentData().toString();c["disk_label"]=disks->currentText();c["disk"]=disks->currentData(Qt::UserRole+1).toInt();
        c["source_volume"]=disks->currentData(Qt::UserRole+2).toString();
        c["volume_offset"]=disks->currentData(Qt::UserRole+3).toLongLong();c["volume_bytes"]=disks->currentData(Qt::UserRole+4).toLongLong();}
    return c;
}
AppsForm::AppsForm(QWidget *parent,const QJsonObject &registered,Save onSave):QDialog(parent),library(registered),save(std::move(onSave)) {
    setWindowTitle("应用加速");resize(725,400);auto *layout=new QVBoxLayout(this);
    layout->addWidget(hint("添加游戏或程序后，照常从桌面或启动器打开。星跃会学习重复读取的数据，在下次启动时自动预热。"));
    auto *actions=new QHBoxLayout;auto *add=new QPushButton("添加应用…");options=new QPushButton("应用设置");remove=new QPushButton("移除");actions->addWidget(add);actions->addWidget(options);actions->addWidget(remove);actions->addStretch();layout->addLayout(actions);
    table=new QTableWidget(0,4);table->setAccessibleName("已添加的应用");table->setHorizontalHeaderLabels({"应用","状态","有效启动次数","已学会的数据"});
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);for(int i=1;i<4;i++) table->horizontalHeader()->setSectionResizeMode(i,QHeaderView::ResizeToContents);
    table->verticalHeader()->hide();table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);table->setEditTriggers(QAbstractItemView::NoEditTriggers);layout->addWidget(table,1);
    note=hint({});layout->addWidget(note);auto *bottom=new QDialogButtonBox;auto *close=bottom->addButton("关闭",QDialogButtonBox::RejectRole);layout->addWidget(bottom);
    connect(close,&QPushButton::clicked,this,&QDialog::accept);connect(add,&QPushButton::clicked,this,&AppsForm::addFiles);
    connect(options,&QPushButton::clicked,this,&AppsForm::edit);connect(table,&QTableWidget::cellDoubleClicked,this,[this]{edit();});
    connect(table,&QTableWidget::itemSelectionChanged,this,[this]{bool present=!selected().isEmpty();options->setEnabled(present);remove->setEnabled(present);});
    connect(remove,&QPushButton::clicked,this,[this]{auto k=selected();if(!k.isEmpty()){library.remove(k);save(library);render();}});
    render();
}
QString AppsForm::selected() const {auto *item=table->item(table->currentRow(),0);return item?item->data(Qt::UserRole).toString():QString();}
void AppsForm::addFiles() {
    auto files=QFileDialog::getOpenFileNames(this,"添加要加速的应用",{},"应用程序 (*.exe)");
    for(const auto &f:files) {
        auto exe=QDir::toNativeSeparators(QFileInfo(f).canonicalFilePath());if(exe.isEmpty()||!exe.endsWith(".exe",Qt::CaseInsensitive))continue;
        QString key=exe.toLower();if(library.contains(key))continue;
        int used[4]={};for(auto v:library) {int slot=v.toObject()["slot"].toInt(1);if(slot>=1&&slot<=4)++used[slot-1];}
        int slot=int(std::min_element(used,used+4)-used)+1;
        library[key]=QJsonObject{{"exe_path",exe},{"slot",slot},{"quota",10},{"priority",32},{"enabled",true},{"warm",true}};
    }
    if(!files.isEmpty()){save(library);render();}
}
void AppsForm::updateProgress(const QJsonObject &v,bool alive,bool master) {
    if(progress==v&&online==alive&&enabled==master)return;progress=v;online=alive;enabled=master;render();
}
void AppsForm::render() {
    QString old=selected();QSignalBlocker guard(table);table->setRowCount(library.size());int row=0,toSelect=-1;QFileIconProvider icons;
    QHash<QString,int> names;
    for(const auto &entry:library)++names[QFileInfo(entry.toObject()["exe_path"].toString()).completeBaseName().toLower()];
    for(auto i=library.begin();i!=library.end();++i,++row) {
        const auto c=i.value().toObject(),s=progress[i.key()].toObject();QString code=s["state"].toString(),path=c["exe_path"].toString();int seen=s["seen"].toInt(),blocks=s["blocks"].toInt();
        QString label;
        if(!enabled||!c["enabled"].toBool(true))label="已暂停";
        else if(!online)label="等待缓存连接";
        else if(code=="MISSING")label="找不到应用";
        else if(code=="UNAVAILABLE")label="等待监测服务";
        else if(code=="RUN")label="正在观察启动";
        else if(code=="EMPTY"&&!blocks)label="等待应用读取此盘";
        else if(code=="RETRY"&&!blocks)label="等待下次有效启动";
        else if(blocks)label=c["warm"].toBool(true)?"已可自动加速":"已学习";
        else if(seen)label="学习中 · 等待下次启动";
        else label="等待首次启动";
        QFileInfo executable(path);QString title=executable.completeBaseName();
        if(names.value(title.toLower())>1)title+=" · "+executable.dir().dirName();
        auto *name=new QTableWidgetItem(icons.icon(executable),title);name->setData(Qt::UserRole,i.key());name->setToolTip(path);
        table->setItem(row,0,name);table->setItem(row,1,new QTableWidgetItem(label));table->setItem(row,2,new QTableWidgetItem(QString::number(seen)));
        table->setItem(row,3,new QTableWidgetItem(blocks?sizeText(quint64(blocks)*4096):"—"));if(i.key()==old)toSelect=row;
    }
    if(toSelect<0&&row)toSelect=0;if(toSelect>=0)table->selectRow(toSelect);options->setEnabled(row>0);remove->setEnabled(row>0);
    note->setText(library.isEmpty()?"点击“添加应用”可一次选择多个 .exe 文件。":(!enabled?"应用学习已暂停，可在缓存配置中开启。":
        (online?"每个应用单独学习。至少两次有效启动中重复出现的读取会用于预热。":"缓存连接后自动开始观察已添加的应用。")));
}
void AppsForm::edit() {
    auto key=selected();if(key.isEmpty())return;auto c=library[key].toObject();QDialog dlg(this);dlg.setWindowTitle("应用设置");dlg.resize(545,330);
    auto *layout=new QVBoxLayout(&dlg);auto *f=new QFormLayout;layout->addLayout(f);f->addRow("应用程序",hint(c["exe_path"].toString()));
    QCheckBox learn("自动学习此应用"),warm("启动时自动预热");learn.setChecked(c["enabled"].toBool(true));warm.setChecked(c["warm"].toBool(true));f->addRow(&learn);f->addRow(&warm);
    auto *folder=new QLineEdit(c["folder"].toString());folder->setPlaceholderText("全部目录");auto *browse=new QPushButton("浏览…");f->addRow("限定读取目录",buttons(folder,browse));
    connect(browse,&QPushButton::clicked,&dlg,[&]{auto chosen=QFileDialog::getExistingDirectory(&dlg,"限定读取目录",folder->text());if(!chosen.isEmpty())folder->setText(QDir::toNativeSeparators(chosen));});
    QLineEdit begin(c["begin"].toString()),end(c["end"].toString());begin.setPlaceholderText("起点（含）");end.setPlaceholderText("终点（不含）");
    auto *range=new QHBoxLayout;range->addWidget(&begin);range->addWidget(&end);f->addRow("文件偏移（字节）",range);
    auto *slot=spin(1,4,c["slot"].toInt(1)),*quota=spin(1,25,c["quota"].toInt(10)," %"),*priority=spin(0,254,c["priority"].toInt(32));
    f->addRow("二级缓存类别",slot);f->addRow("二级类别配额 / 纯内存单次预热上限",quota);f->addRow("二级淘汰优先级（数值越小越优先）",priority);auto *error=hint({});layout->addWidget(error);
    QDialogButtonBox b;auto *ok=b.addButton("保存",QDialogButtonBox::AcceptRole);b.addButton("取消",QDialogButtonBox::RejectRole);layout->addWidget(&b);
    connect(&b,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);connect(ok,&QPushButton::clicked,&dlg,[&]{
        QString a=begin.text().trimmed(),z=end.text().trimmed(),dir=folder->text().trimmed();bool v1,v2;
        auto lo=a.toULongLong(&v1),hi=z.toULongLong(&v2);static const QRegularExpression decimal("^[0-9]+$");
        if((!dir.isEmpty()&&(!QDir::isAbsolutePath(dir)||!QFileInfo(dir).isDir()))||((!a.isEmpty()||!z.isEmpty())&&(dir.isEmpty()||!v1||!v2||lo>=hi||!decimal.match(a).hasMatch()||!decimal.match(z).hasMatch()))) {error->setText("请检查目录和起止字节，或留空观察全部读取。");return;}
        c["enabled"]=learn.isChecked();c["warm"]=warm.isChecked();c["folder"]=dir;c["begin"]=a;c["end"]=z;c["slot"]=slot->value();c["quota"]=quota->value();c["priority"]=priority->value();dlg.accept();
    });
    if(dlg.exec()==QDialog::Accepted){library[key]=c;save(library);render();}
}
