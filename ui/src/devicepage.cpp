#include "devicepage.h"

#include <functional>
#include <QAbstractItemView>
#include <QApplication>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSet>
#include <QStringList>
#include <QStyle>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace {

QString jsonValueToString(const QJsonValue &value)
{
    if (value.isString()) {
        return value.toString();
    }
    if (value.isDouble()) {
        return QString::number(value.toDouble());
    }
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("是") : QStringLiteral("否");
    }
    if (value.isObject()) {
        return QString::fromUtf8(
            QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    }
    if (value.isArray()) {
        return QString::fromUtf8(
            QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    }
    return QString();
}

void refreshWidgetStyle(QWidget *widget)
{
    if (widget == nullptr) {
        return;
    }
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

void clearLayoutItems(QLayout *layout)
{
    if (layout == nullptr) {
        return;
    }
    while (QLayoutItem *item = layout->takeAt(0)) {
        delete item;
    }
}

bool isDisplayableMeasureValue(const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull()) {
        return false;
    }
    if (value.isString()) {
        return !value.toString().trimmed().isEmpty();
    }
    if (value.isArray()) {
        return !value.toArray().isEmpty();
    }
    if (value.isObject()) {
        return !value.toObject().isEmpty();
    }
    return true;
}

QString measureDisplayName(const QJsonObject &field)
{
    const QString displayName = field.value(QStringLiteral("displayName")).toString();
    const QString fieldKey = field.value(QStringLiteral("fieldKey")).toString();
    const QString unit = field.value(QStringLiteral("unit")).toString();
    QString name = displayName.isEmpty() ? fieldKey : displayName;
    if (!unit.isEmpty()) {
        name += QStringLiteral("(%1)").arg(unit);
    }
    return name;
}

QString buildMeasurePreview(const QJsonObject &latestData, const QJsonArray &measureFields)
{
    QStringList lines;
    QSet<QString> usedKeys;

    for (const QJsonValue &fieldValue : measureFields) {
        const QJsonObject field = fieldValue.toObject();
        const QString fieldKey = field.value(QStringLiteral("fieldKey")).toString();
        if (fieldKey.isEmpty()) {
            continue;
        }
        const QJsonValue value = latestData.value(fieldKey);
        if (!isDisplayableMeasureValue(value)) {
            continue;
        }
        lines.append(QStringLiteral("%1: %2").arg(measureDisplayName(field), jsonValueToString(value)));
        usedKeys.insert(fieldKey);
    }

    if (lines.isEmpty()) {
        for (auto it = latestData.begin(); it != latestData.end(); ++it) {
            if (usedKeys.contains(it.key()) || !isDisplayableMeasureValue(it.value())) {
                continue;
            }
            lines.append(QStringLiteral("%1: %2").arg(it.key(), jsonValueToString(it.value())));
        }
    }

    return lines.isEmpty() ? QStringLiteral("暂无测量数据") : lines.join(QLatin1Char('\n'));
}

QString elideMultilineText(const QString &text, int limit)
{
    if (text.isEmpty()) {
        return QStringLiteral("无");
    }
    if (text.size() <= limit) {
        return text;
    }
    return text.left(limit) + QStringLiteral("...");
}

}  // namespace

