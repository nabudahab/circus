#pragma once

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

// =============================================================================
// SimToolbar.hpp - Simulation playback bar: run, load, and scrub by cycle.
// =============================================================================
//  [Run Verilator] [Load VCD...] | Clock [clk v] | [<] ====o===== [>] [12] |
//  Cycle 12 / 40  |  t = 125 ns
//
// The bar knows nothing about the diagram. It holds the list of clock-cycle
// timestamps and emits cycleChanged() whenever the user moves to a cycle;
// MainWindow forwards that to the scene, which updates every wire and pin.
// =============================================================================

#include <QToolBar>

#include <cstdint>
#include <optional>
#include <vector>

class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;
class QToolButton;

namespace circus::ui {

class SimToolbar : public QToolBar {
    Q_OBJECT

public:
    explicit SimToolbar(QWidget* parent = nullptr);

    // Loads the timestamps of each clock cycle (cycle i happens at
    // cycleTimes[i]) and the VCD timescale (e.g. "1ns", "10ps"). Moves to
    // cycle 0 and emits cycleChanged().
    void setCycles(std::vector<uint64_t> cycleTimes, const QString& timescale);
    // Clears the cycles and disables the scrubbing controls.
    void clearCycles();

    // Fills the clock selector with candidate clock signals and selects
    // `current` without emitting clockSignalChanged().
    void setClockCandidates(const QStringList& names, const QString& current);
    QString currentClock() const;

    int currentCycle() const { return currentCycle_; }
    bool hasCycles() const { return !cycleTimes_.empty(); }
    std::optional<uint64_t> timeAtCycle(int index) const;
    // Moves to `index` (clamped), syncs slider + spinbox + readout, and
    // emits cycleChanged().
    void goToCycle(int index);
    // Timestamp of the current cycle, or 0 when no waveform is loaded.
    uint64_t currentTime() const;

    // Disables the Run button while a simulation is running.
    void setRunning(bool running);

Q_SIGNALS:
    void runVerilatorRequested();
    void loadVcdRequested();
    // The user picked another clock signal to count cycles on.
    void clockSignalChanged(const QString& clockName);
    // The current cycle changed; `timestamp` is in VCD time units.
    void cycleChanged(int cycleIndex, quint64 timestamp);

private:
    void updateReadout();
    // "125 ns" for VCD time `time` under the current timescale.
    QString formatTime(uint64_t time) const;

    QToolButton* runButton_ = nullptr;
    QToolButton* loadButton_ = nullptr;
    QComboBox*   clockCombo_ = nullptr;
    QToolButton* prevButton_ = nullptr;
    QToolButton* nextButton_ = nullptr;
    QSlider*     slider_ = nullptr;
    QSpinBox*    cycleSpin_ = nullptr;
    QLabel*      readout_ = nullptr;

    std::vector<uint64_t> cycleTimes_;
    QString               timescale_ = QStringLiteral("1ns");
    int                   currentCycle_ = 0;
};

} // namespace circus::ui
