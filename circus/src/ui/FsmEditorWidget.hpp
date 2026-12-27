#pragma once

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

// =============================================================================
// FsmEditorWidget.hpp - Complete interactive FSM studio tab inside MainWindow
// =============================================================================
// Combines:
//   - Interactive State Transition Diagram canvas (FsmScene + DiagramView)
//   - Spreadsheet-style Outputs Matrix (Default row + State rows x Outputs)
//   - Live auto-generated 3-Block HDL Diagram (next_state -> FF -> output)
//   - Context-sensitive FSM / State / Transition Inspector
//   - Live syntax-highlighted SystemVerilog preview with Copy & Write .sv
//   - Live VCD simulation active-state highlighting during waveform replay
// =============================================================================

#include "core/Types.hpp"

#include <QString>
#include <QWidget>

#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QToolBar;
class QAction;

namespace circus {
class VcdWaveform;
}

namespace circus::ui {

class DiagramScene;
class DiagramView;
class FsmScene;
class FsmStateItem;
class FsmTransitionItem;

class FsmEditorWidget : public QWidget {
    Q_OBJECT

public:
    explicit FsmEditorWidget(const QString& blockId, QWidget* parent = nullptr);
    ~FsmEditorWidget() override;

    QString blockId() const { return blockId_; }

    // Loads/refreshes the FSM block and its parent diagram context (clock,
    // reset, enums, wires).
    void loadFromBlock(const circus::Diagram& parentDiagram,
                       const circus::DiagramBlock& block);
    // Refreshes parent diagram context / block metadata (e.g. after module
    // rename or clock/reset change) without resetting the FSM canvas or undo stack.
    void syncBlockContext(const circus::Diagram& parentDiagram,
                          const circus::DiagramBlock& block);

    // Current edited FSM specification.
    circus::FsmSpec currentSpec() const;

    // Forwarding actions so MainWindow keyboard shortcuts (Ctrl+Z, Del, Ctrl+A, W, F, Ctrl+0)
    // operate on the active FSM tab instead of the hidden Block Diagram tab.
    bool canUndo() const;
    bool canRedo() const;
    void commitInlineEdit();
    void undo();
    void redo();
    void deleteSelection();
    void selectAll();
    void toggleTransitionMode();
    void fitView();
    void resetZoom();
    double currentZoomFactor() const;

    // Updates active-state highlight and 3-block HDL live values for VCD replay.
    void updateLiveValues(const circus::VcdWaveform& waveform,
                          const std::string& parentScope,
                          uint64_t time,
                          std::optional<uint64_t> prevTime);
    void clearLiveValues();

    // Accessors for testing and MainWindow integration.
    FsmScene* fsmScene() const { return fsmScene_; }
    DiagramScene* threeBlockScene();
    QString generatedSystemVerilog() const;
    int validationErrorCount() const { return validationErrorCount_; }
    bool isSidePanelVisible() const;
    void setSidePanelVisible(bool visible, int tabIndex = -1);

    // Triggers port sync from the current parent diagram wires.
    int syncPortsFromParent(const circus::Diagram& parentDiagram,
                            const circus::DiagramBlock& block);

Q_SIGNALS:
    // Emitted whenever the user edits the FSM (states, transitions, ports, settings).
    void fsmSpecChanged(const QString& blockId, const circus::FsmSpec& newSpec);
    // Emitted when FSM undo/redo stack availability changes.
    void undoRedoChanged();
    // Requests MainWindow to sync ports from the live parent DiagramScene.
    void syncPortsRequested(const QString& blockId);
    // Requests MainWindow to write `<moduleName>.sv` for this FSM.
    void writeSvRequested(const QString& blockId);
    // Status bar notification.
    void statusMessage(const QString& message);
    // Zoom factor changed on the active FSM canvas or 3-Block HDL view.
    void zoomChanged(double factor);
    // Right side panel visibility changed (keeps MainWindow View > Inspector synced).
    void sidePanelVisibilityChanged(bool visible);
    // Number of FSM validation errors changed (for tab badge visibility).
    void validationErrorsChanged(int errorCount);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void buildToolbar(QToolBar* bar);
    QWidget* buildOutputsMatrixTab();
    QWidget* buildInspectorPane();
    QWidget* buildFsmSettingsPage();
    QWidget* buildStatePage();
    QWidget* buildTransitionPage();
    QWidget* buildSvPreviewPane();

    void onSceneModified();
    void onSelectionChanged();
    void refreshInspector();
    void showFsmSettings();
    void showStateProperties(const FsmStateItem* item);
    void showTransitionProperties(const FsmTransitionItem* item);
    void syncInspectorNavButtons();
    void syncSidePanelActions();

    void applyFsmSettingsEdits();
    void applyStateEdits();
    void applyTransitionEdits();

    void removeSelectedTableRows(QTableWidget* table, const std::function<void()>& applyFn);
    void installRightPanelFilters();

