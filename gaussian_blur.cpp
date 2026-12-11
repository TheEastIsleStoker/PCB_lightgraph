#include "gaussian_blur.h"
#include <QVector>
#include <QtGlobal>
#include <cmath>
#include <new>

namespace {
static int clampOddKernelSize(int kernelSize) {
    if (kernelSize < 3) kernelSize = 3;
    if (kernelSize > 7) kernelSize = 7;
    if ((kernelSize % 2) == 0) --kernelSize;
    if (kernelSize < 3) kernelSize = 3;
    return kernelSize;
}

static double sanitizeSigma(double sigma) {
    if (!std::isfinite(sigma) || sigma < 0.1) return 0.1;
    if (sigma > 50.0) return 50.0;
    return sigma;
}

// 16-bit fixed-point normalized 1D Gaussian kernel (sum == 65536).
static QVector<int> buildGaussian1DKernelFixed(int kernelSize, double sigma) {
    kernelSize = clampOddKernelSize(kernelSize);
    sigma = sanitizeSigma(sigma);
    const int radius = kernelSize / 2;
    QVector<double> w(kernelSize);
    const double twoSigma2 = 2.0 * sigma * sigma;
    double sum = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        const double v = std::exp(-(i * i) / twoSigma2);
        w[i + radius] = v;
        sum += v;
    }

    QVector<int> fixed(kernelSize, 0);
    if (sum <= 0.0 || !std::isfinite(sum)) {
        fixed[radius] = 65536;
        return fixed;
    }

    int fixedSum = 0;
    for (int i = 0; i < kernelSize; ++i) {
        fixed[i] = qRound((w[i] / sum) * 65536.0);
        fixedSum += fixed[i];
    }
    fixed[radius] += (65536 - fixedSum);
    return fixed;
}
}

QImage applyGaussianBlur(const QImage& srcImage, int kernelSize, double sigma) {
    if (srcImage.isNull() || srcImage.width() <= 0 || srcImage.height() <= 0) return srcImage;
    kernelSize = clampOddKernelSize(kernelSize);

    const QVector<int> weights = buildGaussian1DKernelFixed(kernelSize, sigma);
    const int radius = kernelSize / 2;

    const QImage src = (srcImage.format() == QImage::Format_ARGB32 || srcImage.format() == QImage::Format_RGB32)
        ? srcImage
        : srcImage.convertToFormat(QImage::Format_ARGB32);
    if (src.isNull()) return srcImage;

    QImage temp(src.size(), QImage::Format_ARGB32);
    QImage dst(src.size(), QImage::Format_ARGB32);
    if (temp.isNull() || dst.isNull()) return srcImage;

    const int w = src.width();
    const int h = src.height();
    const bool hasAlpha = (src.format() == QImage::Format_ARGB32);

    // Horizontal pass
    for (int y = 0; y < h; ++y) {
        const QRgb* inLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb* outLine = reinterpret_cast<QRgb*>(temp.scanLine(y));
        for (int x = 0; x < w; ++x) {
            int a = 32768, r = 32768, g = 32768, b = 32768;
            for (int k = -radius; k <= radius; ++k) {
                const int sx = qBound(0, x + k, w - 1);
                const QRgb px = inLine[sx];
                const int wt = weights[k + radius];
                if (hasAlpha) a += qAlpha(px) * wt;
                r += qRed(px) * wt;
                g += qGreen(px) * wt;
                b += qBlue(px) * wt;
            }
            outLine[x] = qRgba(
                qBound(0, r >> 16, 255),
                qBound(0, g >> 16, 255),
                qBound(0, b >> 16, 255),
                hasAlpha ? qBound(0, a >> 16, 255) : 255);
        }
    }

    // Vertical pass using direct scanline pointers
    QVector<const QRgb*> rows(h);
    for (int y = 0; y < h; ++y) {
        rows[y] = reinterpret_cast<const QRgb*>(temp.constScanLine(y));
    }

    for (int y = 0; y < h; ++y) {
        QRgb* outLine = reinterpret_cast<QRgb*>(dst.scanLine(y));
        const QRgb* kRows[7];
        for (int k = -radius; k <= radius; ++k) {
            kRows[k + radius] = rows[qBound(0, y + k, h - 1)];
        }
        for (int x = 0; x < w; ++x) {
            int a = 32768, r = 32768, g = 32768, b = 32768;
            for (int i = 0; i < kernelSize; ++i) {
                const QRgb px = kRows[i][x];
                const int wt = weights[i];
                if (hasAlpha) a += qAlpha(px) * wt;
                r += qRed(px) * wt;
                g += qGreen(px) * wt;
                b += qBlue(px) * wt;
            }
            outLine[x] = qRgba(
                qBound(0, r >> 16, 255),
                qBound(0, g >> 16, 255),
                qBound(0, b >> 16, 255),
                hasAlpha ? qBound(0, a >> 16, 255) : 255);
        }
    }

    return dst;
}

