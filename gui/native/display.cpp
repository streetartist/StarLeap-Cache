#include "display.h"
#include <QDateTime>
#include <QHeaderView>
#include <QFileInfo>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>

QIcon icon(const QString &name) { return QIcon(":/icons/"+name+".png"); }
HitChart::HitChart(QWidget *parent):QWidget(parent) {
    setMinimumSize(175,155);
    setAccessibleName("缓存命中率曲线");
    setToolTip("曲线显示最近 90 个有读取的采样区间，底部为本次会话累计值。部分未命中并访问源盘的请求计入回源。");
}
void HitChart::clear() { history.clear(); previous=previousHits=0; cumulative=-1; update(); }
void HitChart::sample(quint64 total,quint64 hits) {
    if(total>previous && hits>=previousHits) {
        history.push_back(qBound(0.0,double(hits-previousHits)/double(total-previous),1.0));
        if(history.size()>90) history.pop_front();
    }
    previous=total; previousHits=hits;
    cumulative=total?double(hits)/total:-1;
    update();
}
void HitChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(),Qt::white);
    QRectF graph(2,9,width()-33,height()-41);
    p.setPen(QColor("#929da7")); p.drawRect(graph);
    QFont f=font(); f.setPointSizeF(qMax(8.,f.pointSizeF()-1)); p.setFont(f);
    for(int i=0;i<=10;i++) {
        double y=graph.bottom()-graph.height()*i/10;
        if(i && i<10) {
            p.setPen(QPen(QColor("#adb6bd"),1,Qt::DotLine));
            p.drawLine(QPointF(graph.left()+1,y),QPointF(graph.right()-1,y));
        }
        p.setPen(QColor("#273440")); p.drawText(QPointF(graph.right()+4,y+4),QString::number(i*10));
    }
    p.setPen(QPen(QColor("#adb6bd"),1,Qt::DotLine));
    for(int i=1;i<7;i++) {
        double x=graph.left()+i*graph.width()/7;
        p.drawLine(QPointF(x,graph.top()+1),QPointF(x,graph.bottom()-1));
    }
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor("#07963e"),1.6));
    QPolygonF points;
    for(size_t i=0;i<history.size();i++) points << QPointF(graph.right()-(history.size()-1-i)*graph.width()/89,
                                                            graph.bottom()-history[i]*graph.height());
    if(points.size()==1) p.drawPoint(points.front()); else p.drawPolyline(points);
    p.setPen(QColor("#087936"));
    QString ratio=cumulative<0 ? QString("—") : QString::number(cumulative*100,'f',2)+"%";
    p.drawText(QRectF(0,graph.bottom()+6,graph.right(),22),Qt::AlignCenter,"缓存命中率  "+ratio);
}

