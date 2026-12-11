#include "ledlayoutengine.h"
#include <cmath>
#include <algorithm>
#include <new>
#include <QPainter>
#include <QDebug>
#include <QMap>

namespace {
static float cross2d(const QPointF& a, const QPointF& b, const QPointF& c) {
    return static_cast<float>((b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x()));
}

static bool onSegment(const QPointF& a, const QPointF& b, const QPointF& p) {
    return p.x() >= qMin(a.x(), b.x()) && p.x() <= qMax(a.x(), b.x())
        && p.y() >= qMin(a.y(), b.y()) && p.y() <= qMax(a.y(), b.y());
}

static bool segmentsIntersect(const QPointF& a1, const QPointF& a2, const QPointF& b1, const QPointF& b2) {
    const float d1 = cross2d(a1, a2, b1);
    const float d2 = cross2d(a1, a2, b2);
    const float d3 = cross2d(b1, b2, a1);
    const float d4 = cross2d(b1, b2, a2);

    if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) &&
        ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0))) {
        return true;
    }

    const float eps = 1e-5f;
    if (std::abs(d1) <= eps && onSegment(a1, a2, b1)) return true;
    if (std::abs(d2) <= eps && onSegment(a1, a2, b2)) return true;
    if (std::abs(d3) <= eps && onSegment(b1, b2, a1)) return true;
    if (std::abs(d4) <= eps && onSegment(b1, b2, a2)) return true;
    return false;
}

static float segmentToSegmentDistance(const QPoint& a1, const QPoint& a2, const QPoint& b1, const QPoint& b2) {
    QPointF af1(a1), af2(a2), bf1(b1), bf2(b2);
    if (segmentsIntersect(af1, af2, bf1, bf2)) {
        return 0.0f;
    }

    const float d1 = LEDLayoutEngine::distanceToSegment(a1, b1, b2);
    const float d2 = LEDLayoutEngine::distanceToSegment(a2, b1, b2);
    const float d3 = LEDLayoutEngine::distanceToSegment(b1, a1, a2);
    const float d4 = LEDLayoutEngine::distanceToSegment(b2, a1, a2);
    return std::min(std::min(d1, d2), std::min(d3, d4));
}

static const float* ledFalloffLut() {
    static float lut[1025];
    static bool ready = false;
    if (!ready) {
        for (int i = 0; i <= 1024; ++i) {
            const float u = static_cast<float>(i) / 1024.0f;
            lut[i] = std::pow(1.0f - u, 1.8f);
        }
        ready = true;
    }
    return lut;
}
}

LEDLayoutEngine::LEDLayoutEngine() {
}

LEDLayoutEngine::~LEDLayoutEngine() {
}


