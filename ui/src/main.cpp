#include <QApplication>
#include <QCoreApplication>
#include <QFile>
#include <QIcon>

#include "branding.h"
#include "mainwindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("gateway-http");
    QCoreApplication::setApplicationName(Branding::systemName());
    app.setApplicationDisplayName(Branding::systemName());
    app.setWindowIcon(QIcon(Branding::appIconResource()));
    QFile themeFile(QStringLiteral(":/styles/theme.qss"));
    if (themeFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        app.setStyleSheet(QString::fromUtf8(themeFile.readAll()));
    }
    MainWindow window;
    window.show();
    return app.exec();
}
