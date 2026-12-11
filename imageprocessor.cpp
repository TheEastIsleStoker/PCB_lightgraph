#include "imageprocessor.h"
#include <cmath>
#include <limits>
#include <QPainter>
#include <QDebug>

namespace {
static QColor blendColor(const QColor& base, const QColor& top, int topWeight255) {
    const int baseWeight255 = 255 - topWeight255;
    return QColor(
        (base.red() * baseWeight255 + top.red() * topWeight255) / 255,
        (base.green() * baseWeight255 + top.green() * topWeight255) / 255,
        (base.blue() * baseWeight255 + top.blue() * topWeight255) / 255);
}

static inline int hueCircularDiff(int h1, int h2) {
    const int diff = std::abs(h1 - h2);
    return (diff > 180) ? (360 - diff) : diff;
}

static inline bool isMetalFast(
    int r,
    int g,
    int b,
    int finishMode, // 0: ENIG, 1: HASL, 2: OSP
    int goldThresh,
    int ospHue,
    int saturationThresh = 50,
    int valueThresh = 70) {

    const int maxC = qMax(r, qMax(g, b));
    if (finishMode == 1) {
        // 喷锡：先用精确 RGB 亮度与消色差快速剪枝，边界像素复用 QColor HSV 确保阈值与 Qt 完全一致
        if (maxC <= goldThresh) return false;
        const int minC = qMin(r, qMin(g, b));
        if (maxC == minC) return true;
        const QColor col(r, g, b);
        const bool isSilverHue = (col.saturation() < 40 || (col.hue() > 160 && col.hue() < 260));
        return isSilverHue && (col.value() > goldThresh);
    }

    // 沉金 / OSP：精确 RGB 亮度与消色差快速剪枝，其余调用 QColor HSV 确保边界色相/饱和度完全一致
    if (maxC <= valueThresh) return false;
    const int minC = qMin(r, qMin(g, b));
    const int delta = maxC - minC;
    if (delta == 0) return false;
    // 保守下界剪枝（确保不会漏掉任何满足 QColor::saturation() > saturationThresh 的像素）
    if ((delta * 255 + maxC) <= saturationThresh * maxC) return false;

    const QColor col(r, g, b);
    if (col.saturation() <= saturationThresh || col.value() <= valueThresh) return false;
    const int h = col.hue();
    if (h < 0) return false;
    const int targetHue = (finishMode == 2) ? ospHue : goldThresh;
    return hueCircularDiff(h, targetHue) < 25;
}

// 预计算相似度阈值 [0..100] 对应的最大 RGB 欧氏距离平方，消除像素循环内的 sqrt
static const int* similarityMaxDistSqTable() {
    static int table[101];
    static bool initialized = false;
    if (!initialized) {
        const double maxDist = std::sqrt(3.0 * 255.0 * 255.0);
        table[0] = std::numeric_limits<int>::max();
        for (int sim = 1; sim <= 100; ++sim) {
            // round((1 - d/maxDist)*100) >= sim  <=>  (1 - d/maxDist)*100 >= sim - 0.5
            const double limitDist = maxDist * (1.0 - (sim - 0.5) / 100.0);
            table[sim] = (limitDist <= 0.0) ? 0 : static_cast<int>(std::floor(limitDist * limitDist));
        }
        initialized = true;
    }
    return table;
}
}


ImageProcessor::ImageProcessor() {
}

ImageProcessor::~ImageProcessor() {
}

void ImageProcessor::clearCache() {
    m_cachedSourceKey = 0;
    m_cachedRegionRevision = 0;
    m_cachedCopper = QImage();
    m_cachedMask = QImage();
    m_cachedSilk = QImage();
    m_cachedBottom = QImage();
    m_cachedCompositeBase = QImage();
}

