#include <QtTest>
#include <QElapsedTimer>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>
#include <limits>

#include "dp_simplify.h"
#include "edgesharpener.h"
#include "gaussian_blur.h"
#include "imageprocessor.h"
#include "layergenerator.h"
#include "ledlayoutengine.h"
#include "parametercontrol.h"
#include "regionmodel.h"

class StabilityAndControlsTests : public QObject {
    Q_OBJECT

private slots:
    void highResImageProcessorAndMasksUseCompactGrayscale8();
    void metalHueWrapsAcrossZeroAnd359();
    void regionOwnerUint32MaxIsRespected();
    void edgeSharpenerHighResAndZeroThresholdSafety();
    void ledLayoutBoundingBoxAndGrayscale8Masks();
    void layerGeneratorTinyAndMonoExportSafety();
    void douglasPeuckerIterativeHandlesLargePolyline();
    void parameterControlManualInputAndStepButtons();
    void parameterControlEnabledSyncAndBlockedSignalSync();
    void parameterControlIgnoresUnfocusedWheel();
    void parameterControlOddKernelNormalization();
};

void StabilityAndControlsTests::highResImageProcessorAndMasksUseCompactGrayscale8() {
    QImage src(4000, 4000, QImage::Format_RGB32);
    QVERIFY(!src.isNull());
    src.fill(qRgb(30, 30, 30));
    // 绘制金色/高光测试区域
    for (int y = 100; y < 300; ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(src.scanLine(y));
        for (int x = 100; x < 300; ++x) {
            line[x] = qRgb(245, 210, 80); // 金色
        }
        for (int x = 400; x < 600; ++x) {
            line[x] = qRgb(240, 240, 240); // 丝印白
        }
    }

    ImageProcessor proc;
    QImage copper, mask, silk, bottom, comp;
    QVector<LEDStrip> leds;

    QElapsedTimer timer;
    timer.start();
    proc.processImage(
        src, 45, 180, 120, 150, 100,
        QStringLiteral("蓝色"), QStringLiteral("沉金 (金黄色)"), false,
        true, true, 20, 65, 80,
        copper, mask, silk, bottom, comp, leds, false, nullptr);
    const qint64 elapsedMs = timer.elapsed();
    qDebug() << "16MP ImageProcessor::processImage took" << elapsedMs << "ms";

    QVERIFY(!copper.isNull());
    QVERIFY(!mask.isNull());
    QVERIFY(!silk.isNull());
    QVERIFY(!bottom.isNull());
    QVERIFY(!comp.isNull());
    QCOMPARE(copper.format(), QImage::Format_Grayscale8);
    QCOMPARE(mask.format(), QImage::Format_Grayscale8);
    QCOMPARE(silk.format(), QImage::Format_Grayscale8);
    QCOMPARE(bottom.format(), QImage::Format_Grayscale8);
    QCOMPARE(copper.constScanLine(150)[150], uchar(255));
    QCOMPARE(silk.constScanLine(150)[450], uchar(255));
    QCOMPARE(copper.constScanLine(10)[10], uchar(0));

    proc.clearCache();
}

void StabilityAndControlsTests::metalHueWrapsAcrossZeroAnd359() {
    // 红金色靠近 0°/359° 时应能跨边界匹配
    const QColor near355 = QColor::fromHsv(355, 200, 220);
    const QColor near5 = QColor::fromHsv(5, 200, 220);
    QVERIFY(ImageProcessor::isMetal(near355, QStringLiteral("沉金 (金黄色)"), 5));
    QVERIFY(ImageProcessor::isMetal(near5, QStringLiteral("沉金 (金黄色)"), 355));
    QVERIFY(!ImageProcessor::isMetal(QColor::fromHsv(180, 200, 220), QStringLiteral("沉金 (金黄色)"), 5));
    // 精确边界色相一致性：RGB(174,200,100) 的 Qt hue=75，距 100 为 25（不应判为金属）
    QVERIFY(!ImageProcessor::isMetal(QColor(174, 200, 100), QStringLiteral("沉金 (金黄色)"), 100));
}

