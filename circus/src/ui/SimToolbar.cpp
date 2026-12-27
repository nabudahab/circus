// =============================================================================
// SimToolbar.cpp - Playback controls for stepping through simulation cycles.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/SimToolbar.hpp"

#include <QComboBox>
#include <QLabel>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QToolButton>

#include <algorithm>
#include <utility>

namespace circus::ui {

SimToolbar::SimToolbar(QWidget* parent) : QToolBar(tr("Simulation"), parent)
{
    // objectName lets QMainWindow::saveState() identify the toolbar.
    setObjectName(QStringLiteral("simulationToolbar"));
    setMovable(false);
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    // ---- Run / load ----
    runButton_ = new QToolButton(this);
    runButton_->setText(tr("Run Verilator"));
    runButton_->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));
    runButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    runButton_->setToolTip(tr("Compile the RTL and testbench with Verilator, run it, and load the VCD"));
    addWidget(runButton_);

    loadButton_ = new QToolButton(this);
    loadButton_->setText(tr("Load VCD..."));
    loadButton_->setIcon(style()->standardIcon(QStyle::SP_DialogOpenButton));
    loadButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    loadButton_->setToolTip(tr("Open an existing .vcd waveform"));
    addWidget(loadButton_);

    addSeparator();

    // ---- Clock selector: cycles are counted on this signal's rising edges ----
    auto* clockLabel = new QLabel(tr("Clock"), this);
    clockLabel->setContentsMargins(4, 0, 4, 0);
    addWidget(clockLabel);
    clockCombo_ = new QComboBox(this);
    clockCombo_->setMinimumContentsLength(14);
    clockCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    clockCombo_->setToolTip(tr("Signal whose rising edges define the cycles"));
    addWidget(clockCombo_);

    addSeparator();

    // ---- Cycle stepping: < slider > spinbox ----
    prevButton_ = new QToolButton(this);
    prevButton_->setText(QStringLiteral("<"));
    prevButton_->setToolTip(tr("Previous cycle (Alt+Left)"));
    prevButton_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Left));
    prevButton_->setAutoRepeat(true); // Hold to keep stepping
    addWidget(prevButton_);

    slider_ = new QSlider(Qt::Horizontal, this);
    slider_->setMinimumWidth(100);
    slider_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    slider_->setToolTip(tr("Drag to scrub through cycles"));
    addWidget(slider_);

    nextButton_ = new QToolButton(this);
    nextButton_->setText(QStringLiteral(">"));
    nextButton_->setToolTip(tr("Next cycle (Alt+Right)"));
    nextButton_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Right));
    nextButton_->setAutoRepeat(true);
    addWidget(nextButton_);

    cycleSpin_ = new QSpinBox(this);
    cycleSpin_->setToolTip(tr("Jump to a cycle"));
    cycleSpin_->setMinimumWidth(70);
    addWidget(cycleSpin_);

    readout_ = new QLabel(this);
    readout_->setObjectName(QStringLiteral("cycleReadout")); // Styled in Theme.cpp
    addWidget(readout_);

    // ---- Connections ----
    // Buttons re-Q_EMIT as our own signals; MainWindow decides what they do.
    connect(runButton_, &QToolButton::clicked, this, &SimToolbar::runVerilatorRequested);
    connect(loadButton_, &QToolButton::clicked, this, &SimToolbar::loadVcdRequested);
    // textActivated fires only on user picks, not on programmatic changes.
    connect(clockCombo_, &QComboBox::textActivated, this, &SimToolbar::clockSignalChanged);
    connect(prevButton_, &QToolButton::clicked, this, [this]() { goToCycle(currentCycle_ - 1); });
    connect(nextButton_, &QToolButton::clicked, this, [this]() { goToCycle(currentCycle_ + 1); });
    connect(slider_, &QSlider::valueChanged, this, &SimToolbar::goToCycle);
    // QSpinBox::valueChanged is overloaded in Qt5 but not in Qt6, so a plain
    // member-function pointer works here.
    connect(cycleSpin_, &QSpinBox::valueChanged, this, &SimToolbar::goToCycle);

    clearCycles();
}