QColor ImageProcessor::getSolderMaskColor(const QString& colorName) {
    // 阻焊颜色可自定义（Option -> 颜色设置），这里保留各自的默认 alpha（阻焊半透明合成语义）
    if (colorName == "蓝色") return QColor(s_customMaskBlue.red(),  s_customMaskBlue.green(),  s_customMaskBlue.blue(),  200);
    if (colorName == "红色") return QColor(s_customMaskRed.red(),   s_customMaskRed.green(),   s_customMaskRed.blue(),   200);
    if (colorName == "黑色") return QColor(s_customMaskBlack.red(), s_customMaskBlack.green(), s_customMaskBlack.blue(), 245);
    if (colorName == "绿色") return QColor(s_customMaskGreen.red(), s_customMaskGreen.green(), s_customMaskGreen.blue(), 200);
    if (colorName == "黄色") return QColor(s_customMaskYellow.red(), s_customMaskYellow.green(), s_customMaskYellow.blue(), 200);
    if (colorName == "紫色") return QColor(s_customMaskPurple.red(), s_customMaskPurple.green(), s_customMaskPurple.blue(), 200);
    return QColor(s_customMaskWhite.red(), s_customMaskWhite.green(), s_customMaskWhite.blue(), 220); // 白色
}

QColor ImageProcessor::getSilkColor(const QString& maskColorName) {
    // 白色阻焊板配黑色丝印（深灰，避免死黑）；其余颜色配白色丝印
    if (maskColorName == "白色") return QColor(20, 20, 20);
    return Qt::white;
}

// 自定义色值默认值：沉金 / OSP(#F0AA93) / 喷锡 / 裸露基材 + 阻焊层七色
QColor ImageProcessor::s_customEnig = QColor(240, 217, 140);
QColor ImageProcessor::s_customOsp = QColor(240, 170, 147);
QColor ImageProcessor::s_customHasl = QColor(200, 200, 215);
QColor ImageProcessor::s_customBare = QColor(153, 187, 119);
QColor ImageProcessor::s_customMaskBlue  = QColor(0, 50, 150);
QColor ImageProcessor::s_customMaskBlack = QColor(10, 10, 10);
QColor ImageProcessor::s_customMaskRed   = QColor(150, 0, 0);
QColor ImageProcessor::s_customMaskGreen = QColor(0, 100, 50);
QColor ImageProcessor::s_customMaskWhite = QColor(240, 240, 240);
QColor ImageProcessor::s_customMaskYellow  = QColor(192, 167, 13);   // #C0A70D
QColor ImageProcessor::s_customMaskPurple = QColor(26, 0, 31);       // #1A001F

QColor ImageProcessor::getCustomEnigColor()          { return s_customEnig; }
QColor ImageProcessor::getCustomOspColor()           { return s_customOsp; }
QColor ImageProcessor::getCustomHaslColor()          { return s_customHasl; }
QColor ImageProcessor::getCustomBareSubstrateColor() { return s_customBare; }
QColor ImageProcessor::getCustomMaskBlueColor()      { return s_customMaskBlue; }
QColor ImageProcessor::getCustomMaskBlackColor()     { return s_customMaskBlack; }
QColor ImageProcessor::getCustomMaskRedColor()       { return s_customMaskRed; }
QColor ImageProcessor::getCustomMaskGreenColor()     { return s_customMaskGreen; }
QColor ImageProcessor::getCustomMaskWhiteColor()     { return s_customMaskWhite; }
QColor ImageProcessor::getCustomMaskYellowColor()    { return s_customMaskYellow; }
QColor ImageProcessor::getCustomMaskPurpleColor()    { return s_customMaskPurple; }
void ImageProcessor::setCustomEnigColor(const QColor& c)          { if (c.isValid()) s_customEnig = c; }
void ImageProcessor::setCustomOspColor(const QColor& c)           { if (c.isValid()) s_customOsp = c; }
void ImageProcessor::setCustomHaslColor(const QColor& c)          { if (c.isValid()) s_customHasl = c; }
void ImageProcessor::setCustomBareSubstrateColor(const QColor& c) { if (c.isValid()) s_customBare = c; }
void ImageProcessor::setCustomMaskBlueColor(const QColor& c)      { if (c.isValid()) s_customMaskBlue = c; }
void ImageProcessor::setCustomMaskBlackColor(const QColor& c)     { if (c.isValid()) s_customMaskBlack = c; }
void ImageProcessor::setCustomMaskRedColor(const QColor& c)       { if (c.isValid()) s_customMaskRed = c; }
void ImageProcessor::setCustomMaskGreenColor(const QColor& c)     { if (c.isValid()) s_customMaskGreen = c; }
void ImageProcessor::setCustomMaskWhiteColor(const QColor& c)     { if (c.isValid()) s_customMaskWhite = c; }
void ImageProcessor::setCustomMaskYellowColor(const QColor& c)    { if (c.isValid()) s_customMaskYellow = c; }
void ImageProcessor::setCustomMaskPurpleColor(const QColor& c)    { if (c.isValid()) s_customMaskPurple = c; }