void StabilityAndControlsTests::regionOwnerUint32MaxIsRespected() {
    QImage src(4, 2, QImage::Format_RGB32);
    src.fill(qRgb(150, 150, 150)); // gray = 150

    Regions::RenderContext ctx;
    const quint32 maxId = std::numeric_limits<quint32>::max();
    ctx.owners = QVector<quint32>(8, maxId);
    Regions::Parameters p;
    p[Regions::Silk] = 100; // 150 > 100 -> 应判为丝印
    ctx.parameters.insert(maxId, p);
    ctx.revision = 1;

    ImageProcessor proc;
    QImage copper, mask, silk, bottom, comp;
    proc.processImage(
        src, 45, 220, 120, 150, 100,
        QStringLiteral("蓝色"), QStringLiteral("沉金 (金黄色)"), false,
        false, true, 20, 65, 80,
        copper, mask, silk, bottom, comp, {}, false, &ctx);

    // 第一个像素 (0,0) 也必须命中 UINT32_MAX 区域参数（不能因哨兵值冲突而漏判）
    QCOMPARE(silk.constScanLine(0)[0], uchar(255));
}

void StabilityAndControlsTests::edgeSharpenerHighResAndZeroThresholdSafety() {
    // 1. 全平图像 + Canny low=0, high=0 不能引发全图洪泛死循环或误判全图都是边缘
    QImage flat(512, 512, QImage::Format_RGB32);
    flat.fill(qRgb(128, 128, 128));
    EdgeSharpener sharp;
    const QImage flatMask = sharp.buildEdgeMaskForImage(
        flat, EdgeSharpener::OperationMode::StrokeCanny, 0, 0, true, 5, 1.1);
    QVERIFY(!flatMask.isNull());
    int nonZero = 0;
    for (int y = 0; y < flatMask.height(); ++y) {
        const uchar* row = flatMask.constScanLine(y);
        for (int x = 0; x < flatMask.width(); ++x) {
            if (row[x]) ++nonZero;
        }
    }
    QCOMPARE(nonZero, 0);

    // 2. 16MP 高像素图执行高斯预滤波 + Canny + Laplacian 稳定无崩溃
    QImage hi(4000, 4000, QImage::Format_RGB32);
    hi.fill(qRgb(20, 20, 20));
    for (int y = 1000; y < 2000; ++y) {
        QRgb* row = reinterpret_cast<QRgb*>(hi.scanLine(y));
        for (int x = 1000; x < 2000; ++x) row[x] = qRgb(240, 240, 240);
    }

    QElapsedTimer timer;
    timer.start();
    const QImage cannyMask = sharp.buildEdgeMaskForImage(
        hi, EdgeSharpener::OperationMode::StrokeCanny, 50, 150, true, 5, 1.1);
    const qint64 cannyMs = timer.elapsed();
    qDebug() << "16MP EdgeSharpener Gaussian+Canny took" << cannyMs << "ms";
    QVERIFY(!cannyMask.isNull());
    QCOMPARE(cannyMask.size(), hi.size());

    const QImage lapMask = sharp.buildEdgeMaskForImage(
        hi, EdgeSharpener::OperationMode::EdgeEnhance, 30, 255, true, 5, 1.1);
    QVERIFY(!lapMask.isNull());
    sharp.clearCache();
}

