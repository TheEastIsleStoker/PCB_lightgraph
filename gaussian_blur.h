#ifndef GAUSSIAN_BLUR_H
#define GAUSSIAN_BLUR_H

#include <QImage>
#include <QVector>

// Apply separable Gaussian blur to srcImage with given odd kernel size (3..7) and sigma
QImage applyGaussianBlur(const QImage& srcImage, int kernelSize, double sigma);

// Fast single-channel grayscale separable Gaussian blur directly into outGray (size w*h).
// Returns false on invalid input or memory allocation failure.
bool applyGaussianBlurGray(const QImage& srcImage, int kernelSize, double sigma, QVector<quint8>& outGray);

#endif // GAUSSIAN_BLUR_H
