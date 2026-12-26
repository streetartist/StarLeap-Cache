#pragma once
#include "display.h"
#include "forms.h"
#include "learning.h"
#include "instance.h"
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <functional>
#include <optional>
class QMessageBox; class QAction; class QLabel; class QPlainTextEdit; class QToolBar;
class QSystemTrayIcon;

class MainWindow final : public QMainWindow {
public:
    explicit MainWindow(const QString &workspace);
    ~MainWindow() override;
    SingleInstance *ownership=nullptr;
protected:
    void closeEvent(QCloseEvent *) override;
private:
    TaskDisplay *display;
    QToolBar *bar;
    QHash<QString,QAction *> actions;
    QLabel *notice,*memory,*driver;
    QDialog *logsDialog;
    QPlainTextEdit *logs;
    QPointer<QMessageBox> reconnect;
    QPointer<AppsForm> apps;
    QProcess *engine=nullptr;
    QSettings store{QSettings::defaultFormat(),QSettings::UserScope,"StarLeap","CacheConsole"};
    AutoLearning *learning;
    LetterReservations reservations;
    QSet<QString> attemptedLetters;
    QHash<QString,QStringList> detachedLetters;
    QString reserveError,namedSerial,retiringGuid;
    QString dir,group,state;
    QString engineProblem;
    QStringList tasks;
    QJsonObject ids,config,library,binding,device,stats;
    Inventory devices;
    std::optional<Disk> front;
    QByteArray pending;
    bool scanning=false,changing=false,ready=false,stopping=false,closing=false,lost=false,waiting=false,
         onlineAttempted=false,probing=false,describing=false;
    int tick=0;
    QSystemTrayIcon *tray=nullptr;
    bool quitting=false;
    void restoreWindow();
    void action(const QString &key,const QString &text,const QString &label,const QString &tip,std::function<void()> fn,const QString &shortcut={});
    void controls();
    void select(const QString &folder);
    void persist();
    void describe();
    bool manifest() const;
    void rememberGuid(const QString &guid);
    void setState(const QString &text);
    void append(const QString &line);
    void problem(const QString &text);
    void configure(bool create);
    void openTask();
    void forget();
    void appDialog();
    void logDialog();
    void requestStart();
    void askReconnect();
    void prepare(const QString &mode);
    void start(const QString &mode,const std::optional<Disk> &source={});
    void line(const QString &line);
    void stop();
    void releaseSource();
    void scan();
    void applyScan();
    void transition(const Disk &disk,bool online,std::function<void(const QString &)> done);
    void smallJob(const QString &file,const QStringList &args,std::function<void(int,const QString &)> done,bool stream=false);
    void syncLearning();
    bool learningEnabled() const;
    void syncLetters();
    void reserveLetters();
    void releaseLetters(const QString &owner);
    void elevateWindow();
};