class DeviceCardWidget final : public QFrame
{
public:
    explicit DeviceCardWidget(QWidget *parent = nullptr)
        : QFrame(parent)
        , m_statusBadge(nullptr)
        , m_deviceIdLabel(nullptr)
        , m_deviceTypeLabel(nullptr)
        , m_orderSummaryLabel(nullptr)
        , m_measureTimeLabel(nullptr)
        , m_latestPreviewLabel(nullptr)
        , m_pendingValueLabel(nullptr)
        , m_errorSummaryLabel(nullptr)
        , m_toggleButton(nullptr)
        , m_detailPanel(nullptr)
        , m_remoteAddrValue(nullptr)
        , m_pendingDetailValue(nullptr)
        , m_lastErrorValue(nullptr)
        , m_inspectionEdit(nullptr)
        , m_snCodeEdit(nullptr)
        , m_measureTree(nullptr)
        , m_saveButton(nullptr)
        , m_uploadButton(nullptr)
    {
        setObjectName(QStringLiteral("DeviceCard"));
        setFrameShape(QFrame::NoFrame);
        setProperty("selected", false);
        setProperty("expanded", false);

        auto *outerLayout = new QVBoxLayout(this);
        outerLayout->setContentsMargins(18, 18, 18, 18);
        outerLayout->setSpacing(14);

        auto *summary = new QFrame(this);
        summary->setObjectName(QStringLiteral("DeviceSummary"));
        auto *summaryLayout = new QGridLayout(summary);
        summaryLayout->setContentsMargins(0, 0, 0, 0);
        summaryLayout->setHorizontalSpacing(18);
        summaryLayout->setVerticalSpacing(10);

        m_deviceIdLabel = new QLabel(summary);
        m_deviceIdLabel->setObjectName(QStringLiteral("DeviceIdLabel"));

        m_statusBadge = new QLabel(summary);
        m_statusBadge->setObjectName(QStringLiteral("StatusBadge"));
        m_statusBadge->setAlignment(Qt::AlignCenter);

        m_deviceTypeLabel = new QLabel(summary);
        m_deviceTypeLabel->setObjectName(QStringLiteral("DeviceTypeLabel"));

        m_orderSummaryLabel = new QLabel(summary);
        m_orderSummaryLabel->setObjectName(QStringLiteral("InlineHint"));
        m_orderSummaryLabel->setWordWrap(true);

        m_measureTimeLabel = new QLabel(summary);
        m_measureTimeLabel->setObjectName(QStringLiteral("InlineHint"));
        m_measureTimeLabel->setWordWrap(true);

        auto *measureTitle = new QLabel(QStringLiteral("测量摘要"), summary);
        measureTitle->setObjectName(QStringLiteral("MetricTitle"));
        m_latestPreviewLabel = new QLabel(summary);
        m_latestPreviewLabel->setObjectName(QStringLiteral("MetricValue"));
        m_latestPreviewLabel->setWordWrap(true);

        auto *pendingTitle = new QLabel(QStringLiteral("待上传"), summary);
        pendingTitle->setObjectName(QStringLiteral("MetricTitle"));
        m_pendingValueLabel = new QLabel(summary);
        m_pendingValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        m_pendingValueLabel->setObjectName(QStringLiteral("MetricValue"));
        auto *pendingPanel = new QFrame(summary);
        pendingPanel->setObjectName(QStringLiteral("PendingMetricPanel"));
        auto *pendingLayout = new QVBoxLayout(pendingPanel);
        pendingLayout->setContentsMargins(12, 8, 12, 8);
        pendingLayout->setSpacing(4);
        pendingLayout->addWidget(pendingTitle, 0, Qt::AlignRight);
        pendingLayout->addWidget(m_pendingValueLabel, 0, Qt::AlignRight);

        auto *errorTitle = new QLabel(QStringLiteral("最近错误"), summary);
        errorTitle->setObjectName(QStringLiteral("MetricTitle"));
        m_errorSummaryLabel = new QLabel(summary);
        m_errorSummaryLabel->setObjectName(QStringLiteral("InlineHint"));
        m_errorSummaryLabel->setWordWrap(true);

        m_toggleButton = new QPushButton(summary);
        m_toggleButton->setProperty("secondary", true);
        m_toggleButton->setProperty("cardAction", true);
        m_toggleButton->setIcon(QIcon(QStringLiteral(":/icons/chevron.svg")));

        summaryLayout->addWidget(m_deviceIdLabel, 0, 0);
        summaryLayout->addWidget(m_statusBadge, 0, 1, 1, 1, Qt::AlignRight);
        summaryLayout->addWidget(m_deviceTypeLabel, 1, 0, 1, 2);
        summaryLayout->addWidget(m_orderSummaryLabel, 2, 0, 1, 2);
        summaryLayout->addWidget(m_measureTimeLabel, 3, 0, 1, 2);
        summaryLayout->addWidget(measureTitle, 4, 0);
        summaryLayout->addWidget(pendingPanel, 4, 1, 2, 1, Qt::AlignRight | Qt::AlignTop);
        summaryLayout->addWidget(m_latestPreviewLabel, 5, 0);
        summaryLayout->addWidget(errorTitle, 6, 0, 1, 2);
        summaryLayout->addWidget(m_errorSummaryLabel, 7, 0, 1, 2);
        summaryLayout->addWidget(m_toggleButton, 8, 0, 1, 2, Qt::AlignLeft);

        m_detailPanel = new QFrame(this);
        m_detailPanel->setObjectName(QStringLiteral("DetailPanel"));
        auto *detailLayout = new QVBoxLayout(m_detailPanel);
        detailLayout->setContentsMargins(16, 16, 16, 16);
        detailLayout->setSpacing(14);

        auto *detailTitle = new QLabel(QStringLiteral("设备详情"), m_detailPanel);
        detailTitle->setObjectName(QStringLiteral("SectionTitle"));

        auto *baseForm = new QFormLayout();
        baseForm->setLabelAlignment(Qt::AlignLeft);
        baseForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
        baseForm->setHorizontalSpacing(16);
        baseForm->setVerticalSpacing(12);

        m_remoteAddrValue = new QLabel(m_detailPanel);
        m_remoteAddrValue->setWordWrap(true);
        m_pendingDetailValue = new QLabel(m_detailPanel);
        m_lastErrorValue = new QLabel(m_detailPanel);
        m_lastErrorValue->setWordWrap(true);
        baseForm->addRow(QStringLiteral("远端地址"), m_remoteAddrValue);
        baseForm->addRow(QStringLiteral("待上传数量"), m_pendingDetailValue);
        baseForm->addRow(QStringLiteral("最近错误"), m_lastErrorValue);

        auto *orderForm = new QFormLayout();
        orderForm->setHorizontalSpacing(16);
        orderForm->setVerticalSpacing(12);
        m_inspectionEdit = new QLineEdit(m_detailPanel);
        m_snCodeEdit = new QLineEdit(m_detailPanel);
        orderForm->addRow(QStringLiteral("工单号"), m_inspectionEdit);
        orderForm->addRow(QStringLiteral("序列号"), m_snCodeEdit);

        auto *buttonRow = new QHBoxLayout();
        m_saveButton = new QPushButton(QStringLiteral("保存"), m_detailPanel);
        m_uploadButton = new QPushButton(QStringLiteral("手动上传"), m_detailPanel);
        m_uploadButton->setIcon(QIcon(QStringLiteral(":/icons/upload.svg")));
        buttonRow->addWidget(m_saveButton);
        buttonRow->addWidget(m_uploadButton);
        buttonRow->addStretch(1);

        auto *measureTitleLabel = new QLabel(QStringLiteral("完整测量数据"), m_detailPanel);
        measureTitleLabel->setObjectName(QStringLiteral("SectionSubtitle"));

        m_measureTree = new QTreeWidget(m_detailPanel);
        m_measureTree->setColumnCount(2);
        m_measureTree->setRootIsDecorated(false);
        m_measureTree->setAlternatingRowColors(true);
        m_measureTree->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_measureTree->setHeaderLabels({QStringLiteral("字段"), QStringLiteral("值")});

        detailLayout->addWidget(detailTitle);
        detailLayout->addLayout(baseForm);
        detailLayout->addLayout(orderForm);
        detailLayout->addLayout(buttonRow);
        detailLayout->addWidget(measureTitleLabel);
        detailLayout->addWidget(m_measureTree, 1);

        outerLayout->addWidget(summary);
        outerLayout->addWidget(m_detailPanel);
    }

