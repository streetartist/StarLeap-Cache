#pragma once
#include <QAbstractNativeEventFilter>
class QWidget;
class SingleInstance final : public QAbstractNativeEventFilter {
public:
    enum Result { Primary, Existing, Failed };
    Result acquire();
    void attach(QWidget *window);
    void release();
    ~SingleInstance();
    bool nativeEventFilter(const QByteArray &,void *message,qintptr *) override;
private:
    void *handle=nullptr;
    QWidget *window=nullptr;
    unsigned int activate=0;
};
