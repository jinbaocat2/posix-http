#include "mainwindow.h"

#include "apiclient.h"
#include "backendsessioncontroller.h"
#include "branding.h"
#include "devicepage.h"
#include "logspage.h"
#include "recordspage.h"
#include "ui_mainwindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenuBar>
#include <QMessageBox>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QPushButton>
#include <QSize>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

constexpr const char kAdminUsername[] = "admin";
constexpr int kMinPasswordLength = 6;

struct ApiResult {
    bool ok = false;
    int httpStatus = 0;
    int apiCode = 0;
    QString message;
    QJsonValue data;
};

ApiResult readApiResult(QNetworkReply *reply)
{
    ApiResult result;
    result.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool httpOk = (reply->error() == QNetworkReply::NoError &&
                         result.httpStatus >= 200 &&
                         result.httpStatus < 300);

    const QByteArray payload = reply->readAll();
    if (payload.isEmpty()) {
        result.ok = httpOk;
        result.apiCode = httpOk ? 0 : -1;
        result.message = httpOk ? QStringLiteral("ok") : reply->errorString();
        return result;
    }

    const QJsonDocument document = QJsonDocument::fromJson(payload);
    if (!document.isObject()) {
        result.message = QString::fromUtf8(payload);
        return result;
    }

    const QJsonObject root = document.object();
    result.apiCode = root.value(QStringLiteral("code")).toInt(httpOk ? 0 : -1);
    result.message = root.value(QStringLiteral("message")).toString();
    result.data = root.value(QStringLiteral("data"));
    result.ok = httpOk && result.apiCode == 0;

    if (result.message.isEmpty()) {
        result.message = result.ok ? QStringLiteral("ok") : reply->errorString();
    }
    return result;
}

QString translateChangePasswordMessage(const QString &message)
{
    if (message == QStringLiteral("invalid old password")) {
        return QStringLiteral("旧密码不正确。");
    }
    if (message == QStringLiteral("oldPassword is required")) {
        return QStringLiteral("旧密码不能为空。");
    }
    if (message == QStringLiteral("newPassword is required")) {
        return QStringLiteral("新密码不能为空。");
    }
    if (message == QStringLiteral("newPassword must be at least 6 characters")) {
        return QStringLiteral("新密码至少 6 位。");
    }
    if (message == QStringLiteral("missing or invalid Authorization header") ||
        message == QStringLiteral("invalid token")) {
        return QStringLiteral("登录已失效，请重新登录。");
    }
    return message;
}

class ChangePasswordDialog : public QDialog
{
public:
    explicit ChangePasswordDialog(QWidget *parent = nullptr)
        : QDialog(parent)
        , m_oldPasswordEdit(new QLineEdit(this))
        , m_newPasswordEdit(new QLineEdit(this))
        , m_confirmPasswordEdit(new QLineEdit(this))
        , m_errorLabel(new QLabel(this))
        , m_buttonBox(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this))
    {
        setWindowTitle(QStringLiteral("修改管理员密码"));
        setModal(true);
        resize(420, 240);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(20, 20, 20, 20);
        layout->setSpacing(14);

        auto *hintLabel = new QLabel(QStringLiteral("修改成功后将自动退出当前登录。"), this);
        hintLabel->setWordWrap(true);
        hintLabel->setObjectName(QStringLiteral("InlineHint"));

        auto *form = new QFormLayout();
        form->setHorizontalSpacing(16);
        form->setVerticalSpacing(12);

        m_oldPasswordEdit->setEchoMode(QLineEdit::Password);
        m_newPasswordEdit->setEchoMode(QLineEdit::Password);
        m_confirmPasswordEdit->setEchoMode(QLineEdit::Password);

        form->addRow(QStringLiteral("旧密码"), m_oldPasswordEdit);
        form->addRow(QStringLiteral("新密码"), m_newPasswordEdit);
        form->addRow(QStringLiteral("确认新密码"), m_confirmPasswordEdit);

        m_errorLabel->setWordWrap(true);
        m_errorLabel->setObjectName(QStringLiteral("ErrorLabel"));

        auto *okButton = m_buttonBox->button(QDialogButtonBox::Ok);
        if (okButton) {
            okButton->setText(QStringLiteral("确认修改"));
        }
        auto *cancelButton = m_buttonBox->button(QDialogButtonBox::Cancel);
        if (cancelButton) {
            cancelButton->setText(QStringLiteral("取消"));
            cancelButton->setProperty("secondary", true);
        }

        layout->addWidget(hintLabel);
        layout->addLayout(form);
        layout->addWidget(m_errorLabel);
        layout->addWidget(m_buttonBox);
    }

    QLineEdit *oldPasswordEdit() const { return m_oldPasswordEdit; }
    QLineEdit *newPasswordEdit() const { return m_newPasswordEdit; }
    QLineEdit *confirmPasswordEdit() const { return m_confirmPasswordEdit; }
    QLabel *errorLabel() const { return m_errorLabel; }
    QDialogButtonBox *buttonBox() const { return m_buttonBox; }

    void setBusy(bool busy)
    {
        m_oldPasswordEdit->setEnabled(!busy);
        m_newPasswordEdit->setEnabled(!busy);
        m_confirmPasswordEdit->setEnabled(!busy);
        m_buttonBox->setEnabled(!busy);
    }

