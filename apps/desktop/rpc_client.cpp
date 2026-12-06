#include "rpc_client.hpp"

#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>

RpcClient::RpcClient(QObject *parent) : QObject(parent) {}

void RpcClient::setEndpoint(const QString &url, const QString &token) {
    url_ = QUrl(url);
    token_ = token;
}

QString RpcClient::endpoint() const { return url_.toString(); }

QString RpcClient::token() const { return token_; }

void RpcClient::call(const QString &method, const QJsonObject &params, Callback callback) {
    if (!url_.isValid() || url_.isEmpty()) {
        callback(false, QJsonValue(), "invalid JSON-RPC endpoint");
        return;
    }
    QJsonObject request;
    request["jsonrpc"] = QStringLiteral("2.0");
    request["id"] = next_id_++;
    request["method"] = method;
    request["params"] = params;

    QNetworkRequest http(url_);
    http.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!token_.isEmpty()) {
        http.setRawHeader("Authorization", QByteArray("Bearer ") + token_.toUtf8());
    }
    QNetworkReply *reply =
        network_.post(http, QJsonDocument(request).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, callback] {
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        if (status == 401) {
            callback(false, QJsonValue(), "RPC authentication failed");
            return;
        }
        QJsonParseError parse_error{};
        QJsonDocument document = QJsonDocument::fromJson(body, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
            callback(false, QJsonValue(), "invalid JSON-RPC response");
            return;
        }
        const QJsonObject response = document.object();
        if (response.contains("error")) {
            const QJsonObject error = response.value("error").toObject();
            callback(false, QJsonValue(),
                     error.value("message").toString(QStringLiteral("RPC error")));
            return;
        }
        if (!response.contains("result")) {
            callback(false, QJsonValue(), "JSON-RPC response has no result");
            return;
        }
        callback(true, response.value("result"), QString());
    });
}
