#include "instance.h"
#include <QApplication>
#include <QWidget>
#include <windows.h>
namespace {
const wchar_t gate[]=L"Global\\StarLeap.CacheConsole.v1";
const wchar_t primary[]=L"StarLeap.CacheConsole.Primary.v1";
BOOL CALLBACK locate(HWND h,LPARAM param) {
    if(!GetPropW(h,primary)) return TRUE;
    *reinterpret_cast<HWND *>(param)=h;return FALSE;
}
}
SingleInstance::Result SingleInstance::acquire() {
    activate=RegisterWindowMessageW(L"StarLeap.CacheConsole.Show.v1");
    handle=CreateMutexExW(nullptr,gate,0,SYNCHRONIZE);
    DWORD code=GetLastError();
    if(handle&&code!=ERROR_ALREADY_EXISTS)return Primary;
    if(handle){CloseHandle(handle);handle=nullptr;}
    if(code!=ERROR_ALREADY_EXISTS&&code!=ERROR_ACCESS_DENIED)return Failed;
    for(int i=0;i<25;i++){
        HWND found=nullptr;EnumWindows(locate,reinterpret_cast<LPARAM>(&found));
        if(found){DWORD pid=0;GetWindowThreadProcessId(found,&pid);AllowSetForegroundWindow(pid);PostMessageW(found,activate,0,0);break;}
        Sleep(80);
    }
    return Existing;
}
void SingleInstance::attach(QWidget *w) {
    window=w;HWND hwnd=reinterpret_cast<HWND>(w->winId());SetPropW(hwnd,primary,reinterpret_cast<HANDLE>(1));
    ChangeWindowMessageFilterEx(hwnd,activate,MSGFLT_ALLOW,nullptr);QCoreApplication::instance()->installNativeEventFilter(this);
}
void SingleInstance::release() {
    if(window){RemovePropW(reinterpret_cast<HWND>(window->winId()),primary);QCoreApplication::instance()->removeNativeEventFilter(this);window=nullptr;}
    if(handle){CloseHandle(handle);handle=nullptr;}
}
SingleInstance::~SingleInstance(){release();}
bool SingleInstance::nativeEventFilter(const QByteArray &,void *raw,qintptr *result) {
    const auto *msg=static_cast<const MSG *>(raw);
    if(!window||msg->message!=activate)return false;
    QWidget *target=QApplication::activeModalWidget();if(!target)target=window;
    if(window->isMinimized())window->showNormal();else if(!window->isVisible())window->show();
    target->raise();target->activateWindow();SetForegroundWindow(reinterpret_cast<HWND>(target->winId()));
    if(result) *result=0;
    return true;
}