private:
    QLineEdit *m_oldPasswordEdit;
    QLineEdit *m_newPasswordEdit;
    QLineEdit *m_confirmPasswordEdit;
    QLabel *m_errorLabel;
    QDialogButtonBox *m_buttonBox;
};

QFrame *createBrandRail(QWidget *parent, const QString &eyebrow, const QString &title,
                        const QString &subtitle)
{
    auto *rail = new QFrame(parent);
    rail->setObjectName(QStringLiteral("BrandRail"));
    rail->setMinimumWidth(296);
    rail->setMaximumWidth(336);

    auto *layout = new QVBoxLayout(rail);
    layout->setContentsMargins(34, 40, 34, 40);
    layout->setSpacing(16);

    auto *iconLabel = new QLabel(rail);
    iconLabel->setPixmap(QIcon(Branding::brandIconResource()).pixmap(30, 30));

    auto *eyebrowLabel = new QLabel(eyebrow, rail);
    eyebrowLabel->setObjectName(QStringLiteral("BrandEyebrow"));

    auto *titleLabel = new QLabel(title, rail);
    titleLabel->setObjectName(QStringLiteral("BrandTitle"));
    titleLabel->setWordWrap(true);

    auto *subtitleLabel = new QLabel(subtitle, rail);
    subtitleLabel->setObjectName(QStringLiteral("BrandSubtitle"));
    subtitleLabel->setWordWrap(true);

    layout->addWidget(iconLabel, 0, Qt::AlignLeft);
    layout->addWidget(eyebrowLabel);
    layout->addWidget(titleLabel);
    layout->addWidget(subtitleLabel);
    layout->addStretch(1);
    return rail;
}

QFrame *createAuthCard(QWidget *parent, const QString &title, const QString &subtitle)
{
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("AuthCard"));
    card->setMinimumWidth(440);
    card->setMaximumWidth(560);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(28, 28, 28, 28);
    layout->setSpacing(16);

    auto *titleLabel = new QLabel(title, card);
    titleLabel->setObjectName(QStringLiteral("PageTitle"));
    titleLabel->setWordWrap(true);

    auto *subtitleLabel = new QLabel(subtitle, card);
    subtitleLabel->setObjectName(QStringLiteral("PageSubtitle"));
    subtitleLabel->setWordWrap(true);

    layout->addWidget(titleLabel);
    layout->addWidget(subtitleLabel);
    return card;
}

}  // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_apiClient(new ApiClient(this))
    , m_sessionController(new BackendSessionController(this))
    , m_backendProcess(new QProcess(this))
    , m_deviceRefreshTimer(new QTimer(this))
    , m_startupPollTimer(new QTimer(this))
    , m_rootStack(nullptr)
    , m_startupPage(nullptr)
    , m_bootstrapPage(nullptr)
    , m_loginPage(nullptr)
    , m_shellPage(nullptr)
    , m_startupStatusLabel(nullptr)
    , m_startupRetryButton(nullptr)
    , m_bootstrapErrorLabel(nullptr)
    , m_bootstrapPasswordEdit(nullptr)
    , m_bootstrapConfirmEdit(nullptr)
    , m_loginErrorLabel(nullptr)
    , m_loginUsernameEdit(nullptr)
    , m_loginPasswordEdit(nullptr)
    , m_loginRememberCheckBox(nullptr)
    , m_changePasswordButton(nullptr)
    , m_navList(nullptr)
    , m_shellContentStack(nullptr)
    , m_devicePage(nullptr)
    , m_recordsPage(nullptr)
    , m_logsPage(nullptr)
    , m_healthPollAttempts(0)
    , m_backendLaunchAttempted(false)
{
    ui->setupUi(this);
    buildUi();

    connect(m_deviceRefreshTimer, &QTimer::timeout, this, &MainWindow::onDeviceRefreshTimeout);
    connect(m_startupPollTimer, &QTimer::timeout, this, &MainWindow::onStartupPollTimeout);
    m_deviceRefreshTimer->setInterval(3000);
    m_startupPollTimer->setInterval(1000);

    QTimer::singleShot(0, this, &MainWindow::beginStartupSequence);
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::buildUi()
{
    setObjectName(QStringLiteral("MainWindowShell"));
    setWindowTitle(Branding::systemName());
    setWindowIcon(QIcon(Branding::appIconResource()));
    resize(1320, 820);
    setMinimumSize(1024, 768);
    if (menuBar()) {
        menuBar()->hide();
    }

    auto *layout = qobject_cast<QVBoxLayout *>(ui->centralwidget->layout());
    if (layout == nullptr) {
        layout = new QVBoxLayout(ui->centralwidget);
    }
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_rootStack = new QStackedWidget(ui->centralwidget);
    m_startupPage = buildStartupPage();
    m_bootstrapPage = buildBootstrapPage();
    m_loginPage = buildLoginPage();
    m_shellPage = buildShellPage();
    m_rootStack->addWidget(m_startupPage);
    m_rootStack->addWidget(m_bootstrapPage);
    m_rootStack->addWidget(m_loginPage);
    m_rootStack->addWidget(m_shellPage);
    layout->addWidget(m_rootStack, 1);

    statusBar()->showMessage(QStringLiteral("就绪"), 3000);
}

QWidget *MainWindow::buildStartupPage()
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("StartupPage"));
    auto *layout = new QHBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    layout->addWidget(createBrandRail(
        page,
        Branding::brandEyebrow(),
        Branding::systemName(),
        Branding::brandSubtitle()));

    auto *content = new QWidget(page);
    content->setObjectName(QStringLiteral("AuthShell"));
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(32, 32, 32, 32);

    auto *card = createAuthCard(content,
                                QStringLiteral("系统启动中"),
                                QStringLiteral("正在连接本地设备采集服务"));
    auto *cardLayout = qobject_cast<QVBoxLayout *>(card->layout());

    m_startupStatusLabel = new QLabel(QStringLiteral("启动中..."), card);
    m_startupStatusLabel->setObjectName(QStringLiteral("InlineHint"));
    m_startupStatusLabel->setWordWrap(true);

    m_startupRetryButton = new QPushButton(QStringLiteral("重试"), card);
    m_startupRetryButton->setProperty("secondary", true);
    m_startupRetryButton->setVisible(false);
    connect(m_startupRetryButton, &QPushButton::clicked, this,
            &MainWindow::onRetryStartupRequested);

    cardLayout->addWidget(m_startupStatusLabel);
    cardLayout->addWidget(m_startupRetryButton, 0, Qt::AlignLeft);

    contentLayout->addStretch(1);
    contentLayout->addWidget(card, 0, Qt::AlignCenter);
    contentLayout->addStretch(1);

    layout->addWidget(content, 1);
    return page;
}