    void setCardData(const QJsonObject &device, bool selected, bool expanded,
                     const QString &draftInspection, const QString &draftSnCode, bool keepDraft)
    {
        m_device = device;

        const QString deviceId = device.value(QStringLiteral("deviceId")).toString();
        const QString deviceType = device.value(QStringLiteral("deviceType")).toString();
        const QString inspectionNo = keepDraft
                                         ? draftInspection
                                         : device.value(QStringLiteral("inspectionNo")).toString();
        const QString snCode = keepDraft
                                   ? draftSnCode
                                   : device.value(QStringLiteral("snCode")).toString();
        const bool isOnline = device.value(QStringLiteral("isOnline")).toBool(false);
        const QString lastError = device.value(QStringLiteral("lastError")).toString();
        const int pendingUploadCount =
            device.value(QStringLiteral("pendingUploadCount")).toInt();
        const QJsonObject latestData = device.value(QStringLiteral("latestData")).toObject();
        const QJsonArray measureFields = device.value(QStringLiteral("measureFields")).toArray();
        QString measureTime = device.value(QStringLiteral("measureDataTime")).toString();
        if (measureTime.isEmpty()) {
            measureTime = device.value(QStringLiteral("lastSampleTime")).toString();
        }
        if (measureTime.isEmpty()) {
            measureTime = device.value(QStringLiteral("lastReceiveTime")).toString();
        }

        m_deviceIdLabel->setText(deviceId);
        m_deviceTypeLabel->setText(deviceType.isEmpty() ? QStringLiteral("未识别类型")
                                                        : deviceType);
        m_orderSummaryLabel->setText(
            QStringLiteral("工单号：%1    序列号：%2")
                .arg(inspectionNo.isEmpty() ? QStringLiteral("未填写") : inspectionNo,
                     snCode.isEmpty() ? QStringLiteral("未填写") : snCode));
        m_measureTimeLabel->setText(measureTime.isEmpty()
                                        ? QString()
                                        : QStringLiteral("测量时间：%1").arg(measureTime));
        m_measureTimeLabel->setVisible(!measureTime.isEmpty());
        m_latestPreviewLabel->setText(buildMeasurePreview(latestData, measureFields));
        m_pendingValueLabel->setText(QString::number(pendingUploadCount));
        m_errorSummaryLabel->setText(lastError.isEmpty()
                                         ? QStringLiteral("暂无错误")
                                         : elideMultilineText(lastError, 48));
        m_remoteAddrValue->setText(device.value(QStringLiteral("remoteAddr")).toString());
        m_pendingDetailValue->setText(QString::number(pendingUploadCount));
        m_lastErrorValue->setText(lastError.isEmpty() ? QStringLiteral("无") : lastError);

        m_inspectionEdit->setText(inspectionNo);
        m_snCodeEdit->setText(snCode);

        m_statusBadge->setText(isOnline ? QStringLiteral("在线") : QStringLiteral("离线"));
        m_statusBadge->setProperty("statusTone", isOnline ? "online" : "offline");
        refreshWidgetStyle(m_statusBadge);

        m_measureTree->clear();
        if (latestData.isEmpty()) {
            auto *item = new QTreeWidgetItem(m_measureTree);
            item->setText(0, QStringLiteral("测量数据"));
            item->setText(1, QStringLiteral("暂无数据"));
        } else {
            for (auto it = latestData.begin(); it != latestData.end(); ++it) {
                auto *item = new QTreeWidgetItem(m_measureTree);
                item->setText(0, it.key());
                item->setText(1, jsonValueToString(it.value()));
            }
        }

        m_measureTree->clear();
        bool addedMeasureItem = false;
        for (const QJsonValue &fieldValue : measureFields) {
            const QJsonObject field = fieldValue.toObject();
            const QString fieldKey = field.value(QStringLiteral("fieldKey")).toString();
            const QJsonValue value = latestData.value(fieldKey);
            if (fieldKey.isEmpty() || !isDisplayableMeasureValue(value)) {
                continue;
            }
            auto *item = new QTreeWidgetItem(m_measureTree);
            item->setText(0, measureDisplayName(field));
            item->setText(1, jsonValueToString(value));
            addedMeasureItem = true;
        }
        if (!addedMeasureItem) {
            for (auto it = latestData.begin(); it != latestData.end(); ++it) {
                if (!isDisplayableMeasureValue(it.value())) {
                    continue;
                }
                auto *item = new QTreeWidgetItem(m_measureTree);
                item->setText(0, it.key());
                item->setText(1, jsonValueToString(it.value()));
                addedMeasureItem = true;
            }
        }
        if (!addedMeasureItem) {
            auto *item = new QTreeWidgetItem(m_measureTree);
            item->setText(0, QStringLiteral("测量数据"));
            item->setText(1, QStringLiteral("暂无数据"));
        }

        const bool enabled = !deviceId.isEmpty();
        m_saveButton->setEnabled(enabled);
        m_uploadButton->setEnabled(enabled);
        m_inspectionEdit->setEnabled(enabled);
        m_snCodeEdit->setEnabled(enabled);

        applyStates(selected, expanded);
    }

