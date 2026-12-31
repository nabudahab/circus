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
// MainWindow.hpp - The Circus application window.
// =============================================================================
// QMainWindow provides the standard desktop layout used here:
//
//   +--------------------------------------------------------------+
//   | Menu bar                                                     |
//   | Main toolbar (file, canvas tools, RTL actions, IDE selector) |
//   +----------------------------------------------+---------------+
//   |                                              |               |
//   |  Central widget: DiagramView (the canvas)    |  Inspector    |
//   |                                              |  (dock)       |
//   +----------------------------------------------+---------------+
//   | Problems | Output Log      (tabbed bottom docks)             |
//   +--------------------------------------------------------------+
//   | Simulation toolbar (run, load VCD, clock, cycle scrubber)    |
//   | Status bar                                                   |
//   +--------------------------------------------------------------+
//
// MainWindow owns the application state that is not part of the diagram:
// the open file, the RTL source list, the loaded waveform and the IDE choice.
// Slow work (slang elaboration, Verilator) runs on a background thread so
// the window stays responsive.
// =============================================================================

#include "core/IdeLauncher.hpp"
#include "core/SlangFrontend.hpp"
#include "core/TestbenchFinder.hpp"
#include "core/Types.hpp"
#include "core/VcdWaveform.hpp"
#include "ui/Theme.hpp"

#include <QMainWindow>
#include <QStringList>

#include <atomic>
#include <functional>
#include <optional>
#include <vector>

class QAction;
class QComboBox;
class QDockWidget;
class QFrame;
class QHBoxLayout;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QThread;
class QToolBar;
class QToolButton;