QTableWidget *TaskDisplay::properties(const QString &accessible,const QList<QPair<QString,QString>> &rows) {
    auto *table=new QTableWidget(rows.size(),2);
    table->setAccessibleName(accessible);
    table->verticalHeader()->hide(); table->horizontalHeader()->hide();
    table->verticalHeader()->setMinimumSectionSize(18);
    table->verticalHeader()->setDefaultSectionSize(22);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setFocusPolicy(Qt::NoFocus);
    table->setWordWrap(false);
    for(int i=0;i<rows.size();i++) {
        table->setItem(i,0,new QTableWidgetItem(rows[i].second));
        auto *item=new QTableWidgetItem("—");
        table->setItem(i,1,item);
        cells.insert(rows[i].first,item);
    }
    return table;
}
TaskDisplay::TaskDisplay() {
    setObjectName("manager");
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(10,2,10,2);
    tree=new QTreeWidget;
    tree->setAccessibleName("缓存任务和卷");
    tree->setHeaderLabels({"名称","文件系统","容量","可用空间","簇大小"});
    auto *emptyLayout=new QVBoxLayout(tree->viewport());
    emptyHint=new QLabel("尚无缓存任务\n点击工具栏的“新建”选择需要加速的移动硬盘。");
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyHint->setStyleSheet("color:#536579;line-height:1.5;");
    emptyHint->setAttribute(Qt::WA_TransparentForMouseEvents);
    emptyLayout->addWidget(emptyHint);
    tree->setAllColumnsShowFocus(true);
    tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree->setExpandsOnDoubleClick(false);
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    const int widths[]={99,120,120,87};
    for(int i=1;i<5;i++) { tree->setColumnWidth(i,widths[i-1]); tree->headerItem()->setTextAlignment(i,Qt::AlignRight|Qt::AlignVCenter); }
    auto *left=properties("任务配置",{
        {"state","状态"},{"ram","一级缓存（L1）"},{"ramSpace","    内存已用 / 可用"},{"l2","二级缓存（L2）"},
        {"l2Space","    磁盘已用 / 可用"},{"cacheFile","    缓存文件"},{"line","缓存粒度"},{"policy","缓存策略"},
        {"writes","源盘写入"},{"ahead","顺序预读 / N-hit"},{"appFeature","应用自动学习"},{"letterPolicy","盘符策略"},{"source","源容量 / 扇区"},{"number","Windows 磁盘编号"}});
    auto *right=properties("读写统计",{
        {"total","读取总计"},{"hit","读取缓存"},{"l1hit","    读取一级缓存"},{"l2hit","    读取二级缓存"},
        {"miss","回源请求字节"},{"writeBytes","请求写入总计"},{"l2Write","OCF 缓存盘写入"},{"counts","读取请求（L1 / L2 / 源）"},
        {"writeFail","写入 / 失败请求"},{"prefetchErr","预读 / OCF 错误"},{"classes","应用类占用（4 KiB 块）"},
        {"since","统计开始时间"},{"ocfReads","L1 未命中 / OCF 读取"}});
    chart=new HitChart;
    auto *lower=new QSplitter(Qt::Horizontal);
    lower->setChildrenCollapsible(false);
    lower->addWidget(left); lower->addWidget(right); lower->addWidget(chart);
    lower->setSizes({350,365,275});
    auto *split=new QSplitter(Qt::Vertical);
    split->setChildrenCollapsible(false);
    split->addWidget(tree); split->addWidget(lower);
    split->setSizes({254,292});
    split->setStretchFactor(0,5); split->setStretchFactor(1,6);
    layout->addWidget(split);
}
void TaskDisplay::tasks(const QStringList &dirs,const QString &selected,bool active,const QJsonObject &ids) {
    QSignalBlocker guard(tree);
    emptyHint->setVisible(dirs.isEmpty());
    for(const QString &key:items.keys()) if(!dirs.contains(key)) delete items.take(key);
    for(int i=0;i<dirs.size();i++) {
        const QString &path=dirs[i];
        auto *it=items.value(path);
        if(!it) {
            it=new QTreeWidgetItem(tree); items.insert(path,it); it->setData(0,Qt::UserRole,path);
            it->setIcon(0,icon("task")); it->setSizeHint(0,QSize(0,31));
        }
        QString id=ids.value(path).toString();
        it->setText(0,QString("缓存任务 #%1  ").arg(i+1)+(id.isEmpty()?QFileInfo(path).fileName():"{"+id.toUpper()+"}"));
        it->setToolTip(0,path);
        it->setDisabled(active && selected!=path);
        auto *current=tree->currentItem();
        if(path==selected && (!current || (current!=it && current->parent()!=it))) tree->setCurrentItem(it);
    }
}
void TaskDisplay::volumes(const QString &dir,const QList<Volume> &list) {
    auto *it=items.value(dir); if(!it) return;
    QSignalBlocker guard(tree);
    bool expand=!it->childCount() || it->isExpanded();
    while(it->childCount()>list.size()) delete it->takeChild(it->childCount()-1);
    for(int i=0;i<list.size();i++) {
        const auto &v=list[i]; auto *child=it->child(i);
        if(!child) { child=new QTreeWidgetItem(it); child->setIcon(0,icon("disk"));child->setSizeHint(0,QSize(0,26)); }
        QStringList values={v.name,v.filesystem,sizeText(v.bytes),sizeText(v.free),sizeText(v.cluster)};
        child->setData(0,Qt::UserRole+1,v.mountPath);
        child->setToolTip(0,v.mountPath);
        for(int j=0;j<values.size();j++) {
            child->setText(j,values[j]);
            if(j) child->setTextAlignment(j,Qt::AlignRight|Qt::AlignVCenter);
        }
    }
    it->setExpanded(expand);
}
void TaskDisplay::value(const QString &key,const QString &text) {
    if(auto *cell=cells.value(key)) { cell->setText(text); cell->setToolTip(text); }
}
void TaskDisplay::clearDetails() {
    for(auto *item:cells) { item->setText("—"); item->setToolTip({}); }
    chart->clear();
}
void TaskDisplay::configured(qint64 ram,qint64 l2,bool ra,bool nhit) {
    value("ram",ram?QString::number(ram)+" MiB":"关闭");
    value("l2",l2?QString::number(l2)+" MiB":"关闭");
    value("policy",l2?(ram?"双层读缓存":"磁盘读缓存"):(ram?"内存读缓存":"直通原盘"));
    value("ahead",(l2&&ra?QString("64 KiB"):QString("关闭"))+" / "+(l2&&nhit?"3 次":"关闭"));
}
void TaskDisplay::device(const QJsonObject &d) {
    value("ram",d["ram_mib"].toInteger()?sizeText(d["ram_mib"].toInteger()*1048576):"关闭");
    bool disk=d["cache_bytes"].toInteger()>0, ram=d["ram_mib"].toInteger()>0;
    value("l2",disk?sizeText(d["cache_bytes"].toInteger()):"关闭");
    value("source",sizeText(d["source_bytes"].toInteger())+" / "+QString::number(d["sector"].toInt())+" B");
    value("line",disk||ram?sizeText(d["line_bytes"].toInteger()):"—");
    value("policy",disk?(ram?"双层读缓存":"磁盘读缓存"):(ram?"内存读缓存":"直通原盘"));
    if(!disk){value("cacheFile","关闭");value("ahead","关闭 / 关闭");}
    value("defer","关闭"); value("writes",d["readonly"].toInt()?"只读":"同步写入");
    value("since",QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
}
void TaskDisplay::stats(const QJsonObject &s,const QJsonObject &d) {
    auto n=[&](const char *k){ return quint64(s.value(k).toInteger()); };
    quint64 l1=n("l1_bytes"),l2=n("l2_bytes"),src=n("source_bytes_read"),sum=l1+l2+src;
    auto portion=[sum](quint64 amount){return sizeText(amount)+(sum?QString("  (%1%)").arg(100.*amount/sum,0,'f',1):QString());};
    chart->sample(sum,l1+l2);
    value("total",sizeText(sum)); value("hit",portion(l1+l2));value("l1hit",portion(l1));value("l2hit",portion(l2));value("miss",portion(src));
    value("writeBytes",sizeText(n("write_bytes")));value("l2Write",sizeText(n("ocf_cache_written")));
    quint64 ramSize=quint64(d["ram_mib"].toInteger())*1048576;
    value("ramSpace",sizeText(n("l1_used"))+" / "+sizeText(ramSize-qMin(ramSize,n("l1_used"))));
    value("l2Space",sizeText(n("l2_used"))+" / "+sizeText(n("l2_capacity")-qMin(n("l2_capacity"),n("l2_used"))));
    value("counts",QString("%1 / %2 / %3").arg(n("l1_hits")).arg(n("l2_hits")).arg(n("source_reads")));
    value("writeFail",QString("%1 / %2").arg(n("writes")).arg(n("failed")));
    value("prefetchErr",QString("%1 / %2").arg(n("prefetch")).arg(n("errors")));
    value("ocfReads",QString("%1 / %2").arg(n("l1_misses")).arg(n("ocf_reads")));
    QStringList parts; for(auto val:s["classes"].toArray()) parts<<QString::number(val.toInt());
    value("classes",parts.join(" / "));
}