    QString deviceId() const
    {
        return m_device.value(QStringLiteral("deviceId")).toString();
    }

    QString inspectionText() const
    {
        return m_inspectionEdit->text();
    }

    QString snCodeText() const
    {
        return m_snCodeEdit->text();
    }

    bool hasMeasureData() const
    {
        return m_device.value(QStringLiteral("hasMeasureData")).toBool(false);
    }

    void applyStates(bool selected, bool expanded)
    {
        setProperty("selected", selected);
        setProperty("expanded", expanded);
        m_detailPanel->setVisible(expanded);
        m_toggleButton->setText(expanded ? QStringLiteral("收起详情")
                                         : QStringLiteral("展开详情"));
        refreshWidgetStyle(this);
    }

    QPushButton *toggleButton() const { return m_toggleButton; }
    QPushButton *saveButton() const { return m_saveButton; }
    QPushButton *uploadButton() const { return m_uploadButton; }
    QLineEdit *inspectionEdit() const { return m_inspectionEdit; }
    QLineEdit *snCodeEdit() const { return m_snCodeEdit; }
    void setPressedHandler(std::function<void()> handler)
    {
        m_pressedHandler = std::move(handler);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (m_pressedHandler) {
                m_pressedHandler();
            }
        }
        QFrame::mousePressEvent(event);
    }