QColor ImageProcessor::getMetalRenderColor(const QString& finishType) {
    if (finishType.contains("喷锡")) return getCustomHaslColor();
    if (finishType.contains("OSP")) return getCustomOspColor();
    return getCustomEnigColor();
}

QColor ImageProcessor::getBareSubstrateColor() {
    return getCustomBareSubstrateColor();
}

bool ImageProcessor::isMetal(
    const QColor& col,
    const QString& finishType,
    int goldThresh,
    int saturationThresh,
    int valueThresh) {

    const int finishMode = finishType.contains("喷锡") ? 1 : (finishType.contains("OSP") ? 2 : 0);
    const int ospHue = qMax(0, getCustomOspColor().hue());
    return isMetalFast(col.red(), col.green(), col.blue(), finishMode, goldThresh, ospHue, saturationThresh, valueThresh);
}

bool ImageProcessor::isBaseCacheValid(
    const QImage& srcImage,
    int goldThresh,
    int silkThresh,
    int transThresh,
    int copperUnderMaskThresh,
    const QString& maskColorName,
    const QString& finishType,
    bool isWhiteMask,
    bool enableBareSubstrate,
    bool bareSubstrateUseGrayBinding,
    int bareSubstrateGrayMinPct,
    int bareSubstrateGrayMaxPct,
    int bareSubstrateColorSimilarityPct) const {

    return !srcImage.isNull()
        && !m_cachedCompositeBase.isNull()
        && srcImage.cacheKey() == m_cachedSourceKey
        && m_cachedMaskColor == getSolderMaskColor(maskColorName)
        && m_cachedMetalColor == getMetalRenderColor(finishType)
        && m_cachedBareColor == getBareSubstrateColor()
        && goldThresh == m_cachedGoldThresh
        && silkThresh == m_cachedSilkThresh
        && transThresh == m_cachedTransThresh
        && copperUnderMaskThresh == m_cachedCopperUnderMaskThresh
        && maskColorName == m_cachedMaskColorName
        && finishType == m_cachedFinishType
        && isWhiteMask == m_cachedIsWhiteMask
        && enableBareSubstrate == m_cachedEnableBareSubstrate
        && bareSubstrateUseGrayBinding == m_cachedBareSubstrateUseGrayBinding
        && bareSubstrateGrayMinPct == m_cachedBareSubstrateGrayMinPct
        && bareSubstrateGrayMaxPct == m_cachedBareSubstrateGrayMaxPct
        && bareSubstrateColorSimilarityPct == m_cachedBareSubstrateColorSimilarityPct;
}