void SimToolbar::setCycles(std::vector<uint64_t> cycleTimes, const QString& timescale)
{
    if (cycleTimes.empty()) {
        clearCycles();
        return;
    }
    cycleTimes_ = std::move(cycleTimes);
    timescale_ = timescale.isEmpty() ? QStringLiteral("1ns") : timescale;

    const int last = std::max(0, static_cast<int>(cycleTimes_.size()) - 1);
    {
        // QSignalBlocker silences the widgets while we set their ranges, so
        // we don't Q_EMIT a burst of cycleChanged() signals.
        const QSignalBlocker blockSlider(slider_);
        const QSignalBlocker blockSpin(cycleSpin_);
        slider_->setRange(0, last);
        cycleSpin_->setRange(0, last);
    }

    slider_->setEnabled(last > 0);
    cycleSpin_->setEnabled(last > 0);

    currentCycle_ = -1; // Force goToCycle(0) to emit
    goToCycle(0);
}

void SimToolbar::clearCycles()
{
    cycleTimes_.clear();
    currentCycle_ = 0;
    {
        const QSignalBlocker blockSlider(slider_);
        const QSignalBlocker blockSpin(cycleSpin_);
        slider_->setRange(0, 0);
        cycleSpin_->setRange(0, 0);
    }
    for (QWidget* w : {static_cast<QWidget*>(prevButton_), static_cast<QWidget*>(nextButton_),
                       static_cast<QWidget*>(slider_), static_cast<QWidget*>(cycleSpin_)}) {
        w->setEnabled(false);
    }
    updateReadout();
}

void SimToolbar::setClockCandidates(const QStringList& names, const QString& current)
{
    const QSignalBlocker block(clockCombo_);
    clockCombo_->clear();
    clockCombo_->addItems(names);
    const int index = clockCombo_->findText(current);
    if (index >= 0) {
        clockCombo_->setCurrentIndex(index);
    }
    clockCombo_->setEnabled(!names.isEmpty());
}

QString SimToolbar::currentClock() const
{
    return clockCombo_->currentText();
}

uint64_t SimToolbar::currentTime() const
{
    return timeAtCycle(currentCycle_).value_or(0);
}

std::optional<uint64_t> SimToolbar::timeAtCycle(int index) const
{
    if (index < 0 || static_cast<size_t>(index) >= cycleTimes_.size()) {
        return std::nullopt;
    }
    return cycleTimes_[static_cast<size_t>(index)];
}

void SimToolbar::setRunning(bool running)
{
    runButton_->setEnabled(!running);
    runButton_->setText(running ? tr("Running...") : tr("Run Verilator"));
}

void SimToolbar::goToCycle(int index)
{
    if (cycleTimes_.empty()) {
        return;
    }
    index = std::clamp(index, 0, static_cast<int>(cycleTimes_.size()) - 1);
    if (index == currentCycle_) {
        return;
    }
    currentCycle_ = index;
    prevButton_->setEnabled(index > 0);
    nextButton_->setEnabled(static_cast<size_t>(index) + 1 < cycleTimes_.size());

    {
        // Keep the slider and spinbox in step without re-entering here.
        const QSignalBlocker blockSlider(slider_);
        const QSignalBlocker blockSpin(cycleSpin_);
        slider_->setValue(index);
        cycleSpin_->setValue(index);
    }
    updateReadout();
    Q_EMIT cycleChanged(index, static_cast<quint64>(currentTime()));
}

void SimToolbar::updateReadout()
{
    if (cycleTimes_.empty()) {
        readout_->setText(tr("No waveform loaded"));
        return;
    }
    // "Cycle 12 / 40  |  t = 125 ns" (cycles shown 0-based, total count last)
    readout_->setText(tr("Cycle %1 / %2  |  t = %3")
                          .arg(currentCycle_)
                          .arg(cycleTimes_.size())
                          .arg(formatTime(currentTime())));
}

QString SimToolbar::formatTime(uint64_t time) const
{
    // A VCD timescale is a multiplier and a unit, e.g. "10 ps": the real
    // time of a VCD timestamp is timestamp * 10 ps.
    static const QRegularExpression pattern(QStringLiteral("^\\s*1(0{0,2})\\s*([a-zA-Z]+)\\s*$"));
    const QRegularExpressionMatch match = pattern.match(timescale_);
    if (!match.hasMatch()) {
        return QString::number(time);
    }
    // Legal multipliers are 1, 10, and 100. Append zeros so large VCD times
    // still display exactly when the converted time exceeds uint64_t.
    return QStringLiteral("%1%2 %3")
        .arg(QString::number(time), time == 0 ? QString() : match.captured(1), match.captured(2));
}

} // namespace circus::ui