private:
    QJsonObject m_device;
    QLabel *m_statusBadge;
    QLabel *m_deviceIdLabel;
    QLabel *m_deviceTypeLabel;
    QLabel *m_orderSummaryLabel;
    QLabel *m_measureTimeLabel;
    QLabel *m_latestPreviewLabel;
    QLabel *m_pendingValueLabel;
    QLabel *m_errorSummaryLabel;
    QPushButton *m_toggleButton;
    QFrame *m_detailPanel;
    QLabel *m_remoteAddrValue;
    QLabel *m_pendingDetailValue;
    QLabel *m_lastErrorValue;
    QLineEdit *m_inspectionEdit;
    QLineEdit *m_snCodeEdit;
    QTreeWidget *m_measureTree;
    QPushButton *m_saveButton;
    QPushButton *m_uploadButton;
    std::function<void()> m_pressedHandler;
};

DevicePage::DevicePage(QWidget *parent)
    : QWidget(parent)
    , m_feedbackLabel(nullptr)
    , m_scrollArea(nullptr)
    , m_cardsHost(nullptr)
    , m_cardsColumnsLayout(nullptr)
    , m_leftColumnHost(nullptr)
    , m_rightColumnHost(nullptr)
    , m_leftColumnLayout(nullptr)
    , m_rightColumnLayout(nullptr)
    , m_emptyStateLabel(nullptr)
    , m_gridViewButton(nullptr)
    , m_listViewButton(nullptr)
    , m_viewMode(DeviceViewMode::Grid)
    , m_orderFieldsDirty(false)
    , m_hasPendingDeviceRefresh(false)
{
    buildUi();
}

void DevicePage::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(12);

    auto *headerLayout = new QHBoxLayout();
    headerLayout->setSpacing(12);

    auto *titleBlock = new QVBoxLayout();
    titleBlock->setSpacing(4);

    auto *title = new QLabel(QStringLiteral("设备总览"), this);
    title->setObjectName(QStringLiteral("SectionTitle"));

    auto *subtitle = new QLabel(
        QStringLiteral("按卡片查看设备状态、工单信息和测量摘要。"),
        this);
    subtitle->setObjectName(QStringLiteral("SectionSubtitle"));
    subtitle->setWordWrap(true);

    titleBlock->addWidget(title);
    titleBlock->addWidget(subtitle);

    auto *viewSwitchLayout = new QHBoxLayout();
    viewSwitchLayout->setSpacing(8);
    m_gridViewButton = new QPushButton(QStringLiteral("双列"), this);
    m_gridViewButton->setCheckable(true);
    m_gridViewButton->setProperty("secondary", true);
    m_gridViewButton->setProperty("viewSwitch", true);

    m_listViewButton = new QPushButton(QStringLiteral("单列"), this);
    m_listViewButton->setCheckable(true);
    m_listViewButton->setProperty("secondary", true);
    m_listViewButton->setProperty("viewSwitch", true);

    connect(m_gridViewButton, &QPushButton::clicked, this, [this]() {
        m_viewMode = DeviceViewMode::Grid;
        updateViewModeButtons();
        relayoutCards();
    });
    connect(m_listViewButton, &QPushButton::clicked, this, [this]() {
        m_viewMode = DeviceViewMode::List;
        updateViewModeButtons();
        relayoutCards();
    });

    updateViewModeButtons();
    viewSwitchLayout->addWidget(m_gridViewButton);
    viewSwitchLayout->addWidget(m_listViewButton);

    headerLayout->addLayout(titleBlock, 1);
    headerLayout->addLayout(viewSwitchLayout);

    m_feedbackLabel = new QLabel(this);
    m_feedbackLabel->setWordWrap(true);
    m_feedbackLabel->setObjectName(QStringLiteral("InlineHint"));
    m_feedbackLabel->setProperty("feedbackState", "success");

    auto *panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("ContentPanel"));
    auto *panelLayout = new QVBoxLayout(panel);
    panelLayout->setContentsMargins(18, 18, 18, 18);
    panelLayout->setSpacing(14);

    m_scrollArea = new QScrollArea(panel);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);

    m_cardsHost = new QWidget(m_scrollArea);
    m_cardsHost->setObjectName(QStringLiteral("ContentSurface"));

    auto *cardsRootLayout = new QVBoxLayout(m_cardsHost);
    cardsRootLayout->setContentsMargins(0, 0, 0, 0);
    cardsRootLayout->setSpacing(14);

    m_emptyStateLabel = new QLabel(QStringLiteral("暂无设备数据，请等待轮询或检查后端连接。"),
                                   m_cardsHost);
    m_emptyStateLabel->setObjectName(QStringLiteral("EmptyState"));
    m_emptyStateLabel->setWordWrap(true);

    m_cardsColumnsLayout = new QHBoxLayout();
    m_cardsColumnsLayout->setContentsMargins(0, 0, 0, 0);
    m_cardsColumnsLayout->setSpacing(14);

    m_leftColumnHost = new QWidget(m_cardsHost);
    m_rightColumnHost = new QWidget(m_cardsHost);
    m_leftColumnLayout = new QVBoxLayout(m_leftColumnHost);
    m_rightColumnLayout = new QVBoxLayout(m_rightColumnHost);
    m_leftColumnLayout->setContentsMargins(0, 0, 0, 0);
    m_rightColumnLayout->setContentsMargins(0, 0, 0, 0);
    m_leftColumnLayout->setSpacing(14);
    m_rightColumnLayout->setSpacing(14);

    m_cardsColumnsLayout->addWidget(m_leftColumnHost, 1);
    m_cardsColumnsLayout->addWidget(m_rightColumnHost, 1);

    cardsRootLayout->addWidget(m_emptyStateLabel);
    cardsRootLayout->addLayout(m_cardsColumnsLayout, 1);

    m_scrollArea->setWidget(m_cardsHost);
    panelLayout->addWidget(m_scrollArea, 1);

    layout->addLayout(headerLayout);
    layout->addWidget(m_feedbackLabel);
    layout->addWidget(panel, 1);
}