    // Floating inline canvas editors & context menus so users never need the right pane.
    void openInlineTransitionEditor(const QString& transitionId);
    void openInlineStateEditor(const QString& stateId);
    void closeInlinePopup(bool commit);
    void showStateContextMenu(const QString& stateId, const QPoint& screenPos);
    void showTransitionContextMenu(const QString& transitionId, const QPoint& screenPos);
    void showCanvasContextMenu(const QPointF& scenePos, const QPoint& screenPos);

    void refreshOutputsMatrix();
    void onOutputsMatrixCellChanged(int row, int col);
    void refreshThreeBlockDiagram();
    void refreshSystemVerilogPreview();
    FsmTransitionItem* firstBrokenTransition() const;
    void updateUndoRedoButtons();

    QPointF nextStatePos() const;
    circus::DiagramBlock currentBlockSnapshot() const;

    QString              blockId_;
    circus::Diagram      parentContext_; // Diagram-level clock/reset/enums/top
    circus::DiagramBlock blockMeta_;     // Module/instance/source metadata

    bool                 populating_ = false;
    bool                 rebuildingMatrix_ = false;
    bool                 applyingInspectorEdit_ = false;
    bool                 threeBlockDirty_ = true;
    bool                 closingInlinePopup_ = false;
    int                  lastSidePanelWidth_ = 400;
    int                  validationErrorCount_ = 0;

    // Toolbar actions
    QAction* addStateAction_ = nullptr;
    QAction* transitionModeAction_ = nullptr;
    QAction* setResetAction_ = nullptr;
    QAction* autoLayoutAction_ = nullptr;
    QAction* showOutputsAction_ = nullptr;
    QAction* syncPortsAction_ = nullptr;
    QAction* fitViewAction_ = nullptr;
    QAction* undoAction_ = nullptr;
    QAction* redoAction_ = nullptr;
    QAction* inspectorPanelAction_ = nullptr;
    QAction* svPanelAction_ = nullptr;

    // Main split layout
    QSplitter*     mainSplitter_ = nullptr;

    // Left views
    QTabWidget*    leftTabs_ = nullptr;
    FsmScene*      fsmScene_ = nullptr;
    DiagramView*   fsmView_ = nullptr;
    QTableWidget*  outputsMatrix_ = nullptr;
    DiagramScene*  threeBlockScene_ = nullptr;
    DiagramView*   threeBlockView_ = nullptr;

    // Floating inline canvas editor (for transition conditions & state renames)
    QFrame*        inlinePopup_ = nullptr;
    QLineEdit*     inlineEdit_ = nullptr;
    QSpinBox*      inlinePrioritySpin_ = nullptr;
    QString        inlineTargetId_;
    bool           inlineIsState_ = false;

    // Right inspector & SV preview
    QTabWidget*     rightTabs_ = nullptr;
    QStackedWidget* inspectorStack_ = nullptr;
    QPushButton*    navFsmBtn_ = nullptr;
    QPushButton*    navStateBtn_ = nullptr;
    QPushButton*    navTransBtn_ = nullptr;
    QWidget*        fsmSettingsPage_ = nullptr;
    QWidget*        statePage_ = nullptr;
    QWidget*        transitionPage_ = nullptr;

    // FSM settings widgets
    QLabel*       fsmHeaderLabel_ = nullptr;
    QLineEdit*    stateTypeEdit_ = nullptr;
    QComboBox*    encodingCombo_ = nullptr;
    QComboBox*    resetKindCombo_ = nullptr;
    QCheckBox*    exposeStateCheck_ = nullptr;
    QTableWidget* inputsTable_ = nullptr;
    QTableWidget* outputsTable_ = nullptr;

    // State properties widgets
    QString       selectedStateId_;
    QLineEdit*    stateNameEdit_ = nullptr;
    QCheckBox*    stateResetCheck_ = nullptr;
    QComboBox*    stateColorCombo_ = nullptr;
    QSpinBox*     stateRadiusSpin_ = nullptr;
    QTableWidget* stateOutputsTable_ = nullptr;

    // Transition properties widgets
    QString         selectedTransitionId_;
    QLabel*         transEndsLabel_ = nullptr;
    QLineEdit*      transCondEdit_ = nullptr;
    QSpinBox*       transPrioritySpin_ = nullptr;
    QDoubleSpinBox* transCtrlXSpin_ = nullptr;
    QDoubleSpinBox* transCtrlYSpin_ = nullptr;
    QTableWidget*   transMealyTable_ = nullptr;

    // Live SV preview widgets
    QLabel*         validationBanner_ = nullptr;
    QPushButton*    removeBrokenEdge_ = nullptr;
    QPlainTextEdit* svPreviewEdit_ = nullptr;
    QPushButton*    copySvBtn_ = nullptr;
    QPushButton*    writeSvBtn_ = nullptr;
};

} // namespace circus::ui
