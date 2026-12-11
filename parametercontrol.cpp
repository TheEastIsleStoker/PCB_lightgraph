#include "parametercontrol.h"

#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QStyle>
#include <QWheelEvent>

namespace {
constexpr char kBinderPropName[] = "parameterControlBinder";
constexpr int kRepeatDelayMs = 350;
constexpr int kRepeatIntervalMs = 70;
}

ParameterControlBinder* ParameterControlBinder::attach(
    const QString& title,
    QSlider* slider,
    QVBoxLayout* parentLayout) {
    return attach(title, slider, parentLayout, Options{});
}

ParameterControlBinder* ParameterControlBinder::attach(
    const QString& title,
    QSlider* slider,
    QVBoxLayout* parentLayout,
    const Options& options) {
    if (!slider || !parentLayout) return nullptr;
    return new ParameterControlBinder(title, slider, parentLayout, options);
}

void ParameterControlBinder::syncFromSlider(QSlider* slider) {
    if (!slider) return;
    QObject* obj = slider->property(kBinderPropName).value<QObject*>();
    if (auto* binder = qobject_cast<ParameterControlBinder*>(obj)) {
        binder->syncVisuals();
    }
}

bool ParameterControlBinder::isInteracting(const QSlider* slider) {
    if (!slider) return false;
    if (slider->isSliderDown()) return true;
    QObject* obj = slider->property(kBinderPropName).value<QObject*>();
    if (auto* binder = qobject_cast<ParameterControlBinder*>(obj)) {
        return binder->isStepHeld();
    }
    return false;
}

