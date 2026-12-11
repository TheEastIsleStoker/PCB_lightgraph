#include "edgesharpener.h"
#include "dp_simplify.h"
#include "gaussian_blur.h"
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

namespace {
constexpr int MaxPixels = 200000000;
constexpr quint32 RgbMask = 0x00ffffffu;
constexpr quint64 Lanes = 1ull | (1ull << 21) | (1ull << 42);
using EdgeRgb::pack;

QImage rgbView(const QImage& image) {
    return image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32
        ? image : image.convertToFormat(QImage::Format_RGB32);
}

const QRgb* rgbRow(const QImage& image, int y) {
    return reinterpret_cast<const QRgb*>(image.constScanLine(y));
}

// Subtract packed channels with an independent bias in every lane.
constexpr int GradientBias = 1024;
constexpr quint64 GradientBiases = (1ull | (1ull << 16) | (1ull << 32)) * GradientBias;
constexpr int GradientMask = 2047;

// Keep the native B and R positions and move G into its own 16-bit lane.
quint64 gradientLanes(QRgb p) {
    return (p & 0xff00ffu) | (quint64(p & 0xff00u) << 24);
}

QVector<quint8> laplacian(const QImage& src, bool filter, int kernel, double sigma) {
    const int w = src.width(), h = src.height();
    QVector<quint8> strength(w * h);
    EdgeRgb::GaussianRows rows(src, filter, kernel, sigma);
    const QRgb* center = rows.row(0);
    const QRgb* above = center;
    quint8* out = strength.data();
    for (int y = 0; y < h; ++y, out += w) {
        const QRgb* below = y + 1 < h ? rows.row(y + 1) : center;
        for (int x = 0; x < w; ++x) {
            const QRgb c = center[x], l = center[qMax(0, x - 1)], r = center[qMin(w - 1, x + 1)];
            const QRgb a = above[x], b = below[x];
            if (!(((c ^ l) | (c ^ r) | (c ^ a) | (c ^ b)) & RgbMask)) {
                out[x] = 0;
                continue;
            }
            const quint64 v = GradientBiases + 4 * gradientLanes(c)
                - gradientLanes(l) - gradientLanes(r) - gradientLanes(a) - gradientLanes(b);
            const int blue = std::abs(int(v & GradientMask) - GradientBias);
            const int green = std::abs(int(v >> 32) - GradientBias);
            const int red = std::abs(int((v >> 16) & GradientMask) - GradientBias);
            out[x] = quint8(qMax(blue, qMax(green, red)) / 4);
        }
        above = center;
        center = below;
    }
    return strength;
}

// Direction is kept in the high byte of each of three rolling Sobel rows.
enum Direction { Horizontal, DiagonalDown, Vertical, DiagonalUp };

void sobelRow(const QRgb* a, const QRgb* c, const QRgb* b, int w, quint16* out) {
    out[0] = out[w - 1] = 0;
    for (int x = 1; x < w - 1; ++x) {
        const QRgb tl = a[x - 1], tc = a[x], tr = a[x + 1];
        const QRgb ml = c[x - 1], mr = c[x + 1];
        const QRgb bl = b[x - 1], bc = b[x], br = b[x + 1];
        if (!(((tl ^ tc) | (tr ^ tc) | (ml ^ tc) | (mr ^ tc) | (bl ^ tc) | (bc ^ tc) | (br ^ tc)) & RgbMask)) {
            out[x] = 0;
            continue;
        }
        const quint64 topLeft = gradientLanes(tl), topRight = gradientLanes(tr);
        const quint64 bottomLeft = gradientLanes(bl), bottomRight = gradientLanes(br);
        const quint64 gx = GradientBiases + topRight + 2 * gradientLanes(mr) + bottomRight
            - topLeft - 2 * gradientLanes(ml) - bottomLeft;
        const quint64 gy = GradientBiases + bottomLeft + 2 * gradientLanes(bc) + bottomRight
            - topLeft - 2 * gradientLanes(tc) - topRight;
        const int rx = int((gx >> 16) & GradientMask) - GradientBias;
        const int ry = int((gy >> 16) & GradientMask) - GradientBias;
        const int bx = int(gx & GradientMask) - GradientBias, by = int(gy & GradientMask) - GradientBias;
        const int greenX = int(gx >> 32) - GradientBias, greenY = int(gy >> 32) - GradientBias;
        const int redSq = rx * rx + ry * ry, blueSq = bx * bx + by * by;
        const int greenSq = greenX * greenX + greenY * greenY;
        const int otherSq = qMax(greenSq, blueSq);
        const int strongest = qMax(redSq, otherSq);
        // Channel wins are unpredictable on textured images. Select both axes
        // with the same masks, preferring R, then G, then B for equal strengths.
        const int red = -int(redSq >= otherSq);
        const int green = -int(greenSq >= blueSq) & ~red;
        const int blue = ~(red | green);
        const int dx = (rx & red) | (greenX & green) | (bx & blue);
        const int dy = (ry & red) | (greenY & green) | (by & blue);
        const int ax = std::abs(dx), ay = std::abs(dy) * 1000;
        const int diagonal = (dx < 0) == (dy < 0) ? DiagonalDown : DiagonalUp;
        const int vertical = int(ay >= ax * 2414);
        const int dir = (int(ay >= ax * 414) - vertical) * diagonal + vertical * Vertical;
        const int mag = qMin(255, int(std::sqrt(float(strongest)) * 0.25f + 0.5f));
        out[x] = quint16(mag | (dir << 8));
    }
}

QVector<quint8> cannyNms(const QImage& src, bool filter, int kernel, double sigma) {
    const int w = src.width(), h = src.height();
    QVector<quint8> nms(w * h, 0);
    if (w < 3 || h < 3) return nms;

    EdgeRgb::GaussianRows rows(src, filter, kernel, sigma);
    QVector<quint16> sobel(w * 3, 0);
    quint16* prev = sobel.data();
    quint16* curr = prev + w;
    quint16* next = curr + w;
    const QRgb* above = rows.row(0);
    const QRgb* center = rows.row(1);
    const QRgb* below = rows.row(2);
    sobelRow(above, center, below, w, curr);
    quint8* out = nms.data() + w;
    for (int y = 1; y < h - 1; ++y, out += w) {
        if (y + 2 < h) {
            const QRgb* after = rows.row(y + 2);
            sobelRow(center, below, after, w, next);
            center = below;
            below = after;
        } else {
            std::fill_n(next, w, 0);
        }
        const quint16* first[] = {curr, prev, prev, prev};
        const quint16* second[] = {curr, next, next, next};
        constexpr int offset[] = {-1, -1, 0, 1};
        for (int x = 1; x < w - 1; ++x) {
            const int mag = curr[x] & 255;
            if (!mag) continue;
            const int dir = curr[x] >> 8;
            const bool largerOnFirst = mag > (first[dir][x + offset[dir]] & 255);
            const bool notSmallerOnSecond = mag >= (second[dir][x - offset[dir]] & 255);
            out[x] = quint8(mag * (largerOnFirst & notSmallerOnSecond));
        }
        std::swap(prev, curr);
        std::swap(curr, next);
    }
    return nms;
}

QVector<quint8> darkValleys(const QImage& src) {
    constexpr int Radius = 8;
    constexpr int Diameter = 2 * Radius + 1;
    constexpr int Area = Diameter * Diameter;
    constexpr int Bias = 1 << 20;
    constexpr quint64 Biases = Lanes * Bias;
    constexpr quint64 LaneMask = (1ull << 21) - 1;
    const int w = src.width(), h = src.height();
    QVector<quint64> columns(w);
    quint64* col = columns.data();
    const QRgb* first = rgbRow(src, 0);
    for (int x = 0; x < w; ++x) col[x] = (Radius + 1) * pack(first[x]);
    for (int y = 1; y <= Radius; ++y) {
        const QRgb* row = rgbRow(src, qMin(y, h - 1));
        for (int x = 0; x < w; ++x) col[x] += pack(row[x]);
    }

    QVector<quint8> strength(w * h);
    quint8* out = strength.data();
    for (int y = 0; y < h; ++y, out += w) {
        const QRgb* row = rgbRow(src, y);
        quint64 sum = (Radius + 1) * col[0];
        for (int x = 1; x <= Radius; ++x) sum += col[qMin(x, w - 1)];
        const auto pixel = [&](int x) -> quint8 {
            const quint64 diff = Biases + sum - Area * pack(row[x]);
            if (diff == Biases) return 0;
            const int peak = qMax(int(diff >> 42), qMax(int((diff >> 21) & LaneMask), int(diff & LaneMask)));
            // Do not round the background separately, so tiny valleys and flat regions stay stable.
            return quint8(qBound(0, (2 * (peak - Bias) + Area / 2) / Area, 255));
        };
        int x = 0;
        const int middle = qMax(0, w - Radius - 1);
        for (; x < qMin(Radius, middle); ++x) {
            out[x] = pixel(x);
            sum += col[x + Radius + 1] - col[0];
        }
        for (; x < middle; ++x) {
            out[x] = pixel(x);
            sum += col[x + Radius + 1] - col[x - Radius];
        }
        for (; x < w; ++x) {
            out[x] = pixel(x);
            sum += col[w - 1] - col[qMax(0, x - Radius)];
        }
        if (y + 1 < h) {
            const QRgb* add = rgbRow(src, qMin(h - 1, y + Radius + 1));
            const QRgb* sub = rgbRow(src, qMax(0, y - Radius));
            for (int i = 0; i < w; ++i) col[i] += pack(add[i]) - pack(sub[i]);
        }
    }
    return strength;
}

void thresholdMask(QImage& mask, const quint8* values, int low, int high) {
    const int w = mask.width(), h = mask.height();
    const auto stride = mask.bytesPerLine();
    uchar* bits = mask.bits();
    for (int y = 0; y < h; ++y) {
        uchar* row = bits + y * stride;
        const quint8* value = values + y * w;
        if (high == 255) {
            for (int x = 0; x < w; ++x) row[x] = value[x] >= low ? 255 : 0;
        } else {
            for (int x = 0; x < w; ++x) row[x] = value[x] >= low && value[x] <= high ? 255 : 0;
        }
        std::memset(row + w, 0, size_t(stride - w));
    }
}

struct Run {
    int y, begin, end; // exclusive end
};

// Traverse horizontal runs rather than enqueueing every pixel of a stroke.
// A run overlaps either adjacent row with a one-pixel margin (8-connectivity).
// The output doubles as the visited map, and the same traversal enforces both
// hysteresis and area before dilation can join independent components.
// Starting only from strong pixels avoids traversing components made entirely of weak pixels.
void filterComponents(QImage& mask, const quint8* values, int strongThreshold, int minimum) {
    const int w = mask.width(), h = mask.height();
    if (minimum > w * h) {
        mask.fill(0);
        return;
    }
    const auto stride = mask.bytesPerLine();
    uchar* bits = mask.bits();
    std::vector<Run> pending;
    const auto flood = [&](int x, int y, uchar from, uchar to) {
        int count = 0;
        const auto push = [&](uchar* row, int py, int px) {
            int begin = px, end = px + 1;
            while (begin > 0 && row[begin - 1] == from) --begin;
            while (end < w && row[end] == from) ++end;
            std::memset(row + begin, to, size_t(end - begin));
            count += end - begin;
            pending.push_back({py, begin, end});
            return end;
        };
        push(bits + y * stride, y, x);
        while (!pending.empty()) {
            const Run run = pending.back();
            pending.pop_back();
            const int first = qMax(0, run.begin - 1), last = qMin(w - 1, run.end);
            const auto visit = [&](int py) {
                uchar* row = bits + py * stride;
                for (int px = first; px <= last;) {
                    px = row[px] == from ? push(row, py, px) : px + 1;
                }
            };
            if (run.y > 0) visit(run.y - 1);
            if (run.y + 1 < h) visit(run.y + 1);
        }
        return count >= minimum;
    };
    for (int y = 0; y < h; ++y) {
        uchar* row = bits + y * stride;
        const quint8* response = values + y * w;
        for (int x = 0; x < w; ++x) {
            if (row[x] == 255 && (!strongThreshold || response[x] >= strongThreshold) && !flood(x, y, 255, 1)) {
                // Rejected components cannot touch any earlier accepted component.
                flood(x, y, 1, 0);
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        uchar* row = bits + y * stride;
        for (int x = 0; x < w; ++x) row[x] = row[x] == 1 ? 255 : 0;
    }
}

QImage dilate(const QImage& mask, int width) {
    QImage out(mask.size(), QImage::Format_Grayscale8);
    if (out.isNull()) return out;
    out.fill(0);
    // Row spans of centered disk footprints. Even widths are centered between pixels.
    static const int inset[][5] = {{0, 0}, {1, 0, 1}, {1, 0, 0, 1}, {2, 1, 0, 1, 2}};
    const int origin = (width - 1) / 2;
    const int w = mask.width(), h = mask.height();
    for (int y = 0; y < h; ++y) {
        const uchar* row = mask.constScanLine(y);
        uchar* targets[5] = {};
        for (int k = 0; k < width; ++k) {
            const int ny = y + k - origin;
            if (ny >= 0 && ny < h) targets[k] = out.scanLine(ny);
        }
        for (int x = 0; x < w; ++x) {
            if (!row[x]) continue;
            const int begin = x;
            while (x + 1 < w && row[x + 1]) ++x;
            for (int k = 0; k < width; ++k) {
                if (!targets[k]) continue;
                const int margin = inset[width - 2][k];
                const int first = qMax(0, begin + margin - origin);
                const int end = qMin(w, x + width - margin - origin);
                std::memset(targets[k] + first, 255, size_t(end - first));
            }
        }
    }
    return out;
}
}

void EdgeSharpener::clearCache() {
    m_cachedSourceKey = 0;
    m_laplacian = QVector<quint8>();
    m_cannyNms = QVector<quint8>();
    m_lineArt = QVector<quint8>();
    m_integral = QVector<quint64>();
}

bool EdgeSharpener::prepareCache(const QImage& srcImage, bool prefilter, int kernelSize, double sigma) {
    if (srcImage.isNull() || qint64(srcImage.width()) * srcImage.height() > MaxPixels) {
        clearCache();
        return false;
    }
    const qint64 key = srcImage.cacheKey();
    if (key != m_cachedSourceKey) {
        clearCache();
        m_cachedSourceKey = key;
    }
    if (prefilter != m_cachedPrefilterEnabled || (prefilter && (kernelSize != m_cachedKernelSize || sigma != m_cachedSigma))) {
        m_laplacian = QVector<quint8>();
        m_cannyNms = QVector<quint8>();
        m_cachedPrefilterEnabled = prefilter;
        m_cachedKernelSize = kernelSize;
        m_cachedSigma = sigma;
    }
    return true;
}

QImage EdgeSharpener::buildEdgeMaskForImage(const QImage& srcImage, OperationMode mode, int edgeThreshMin,
    int edgeThreshMax, bool enablePreFilter, int gaussianKernelSize, double gaussianSigma, int lineWidth, int minComponentPixels) {
    const int kernel = (qBound(3, gaussianKernelSize, 7) - 1) | 1;
    const double sigma = std::isfinite(gaussianSigma) ? qBound(0.1, gaussianSigma, 50.0) : 0.1;
    if (!prepareCache(srcImage, enablePreFilter, kernel, sigma)) return {};

    int low = qBound(0, edgeThreshMin, 255), high = qBound(0, edgeThreshMax, 255);
    if (low > high) std::swap(low, high);
    const bool hysteresis = mode != OperationMode::EdgeEnhance;
    if (hysteresis) {
        low = qMax(1, low);
        high = qMax(1, high);
    }
    try {
        QVector<quint8>& response = mode == OperationMode::StrokeCanny ? m_cannyNms
            : mode == OperationMode::LineArt ? m_lineArt : m_laplacian;
        if (response.isEmpty()) {
            const QImage source = rgbView(srcImage);
            if (source.isNull()) return {};
            switch (mode) {
            case OperationMode::StrokeCanny: response = cannyNms(source, enablePreFilter, kernel, sigma); break;
            case OperationMode::LineArt: response = darkValleys(source); break;
            case OperationMode::EdgeEnhance: response = laplacian(source, enablePreFilter, kernel, sigma); break;
            default: return {};
            }
        }
        QImage mask(srcImage.size(), QImage::Format_Grayscale8);
        if (mask.isNull()) return {};
        thresholdMask(mask, response.constData(), low, hysteresis ? 255 : high);
        if ((hysteresis && low < high) || minComponentPixels > 1)
            filterComponents(mask, response.constData(), hysteresis && low < high ? high : 0, minComponentPixels);
        return lineWidth > 1 ? dilate(mask, qMin(5, lineWidth)) : mask;
    } catch (const std::bad_alloc&) {
        return {};
    }
}

bool EdgeSharpener::buildIntegralIfNeeded(const QImage& srcImage) {
    if (!m_integral.isEmpty()) return true;
    const int w = srcImage.width(), h = srcImage.height(), stride = w + 1;
    const qint64 size = qint64(stride) * (h + 1);
    if (size > MaxPixels) return false;
    const bool gray = srcImage.format() == QImage::Format_Grayscale8;
    const QImage source = gray ? srcImage : rgbView(srcImage);
    if (source.isNull()) return false;
    QVector<quint64> integral(int(size), 0);
    quint64* row = integral.data() + stride;
    for (int y = 0; y < h; ++y, row += stride) {
        const uchar* byte = source.constScanLine(y);
        const QRgb* rgb = reinterpret_cast<const QRgb*>(byte);
        quint64 sum = 0;
        for (int x = 1; x <= w; ++x) {
            sum += gray ? byte[x - 1] : qGray(rgb[x - 1]);
            row[x] = row[x - stride] + sum;
        }
    }
    m_integral.swap(integral);
    return true;
}

int EdgeSharpener::averageGrayInBox(const QSize& size, int x, int y, int radius) const {
    const int stride = size.width() + 1;
    const int left = qMax(0, x - radius), right = int(qMin<qint64>(size.width(), qint64(x) + radius + 1));
    const int top = qMax(0, y - radius), bottom = int(qMin<qint64>(size.height(), qint64(y) + radius + 1));
    const quint64* a = m_integral.constData() + top * stride;
    const quint64* b = m_integral.constData() + bottom * stride;
    return int((b[right] - b[left] - (a[right] - a[left])) / ((right - left) * (bottom - top)));
}

QImage EdgeSharpener::processEdgeSharpening(const QImage& srcImage,
    int edgeThreshMin, int edgeThreshMax, int autoInvertRange, bool useMetal, const QColor& metalColor,
    bool enablePreFilter, int gaussianKernelSize, double gaussianSigma,
    bool enableDouglasPeucker, double dpTolerance, int dpLineWidth, int lineWidth, int minComponentPixels) {
    return processEdgeOperation(srcImage, OperationMode::EdgeEnhance, edgeThreshMin, edgeThreshMax,
        autoInvertRange, useMetal, metalColor, enablePreFilter, gaussianKernelSize, gaussianSigma,
        enableDouglasPeucker, dpTolerance, dpLineWidth, lineWidth, minComponentPixels);
}

QImage EdgeSharpener::processEdgeOperation(const QImage& srcImage, OperationMode mode,
    int edgeThreshMin, int edgeThreshMax, int autoInvertRange, bool useMetal, const QColor& metalColor,
    bool enablePreFilter, int gaussianKernelSize, double gaussianSigma,
    bool enableDouglasPeucker, double dpTolerance, int dpLineWidth, int lineWidth, int minComponentPixels) {
    const QImage edgeMask = buildEdgeMaskForImage(srcImage, mode, edgeThreshMin, edgeThreshMax,
        enablePreFilter, gaussianKernelSize, gaussianSigma, lineWidth, minComponentPixels);
    if (edgeMask.isNull()) return {};
    try {
        QImage result = srcImage.convertToFormat(QImage::Format_ARGB32);
        if (result.isNull()) return {};
        if (!useMetal && autoInvertRange > 0 && !buildIntegralIfNeeded(srcImage)) return {};
        const QRgb metal = (metalColor.isValid() ? metalColor : QColor(218, 165, 32)).rgb();
        const auto color = [&](int x, int y) {
            if (useMetal) return metal;
            const bool dark = autoInvertRange < 0 || (autoInvertRange > 0
                && averageGrayInBox(result.size(), x, y, autoInvertRange) > 128);
            return dark ? qRgb(0, 0, 0) : qRgb(255, 255, 255);
        };
        if (enableDouglasPeucker) {
            const auto components = extractConnectedComponents(edgeMask);
            QPainter painter(&result);
            painter.setRenderHint(QPainter::Antialiasing, true);
            QVector<QPoint> simplified;
            for (const auto& comp : components) {
                simplified.clear();
                douglasPeuckerSimplify(comp, dpTolerance, simplified);
                if (simplified.size() < 2) continue;
                QPen pen(QColor::fromRgb(color(comp.first().x(), comp.first().y())));
                pen.setWidth(qMax(1, dpLineWidth));
                painter.setPen(pen);
                painter.drawPolyline(simplified.constData(), simplified.size());
            }
            painter.end();
        } else {
            uchar* bits = result.bits();
            if (!bits) return {};
            const auto stride = result.bytesPerLine();
            for (int y = 0; y < result.height(); ++y) {
                const uchar* mask = edgeMask.constScanLine(y);
                QRgb* row = reinterpret_cast<QRgb*>(bits + y * stride);
                for (int x = 0; x < result.width(); ++x) if (mask[x]) row[x] = color(x, y);
            }
        }
        return result;
    } catch (const std::bad_alloc&) {
        return {};
    }
}