namespace circus::ui {

class BlockItem;
class DiagramScene;
class DiagramView;
class FsmEditorWidget;
class InspectorPanel;
class SimToolbar;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Opens a `.circus.json` diagram, or a project folder (loads the first
    // `*.circus.json` in it and collects its RTL files). Used for the
    // command-line argument. Pass an error string for noninteractive loading.
    bool openPath(const QString& path, QString* errorOut = nullptr);

    // Loads a `.vcd` waveform file directly (also usable from `--vcd`).
    bool loadVcd(const QString& path, QString* errorOut = nullptr);
    // Jumps the cycle scrubber to `cycleIndex` (clamped to valid range).
    void goToCycle(int cycleIndex);
    // Selects a block or wire by its ID (e.g. `w_alu_op` or `b_alu`).
    bool selectElement(const QString& id);
    // Opens (or focuses) the FSM State Diagram editor tab for `blockId`.
    FsmEditorWidget* openFsmEditor(const QString& blockId);

    // ---- Nested module drill-down ----
    // Opens the subdiagram for submodule `blockId`. When no existing file is
    // found and `interactive` is true, asks whether to generate from RTL, link
    // an existing file, create a blank subdiagram, or open HDL in the IDE.
    bool openSubdiagram(const QString& blockId, bool interactive = true);
    // Creates a blank subdiagram for `blockId`, seeded with parent-connected pins.
    bool createBlankSubdiagram(const QString& blockId);
    // Generates a subdiagram for `blockId` from RTL via slang (background thread).
    void generateSubdiagramFromRtl(const QString& blockId);
    // Navigates up one level in the module hierarchy.
    bool navigateUp();
    // Navigates back to `targetDepth` (0 = root diagram).
    bool navigateToHierarchyDepth(int targetDepth);
    int hierarchyDepth() const { return static_cast<int>(hierarchyStack_.size()); }
    QString activeWaveformScopePath() const;
    QString currentTopModule() const;

    // Generates the Controls help text dynamically from live QAction shortcuts.
    QString controlsHelpText() const;

protected:
    // Asks to save unsaved changes and waits for a running task on close.
    void closeEvent(QCloseEvent* event) override;
    // Ensures single-key canvas shortcuts only fire when a QGraphicsView has focus.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // ---- Window construction ----
    void createCentralArea();
    void createActions();
    void createMenus();
    void createToolbars();
    void updateMainToolbarWidth();
    void createDocks();
    void createStatusBar();
    void connectSignals();

    // ---- File ----
    void newDiagram();
    void openDiagram();
    bool saveDiagram();
    bool saveDiagramAs();
    bool loadDiagramFile(const QString& path, QString* errorOut = nullptr);
    bool writeDiagramFile(const QString& path);
    // Returns false if the user cancelled (unsaved changes kept on screen).
    bool maybeSave();
    void setCurrentFile(const QString& path);
    // Folder used as the starting point of file dialogs.
    QString projectDir() const;

    // ---- RTL sources ----
    void chooseRtlSources();
    // Makes sure there are RTL files to work on; offers to pick them.
    bool ensureRtlSources();
    // All .sv/.v files under `dir`, packages first (skips build folders).
    QStringList collectRtlFiles(const QString& dir) const;
    // All directories under `dir` that contain .vh/.svh/.h header files.
    QStringList collectIncludeDirs(const QString& dir) const;
    // Resolves a diagram-relative or absolute path against `baseDir` (default: projectDir()).
    QString resolveProjectPath(const std::string& raw, const QString& baseDir = QString()) const;
    // Resolves relative `loc.file` against `projectDir()`.
    circus::SourceLocation resolveSourceLocation(const circus::SourceLocation& loc) const;
    // Resolves explicit `diagram.rtlFiles` when present, else scans `baseDir`.
    QStringList effectiveRtlFilesForDiagram(const circus::Diagram& diagram, const QString& baseDir) const;
    // RTL files plus any extra `diagram.simFiles` (deduplicated).
    QStringList effectiveSimFiles() const;
    // Explicit `diagram.includeDirs` plus auto-discovered header folders.
    std::vector<std::string> effectiveIncludeDirs(const QStringList& extraFiles = {}) const;
    // Sorts files so packages (`*_pkg.sv`) come first, as Verilator needs.
    static QStringList orderRtlFiles(QStringList files);
    // Searches `files` (or `rtlFiles_`) for `module <name>` and returns its location.
    circus::SourceLocation findModuleDeclarationInFiles(const std::string& moduleName,
                                                        const QStringList& files) const;
    circus::SourceLocation findModuleDeclaration(const std::string& moduleName) const;
    // Links every module block without a source to its declaration.
    int linkBlocksToRtl();
    std::vector<std::string> rtlFilesAsStd() const;
    static std::vector<std::string> toStdStringList(const QStringList& files);

    // ---- Edit ----
    void undoEdit();
    void redoEdit();
    void updateUndoRedoActions();

    // ---- Hierarchy navigation ----
    struct HierarchyFrame {
        circus::Diagram diagram;
        QString         filePath;
        bool            modified = false;
        QStringList     rtlFiles;
        QString         selectedBlockId;
        std::string     instanceName;
        std::string     moduleName;
        std::string     parentTopModule;
    };

    void enterSubdiagram(const QString& blockId, const circus::Diagram& childDiagram,
                         const QString& childFilePath, bool markChildModified);
    bool confirmDiscardModifiedAncestors(size_t fromDepth, const QString& actionText);
    void clearHierarchyStack();
    void updateBreadcrumbBar();
    void refreshSubdiagramBadges();
    void linkSubdiagram(const QString& blockId);
    void setSubdiagramLink(BlockItem* item, const QString& path);
    void clearSubdiagram(const QString& blockId);
    std::string subdiagramLookupBasePath() const;
    QStringList gatherRtlFilesForBlock(const circus::DiagramBlock& block) const;
    void invalidateRtlCacheIfStale();

    // ---- Canvas ----
    QPointF nextBlockCenter() const;
    void addBlockAtViewCenter(circus::BlockKind kind);
    void addRegisterAtViewCenter();
    void addCombAtViewCenter();
    void addFsmAtViewCenter();
    void closeAllFsmTabs();
    void syncOpenFsmTabsWithScene();
    QString fsmTabTitle(const FsmEditorWidget& editor, const circus::DiagramBlock& block) const;
    FsmEditorWidget* activeFsmEditor() const;
    void onFsmSpecEdited(const QString& blockId, const circus::FsmSpec& newSpec);
    void onFsmSyncPortsRequested(const QString& blockId);
    void onFsmWriteSvRequested(const QString& blockId);
    void updateOpenFsmTabsLiveValues(int cycleIndex, uint64_t timestamp);
    void onWireModeChanged(bool enabled);

    // ---- RTL and verification ----
    void generateRtl();
    void importFromRtlFiles();
    void importFromRtlFolder();
    void importFromRtl(const QStringList& files);
    void checkMismatches();

    // ---- Simulation ----
    void runVerilator();
    void loadVcdDialog();
    void clearWaveform();
    // Recounts cycles on the selected clock and refreshes the scrubber.
    void recomputeCycles();
    void onCycleChanged(int cycleIndex, quint64 timestamp);
    QString simulationWorkDir() const;

    // ---- View settings ----
    void applyViewAppearance(ThemeMode mode, UiScale scale);
    void restoreViewSettings();

    // ---- IDE ----
    void populateIdes();
    circus::IdeInfo currentIde() const;
    void openBlockSource(const QString& blockId);
    void openSelectedOrTopHdl();
    void openTopTestbench();
    void openBlockTestbench(const QString& blockId);
    void openModuleTestbench(const std::string& moduleName,
                             const circus::SourceLocation& moduleSource = {});
    void populateTestbenchMenu();
    std::vector<circus::TestbenchMatch> discoverTestbenches() const;
    std::vector<std::string> testbenchSearchDirs(
        const circus::SourceLocation& extraSource = {}) const;
    void openLocation(const circus::SourceLocation& location);

    // ---- Problems and log ----
    void showFindings(const std::vector<circus::Finding>& findings);
    // Replaces the Problems list with one informational line.
    // Says that slang is missing and returns true if that is why `result` failed.
    bool reportMissingSlang(const circus::ElaborateResult& result);
    void showProblemsNote(const QString& text, bool isError);
    void onProblemClicked(QListWidgetItem* item);
    void onProblemDoubleClicked(QListWidgetItem* item);
    void log(const QString& text);
    // Logs a multi-line tool output under a heading.
    void logBlock(const QString& heading, const QString& text);
    void showLog();

    // ---- Background tasks ----
    // Runs `work` on a worker thread, then `onDone` back on the GUI thread.
    // `work` must not touch any widget. Only one task runs at a time.
    void runInBackground(const QString& busyText, std::function<void()> work,
                         std::function<void()> onDone);
    void setBusy(bool busy, const QString& text = QString());

    // ---- Widgets (all owned through Qt parent-child relationships) ----
    QTabWidget*     centralTabs_ = nullptr;
    DiagramScene*   scene_ = nullptr;
    DiagramView*    view_ = nullptr;
    QFrame*         breadcrumbBar_ = nullptr;
    QPushButton*    breadcrumbUpButton_ = nullptr;
    QHBoxLayout*    breadcrumbTrailLayout_ = nullptr;
    QLabel*         breadcrumbScopeLabel_ = nullptr;
    InspectorPanel* inspector_ = nullptr;
    SimToolbar*     simToolbar_ = nullptr;
    QDockWidget*    inspectorDock_ = nullptr;
    QDockWidget*    problemsDock_ = nullptr;
    QDockWidget*    logDock_ = nullptr;
    QListWidget*    problemsList_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    QComboBox*      ideCombo_ = nullptr;
    QToolBar*       mainToolbar_ = nullptr;
    QToolButton*    openHdlButton_ = nullptr;
    QToolButton*    openTestbenchButton_ = nullptr;
    QLabel*         zoomLabel_ = nullptr;

    // ---- Actions (menu and toolbar entries) ----
    QAction* newAction_ = nullptr;
    QAction* openAction_ = nullptr;
    QAction* saveAction_ = nullptr;
    QAction* saveAsAction_ = nullptr;
    QAction* rtlSourcesAction_ = nullptr;
    QAction* quitAction_ = nullptr;
    QAction* undoAction_ = nullptr;
    QAction* redoAction_ = nullptr;
    QAction* deleteAction_ = nullptr;
    QAction* selectAllAction_ = nullptr;
    QAction* addModuleAction_ = nullptr;
    QAction* addRegisterAction_ = nullptr;
    QAction* addCombAction_ = nullptr;
    QAction* addFsmAction_ = nullptr;
    QAction* addInputAction_ = nullptr;
    QAction* addOutputAction_ = nullptr;
    QAction* wireModeAction_ = nullptr;
    QAction* fitViewAction_ = nullptr;
    QAction* resetZoomAction_ = nullptr;
    QAction* navigateUpAction_ = nullptr;
    QAction* generateAction_ = nullptr;
    QAction* importFilesAction_ = nullptr;
    QAction* importFolderAction_ = nullptr;
    QAction* checkAction_ = nullptr;
    QAction* runSimAction_ = nullptr;
    QAction* loadVcdAction_ = nullptr;
    QAction* openTopTbAction_ = nullptr;
    QMenu*   openTestbenchMenu_ = nullptr;
    QAction* controlsAction_ = nullptr;
    QAction* aboutAction_ = nullptr;
    // View settings actions
    QAction* darkThemeAction_ = nullptr;
    QAction* lightThemeAction_ = nullptr;
    QAction* uiScaleSmallAction_ = nullptr;
    QAction* uiScaleNormalAction_ = nullptr;
    QAction* uiScaleLargeAction_ = nullptr;
    QAction* uiScaleXLargeAction_ = nullptr;
    QAction* showGridAction_ = nullptr;
    QAction* spotlightWiresAction_ = nullptr;
    QAction* showBusRailsAction_ = nullptr;
    QAction* toggleInspectorAction_ = nullptr;
    QAction* closeTabAction_ = nullptr;
    // Actions disabled while a background task runs.
    QList<QAction*> busyActions_;

    // ---- Application state ----
    QString                         currentFile_;  // Empty for an unsaved diagram
    QStringList                     rtlFiles_;     // RTL sources for check and simulation
    std::vector<HierarchyFrame>     hierarchyStack_;
    std::optional<circus::RtlDesign> cachedRtlDesign_;
    QStringList                     cachedRtlFiles_;
    std::vector<circus::IdeInfo>    ides_;
    circus::VcdWaveform          waveform_;     // The scene keeps a pointer to it
    bool                         waveformLoaded_ = false;
    bool                         blockInspectorWasVisible_ = true;
    bool                         onFsmTab_ = false;
    uint64_t                     diagramRevision_ = 0;
    QThread*                     worker_ = nullptr; // Running background task
    std::atomic<bool>            cancelRequested_{false};
};

} // namespace circus::ui