QWidget *MainWindow::buildBootstrapPage()
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("BootstrapPage"));
    auto *layout = new QHBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    layout->addWidget(createBrandRail(
        page,
        Branding::brandEyebrow(),
        Branding::systemName(),
        Branding::brandSubtitle()));

    auto *content = new QWidget(page);
    content->setObjectName(QStringLiteral("AuthShell"));
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(32, 32, 32, 32);

    auto *card = createAuthCard(content,
                                Branding::bootstrapTitle(),
                                Branding::bootstrapSubtitle());
    auto *cardLayout = qobject_cast<QVBoxLayout *>(card->layout());

    auto *hint = new QLabel(QStringLiteral("当前系统仅支持管理员账号 admin，密码仅保存在本地数据库中。"), card);
    hint->setWordWrap(true);
    hint->setObjectName(QStringLiteral("InlineHint"));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(12);
    m_bootstrapPasswordEdit = new QLineEdit(card);
    m_bootstrapPasswordEdit->setEchoMode(QLineEdit::Password);
    m_bootstrapConfirmEdit = new QLineEdit(card);
    m_bootstrapConfirmEdit->setEchoMode(QLineEdit::Password);
    form->addRow(QStringLiteral("密码"), m_bootstrapPasswordEdit);
    form->addRow(QStringLiteral("确认密码"), m_bootstrapConfirmEdit);

    m_bootstrapErrorLabel = new QLabel(card);
    m_bootstrapErrorLabel->setWordWrap(true);
    m_bootstrapErrorLabel->setObjectName(QStringLiteral("ErrorLabel"));

    auto *button = new QPushButton(QStringLiteral("初始化"), card);
    connect(button, &QPushButton::clicked, this, &MainWindow::onBootstrapRequested);

    cardLayout->addWidget(hint);
    cardLayout->addLayout(form);
    cardLayout->addWidget(m_bootstrapErrorLabel);
    cardLayout->addWidget(button, 0, Qt::AlignLeft);

    contentLayout->addStretch(1);
    contentLayout->addWidget(card, 0, Qt::AlignCenter);
    contentLayout->addStretch(1);

    layout->addWidget(content, 1);
    return page;
}