bool applyGaussianBlurGray(const QImage& srcImage, int kernelSize, double sigma, QVector<quint8>& outGray) {
    if (srcImage.isNull() || srcImage.width() <= 0 || srcImage.height() <= 0) {
        outGray.clear();
        return false;
    }

    const int w = srcImage.width();
    const int h = srcImage.height();
    const qint64 totalPixels = static_cast<qint64>(w) * static_cast<qint64>(h);
    if (totalPixels <= 0 || totalPixels > 200000000LL) {
        outGray.clear();
        return false;
    }

    kernelSize = clampOddKernelSize(kernelSize);
    const QVector<int> weights = buildGaussian1DKernelFixed(kernelSize, sigma);
    const int radius = kernelSize / 2;

    try {
        QVector<quint8> temp(static_cast<int>(totalPixels));
        outGray.resize(static_cast<int>(totalPixels));

        const QImage src = (srcImage.format() == QImage::Format_RGB32
                            || srcImage.format() == QImage::Format_ARGB32
                            || srcImage.format() == QImage::Format_Grayscale8)
            ? srcImage
            : srcImage.convertToFormat(QImage::Format_RGB32);
        if (src.isNull()) {
            outGray.clear();
            return false;
        }

        const bool isGray = (src.format() == QImage::Format_Grayscale8);
        QVector<quint8> srcRowGray;
        if (!isGray) srcRowGray.resize(w);

        // Horizontal pass directly from source row grayscale
        for (int y = 0; y < h; ++y) {
            const quint8* inGray = nullptr;
            if (isGray) {
                inGray = src.constScanLine(y);
            } else {
                const QRgb* inRgb = reinterpret_cast<const QRgb*>(src.constScanLine(y));
                quint8* dstRow = srcRowGray.data();
                for (int x = 0; x < w; ++x) {
                    dstRow[x] = static_cast<quint8>(qGray(inRgb[x]));
                }
                inGray = dstRow;
            }

            quint8* tempLine = temp.data() + static_cast<qint64>(y) * w;
            for (int x = 0; x < w; ++x) {
                int acc = 32768;
                for (int k = -radius; k <= radius; ++k) {
                    const int sx = qBound(0, x + k, w - 1);
                    acc += static_cast<int>(inGray[sx]) * weights[k + radius];
                }
                tempLine[x] = static_cast<quint8>(qBound(0, acc >> 16, 255));
            }
        }

        // Vertical pass
        const quint8* tempData = temp.constData();
        quint8* outData = outGray.data();
        for (int y = 0; y < h; ++y) {
            const quint8* kRows[7];
            for (int k = -radius; k <= radius; ++k) {
                const int sy = qBound(0, y + k, h - 1);
                kRows[k + radius] = tempData + static_cast<qint64>(sy) * w;
            }
            quint8* outLine = outData + static_cast<qint64>(y) * w;
            for (int x = 0; x < w; ++x) {
                int acc = 32768;
                for (int i = 0; i < kernelSize; ++i) {
                    acc += static_cast<int>(kRows[i][x]) * weights[i];
                }
                outLine[x] = static_cast<quint8>(qBound(0, acc >> 16, 255));
            }
        }
        return true;
    } catch (const std::bad_alloc&) {
        outGray.clear();
        return false;
    }
}
