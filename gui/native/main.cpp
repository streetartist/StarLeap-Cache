#include "window.h"
#include "instance.h"
#include <QMessageBox>
#include <QApplication>
#include <QCommandLineParser>
#include <QStyleFactory>
#include <QTranslator>
#include <windows.h>
int main(int argc,char **argv) {
    QApplication app(argc,argv); app.setApplicationName("StarLeap"); app.setOrganizationName("StarLeap");
    const auto settingsDir=qEnvironmentVariable("STARLEAP_SETTINGS_DIR");
    if(!settingsDir.isEmpty()){QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settingsDir);}
    QTranslator zh;
    if(zh.load("qtbase_zh_CN",QCoreApplication::applicationDirPath()+"/translations")) app.installTranslator(&zh);
    for(const auto &style:{"windowsvista","windows11","Fusion"}) if(QStyleFactory::keys().contains(style,Qt::CaseInsensitive)) {
        app.setStyle(style); break;
    }
    app.setStyleSheet("QWidget#manager{background:#f9fafb;} QTreeWidget,QTableWidget{background:white;color:#19242c;"
        "border:1px solid #a4adb6;gridline-color:#e5e9ec;selection-background-color:#0775c3;selection-color:white;}"
        "QHeaderView::section{background:#fafbfc;color:#17232d;border:0;border-bottom:1px solid #c6cdd4;"
        "border-right:1px solid #dee3e7;padding:5px;} QToolBar{spacing:3px;padding:4px;border:0;}"
        "QToolButton{padding:3px 5px;} QStatusBar{padding:2px;}");
    QCommandLineParser cli; cli.addHelpOption(); cli.addOption({QStringList{"workspace"},"打开缓存任务目录","directory"}); cli.process(app);
    SingleInstance instance;
    auto ownership=instance.acquire();
    if(ownership==SingleInstance::Existing)return 0;
    if(ownership==SingleInstance::Failed){QMessageBox::warning(nullptr,"星跃缓存","无法建立单实例运行环境。");return 1;}
    MainWindow window(cli.value("workspace"));window.ownership=&instance;window.show();instance.attach(&window);
    int result=app.exec();instance.release();return result;
}