void ImageProcessor::storeBaseCache(
    const QImage& srcImage,
    int goldThresh,
    int silkThresh,
    int transThresh,
    int copperUnderMaskThresh,
    const QString& maskColorName,
    const QString& finishType,
    bool isWhiteMask,
    bool enableBareSubstrate,
    bool bareSubstrateUseGrayBinding,
    int bareSubstrateGrayMinPct,
    int bareSubstrateGrayMaxPct,
    int bareSubstrateColorSimilarityPct,
    const QImage& outCopper,
    const QImage& outMask,
    const QImage& outSilk,
    const QImage& outBottom,
    const QImage& outCompositeBase) {

    m_cachedSourceKey = srcImage.cacheKey();
    m_cachedMaskColor = getSolderMaskColor(maskColorName);
    m_cachedMetalColor = getMetalRenderColor(finishType);
    m_cachedBareColor = getBareSubstrateColor();
    m_cachedGoldThresh = goldThresh;
    m_cachedSilkThresh = silkThresh;
    m_cachedTransThresh = transThresh;
    m_cachedCopperUnderMaskThresh = copperUnderMaskThresh;
    m_cachedMaskColorName = maskColorName;
    m_cachedFinishType = finishType;
    m_cachedIsWhiteMask = isWhiteMask;
    m_cachedEnableBareSubstrate = enableBareSubstrate;
    m_cachedBareSubstrateUseGrayBinding = bareSubstrateUseGrayBinding;
    m_cachedBareSubstrateGrayMinPct = bareSubstrateGrayMinPct;
    m_cachedBareSubstrateGrayMaxPct = bareSubstrateGrayMaxPct;
    m_cachedBareSubstrateColorSimilarityPct = bareSubstrateColorSimilarityPct;

    m_cachedCopper = outCopper;
    m_cachedMask = outMask;
    m_cachedSilk = outSilk;
    m_cachedBottom = outBottom;
    m_cachedCompositeBase = outCompositeBase;
}

