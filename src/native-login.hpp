#pragma once

#include <QUrl>
#include <functional>
#include <memory>

class QWidget;
struct QCef;

class NativeLogin {
public:
    using Completion = std::function<void(QString code, QString error)>;
    virtual ~NativeLogin() = default;
    virtual void open(const QUrl &url, Completion complete) = 0;
};

std::unique_ptr<NativeLogin> makeNativeLogin(QWidget *parent, QCef *browser);
