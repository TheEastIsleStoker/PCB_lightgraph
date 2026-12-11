#ifndef EDGESHARPENER_H
#define EDGESHARPENER_H

#include <QImage>
#include <QVector>
#include <QColor>

/**
 * @brief 边缘锐化和增强处理
 */
class EdgeSharpener {
public:
    enum class OperationMode {
        EdgeEnhance = 0,
        StrokeCanny = 1,
        LineArt = 2
    };

    /**
     * @brief 主动释放所有边缘缓存（切换大图或内存受限时调用）
     */
    void clearCache();

    /**
     * @brief 执行边缘检测和锐化
     * @param srcImage 输入图像
     * @param edgeThreshMin 边缘下限阈值
     * @param edgeThreshMax 边缘上限阈值
     * @param autoInvertRange 自动反色范围
     * @return 处理后的图像
     */
    QImage processEdgeSharpening(
        const QImage& srcImage,
        int edgeThreshMin,
        int edgeThreshMax,
        int autoInvertRange,
        bool useMetal = false,
        const QColor& metalColor = QColor(),
        bool enablePreFilter = true,
        int gaussianKernelSize = 5,
        double gaussianSigma = 1.1,
        bool enableDouglasPeucker = false,
        double dpTolerance = 1.0,
        int dpLineWidth = 2,
        int lineWidth = 1,
        int minComponentPixels = 0
    );

    // Public wrapper: 生成二值边缘掩码（255 表示边缘）供外部覆盖层使用
    QImage buildEdgeMaskForImage(const QImage& srcImage, OperationMode mode, int edgeThreshMin, int edgeThreshMax,
        bool enablePreFilter = true, int gaussianKernelSize = 5, double gaussianSigma = 1.1,
        int lineWidth = 1, int minComponentPixels = 0);

    QImage processEdgeOperation(
        const QImage& srcImage,
        OperationMode mode,
        int edgeThreshMin,
        int edgeThreshMax,
        int autoInvertRange,
        bool useMetal = false,
        const QColor& metalColor = QColor(),
        bool enablePreFilter = true,
        int gaussianKernelSize = 5,
        double gaussianSigma = 1.1,
        bool enableDouglasPeucker = false,
        double dpTolerance = 1.0,
        int dpLineWidth = 2,
        int lineWidth = 1,
        int minComponentPixels = 0
    );

private:
    qint64 m_cachedSourceKey = 0;
    bool m_cachedPrefilterEnabled = false;
    int m_cachedKernelSize = 0;
    double m_cachedSigma = 0.0;

    QVector<quint8> m_laplacian;
    QVector<quint8> m_cannyNms;
    QVector<quint8> m_lineArt;
    QVector<quint64> m_integral; // 仅自动反色时按需构建

    bool prepareCache(const QImage& srcImage, bool prefilter, int kernelSize, double sigma);
    bool buildIntegralIfNeeded(const QImage& srcImage);
    int averageGrayInBox(const QSize& size, int x, int y, int radius) const;
};

#endif // EDGESHARPENER_H