QWidget *MainWindow::buildLoginPage()
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("LoginPage"));
    auto *layout = new QHBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    layout->addWidget(createBrandRail(
        page,
        Branding::brandEyebrow(),
        Branding::systemName(),
        Branding::brandSubtitle()));

    auto *content = new QWidget(page);
    content->setObjectName(QStringLiteral("AuthShell"));
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(32, 32, 32, 32);

    auto *card = createAuthCard(content,
                                Branding::loginTitle(),
                                Branding::loginSubtitle());
    auto *cardLayout = qobject_cast<QVBoxLayout *>(card->layout());

    auto *hint = new QLabel(QStringLiteral("当前仅支持管理员账号 admin。"), card);
    hint->setWordWrap(true);
    hint->setObjectName(QStringLiteral("InlineHint"));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(12);
    m_loginUsernameEdit = new QLineEdit(card);
    m_loginUsernameEdit->setText(QStringLiteral("admin"));
    m_loginPasswordEdit = new QLineEdit(card);
    m_loginPasswordEdit->setEchoMode(QLineEdit::Password);
    m_loginRememberCheckBox = new QCheckBox(QStringLiteral("记住密码"), card);
    m_loginRememberCheckBox->setChecked(m_sessionController->loadRememberLogin());
    form->addRow(QStringLiteral("账号"), m_loginUsernameEdit);
    form->addRow(QStringLiteral("密码"), m_loginPasswordEdit);

    m_loginErrorLabel = new QLabel(card);
    m_loginErrorLabel->setWordWrap(true);
    m_loginErrorLabel->setObjectName(QStringLiteral("ErrorLabel"));

    auto *button = new QPushButton(QStringLiteral("登录"), card);
    connect(button, &QPushButton::clicked, this, &MainWindow::onLoginRequested);

    cardLayout->addWidget(hint);
    cardLayout->addLayout(form);
    cardLayout->addWidget(m_loginRememberCheckBox);
    cardLayout->addWidget(m_loginErrorLabel);
    cardLayout->addWidget(button, 0, Qt::AlignLeft);

    contentLayout->addStretch(1);
    contentLayout->addWidget(card, 0, Qt::AlignCenter);
    contentLayout->addStretch(1);

    layout->addWidget(content, 1);
    return page;
}

QWidget *MainWindow::buildShellPage()
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("ShellPage"));
    auto *layout = new QHBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *sidebar = new QFrame(page);
    sidebar->setObjectName(QStringLiteral("Sidebar"));
    sidebar->setFixedWidth(176);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(16, 20, 16, 20);
    sidebarLayout->setSpacing(12);

    auto *brandIcon = new QLabel(sidebar);
    brandIcon->setPixmap(QIcon(Branding::brandIconResource()).pixmap(26, 26));

    auto *brandTitle = new QLabel(Branding::shortSystemName(), sidebar);
    brandTitle->setObjectName(QStringLiteral("SidebarTitle"));

    m_navList = new QListWidget(sidebar);
    m_navList->setObjectName(QStringLiteral("NavList"));
    m_navList->setIconSize(QSize(20, 20));
    m_navList->setSpacing(2);
    m_navList->setSelectionRectVisible(false);
    m_navList->addItem(new QListWidgetItem(QIcon(QStringLiteral(":/icons/dashboard.svg")),
                                           QStringLiteral("设备总览")));
    m_navList->addItem(new QListWidgetItem(QIcon(QStringLiteral(":/icons/upload.svg")),
                                           QStringLiteral("上传记录")));
    m_navList->addItem(new QListWidgetItem(QIcon(QStringLiteral(":/icons/logs.svg")),
                                           QStringLiteral("设备日志")));
    connect(m_navList, &QListWidget::currentRowChanged, this, &MainWindow::onNavigationChanged);

    sidebarLayout->addWidget(brandIcon, 0, Qt::AlignLeft);
    sidebarLayout->addWidget(brandTitle);
    sidebarLayout->addSpacing(4);
    sidebarLayout->addWidget(m_navList, 1);

    m_changePasswordButton = new QPushButton(QStringLiteral("修改密码"), sidebar);
    m_changePasswordButton->setProperty("secondary", true);
    connect(m_changePasswordButton, &QPushButton::clicked, this,
            &MainWindow::onChangePasswordRequested);
    sidebarLayout->addWidget(m_changePasswordButton);

    auto *logoutButton = new QPushButton(QStringLiteral("退出登录"), sidebar);
    logoutButton->setProperty("secondary", true);
    connect(logoutButton, &QPushButton::clicked, this, &MainWindow::onLogoutRequested);
    sidebarLayout->addWidget(logoutButton);

    auto *contentSurface = new QWidget(page);
    contentSurface->setObjectName(QStringLiteral("ContentSurface"));
    auto *contentLayout = new QVBoxLayout(contentSurface);
    contentLayout->setContentsMargins(18, 18, 18, 18);
    contentLayout->setSpacing(0);

    m_shellContentStack = new QStackedWidget(contentSurface);
    m_devicePage = new DevicePage(contentSurface);
    m_recordsPage = new RecordsPage(contentSurface);
    m_logsPage = new LogsPage(contentSurface);
    m_shellContentStack->addWidget(m_devicePage);
    m_shellContentStack->addWidget(m_recordsPage);
    m_shellContentStack->addWidget(m_logsPage);

    connect(m_devicePage, &DevicePage::currentDeviceChanged, this,
            &MainWindow::onCurrentDeviceChanged);
    connect(m_devicePage, &DevicePage::saveOrderRequested, this,
            &MainWindow::onSaveOrderRequested);
    connect(m_devicePage, &DevicePage::uploadRequested, this, &MainWindow::onUploadRequested);
    connect(m_recordsPage, &RecordsPage::refreshRequested, this,
            &MainWindow::onRecordsRefreshRequested);
    connect(m_recordsPage, &RecordsPage::filterChanged, this,
            &MainWindow::onRecordsFilterChanged);
    connect(m_recordsPage, &RecordsPage::clearRequested, this,
            &MainWindow::onRecordsClearRequested);
    connect(m_recordsPage, &RecordsPage::retryUploadRequested, this,
            &MainWindow::onRetryUploadRequested);
    connect(m_logsPage, &LogsPage::refreshRequested, this, &MainWindow::onLogsRefreshRequested);
    connect(m_logsPage, &LogsPage::filterChanged, this, &MainWindow::onLogsFilterChanged);
    connect(m_logsPage, &LogsPage::clearRequested, this, &MainWindow::onLogsClearRequested);

    contentLayout->addWidget(m_shellContentStack, 1);

    layout->addWidget(sidebar);
    layout->addWidget(contentSurface, 1);
    return page;
}

