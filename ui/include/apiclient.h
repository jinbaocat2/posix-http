#pragma once

#include <QObject>

class QJsonObject;
class QNetworkReply;
class QNetworkRequest;

class ApiClient : public QObject
{
    Q_OBJECT

public:
    explicit ApiClient(QObject *parent = nullptr);

    void setBearerToken(const QString &token);
    void clearBearerToken();
    QString bearerToken() const;

    QNetworkReply *getJson(const QString &path, bool includeAuth);
    QNetworkReply *postJson(const QString &path, const QJsonObject &body, bool includeAuth);

private:
    QNetworkRequest buildRequest(const QString &path, bool includeAuth) const;

    QString m_baseUrl;
    QString m_bearerToken;
    class QNetworkAccessManager *m_networkAccessManager;
};
