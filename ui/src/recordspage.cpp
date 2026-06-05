#include "recordspage.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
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

QString stringValue(const QJsonObject &object, const QString &key)
{
    const QJsonValue value = object.value(key);
    if (value.isString()) {
        return value.toString();
    }
    if (value.isDouble()) {
        return QString::number(value.toDouble());
    }
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    return QString();
}

QString prettyJsonOrText(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("无数据");
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(trimmed.toUtf8(), &error);
    if (error.error == QJsonParseError::NoError && !document.isNull()) {
        return QString::fromUtf8(document.toJson(QJsonDocument::Indented));
    }
    return text;
}

}  // namespace

RecordsPage::RecordsPage(QWidget *parent)
    : QWidget(parent)
    , m_deviceFilterCombo(nullptr)
    , m_feedbackLabel(nullptr)
    , m_table(nullptr)
    , m_refreshButton(nullptr)
    , m_clearButton(nullptr)
    , m_detailButton(nullptr)
    , m_retryButton(nullptr)
{
    buildUi();
}

void RecordsPage::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(12);

    auto *title = new QLabel(QStringLiteral("上传记录"), this);
    title->setObjectName(QStringLiteral("SectionTitle"));
    QFont font = title->font();
    font.setPointSize(15);
    font.setBold(true);
    title->setFont(font);

    auto *subtitle = new QLabel(
        QStringLiteral("按设备筛选上传历史，并对失败记录执行重试。"),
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

    m_detailButton = new QPushButton(QStringLiteral("详情"), this);
    m_detailButton->setProperty("secondary", true);
    m_detailButton->setEnabled(false);

    m_retryButton = new QPushButton(QStringLiteral("重试上传"), this);
    m_retryButton->setIcon(QIcon(QStringLiteral(":/icons/retry.svg")));

    toolbar->addWidget(m_deviceFilterCombo);
    toolbar->addStretch(1);
    toolbar->addWidget(m_refreshButton);
    toolbar->addWidget(m_clearButton);
    toolbar->addWidget(m_detailButton);
    toolbar->addWidget(m_retryButton);

    m_feedbackLabel = new QLabel(this);
    m_feedbackLabel->setWordWrap(true);
    m_feedbackLabel->setObjectName(QStringLiteral("InlineHint"));
    m_feedbackLabel->setProperty("feedbackState", "success");

    m_table = new QTableWidget(0, 10, this);
    m_table->setAlternatingRowColors(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("序号"), QStringLiteral("设备ID"),
         QStringLiteral("工单号"), QStringLiteral("序列号"),
         QStringLiteral("状态"), QStringLiteral("来源"),
         QStringLiteral("重试次数"), QStringLiteral("HTTP状态"),
         QStringLiteral("最近错误"), QStringLiteral("更新时间")});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(8, QHeaderView::Stretch);
    m_table->verticalHeader()->setDefaultSectionSize(34);

    layout->addWidget(title);
    layout->addWidget(subtitle);
    layout->addLayout(toolbar);
    layout->addWidget(m_feedbackLabel);
    layout->addWidget(m_table, 1);

    connect(m_refreshButton, &QPushButton::clicked, this, &RecordsPage::refreshRequested);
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
                                  QStringLiteral("确认清空上传记录：%1？待上传记录会保留。").arg(scope))
            != QMessageBox::Yes) {
            return;
        }
        emit clearRequested(m_currentDeviceId);
    });
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        const bool hasSelection = m_table->currentRow() >= 0;
        m_detailButton->setEnabled(hasSelection);
        m_retryButton->setEnabled(hasSelection);
    });
    connect(m_detailButton, &QPushButton::clicked, this, &RecordsPage::showCurrentRecordDetails);
    connect(m_table, &QTableWidget::cellDoubleClicked, this,
            [this](int, int) { showCurrentRecordDetails(); });
    connect(m_retryButton, &QPushButton::clicked, this, [this]() {
        const int row = m_table->currentRow();
        if (row < 0) {
            setFeedback(QStringLiteral("请先选中一条上传记录。"), true);
            return;
        }
        const QString rowDeviceId = m_table->item(row, 1) == nullptr
                                        ? QString()
                                        : m_table->item(row, 1)->text().trimmed();
        if (rowDeviceId.isEmpty()) {
            setFeedback(QStringLiteral("当前记录缺少设备ID，无法重试。"), true);
            return;
        }
        const long long seq = m_table->item(row, 0)->text().toLongLong();
        emit retryUploadRequested(seq, rowDeviceId);
    });
}