void MainWindow::setStartupState(const QString &message, bool canRetry)
{
    m_startupStatusLabel->setText(message);
    m_startupRetryButton->setVisible(canRetry);
}

void MainWindow::setBootstrapError(const QString &message)
{
    m_bootstrapErrorLabel->setText(message);
}

void MainWindow::setLoginError(const QString &message)
{
    m_loginErrorLabel->setText(message);
}

void MainWindow::beginStartupSequence()
{
    m_rootStack->setCurrentWidget(m_startupPage);
    setStartupState(QStringLiteral("启动中..."), false);
    m_deviceRefreshTimer->stop();
    m_startupPollTimer->stop();
    m_healthPollAttempts = 0;
    m_backendLaunchAttempted = false;
    restoreToken();
    requestHealthCheck();
}

void MainWindow::onRetryStartupRequested()
{
    beginStartupSequence();
}

void MainWindow::restoreToken()
{
    m_apiClient->setBearerToken(m_sessionController->loadToken());
}

void MainWindow::requestHealthCheck()
{
    auto *reply = m_apiClient->getJson(QStringLiteral("/api/health"), false);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (result.ok) {
            m_startupPollTimer->stop();
            refreshAuthStatus();
            return;
        }

        if (!m_backendLaunchAttempted) {
            launchBackendAndPoll();
            return;
        }

        if (!m_startupPollTimer->isActive()) {
            setStartupState(QStringLiteral("启动失败，请重试。"), true);
            statusBar()->showMessage(result.message, 5000);
        }
    });
}

void MainWindow::launchBackendAndPoll()
{
    QString errorMessage;
    m_backendLaunchAttempted = true;
    setStartupState(QStringLiteral("启动中..."), false);
    if (!m_sessionController->launchBackend(m_backendProcess, qApp->applicationDirPath(),
                                            &errorMessage)) {
        setStartupState(QStringLiteral("启动失败，请重试。"), true);
        statusBar()->showMessage(errorMessage, 5000);
        return;
    }

    m_healthPollAttempts = 0;
    m_startupPollTimer->start();
}

void MainWindow::onStartupPollTimeout()
{
    ++m_healthPollAttempts;
    if (m_healthPollAttempts > 15) {
        m_startupPollTimer->stop();
        setStartupState(QStringLiteral("启动失败，请重试。"), true);
        statusBar()->showMessage(QStringLiteral("后端启动超时。"), 5000);
        return;
    }

    setStartupState(QStringLiteral("启动中..."), false);
    requestHealthCheck();
}

void MainWindow::refreshAuthStatus()
{
    setStartupState(QStringLiteral("启动中..."), false);
    auto *reply = m_apiClient->getJson(QStringLiteral("/api/auth/status"), true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok || !result.data.isObject()) {
            setStartupState(QStringLiteral("启动失败，请重试。"), true);
            statusBar()->showMessage(result.message, 5000);
            return;
        }

        const QJsonObject data = result.data.toObject();
        const bool initialized = data.value(QStringLiteral("initialized")).toBool(false);
        const bool authenticated = data.value(QStringLiteral("authenticated")).toBool(false);

        if (authenticated) {
            setBootstrapError(QString());
            setLoginError(QString());
            showShell();
            return;
        }

        m_sessionController->clearToken();
        m_apiClient->clearBearerToken();

        if (initialized) {
            m_loginUsernameEdit->setText(QStringLiteral("admin"));
            m_loginPasswordEdit->clear();
            m_loginRememberCheckBox->setChecked(m_sessionController->loadRememberLogin());
            setLoginError(QString());
            m_rootStack->setCurrentWidget(m_loginPage);
            return;
        }

        m_bootstrapPasswordEdit->clear();
        m_bootstrapConfirmEdit->clear();
        setBootstrapError(QString());
        m_rootStack->setCurrentWidget(m_bootstrapPage);
    });
}

