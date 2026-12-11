QT += core gui testlib
CONFIG += console testcase
greaterThan(QT_MAJOR_VERSION, 5): CONFIG += c++17
else: CONFIG += c++11

win32-msvc {
    QMAKE_CXXFLAGS += /utf-8
}

TEMPLATE = app
TARGET = progressive_rendering_tests

INCLUDEPATH += ..

SOURCES += \
    tst_progressive_rendering.cpp \
    ../progressiverendercontroller.cpp \
    ../progressiverenderutils.cpp

HEADERS += \
    ../progressiverendercontroller.h \
    ../progressiverenderutils.h \
    ../ledstrip.h
