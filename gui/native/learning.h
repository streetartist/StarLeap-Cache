#pragma once
#include <QObject>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <functional>

class AutoLearning final : public QObject {
public:
    explicit AutoLearning(QObject *parent);
    void setTarget(int disk,const QString &serial,const QString &directory,const QString &generation,const QJsonObject &apps);
    void drain(std::function<void()> done={});
    void restore(const QJsonObject &previous);
    QJsonObject progress;
    std::function<void()> changed;
    std::function<void(const QString &)> log;
private:
    int disk=-1;
    QString serial,folder;
    QJsonObject registrations;
    QHash<QString,QString> owners,sent;
    QProcess *observer=nullptr;
    QSet<QProcess *> warmers;
    QSet<QString> warming;
    QByteArray buffer;
    bool ready=false,stopping=false;
    qint64 retryAfter=0;
    std::function<void()> draining;
    void sync();
    void received(const QByteArray &line);
    void warm(const QString &id,const QString &owner);
    void closeObserver();
    void drained();
};