void StabilityAndControlsTests::ledLayoutBoundingBoxAndGrayscale8Masks() {
    QImage comp(4000, 4000, QImage::Format_RGB32);
    comp.fill(qRgb(10, 10, 10));
    QImage copper(4000, 4000, QImage::Format_Grayscale8);
    copper.fill(0);
    copper.scanLine(500)[505] = 255; // 单点铜层遮挡
    QImage bottom(4000, 4000, QImage::Format_Grayscale8);
    bottom.fill(255); // 全部透光

    LEDStrip strip;
    strip.start = QPoint(500, 500);
    strip.end = QPoint(500, 540);
    strip.radius = 60;
    strip.color = QColor(255, 0, 0);

    LEDStrip farCorner;
    farCorner.start = QPoint(3950, 3950);
    farCorner.end = QPoint(3960, 3960);
    farCorner.radius = 60;
    farCorner.color = QColor(0, 0, 255);

    LEDLayoutEngine engine;
    QElapsedTimer timer;
    timer.start();
    engine.renderCompositeWithLEDs(comp, {strip, farCorner}, 60, copper, bottom, true, 220, true);
    qDebug() << "16MP LEDLayoutEngine tiled render (opposite corners) took" << timer.elapsed() << "ms";

    // (505, 500) 有铜层遮挡，红色不应透出；(510, 500) 无遮挡，应明显变红；远角蓝灯生效
    QVERIFY(qRed(comp.pixel(510, 500)) > 100);
    QCOMPARE(qRed(comp.pixel(505, 500)), 10);
    QVERIFY(qBlue(comp.pixel(3945, 3950)) > 100);
}

void StabilityAndControlsTests::layerGeneratorTinyAndMonoExportSafety() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    LayerGenerator gen;

    // 1x1 极小图导出执行锚点补丁不能越界崩溃
    QImage tiny(1, 1, QImage::Format_Grayscale8);
    tiny.fill(0);
    QMap<QString, QImage> tinyLayers;
    gen.generateLayers(tiny, tiny, tiny, tiny, tinyLayers);
    QVERIFY(gen.exportLayersToFiles(tinyLayers, dir.path(), QStringLiteral("TINY"), {}));

    QImage mask(16, 16, QImage::Format_Grayscale8);
    mask.fill(0);
    mask.scanLine(8)[8] = 255;
    QMap<QString, QImage> layers;
    gen.generateLayers(mask, mask, mask, mask, layers);

    QVERIFY(gen.exportLayersToFiles(layers, dir.path(), QStringLiteral("ENIG"), {}));
    const QString copperPath = dir.filePath(QStringLiteral("Top_Copper_ENIG_Inverted.png"));
    QVERIFY(QFile::exists(copperPath));
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("LED_Placement_Reference.png"))));

    // 确认导出的 EDA 锚点符合黑点+白邻域语义
    QImage exported(copperPath);
    QVERIFY(!exported.isNull());
    QCOMPARE(qGray(exported.pixel(0, 0)), 0);
    QCOMPARE(qGray(exported.pixel(0, 1)), 255);
    QCOMPARE(qGray(exported.pixel(1, 0)), 255);
    QCOMPARE(qGray(exported.pixel(15, 15)), 0);
}

void StabilityAndControlsTests::douglasPeuckerIterativeHandlesLargePolyline() {
    QVector<QPoint> pts;
    pts.reserve(50000);
    for (int i = 0; i < 50000; ++i) {
        pts.append(QPoint(i, (i % 100 == 0) ? 20 : 0));
    }
    QVector<QPoint> simplified;
    douglasPeuckerSimplify(pts, 1.0, simplified);
    QVERIFY(simplified.size() >= 2);
    QVERIFY(simplified.size() < pts.size());
}

void StabilityAndControlsTests::parameterControlManualInputAndStepButtons() {
    QWidget host;
    auto* lay = new QVBoxLayout(&host);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, 10);
    slider->setValue(5);

    int beginCount = 0;
    int endCount = 0;
    ParameterControlBinder::Options opts;
    opts.onStepBegin = [&](QSlider*) { ++beginCount; };
    opts.onStepEnd = [&](QSlider*) { ++endCount; };
    auto* binder = ParameterControlBinder::attach(QStringLiteral("测试参数"), slider, lay, opts);
    QVERIFY(binder != nullptr);
    QCOMPARE(binder->spinBox()->value(), 5);

    // 1. 手动输入修改数值
    binder->spinBox()->setValue(8);
    QCOMPARE(slider->value(), 8);

    // 2. 点击 + / - 按钮
    QTest::mouseClick(binder->plusButton(), Qt::LeftButton);
    QCOMPARE(slider->value(), 9);
    QCOMPARE(binder->spinBox()->value(), 9);
    QCOMPARE(beginCount, 1);
    QCOMPARE(endCount, 1);

    QTest::mouseClick(binder->plusButton(), Qt::LeftButton);
    QCOMPARE(slider->value(), 10);
    QCOMPARE(beginCount, 2);
    QCOMPARE(endCount, 2);
    QVERIFY(!binder->plusButton()->isEnabled());
    QVERIFY(binder->minusButton()->isEnabled());

    QTest::mouseClick(binder->minusButton(), Qt::LeftButton);
    QCOMPARE(slider->value(), 9);
    QVERIFY(binder->plusButton()->isEnabled());
}