void MainWindow::onBootstrapRequested()
{
    const QString password = m_bootstrapPasswordEdit->text().trimmed();
    const QString confirm = m_bootstrapConfirmEdit->text().trimmed();
    if (password.isEmpty()) {
        setBootstrapError(QStringLiteral("密码不能为空。"));
        return;
    }
    if (password != confirm) {
        setBootstrapError(QStringLiteral("两次输入的密码不一致。"));
        return;
    }

    setBootstrapError(QString());
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/auth/bootstrap"),
                                        QJsonObject{{QStringLiteral("username"), QLatin1String(kAdminUsername)},
                                                    {QStringLiteral("password"), password}},
                                        false);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            setBootstrapError(result.message);
            return;
        }

        m_bootstrapPasswordEdit->clear();
        m_bootstrapConfirmEdit->clear();
        m_loginUsernameEdit->setText(QStringLiteral("admin"));
        m_loginRememberCheckBox->setChecked(m_sessionController->loadRememberLogin());
        setLoginError(QStringLiteral("初始化完成，请登录。"));
        m_rootStack->setCurrentWidget(m_loginPage);
    });
}

void MainWindow::onLoginRequested()
{
    const QString username = m_loginUsernameEdit->text().trimmed();
    const QString password = m_loginPasswordEdit->text().trimmed();

    if (username.isEmpty()) {
        setLoginError(QStringLiteral("账号不能为空。"));
        return;
    }
    if (username != QLatin1String(kAdminUsername)) {
        setLoginError(QStringLiteral("当前仅支持管理员账号 admin。"));
        return;
    }
    if (password.isEmpty()) {
        setLoginError(QStringLiteral("密码不能为空。"));
        return;
    }

    setLoginError(QString());
    m_sessionController->saveRememberLogin(m_loginRememberCheckBox->isChecked());
    auto *reply = m_apiClient->postJson(
        QStringLiteral("/api/auth/login"),
        QJsonObject{{QStringLiteral("username"), username},
                    {QStringLiteral("password"), password}},
        false);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok || !result.data.isObject()) {
            setLoginError(result.message);
            return;
        }

        const QString token = result.data.toObject().value(QStringLiteral("token")).toString();
        if (token.isEmpty()) {
            setLoginError(QStringLiteral("登录响应缺少令牌。"));
            return;
        }

        m_sessionController->saveToken(token);
        m_apiClient->setBearerToken(token);
        m_loginUsernameEdit->setText(QStringLiteral("admin"));
        m_loginPasswordEdit->clear();
        m_loginRememberCheckBox->setChecked(m_sessionController->loadRememberLogin());
        setLoginError(QString());
        showShell();
    });
}

void MainWindow::onChangePasswordRequested()
{
    auto *dialog = new ChangePasswordDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);

    connect(dialog->buttonBox(), &QDialogButtonBox::rejected, dialog, &QDialog::close);
    connect(dialog->buttonBox(), &QDialogButtonBox::accepted, this, [this, dialog]() {
        const QString oldPassword = dialog->oldPasswordEdit()->text().trimmed();
        const QString newPassword = dialog->newPasswordEdit()->text().trimmed();
        const QString confirmPassword = dialog->confirmPasswordEdit()->text().trimmed();

        if (oldPassword.isEmpty()) {
            dialog->errorLabel()->setText(QStringLiteral("旧密码不能为空。"));
            return;
        }
        if (newPassword.isEmpty()) {
            dialog->errorLabel()->setText(QStringLiteral("新密码不能为空。"));
            return;
        }
        if (confirmPassword.isEmpty()) {
            dialog->errorLabel()->setText(QStringLiteral("确认密码不能为空。"));
            return;
        }
        if (newPassword != confirmPassword) {
            dialog->errorLabel()->setText(QStringLiteral("两次输入的新密码不一致。"));
            return;
        }
        if (newPassword.size() < kMinPasswordLength) {
            dialog->errorLabel()->setText(QStringLiteral("新密码至少 6 位。"));
            return;
        }

        dialog->errorLabel()->clear();
        dialog->setBusy(true);

        auto *reply = m_apiClient->postJson(
            QStringLiteral("/api/auth/changePassword"),
            QJsonObject{{QStringLiteral("oldPassword"), oldPassword},
                        {QStringLiteral("newPassword"), newPassword}},
            true);

        connect(reply, &QNetworkReply::finished, this, [this, reply, dialog]() {
            const ApiResult result = readApiResult(reply);
            reply->deleteLater();

            if (result.ok) {
                dialog->close();
                clearSessionAndReturnToLogin(QStringLiteral("密码已修改，请重新登录。"));
                return;
            }

            if (result.httpStatus == 401 || result.apiCode == 401) {
                if (result.message == QStringLiteral("invalid old password")) {
                    dialog->setBusy(false);
                    dialog->errorLabel()->setText(translateChangePasswordMessage(result.message));
                    return;
                }

                dialog->close();
                clearSessionAndReturnToLogin(QStringLiteral("登录已失效，请重新登录。"));
                return;
            }

            dialog->setBusy(false);
            dialog->errorLabel()->setText(translateChangePasswordMessage(result.message));
        });
    });

    dialog->open();
}

