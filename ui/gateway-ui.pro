QT += widgets network

TEMPLATE = app
TARGET = gateway-ui

CONFIG += c++17 windows
CONFIG -= app_bundle console

SOURCES += \
    src/apiclient.cpp \
    src/backendsessioncontroller.cpp \
    src/devicepage.cpp \
    src/logspage.cpp \
    src/main.cpp \
    src/mainwindow.cpp \
    src/recordspage.cpp

HEADERS += \
    include/apiclient.h \
    include/backendsessioncontroller.h \
    include/branding.h \
    include/devicepage.h \
    include/logspage.h \
    include/mainwindow.h \
    include/recordspage.h

FORMS += \
    forms/mainwindow.ui

RESOURCES += \
    resources/resources.qrc

RC_ICONS += \
    resources/icons/gateway.ico

INCLUDEPATH += $$PWD/include

# Keep frontend outputs inside the qmake build tree instead of the repo root.
DESTDIR = $$OUT_PWD/bin
OBJECTS_DIR = $$OUT_PWD/.obj
MOC_DIR = $$OUT_PWD/.moc
UI_DIR = $$OUT_PWD/.ui
RCC_DIR = $$OUT_PWD/.rcc