void DevicePage::setDevices(const QJsonArray &devices, const QString &preferredDeviceId)
{
    rememberDraftValues();
    updateOrderEditorFocusState();
    if (hasActiveOrderEditorFocus()) {
        m_pendingDevices = devices;
        m_pendingPreferredDeviceId = preferredDeviceId;
        m_hasPendingDeviceRefresh = true;
        return;
    }

    m_hasPendingDeviceRefresh = false;
    m_pendingDevices = QJsonArray();
    m_pendingPreferredDeviceId.clear();
    m_devices = devices;
    rebuildCards(preferredDeviceId);
}

void DevicePage::clearCards()
{
    clearLayoutItems(m_leftColumnLayout);
    clearLayoutItems(m_rightColumnLayout);
    for (DeviceCardWidget *card : m_cardWidgets) {
        m_orderEditorDeviceByObject.remove(card->inspectionEdit());
        m_orderEditorDeviceByObject.remove(card->snCodeEdit());
        card->deleteLater();
    }
    m_cardWidgets.clear();
    m_editingOrderDeviceIds.clear();
}

void DevicePage::rebuildCards(const QString &preferredDeviceId)
{
    clearCards();

    QString targetId = preferredDeviceId.isEmpty() ? m_currentDeviceId : preferredDeviceId;
    if (targetId.isEmpty() && !m_devices.isEmpty()) {
        targetId = m_devices.first().toObject().value(QStringLiteral("deviceId")).toString();
    }

    QSet<QString> seenDeviceIds;
    for (const QJsonValue &value : m_devices) {
        const QJsonObject device = value.toObject();
        auto *card = new DeviceCardWidget(m_cardsHost);
        const QString deviceId = device.value(QStringLiteral("deviceId")).toString();
        seenDeviceIds.insert(deviceId);
        const bool selected = (deviceId == targetId);
        const bool expanded = m_expandedDeviceIds.contains(deviceId);
        const bool keepDraft = m_dirtyOrderDeviceIds.contains(deviceId);
        card->setCardData(device, selected, expanded,
                          m_draftInspectionNoByDevice.value(deviceId),
                          m_draftSnCodeByDevice.value(deviceId),
                          keepDraft);
        m_cardWidgets.append(card);
        m_orderEditorDeviceByObject.insert(card->inspectionEdit(), deviceId);
        m_orderEditorDeviceByObject.insert(card->snCodeEdit(), deviceId);
        card->inspectionEdit()->installEventFilter(this);
        card->snCodeEdit()->installEventFilter(this);

        card->setPressedHandler([this, deviceId]() {
            selectDevice(deviceId);
            setExpandedDevice(deviceId, true);
        });
        connect(card->toggleButton(), &QPushButton::clicked, this, [this, card]() {
            const QString deviceId = card->deviceId();
            selectDevice(deviceId);
            setExpandedDevice(deviceId, !m_expandedDeviceIds.contains(deviceId));
        });
        connect(card->saveButton(), &QPushButton::clicked, this, [this, card]() {
            if (card->deviceId().isEmpty()) {
                setFeedback(QStringLiteral("请先选中设备。"), true);
                return;
            }
            selectDevice(card->deviceId());
            emit saveOrderRequested(card->deviceId(),
                                    card->inspectionText().trimmed(),
                                    card->snCodeText().trimmed());
        });
        connect(card->uploadButton(), &QPushButton::clicked, this, [this, card]() {
            if (card->deviceId().isEmpty()) {
                setFeedback(QStringLiteral("请先选中设备。"), true);
                return;
            }
            selectDevice(card->deviceId());
            if (card->inspectionText().trimmed().isEmpty() ||
                card->snCodeText().trimmed().isEmpty()) {
                setFeedback(QStringLiteral("工单号和序列号不能为空。"), true);
                return;
            }
            if (!card->hasMeasureData()) {
                setFeedback(QStringLiteral("当前没有可上传的测量数据。"), true);
                return;
            }
            emit uploadRequested(card->deviceId());
        });
        connect(card->inspectionEdit(), &QLineEdit::textEdited, this,
                [this, card](const QString &) {
                    const QString deviceId = card->deviceId();
                    if (deviceId.isEmpty()) {
                        return;
                    }
                    m_orderFieldsDirty = true;
                    m_dirtyOrderDeviceIds.insert(deviceId);
                    m_draftInspectionNoByDevice.insert(deviceId, card->inspectionText());
                    m_draftSnCodeByDevice.insert(deviceId, card->snCodeText());
                });
        connect(card->snCodeEdit(), &QLineEdit::textEdited, this,
                [this, card](const QString &) {
                    const QString deviceId = card->deviceId();
                    if (deviceId.isEmpty()) {
                        return;
                    }
                    m_orderFieldsDirty = true;
                    m_dirtyOrderDeviceIds.insert(deviceId);
                    m_draftInspectionNoByDevice.insert(deviceId, card->inspectionText());
                    m_draftSnCodeByDevice.insert(deviceId, card->snCodeText());
                });
    }

    if (m_cardWidgets.isEmpty()) {
        m_currentDeviceId.clear();
        m_expandedDeviceIds.clear();
        m_draftInspectionNoByDevice.clear();
        m_draftSnCodeByDevice.clear();
        m_dirtyOrderDeviceIds.clear();
        m_orderFieldsDirty = false;
        emit currentDeviceChanged(QString());
    } else {
        for (auto it = m_expandedDeviceIds.begin(); it != m_expandedDeviceIds.end();) {
            if (!seenDeviceIds.contains(*it)) {
                it = m_expandedDeviceIds.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = m_dirtyOrderDeviceIds.begin(); it != m_dirtyOrderDeviceIds.end();) {
            if (!seenDeviceIds.contains(*it)) {
                m_draftInspectionNoByDevice.remove(*it);
                m_draftSnCodeByDevice.remove(*it);
                it = m_dirtyOrderDeviceIds.erase(it);
            } else {
                ++it;
            }
        }
        selectDevice(targetId);
    }

    relayoutCards();
}

void DevicePage::selectDevice(const QString &deviceId)
{
    bool found = false;
    for (DeviceCardWidget *card : m_cardWidgets) {
        if (card->deviceId() == deviceId) {
            found = true;
            break;
        }
    }

    const QString nextDeviceId = found ? deviceId : QString();
    if (m_currentDeviceId != nextDeviceId) {
        rememberDraftValues();
        m_currentDeviceId = nextDeviceId;
        rememberDraftValues();
        emit currentDeviceChanged(m_currentDeviceId);
    }

    for (DeviceCardWidget *card : m_cardWidgets) {
        const bool selected = (card->deviceId() == m_currentDeviceId);
        const bool expanded = m_expandedDeviceIds.contains(card->deviceId());
        card->applyStates(selected, expanded);
    }
}

void DevicePage::setExpandedDevice(const QString &deviceId, bool expanded)
{
    bool found = false;
    for (DeviceCardWidget *card : m_cardWidgets) {
        if (card->deviceId() == deviceId) {
            found = true;
            break;
        }
    }

    if (found && expanded) {
        m_expandedDeviceIds.insert(deviceId);
    } else {
        m_expandedDeviceIds.remove(deviceId);
    }

    for (DeviceCardWidget *card : m_cardWidgets) {
        const bool selected = (card->deviceId() == m_currentDeviceId);
        const bool cardExpanded = m_expandedDeviceIds.contains(card->deviceId());
        card->applyStates(selected, cardExpanded);
    }
    relayoutCards();
}

int DevicePage::effectiveColumnCount() const
{
    if (m_viewMode == DeviceViewMode::List) {
        return 1;
    }
    if (m_scrollArea == nullptr || m_scrollArea->viewport() == nullptr) {
        return 2;
    }
    const int availableWidth = m_scrollArea->viewport()->width();
    return availableWidth >= 980 ? 2 : 1;
}

void DevicePage::relayoutCards()
{
    clearLayoutItems(m_leftColumnLayout);
    clearLayoutItems(m_rightColumnLayout);
    m_emptyStateLabel->setVisible(m_cardWidgets.isEmpty());
    m_leftColumnHost->setVisible(!m_cardWidgets.isEmpty());
    m_rightColumnHost->setVisible(!m_cardWidgets.isEmpty() && effectiveColumnCount() > 1);

    if (m_cardWidgets.isEmpty()) {
        return;
    }

    const int columns = effectiveColumnCount();
    int index = 0;
    for (DeviceCardWidget *card : m_cardWidgets) {
        const int column = columns > 1 ? index % 2 : 0;
        QVBoxLayout *targetLayout = column == 0 ? m_leftColumnLayout : m_rightColumnLayout;
        targetLayout->addWidget(card);
        ++index;
    }
    m_leftColumnLayout->addStretch(1);
    if (columns > 1) {
        m_rightColumnLayout->addStretch(1);
    }
}

void DevicePage::updateViewModeButtons()
{
    if (m_gridViewButton == nullptr || m_listViewButton == nullptr) {
        return;
    }
    m_gridViewButton->setChecked(m_viewMode == DeviceViewMode::Grid);
    m_listViewButton->setChecked(m_viewMode == DeviceViewMode::List);
    refreshWidgetStyle(m_gridViewButton);
    refreshWidgetStyle(m_listViewButton);
}

QString DevicePage::currentDeviceId() const
{
    return m_currentDeviceId;
}

void DevicePage::markOrderFieldsSynced()
{
    if (!m_currentDeviceId.isEmpty()) {
        m_dirtyOrderDeviceIds.remove(m_currentDeviceId);
    }
    m_orderFieldsDirty = !m_dirtyOrderDeviceIds.isEmpty();
    rememberDraftValues();
}

void DevicePage::setFeedback(const QString &message, bool error)
{
    m_feedbackLabel->setText(message);
    m_feedbackLabel->setProperty("feedbackState", error ? "error" : "success");
    refreshWidgetStyle(m_feedbackLabel);
}

void DevicePage::rememberDraftValues()
{
    for (DeviceCardWidget *card : m_cardWidgets) {
        const QString deviceId = card->deviceId();
        if (deviceId.isEmpty()) {
            continue;
        }
        if (m_dirtyOrderDeviceIds.contains(deviceId)) {
            m_draftInspectionNoByDevice.insert(deviceId, card->inspectionText());
            m_draftSnCodeByDevice.insert(deviceId, card->snCodeText());
        }
    }
}

void DevicePage::updateOrderEditorFocusState()
{
    m_editingOrderDeviceIds.clear();
    QWidget *focusWidget = QApplication::focusWidget();
    if (focusWidget == nullptr) {
        return;
    }
    const auto it = m_orderEditorDeviceByObject.constFind(focusWidget);
    if (it != m_orderEditorDeviceByObject.constEnd() && !it.value().isEmpty()) {
        m_editingOrderDeviceIds.insert(it.value());
    }
}

bool DevicePage::hasActiveOrderEditorFocus() const
{
    QWidget *focusWidget = QApplication::focusWidget();
    return focusWidget != nullptr && m_orderEditorDeviceByObject.contains(focusWidget);
}

void DevicePage::applyPendingDeviceRefreshIfIdle()
{
    updateOrderEditorFocusState();
    if (hasActiveOrderEditorFocus() || !m_hasPendingDeviceRefresh) {
        return;
    }

    rememberDraftValues();
    const QJsonArray pendingDevices = m_pendingDevices;
    const QString pendingPreferredDeviceId = m_pendingPreferredDeviceId;
    m_hasPendingDeviceRefresh = false;
    m_pendingDevices = QJsonArray();
    m_pendingPreferredDeviceId.clear();
    m_devices = pendingDevices;
    rebuildCards(pendingPreferredDeviceId);
}

bool DevicePage::eventFilter(QObject *watched, QEvent *event)
{
    if (m_orderEditorDeviceByObject.contains(watched)) {
        if (event->type() == QEvent::FocusIn) {
            updateOrderEditorFocusState();
        } else if (event->type() == QEvent::FocusOut) {
            rememberDraftValues();
            QTimer::singleShot(150, this, [this]() {
                applyPendingDeviceRefreshIfIdle();
            });
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DevicePage::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    relayoutCards();
}