void ImageProcessor::buildBaseLayers(
    const QImage& srcImage,
    int goldThresh,
    int silkThresh,
    int transThresh,
    int copperUnderMaskThresh,
    const QString& maskColorName,
    const QString& finishType,
    bool isWhiteMask,
    bool enableBareSubstrate,
    bool bareSubstrateUseGrayBinding,
    int bareSubstrateGrayMinPct,
    int bareSubstrateGrayMaxPct,
    int bareSubstrateColorSimilarityPct,
    QImage& outCopper,
    QImage& outMask,
    QImage& outSilk,
    QImage& outBottom,
    QImage& outCompositeBase,
    const Regions::RenderContext* regions) const {

    const QImage srcRgb = (srcImage.format() == QImage::Format_RGB32 || srcImage.format() == QImage::Format_ARGB32)
        ? srcImage
        : srcImage.convertToFormat(QImage::Format_RGB32);
    if (srcRgb.isNull() || srcRgb.width() <= 0 || srcRgb.height() <= 0) {
        outCopper = QImage();
        outMask = QImage();
        outSilk = QImage();
        outBottom = QImage();
        outCompositeBase = QImage();
        return;
    }

    const int w = srcRgb.width();
    const int h = srcRgb.height();

    const QColor maskColor = getSolderMaskColor(maskColorName);
    const QColor silkColor = getSilkColor(maskColorName);
    const QColor metalRenderColor = getMetalRenderColor(finishType);
    const QColor bareSubstrateColor = getBareSubstrateColor();

    const int grayMinPct = qBound(0, qMin(bareSubstrateGrayMinPct, bareSubstrateGrayMaxPct), 100);
    const int grayMaxPct = qBound(0, qMax(bareSubstrateGrayMinPct, bareSubstrateGrayMaxPct), 100);
    const int similarityThreshold = qBound(0, bareSubstrateColorSimilarityPct, 100);
    const int effectiveCopperThresh = qBound(0, copperUnderMaskThresh, 254);

    // 四个二值生产层改用 8-bit 灰度图（1 B/px），内存占用较 RGB32 降低 75%
    outCopper = QImage(w, h, QImage::Format_Grayscale8);
    outMask = QImage(w, h, QImage::Format_Grayscale8);
    outSilk = QImage(w, h, QImage::Format_Grayscale8);
    outBottom = QImage(w, h, QImage::Format_Grayscale8);
    outCompositeBase = QImage(w, h, QImage::Format_RGB32);
    if (outCopper.isNull() || outMask.isNull() || outSilk.isNull()
        || outBottom.isNull() || outCompositeBase.isNull()) {
        qWarning() << "ImageProcessor::buildBaseLayers failed to allocate output buffers for" << w << "x" << h;
        outCopper = QImage();
        outMask = QImage();
        outSilk = QImage();
        outBottom = QImage();
        outCompositeBase = QImage();
        return;
    }

    // 预计算全部常量色值与查表，避免在千万像素循环内构造 QColor 或调用浮点函数
    const int finishMode = finishType.contains("喷锡") ? 1 : (finishType.contains("OSP") ? 2 : 0);
    const int ospHue = qMax(0, getCustomOspColor().hue());
    const int bareR = bareSubstrateColor.red();
    const int bareG = bareSubstrateColor.green();
    const int bareB = bareSubstrateColor.blue();
    const int* simTable = similarityMaxDistSqTable();

    const QColor baseCol(40, 35, 25);
    const QRgb baseRgb = baseCol.rgb();
    const QRgb metalRgb = metalRenderColor.rgb();
    const QRgb bareRgb = bareSubstrateColor.rgb();
    const QRgb silkRgb = silkColor.rgb();
    const QRgb maskNoCopperRgb = isWhiteMask
        ? blendColor(baseCol, maskColor, 250).rgb()
        : blendColor(baseCol, maskColor, 205).rgb();
    const QRgb maskWithCopperRgb = isWhiteMask
        ? blendColor(baseCol, blendColor(maskColor, QColor(200, 200, 210), 60), 250).rgb()
        : blendColor(baseCol, maskColor.lighter(135), 170).rgb();

    const qint64 expectedPixels = static_cast<qint64>(w) * static_cast<qint64>(h);
    const quint32* ownerData = (regions && static_cast<qint64>(regions->owners.size()) >= expectedPixels)
        ? regions->owners.constData()
        : nullptr;

    for (int y = 0; y < h; ++y) {
        uchar* lineCopper = outCopper.scanLine(y);
        uchar* lineMask = outMask.scanLine(y);
        uchar* lineSilk = outSilk.scanLine(y);
        uchar* lineBottom = outBottom.scanLine(y);
        QRgb* lineComp = reinterpret_cast<QRgb*>(outCompositeBase.scanLine(y));
        const QRgb* lineSrc = reinterpret_cast<const QRgb*>(srcRgb.constScanLine(y));
        const quint32* ownerRow = ownerData ? (ownerData + static_cast<qint64>(y) * w) : nullptr;

        bool hasPreviousOwner = false;
        quint32 previousOwner = 0;
        const Regions::Parameters* local = nullptr;

        for (int x = 0; x < w; ++x) {
            if (ownerRow) {
                const quint32 owner = ownerRow[x];
                if (!hasPreviousOwner || owner != previousOwner) {
                    hasPreviousOwner = true;
                    previousOwner = owner;
                    auto it = regions->parameters.constFind(owner);
                    local = (it == regions->parameters.constEnd()) ? nullptr : &it.value();
                }
            }

            const int pixelGold = local ? (*local)[Regions::Gold] : goldThresh;
            const int pixelSilk = local ? (*local)[Regions::Silk] : silkThresh;
            const int pixelTrans = local ? (*local)[Regions::Trans] : transThresh;
            const int pixelCopper = local ? qBound(0, (*local)[Regions::Copper], 254) : effectiveCopperThresh;
            const int pixelBareMin = local ? qMin((*local)[Regions::BareMin], (*local)[Regions::BareMax]) : grayMinPct;
            const int pixelBareMax = local ? qMax((*local)[Regions::BareMin], (*local)[Regions::BareMax]) : grayMaxPct;
            const int pixelSimilarity = local ? qBound(0, (*local)[Regions::BareSimilarity], 100) : similarityThreshold;

            const QRgb px = lineSrc[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            const int gray = qGray(r, g, b);

            const bool isMetalPixel = isMetalFast(r, g, b, finishMode, pixelGold, ospHue);
            const bool silk = !isMetalPixel && (isWhiteMask
                ? (gray < (255 - pixelSilk))
                : (gray > pixelSilk));
            bool copperUnderMask = !isMetalPixel && !silk && (isWhiteMask
                ? (gray < pixelCopper)
                : (gray > pixelCopper));
            bool bareSubstratePixel = false;

            if (enableBareSubstrate && !isMetalPixel) {
                if (bareSubstrateUseGrayBinding) {
                    const int grayPct = (gray * 100 + 127) / 255;
                    bareSubstratePixel = (grayPct >= pixelBareMin && grayPct <= pixelBareMax);
                } else {
                    const int dr = r - bareR;
                    const int dg = g - bareG;
                    const int db = b - bareB;
                    bareSubstratePixel = ((dr * dr + dg * dg + db * db) <= simTable[pixelSimilarity]);
                }
            }

            if (bareSubstratePixel) {
                copperUnderMask = false;
            }

            const bool bottomOpen = (gray > pixelTrans);
            const bool maskOpen = isMetalPixel || (silk && !isWhiteMask) || bareSubstratePixel;

            lineCopper[x] = (isMetalPixel || copperUnderMask) ? 255 : 0;
            lineMask[x] = maskOpen ? 255 : 0;
            lineSilk[x] = (silk && !bareSubstratePixel) ? 255 : 0;
            lineBottom[x] = bottomOpen ? 255 : 0;

            QRgb pixelRes = baseRgb;
            if (isMetalPixel) {
                pixelRes = metalRgb;
            } else if (bareSubstratePixel) {
                pixelRes = bareRgb;
            } else if (silk) {
                pixelRes = silkRgb;
            } else if (!maskOpen) {
                pixelRes = copperUnderMask ? maskWithCopperRgb : maskNoCopperRgb;
            }

            lineComp[x] = pixelRes;
        }
    }
}

void ImageProcessor::renderLEDOverlay(
    QImage& composite,
    const QImage& bottomMask,
    const QVector<LEDStrip>& ledStrips,
    int ledRadVal) const {

    if (composite.isNull() || bottomMask.isNull() || ledStrips.isEmpty() || ledRadVal <= 0) {
        return;
    }

    const int w = composite.width();
    const int h = composite.height();
    if (bottomMask.width() != w || bottomMask.height() != h) {
        return;
    }

    const bool bottomGray8 = (bottomMask.format() == QImage::Format_Grayscale8);
    const float invRad = 1.0f / static_cast<float>(ledRadVal);

    for (int y = 0; y < h; ++y) {
        QRgb* lineComp = reinterpret_cast<QRgb*>(composite.scanLine(y));
        const uchar* lineBottomGray = bottomGray8 ? bottomMask.constScanLine(y) : nullptr;
        const QRgb* lineBottomRgb = bottomGray8 ? nullptr : reinterpret_cast<const QRgb*>(bottomMask.constScanLine(y));

        for (int x = 0; x < w; ++x) {
            const int bottomVal = bottomGray8 ? static_cast<int>(lineBottomGray[x]) : qGray(lineBottomRgb[x]);
            if (bottomVal < 128) {
                continue;
            }

            int rAcc = 0, gAcc = 0, bAcc = 0;

            for (const auto& s : ledStrips) {
                const int minX = qMin(s.start.x(), s.end.x()) - ledRadVal;
                const int maxX = qMax(s.start.x(), s.end.x()) + ledRadVal;
                const int minY = qMin(s.start.y(), s.end.y()) - ledRadVal;
                const int maxY = qMax(s.start.y(), s.end.y()) + ledRadVal;
                if (x < minX || x > maxX || y < minY || y > maxY) continue;

                const float sx = static_cast<float>(s.end.x() - s.start.x());
                const float sy = static_cast<float>(s.end.y() - s.start.y());
                const float l2 = sx * sx + sy * sy;
                float d = 0.0f;
                if (l2 == 0.0f) {
                    const float dx = static_cast<float>(x - s.end.x());
                    const float dy = static_cast<float>(y - s.end.y());
                    d = std::sqrt(dx * dx + dy * dy);
                } else {
                    const float px = static_cast<float>(x - s.start.x());
                    const float py = static_cast<float>(y - s.start.y());
                    const float t = qBound(0.0f, (px * sx + py * sy) / l2, 1.0f);
                    const float dx = px - t * sx;
                    const float dy = py - t * sy;
                    d = std::sqrt(dx * dx + dy * dy);
                }

                if (d < ledRadVal) {
                    const float factor = std::pow(1.0f - (d * invRad), 1.8f);
                    rAcc += static_cast<int>(s.color.red() * factor);
                    gAcc += static_cast<int>(s.color.green() * factor);
                    bAcc += static_cast<int>(s.color.blue() * factor);
                }
            }

            if (rAcc + gAcc + bAcc > 10) {
                lineComp[x] = qRgb(qMin(255, rAcc), qMin(255, gAcc), qMin(255, bAcc));
            }
        }
    }
}

void ImageProcessor::processImage(
    const QImage& srcImage,
    int goldThresh,
    int silkThresh,
    int transThresh,
    int copperUnderMaskThresh,
    int ledRadVal,
    const QString& maskColorName,
    const QString& finishType,
    bool isWhiteMask,
    bool enableBareSubstrate,
    bool bareSubstrateUseGrayBinding,
    int bareSubstrateGrayMinPct,
    int bareSubstrateGrayMaxPct,
    int bareSubstrateColorSimilarityPct,
    QImage& outCopper,
    QImage& outMask,
    QImage& outSilk,
    QImage& outBottom,
    QImage& outComposite,
    const QVector<LEDStrip>& ledStrips,
    bool renderLEDs,
    const Regions::RenderContext* regions) {
    if (srcImage.isNull()) {
        outCopper = QImage();
        outMask = QImage();
        outSilk = QImage();
        outBottom = QImage();
        outComposite = QImage();
        return;
    }

    const quint64 regionRevision = regions ? regions->revision : 0;
    if (m_cachedRegionRevision != regionRevision || !isBaseCacheValid(srcImage, goldThresh, silkThresh, transThresh, copperUnderMaskThresh, maskColorName, finishType, isWhiteMask,
                          enableBareSubstrate, bareSubstrateUseGrayBinding, bareSubstrateGrayMinPct, bareSubstrateGrayMaxPct, bareSubstrateColorSimilarityPct)) {
        // 缓存未命中时先释放旧缓存，避免新旧两份高像素层同时驻留内存
        clearCache();
        buildBaseLayers(
            srcImage,
            goldThresh,
            silkThresh,
            transThresh,
            copperUnderMaskThresh,
            maskColorName,
            finishType,
            isWhiteMask,
            enableBareSubstrate,
            bareSubstrateUseGrayBinding,
            bareSubstrateGrayMinPct,
            bareSubstrateGrayMaxPct,
            bareSubstrateColorSimilarityPct,
            outCopper,
            outMask,
            outSilk,
            outBottom,
            outComposite,
            regions);

        if (outComposite.isNull()) {
            return;
        }

        m_cachedRegionRevision = regionRevision;
        storeBaseCache(
            srcImage,
            goldThresh,
            silkThresh,
            transThresh,
            copperUnderMaskThresh,
            maskColorName,
            finishType,
            isWhiteMask,
            enableBareSubstrate,
            bareSubstrateUseGrayBinding,
            bareSubstrateGrayMinPct,
            bareSubstrateGrayMaxPct,
            bareSubstrateColorSimilarityPct,
            outCopper,
            outMask,
            outSilk,
            outBottom,
            outComposite);
    } else {
        outCopper = m_cachedCopper;
        outMask = m_cachedMask;
        outSilk = m_cachedSilk;
        outBottom = m_cachedBottom;
        outComposite = m_cachedCompositeBase;
    }

    if (renderLEDs) {
        renderLEDOverlay(outComposite, outBottom, ledStrips, ledRadVal);
    }
}
