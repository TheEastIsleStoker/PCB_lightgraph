#include "dp_simplify.h"
#include <QVector>
#include <QPoint>
#include <QImage>
#include <QPair>
#include <QtGlobal>
#include <cmath>
#include <new>

QVector<QVector<QPoint>> extractConnectedComponents(const QImage& mask) {
    QVector<QVector<QPoint>> components;
    if (mask.isNull() || mask.width() <= 0 || mask.height() <= 0) return components;

    const QImage grayMask = (mask.format() == QImage::Format_Grayscale8)
        ? mask
        : mask.convertToFormat(QImage::Format_Grayscale8);
    if (grayMask.isNull()) return components;

    const int w = grayMask.width();
    const int h = grayMask.height();
    const qint64 total = static_cast<qint64>(w) * static_cast<qint64>(h);
    if (total <= 0 || total > 200000000LL) return components;

    try {
        QVector<uchar> visited(static_cast<int>(total), 0);
        const int dx[8] = {1, 1, 0, -1, -1, -1, 0, 1};
        const int dy[8] = {0, 1, 1, 1, 0, -1, -1, -1};

        QVector<int> stack;
        for (int y = 0; y < h; ++y) {
            const uchar* line = grayMask.constScanLine(y);
            for (int x = 0; x < w; ++x) {
                if (!line[x]) continue;
                const int id = y * w + x;
                if (visited[id]) continue;

                stack.clear();
                QVector<QPoint> comp;
                stack.append(id);
                visited[id] = 1;

                while (!stack.isEmpty()) {
                    const int cur = stack.takeLast();
                    const int cx = cur % w;
                    const int cy = cur / w;
                    comp.append(QPoint(cx, cy));
                    for (int k = 0; k < 8; ++k) {
                        const int nx = cx + dx[k];
                        const int ny = cy + dy[k];
                        if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                        const int nid = ny * w + nx;
                        if (!visited[nid] && grayMask.constScanLine(ny)[nx]) {
                            visited[nid] = 1;
                            stack.append(nid);
                        }
                    }
                }
                if (comp.size() >= 2) components.append(comp);
            }
        }
    } catch (const std::bad_alloc&) {
        components.clear();
    }
    return components;
}

static double perpendicularDistance(const QPoint& a, const QPoint& b, const QPoint& p) {
    const double dx = static_cast<double>(b.x() - a.x());
    const double dy = static_cast<double>(b.y() - a.y());
    const double den = std::sqrt(dx * dx + dy * dy);
    if (den == 0.0) {
        const double px = static_cast<double>(p.x() - a.x());
        const double py = static_cast<double>(p.y() - a.y());
        return std::sqrt(px * px + py * py);
    }
    const double num = std::abs(dy * p.x() - dx * p.y()
        + static_cast<double>(b.x()) * a.y() - static_cast<double>(b.y()) * a.x());
    return num / den;
}

void douglasPeuckerSimplify(const QVector<QPoint>& pts, double eps, QVector<QPoint>& out) {
    out.clear();
    const int n = pts.size();
    if (n < 3) {
        out = pts;
        return;
    }

    QVector<uchar> keep(n, 0);
    keep[0] = 1;
    keep[n - 1] = 1;

    // Iterative explicit stack prevents stack overflow and avoids O(n^2) mid() copies.
    QVector<QPair<int, int>> stack;
    stack.reserve(64);
    stack.append(qMakePair(0, n - 1));

    while (!stack.isEmpty()) {
        const QPair<int, int> seg = stack.takeLast();
        const int first = seg.first;
        const int last = seg.second;
        if (last - first < 2) continue;

        int idxMax = first;
        double distMax = -1.0;
        const QPoint& a = pts[first];
        const QPoint& b = pts[last];
        for (int i = first + 1; i < last; ++i) {
            const double d = perpendicularDistance(a, b, pts[i]);
            if (d > distMax) {
                distMax = d;
                idxMax = i;
            }
        }

        if (distMax > eps) {
            keep[idxMax] = 1;
            stack.append(qMakePair(first, idxMax));
            stack.append(qMakePair(idxMax, last));
        }
    }

    int keptCount = 0;
    for (int i = 0; i < n; ++i) {
        if (keep[i]) ++keptCount;
    }
    try {
        out.reserve(keptCount);
        for (int i = 0; i < n; ++i) {
            if (keep[i]) out.append(pts[i]);
        }
    } catch (const std::bad_alloc&) {
        out.clear();
    }
}
