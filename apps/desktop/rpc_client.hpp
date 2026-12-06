#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class RpcClient : public QObject {
    Q_OBJECT

public:
    using Callback =
        std::function<void(bool ok, const QJsonValue &result, const QString &error)>;

    explicit RpcClient(QObject *parent = nullptr);

    void setEndpoint(const QString &url, const QString &token);
    QString endpoint() const;
    QString token() const;

    void call(const QString &method, const QJsonObject &params, Callback callback);

private:
    QNetworkAccessManager network_;
    QUrl url_;
    QString token_;
    int next_id_ = 1;
};