ParameterControlBinder::ParameterControlBinder(
    const QString& title,
    QSlider* slider,
    QVBoxLayout* parentLayout,
    const Options& options)
    : QObject(slider),
      m_slider(slider),
      m_step(qMax(1, options.step)),
      m_normalize(options.normalize),
      m_onStepBegin(options.onStepBegin),
      m_onStepEnd(options.onStepEnd) {

    slider->setProperty(kBinderPropName, QVariant::fromValue<QObject*>(this));
    slider->setFocusPolicy(Qt::StrongFocus);

    auto* headerLayout = new QHBoxLayout;
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(4);

    m_titleLabel = new QLabel(title);
    m_titleLabel->setWordWrap(true);
    m_titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    m_minusBtn = new QToolButton;
    m_minusBtn->setText(QStringLiteral("-"));
    m_minusBtn->setToolTip(QStringLiteral("减小 (-%1)").arg(m_step));
    m_minusBtn->setAutoRepeat(false);
    m_minusBtn->setFocusPolicy(Qt::ClickFocus);
    m_minusBtn->setFixedSize(24, 24);

    m_spinBox = new QSpinBox;
    m_spinBox->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_spinBox->setAlignment(Qt::AlignCenter);
    m_spinBox->setKeyboardTracking(false);
    m_spinBox->setFocusPolicy(Qt::StrongFocus);
    m_spinBox->setRange(slider->minimum(), slider->maximum());
    m_spinBox->setSingleStep(m_step);
    m_spinBox->setValue(normalizedValue(slider->value()));
    m_spinBox->setToolTip(QStringLiteral("手动输入数值 (%1 ~ %2)，回车确认，Esc 取消")
                              .arg(slider->minimum())
                              .arg(slider->maximum()));
    if (!slider->objectName().isEmpty()) {
        m_spinBox->setObjectName(slider->objectName() + QStringLiteral("_spin"));
        m_minusBtn->setObjectName(slider->objectName() + QStringLiteral("_minus"));
        m_plusBtn = new QToolButton;
        m_plusBtn->setObjectName(slider->objectName() + QStringLiteral("_plus"));
    } else {
        m_plusBtn = new QToolButton;
    }

    m_plusBtn->setText(QStringLiteral("+"));
    m_plusBtn->setToolTip(QStringLiteral("增大 (+%1)").arg(m_step));
    m_plusBtn->setAutoRepeat(false);
    m_plusBtn->setFocusPolicy(Qt::ClickFocus);
    m_plusBtn->setFixedSize(24, 24);

    if (options.inDialog) {
        // 对话框中避免回车误触发微调按钮
        m_minusBtn->setFocusPolicy(Qt::NoFocus);
        m_plusBtn->setFocusPolicy(Qt::NoFocus);
    }

    updateSpinBoxWidth();

    headerLayout->addWidget(m_titleLabel, 1);
    headerLayout->addWidget(m_minusBtn, 0);
    headerLayout->addWidget(m_spinBox, 0);
    headerLayout->addWidget(m_plusBtn, 0);

    parentLayout->addLayout(headerLayout);
    parentLayout->addWidget(slider);

    slider->installEventFilter(this);
    m_spinBox->installEventFilter(this);
    m_minusBtn->installEventFilter(this);
    m_plusBtn->installEventFilter(this);

    m_repeatDelayTimer.setSingleShot(true);
    m_repeatDelayTimer.setInterval(kRepeatDelayMs);
    m_repeatTimer.setInterval(kRepeatIntervalMs);

    connect(&m_repeatDelayTimer, &QTimer::timeout, this, [this]() {
        if (!m_stepHeld || !m_activeButton || !m_activeButton->isEnabled()) {
            endButtonStep();
            return;
        }
        applyStep(m_activeDelta);
        m_repeatTimer.start();
    });
    connect(&m_repeatTimer, &QTimer::timeout, this, [this]() {
        if (!m_stepHeld || !m_activeButton || !m_activeButton->isEnabled()) {
            endButtonStep();
            return;
        }
        applyStep(m_activeDelta);
    });

    connect(m_minusBtn, &QToolButton::pressed, this, [this]() {
        beginButtonStep(m_minusBtn, -m_step);
    });
    connect(m_minusBtn, &QToolButton::released, this, [this]() {
        endButtonStep();
    });
    connect(m_minusBtn, &QToolButton::clicked, this, [this]() {
        // 键盘无障碍触发 clicked 时未走 pressed，做一次离散步进
        if (!m_pressHandled) {
            applyStep(-m_step);
        }
        m_pressHandled = false;
    });

    connect(m_plusBtn, &QToolButton::pressed, this, [this]() {
        beginButtonStep(m_plusBtn, m_step);
    });
    connect(m_plusBtn, &QToolButton::released, this, [this]() {
        endButtonStep();
    });
    connect(m_plusBtn, &QToolButton::clicked, this, [this]() {
        if (!m_pressHandled) {
            applyStep(m_step);
        }
        m_pressHandled = false;
    });

    connect(m_spinBox, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
        if (!m_slider) return;
        const int norm = normalizedValue(val);
        if (norm != val && m_spinBox) {
            QSignalBlocker blocker(m_spinBox);
            m_spinBox->setValue(norm);
        }
        if (m_slider->value() != norm) {
            m_slider->setValue(norm);
        } else {
            syncVisuals();
        }
    });

    connect(slider, &QSlider::valueChanged, this, [this](int) {
        syncVisuals();
    });

    connect(slider, &QSlider::rangeChanged, this, [this](int minVal, int maxVal) {
        if (m_spinBox) {
            QSignalBlocker blocker(m_spinBox);
            m_spinBox->setRange(minVal, maxVal);
            m_spinBox->setToolTip(QStringLiteral("手动输入数值 (%1 ~ %2)，回车确认，Esc 取消")
                                      .arg(minVal)
                                      .arg(maxVal));
            updateSpinBoxWidth();
        }
        syncVisuals();
    });

    syncVisuals();
}

int ParameterControlBinder::normalizedValue(int value) const {
    if (!m_slider) return value;
    int v = qBound(m_slider->minimum(), value, m_slider->maximum());
    if (m_normalize) {
        v = qBound(m_slider->minimum(), m_normalize(v), m_slider->maximum());
    }
    return v;
}

void ParameterControlBinder::applyStep(int delta) {
    if (!m_slider || !m_slider->isEnabled()) return;
    const int target = normalizedValue(m_slider->value() + delta);
    if (target != m_slider->value()) {
        m_slider->setValue(target);
    } else {
        syncVisuals();
    }
}

void ParameterControlBinder::beginButtonStep(QToolButton* button, int delta) {
    if (!m_slider || !m_slider->isEnabled() || !button || !button->isEnabled()) return;
    endButtonStep();
    m_pressHandled = true;
    m_stepHeld = true;
    m_activeButton = button;
    m_activeDelta = delta;
    if (m_onStepBegin) m_onStepBegin(m_slider);
    applyStep(delta);
    if (m_stepHeld && m_activeButton && m_activeButton->isEnabled()) {
        m_repeatDelayTimer.start();
    }
}

