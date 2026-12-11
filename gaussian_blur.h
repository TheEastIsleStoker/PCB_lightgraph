#ifndef GAUSSIAN_BLUR_H
#define GAUSSIAN_BLUR_H

#include <QImage>
#include <QVector>
#include <array>

namespace EdgeRgb {
// 21-bit lanes: no carries between channels in either Gaussian or box sums.
inline quint64 pack(QRgb pixel) {
    return (pixel & 0xffu) | (quint64(pixel & 0xff00u) << 13) | (quint64(pixel & 0xff0000u) << 26);
}

// The image must be RGB32 or ARGB32. Request rows in increasing order; the
// latest three returned rows stay valid until the next row is requested.
class GaussianRows {
public:
    GaussianRows(const QImage& source, bool enabled, int kernelSize, double sigma);
    const QRgb* row(int y);

private:
    template<int Radius> const QRgb* nextRow(int y);
    template<int Radius> void horizontal(int y);

    const QImage& m_source;
    int m_radius = 0;
    int m_lastHorizontal = -1;
    std::array<int, 4> m_weights{{0}};
    QVector<QRgb> m_horizontal;
    QVector<QRgb> m_output;
};
}

#endif // GAUSSIAN_BLUR_H