void MainWindow::onLogoutRequested()
{
    const QMessageBox::StandardButton choice = QMessageBox::question(
        this,
        QStringLiteral("退出登录"),
        QStringLiteral("确认退出当前登录状态吗？"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (choice != QMessageBox::Yes) {
        return;
    }

    auto *reply = m_apiClient->postJson(QStringLiteral("/api/auth/logout"), QJsonObject(), true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        clearSessionAndReturnToLogin(QStringLiteral("已退出登录。"));
    });
}

void MainWindow::clearSessionAndReturnToLogin(const QString &message)
{
    m_deviceRefreshTimer->stop();
    m_sessionController->clearToken();
    m_apiClient->clearBearerToken();
    m_currentDeviceId.clear();
    m_devices = QJsonArray();
    m_devicePage->setDevices(QJsonArray(), QString());
    m_recordsPage->setCurrentDevice(QString());
    m_recordsPage->setRecords(QJsonArray());
    m_logsPage->setCurrentDevice(QString());
    m_logsPage->setLogs(QJsonArray());
    m_loginUsernameEdit->setText(QStringLiteral("admin"));
    m_loginPasswordEdit->clear();
    m_loginRememberCheckBox->setChecked(m_sessionController->loadRememberLogin());
    setLoginError(message);
    m_rootStack->setCurrentWidget(m_loginPage);
}

void MainWindow::showShell()
{
    m_rootStack->setCurrentWidget(m_shellPage);
    if (m_navList->currentRow() < 0 || m_navList->currentRow() > 2) {
        m_navList->setCurrentRow(0);
    } else {
        onNavigationChanged(m_navList->currentRow());
    }
    refreshDevices(true);
    if (!m_deviceRefreshTimer->isActive()) {
        m_deviceRefreshTimer->start();
    }
}

bool MainWindow::handleApiFailure(int httpStatus, int apiCode, const QString &message,
                                  bool authProtected)
{
    if (authProtected && (httpStatus == 401 || apiCode == 401)) {
        clearSessionAndReturnToLogin(QStringLiteral("登录已失效，请重新登录。"));
        return true;
    }

    statusBar()->showMessage(message, 5000);
    return false;
}

void MainWindow::refreshDevices(bool initialLoad)
{
    auto *reply = m_apiClient->getJson(QStringLiteral("/api/devices"), true);
    connect(reply, &QNetworkReply::finished, this, [this, reply, initialLoad]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("刷新设备失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_devicePage->setFeedback(message, true);
            }
            return;
        }

        if (!result.data.isArray()) {
            m_devicePage->setFeedback(QStringLiteral("设备列表响应格式无效。"), true);
            return;
        }

        m_devices = result.data.toArray();
        QString preferredId = m_currentDeviceId;
        if (preferredId.isEmpty() && !m_devices.isEmpty()) {
            preferredId = m_devices.first().toObject().value(QStringLiteral("deviceId")).toString();
        }
        m_devicePage->setDevices(m_devices, preferredId);
        m_recordsPage->setDeviceOptions(m_devices, m_recordsPage->currentFilterDeviceId());
        m_logsPage->setDeviceOptions(m_devices, m_logsPage->currentFilterDeviceId());
        if (initialLoad) {
            statusBar()->showMessage(QStringLiteral("设备列表已加载。"), 3000);
        }
        updateCurrentDevice(m_devicePage->currentDeviceId());
    });
}

void MainWindow::updateCurrentDevice(const QString &deviceId)
{
    m_currentDeviceId = deviceId;
    updateSelectionDependentPages();
}

void MainWindow::updateSelectionDependentPages()
{
    if (m_shellContentStack->currentWidget() == m_recordsPage) {
        refreshUploadRecords();
    } else if (m_shellContentStack->currentWidget() == m_logsPage) {
        refreshLogs();
    }
}

void MainWindow::refreshUploadRecords()
{
    const QString filterDeviceId = m_recordsPage->currentFilterDeviceId();
    const QString path = filterDeviceId.isEmpty()
                             ? QStringLiteral("/api/uploadRecords?limit=100")
                             : QStringLiteral("/api/uploadRecords?deviceId=%1&limit=100")
                                   .arg(QString::fromUtf8(QUrl::toPercentEncoding(filterDeviceId)));
    auto *reply = m_apiClient->getJson(path, true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("刷新上传记录失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_recordsPage->setFeedback(message, true);
            }
            return;
        }
        if (!result.data.isArray()) {
            m_recordsPage->setFeedback(QStringLiteral("上传记录响应格式无效。"), true);
            return;
        }
        m_recordsPage->setRecords(result.data.toArray());
    });
}

