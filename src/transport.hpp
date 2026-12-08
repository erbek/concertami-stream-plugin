#pragma once

#include <QByteArray>
#include <QUrl>

#include <functional>

class QObject;
class QThreadPool;

using TransportResponse = std::function<void(int status, QByteArray body)>;
void postJson(QObject *owner, QThreadPool &pool, const QUrl &url, const QByteArray &body, TransportResponse done);