void ParameterControlBinder::endButtonStep() {
    m_repeatDelayTimer.stop();
    m_repeatTimer.stop();
    const bool wasHeld = m_stepHeld;
    m_stepHeld = false;
    m_activeButton.clear();
    m_activeDelta = 0;
    if (wasHeld && m_slider && m_onStepEnd) {
        m_onStepEnd(m_slider);
    }
    syncVisuals();
}

void ParameterControlBinder::updateSpinBoxWidth() {
    if (!m_spinBox || !m_slider) return;
    const QString minStr = QString::number(m_slider->minimum());
    const QString maxStr = QString::number(m_slider->maximum());
    const QString sample = (minStr.size() >= maxStr.size()) ? minStr : maxStr;
    const QFontMetrics fm(m_spinBox->font());
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
    const int textW = fm.horizontalAdvance(sample + QStringLiteral("00"));
#else
    const int textW = fm.width(sample + QStringLiteral("00"));
#endif
    const int width = qMax(46, textW + 14);
    m_spinBox->setFixedWidth(width);
    const int btnSide = qMax(22, fm.height() + 6);
    if (m_minusBtn) m_minusBtn->setFixedSize(btnSide, btnSide);
    if (m_plusBtn) m_plusBtn->setFixedSize(btnSide, btnSide);
}

void ParameterControlBinder::syncVisuals() {
    if (!m_slider) return;
    const int val = normalizedValue(m_slider->value());
    const bool enabled = m_slider->isEnabled();

    if (m_spinBox) {
        if (m_spinBox->value() != val) {
            QSignalBlocker blocker(m_spinBox);
            m_spinBox->setValue(val);
        }
        m_spinBox->setEnabled(enabled);
    }
    if (m_titleLabel) {
        m_titleLabel->setEnabled(enabled);
    }
    if (m_minusBtn) {
        const bool canDec = enabled && (val > m_slider->minimum());
        if (!canDec && m_stepHeld && m_activeButton == m_minusBtn) {
            // 长按触达边界时仅停止重复定时器，保留当前按住状态到松手，避免将最后一步拆成独立撤销记录
            m_repeatDelayTimer.stop();
            m_repeatTimer.stop();
        } else {
            m_minusBtn->setEnabled(canDec);
        }
    }
    if (m_plusBtn) {
        const bool canInc = enabled && (val < m_slider->maximum());
        if (!canInc && m_stepHeld && m_activeButton == m_plusBtn) {
            m_repeatDelayTimer.stop();
            m_repeatTimer.stop();
        } else {
            m_plusBtn->setEnabled(canInc);
        }
    }
}

bool ParameterControlBinder::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_slider && (event->type() == QEvent::EnabledChange || event->type() == QEvent::Hide)) {
        if (m_slider && (!m_slider->isEnabled() || !m_slider->isVisible())) {
            endButtonStep();
        }
        syncVisuals();
        return false;
    }

    if (watched == m_spinBox) {
        if (event->type() == QEvent::FontChange || event->type() == QEvent::ApplicationFontChange
            || event->type() == QEvent::StyleChange) {
            updateSpinBoxWidth();
        } else if (event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Escape && m_slider) {
                QSignalBlocker blocker(m_spinBox);
                m_spinBox->setValue(normalizedValue(m_slider->value()));
                m_spinBox->clearFocus();
                return true;
            }
        }
    }

    if ((watched == m_slider || watched == m_spinBox) && event->type() == QEvent::Wheel) {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (widget && !widget->hasFocus()) {
            // 未获得焦点时放行滚轮给外层 QScrollArea，避免滚动控制台时误改参数
            event->ignore();
            return true;
        }
    }

    if ((watched == m_minusBtn || watched == m_plusBtn)
        && (event->type() == QEvent::Hide || event->type() == QEvent::EnabledChange)) {
        if (m_stepHeld && m_activeButton == watched) {
            auto* btn = qobject_cast<QToolButton*>(watched);
            if (!btn || !btn->isEnabled() || !btn->isVisible()) {
                endButtonStep();
            }
        }
    }

    return QObject::eventFilter(watched, event);
}
