QT += core gui widgets testlib
CONFIG += console testcase
greaterThan(QT_MAJOR_VERSION, 5): CONFIG += c++17
else: CONFIG += c++11

win32-msvc {
    QMAKE_CXXFLAGS += /utf-8
}

TEMPLATE = app
TARGET = stability_and_controls_tests

INCLUDEPATH += ..

SOURCES += \
    tst_stability_and_controls.cpp \
    ../imageprocessor.cpp \
    ../edgesharpener.cpp \
    ../gaussian_blur.cpp \
    ../dp_simplify.cpp \
    ../ledlayoutengine.cpp \
    ../layergenerator.cpp \
    ../regionmodel.cpp \
    ../parametercontrol.cpp

HEADERS += \
    ../imageprocessor.h \
    ../edgesharpener.h \
    ../gaussian_blur.h \
    ../dp_simplify.h \
    ../ledlayoutengine.h \
    ../layergenerator.h \
    ../ledstrip.h \
    ../regionmodel.h \
    ../parametercontrol.h
