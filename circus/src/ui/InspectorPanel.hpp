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
// InspectorPanel.hpp - Right-hand panel that edits whatever is selected.
// =============================================================================
// The panel shows one of four pages, chosen by the canvas selection:
//
//   Nothing selected  -> Diagram page: top module, clock, reset, and the
//                        lists of interfaces and enums (with editors).
//   Module block      -> Module page: type, instance, description, linked HDL
//                        file and the "Open HDL in <IDE>" button.
//   Pin block         -> Pin page: name, bit width, enum type, display format
//                        and live value.
//   Wire              -> Wire page: net name, ports, kind, width, interface,
//                        enum type, display radix and live value.
//
// Edits apply as soon as a field is committed (Enter, focus change, or a
// combo-box pick); there is no separate Apply button.
// =============================================================================

#include "core/Types.hpp"

#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;

namespace circus::ui {

class BlockItem;
class DiagramScene;
class WireItem;

class InspectorPanel : public QWidget {
    Q_OBJECT

public:
    // The panel reads and edits `scene`; it does not own it.
    explicit InspectorPanel(DiagramScene* scene, QWidget* parent = nullptr);

    // Name of the IDE chosen in the toolbar, shown on the Open HDL button.
    void setIdeName(const QString& name);

    // Reloads the page for the current selection.
    void refresh();
    // Updates only the live value readout (called on every cycle change).
    void refreshLiveValue();
    // Focuses and selects the primary name input on the active page (for F2 rename).
    void focusPrimaryNameField();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

Q_SIGNALS:
    // The user pressed "Open Subdiagram" for submodule `blockId`.
    void openSubdiagramRequested(const QString& blockId);
    // The user pressed "Link Existing..." to attach a subdiagram path.
    void linkSubdiagramRequested(const QString& blockId);
    // The user pressed "Clear Link" to remove an explicit childDiagram path.
    void clearSubdiagramRequested(const QString& blockId);
    // The user pressed "Open HDL in <IDE>" for block `blockId`.
    void openSourceRequested(const QString& blockId);
    // The user pressed "Edit FSM State Diagram" / "Convert to FSM" for block `blockId`.
    void editFsmRequested(const QString& blockId);
    // The user pressed "Open Testbench in <IDE>" for block `blockId`.
    void openTestbenchRequested(const QString& blockId);
    // The user pressed "Open Top Testbench in <IDE>" on the Diagram page.
    void openTopTestbenchRequested();

private:
    // ---- Page construction (called once from the constructor) ----
    QWidget* buildDiagramPage();
    QWidget* buildModulePage();
    QWidget* buildPinPage();
    QWidget* buildWirePage();

    // ---- Filling a page from the selected item ----
    // Makes `page` the visible page of the stack.
    void showPage(QWidget* page);
    void showDiagram();
    void showModule(const BlockItem* item);
    void showPin(const BlockItem* item);
    void showWire(const WireItem* item);
    void showWireEnds(const WireItem* item);

    // ---- Writing edits back to the scene ----
    void applyDiagramEdits();
    void applyModuleEdits();
    void applyPinEdits();
    void applyWireEdits();

    // ---- Enum and interface definitions (diagram-level) ----
    // Opens the enum editor for `name` (empty = create a new enum). Returns
    // the saved enum's name, or an empty string when cancelled.
    QString editEnum(const QString& name);
    QString editInterface(const QString& name);
    void removeEnum(const QString& name);
    void removeInterface(const QString& name);
    // After an enum/interface rename, points wires and pins at the new name.
    void renameEnumReferences(const std::string& from, const std::string& to);
    void renameInterfaceReferences(const std::string& from, const std::string& to);

    // ---- Helpers ----
    // Fills an enum combo with "(none)" + every known enum; selects `current`.
    void fillEnumCombo(QComboBox* combo, const std::string& current);
    void fillInterfaceCombo(QComboBox* combo, const std::string& current);
    BlockItem* currentBlock() const;
    WireItem* currentWire() const;
    // Shows `value`/`source` in a live readout pair (or "no waveform").
    void showLiveReadout(QLabel* valueLabel, QLabel* sourceLabel, bool live, const QString& value,
                         const QString& source);

    DiagramScene*   scene_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QString         currentId_;           // Block or wire on screen; empty = diagram
    bool            populating_ = false;  // True while filling fields (ignore edits)
    QString         ideName_ = QStringLiteral("IDE");

    // Diagram page
    QWidget*     diagramPage_ = nullptr;
    QLineEdit*   topEdit_ = nullptr;
    QLineEdit*   clockEdit_ = nullptr;
    QLineEdit*   resetEdit_ = nullptr;
    QCheckBox*   resetLowCheck_ = nullptr;
    QPushButton* openTopTbButton_ = nullptr;
    QListWidget* interfaceList_ = nullptr;
    QListWidget* enumList_ = nullptr;
    QLabel*      diagramStats_ = nullptr;

    // Module page
    QWidget*        modulePage_ = nullptr;
    QLabel*         moduleTitle_ = nullptr;
    QLineEdit*      moduleNameEdit_ = nullptr;
    QLineEdit*      instanceEdit_ = nullptr;
    QComboBox*      moduleShapeCombo_ = nullptr;
    QWidget*        customSvgRow_ = nullptr;
    QLabel*         customSvgLabel_ = nullptr;
    QPushButton*    browseSvgButton_ = nullptr;
    QPlainTextEdit* descriptionEdit_ = nullptr;
    QGroupBox*      subdiagramGroup_ = nullptr;
    QLabel*         subdiagramLabel_ = nullptr;
    QPushButton*    openSubdiagramButton_ = nullptr;
    QPushButton*    linkSubdiagramButton_ = nullptr;
    QPushButton*    clearSubdiagramButton_ = nullptr;
    QLabel*         moduleSourceLabel_ = nullptr;
    QPushButton*    editFsmButton_ = nullptr;
    QPushButton*    openHdlButton_ = nullptr;
    QPushButton*    openModuleTbButton_ = nullptr;

    // Pin page
    QWidget*   pinPage_ = nullptr;
    QLabel*    pinTitle_ = nullptr;
    QLineEdit* pinNameEdit_ = nullptr;
    QSpinBox*  pinWidthSpin_ = nullptr;
    QComboBox* pinEnumCombo_ = nullptr;
    QComboBox* pinFormatCombo_ = nullptr;
    QLabel*    pinLiveValue_ = nullptr;
    QLabel*    pinLiveSource_ = nullptr;

    // Wire page
    QWidget*     wirePage_ = nullptr;
    QLabel*      wireEnds_ = nullptr;
    QGroupBox*   wireGroupBox_ = nullptr;
    QListWidget* wireGroupList_ = nullptr;
    QPushButton* wireGroupToggleBtn_ = nullptr;
    QCheckBox*   wirePinCheck_ = nullptr;
    QLineEdit*   signalEdit_ = nullptr;
    QLineEdit*   sourcePortEdit_ = nullptr;
    QLineEdit*   targetPortEdit_ = nullptr;
    QComboBox*   kindCombo_ = nullptr;
    QSpinBox*    wireWidthSpin_ = nullptr;
    QComboBox*   interfaceCombo_ = nullptr;
    QComboBox*   wireEnumCombo_ = nullptr;
    QComboBox*   formatCombo_ = nullptr;
    QLabel*      wireLiveValue_ = nullptr;
    QLabel*      wireLiveSource_ = nullptr;
    QString      wireGroupPairKey_; // Active (source -> target) bundle key
};

} // namespace circus::ui
