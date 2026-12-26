#pragma once
#include "storage.h"
#include <QDialog>
#include <functional>
class QDoubleSpinBox; class QCheckBox; class QComboBox; class QLabel; class QLineEdit; class QPushButton; class QSpinBox; class QTableWidget;
class TaskForm final : public QDialog {
public:
    TaskForm(QWidget *,const QString &,const QJsonObject &,const QJsonObject &,const Inventory &,bool creating,bool active);
    QString directory() const;
    QJsonObject values() const;
private:
    void capacity();
    const QJsonObject original,binding;
    QLineEdit *path; QComboBox *disks,*letters,*stores;
    QDoubleSpinBox *ram,*l2; QLabel *diskBudget,*ramBudget,*fileName,*validation;
    QPushButton *save;
    QCheckBox *allowWrite,*ahead,*nhit,*prompt,*apps,*retain;
    bool creating, running;
    qint64 maximumDisk=0;
};
class AppsForm final : public QDialog {
public:
    using Save=std::function<void(const QJsonObject &)>;
    AppsForm(QWidget *,const QJsonObject &,Save);
    void updateProgress(const QJsonObject &,bool online,bool enabled);
private:
    QJsonObject library,progress;
    bool online=false,enabled=true;
    Save save;
    QTableWidget *table;
    QLabel *note;
    QPushButton *options,*remove;
    void render();
    void addFiles();
    void edit();
    QString selected() const;
};
