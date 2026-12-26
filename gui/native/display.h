#pragma once
#include "storage.h"
#include <QHash>
#include <QIcon>
#include <QTableWidget>
#include <QTreeWidget>
#include <QWidget>
#include <deque>

QIcon icon(const QString &name);
class QLabel;
class HitChart final : public QWidget {
public:
    explicit HitChart(QWidget *parent=nullptr);
    void clear();
    void sample(quint64 total,quint64 hits);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    std::deque<double> history;
    quint64 previous=0,previousHits=0;
    double cumulative=-1;
};
class TaskDisplay final : public QWidget {
public:
    TaskDisplay();
    QTreeWidget *tree;
    void tasks(const QStringList &dirs,const QString &selected,bool active,const QJsonObject &ids);
    void volumes(const QString &dir,const QList<Volume> &vols);
    void value(const QString &key,const QString &text);
    void clearDetails();
    void device(const QJsonObject &d);
    void stats(const QJsonObject &s,const QJsonObject &d);
    void configured(qint64 ram,qint64 l2,bool ahead,bool nhit);
private:
    QHash<QString,QTreeWidgetItem *> items;
    QHash<QString,QTableWidgetItem *> cells;
    HitChart *chart;
    QLabel *emptyHint;
    QTableWidget *properties(const QString &accessible,const QList<QPair<QString,QString>> &fields);
};
