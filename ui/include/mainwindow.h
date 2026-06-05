#pragma once

#include <QMainWindow>
#include <QJsonArray>
#include <QJsonObject>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class ApiClient;
class BackendSessionController;
class DevicePage;
class LogsPage;
class RecordsPage;
class QListWidget;
class QLabel;
class QCheckBox;
class QLineEdit;
class QPushButton;
class QProcess;
class QStackedWidget;
class QTimer;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private slots:
    void beginStartupSequence();
    void onRetryStartupRequested();
    void onBootstrapRequested();
    void onLoginRequested();
    void onChangePasswordRequested();
    void onLogoutRequested();
    void onNavigationChanged(int row);
    void onCurrentDeviceChanged(const QString &deviceId);
    void onSaveOrderRequested(const QString &deviceId, const QString &inspectionNo, const QString &snCode);
    void onUploadRequested(const QString &deviceId);
    void onRecordsRefreshRequested();
    void onRecordsFilterChanged(const QString &deviceId);
    void onRecordsClearRequested(const QString &deviceId);
    void onRetryUploadRequested(long long seq, const QString &deviceId);
    void onLogsRefreshRequested();
    void onLogsFilterChanged(const QString &deviceId);
    void onLogsClearRequested(const QString &deviceId);
    void onDeviceRefreshTimeout();
    void onStartupPollTimeout();

private:
    void buildUi();
    QWidget *buildStartupPage();
    QWidget *buildBootstrapPage();
    QWidget *buildLoginPage();
    QWidget *buildShellPage();
    void setStartupState(const QString &message, bool canRetry);
    void setBootstrapError(const QString &message);
    void setLoginError(const QString &message);
    void clearSessionAndReturnToLogin(const QString &message);
    void showShell();
    void restoreToken();
    void refreshAuthStatus();
    void requestHealthCheck();
    void launchBackendAndPoll();
    void refreshDevices(bool initialLoad = false);
    void refreshUploadRecords();
    void refreshLogs();
    void updateCurrentDevice(const QString &deviceId);
    void updateSelectionDependentPages();
    bool handleApiFailure(int httpStatus, int apiCode, const QString &message, bool authProtected);

    Ui::MainWindow *ui;
    ApiClient *m_apiClient;
    BackendSessionController *m_sessionController;
    QProcess *m_backendProcess;
    QTimer *m_deviceRefreshTimer;
    QTimer *m_startupPollTimer;
    QStackedWidget *m_rootStack;
    QWidget *m_startupPage;
    QWidget *m_bootstrapPage;
    QWidget *m_loginPage;
    QWidget *m_shellPage;
    QLabel *m_startupStatusLabel;
    QPushButton *m_startupRetryButton;
    QLabel *m_bootstrapErrorLabel;
    QLineEdit *m_bootstrapPasswordEdit;
    QLineEdit *m_bootstrapConfirmEdit;
    QLabel *m_loginErrorLabel;
    QLineEdit *m_loginUsernameEdit;
    QLineEdit *m_loginPasswordEdit;
    QCheckBox *m_loginRememberCheckBox;
    QPushButton *m_changePasswordButton;
    QListWidget *m_navList;
    QStackedWidget *m_shellContentStack;
    DevicePage *m_devicePage;
    RecordsPage *m_recordsPage;
    LogsPage *m_logsPage;
    QJsonArray m_devices;
    QString m_currentDeviceId;
    int m_healthPollAttempts;
    bool m_backendLaunchAttempted;
};