void RecordsPage::setCurrentDevice(const QString &deviceId)
{
    m_currentDeviceId = deviceId;
    if (m_deviceFilterCombo != nullptr) {
        const QSignalBlocker blocker(m_deviceFilterCombo);
        const int index = m_deviceFilterCombo->findData(deviceId);
        m_deviceFilterCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
    updatePlaceholder();
}

void RecordsPage::setDeviceOptions(const QJsonArray &devices, const QString &selectedDeviceId)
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

QString RecordsPage::currentFilterDeviceId() const
{
    if (m_deviceFilterCombo == nullptr) {
        return m_currentDeviceId;
    }
    return m_deviceFilterCombo->currentData().toString();
}

void RecordsPage::setRecords(const QJsonArray &records)
{
    m_recordRows.clear();
    m_recordRows.reserve(records.size());
    m_table->setRowCount(records.size());
    for (int row = 0; row < records.size(); ++row) {
        const QJsonObject object = records.at(row).toObject();
        m_recordRows.append(object);
        const QStringList values = {
            QString::number(object.value(QStringLiteral("seq")).toVariant().toLongLong()),
            object.value(QStringLiteral("deviceId")).toString(),
            object.value(QStringLiteral("inspectionNo")).toString(),
            object.value(QStringLiteral("snCode")).toString(),
            object.value(QStringLiteral("status")).toString(),
            object.value(QStringLiteral("uploadSource")).toString(),
            QString::number(object.value(QStringLiteral("retryCount")).toInt()),
            QString::number(object.value(QStringLiteral("httpStatus")).toInt()),
            object.value(QStringLiteral("lastError")).toString(),
            object.value(QStringLiteral("updatedAt")).toString()};
        for (int col = 0; col < values.size(); ++col) {
            m_table->setItem(row, col, new QTableWidgetItem(values.at(col)));
        }
    }
    updatePlaceholder();
}

void RecordsPage::setFeedback(const QString &message, bool error)
{
    m_feedbackLabel->setText(message);
    m_feedbackLabel->setProperty("feedbackState", error ? "error" : "success");
    refreshWidgetStyle(m_feedbackLabel);
}

void RecordsPage::showCurrentRecordDetails()
{
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_recordRows.size()) {
        setFeedback(QStringLiteral("请先选中一条上传记录。"), true);
        return;
    }

    const QJsonObject record = m_recordRows.at(row);
    auto *dialog = new QDialog(this);
    dialog->setWindowTitle(QStringLiteral("上传记录详情"));
    dialog->resize(860, 680);

    auto *layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(18, 18, 18, 18);
    layout->setSpacing(12);

    auto *title = new QLabel(QStringLiteral("MES 上传报文与响应"), dialog);
    title->setObjectName(QStringLiteral("SectionTitle"));

    auto *summary = new QFormLayout();
    summary->setLabelAlignment(Qt::AlignLeft);
    summary->setHorizontalSpacing(18);
    summary->setVerticalSpacing(8);
    summary->addRow(QStringLiteral("设备ID"), new QLabel(stringValue(record, QStringLiteral("deviceId")), dialog));
    summary->addRow(QStringLiteral("序号"), new QLabel(stringValue(record, QStringLiteral("seq")), dialog));
    summary->addRow(QStringLiteral("状态"), new QLabel(stringValue(record, QStringLiteral("status")), dialog));
    summary->addRow(QStringLiteral("来源"), new QLabel(stringValue(record, QStringLiteral("uploadSource")), dialog));
    summary->addRow(QStringLiteral("HTTP状态"), new QLabel(stringValue(record, QStringLiteral("httpStatus")), dialog));
    summary->addRow(QStringLiteral("重试次数"), new QLabel(stringValue(record, QStringLiteral("retryCount")), dialog));
    summary->addRow(QStringLiteral("更新时间"), new QLabel(stringValue(record, QStringLiteral("updatedAt")), dialog));

    auto *payloadLabel = new QLabel(QStringLiteral("发送给 MES 的报文"), dialog);
    payloadLabel->setObjectName(QStringLiteral("SectionSubtitle"));
    auto *payloadText = new QPlainTextEdit(dialog);
    payloadText->setReadOnly(true);
    // 显示数据库中存储的原始 payload 字符串，而不是解析并重新格式化后的 JSON
    payloadText->setPlainText(stringValue(record, QStringLiteral("payload")));

    auto *responseLabel = new QLabel(QStringLiteral("MES 响应体"), dialog);
    responseLabel->setObjectName(QStringLiteral("SectionSubtitle"));
    auto *responseText = new QPlainTextEdit(dialog);
    responseText->setReadOnly(true);
    responseText->setPlainText(stringValue(record, QStringLiteral("responseBody")));

    auto *errorLabel = new QLabel(QStringLiteral("失败原因"), dialog);
    errorLabel->setObjectName(QStringLiteral("SectionSubtitle"));
    auto *errorText = new QPlainTextEdit(dialog);
    errorText->setReadOnly(true);
    const QString lastError = stringValue(record, QStringLiteral("lastError")).trimmed();
    errorText->setPlainText(lastError.isEmpty() ? QStringLiteral("无") : lastError);
    errorText->setMaximumHeight(96);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::accept);

    layout->addWidget(title);
    layout->addLayout(summary);
    layout->addWidget(payloadLabel);
    layout->addWidget(payloadText, 2);
    layout->addWidget(responseLabel);
    layout->addWidget(responseText, 1);
    layout->addWidget(errorLabel);
    layout->addWidget(errorText);
    layout->addWidget(buttons);

    dialog->exec();
    dialog->deleteLater();
}

void RecordsPage::updatePlaceholder()
{
    m_table->setEnabled(true);
    m_refreshButton->setEnabled(true);
    m_clearButton->setEnabled(true);
    m_detailButton->setEnabled(m_table->currentRow() >= 0);
    m_retryButton->setEnabled(m_table->currentRow() >= 0);
    if (m_table->rowCount() == 0) {
        setFeedback(m_currentDeviceId.isEmpty()
                        ? QStringLiteral("暂无上传记录。")
                        : QStringLiteral("当前设备暂无上传记录。"),
                    false);
        return;
    }
    setFeedback(QStringLiteral("上传记录已刷新。"), false);
}
