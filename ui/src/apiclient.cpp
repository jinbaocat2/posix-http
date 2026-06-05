#include "apiclient.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

ApiClient::ApiClient(QObject *parent)
    : QObject(parent)
    , m_baseUrl(QStringLiteral("http://127.0.0.1:9000"))
    , m_networkAccessManager(new QNetworkAccessManager(this))
{
}

void ApiClient::setBearerToken(const QString &token)
{
    m_bearerToken = token;
}

void ApiClient::clearBearerToken()
{
    m_bearerToken.clear();
}

QString ApiClient::bearerToken() const
{
    return m_bearerToken;
}

QNetworkRequest ApiClient::buildRequest(const QString &path, bool includeAuth) const
{
    const QUrl url(m_baseUrl + path);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (includeAuth && !m_bearerToken.isEmpty()) {
        request.setRawHeader("Authorization", QByteArray("Bearer ") + m_bearerToken.toUtf8());
    }
    return request;
}

QNetworkReply *ApiClient::getJson(const QString &path, bool includeAuth)
{
    return m_networkAccessManager->get(buildRequest(path, includeAuth));
}

QNetworkReply *ApiClient::postJson(const QString &path, const QJsonObject &body, bool includeAuth)
{
    return m_networkAccessManager->post(buildRequest(path, includeAuth),
                                        QJsonDocument(body).toJson(QJsonDocument::Compact));
}