float LEDLayoutEngine::distanceToSegment(QPoint p, QPoint v, QPoint w) {
    const double vx = static_cast<double>(w.x() - v.x());
    const double vy = static_cast<double>(w.y() - v.y());
    const double l2 = vx * vx + vy * vy;
    if (l2 == 0.0) {
        const double dx = static_cast<double>(p.x() - v.x());
        const double dy = static_cast<double>(p.y() - v.y());
        return static_cast<float>(std::sqrt(dx * dx + dy * dy));
    }
    const double px = static_cast<double>(p.x() - v.x());
    const double py = static_cast<double>(p.y() - v.y());
    const double t = qBound(0.0, (px * vx + py * vy) / l2, 1.0);
    const double dx = px - t * vx;
    const double dy = py - t * vy;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

QVector<LEDStrip> LEDLayoutEngine::autoSuggestLEDs(
    const QImage& srcImage,
    int targetCount,
    int ledRadius) {

    QVector<LEDStrip> result;

    if (srcImage.isNull() || targetCount <= 0) {
        return result;
    }

    const QImage srcRgb = (srcImage.format() == QImage::Format_RGB32 || srcImage.format() == QImage::Format_ARGB32)
        ? srcImage
        : srcImage.convertToFormat(QImage::Format_RGB32);
    if (srcRgb.isNull()) return result;

    const int w = srcRgb.width();
    const int h = srcRgb.height();

    // 定义色彩桶结构
    QMap<int, ColorBucket> buckets;

    // 1. 采样：寻找彩色区域（按图像尺度自适应步长，避免高像素图采样点暴涨）
    const int step = qMax(15, qMin(w, h) / 160);
    for (int y = 0; y < h; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(srcRgb.constScanLine(y));
        for (int x = 0; x < w; x += step) {
            const QColor c(line[x]);
            if (c.value() > 80) {
                const int bucketIdx = (c.saturation() < 30) ? -1 : (c.hue() / 30);
                buckets[bucketIdx].points.append(QPoint(x, y));
                buckets[bucketIdx].totalBrightness += c.value();
            }
        }
    }

    // 2. 桶排序逻辑
    struct RankedBucket {
        int id;
        long long weight;
    };
    QList<RankedBucket> ranked;

    QMapIterator<int, ColorBucket> it(buckets);
    while (it.hasNext()) {
        it.next();
        RankedBucket rb;
        rb.id = it.key();
        rb.weight = it.value().totalBrightness;
        ranked.append(rb);
    }

    std::sort(ranked.begin(), ranked.end(),
        [](const RankedBucket& a, const RankedBucket& b) {
            return a.weight > b.weight;
        });

    // 3. 按颜色重要性布灯
    int added = 0;
    for (const auto& rb : ranked) {
        if (added >= targetCount) break;

        QPoint bestPos;
        int maxV = -1;
        QColor bestCol = Qt::white;

        for (const QPoint& p : buckets[rb.id].points) {
            const QRgb* line = reinterpret_cast<const QRgb*>(srcRgb.constScanLine(p.y()));
            const QColor c(line[p.x()]);
            if (c.value() > maxV) {
                bool tooClose = false;
                const QPoint candidateStart(p.x(), qMax(0, p.y() - 25));
                const QPoint candidateEnd(p.x(), qMin(h - 1, p.y() + 25));
                for (const auto& s : result) {
                    const float segDist = segmentToSegmentDistance(candidateStart, candidateEnd, s.start, s.end);
                    const int existingRadius = (s.radius > 0) ? s.radius : ledRadius;
                    const float minAllowed = static_cast<float>(qMax(1, ledRadius) + qMax(1, existingRadius));
                    if (segDist < minAllowed) {
                        tooClose = true;
                        break;
                    }
                }
                if (!tooClose) {
                    maxV = c.value();
                    bestPos = p;
                    bestCol = c;
                }
            }
        }

        if (maxV != -1) {
            LEDStrip s;
            s.start = QPoint(bestPos.x(), qMax(0, bestPos.y() - 25));
            s.end = QPoint(bestPos.x(), qMin(h - 1, bestPos.y() + 25));
            s.radius = ledRadius;
            s.color = bestCol;
            result.append(s);
            added++;
        }
    }

    return result;
}

QImage LEDLayoutEngine::generateLEDPreviewImage(
    int width,
    int height,
    const QVector<LEDStrip>& ledStrips) {

    if (width <= 0 || height <= 0) return QImage();
    QImage imgLED_Preview(width, height, QImage::Format_RGB32);
    if (imgLED_Preview.isNull()) return QImage();
    imgLED_Preview.fill(Qt::black);

    QPainter pLED(&imgLED_Preview);
    pLED.setRenderHint(QPainter::Antialiasing);

    for (const auto& s : ledStrips) {
        const qreal ledLineWidth = qBound<qreal>(1.0, width / 700.0, 3.0);
        pLED.setPen(QPen(s.color, ledLineWidth, Qt::SolidLine, Qt::RoundCap));
        pLED.drawLine(s.start, s.end);

        QPen ledDash(QColor(s.color.red(), s.color.green(), s.color.blue(), 180),
                     qMax<qreal>(1.0, width / 150.0), Qt::DashLine);
        pLED.setPen(ledDash);
        pLED.drawEllipse(s.end, s.radius, s.radius);
    }
    pLED.end();

    return imgLED_Preview;
}

void LEDLayoutEngine::renderCompositeWithLEDs(
    QImage& composite,
    const QVector<LEDStrip>& ledStrips,
    int ledRadius,
    const QImage& copperMask,
    const QImage& bottomMask,
    bool showOverlay,
    int centerAlpha,
    bool forceShowOutlines) {

    if (composite.isNull()) return;
    if (!showOverlay && !forceShowOutlines) return;
    if (ledStrips.isEmpty() || ledRadius <= 0) return;

    if (composite.format() != QImage::Format_RGB32 && composite.format() != QImage::Format_ARGB32) {
        composite = composite.convertToFormat(QImage::Format_RGB32);
        if (composite.isNull()) return;
    }

    const int w = composite.width();
    const int h = composite.height();
    const bool useCopper = !copperMask.isNull() && copperMask.width() == w && copperMask.height() == h;
    const bool useBottom = !bottomMask.isNull() && bottomMask.width() == w && bottomMask.height() == h;
    const bool copperGray8 = useCopper && copperMask.format() == QImage::Format_Grayscale8;
    const bool bottomGray8 = useBottom && bottomMask.format() == QImage::Format_Grayscale8;

    // 仅在所有灯条覆盖的包围盒内分配累加缓冲，大幅降低大图内存占用
    int boxMinX = w;
    int boxMinY = h;
    int boxMaxX = -1;
    int boxMaxY = -1;
    for (const auto& s : ledStrips) {
        boxMinX = qMin(boxMinX, qMax(0, qMin(s.start.x(), s.end.x()) - ledRadius));
        boxMaxX = qMax(boxMaxX, qMin(w - 1, qMax(s.start.x(), s.end.x()) + ledRadius));
        boxMinY = qMin(boxMinY, qMax(0, qMin(s.start.y(), s.end.y()) - ledRadius));
        boxMaxY = qMax(boxMaxY, qMin(h - 1, qMax(s.start.y(), s.end.y()) + ledRadius));
    }

    // 固定 512x512 分块累加混合：无论图像多大或灯条分布多分散，峰值内存恒定 ~7 MB
    if (showOverlay && centerAlpha > 0 && boxMinX <= boxMaxX && boxMinY <= boxMaxY) {
        constexpr int kTileSize = 512;
        const float* falloffLut = ledFalloffLut();
        const float invRad = 1.0f / static_cast<float>(ledRadius);
        const float radSq = static_cast<float>(ledRadius) * static_cast<float>(ledRadius);

        try {
            QVector<quint32> aAcc(kTileSize * kTileSize);
            QVector<quint64> rAcc(kTileSize * kTileSize);
            QVector<quint64> gAcc(kTileSize * kTileSize);
            QVector<quint64> bAcc(kTileSize * kTileSize);

            quint32* aData = aAcc.data();
            quint64* rData = rAcc.data();
            quint64* gData = gAcc.data();
            quint64* bData = bAcc.data();

            for (int tileY = boxMinY; tileY <= boxMaxY; tileY += kTileSize) {
                const int tileMaxY = qMin(boxMaxY, tileY + kTileSize - 1);
                const int th = tileMaxY - tileY + 1;
                for (int tileX = boxMinX; tileX <= boxMaxX; tileX += kTileSize) {
                    const int tileMaxX = qMin(boxMaxX, tileX + kTileSize - 1);
                    const int tw = tileMaxX - tileX + 1;

                    // 检查是否有灯条影响该分块，避免空分块清零与扫描
                    bool tileHit = false;
                    for (const auto& s : ledStrips) {
                        const int sMinX = qMin(s.start.x(), s.end.x()) - ledRadius;
                        const int sMaxX = qMax(s.start.x(), s.end.x()) + ledRadius;
                        const int sMinY = qMin(s.start.y(), s.end.y()) - ledRadius;
                        const int sMaxY = qMax(s.start.y(), s.end.y()) + ledRadius;
                        if (sMaxX >= tileX && sMinX <= tileMaxX && sMaxY >= tileY && sMinY <= tileMaxY) {
                            tileHit = true;
                            break;
                        }
                    }
                    if (!tileHit) continue;

                    const int tilePixels = tw * th;
                    std::fill(aData, aData + tilePixels, 0U);
                    std::fill(rData, rData + tilePixels, 0ULL);
                    std::fill(gData, gData + tilePixels, 0ULL);
                    std::fill(bData, bData + tilePixels, 0ULL);

                    for (const auto& s : ledStrips) {
                        const int minx = qMax(tileX, qMin(s.start.x(), s.end.x()) - ledRadius);
                        const int maxx = qMin(tileMaxX, qMax(s.start.x(), s.end.x()) + ledRadius);
                        const int miny = qMax(tileY, qMin(s.start.y(), s.end.y()) - ledRadius);
                        const int maxy = qMin(tileMaxY, qMax(s.start.y(), s.end.y()) + ledRadius);
                        if (minx > maxx || miny > maxy) continue;

                        const float sx = static_cast<float>(s.end.x() - s.start.x());
                        const float sy = static_cast<float>(s.end.y() - s.start.y());
                        const float l2 = sx * sx + sy * sy;
                        const float invL2 = (l2 > 0.0f) ? (1.0f / l2) : 0.0f;
                        const quint64 cr = static_cast<quint64>(s.color.red());
                        const quint64 cg = static_cast<quint64>(s.color.green());
                        const quint64 cb = static_cast<quint64>(s.color.blue());

                        for (int y = miny; y <= maxy; ++y) {
                            const int rowOffset = (y - tileY) * tw - tileX;
                            const float py = static_cast<float>(y - s.start.y());
                            for (int x = minx; x <= maxx; ++x) {
                                const float px = static_cast<float>(x - s.start.x());
                                float d2 = 0.0f;
                                if (l2 == 0.0f) {
                                    d2 = px * px + py * py;
                                } else {
                                    const float t = qBound(0.0f, (px * sx + py * sy) * invL2, 1.0f);
                                    const float dx = px - t * sx;
                                    const float dy = py - t * sy;
                                    d2 = dx * dx + dy * dy;
                                }

                                if (d2 >= radSq) continue;

                                const float u = std::sqrt(d2) * invRad;
                                const int lutIdx = qBound(0, static_cast<int>(u * 1024.0f + 0.5f), 1024);
                                const int addAlpha = qBound(0, static_cast<int>(centerAlpha * falloffLut[lutIdx] + 0.5f), 255);
                                if (addAlpha <= 0) continue;

                                const int idx = rowOffset + x;
                                aData[idx] += static_cast<quint32>(addAlpha);
                                rData[idx] += cr * static_cast<quint64>(addAlpha);
                                gData[idx] += cg * static_cast<quint64>(addAlpha);
                                bData[idx] += cb * static_cast<quint64>(addAlpha);
                            }
                        }
                    }

                    for (int y = tileY; y <= tileMaxY; ++y) {
                        QRgb* lineComp = reinterpret_cast<QRgb*>(composite.scanLine(y));
                        const uchar* copperGrayLine = (useCopper && copperGray8) ? copperMask.constScanLine(y) : nullptr;
                        const QRgb* copperRgbLine = (useCopper && !copperGray8) ? reinterpret_cast<const QRgb*>(copperMask.constScanLine(y)) : nullptr;
                        const uchar* bottomGrayLine = (useBottom && bottomGray8) ? bottomMask.constScanLine(y) : nullptr;
                        const QRgb* bottomRgbLine = (useBottom && !bottomGray8) ? reinterpret_cast<const QRgb*>(bottomMask.constScanLine(y)) : nullptr;
                        const int rowOffset = (y - tileY) * tw - tileX;

                        for (int x = tileX; x <= tileMaxX; ++x) {
                            const int idx = rowOffset + x;
                            const quint32 aSum = aData[idx];
                            if (aSum == 0) continue;

                            bool blocked = false;
                            if (copperGrayLine) blocked = (copperGrayLine[x] > 128);
                            else if (copperRgbLine) blocked = (qGray(copperRgbLine[x]) > 128);
                            if (!blocked) {
                                if (bottomGrayLine) blocked = (bottomGrayLine[x] < 128);
                                else if (bottomRgbLine) blocked = (qGray(bottomRgbLine[x]) < 128);
                            }
                            if (blocked) continue;

                            const int totalAlpha = qMin<int>(255, static_cast<int>(aSum));
                            const int ovR = static_cast<int>((rData[idx] + (aSum >> 1)) / aSum);
                            const int ovG = static_cast<int>((gData[idx] + (aSum >> 1)) / aSum);
                            const int ovB = static_cast<int>((bData[idx] + (aSum >> 1)) / aSum);

                            const QRgb basePx = lineComp[x];
                            const int invTotalAlpha = 255 - totalAlpha;
                            const int newR = (ovR * totalAlpha + qRed(basePx) * invTotalAlpha + 127) / 255;
                            const int newG = (ovG * totalAlpha + qGreen(basePx) * invTotalAlpha + 127) / 255;
                            const int newB = (ovB * totalAlpha + qBlue(basePx) * invTotalAlpha + 127) / 255;

                            lineComp[x] = qRgb(qBound(0, newR, 255), qBound(0, newG, 255), qBound(0, newB, 255));
                        }
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            qWarning() << "LEDLayoutEngine::renderCompositeWithLEDs OOM allocating tile buffer";
        }
    }

    // Draw dashed capsule outlines and the LED lines
    QPainter p(&composite);
    p.setRenderHint(QPainter::Antialiasing);
    QPen dashPen(QColor(255, 255, 255, 180), qMax(1.0, static_cast<double>(w) / 300.0), Qt::DashLine);

    for (const auto& s : ledStrips) {
        const QPointF a = s.start;
        const QPointF b = s.end;
        const double dx = b.x() - a.x();
        const double dy = b.y() - a.y();
        const double length = std::sqrt(dx * dx + dy * dy);

        p.save();
        p.translate((a.x() + b.x()) / 2.0, (a.y() + b.y()) / 2.0);
        const double RAD2DEG = 57.29577951308232;
        const double angle = std::atan2(dy, dx) * RAD2DEG;
        p.rotate(angle);

        p.setPen(dashPen);
        QRectF r(-length / 2.0 - ledRadius, -ledRadius, length + ledRadius * 2.0, ledRadius * 2.0);
        p.drawRoundedRect(r, ledRadius, ledRadius);

        const qreal lineWidth = qBound<qreal>(1.0, w / 700.0, 3.0);
        QPen linePen(s.color, lineWidth, Qt::SolidLine, Qt::RoundCap);
        p.setPen(linePen);
        p.drawLine(QPointF(-length / 2.0, 0), QPointF(length / 2.0, 0));

        p.restore();
    }
}
