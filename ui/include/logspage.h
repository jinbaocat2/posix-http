#pragma once

#include <QJsonArray>
#include <QString>
#include <QWidget>

class QLabel;
class QPushButton;
class QComboBox;
class QTableWidget;

class LogsPage : public QWidget
{
    Q_OBJECT

public:
    explicit LogsPage(QWidget *parent = nullptr);

    void setCurrentDevice(const QString &deviceId);
    void setDeviceOptions(const QJsonArray &devices, const QString &selectedDeviceId = QString());
    QString currentFilterDeviceId() const;
    void setLogs(const QJsonArray &logs);
    void setFeedback(const QString &message, bool error);

signals:
    void refreshRequested();
    void filterChanged(const QString &deviceId);
    void clearRequested(const QString &deviceId);

private:
    void buildUi();
    void updatePlaceholder();

    QComboBox *m_deviceFilterCombo;
    QLabel *m_feedbackLabel;
    QTableWidget *m_table;
    QPushButton *m_refreshButton;
    QPushButton *m_clearButton;
    QString m_currentDeviceId;
};