void StabilityAndControlsTests::parameterControlEnabledSyncAndBlockedSignalSync() {
    QWidget host;
    auto* lay = new QVBoxLayout(&host);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, 100);
    slider->setValue(50);

    auto* binder = ParameterControlBinder::attach(QStringLiteral("联动测试"), slider, lay);
    slider->setEnabled(false);
    QApplication::processEvents();
    QVERIFY(!binder->spinBox()->isEnabled());
    QVERIFY(!binder->minusButton()->isEnabled());
    QVERIFY(!binder->plusButton()->isEnabled());

    slider->setEnabled(true);
    QApplication::processEvents();
    QVERIFY(binder->spinBox()->isEnabled());
    QVERIFY(binder->minusButton()->isEnabled());
    QVERIFY(binder->plusButton()->isEnabled());

    // 模拟 applyProjectArgs / undo 阻断信号后手动同步
    {
        QSignalBlocker blocker(slider);
        slider->setValue(0);
    }
    ParameterControlBinder::syncFromSlider(slider);
    QCOMPARE(binder->spinBox()->value(), 0);
    QVERIFY(!binder->minusButton()->isEnabled());
    QVERIFY(binder->plusButton()->isEnabled());
}

void StabilityAndControlsTests::parameterControlIgnoresUnfocusedWheel() {
    QWidget host;
    auto* lay = new QVBoxLayout(&host);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, 100);
    slider->setValue(50);

    auto* binder = ParameterControlBinder::attach(QStringLiteral("滚轮保护"), slider, lay);
    QVERIFY(!slider->hasFocus());
    QVERIFY(!binder->spinBox()->hasFocus());

    QWheelEvent wheelSlider(
        QPointF(5, 5), QPointF(5, 5), QPoint(0, 0), QPoint(0, 120),
        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(slider, &wheelSlider);
    QCOMPARE(slider->value(), 50);
    QVERIFY(!wheelSlider.isAccepted());

    QWheelEvent wheelSpin(
        QPointF(5, 5), QPointF(5, 5), QPoint(0, 0), QPoint(0, 120),
        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(binder->spinBox(), &wheelSpin);
    QCOMPARE(slider->value(), 50);
    QVERIFY(!wheelSpin.isAccepted());
}

void StabilityAndControlsTests::parameterControlOddKernelNormalization() {
    QWidget host;
    auto* lay = new QVBoxLayout(&host);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(3, 7);
    slider->setValue(5);

    ParameterControlBinder::Options opts;
    opts.step = 2;
    opts.inDialog = true;
    opts.normalize = [](int v) {
        int s = qBound(3, v, 7);
        if ((s % 2) == 0) s = (s >= 5) ? (s + 1) : (s - 1);
        return qBound(3, s, 7);
    };
    auto* binder = ParameterControlBinder::attach(QStringLiteral("高斯核"), slider, lay, opts);

    binder->spinBox()->setValue(4);
    QCOMPARE(slider->value(), 3);
    QCOMPARE(binder->spinBox()->value(), 3);

    binder->spinBox()->setValue(6);
    QCOMPARE(slider->value(), 7);
    QCOMPARE(binder->spinBox()->value(), 7);

    QTest::mouseClick(binder->minusButton(), Qt::LeftButton);
    QCOMPARE(slider->value(), 5);
}

QTEST_MAIN(StabilityAndControlsTests)
#include "tst_stability_and_controls.moc"
