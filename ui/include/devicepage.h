#pragma once

#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

class DeviceCardWidget;
class QEvent;
class QHBoxLayout;
class QLabel;
class QObject;
class QPushButton;
class QResizeEvent;
class QScrollArea;
class QVBoxLayout;

enum class DeviceViewMode {
    Grid,
    List,
};

class DevicePage : public QWidget
{
    Q_OBJECT

public:
    explicit DevicePage(QWidget *parent = nullptr);

    void setDevices(const QJsonArray &devices, const QString &preferredDeviceId);
    QString currentDeviceId() const;
    void setFeedback(const QString &message, bool error);
    void markOrderFieldsSynced();

signals:
    void currentDeviceChanged(const QString &deviceId);
    void saveOrderRequested(const QString &deviceId, const QString &inspectionNo, const QString &snCode);
    void uploadRequested(const QString &deviceId);

private:
    void buildUi();
    void rebuildCards(const QString &preferredDeviceId);
    void selectDevice(const QString &deviceId);
    void setExpandedDevice(const QString &deviceId, bool expanded);
    void relayoutCards();
    int effectiveColumnCount() const;
    void updateViewModeButtons();
    void rememberDraftValues();
    void clearCards();
    void updateOrderEditorFocusState();
    bool hasActiveOrderEditorFocus() const;
    void applyPendingDeviceRefreshIfIdle();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

    QLabel *m_feedbackLabel;
    QScrollArea *m_scrollArea;
    QWidget *m_cardsHost;
    QHBoxLayout *m_cardsColumnsLayout;
    QWidget *m_leftColumnHost;
    QWidget *m_rightColumnHost;
    QVBoxLayout *m_leftColumnLayout;
    QVBoxLayout *m_rightColumnLayout;
    QLabel *m_emptyStateLabel;
    QPushButton *m_gridViewButton;
    QPushButton *m_listViewButton;
    QVector<DeviceCardWidget *> m_cardWidgets;
    QJsonArray m_devices;
    QJsonArray m_pendingDevices;
    QString m_pendingPreferredDeviceId;
    QString m_currentDeviceId;
    QSet<QString> m_expandedDeviceIds;
    DeviceViewMode m_viewMode;
    bool m_orderFieldsDirty;
    bool m_hasPendingDeviceRefresh;
    QHash<QString, QString> m_draftInspectionNoByDevice;
    QHash<QString, QString> m_draftSnCodeByDevice;
    QHash<QObject *, QString> m_orderEditorDeviceByObject;
    QSet<QString> m_dirtyOrderDeviceIds;
    QSet<QString> m_editingOrderDeviceIds;
};
