#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <QWidget>

class QLabel;
class QPushButton;
class QComboBox;
class QTableWidget;

class RecordsPage : public QWidget
{
    Q_OBJECT

public:
    explicit RecordsPage(QWidget *parent = nullptr);

    void setCurrentDevice(const QString &deviceId);
    void setDeviceOptions(const QJsonArray &devices, const QString &selectedDeviceId = QString());
    QString currentFilterDeviceId() const;
    void setRecords(const QJsonArray &records);
    void setFeedback(const QString &message, bool error);

signals:
    void refreshRequested();
    void filterChanged(const QString &deviceId);
    void clearRequested(const QString &deviceId);
    void retryUploadRequested(long long seq, const QString &deviceId);

private:
    void buildUi();
    void updatePlaceholder();
    void showCurrentRecordDetails();

    QComboBox *m_deviceFilterCombo;
    QLabel *m_feedbackLabel;
    QTableWidget *m_table;
    QPushButton *m_refreshButton;
    QPushButton *m_clearButton;
    QPushButton *m_detailButton;
    QPushButton *m_retryButton;
    QString m_currentDeviceId;
    QVector<QJsonObject> m_recordRows;
};
