#pragma once

#include <QUrl>
#include <QWidget>
#include <functional>

struct QCef;

class PanelView : public QWidget {
public:
    using QWidget::QWidget;
    virtual void navigate(const QUrl &url) = 0;
    virtual void executeScript(const QString &script) = 0;
};

using PanelAction = std::function<void(const QString &)>;
PanelView *makePanelView(QWidget *parent, QCef *browser, const QUrl &url, PanelAction action);
