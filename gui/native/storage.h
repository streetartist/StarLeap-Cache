#pragma once
#include <QJsonObject>
#include <QHash>
#include <QList>
#include <QString>

struct Volume {
    QString name, filesystem;
    quint64 bytes = 0, free = 0, cluster = 0;
    QString mountPath;
    QString volumePath;
    qint64 startOffset=-1;
    int partitionNumber=0;
    quint64 partitionBytes=0;
    QString id() const;
};
struct Disk {
    int number = -1, bus = 0;
    bool offline = false, boot = false, system = false;
    QString name, serial, unique, gpt, objectPath;
    quint32 mbr = 0;
    quint64 bytes = 0;
    QList<Volume> volumes;
    bool mobile() const { return (bus == 7 || bus == 15) && number > 0 && !system && !boot; }
    bool frontend() const { return name.compare("WinSpd StarLeap Cache", Qt::CaseInsensitive)==0 || name.compare("StarLeap Cache Virtual Disk",Qt::CaseInsensitive)==0; }
    QString selectionId() const;
    QString engineId() const;
};
struct Inventory { QList<Disk> disks; QString driver, error; };
Inventory inventory();
QString setDiskOnline(const Disk &expected, bool online, const QString &cacheDir);
bool matchesSource(const Disk &disk, const QJsonObject &binding);
bool administrator();
QString elevate(const QString &directory);
QString memoryText();
QString sizeText(quint64 bytes);
QString assignLetter(const Disk &disk,const Volume &volume,const QString &letter);
QString namePresentation(const Disk &disk,const QString &serial);
class LetterReservations {
public:
    ~LetterReservations();
    QString retain(const QString &owner,const Disk &disk,const Volume &volume,const QString &letter);
    void release(const QString &owner,const QString &letter={});
    bool holds(const QString &owner,const QString &letter) const;
private:
    struct Entry { QString owner; void *handle; };
    QHash<QString,Entry> entries;
};
