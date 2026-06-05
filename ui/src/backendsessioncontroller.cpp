#include "backendsessioncontroller.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace {

constexpr const char kTokenKey[] = "auth/token";
constexpr const char kRememberLoginKey[] = "auth/rememberLogin";

}

BackendSessionController::BackendSessionController(QObject *parent)
    : QObject(parent)
{
}

QString BackendSessionController::loadToken() const
{
    QSettings settings;
    if (!settings.value(QLatin1String(kRememberLoginKey), true).toBool()) {
        return QString();
    }
    return settings.value(QLatin1String(kTokenKey)).toString();
}

void BackendSessionController::saveToken(const QString &token) const
{
    QSettings settings;
    if (!settings.value(QLatin1String(kRememberLoginKey), true).toBool()) {
        settings.remove(QLatin1String(kTokenKey));
        return;
    }
    settings.setValue(QLatin1String(kTokenKey), token);
}

void BackendSessionController::clearToken() const
{
    QSettings settings;
    settings.remove(QLatin1String(kTokenKey));
}

bool BackendSessionController::loadRememberLogin() const
{
    QSettings settings;
    return settings.value(QLatin1String(kRememberLoginKey), true).toBool();
}

void BackendSessionController::saveRememberLogin(bool enabled) const
{
    QSettings settings;
    settings.setValue(QLatin1String(kRememberLoginKey), enabled);
    if (!enabled) {
        settings.remove(QLatin1String(kTokenKey));
    }
}

QString BackendSessionController::findBackendProgram(const QString &applicationDirPath) const
{
    QDir appDir(applicationDirPath);

    const QString releaseCandidate =
        QDir::cleanPath(appDir.absoluteFilePath(QStringLiteral("../backend/posix.exe")));
    if (QFileInfo::exists(releaseCandidate)) {
        return releaseCandidate;
    }

    QDir current(appDir);
    for (int i = 0; i < 8; ++i) {
        const QString devCandidate =
            QDir::cleanPath(current.absoluteFilePath(QStringLiteral("bin/posix.exe")));
        if (QFileInfo::exists(devCandidate)) {
            return devCandidate;
        }
        if (!current.cdUp()) {
            break;
        }
    }

    return QString();
}

bool BackendSessionController::launchBackend(QProcess *process, const QString &applicationDirPath,
                                             QString *errorMessage) const
{
    if (!process) {
        if (errorMessage) *errorMessage = QStringLiteral("QProcess is not available.");
        return false;
    }

    const QString program = findBackendProgram(applicationDirPath);
    if (program.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("无法找到 posix.exe。");
        return false;
    }

    if (process->state() != QProcess::NotRunning) {
        process->kill();
        process->waitForFinished(1000);
    }

    process->setProgram(program);
    process->setWorkingDirectory(QFileInfo(program).absolutePath());
#if defined(Q_OS_WIN)
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    process->start();
    if (!process->waitForStarted(3000)) {
        if (errorMessage) *errorMessage = process->errorString();
        return false;
    }

    return true;
}
