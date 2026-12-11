#include "layergenerator.h"
#include <QPainter>
#include <QDebug>
#include "ledstrip.h"

LayerGenerator::LayerGenerator() {
}

LayerGenerator::~LayerGenerator() {
}

QImage LayerGenerator::getInvertedImage(const QImage& img) {
    if (img.isNull()) return QImage();
    QImage inv = img.copy();
    if (inv.isNull()) return QImage();
    inv.invertPixels();
    return inv;
}

void LayerGenerator::applyEDACalibrationPatch(QImage& img) {
    if (img.isNull()) return;
    const int w = img.width();
    const int h = img.height();
    if (w <= 0 || h <= 0) return;

    // 锚点保持与旧版一致的黑色点+白色相邻隔离语义（按调色板显式取黑/白索引，避免格式转换翻转）
    uint anchorIdx = 1;
    uint clearIdx = 0;
    if (img.format() == QImage::Format_Mono || img.format() == QImage::Format_MonoLSB) {
        if (img.colorCount() >= 2) {
            const bool idx0IsDarker = qGray(img.color(0)) < qGray(img.color(1));
            anchorIdx = idx0IsDarker ? 0 : 1;
            clearIdx = idx0IsDarker ? 1 : 0;
        }
    }

    // 左上角锚点（逐像素边界检查，兼容极小尺寸图像）
    img.setPixel(0, 0, anchorIdx);
    if (h > 1) img.setPixel(0, 1, clearIdx);
    if (w > 1) img.setPixel(1, 0, clearIdx);

    // 右下角锚点
    if (w > 1 && h > 1) {
        img.setPixel(w - 1, h - 1, anchorIdx);
        img.setPixel(w - 1, h - 2, clearIdx);
        img.setPixel(w - 2, h - 1, clearIdx);
    }
}

void LayerGenerator::generateLayers(
    const QImage& imgCopper,
    const QImage& imgMask,
    const QImage& imgSilk,
    const QImage& imgBottom,
    QMap<QString, QImage>& outLayers) {

    outLayers["Top_Copper"] = getInvertedImage(imgCopper);
    outLayers["Top_Mask"] = getInvertedImage(imgMask);
    outLayers["Top_Silk"] = getInvertedImage(imgSilk);
    outLayers["Bottom_Mask"] = getInvertedImage(imgBottom);
}

QImage LayerGenerator::generateLEDReferenceLayer(
    int width,
    int height,
    const QVector<LEDStrip>& ledStrips) {

    if (width <= 0 || height <= 0) return QImage();
    QImage imgLED_Export(width, height, QImage::Format_ARGB32);
    if (imgLED_Export.isNull()) return QImage();
    imgLED_Export.fill(Qt::transparent);

    QPainter painter(&imgLED_Export);
    painter.setRenderHint(QPainter::Antialiasing);

    const qreal penWidth = qMax<qreal>(1.0, static_cast<qreal>(width) / 60.0);
    for (const auto& s : ledStrips) {
        painter.setPen(QPen(s.color, penWidth, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(s.start, s.end);
    }
    painter.end();

    return imgLED_Export;
}

bool LayerGenerator::exportLayersToFiles(
    const QMap<QString, QImage>& layers,
    const QString& directory,
    const QString& finishName,
    const QVector<LEDStrip>& ledStrips) {

    if (directory.isEmpty() || layers.isEmpty()) {
        return false;
    }

    // 1. 导出四个生产层 (反色 1-bit，使用硬阈值转换避免抖动噪点)
    QMapIterator<QString, QImage> i(layers);
    while (i.hasNext()) {
        i.next();
        if (i.value().isNull()) {
            qWarning() << "Layer is null:" << i.key();
            return false;
        }

        QImage exp = i.value().convertToFormat(QImage::Format_Mono, Qt::ThresholdDither | Qt::MonoOnly);
        if (exp.isNull()) {
            qWarning() << "Failed to convert layer to Mono:" << i.key();
            return false;
        }

        // 应用 EDA 锚点补丁
        applyEDACalibrationPatch(exp);

        const QString path = QString("%1/%2_%3_Inverted.png")
            .arg(directory)
            .arg(i.key())
            .arg(finishName);

        if (!exp.save(path)) {
            qWarning() << "Failed to save:" << path;
            return false;
        }
    }

    // 2. 导出灯条参考层 (透明底色 RGBA)
    const int w = layers.first().width();
    const int h = layers.first().height();

    QImage imgLED_Export = generateLEDReferenceLayer(w, h, ledStrips);
    if (imgLED_Export.isNull()) {
        qWarning() << "Failed to allocate LED reference layer:" << w << "x" << h;
        return false;
    }
    const QString ledPath = directory + "/LED_Placement_Reference.png";

    if (!imgLED_Export.save(ledPath)) {
        qWarning() << "Failed to save LED reference:" << ledPath;
        return false;
    }

    return true;
}
