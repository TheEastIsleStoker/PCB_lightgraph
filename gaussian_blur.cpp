#include "gaussian_blur.h"
#include <cmath>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define EDGE_GAUSSIAN_SSE2
#endif

namespace EdgeRgb {
namespace {
constexpr int WeightBits = 8; // 255 * 256 plus rounding fits in an unsigned 16-bit lane.
constexpr int WeightSum = 1 << WeightBits;
constexpr QRgb RgbMask = 0x00ffffffu;

QRgb roundedRgb(quint64 sum) {
    constexpr quint64 rounding = (WeightSum / 2) * (1ull | (1ull << 21) | (1ull << 42));
    sum = (sum + rounding) >> WeightBits;
    return QRgb((sum & 0xffu) | ((sum >> 13) & 0xff00u) | ((sum >> 26) & 0xff0000u));
}

template<int Radius>
QRgb weightedRgb(QRgb center, const QRgb (&left)[Radius], const QRgb (&right)[Radius], const int* weights) {
    QRgb delta = 0;
    for (int i = 0; i < Radius; ++i) delta |= (left[i] ^ center) | (right[i] ^ center);
    if (!(delta & RgbMask)) return center & RgbMask;

    quint64 sum = pack(center) * weights[0];
    for (int i = 0; i < Radius; ++i) sum += (pack(left[i]) + pack(right[i])) * weights[i + 1];
    return roundedRgb(sum);
}

#ifdef EDGE_GAUSSIAN_SSE2
template<int Radius, typename Load>
__m128i weightedFour(Load load, const __m128i* weights) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i round = _mm_set1_epi16(WeightSum / 2);
    const __m128i center = load(0);
    __m128i left[Radius], right[Radius];
    __m128i delta = zero;
    for (int i = 0; i < Radius; ++i) {
        left[i] = load(-i - 1);
        right[i] = load(i + 1);
        delta = _mm_or_si128(delta, _mm_or_si128(_mm_xor_si128(left[i], center), _mm_xor_si128(right[i], center)));
    }
    if (_mm_movemask_epi8(_mm_cmpeq_epi32(delta, zero)) == 0xffff) return center;

    __m128i lo = _mm_add_epi16(round, _mm_mullo_epi16(_mm_unpacklo_epi8(center, zero), weights[0]));
    __m128i hi = _mm_add_epi16(round, _mm_mullo_epi16(_mm_unpackhi_epi8(center, zero), weights[0]));
    for (int i = 0; i < Radius; ++i) {
        const __m128i a = _mm_add_epi16(_mm_unpacklo_epi8(left[i], zero), _mm_unpacklo_epi8(right[i], zero));
        const __m128i b = _mm_add_epi16(_mm_unpackhi_epi8(left[i], zero), _mm_unpackhi_epi8(right[i], zero));
        lo = _mm_add_epi16(lo, _mm_mullo_epi16(a, weights[i + 1]));
        hi = _mm_add_epi16(hi, _mm_mullo_epi16(b, weights[i + 1]));
    }
    return _mm_packus_epi16(_mm_srli_epi16(lo, WeightBits), _mm_srli_epi16(hi, WeightBits));
}

__m128i loadFour(const QRgb* p) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
}
#endif
}

GaussianRows::GaussianRows(const QImage& source, bool enabled, int kernelSize, double sigma)
    : m_source(source) {
    if (!enabled) return;
    m_radius = (qBound(3, kernelSize, 7) - 1) / 2;
    sigma = std::isfinite(sigma) ? qBound(0.1, sigma, 50.0) : 0.1;
    double taps[4] = {1.0};
    double sum = 1.0;
    for (int i = 1; i <= m_radius; ++i) {
        taps[i] = std::exp(-(i * i) / (2.0 * sigma * sigma));
        sum += 2 * taps[i];
    }
    m_weights[0] = WeightSum;
    for (int i = 1; i <= m_radius; ++i) {
        m_weights[i] = qRound(taps[i] * WeightSum / sum);
        m_weights[0] -= 2 * m_weights[i];
    }
    while (m_radius && !m_weights[m_radius]) --m_radius;
    if (!m_radius) return;
    m_horizontal.resize(source.width() * (2 * m_radius + 1));
    m_output.resize(source.width() * 3);
}

const QRgb* GaussianRows::row(int y) {
    switch (m_radius) {
    case 1: return nextRow<1>(y);
    case 2: return nextRow<2>(y);
    case 3: return nextRow<3>(y);
    default: return reinterpret_cast<const QRgb*>(m_source.constScanLine(y));
    }
}

template<int Radius>
void GaussianRows::horizontal(int y) {
    const int w = m_source.width();
    const QRgb* input = reinterpret_cast<const QRgb*>(m_source.constScanLine(y));
    QRgb* out = m_horizontal.data() + (y % (2 * Radius + 1)) * w;
    const int* weights = m_weights.data();
    const auto pixel = [&](int x, bool border) {
        QRgb left[Radius], right[Radius];
        for (int i = 0; i < Radius; ++i) {
            left[i] = input[border ? qMax(0, x - i - 1) : x - i - 1];
            right[i] = input[border ? qMin(w - 1, x + i + 1) : x + i + 1];
        }
        return weightedRgb<Radius>(input[x], left, right, weights);
    };
    int x = 0;
    for (; x < qMin(Radius, w); ++x) out[x] = pixel(x, true);
#ifdef EDGE_GAUSSIAN_SSE2
    __m128i simdWeights[Radius + 1];
    for (int i = 0; i <= Radius; ++i) simdWeights[i] = _mm_set1_epi16(short(weights[i]));
    for (; x <= w - Radius - 4; x += 4) {
        const auto pixels = weightedFour<Radius>([&](int tap) { return loadFour(input + x + tap); }, simdWeights);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), pixels);
    }
#endif
    for (; x < w - Radius; ++x) out[x] = pixel(x, false);
    for (; x < w; ++x) out[x] = pixel(x, true);
}

template<int Radius>
const QRgb* GaussianRows::nextRow(int y) {
    const int w = m_source.width();
    const int last = m_source.height() - 1;
    while (m_lastHorizontal < qMin(last, y + Radius)) horizontal<Radius>(++m_lastHorizontal);
    const QRgb* horizontal = m_horizontal.constData();
    const QRgb* rows[2 * Radius + 1];
    for (int i = -Radius; i <= Radius; ++i)
        rows[i + Radius] = horizontal + (qBound(0, y + i, last) % (2 * Radius + 1)) * w;
    QRgb* out = m_output.data() + (y % 3) * w;
    int x = 0;
#ifdef EDGE_GAUSSIAN_SSE2
    __m128i simdWeights[Radius + 1];
    for (int i = 0; i <= Radius; ++i) simdWeights[i] = _mm_set1_epi16(short(m_weights[i]));
    for (; x <= w - 4; x += 4) {
        const auto pixels = weightedFour<Radius>([&](int tap) { return loadFour(rows[Radius + tap] + x); }, simdWeights);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), pixels);
    }
#endif
    for (; x < w; ++x) {
        QRgb left[Radius], right[Radius];
        for (int i = 0; i < Radius; ++i) {
            left[i] = rows[Radius - i - 1][x];
            right[i] = rows[Radius + i + 1][x];
        }
        out[x] = weightedRgb<Radius>(rows[Radius][x], left, right, m_weights.data());
    }
    return out;
}
}
