#pragma once

#include <QObject>

class QProcess;

class BackendSessionController : public QObject
{
    Q_OBJECT

public:
    explicit BackendSessionController(QObject *parent = nullptr);

    QString loadToken() const;
    void saveToken(const QString &token) const;
    void clearToken() const;
    bool loadRememberLogin() const;
    void saveRememberLogin(bool enabled) const;

    QString findBackendProgram(const QString &applicationDirPath) const;
    bool launchBackend(QProcess *process, const QString &applicationDirPath, QString *errorMessage) const;
};