void MainWindow::refreshLogs()
{
    const QString filterDeviceId = m_logsPage->currentFilterDeviceId();
    const QString path = filterDeviceId.isEmpty()
                             ? QStringLiteral("/api/logs?limit=50")
                             : QStringLiteral("/api/logs?deviceId=%1&limit=50")
                                   .arg(QString::fromUtf8(QUrl::toPercentEncoding(filterDeviceId)));
    auto *reply = m_apiClient->getJson(path, true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("刷新日志失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_logsPage->setFeedback(message, true);
            }
            return;
        }
        if (!result.data.isArray()) {
            m_logsPage->setFeedback(QStringLiteral("日志响应格式无效。"), true);
            return;
        }
        m_logsPage->setLogs(result.data.toArray());
    });
}

void MainWindow::onNavigationChanged(int row)
{
    if (row < 0 || row > 2) {
        return;
    }

    m_shellContentStack->setCurrentIndex(row);
    if (row == 1) {
        refreshUploadRecords();
    } else if (row == 2) {
        refreshLogs();
    }
}

void MainWindow::onCurrentDeviceChanged(const QString &deviceId)
{
    updateCurrentDevice(deviceId);
}

void MainWindow::onSaveOrderRequested(const QString &deviceId, const QString &inspectionNo,
                                      const QString &snCode)
{
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/setOrder"),
                                        QJsonObject{{QStringLiteral("deviceId"), deviceId},
                                                    {QStringLiteral("inspectionNo"), inspectionNo},
                                                    {QStringLiteral("snCode"), snCode}},
                                        true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("保存工单信息失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_devicePage->setFeedback(message, true);
            }
            return;
        }
        m_devicePage->markOrderFieldsSynced();
        m_devicePage->setFeedback(QStringLiteral("工单信息已保存。"), false);
        refreshDevices(false);
    });
}

void MainWindow::onUploadRequested(const QString &deviceId)
{
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/upload"),
                                        QJsonObject{{QStringLiteral("deviceId"), deviceId}},
                                        true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("手动上传失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_devicePage->setFeedback(message, true);
            }
            return;
        }
        m_devicePage->setFeedback(QStringLiteral("已提交上传请求。"), false);
        refreshDevices(false);
        refreshUploadRecords();
    });
}

void MainWindow::onRecordsRefreshRequested()
{
    refreshUploadRecords();
}

void MainWindow::onRecordsFilterChanged(const QString &deviceId)
{
    (void)deviceId;
    refreshUploadRecords();
}

void MainWindow::onRecordsClearRequested(const QString &deviceId)
{
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/uploadRecords/clear"),
                                        QJsonObject{{QStringLiteral("deviceId"), deviceId}},
                                        true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("清空上传记录失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_recordsPage->setFeedback(message, true);
            }
            return;
        }
        const int deleted = result.data.toObject().value(QStringLiteral("deleted")).toInt();
        m_recordsPage->setFeedback(QStringLiteral("已清空上传记录：%1 条。").arg(deleted), false);
        refreshUploadRecords();
        refreshDevices(false);
    });
}

void MainWindow::onRetryUploadRequested(long long seq, const QString &deviceId)
{
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/retryUpload"),
                                        QJsonObject{{QStringLiteral("seq"), seq},
                                                    {QStringLiteral("deviceId"), deviceId}},
                                        true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("重试上传失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_recordsPage->setFeedback(message, true);
            }
            return;
        }
        m_recordsPage->setFeedback(QStringLiteral("上传任务已重新加入队列。"), false);
        refreshUploadRecords();
        refreshDevices(false);
    });
}

void MainWindow::onLogsRefreshRequested()
{
    refreshLogs();
}

void MainWindow::onLogsFilterChanged(const QString &deviceId)
{
    (void)deviceId;
    refreshLogs();
}

void MainWindow::onLogsClearRequested(const QString &deviceId)
{
    auto *reply = m_apiClient->postJson(QStringLiteral("/api/logs/clear"),
                                        QJsonObject{{QStringLiteral("deviceId"), deviceId}},
                                        true);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const ApiResult result = readApiResult(reply);
        reply->deleteLater();
        if (!result.ok) {
            const QString message = QStringLiteral("清空设备日志失败：%1").arg(result.message);
            if (!handleApiFailure(result.httpStatus, result.apiCode, message, true)) {
                m_logsPage->setFeedback(message, true);
            }
            return;
        }
        const int deleted = result.data.toObject().value(QStringLiteral("deleted")).toInt();
        m_logsPage->setFeedback(QStringLiteral("已清空设备日志：%1 条。").arg(deleted), false);
        refreshLogs();
    });
}

void MainWindow::onDeviceRefreshTimeout()
{
    refreshDevices(false);
}
