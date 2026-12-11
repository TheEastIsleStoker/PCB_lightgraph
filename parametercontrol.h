#ifndef PARAMETERCONTROL_H
#define PARAMETERCONTROL_H

#include <QObject>
#include <QPointer>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>

/**
 * @brief 为 QSlider（含 RegionSlider）绑定手动数值输入框与 -/+ 步进微调按钮。
 *
 * 设计要点：
 * 1. QSlider 仍为唯一数据源，外部读 value()/setEnabled()/setRange() 均自动同步。
 * 2. 滚轮在未获得焦点时不修改参数，避免在可滚动控制台内滚轮误触改值。
 * 3. 长按 -/+ 按钮通过内置节流定时器连续微调，并触发成对的 onStepBegin/onStepEnd，
 *    使渐进渲染与撤销历史与鼠标拖动滑块保持一致。
 * 4. 在 QSignalBlocker 阻断滑块信号（如导入工程、撤销重做）后，调用 syncFromSlider()
 *    即可立即同步输入框和按钮状态。
 */
class ParameterControlBinder : public QObject {
    Q_OBJECT

public:
    struct Options {
        int step = 1;
        bool inDialog = false;
        std::function<int(int)> normalize;
        std::function<void(QSlider*)> onStepBegin;
        std::function<void(QSlider*)> onStepEnd;
    };

    static ParameterControlBinder* attach(
        const QString& title,
        QSlider* slider,
        QVBoxLayout* parentLayout);

    static ParameterControlBinder* attach(
        const QString& title,
        QSlider* slider,
        QVBoxLayout* parentLayout,
        const Options& options);

    // 当调用方使用 QSignalBlocker 修改 slider->setValue() 后，主动同步输入框和 +/- 按钮状态
    static void syncFromSlider(QSlider* slider);

    // 返回滑块是否正处于鼠标拖动或 -/+ 长按交互中
    static bool isInteracting(const QSlider* slider);

    QLabel* titleLabel() const { return m_titleLabel; }
    QSpinBox* spinBox() const { return m_spinBox; }
    QToolButton* minusButton() const { return m_minusBtn; }
    QToolButton* plusButton() const { return m_plusBtn; }
    bool isStepHeld() const { return m_stepHeld; }

    void syncVisuals();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    ParameterControlBinder(
        const QString& title,
        QSlider* slider,
        QVBoxLayout* parentLayout,
        const Options& options);

    void applyStep(int delta);
    void beginButtonStep(QToolButton* button, int delta);
    void endButtonStep();
    void updateSpinBoxWidth();
    int normalizedValue(int value) const;

    QPointer<QSlider> m_slider;
    QPointer<QLabel> m_titleLabel;
    QPointer<QSpinBox> m_spinBox;
    QPointer<QToolButton> m_minusBtn;
    QPointer<QToolButton> m_plusBtn;

    int m_step = 1;
    std::function<int(int)> m_normalize;
    std::function<void(QSlider*)> m_onStepBegin;
    std::function<void(QSlider*)> m_onStepEnd;

    QTimer m_repeatDelayTimer;
    QTimer m_repeatTimer;
    QPointer<QToolButton> m_activeButton;
    int m_activeDelta = 0;
    bool m_stepHeld = false;
    bool m_pressHandled = false;
};

#endif // PARAMETERCONTROL_H
