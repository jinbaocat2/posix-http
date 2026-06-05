#include "logspage.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace {

void refreshWidgetStyle(QWidget *widget)
{
    if (widget == nullptr) {
        return;
    }
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

}  // namespace

LogsPage::LogsPage(QWidget *parent)
    : QWidget(parent)
    , m_deviceFilterCombo(nullptr)
    , m_feedbackLabel(nullptr)
    , m_table(nullptr)
    , m_refreshButton(nullptr)
    , m_clearButton(nullptr)
{
    buildUi();
}

void LogsPage::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(12);

    auto *title = new QLabel(QStringLiteral("设备日志"), this);
    title->setObjectName(QStringLiteral("SectionTitle"));
    QFont font = title->font();
    font.setPointSize(15);
    font.setBold(true);
    title->setFont(font);

    auto *subtitle = new QLabel(
        QStringLiteral("按设备筛选最近日志，重点关注状态、结果和上传异常。"),
        this);
    subtitle->setObjectName(QStringLiteral("SectionSubtitle"));
    subtitle->setWordWrap(true);

    auto *toolbar = new QHBoxLayout();

    m_refreshButton = new QPushButton(QStringLiteral("刷新"), this);
    m_refreshButton->setProperty("secondary", true);
    m_refreshButton->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));

    m_deviceFilterCombo = new QComboBox(this);
    m_deviceFilterCombo->setObjectName(QStringLiteral("DeviceFilterCombo"));
    m_deviceFilterCombo->setMinimumWidth(220);
    m_deviceFilterCombo->addItem(QStringLiteral("全部设备"), QString());

    m_clearButton = new QPushButton(QStringLiteral("清空"), this);
    m_clearButton->setProperty("secondary", true);

    toolbar->addWidget(m_deviceFilterCombo);
    toolbar->addStretch(1);
    toolbar->addWidget(m_refreshButton);
    toolbar->addWidget(m_clearButton);

    m_feedbackLabel = new QLabel(this);
    m_feedbackLabel->setWordWrap(true);
    m_feedbackLabel->setObjectName(QStringLiteral("InlineHint"));
    m_feedbackLabel->setProperty("feedbackState", "success");

    m_table = new QTableWidget(0, 6, this);
    m_table->setAlternatingRowColors(true);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->verticalHeader()->setVisible(false);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("时间"), QStringLiteral("设备编码"),
         QStringLiteral("状态"), QStringLiteral("结果"),
         QStringLiteral("上传状态"), QStringLiteral("最近错误")});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    m_table->verticalHeader()->setDefaultSectionSize(34);

    layout->addWidget(title);
    layout->addWidget(subtitle);
    layout->addLayout(toolbar);
    layout->addWidget(m_feedbackLabel);
    layout->addWidget(m_table, 1);

    connect(m_refreshButton, &QPushButton::clicked, this, &LogsPage::refreshRequested);
    connect(m_deviceFilterCombo, &QComboBox::currentIndexChanged, this, [this]() {
        m_currentDeviceId = currentFilterDeviceId();
        updatePlaceholder();
        emit filterChanged(m_currentDeviceId);
    });
    connect(m_clearButton, &QPushButton::clicked, this, [this]() {
        const QString scope = m_currentDeviceId.isEmpty()
                                  ? QStringLiteral("全部设备")
                                  : m_currentDeviceId;
        if (QMessageBox::question(this,
                                  QStringLiteral("确认清空"),
                                  QStringLiteral("确认清空设备日志：%1？").arg(scope))
            != QMessageBox::Yes) {
            return;
        }
        emit clearRequested(m_currentDeviceId);
    });
}

void LogsPage::setCurrentDevice(const QString &deviceId)
{
    m_currentDeviceId = deviceId;
    if (m_deviceFilterCombo != nullptr) {
        const QSignalBlocker blocker(m_deviceFilterCombo);
        const int index = m_deviceFilterCombo->findData(deviceId);
        m_deviceFilterCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
    updatePlaceholder();
}

void LogsPage::setDeviceOptions(const QJsonArray &devices, const QString &selectedDeviceId)
{
    const QString previous = selectedDeviceId;
    const QSignalBlocker blocker(m_deviceFilterCombo);
    m_deviceFilterCombo->clear();
    m_deviceFilterCombo->addItem(QStringLiteral("全部设备"), QString());
    for (const QJsonValue &value : devices) {
        const QString deviceId = value.toObject().value(QStringLiteral("deviceId")).toString();
        if (deviceId.isEmpty() || m_deviceFilterCombo->findData(deviceId) >= 0) {
            continue;
        }
        m_deviceFilterCombo->addItem(deviceId, deviceId);
    }
    const int index = m_deviceFilterCombo->findData(previous);
    m_deviceFilterCombo->setCurrentIndex(index >= 0 ? index : 0);
    m_currentDeviceId = currentFilterDeviceId();
    updatePlaceholder();
}

QString LogsPage::currentFilterDeviceId() const
{
    if (m_deviceFilterCombo == nullptr) {
        return m_currentDeviceId;
    }
    return m_deviceFilterCombo->currentData().toString();
}

void LogsPage::setLogs(const QJsonArray &logs)
{
    m_table->setRowCount(logs.size());
    for (int row = 0; row < logs.size(); ++row) {
        const QJsonObject object = logs.at(row).toObject();
        const QStringList values = {
            object.value(QStringLiteral("timestamp")).toString(),
            QString::number(object.value(QStringLiteral("deviceCode")).toInt()),
            object.value(QStringLiteral("status")).toString(),
            object.value(QStringLiteral("result")).toString(),
            object.value(QStringLiteral("uploadStatus")).toString(),
            object.value(QStringLiteral("lastError")).toString()};
        for (int col = 0; col < values.size(); ++col) {
            m_table->setItem(row, col, new QTableWidgetItem(values.at(col)));
        }
    }
    updatePlaceholder();
}

void LogsPage::setFeedback(const QString &message, bool error)
{
    m_feedbackLabel->setText(message);
    m_feedbackLabel->setProperty("feedbackState", error ? "error" : "success");
    refreshWidgetStyle(m_feedbackLabel);
}

void LogsPage::updatePlaceholder()
{
    m_table->setEnabled(true);
    m_refreshButton->setEnabled(true);
    m_clearButton->setEnabled(true);
    if (m_table->rowCount() == 0) {
        setFeedback(m_currentDeviceId.isEmpty()
                        ? QStringLiteral("暂无设备日志。")
                        : QStringLiteral("当前设备暂无日志。"),
                    false);
        return;
    }
    setFeedback(QStringLiteral("日志已刷新。"), false);
}
