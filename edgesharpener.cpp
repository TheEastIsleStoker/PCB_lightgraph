// Clean, modular implementation of EdgeSharpener that delegates Gaussian blur and DP simplify
#include "edgesharpener.h"
#include "gaussian_blur.h"
#include "dp_simplify.h"
#include <cmath>
#include <QDebug>
#include <QVector>
#include <algorithm>
#include <numeric>
#include <new>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPoint>

EdgeSharpener::EdgeSharpener() {}
EdgeSharpener::~EdgeSharpener() {}

void EdgeSharpener::clearCache() {
    m_cachedSourceKey = 0;
    m_cachedW = 0;
    m_cachedH = 0;
    m_cachedKernelSize = 0;
    m_cachedSigma = 0.0;
    m_gray.clear();
    m_gray.squeeze();
    m_edgeStrength.clear();
    m_edgeStrength.squeeze();
    m_integral.clear();
    m_integral.squeeze();
    m_cannyNms.clear();
    m_cannyNms.squeeze();
    m_laplacianCacheReady = false;
    m_integralCacheReady = false;
    m_cannyCacheReady = false;
}

bool EdgeSharpener::ensureGrayCache(
    const QImage& srcImage,
    bool enablePreFilter,
    int gaussianKernelSize,
    double gaussianSigma) {

    if (srcImage.isNull() || srcImage.width() <= 0 || srcImage.height() <= 0) {
        clearCache();
        return false;
    }

    const quint64 key = static_cast<quint64>(srcImage.cacheKey());
    const int w = srcImage.width();
    const int h = srcImage.height();
    const bool configChanged =
        key != m_cachedSourceKey
        || w != m_cachedW
        || h != m_cachedH
        || enablePreFilter != m_cachedPrefilterEnabled
        || (enablePreFilter && (gaussianKernelSize != m_cachedKernelSize || std::abs(gaussianSigma - m_cachedSigma) > 1e-6));

    if (!configChanged && !m_gray.isEmpty()) {
        return true;
    }

    // 释放旧派生缓存，降低重建期间的内存峰值
    clearCache();

    const qint64 totalPixels = static_cast<qint64>(w) * static_cast<qint64>(h);
    if (totalPixels <= 0 || totalPixels > 200000000LL) {
        return false;
    }

    try {
        if (enablePreFilter) {
            if (!applyGaussianBlurGray(srcImage, gaussianKernelSize, gaussianSigma, m_gray)) {
                clearCache();
                return false;
            }
        } else {
            const QImage src = (srcImage.format() == QImage::Format_RGB32
                                || srcImage.format() == QImage::Format_ARGB32
                                || srcImage.format() == QImage::Format_Grayscale8)
                ? srcImage
                : srcImage.convertToFormat(QImage::Format_RGB32);
            if (src.isNull()) return false;

            m_gray.resize(static_cast<int>(totalPixels));
            quint8* grayData = m_gray.data();
            if (src.format() == QImage::Format_Grayscale8) {
                for (int y = 0; y < h; ++y) {
                    const uchar* row = src.constScanLine(y);
                    std::copy(row, row + w, grayData + static_cast<qint64>(y) * w);
                }
            } else {
                for (int y = 0; y < h; ++y) {
                    const QRgb* row = reinterpret_cast<const QRgb*>(src.constScanLine(y));
                    quint8* out = grayData + static_cast<qint64>(y) * w;
                    for (int x = 0; x < w; ++x) {
                        out[x] = static_cast<quint8>(qGray(row[x]));
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        clearCache();
        return false;
    }

    m_cachedSourceKey = key;
    m_cachedW = w;
    m_cachedH = h;
    m_cachedPrefilterEnabled = enablePreFilter;
    m_cachedKernelSize = gaussianKernelSize;
    m_cachedSigma = gaussianSigma;
    return true;
}

bool EdgeSharpener::buildLaplacianCacheIfNeeded() {
    if (m_laplacianCacheReady) return true;
    if (m_cachedW <= 0 || m_cachedH <= 0 || m_gray.isEmpty()) return false;

    const int w = m_cachedW;
    const int h = m_cachedH;
    try {
        m_edgeStrength = QVector<quint16>(w * h, 0);
    } catch (const std::bad_alloc&) {
        m_edgeStrength.clear();
        return false;
    }

    const quint8* gray = m_gray.constData();
    quint16* edge = m_edgeStrength.data();
    for (int y = 1; y < h - 1; ++y) {
        const int row = y * w;
        const int up = (y - 1) * w;
        const int down = (y + 1) * w;
        for (int x = 1; x < w - 1; ++x) {
            const int center = static_cast<int>(gray[row + x]);
            const int val = std::abs(
                4 * center
                - static_cast<int>(gray[row + x - 1])
                - static_cast<int>(gray[row + x + 1])
                - static_cast<int>(gray[up + x])
                - static_cast<int>(gray[down + x]));
            edge[row + x] = static_cast<quint16>(val);
        }
    }

    m_laplacianCacheReady = true;
    return true;
}

bool EdgeSharpener::buildIntegralCacheIfNeeded() {
    if (m_integralCacheReady) return true;
    if (m_cachedW <= 0 || m_cachedH <= 0 || m_gray.isEmpty()) return false;

    const int w = m_cachedW;
    const int h = m_cachedH;
    const qint64 iw = static_cast<qint64>(w) + 1;
    const qint64 total = iw * (static_cast<qint64>(h) + 1);
    if (total <= 0 || total > 200000000LL) return false;

    try {
        m_integral = QVector<quint64>(static_cast<int>(total), 0ULL);
    } catch (const std::bad_alloc&) {
        m_integral.clear();
        return false;
    }

    const quint8* gray = m_gray.constData();
    quint64* integ = m_integral.data();
    for (int j = 1; j <= h; ++j) {
        const quint8* grayRow = gray + static_cast<qint64>(j - 1) * w;
        const quint64* aboveRow = integ + static_cast<qint64>(j - 1) * iw;
        quint64* curRow = integ + static_cast<qint64>(j) * iw;
        quint64 rowSum = 0;
        for (int i = 1; i <= w; ++i) {
            rowSum += static_cast<quint64>(grayRow[i - 1]);
            curRow[i] = aboveRow[i] + rowSum;
        }
    }

    m_integralCacheReady = true;
    return true;
}

bool EdgeSharpener::buildCannyCacheIfNeeded() {
    if (m_cannyCacheReady) return true;
    if (m_cachedW <= 2 || m_cachedH <= 2 || m_gray.isEmpty()) return false;

    const int w = m_cachedW;
    const int h = m_cachedH;

    try {
        // 仅在构建 NMS 期间临时分配 Sobel 缓冲，构建完成后立即释放，省去 5 B/px 常驻内存
        QVector<quint16> sobelMagnitude(w * h, 0);
        QVector<uchar> sobelDirection(w * h, 0);
        m_cannyNms = QVector<quint16>(w * h, 0);

        const quint8* gray = m_gray.constData();
        quint16* magData = sobelMagnitude.data();
        uchar* dirData = sobelDirection.data();
        quint16* nmsData = m_cannyNms.data();

        for (int y = 1; y < h - 1; ++y) {
            const int up = (y - 1) * w;
            const int row = y * w;
            const int down = (y + 1) * w;
            for (int x = 1; x < w - 1; ++x) {
                const int a = gray[up + x - 1];
                const int b = gray[up + x];
                const int c = gray[up + x + 1];
                const int d = gray[row + x - 1];
                const int f = gray[row + x + 1];
                const int g = gray[down + x - 1];
                const int hVal = gray[down + x];
                const int i = gray[down + x + 1];

                const int gx = -a + c - 2 * d + 2 * f - g + i;
                const int gy = a + 2 * b + c - g - 2 * hVal - i;
                const int magSq = gx * gx + gy * gy;
                magData[row + x] = (magSq > 0)
                    ? static_cast<quint16>(std::sqrt(static_cast<float>(magSq)))
                    : 0;

                // 用整数斜率比较替代 atan2：tan(22.5°)≈0.4142, tan(67.5°)≈2.4142
                const int ax = std::abs(gx);
                const int ay = std::abs(gy);
                uchar dir = 0;
                if (ay * 1000 < ax * 414) {
                    dir = 0;
                } else if (ay * 1000 >= ax * 2414) {
                    dir = 90;
                } else if ((gx >= 0 && gy >= 0) || (gx <= 0 && gy <= 0)) {
                    dir = 45;
                } else {
                    dir = 135;
                }
                dirData[row + x] = dir;
            }
        }

        for (int y = 1; y < h - 1; ++y) {
            const int up = (y - 1) * w;
            const int row = y * w;
            const int down = (y + 1) * w;
            for (int x = 1; x < w - 1; ++x) {
                const int idx = row + x;
                const quint16 mag = magData[idx];
                if (mag == 0) continue;
                quint16 m1 = 0;
                quint16 m2 = 0;
                switch (dirData[idx]) {
                case 0:
                    m1 = magData[idx - 1];
                    m2 = magData[idx + 1];
                    break;
                case 45:
                    m1 = magData[up + x + 1];
                    m2 = magData[down + x - 1];
                    break;
                case 90:
                    m1 = magData[up + x];
                    m2 = magData[down + x];
                    break;
                default:
                    m1 = magData[up + x - 1];
                    m2 = magData[down + x + 1];
                    break;
                }
                nmsData[idx] = (mag >= m1 && mag >= m2) ? mag : 0;
            }
        }
    } catch (const std::bad_alloc&) {
        m_cannyNms.clear();
        m_cannyCacheReady = false;
        return false;
    }

    m_cannyCacheReady = true;
    return true;
}

int EdgeSharpener::averageGrayInBox(int x0, int y0, int x1, int y1) {
    if (m_cachedW <= 0 || m_cachedH <= 0) return 128;
    if (!buildIntegralCacheIfNeeded()) return 128;
    x0 = std::max(0, std::min(x0, m_cachedW - 1));
    x1 = std::max(0, std::min(x1, m_cachedW - 1));
    y0 = std::max(0, std::min(y0, m_cachedH - 1));
    y1 = std::max(0, std::min(y1, m_cachedH - 1));
    if (x1 < x0 || y1 < y0) return 128;
    const qint64 iw = static_cast<qint64>(m_cachedW) + 1;
    const quint64 A = m_integral[static_cast<int>(y0 * iw + x0)];
    const quint64 B = m_integral[static_cast<int>(y0 * iw + (x1 + 1))];
    const quint64 C = m_integral[static_cast<int>((y1 + 1) * iw + x0)];
    const quint64 D = m_integral[static_cast<int>((y1 + 1) * iw + (x1 + 1))];
    const quint64 sum = D + A - B - C;
    const quint64 cnt = static_cast<quint64>(x1 - x0 + 1) * static_cast<quint64>(y1 - y0 + 1);
    if (cnt == 0) return 128;
    return static_cast<int>(sum / cnt);
}

int EdgeSharpener::calculateEdgeStrength(const QImage& img, int x, int y) {
    const int w = img.width();
    const int h = img.height();
    if (x <= 0 || x >= w - 1 || y <= 0 || y >= h - 1) return 0;
    const int center = qGray(img.pixel(x, y));
    return std::abs(
        4 * center - qGray(img.pixel(x - 1, y))
                   - qGray(img.pixel(x + 1, y))
                   - qGray(img.pixel(x, y - 1))
                   - qGray(img.pixel(x, y + 1)));
}

QImage EdgeSharpener::buildLaplacianMask(int edgeThreshMin, int edgeThreshMax) {
    if (!buildLaplacianCacheIfNeeded()) return QImage();
    const int w = m_cachedW;
    const int h = m_cachedH;
    QImage edgeMask(w, h, QImage::Format_Grayscale8);
    if (edgeMask.isNull()) return QImage();
    edgeMask.fill(0);

    const quint16* edge = m_edgeStrength.constData();
    for (int y = 1; y < h - 1; ++y) {
        uchar* line = edgeMask.scanLine(y);
        const int row = y * w;
        for (int x = 1; x < w - 1; ++x) {
            const int ev = static_cast<int>(edge[row + x]);
            if (ev > edgeThreshMin && ev < edgeThreshMax) line[x] = 255;
        }
    }
    return edgeMask;
}

QImage EdgeSharpener::buildCannyMask(int edgeThreshMin, int edgeThreshMax) {
    if (!buildCannyCacheIfNeeded()) return QImage();
    const int w = m_cachedW;
    const int h = m_cachedH;

    int low = qBound(0, edgeThreshMin, 4096);
    int high = qBound(0, edgeThreshMax, 4096);
    if (low > high) std::swap(low, high);
    // 防止 low==0 时把零梯度平坦区全图洪泛成边缘（导致超大栈与卡死/OOM）
    const int effectiveLow = qMax(1, low);
    const int effectiveHigh = qMax(1, high);

    QImage edgeMask(w, h, QImage::Format_Grayscale8);
    if (edgeMask.isNull()) return QImage();
    edgeMask.fill(0);

    try {
        QVector<uchar> visited(w * h, 0);
        QVector<int> stack;
        stack.reserve(4096);

        const quint16* nms = m_cannyNms.constData();
        uchar* visitedData = visited.data();
        uchar* maskBits = edgeMask.bits();
        const int bpl = edgeMask.bytesPerLine();

        for (int y = 1; y < h - 1; ++y) {
            const int row = y * w;
            for (int x = 1; x < w - 1; ++x) {
                const int idx = row + x;
                if (visitedData[idx] || static_cast<int>(nms[idx]) < effectiveHigh) continue;

                stack.clear();
                stack.append(idx);
                visitedData[idx] = 1;

                while (!stack.isEmpty()) {
                    const int cur = stack.takeLast();
                    const int px = cur % w;
                    const int py = cur / w;
                    maskBits[py * bpl + px] = 255;

                    for (int dy = -1; dy <= 1; ++dy) {
                        const int ny = py + dy;
                        if (ny <= 0 || ny >= h - 1) continue;
                        const int nrow = ny * w;
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const int nx = px + dx;
                            if (nx <= 0 || nx >= w - 1) continue;
                            const int nidx = nrow + nx;
                            if (!visitedData[nidx] && static_cast<int>(nms[nidx]) >= effectiveLow) {
                                visitedData[nidx] = 1;
                                stack.append(nidx);
                            }
                        }
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        return QImage();
    }

    return edgeMask;
}

QColor EdgeSharpener::determineEdgeColor(const QImage& srcImage, int x, int y, int autoInvertRange) {
    const int w = srcImage.width();
    const int h = srcImage.height();
    if (autoInvertRange == -1) return QColor(0, 0, 0);
    if (autoInvertRange == 0) return QColor(255, 255, 255);
    long long sumGray = 0;
    int count = 0;
    for (int dy = -autoInvertRange; dy <= autoInvertRange; ++dy) {
        const int ny = y + dy;
        if (ny < 0 || ny >= h) continue;
        for (int dx = -autoInvertRange; dx <= autoInvertRange; ++dx) {
            const int nx = x + dx;
            if (nx >= 0 && nx < w) {
                sumGray += qGray(srcImage.pixel(nx, ny));
                ++count;
            }
        }
    }
    const int avg = (count > 0) ? static_cast<int>(sumGray / count) : 128;
    return (avg > 128) ? QColor(0, 0, 0) : QColor(255, 255, 255);
}

QImage EdgeSharpener::processEdgeSharpening(const QImage& srcImage,
    int edgeThreshMin, int edgeThreshMax, int autoInvertRange,
    bool useMetal, const QColor& metalColor,
    bool enablePreFilter, int gaussianKernelSize, double gaussianSigma,
    bool enableDouglasPeucker, double dpTolerance, int dpLineWidth) {

    return processEdgeOperation(
        srcImage,
        OperationMode::EdgeEnhance,
        edgeThreshMin,
        edgeThreshMax,
        autoInvertRange,
        useMetal,
        metalColor,
        enablePreFilter,
        gaussianKernelSize,
        gaussianSigma,
        enableDouglasPeucker,
        dpTolerance,
        dpLineWidth);
}

QImage EdgeSharpener::processEdgeOperation(const QImage& srcImage,
    OperationMode mode,
    int edgeThreshMin, int edgeThreshMax, int autoInvertRange,
    bool useMetal, const QColor& metalColor,
    bool enablePreFilter, int gaussianKernelSize, double gaussianSigma,
    bool enableDouglasPeucker, double dpTolerance, int dpLineWidth) {

    if (srcImage.isNull()) return QImage();
    if (!ensureGrayCache(srcImage, enablePreFilter, gaussianKernelSize, gaussianSigma)) return QImage();

    const int w = m_cachedW;
    const int h = m_cachedH;
    QImage result = srcImage.convertToFormat(QImage::Format_ARGB32);
    if (result.isNull()) return QImage();

    QImage edgeMask = (mode == OperationMode::StrokeCanny)
        ? buildCannyMask(edgeThreshMin, edgeThreshMax)
        : buildLaplacianMask(edgeThreshMin, edgeThreshMax);
    if (edgeMask.isNull()) return result;

    if (enableDouglasPeucker) {
        try {
            const auto components = extractConnectedComponents(edgeMask);
            QPainter painter(&result);
            painter.setRenderHint(QPainter::Antialiasing, true);
            for (const auto& comp : components) {
                QVector<QPoint> simplified;
                douglasPeuckerSimplify(comp, dpTolerance, simplified);
                if (simplified.size() >= 2) {
                    QColor edgeColor;
                    if (useMetal) edgeColor = metalColor.isValid() ? metalColor : QColor(218, 165, 32);
                    else edgeColor = determineEdgeColor(srcImage, comp.first().x(), comp.first().y(), autoInvertRange);
                    QPen pen(edgeColor);
                    pen.setWidth(qMax(1, dpLineWidth));
                    painter.setPen(pen);
                    QVector<QPointF> fp;
                    fp.reserve(simplified.size());
                    for (const auto& p : simplified) fp.append(QPointF(p));
                    painter.drawPolyline(fp.constData(), fp.size());
                }
            }
            painter.end();
            return result;
        } catch (const std::bad_alloc&) {
            return QImage();
        }
    }

    if (!useMetal && autoInvertRange > 0 && !buildIntegralCacheIfNeeded()) {
        return QImage();
    }

    const QRgb metalRgb = (metalColor.isValid() ? metalColor : QColor(218, 165, 32)).rgb();
    const QRgb blackRgb = qRgb(0, 0, 0);
    const QRgb whiteRgb = qRgb(255, 255, 255);

    for (int y = 1; y < h - 1; ++y) {
        const uchar* em = edgeMask.constScanLine(y);
        QRgb* resLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 1; x < w - 1; ++x) {
            if (!em[x]) continue;
            if (useMetal) {
                resLine[x] = metalRgb;
            } else if (autoInvertRange == -1) {
                resLine[x] = blackRgb;
            } else if (autoInvertRange == 0) {
                resLine[x] = whiteRgb;
            } else {
                const int r = autoInvertRange;
                const int avg = averageGrayInBox(x - r, y - r, x + r, y + r);
                resLine[x] = (avg > 128) ? blackRgb : whiteRgb;
            }
        }
    }
    return result;
}

QImage EdgeSharpener::buildEdgeMaskForImage(const QImage& srcImage, OperationMode mode, int edgeThreshMin, int edgeThreshMax, bool enablePreFilter, int gaussianKernelSize, double gaussianSigma) {
    if (srcImage.isNull()) return QImage();
    if (!ensureGrayCache(srcImage, enablePreFilter, gaussianKernelSize, gaussianSigma)) return QImage();
    if (mode == OperationMode::StrokeCanny) return buildCannyMask(edgeThreshMin, edgeThreshMax);
    return buildLaplacianMask(edgeThreshMin, edgeThreshMax);
}
