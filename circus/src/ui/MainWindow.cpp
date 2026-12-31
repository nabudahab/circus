// =============================================================================
// MainWindow.cpp - Menus, toolbars, docks and the RTL / simulation workflows.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/MainWindow.hpp"

#include "core/DiagramIO.hpp"
#include "core/FsmGenerator.hpp"
#include "core/MismatchChecker.hpp"
#include "core/RtlGenerator.hpp"
#include "core/SlangFrontend.hpp"
#include "core/VerilatorSim.hpp"
#include "ui/DiagramItems.hpp"
#include "ui/DiagramScene.hpp"
#include "ui/DiagramView.hpp"
#include "ui/FsmEditorWidget.hpp"
#include "ui/FsmScene.hpp"
#include "ui/InspectorPanel.hpp"
#include "ui/SimToolbar.hpp"
#include "ui/Theme.hpp"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QDockWidget>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStatusBar>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTextStream>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <exception>
#include <map>
#include <memory>

namespace circus::ui {

namespace {

// Extra data stored on each Problems list row.
constexpr int kRoleElementId = Qt::UserRole;      // Block or wire id to select
constexpr int kRoleFile = Qt::UserRole + 1;       // RTL file to open
constexpr int kRoleLine = Qt::UserRole + 2;       // 1-based RTL line

const QString kDiagramSuffix = QStringLiteral(".circus.json");

// Screenshot commands have no user to dismiss a modal error dialog.
bool reportLoadError(QWidget* parent, const QString& title, const QString& message, QString* errorOut)
{
    if (errorOut) {
        *errorOut = message;
    } else {
        QMessageBox::warning(parent, title, message);
    }
    return false;
}

QString toQ(const std::string& text)
{
    return QString::fromStdString(text);
}

// "path/to/file.sv:12"
QString describeLocation(const circus::SourceLocation& location)
{
    return QStringLiteral("%1:%2").arg(toQ(location.file)).arg(location.line);
}

} // namespace

// =============================================================================
// Construction
// =============================================================================

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    // The scene holds the diagram; the view shows it inside a tab bar that
    // stays hidden until the user opens an FSM state diagram tab.
    scene_ = new DiagramScene(this);
    view_ = new DiagramView(scene_, this);
    createCentralArea();

    createActions();
    createMenus();
    createToolbars();
    createDocks();
    createStatusBar();
    connectSignals();
    populateIdes();
    restoreViewSettings();

    resize(1440, 900);
    setCurrentFile(QString());
    showProblemsNote(tr("Check not run yet. Use RTL > Check Mismatches."), false);
    log(tr("Circus ready. Draw a diagram, or use RTL > Import from RTL to start from code."));
    if (qApp != nullptr) {
        qApp->installEventFilter(this);
    }
}

MainWindow::~MainWindow()
{
    if (qApp != nullptr) {
        qApp->removeEventFilter(this);
    }
    // Signal any running Verilator process to terminate immediately, then wait.
    cancelRequested_.store(true);
    if (worker_ != nullptr && worker_->isRunning()) {
        worker_->wait();
    }
    if (worker_ != nullptr) {
        QApplication::restoreOverrideCursor();
    }
    // Detach the scene from our `waveform_` member and disconnect selection
    // signals BEFORE C++ destroys `waveform_` (which happens before Qt's
    // ~QMainWindow() deletes child QObjects like `scene_` and `inspector_`).
    if (scene_ != nullptr) {
        scene_->disconnect();
        scene_->clearLiveValues();
    }
}

void MainWindow::createCentralArea()
{
    auto* container = new QWidget(this);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Hierarchy breadcrumb bar: shown only while drilled into a submodule.
    breadcrumbBar_ = new QFrame(container);
    breadcrumbBar_->setObjectName(QStringLiteral("hierarchyBreadcrumbBar"));
    breadcrumbBar_->setFrameShape(QFrame::StyledPanel);
    auto* barLayout = new QHBoxLayout(breadcrumbBar_);
    barLayout->setContentsMargins(8, 4, 8, 4);
    barLayout->setSpacing(6);

    breadcrumbUpButton_ = new QPushButton(tr("← Up"), breadcrumbBar_);
    breadcrumbUpButton_->setObjectName(QStringLiteral("breadcrumbUpButton"));
    breadcrumbUpButton_->setProperty("secondary", true);
    breadcrumbUpButton_->setToolTip(tr("Return to the parent module diagram (Alt+Up)"));
    barLayout->addWidget(breadcrumbUpButton_);

    auto* trailHost = new QWidget(breadcrumbBar_);
    breadcrumbTrailLayout_ = new QHBoxLayout(trailHost);
    breadcrumbTrailLayout_->setContentsMargins(0, 0, 0, 0);
    breadcrumbTrailLayout_->setSpacing(4);
    barLayout->addWidget(trailHost);

    barLayout->addStretch(1);

    breadcrumbScopeLabel_ = new QLabel(breadcrumbBar_);
    breadcrumbScopeLabel_->setObjectName(QStringLiteral("breadcrumbScopeLabel"));
    breadcrumbScopeLabel_->setFont(monospaceFont(8.5));
    breadcrumbScopeLabel_->setVisible(false);
    barLayout->addWidget(breadcrumbScopeLabel_);

    breadcrumbBar_->setVisible(false);
    layout->addWidget(breadcrumbBar_);

    centralTabs_ = new QTabWidget(container);
    centralTabs_->setObjectName(QStringLiteral("centralTabs"));
    centralTabs_->setTabsClosable(true);
    centralTabs_->setTabBarAutoHide(true);
    centralTabs_->setDocumentMode(true);
    centralTabs_->addTab(view_, tr("Block Diagram"));
    if (QTabBar* tb = centralTabs_->tabBar()) {
        tb->setTabButton(0, QTabBar::RightSide, nullptr);
        tb->setTabButton(0, QTabBar::LeftSide, nullptr);
    }
    layout->addWidget(centralTabs_, 1);
    setCentralWidget(container);
}

void MainWindow::createActions()
{
    // A QAction is one command that can appear in menus and toolbars at the
    // same time, with one shortcut, one enabled state and one handler.
    auto makeAction = [this](const QString& text, const QKeySequence& shortcut,
                             const QString& tip) {
        auto* action = new QAction(text, this);
        if (!shortcut.isEmpty()) {
            action->setShortcut(shortcut);
        }
        action->setToolTip(shortcut.isEmpty()
                               ? tip
                               : QStringLiteral("%1 (%2)").arg(tip, shortcut.toString(QKeySequence::NativeText)));
        action->setStatusTip(tip);
        return action;
    };
    QStyle* s = style();

    // ---- File ----
    newAction_ = makeAction(tr("&New Diagram"), QKeySequence::New, tr("Start an empty diagram"));
    newAction_->setObjectName(QStringLiteral("newDiagramAction"));
    newAction_->setIcon(s->standardIcon(QStyle::SP_FileIcon));
    openAction_ = makeAction(tr("&Open..."), QKeySequence::Open, tr("Open a .circus.json diagram"));
    openAction_->setIcon(s->standardIcon(QStyle::SP_DialogOpenButton));
    saveAction_ = makeAction(tr("&Save"), QKeySequence::Save, tr("Save the diagram"));
    saveAction_->setObjectName(QStringLiteral("saveDiagramAction"));
    saveAction_->setIcon(s->standardIcon(QStyle::SP_DialogSaveButton));
    saveAsAction_ = makeAction(tr("Save &As..."), QKeySequence::SaveAs, tr("Save the diagram to a new file"));
    rtlSourcesAction_ = makeAction(tr("Set RTL &Sources..."), QKeySequence(),
                                   tr("Choose the SystemVerilog files used for checks and simulation"));
    quitAction_ = makeAction(tr("&Quit"), QKeySequence::Quit, tr("Close Circus"));

    // ---- Edit ----
    undoAction_ = makeAction(tr("&Undo"), QKeySequence::Undo, tr("Undo the last diagram change"));
    undoAction_->setObjectName(QStringLiteral("undoAction"));
    undoAction_->setEnabled(false);
    redoAction_ = makeAction(tr("&Redo"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z),
                             tr("Redo the previously undone diagram change"));
    redoAction_->setShortcuts({QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z),
                               QKeySequence(Qt::CTRL | Qt::Key_Y)});
    redoAction_->setObjectName(QStringLiteral("redoAction"));
    redoAction_->setEnabled(false);

    // Delete/Backspace on the canvas is handled by the scene (so typing in
    // Inspector fields is never mistaken for a delete). The menu entry is
    // here for discoverability.
    deleteAction_ = makeAction(tr("&Delete Selected\tDel"), QKeySequence(),
                               tr("Delete the selected blocks and wires"));
    selectAllAction_ = makeAction(tr("Select &All"), QKeySequence::SelectAll, tr("Select every block and wire"));

    // ---- Canvas ----
    addModuleAction_ = makeAction(tr("Add &Module"), QKeySequence(Qt::Key_M), tr("Add a module instance block"));
    addRegisterAction_ = makeAction(tr("Add &Register"), QKeySequence(Qt::Key_R),
                                    tr("Add a sequential register (always_ff) block"));
    addCombAction_ = makeAction(tr("Add &Combinational"), QKeySequence(Qt::Key_C),
                                tr("Add a combinational logic (always_comb) block"));
    addFsmAction_ = makeAction(tr("Add &FSM"), QKeySequence(Qt::SHIFT | Qt::Key_F),
                               tr("Add a Finite State Machine module with a visual state-transition generator"));
    addFsmAction_->setObjectName(QStringLiteral("addFsmAction"));
    addInputAction_ = makeAction(tr("Add &Input Pin"), QKeySequence(Qt::Key_I), tr("Add a top-level input pin"));
    addOutputAction_ = makeAction(tr("Add &Output Pin"), QKeySequence(Qt::Key_O), tr("Add a top-level output pin"));
    wireModeAction_ = makeAction(tr("Draw &Wire"), QKeySequence(Qt::Key_W),
                                 tr("Click a source block, then a target block, to connect them"));
    wireModeAction_->setCheckable(true); // Toggle: stays pressed while active
    fitViewAction_ = makeAction(tr("&Fit View"), QKeySequence(Qt::Key_F), tr("Zoom to show the whole diagram"));
    resetZoomAction_ = makeAction(tr("&Reset Zoom"), QKeySequence(Qt::CTRL | Qt::Key_0), tr("Zoom to 100%"));
    navigateUpAction_ = makeAction(tr("Navigate &Up to Parent Module"),
                                   QKeySequence(Qt::ALT | Qt::Key_Up),
                                   tr("Return to the parent module diagram"));
    navigateUpAction_->setObjectName(QStringLiteral("navigateUpAction"));
    navigateUpAction_->setEnabled(false);

    // ---- RTL & verification ----
    generateAction_ = makeAction(tr("&Generate RTL..."), QKeySequence(Qt::CTRL | Qt::Key_G),
                                 tr("Write SystemVerilog skeletons and a testbench from the diagram"));
    importFilesAction_ = makeAction(tr("&Import from RTL Files..."), QKeySequence(Qt::CTRL | Qt::Key_I),
                                    tr("Build a diagram from SystemVerilog files (elaborated with slang)"));
    importFolderAction_ = makeAction(tr("Import from RTL &Folder..."), QKeySequence(),
                                     tr("Build a diagram from every SystemVerilog file in a folder"));
    checkAction_ = makeAction(tr("&Check Mismatches"), QKeySequence(Qt::Key_F5),
                              tr("Compare the diagram with the elaborated RTL"));
    checkAction_->setIcon(s->standardIcon(QStyle::SP_DialogApplyButton));

    // ---- Simulation ----
    runSimAction_ = makeAction(tr("&Run Verilator"), QKeySequence(Qt::CTRL | Qt::Key_R),
                               tr("Simulate the testbench with Verilator and load the waveform"));
    loadVcdAction_ = makeAction(tr("&Load VCD..."), QKeySequence(Qt::CTRL | Qt::Key_L),
                                tr("Open an existing VCD waveform"));
    openTopTbAction_ = makeAction(tr("Open &Top Testbench"), QKeySequence(Qt::CTRL | Qt::Key_T),
                                  tr("Open the top-level module's testbench in the chosen IDE"));
    openTopTbAction_->setObjectName(QStringLiteral("openTopTbAction"));

    // ---- View settings ----
    auto* themeGroup = new QActionGroup(this);
    darkThemeAction_ = makeAction(tr("&Dark"), QKeySequence(), tr("Use the dark theme"));
    darkThemeAction_->setObjectName(QStringLiteral("darkThemeAction"));
    darkThemeAction_->setCheckable(true);
    lightThemeAction_ = makeAction(tr("&Light"), QKeySequence(), tr("Use the light theme"));
    lightThemeAction_->setObjectName(QStringLiteral("lightThemeAction"));
    lightThemeAction_->setCheckable(true);
    themeGroup->addAction(darkThemeAction_);
    themeGroup->addAction(lightThemeAction_);

    auto* scaleGroup = new QActionGroup(this);
    auto makeScaleAction = [&](const QString& label, const QString& objName, const QString& tip) {
        QAction* act = makeAction(label, QKeySequence(), tip);
        act->setObjectName(objName);
        act->setCheckable(true);
        scaleGroup->addAction(act);
        return act;
    };
    uiScaleSmallAction_ = makeScaleAction(tr("Small (90%)"), QStringLiteral("uiScaleSmallAction"),
                                          tr("Use a compact UI font size (90%)"));
    uiScaleNormalAction_ = makeScaleAction(tr("Normal (100%)"), QStringLiteral("uiScaleNormalAction"),
                                           tr("Use the default UI font size (100%)"));
    uiScaleLargeAction_ = makeScaleAction(tr("Large (115%)"), QStringLiteral("uiScaleLargeAction"),
                                          tr("Use a larger UI font size (115%)"));
    uiScaleXLargeAction_ = makeScaleAction(tr("Extra Large (130%)"), QStringLiteral("uiScaleXLargeAction"),
                                           tr("Use an extra-large UI font size (130%)"));

    showGridAction_ = makeAction(tr("Show Canvas &Grid"), QKeySequence(),
                                 tr("Show or hide the background dot and line grid"));
    showGridAction_->setObjectName(QStringLiteral("showGridAction"));
    showGridAction_->setCheckable(true);
    showGridAction_->setChecked(true);

    spotlightWiresAction_ = makeAction(tr("Spotlight &Selected Wires"), QKeySequence(),
                                       tr("Dim unrelated wires when a block or wire is selected"));
    spotlightWiresAction_->setObjectName(QStringLiteral("spotlightWiresAction"));
    spotlightWiresAction_->setCheckable(true);
    spotlightWiresAction_->setChecked(true);

    showBusRailsAction_ = makeAction(
        tr("Show &Bus Rails Always"), QKeySequence(Qt::Key_B),
        tr("Show long-range control and feedback bus rails even when no block is selected (otherwise shown on click)"));
    showBusRailsAction_->setObjectName(QStringLiteral("showBusRailsAction"));
    showBusRailsAction_->setCheckable(true);
    showBusRailsAction_->setChecked(false);

    toggleInspectorAction_ = makeAction(tr("&Inspector"), QKeySequence(),
                                        tr("Show or hide the Inspector panel for the active tab"));
    toggleInspectorAction_->setObjectName(QStringLiteral("toggleInspectorAction"));
    toggleInspectorAction_->setCheckable(true);
    toggleInspectorAction_->setChecked(true);

    closeTabAction_ = makeAction(tr("&Close FSM Tab"), QKeySequence::Close,
                                 tr("Close the active FSM editor tab"));
    closeTabAction_->setObjectName(QStringLiteral("closeTabAction"));
    closeTabAction_->setEnabled(false);

    // ---- Help ----
    controlsAction_ = makeAction(tr("Canvas &Controls"), QKeySequence(), tr("Mouse and keyboard controls"));
    aboutAction_ = makeAction(tr("&About Circus"), QKeySequence(), tr("About Circus"));

    busyActions_ = {newAction_, openAction_, rtlSourcesAction_, generateAction_, importFilesAction_,
                    importFolderAction_, checkAction_, runSimAction_, loadVcdAction_};
}

void MainWindow::createMenus()
{
    // menuBar() creates the QMenuBar on first use; addMenu() adds a menu.
    QMenu* file = menuBar()->addMenu(tr("&File"));
    file->addActions({newAction_, openAction_, saveAction_, saveAsAction_});
    file->addSeparator();
    file->addAction(closeTabAction_);
    file->addAction(rtlSourcesAction_);
    file->addSeparator();
    file->addAction(quitAction_);

    QMenu* edit = menuBar()->addMenu(tr("&Edit"));
    edit->addActions({undoAction_, redoAction_});
    edit->addSeparator();
    edit->addActions({deleteAction_, selectAllAction_});

    QMenu* canvas = menuBar()->addMenu(tr("&Canvas"));
    canvas->addActions({addModuleAction_, addRegisterAction_, addCombAction_, addFsmAction_,
                        addInputAction_, addOutputAction_});
    canvas->addSeparator();
    canvas->addAction(wireModeAction_);
    canvas->addSeparator();
    canvas->addActions({fitViewAction_, resetZoomAction_});
    canvas->addSeparator();
    canvas->addAction(navigateUpAction_);

    QMenu* rtl = menuBar()->addMenu(tr("&RTL"));
    rtl->addAction(generateAction_);
    rtl->addSeparator();
    rtl->addActions({importFilesAction_, importFolderAction_});
    rtl->addSeparator();
    rtl->addAction(checkAction_);

    QMenu* sim = menuBar()->addMenu(tr("&Simulation"));
    sim->addActions({runSimAction_, loadVcdAction_});
    sim->addSeparator();
    sim->addAction(openTopTbAction_);
    openTestbenchMenu_ = sim->addMenu(tr("Open &Testbench"));
    openTestbenchMenu_->setObjectName(QStringLiteral("openTestbenchMenu"));

    // The View menu holds theme, UI size, canvas toggles, and dock toggles
    // (the dock toggles are appended in createDocks()).
    QMenu* view = menuBar()->addMenu(tr("&View"));
    view->setObjectName(QStringLiteral("viewMenu"));
    QMenu* themeMenu = view->addMenu(tr("&Theme"));
    themeMenu->setObjectName(QStringLiteral("themeMenu"));
    themeMenu->addActions({darkThemeAction_, lightThemeAction_});
    QMenu* scaleMenu = view->addMenu(tr("UI &Size"));
    scaleMenu->setObjectName(QStringLiteral("uiScaleMenu"));
    scaleMenu->addActions({uiScaleSmallAction_, uiScaleNormalAction_,
                           uiScaleLargeAction_, uiScaleXLargeAction_});
    view->addSeparator();
    view->addActions({showGridAction_, spotlightWiresAction_, showBusRailsAction_});
    view->addSeparator();

    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addActions({controlsAction_, aboutAction_});
}

void MainWindow::createToolbars()
{
    // ---- Main toolbar (top) ----
    QToolBar* main = mainToolbar_ = addToolBar(tr("Main"));
    main->setObjectName(QStringLiteral("mainToolbar"));
    main->setMovable(false);
    main->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    main->addActions({newAction_, openAction_, saveAction_});
    main->addSeparator();
    main->addActions({addModuleAction_, addRegisterAction_, addCombAction_, addFsmAction_,
                      addInputAction_, addOutputAction_, wireModeAction_, fitViewAction_});
    main->addSeparator();
    main->addActions({generateAction_, importFilesAction_, checkAction_});

    // A toolbar button shows its action's iconText. The menus keep the full
    // names ("Import from RTL Files..."); the toolbar uses these short ones so
    // the whole row, editor picker included, fits in a narrow window. Each
    // button's tooltip still gives the full description and shortcut.
    newAction_->setIconText(tr("New"));
    addModuleAction_->setIconText(tr("Mod"));
    addRegisterAction_->setIconText(tr("Reg"));
    addCombAction_->setIconText(tr("Comb"));
    addFsmAction_->setIconText(tr("FSM"));
    addInputAction_->setIconText(tr("In"));
    addOutputAction_->setIconText(tr("Out"));
    wireModeAction_->setIconText(tr("Wire"));
    fitViewAction_->setIconText(tr("Fit"));
    generateAction_->setIconText(tr("Gen"));
    importFilesAction_->setIconText(tr("Import"));
    checkAction_->setIconText(tr("Check"));

    // An expanding blank widget pushes the dedicated Code/Open section
    // (HDL, Testbench, and IDE selector) to the right edge of the toolbar.
    auto* spacer = new QWidget(main);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    main->addWidget(spacer);

    main->addSeparator();
    auto* openLabel = new QLabel(tr("Open:"), main);
    openLabel->setContentsMargins(2, 0, 0, 0);
    main->addWidget(openLabel);

    openHdlButton_ = new QToolButton(main);
    openHdlButton_->setObjectName(QStringLiteral("openHdlToolbarButton"));
    openHdlButton_->setText(tr("HDL"));
    openHdlButton_->setProperty("secondary", true);
    openHdlButton_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    openHdlButton_->setToolTip(
        tr("Open the selected module's HDL (or the top-level module's HDL if none is selected)"));
    main->addWidget(openHdlButton_);

    openTestbenchButton_ = new QToolButton(main);
    openTestbenchButton_->setObjectName(QStringLiteral("openTestbenchButton"));
    openTestbenchButton_->setText(tr("Testbench"));
    openTestbenchButton_->setProperty("secondary", true);
    openTestbenchButton_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    openTestbenchButton_->setPopupMode(QToolButton::MenuButtonPopup);
    openTestbenchButton_->setMenu(openTestbenchMenu_);
    openTestbenchButton_->setToolTip(
        tr("Open the top-level testbench (Ctrl+T), or click the arrow to pick an internal module testbench"));
    main->addWidget(openTestbenchButton_);

    ideCombo_ = new QComboBox(main);
    ideCombo_->setObjectName(QStringLiteral("ideCombo"));
    ideCombo_->setToolTip(tr("Editor used when opening HDL or testbenches"));
    // Wide enough for the longest editor name, "System Default".
    ideCombo_->setMinimumContentsLength(11);
    ideCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    main->addWidget(ideCombo_);

    updateMainToolbarWidth();

    // ---- Simulation toolbar (bottom) ----
    simToolbar_ = new SimToolbar(this);
    addToolBar(Qt::BottomToolBarArea, simToolbar_);
}

void MainWindow::updateMainToolbarWidth()
{
    auto setFileButtonStyle = [this](Qt::ToolButtonStyle style) {
        for (QAction* action : {newAction_, openAction_, saveAction_}) {
            if (auto* button = qobject_cast<QToolButton*>(mainToolbar_->widgetForAction(action))) {
                button->setToolButtonStyle(style);
            }
        }
        mainToolbar_->layout()->invalidate();
    };

    // Leave room for the editor picker after changing the application font.
    constexpr int kSmallScreenWidth = 1280;
    setFileButtonStyle(Qt::ToolButtonTextBesideIcon);
    if (mainToolbar_->sizeHint().width() > kSmallScreenWidth) {
        setFileButtonStyle(Qt::ToolButtonIconOnly);
    }
    setMinimumWidth(mainToolbar_->sizeHint().width());
}

void MainWindow::createDocks()
{
    // A QDockWidget is a panel the user can move, float, tab or close.
    // setObjectName() lets Qt remember its position between sessions.

    // ---- Inspector (right) ----
    inspector_ = new InspectorPanel(scene_, this);
    inspectorDock_ = new QDockWidget(tr("Inspector"), this);
    inspectorDock_->setObjectName(QStringLiteral("inspectorDock"));
    inspectorDock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    inspectorDock_->setWidget(inspector_);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock_);

    // ---- Problems (bottom) ----
    problemsList_ = new QListWidget(this);
    problemsList_->setWordWrap(true);
    problemsList_->setToolTip(tr("Click to select the element; double-click to open the RTL line"));
    problemsDock_ = new QDockWidget(tr("Problems"), this);
    problemsDock_->setObjectName(QStringLiteral("problemsDock"));
    problemsDock_->setWidget(problemsList_);
    addDockWidget(Qt::BottomDockWidgetArea, problemsDock_);

    // ---- Output log (bottom, tabbed with Problems) ----
    logView_ = new QPlainTextEdit(this);
    logView_->setReadOnly(true);
    logView_->setFont(monospaceFont(9.0));
    logView_->setMaximumBlockCount(10000); // Drop the oldest lines past this
    logView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    logDock_ = new QDockWidget(tr("Output Log"), this);
    logDock_->setObjectName(QStringLiteral("logDock"));
    logDock_->setWidget(logView_);
    addDockWidget(Qt::BottomDockWidgetArea, logDock_);

    // tabifyDockWidget() stacks the two bottom docks as tabs.
    tabifyDockWidget(problemsDock_, logDock_);
    problemsDock_->raise();
    resizeDocks({problemsDock_}, {180}, Qt::Vertical);
    resizeDocks({inspectorDock_}, {340}, Qt::Horizontal);

    // View menu: unified Inspector toggle routes to the active tab (Block dock or FSM panel).
    if (auto* viewMenu = menuBar()->findChild<QMenu*>(QStringLiteral("viewMenu"))) {
        viewMenu->addAction(toggleInspectorAction_);
        viewMenu->addAction(problemsDock_->toggleViewAction());
        viewMenu->addAction(logDock_->toggleViewAction());
    }
}

void MainWindow::createStatusBar()
{
    // A permanent widget sits at the right of the status bar; temporary
    // messages (showMessage) appear on the left.
    zoomLabel_ = new QLabel(QStringLiteral("100%"), this);
    zoomLabel_->setMinimumWidth(50);
    statusBar()->addPermanentWidget(zoomLabel_);
    statusBar()->showMessage(tr("Ready"), 3000);
}

void MainWindow::connectSignals()
{
    // connect(sender, &Sender::signal, receiver, &Receiver::slot) calls the
    // slot every time the signal is emitted. A lambda can stand in for the
    // slot; the receiver (`this`) then ensures the lambda is disconnected
    // when the window is destroyed.

    // ---- File ----
    connect(newAction_, &QAction::triggered, this, &MainWindow::newDiagram);
    connect(openAction_, &QAction::triggered, this, &MainWindow::openDiagram);
    connect(saveAction_, &QAction::triggered, this, &MainWindow::saveDiagram);
    connect(saveAsAction_, &QAction::triggered, this, &MainWindow::saveDiagramAs);
    connect(rtlSourcesAction_, &QAction::triggered, this, &MainWindow::chooseRtlSources);
    connect(quitAction_, &QAction::triggered, this, &MainWindow::close);

    // ---- Edit ----
    connect(undoAction_, &QAction::triggered, this, &MainWindow::undoEdit);
    connect(redoAction_, &QAction::triggered, this, &MainWindow::redoEdit);
    connect(scene_, &DiagramScene::undoRedoChanged, this, [this]() {
        updateUndoRedoActions();
        refreshSubdiagramBadges();
    });
    connect(deleteAction_, &QAction::triggered, this, [this]() {
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->deleteSelection();
        } else {
            scene_->deleteSelection();
        }
    });
    connect(selectAllAction_, &QAction::triggered, this, [this]() {
        if (auto* line = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
            line->selectAll();
            return;
        }
        if (auto* text = qobject_cast<QPlainTextEdit*>(QApplication::focusWidget())) {
            text->selectAll();
            return;
        }
        if (auto* view = qobject_cast<QAbstractItemView*>(QApplication::focusWidget())) {
            view->selectAll();
            return;
        }
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->selectAll();
            return;
        }
        for (QGraphicsItem* item : scene_->items()) {
            if (item->flags() & QGraphicsItem::ItemIsSelectable) {
                item->setSelected(true);
            }
        }
    });
    connect(closeTabAction_, &QAction::triggered, this, [this]() {
        const int idx = centralTabs_->currentIndex();
        if (idx > 0) {
            Q_EMIT centralTabs_->tabCloseRequested(idx);
        }
    });
    connect(toggleInspectorAction_, &QAction::triggered, this, [this](bool checked) {
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->setSidePanelVisible(checked, checked ? 0 : -1);
        } else if (inspectorDock_ != nullptr) {
            inspectorDock_->setVisible(checked);
            blockInspectorWasVisible_ = checked;
        }
    });
    connect(inspectorDock_, &QDockWidget::visibilityChanged, this, [this]() {
        if (activeFsmEditor() == nullptr) {
            blockInspectorWasVisible_ = !inspectorDock_->isHidden();
            QSignalBlocker b(toggleInspectorAction_);
            toggleInspectorAction_->setChecked(blockInspectorWasVisible_);
        }
    });

    // ---- Canvas ----
    connect(addModuleAction_, &QAction::triggered, this,
            [this]() { addBlockAtViewCenter(circus::BlockKind::Module); });
    connect(addRegisterAction_, &QAction::triggered, this, &MainWindow::addRegisterAtViewCenter);
    connect(addCombAction_, &QAction::triggered, this, &MainWindow::addCombAtViewCenter);
    connect(addFsmAction_, &QAction::triggered, this, &MainWindow::addFsmAtViewCenter);
    connect(centralTabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (index <= 0) return;
        QWidget* w = centralTabs_->widget(index);
        if (auto* editor = qobject_cast<FsmEditorWidget*>(w)) {
            editor->commitInlineEdit();
        }
        centralTabs_->removeTab(index);
        w->deleteLater();
        updateUndoRedoActions();
    });
    connect(centralTabs_, &QTabWidget::currentChanged, this, [this](int) {
        FsmEditorWidget* fsmEd = activeFsmEditor();
        const bool nowFsm = (fsmEd != nullptr);
        if (inspectorDock_ != nullptr && nowFsm != onFsmTab_) {
            if (nowFsm) {
                blockInspectorWasVisible_ = !inspectorDock_->isHidden();
                inspectorDock_->hide();
            } else {
                inspectorDock_->setVisible(blockInspectorWasVisible_);
            }
            onFsmTab_ = nowFsm;
        }
        // Block-diagram-only creation & bus-rail actions stay disabled on FSM tabs.
        const bool onBlockTab = !nowFsm;
        for (QAction* act : {addModuleAction_, addRegisterAction_, addCombAction_, addFsmAction_,
                             addInputAction_, addOutputAction_, showBusRailsAction_}) {
            if (act != nullptr) act->setEnabled(onBlockTab);
        }
        closeTabAction_->setEnabled(nowFsm);
        {
            QSignalBlocker b(toggleInspectorAction_);
            toggleInspectorAction_->setChecked(nowFsm ? fsmEd->isSidePanelVisible()
                                                      : !inspectorDock_->isHidden());
        }
        {
            QSignalBlocker b(wireModeAction_);
            wireModeAction_->setChecked(nowFsm ? fsmEd->fsmScene()->transitionMode()
                                               : scene_->wireMode());
        }
        const double z = nowFsm ? fsmEd->currentZoomFactor() : view_->zoomFactor();
        zoomLabel_->setText(QStringLiteral("%1%").arg(qRound(z * 100.0)));
        updateUndoRedoActions();
    });
    connect(addInputAction_, &QAction::triggered, this,
            [this]() { addBlockAtViewCenter(circus::BlockKind::InputPin); });
    connect(addOutputAction_, &QAction::triggered, this,
            [this]() { addBlockAtViewCenter(circus::BlockKind::OutputPin); });
    connect(wireModeAction_, &QAction::triggered, this, [this](bool checked) {
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->toggleTransitionMode();
            QSignalBlocker b(wireModeAction_);
            wireModeAction_->setChecked(fsmEd->fsmScene()->transitionMode());
        } else {
            scene_->setWireMode(checked);
        }
    });
    connect(scene_, &DiagramScene::wireModeChanged, this, &MainWindow::onWireModeChanged);
    connect(scene_, &DiagramScene::renameRequested, this, [this](const QString&) {
        if (inspectorDock_ != nullptr) {
            inspectorDock_->show();
            inspectorDock_->raise();
            blockInspectorWasVisible_ = true;
        }
        inspector_->focusPrimaryNameField();
    });
    connect(scene_, &DiagramScene::wireContextMenuRequested, this,
            [this](const QString& wireId, const QPoint& screenPos) {
        WireItem* wire = scene_->findWireItem(wireId);
        if (wire == nullptr) return;
        QMenu menu(this);
        QAction* toggleGrp = nullptr;
        if (wire->isGrouped() || scene_->groupWiresFor(wire).size() > 1) {
            const bool expanded = scene_->isGroupExpanded(DiagramScene::pairKeyFor(wire));
            toggleGrp = menu.addAction(expanded ? tr("Collapse Bundle") : tr("Expand Bundle"));
        }
        QAction* delWire = menu.addAction(tr("Delete Wire"));
        QAction* chosen = menu.exec(screenPos);
        if (chosen != nullptr && chosen == toggleGrp) {
            scene_->toggleGroupExpandedForWire(wire);
        } else if (chosen == delWire) {
            scene_->deleteSelection();
        }
    });
    connect(scene_, &DiagramScene::canvasContextMenuRequested, this,
            [this](const QPointF& scenePos, const QPoint& screenPos) {
        QMenu menu(this);
        QAction* addMod = menu.addAction(tr("Add Module Here"));
        QAction* addReg = menu.addAction(tr("Add Register Here"));
        QAction* addComb = menu.addAction(tr("Add Combinational Here"));
        QAction* addFsm = menu.addAction(tr("Add FSM Here"));
        menu.addSeparator();
        QAction* addIn = menu.addAction(tr("Add Input Pin Here"));
        QAction* addOut = menu.addAction(tr("Add Output Pin Here"));
        menu.addSeparator();
        QAction* fit = menu.addAction(tr("Fit View"));
        QAction* chosen = menu.exec(screenPos);
        if (chosen == addMod) scene_->addNewBlock(circus::BlockKind::Module, scenePos);
        else if (chosen == addReg) scene_->addNewRegisterBlock(scenePos);
        else if (chosen == addComb) scene_->addNewCombBlock(scenePos);
        else if (chosen == addFsm) scene_->addNewFsmBlock(scenePos);
        else if (chosen == addIn) scene_->addNewBlock(circus::BlockKind::InputPin, scenePos);
        else if (chosen == addOut) scene_->addNewBlock(circus::BlockKind::OutputPin, scenePos);
        else if (chosen == fit) view_->fitDiagramInView();
    });
    connect(fitViewAction_, &QAction::triggered, this, [this]() {
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->fitView();
        } else {
            view_->fitDiagramInView();
        }
    });
    connect(resetZoomAction_, &QAction::triggered, this, [this]() {
        if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
            fsmEd->resetZoom();
        } else {
            view_->resetZoom();
        }
    });
    connect(navigateUpAction_, &QAction::triggered, this, &MainWindow::navigateUp);
    connect(breadcrumbUpButton_, &QPushButton::clicked, this, &MainWindow::navigateUp);
    connect(view_, &DiagramView::zoomChanged, this, [this](double factor) {
        if (activeFsmEditor() == nullptr) {
            zoomLabel_->setText(QStringLiteral("%1%").arg(qRound(factor * 100.0)));
        }
    });

    // ---- RTL & verification ----
    connect(generateAction_, &QAction::triggered, this, &MainWindow::generateRtl);
    connect(importFilesAction_, &QAction::triggered, this, &MainWindow::importFromRtlFiles);
    connect(importFolderAction_, &QAction::triggered, this, &MainWindow::importFromRtlFolder);
    connect(checkAction_, &QAction::triggered, this, &MainWindow::checkMismatches);

    // ---- Simulation ----
    connect(runSimAction_, &QAction::triggered, this, &MainWindow::runVerilator);
    connect(loadVcdAction_, &QAction::triggered, this, &MainWindow::loadVcdDialog);
    connect(openTopTbAction_, &QAction::triggered, this, &MainWindow::openTopTestbench);
    connect(openTestbenchMenu_, &QMenu::aboutToShow, this, &MainWindow::populateTestbenchMenu);
    connect(openHdlButton_, &QToolButton::clicked, this, &MainWindow::openSelectedOrTopHdl);
    connect(openTestbenchButton_, &QToolButton::clicked, this, &MainWindow::openTopTestbench);
    connect(simToolbar_, &SimToolbar::runVerilatorRequested, this, &MainWindow::runVerilator);
    connect(simToolbar_, &SimToolbar::loadVcdRequested, this, &MainWindow::loadVcdDialog);
    connect(simToolbar_, &SimToolbar::clockSignalChanged, this, &MainWindow::recomputeCycles);
    connect(simToolbar_, &SimToolbar::cycleChanged, this, &MainWindow::onCycleChanged);

    // ---- Scene and Inspector ----
    connect(scene_, &DiagramScene::diagramModified, this, [this]() {
        ++diagramRevision_;
        setWindowModified(true);
        syncOpenFsmTabsWithScene();
    });
    connect(scene_, &DiagramScene::settingsChanged, this, [this]() {
        scene_->setWaveformScopePath(activeWaveformScopePath().toStdString());
        updateBreadcrumbBar();
        syncOpenFsmTabsWithScene();
    });
    connect(scene_, &DiagramScene::statusMessage, this,
            [this](const QString& message) { statusBar()->showMessage(message, 6000); });
    connect(scene_, &DiagramScene::openSubdiagramRequested, this,
            [this](const QString& blockId) { openSubdiagram(blockId, true); });
    connect(scene_, &DiagramScene::openSourceRequested, this, &MainWindow::openBlockSource);
    connect(scene_, &DiagramScene::editFsmRequested, this, &MainWindow::openFsmEditor);
    connect(scene_, &DiagramScene::openTestbenchRequested, this, &MainWindow::openBlockTestbench);
    connect(inspector_, &InspectorPanel::openSubdiagramRequested, this,
            [this](const QString& blockId) { openSubdiagram(blockId, true); });
    connect(inspector_, &InspectorPanel::linkSubdiagramRequested, this, &MainWindow::linkSubdiagram);
    connect(inspector_, &InspectorPanel::clearSubdiagramRequested, this, &MainWindow::clearSubdiagram);
    connect(inspector_, &InspectorPanel::openSourceRequested, this, &MainWindow::openBlockSource);
    connect(inspector_, &InspectorPanel::editFsmRequested, this, &MainWindow::openFsmEditor);
    connect(inspector_, &InspectorPanel::openTestbenchRequested, this, &MainWindow::openBlockTestbench);
    connect(inspector_, &InspectorPanel::openTopTestbenchRequested, this, &MainWindow::openTopTestbench);

    // ---- Problems ----
    connect(problemsList_, &QListWidget::itemClicked, this, &MainWindow::onProblemClicked);
    connect(problemsList_, &QListWidget::itemDoubleClicked, this, &MainWindow::onProblemDoubleClicked);

    // ---- IDE selector: remember the choice across sessions ----
    connect(ideCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || index >= static_cast<int>(ides_.size())) {
            return;
        }
        QSettings().setValue(QStringLiteral("ide"), toQ(ides_[static_cast<size_t>(index)].id));
        inspector_->setIdeName(toQ(ides_[static_cast<size_t>(index)].displayName));
    });

    // ---- View settings ----
    connect(darkThemeAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(ThemeMode::Dark, currentUiScale()); });
    connect(lightThemeAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(ThemeMode::Light, currentUiScale()); });
    connect(uiScaleSmallAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(currentThemeMode(), UiScale::Small); });
    connect(uiScaleNormalAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(currentThemeMode(), UiScale::Normal); });
    connect(uiScaleLargeAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(currentThemeMode(), UiScale::Large); });
    connect(uiScaleXLargeAction_, &QAction::triggered, this,
            [this]() { applyViewAppearance(currentThemeMode(), UiScale::ExtraLarge); });
    connect(showGridAction_, &QAction::toggled, this, [this](bool enabled) {
        scene_->setShowGrid(enabled);
        QSettings().setValue(QStringLiteral("view/showGrid"), enabled);
    });
    connect(spotlightWiresAction_, &QAction::toggled, this, [this](bool enabled) {
        scene_->setSpotlightWires(enabled);
        QSettings().setValue(QStringLiteral("view/spotlightWires"), enabled);
    });
    connect(showBusRailsAction_, &QAction::toggled, this, [this](bool enabled) {
        scene_->setShowAllBusWires(enabled);
    });

    // ---- Help ----
    connect(controlsAction_, &QAction::triggered, this, [this]() {
        QMessageBox::information(this, tr("Canvas Controls"), controlsHelpText());
    });
    connect(aboutAction_, &QAction::triggered, this, [this]() {
        QMessageBox::about(this, tr("About Circus"),
                           tr("<b>Circus</b><br>Block diagrams checked against your RTL, with "
                              "simulation values on every wire.<br><br>Built with Qt %1.")
                               .arg(QString::fromLatin1(qVersion())));
    });
}

// =============================================================================
// File
// =============================================================================

bool MainWindow::openPath(const QString& path, QString* errorOut)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Wait for the running task to finish before opening a project."), 4000);
        return false;
    }
    const QFileInfo info(path);
    if (!info.exists()) {
        return reportLoadError(this, tr("Open"), tr("%1 does not exist.").arg(path), errorOut);
    }

    if (info.isDir()) {
        const QDir dir(info.absoluteFilePath());
        const QStringList diagrams =
            dir.entryList({QStringLiteral("*") + kDiagramSuffix}, QDir::Files, QDir::Name);
        if (diagrams.isEmpty()) {
            rtlFiles_ = collectRtlFiles(dir.absolutePath());
            invalidateRtlCacheIfStale();
            log(tr("Project folder %1: found %2 RTL file(s).").arg(dir.absolutePath()).arg(rtlFiles_.size()));
            log(tr("No %1 file in the folder. Use RTL > Import from RTL to draft one.").arg(kDiagramSuffix));
            return true;
        }
        return loadDiagramFile(dir.filePath(diagrams.first()), errorOut);
    }
    return loadDiagramFile(info.absoluteFilePath(), errorOut);
}

void MainWindow::newDiagram()
{
    if (!maybeSave() || !confirmDiscardModifiedAncestors(0, tr("start a new diagram"))) {
        return;
    }
    clearHierarchyStack();
    closeAllFsmTabs();
    clearWaveform();
    scene_->setWireMode(false);
    scene_->loadDiagram(circus::Diagram{});
    scene_->setRtlEnums({});
    centralTabs_->setTabText(0, tr("Block Diagram"));
    rtlFiles_.clear();
    cachedRtlDesign_.reset();
    cachedRtlFiles_.clear();
    setCurrentFile(QString());
    refreshSubdiagramBadges();
    view_->resetZoom();
    view_->centerOn(0, 0);
    showProblemsNote(tr("Check not run yet."), false);
    log(tr("New diagram."));
}

void MainWindow::openDiagram()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Diagram"), projectDir(),
        tr("Circus diagrams (*%1);;JSON files (*.json);;All files (*)").arg(kDiagramSuffix));
    if (!path.isEmpty()) {
        loadDiagramFile(path);
    }
}

bool MainWindow::loadDiagramFile(const QString& path, QString* errorOut)
{
    if (!maybeSave() || !confirmDiscardModifiedAncestors(0, tr("open another diagram"))) {
        return false;
    }
    circus::Diagram diagram;
    std::string error;
    if (!circus::loadDiagramFromFile(path.toStdString(), diagram, &error)) {
        return reportLoadError(this, tr("Open Diagram"),
                               tr("Could not open %1:\n%2").arg(path, toQ(error)), errorOut);
    }
    clearHierarchyStack();
    closeAllFsmTabs();
    scene_->setRtlEnums({});
    scene_->setWireMode(false);
    scene_->loadDiagram(diagram);
    centralTabs_->setTabText(0, toQ(diagram.topModule.empty() ? "Block Diagram" : diagram.topModule));
    setCurrentFile(path);

    // Pick up explicit RTL files configured on the diagram, or scan beside it.
    const QString diagramDir = QFileInfo(path).absolutePath();
    rtlFiles_ = effectiveRtlFilesForDiagram(diagram, diagramDir);
    cachedRtlDesign_.reset();
    cachedRtlFiles_.clear();
    refreshSubdiagramBadges();
    const std::string scopePath = activeWaveformScopePath().toStdString();
    scene_->setWaveformScopePath(scopePath);
    log(tr("Opened %1 (%2 blocks, %3 wires). RTL sources: %4 file(s).")
            .arg(path)
            .arg(diagram.blocks.size())
            .arg(diagram.wires.size())
            .arg(rtlFiles_.size()));

    // Keep showing the loaded waveform on the new diagram.
    if (simToolbar_->hasCycles()) {
        scene_->updateLiveValues(waveform_, simToolbar_->currentTime());
    }
    showProblemsNote(tr("Check not run yet. Use RTL > Check Mismatches."), false);
    view_->fitDiagramInView();
    return true;
}

bool MainWindow::saveDiagram()
{
    if (currentFile_.isEmpty()) {
        return saveDiagramAs();
    }
    return writeDiagramFile(currentFile_);
}

bool MainWindow::saveDiagramAs()
{
    const QString suggested =
        QDir(projectDir()).filePath(toQ(scene_->settings().topModule) + kDiagramSuffix);
    QString path = QFileDialog::getSaveFileName(
        this, tr("Save Diagram As"), suggested, tr("Circus diagrams (*%1)").arg(kDiagramSuffix),
        nullptr, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) {
        return false;
    }
    if (!path.endsWith(kDiagramSuffix)) {
        if (path.endsWith(QStringLiteral(".json"))) {
            path.chop(5);
        }
        path += kDiagramSuffix;
    }
    const QFileInfo target(path);
    if ((target.exists() || target.isSymLink()) &&
        QMessageBox::question(this, tr("Save Diagram As"),
                              tr("Replace the existing file %1?").arg(path),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return false;
    }
    return writeDiagramFile(path);
}

bool MainWindow::writeDiagramFile(const QString& path)
{
    if (FsmEditorWidget* editor = activeFsmEditor()) {
        editor->commitInlineEdit();
    }
    std::string error;
    if (!circus::saveDiagramToFile(scene_->diagram(), path.toStdString(), &error)) {
        QMessageBox::warning(this, tr("Save Diagram"), tr("Could not save %1:\n%2").arg(path, toQ(error)));
        return false;
    }
    setCurrentFile(path);
    refreshSubdiagramBadges();
    updateBreadcrumbBar();
    statusBar()->showMessage(tr("Saved %1").arg(path), 4000);
    log(tr("Saved %1").arg(path));
    return true;
}

bool MainWindow::maybeSave()
{
    if (FsmEditorWidget* editor = activeFsmEditor()) {
        editor->commitInlineEdit();
    }
    if (!isWindowModified()) {
        return true;
    }
    const auto answer = QMessageBox::question(
        this, tr("Unsaved Changes"), tr("The diagram has unsaved changes. Save them first?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Save) {
        return saveDiagram();
    }
    return answer == QMessageBox::Discard;
}

void MainWindow::setCurrentFile(const QString& path)
{
    currentFile_ = path;
    // "[*]" in the title is replaced by "*" while setWindowModified(true).
    const QString name = path.isEmpty() ? tr("Untitled") : QFileInfo(path).fileName();
    setWindowTitle(tr("%1[*] - Circus").arg(name));
    setWindowModified(false);
}

QString MainWindow::projectDir() const
{
    if (!currentFile_.isEmpty()) {
        return QFileInfo(currentFile_).absolutePath();
    }
    // When viewing an unsaved drilled-down subdiagram, default to the nearest
    // ancestor diagram's folder so Save puts `<module>.circus.json` beside it.
    for (auto it = hierarchyStack_.rbegin(); it != hierarchyStack_.rend(); ++it) {
        if (!it->filePath.isEmpty()) {
            return QFileInfo(it->filePath).absolutePath();
        }
    }
    if (!rtlFiles_.isEmpty()) {
        return QFileInfo(rtlFiles_.first()).absolutePath();
    }
    return QDir::currentPath();
}

// =============================================================================
// RTL sources
// =============================================================================

void MainWindow::chooseRtlSources()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Choose RTL Sources (include the testbench for simulation)"), projectDir(),
        tr("SystemVerilog (*.sv *.svh *.v);;All files (*)"));
    if (files.isEmpty()) {
        return;
    }
    rtlFiles_ = orderRtlFiles(files);
    invalidateRtlCacheIfStale();
    log(tr("RTL sources set (%1 file(s)):\n  %2").arg(rtlFiles_.size()).arg(rtlFiles_.join(QStringLiteral("\n  "))));
    statusBar()->showMessage(tr("%1 RTL file(s) selected.").arg(rtlFiles_.size()), 4000);
}

bool MainWindow::ensureRtlSources()
{
    // Drop files that have disappeared since they were chosen.
    QStringList existing;
    for (const QString& file : rtlFiles_) {
        if (QFileInfo::exists(file)) {
            existing << file;
        }
    }
    rtlFiles_ = existing;
    if (!rtlFiles_.isEmpty()) {
        return true;
    }
    const auto answer = QMessageBox::question(
        this, tr("No RTL Sources"),
        tr("Circus does not know which SystemVerilog files belong to this design yet.\n\n"
           "Choose them now? (Generate RTL and Import from RTL set them automatically.)"));
    if (answer == QMessageBox::Yes) {
        chooseRtlSources();
    }
    return !rtlFiles_.isEmpty();
}

QStringList MainWindow::collectRtlFiles(const QString& dir) const
{
    // Generated output folders are skipped: they hold copies, not sources.
    static const QStringList skippedDirs = {QStringLiteral("build"), QStringLiteral("obj_dir"),
                                            QStringLiteral("node_modules"), QStringLiteral("target")};
    QStringList files;
    QDirIterator it(dir, {QStringLiteral("*.sv"), QStringLiteral("*.v")}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString relative = QDir(dir).relativeFilePath(path);
        bool skip = false;
        for (const QString& part : relative.split(QLatin1Char('/'))) {
            if (part.startsWith(QLatin1Char('.')) || skippedDirs.contains(part)) {
                skip = true;
                break;
            }
        }
        if (!skip) {
            files << QFileInfo(path).absoluteFilePath();
        }
    }
    return orderRtlFiles(files);
}

QStringList MainWindow::collectIncludeDirs(const QString& dir) const
{
    static const QStringList skippedDirs = {QStringLiteral("build"), QStringLiteral("obj_dir"),
                                            QStringLiteral("node_modules"), QStringLiteral("target")};
    QSet<QString> dirs;
    QDirIterator it(dir, {QStringLiteral("*.vh"), QStringLiteral("*.svh"), QStringLiteral("*.h")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString relative = QDir(dir).relativeFilePath(path);
        bool skip = false;
        for (const QString& part : relative.split(QLatin1Char('/'))) {
            if (part.startsWith(QLatin1Char('.')) || skippedDirs.contains(part)) {
                skip = true;
                break;
            }
        }
        if (!skip) {
            dirs.insert(QFileInfo(path).absolutePath());
        }
    }
    QStringList sorted = dirs.values();
    sorted.sort();
    return sorted;
}

QString MainWindow::resolveProjectPath(const std::string& raw, const QString& baseDir) const
{
    const QString q = toQ(raw);
    if (q.isEmpty()) {
        return QString();
    }
    const QFileInfo info(q);
    if (info.isAbsolute()) {
        return info.absoluteFilePath();
    }
    const QString root = baseDir.isEmpty() ? projectDir() : baseDir;
    return QFileInfo(QDir(root).filePath(q)).absoluteFilePath();
}

circus::SourceLocation MainWindow::resolveSourceLocation(const circus::SourceLocation& loc) const
{
    circus::SourceLocation resolved = loc;
    if (!resolved.file.empty()) {
        resolved.file = resolveProjectPath(resolved.file).toStdString();
    }
    return resolved;
}

QStringList MainWindow::effectiveRtlFilesForDiagram(const circus::Diagram& diagram,
                                                    const QString& baseDir) const
{
    if (!diagram.rtlFiles.empty()) {
        QStringList resolved;
        for (const std::string& entry : diagram.rtlFiles) {
            const QString abs = resolveProjectPath(entry, baseDir);
            if (!abs.isEmpty() && !resolved.contains(abs)) {
                resolved << abs;
            }
        }
        if (!resolved.isEmpty()) {
            return resolved;
        }
    }
    return collectRtlFiles(baseDir);
}

QStringList MainWindow::effectiveSimFiles() const
{
    QStringList files = rtlFiles_;
    for (const std::string& entry : scene_->settings().simFiles) {
        const QString abs = resolveProjectPath(entry);
        if (!abs.isEmpty() && !files.contains(abs)) {
            files << abs;
        }
    }
    return files;
}

std::vector<std::string> MainWindow::effectiveIncludeDirs(const QStringList& extraFiles) const
{
    std::vector<std::string> dirs;
    auto addDir = [&](const QString& dirPath) {
        if (dirPath.isEmpty() || !QDir(dirPath).exists()) {
            return;
        }
        const std::string abs = QFileInfo(dirPath).absoluteFilePath().toStdString();
        if (std::find(dirs.begin(), dirs.end(), abs) == dirs.end()) {
            dirs.push_back(abs);
        }
    };

    for (const std::string& inc : scene_->settings().includeDirs) {
        addDir(resolveProjectPath(inc));
    }
    const QString root = projectDir();
    if (!root.isEmpty()) {
        for (const QString& d : collectIncludeDirs(root)) {
            addDir(d);
        }
    }
    auto addParents = [&](const QStringList& files) {
        for (const QString& f : files) {
            addDir(QFileInfo(f).absolutePath());
        }
    };
    addParents(rtlFiles_);
    addParents(extraFiles);
    return dirs;
}

QStringList MainWindow::orderRtlFiles(QStringList files)
{
    // Sort alphabetically for a stable order, then move packages to the
    // front: Verilator needs a package compiled before its users.
    files.sort();
    QStringList packages;
    QStringList others;
    for (const QString& file : files) {
        const QString base = QFileInfo(file).completeBaseName();
        (base.endsWith(QStringLiteral("_pkg")) ? packages : others) << file;
    }
    return packages + others;
}

circus::SourceLocation MainWindow::findModuleDeclarationInFiles(const std::string& moduleName,
                                                                const QStringList& files) const
{
    if (moduleName.empty()) {
        return {};
    }
    // Matches "module alu" at the start of a line, followed by anything
    // that cannot continue the name: space, '(', '#', ';' or end of line.
    const QRegularExpression pattern(QStringLiteral("^\\s*module\\s+%1(?![A-Za-z0-9_$])")
                                         .arg(QRegularExpression::escape(toQ(moduleName))));
    for (const QString& path : files) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        QTextStream stream(&file);
        int lineNumber = 0;
        while (!stream.atEnd()) {
            ++lineNumber;
            if (pattern.match(stream.readLine()).hasMatch()) {
                return {path.toStdString(), lineNumber};
            }
        }
    }
    return {};
}

circus::SourceLocation MainWindow::findModuleDeclaration(const std::string& moduleName) const
{
    return findModuleDeclarationInFiles(moduleName, rtlFiles_);
}

int MainWindow::linkBlocksToRtl()
{
    int linked = 0;
    // Copy the list: updateBlock() leaves membership alone, but the copy
    // keeps the loop obviously safe.
    const QList<BlockItem*> blocks = scene_->blockItems();
    for (BlockItem* item : blocks) {
        circus::DiagramBlock block = item->block();
        if (block.kind != circus::BlockKind::Module) {
            continue;
        }
        const circus::SourceLocation location = findModuleDeclaration(block.moduleName);
        if (location.isValid() &&
            (location.file != block.source.file || location.line != block.source.line)) {
            block.source = location;
            scene_->updateBlock(block);
            ++linked;
        }
    }
    return linked;
}

std::vector<std::string> MainWindow::toStdStringList(const QStringList& files)
{
    std::vector<std::string> result;
    result.reserve(static_cast<size_t>(files.size()));
    for (const QString& file : files) {
        result.push_back(file.toStdString());
    }
    return result;
}

std::vector<std::string> MainWindow::rtlFilesAsStd() const
{
    return toStdStringList(rtlFiles_);
}

// =============================================================================
// Edit (Undo / Redo)
// =============================================================================

void MainWindow::undoEdit()
{
    if (auto* line = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
        const bool inSpinBox = (qobject_cast<QAbstractSpinBox*>(line->parentWidget()) != nullptr);
        if (!inSpinBox && !line->isReadOnly() && line->isModified() && line->isUndoAvailable()) {
            line->undo();
            return;
        }
    }
    if (auto* text = qobject_cast<QPlainTextEdit*>(QApplication::focusWidget())) {
        if (!text->isReadOnly() && text->document()->isUndoAvailable()) {
            text->undo();
            return;
        }
    }
    if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
        if (fsmEd->canUndo()) {
            fsmEd->undo();
            statusBar()->showMessage(tr("Undid last FSM change."), 2500);
        }
        return;
    }
    // Preserve live FSM specs across Block Diagram undo so the FSM tab's own
    // undo stack remains the single owner of FSM content.
    std::map<QString, circus::FsmSpec> liveFsms;
    for (const BlockItem* b : scene_->blockItems()) {
        if (b->block().fsm.has_value()) {
            liveFsms[b->id()] = *b->block().fsm;
        }
    }
    if (scene_->undo()) {
        for (const auto& [id, spec] : liveFsms) {
            if (BlockItem* b = scene_->findBlockItem(id); b != nullptr && b->block().fsm.has_value()) {
                scene_->updateBlockFsmSilent(id, spec);
            }
        }
        statusBar()->showMessage(tr("Undid last change."), 2500);
    }
}

void MainWindow::redoEdit()
{
    if (auto* line = qobject_cast<QLineEdit*>(QApplication::focusWidget())) {
        const bool inSpinBox = (qobject_cast<QAbstractSpinBox*>(line->parentWidget()) != nullptr);
        if (!inSpinBox && !line->isReadOnly() && line->isModified() && line->isRedoAvailable()) {
            line->redo();
            return;
        }
    }
    if (auto* text = qobject_cast<QPlainTextEdit*>(QApplication::focusWidget())) {
        if (!text->isReadOnly() && text->document()->isRedoAvailable()) {
            text->redo();
            return;
        }
    }
    if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
        if (fsmEd->canRedo()) {
            fsmEd->redo();
            statusBar()->showMessage(tr("Redid FSM change."), 2500);
        }
        return;
    }
    std::map<QString, circus::FsmSpec> liveFsms;
    for (const BlockItem* b : scene_->blockItems()) {
        if (b->block().fsm.has_value()) {
            liveFsms[b->id()] = *b->block().fsm;
        }
    }
    if (scene_->redo()) {
        for (const auto& [id, spec] : liveFsms) {
            if (BlockItem* b = scene_->findBlockItem(id); b != nullptr && b->block().fsm.has_value()) {
                scene_->updateBlockFsmSilent(id, spec);
            }
        }
        statusBar()->showMessage(tr("Redid change."), 2500);
    }
}

void MainWindow::updateUndoRedoActions()
{
    if (FsmEditorWidget* fsmEd = activeFsmEditor()) {
        undoAction_->setEnabled(fsmEd->canUndo());
        redoAction_->setEnabled(fsmEd->canRedo());
    } else {
        undoAction_->setEnabled(scene_->canUndo());
        redoAction_->setEnabled(scene_->canRedo());
    }
}

// =============================================================================
// Canvas
// =============================================================================

QPointF MainWindow::nextBlockCenter() const
{
    // mapToScene converts the viewport center (pixels) to scene coordinates.
    QPointF center = view_->mapToScene(view_->viewport()->rect().center());
    // Nudge each new block so repeated adds don't stack exactly.
    const double offset = (scene_->blockItems().size() % 6) * 20.0;
    return center + QPointF(offset, offset);
}

void MainWindow::addBlockAtViewCenter(circus::BlockKind kind)
{
    scene_->addNewBlock(kind, nextBlockCenter());
    view_->setFocus(); // So Delete/Escape go to the canvas next
}

void MainWindow::addRegisterAtViewCenter()
{
    scene_->addNewRegisterBlock(nextBlockCenter());
    view_->setFocus();
}

void MainWindow::addCombAtViewCenter()
{
    scene_->addNewCombBlock(nextBlockCenter());
    view_->setFocus();
}

void MainWindow::addFsmAtViewCenter()
{
    centralTabs_->setCurrentIndex(0);
    BlockItem* item = scene_->addNewFsmBlock(nextBlockCenter());
    view_->setFocus();
    if (item != nullptr) {
        statusBar()->showMessage(
            tr("Added FSM block %1 — double-click it to edit states and transitions.")
                .arg(toQ(item->block().instanceName)),
            6000);
    }
}

void MainWindow::closeAllFsmTabs()
{
    if (centralTabs_ == nullptr) return;
    while (centralTabs_->count() > 1) {
        QWidget* w = centralTabs_->widget(1);
        centralTabs_->removeTab(1);
        delete w;
    }
    updateUndoRedoActions();
}

FsmEditorWidget* MainWindow::activeFsmEditor() const
{
    if (centralTabs_ == nullptr || centralTabs_->currentIndex() <= 0) {
        return nullptr;
    }
    return qobject_cast<FsmEditorWidget*>(centralTabs_->currentWidget());
}

void MainWindow::syncOpenFsmTabsWithScene()
{
    if (centralTabs_ == nullptr || centralTabs_->count() <= 1) return;
    const circus::Diagram diag = scene_->diagram();
    // Iterate backwards so removing closed tabs does not shift lower indices.
    for (int i = centralTabs_->count() - 1; i >= 1; --i) {
        auto* editor = qobject_cast<FsmEditorWidget*>(centralTabs_->widget(i));
        if (editor == nullptr) continue;
        BlockItem* item = scene_->findBlockItem(editor->blockId());
        if (item == nullptr || !item->block().fsm.has_value()) {
            centralTabs_->removeTab(i);
            delete editor;
            continue;
        }
        const QString tabTitle = fsmTabTitle(*editor, item->block());
        if (centralTabs_->tabText(i) != tabTitle) {
            centralTabs_->setTabText(i, tabTitle);
        }
        editor->syncBlockContext(diag, item->block());
    }
    updateUndoRedoActions();
}

QString MainWindow::fsmTabTitle(const FsmEditorWidget& editor, const circus::DiagramBlock& block) const
{
    const QString name = toQ(block.instanceName.empty() ? block.moduleName : block.instanceName);
    return editor.validationErrorCount() > 0 ? tr("%1 [FSM !]").arg(name) : tr("%1 [FSM]").arg(name);
}

FsmEditorWidget* MainWindow::openFsmEditor(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || item->isPin()) {
        return nullptr;
    }

    // If this is a regular module being converted to an FSM, attach a starter spec.
    if (!item->block().fsm.has_value()) {
        circus::DiagramBlock updated = item->block();
        updated.shape = circus::BlockShape::Control;
        updated.fsm = circus::makeDefaultFsmSpec();
        circus::syncFsmPortsFromDiagram(scene_->diagram(), updated, *updated.fsm);
        scene_->updateBlock(updated);
        inspector_->refresh();
        item = scene_->findBlockItem(blockId);
        if (item == nullptr) return nullptr;
    }

    // Reuse an already-open tab for this block if present.
    for (int i = 1; i < centralTabs_->count(); ++i) {
        if (auto* editor = qobject_cast<FsmEditorWidget*>(centralTabs_->widget(i))) {
            if (editor->blockId() == blockId) {
                centralTabs_->setCurrentIndex(i);
                return editor;
            }
        }
    }

    auto* editor = new FsmEditorWidget(blockId, centralTabs_);
    const circus::Diagram diag = scene_->diagram();
    editor->loadFromBlock(diag, item->block());

    connect(editor, &FsmEditorWidget::fsmSpecChanged, this, &MainWindow::onFsmSpecEdited);
    connect(editor, &FsmEditorWidget::undoRedoChanged, this, &MainWindow::updateUndoRedoActions);
    connect(editor, &FsmEditorWidget::syncPortsRequested, this, &MainWindow::onFsmSyncPortsRequested);
    connect(editor, &FsmEditorWidget::writeSvRequested, this, &MainWindow::onFsmWriteSvRequested);
    connect(editor, &FsmEditorWidget::statusMessage, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 6000); });
    connect(editor, &FsmEditorWidget::zoomChanged, this, [this, editor](double factor) {
        if (activeFsmEditor() == editor) {
            zoomLabel_->setText(QStringLiteral("%1%").arg(qRound(factor * 100.0)));
        }
    });
    connect(editor, &FsmEditorWidget::sidePanelVisibilityChanged, this, [this, editor](bool vis) {
        if (activeFsmEditor() == editor) {
            QSignalBlocker b(toggleInspectorAction_);
            toggleInspectorAction_->setChecked(vis);
        }
    });
    connect(editor->fsmScene(), &FsmScene::transitionModeChanged, this, [this, editor](bool on) {
        if (activeFsmEditor() == editor) {
            QSignalBlocker b(wireModeAction_);
            wireModeAction_->setChecked(on);
        }
    });
    connect(editor, &FsmEditorWidget::validationErrorsChanged, this, [this, editor, blockId]() {
        const int tabIdx = centralTabs_->indexOf(editor);
        if (tabIdx <= 0) return;
        if (const BlockItem* block = scene_->findBlockItem(blockId)) {
            centralTabs_->setTabText(tabIdx, fsmTabTitle(*editor, block->block()));
        }
    });

    const int idx = centralTabs_->addTab(editor, fsmTabTitle(*editor, item->block()));
    centralTabs_->setCurrentIndex(idx);
    // The canvas gets its real size only after the tab has been laid out, so
    // fit the state diagram on the next event-loop pass.
    QTimer::singleShot(0, editor, [editor]() { editor->fitView(); });

    if (waveformLoaded_) {
        updateOpenFsmTabsLiveValues(simToolbar_->currentCycle(), simToolbar_->currentTime());
    }
    return editor;
}

void MainWindow::onFsmSpecEdited(const QString& blockId, const circus::FsmSpec& newSpec)
{
    if (scene_->findBlockItem(blockId) == nullptr) return;
    scene_->updateBlockFsmSilent(blockId, newSpec);
    inspector_->refresh();
    ++diagramRevision_;
    setWindowModified(true);
}

void MainWindow::onFsmSyncPortsRequested(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr) return;
    for (int i = 1; i < centralTabs_->count(); ++i) {
        if (auto* editor = qobject_cast<FsmEditorWidget*>(centralTabs_->widget(i))) {
            if (editor->blockId() == blockId) {
                const int added = editor->syncPortsFromParent(scene_->diagram(), item->block());
                statusBar()->showMessage(
                    added > 0
                        ? tr("Synced %1 new port(s) from canvas wires.").arg(added)
                        : tr("All connected canvas wires are already declared on this FSM."),
                    5000);
                return;
            }
        }
    }
}

void MainWindow::onFsmWriteSvRequested(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || !item->block().fsm.has_value()) return;

    const std::string modName = item->block().moduleName.empty() ? "fsm" : item->block().moduleName;
    const QPointer<BlockItem> original = item;
    const QString suggested = QDir(projectDir()).filePath(toQ(modName) + QStringLiteral(".sv"));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Write FSM SystemVerilog"), suggested,
        tr("SystemVerilog Files (*.sv);;All Files (*)"));
    if (path.isEmpty()) return;
    if (!original || !original->block().fsm.has_value()) return;

    std::string err;
    if (!circus::writeFsmModuleSvFile(scene_->diagram(), item->block(), path.toStdString(),
                                      /*overwriteExisting=*/true, &err)) {
        QMessageBox::warning(this, tr("Write FSM SystemVerilog"),
                             tr("Could not write %1:\n%2").arg(path, toQ(err)));
        return;
    }

    // Link block's HDL source and add file to project rtlFiles_ if not present.
    circus::DiagramBlock updated = item->block();
    updated.source = findModuleDeclarationInFiles(modName, {path});
    if (!updated.source.isValid()) updated.source = {path.toStdString(), 1};
    scene_->updateBlock(updated);
    if (!rtlFiles_.contains(path)) {
        rtlFiles_.append(path);
        rtlFiles_ = orderRtlFiles(rtlFiles_);
    }
    inspector_->refresh();
    log(tr("Wrote FSM SystemVerilog: %1").arg(path));
    statusBar()->showMessage(tr("Wrote %1").arg(path), 5000);
}

void MainWindow::updateOpenFsmTabsLiveValues(int cycleIndex, uint64_t timestamp)
{
    if (!simToolbar_->hasCycles() || centralTabs_->count() <= 1) return;
    const auto previous = simToolbar_->timeAtCycle(cycleIndex - 1);
    const std::string scope = activeWaveformScopePath().toStdString();
    for (int i = 1; i < centralTabs_->count(); ++i) {
        if (auto* editor = qobject_cast<FsmEditorWidget*>(centralTabs_->widget(i))) {
            editor->updateLiveValues(waveform_, scope, timestamp, previous);
        }
    }
}

void MainWindow::onWireModeChanged(bool enabled)
{
    // Keep the toolbar button in step (Escape can end wire mode too).
    if (activeFsmEditor() == nullptr) {
        QSignalBlocker b(wireModeAction_);
        wireModeAction_->setChecked(enabled);
    }
    // DiagramView handles Shift+drag rubber-band selection on demand; keep idle dragMode NoDrag.
    view_->setIdleCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
    view_->setDragMode(QGraphicsView::NoDrag);
    if (enabled && activeFsmEditor() == nullptr) {
        view_->setFocus();
    }
}

// =============================================================================
// RTL generation, import and mismatch check
// =============================================================================

void MainWindow::generateRtl()
{
    if (scene_->blockItems().isEmpty()) {
        QMessageBox::information(this, tr("Generate RTL"), tr("Draw some blocks first."));
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Choose a Folder for the Generated SystemVerilog"), projectDir());
    if (dir.isEmpty()) {
        return;
    }

    circus::GenerateOptions options;
    options.outputDir = dir.toStdString();
    options.generateTestbench = true;
    options.overwriteExisting = false; // Never replace hand-written RTL

    // Generation only writes small text files, so it runs right here.
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const circus::GenerateResult result = circus::generateRtlFromDiagram(scene_->diagram(), options);
    QApplication::restoreOverrideCursor();

    if (!result.ok) {
        logBlock(tr("Generate RTL failed"), toQ(result.error));
        QMessageBox::warning(this, tr("Generate RTL"), tr("Generation failed:\n%1").arg(toQ(result.error)));
        return;
    }

    QStringList files;
    QStringList report;
    for (const std::string& file : result.writtenFiles) {
        files << toQ(file);
        report << tr("  wrote    %1").arg(toQ(file));
    }
    for (const std::string& file : result.skippedFiles) {
        files << toQ(file);
        report << tr("  kept     %1 (already exists, not overwritten)").arg(toQ(file));
    }
    logBlock(tr("Generate RTL into %1").arg(dir), report.join(QLatin1Char('\n')));

    // The generated files become the design's RTL sources, and each module
    // block links to the file declaring it.
    rtlFiles_ = orderRtlFiles(files);
    const int linked = linkBlocksToRtl();
    statusBar()->showMessage(tr("Generated %1 file(s), kept %2 existing; linked %3 block(s).")
                                 .arg(result.writtenFiles.size())
                                 .arg(result.skippedFiles.size())
                                 .arg(linked),
                             8000);
}

void MainWindow::importFromRtlFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Import from RTL: choose SystemVerilog files"), projectDir(),
        tr("SystemVerilog (*.sv *.svh *.v);;All files (*)"));
    if (!files.isEmpty()) {
        importFromRtl(orderRtlFiles(files));
    }
}

void MainWindow::importFromRtlFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Import from RTL Folder"), projectDir());
    if (dir.isEmpty()) {
        return;
    }
    const QStringList files = collectRtlFiles(dir);
    if (files.isEmpty()) {
        QMessageBox::information(this, tr("Import from RTL"), tr("No .sv or .v files in %1.").arg(dir));
        return;
    }
    importFromRtl(files);
}

void MainWindow::importFromRtl(const QStringList& files)
{
    bool ok = false;
    const QString top = QInputDialog::getText(
        this, tr("Import from RTL"), tr("Top module (leave empty to let slang pick it):"),
        QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok) {
        return;
    }

    // Everything the worker needs is copied in; results come back through
    // a shared struct that the GUI thread reads after the worker finishes.
    struct ImportJob {
        circus::ElaborateOptions options;
        circus::ElaborateResult  result;
        circus::Diagram          diagram;
    };
    auto job = std::make_shared<ImportJob>();
    job->options.topModule = top.toStdString();
    for (const QString& file : files) {
        job->options.sourceFiles.push_back(file.toStdString());
    }
    job->options.includeDirs = effectiveIncludeDirs(files);

    log(tr("Import: elaborating %1 file(s) with slang...").arg(files.size()));
    runInBackground(
        tr("Elaborating RTL with slang..."),
        [job]() {
            job->result = circus::elaborateRtlWithSlang(job->options);
            if (job->result.ok) {
                job->diagram = circus::diagramFromRtl(job->result.design, job->options.topModule);
            }
        },
        [this, job, files]() {
            if (reportMissingSlang(job->result)) {
                return;
            }
            if (!job->result.ok) {
                logBlock(tr("Import failed: slang reported errors"), toQ(job->result.diagnostics));
                showProblemsNote(tr("Import could not run: slang failed. See the Output Log."), true);
                showLog();
                return;
            }
            if (!job->result.diagnostics.empty()) {
                logBlock(tr("slang messages"), toQ(job->result.diagnostics));
            }
            if (!maybeSave() || !confirmDiscardModifiedAncestors(0, tr("import from RTL"))) {
                statusBar()->showMessage(tr("Import canceled. The current diagram is still open."), 5000);
                return;
            }
            clearHierarchyStack();
            closeAllFsmTabs();
            clearWaveform();
            scene_->setWireMode(false);
            scene_->loadDiagram(job->diagram);
            centralTabs_->setTabText(0, toQ(job->diagram.topModule.empty() ? "Block Diagram" : job->diagram.topModule));
            scene_->setRtlEnums(job->result.design.enums);
            rtlFiles_ = files;
            cachedRtlDesign_ = job->result.design;
            cachedRtlFiles_ = files;
            setCurrentFile(QString());
            setWindowModified(true); // A new, unsaved diagram
            refreshSubdiagramBadges();
            view_->fitDiagramInView();
            showProblemsNote(tr("Imported from RTL. Check not run yet."), false);
            log(tr("Imported top module %1: %2 blocks, %3 wires, %4 interfaces, %5 enums.")
                    .arg(toQ(job->diagram.topModule))
                    .arg(job->diagram.blocks.size())
                    .arg(job->diagram.wires.size())
                    .arg(job->diagram.interfaces.size())
                    .arg(job->diagram.enums.size()));
            statusBar()->showMessage(tr("Imported %1 from RTL. Save it to keep the diagram.")
                                         .arg(toQ(job->diagram.topModule)),
                                     8000);
        });
}

void MainWindow::checkMismatches()
{
    if (!ensureRtlSources()) {
        showProblemsNote(tr("Check not run: no RTL sources chosen."), true);
        return;
    }

    struct CheckJob {
        circus::Diagram              diagram;
        circus::ElaborateOptions     options;
        circus::ElaborateResult      result;
        std::vector<circus::Finding> findings;
    };
    auto job = std::make_shared<CheckJob>();
    const uint64_t revision = diagramRevision_;
    job->diagram = scene_->diagram();
    const std::string elabTop =
        job->diagram.elaborationTop.empty() ? job->diagram.topModule : job->diagram.elaborationTop;
    job->options.topModule = elabTop;
    // Include simFiles when elaborationTop lives in a testbench wrapper (e.g.
    // when topModule has interface ports that slang cannot elaborate standalone).
    QStringList checkFiles = rtlFiles_;
    if (!job->diagram.elaborationTop.empty() &&
        !findModuleDeclarationInFiles(elabTop, checkFiles).isValid()) {
        checkFiles = effectiveSimFiles();
    }
    job->options.sourceFiles = toStdStringList(checkFiles);
    job->options.includeDirs = effectiveIncludeDirs(checkFiles);

    log(tr("Check: elaborating %1 file(s) with slang (top %2)...")
            .arg(checkFiles.size())
            .arg(toQ(elabTop)));
    runInBackground(
        tr("Checking the diagram against the RTL..."),
        [job]() {
            job->result = circus::elaborateRtlWithSlang(job->options);
            if (job->result.ok) {
                job->findings = circus::checkDiagramAgainstRtl(job->diagram, job->result.design);
            }
        },
        [this, job, revision, checkFiles]() {
            if (diagramRevision_ != revision) {
                scene_->clearFindings();
                showProblemsNote(tr("The diagram changed during the check. Run Check Mismatches again."), true);
                return;
            }
            if (!job->result.ok) {
                // Elaboration failed: report the check as not run, never as passed.
                scene_->clearFindings();
                if (reportMissingSlang(job->result)) {
                    return;
                }
                logBlock(tr("Check not run: slang reported errors"), toQ(job->result.diagnostics));
                showProblemsNote(tr("Check not run: slang could not elaborate the RTL. See the Output Log."),
                                 true);
                showLog();
                return;
            }
            cachedRtlDesign_ = job->result.design;
            cachedRtlFiles_ = checkFiles;
            scene_->setRtlEnums(job->result.design.enums);
            scene_->setFindings(job->findings);
            showFindings(job->findings);
            log(tr("Check finished: %n finding(s).", "", static_cast<int>(job->findings.size())));
        });
}

// =============================================================================
// Simulation
// =============================================================================

QString MainWindow::simulationWorkDir() const
{
    // Build output goes under build/circus-sim next to the project, which
    // collectRtlFiles() skips.
    const QString dir = QDir(projectDir()).filePath(QStringLiteral("build/circus-sim"));
    QDir().mkpath(dir);
    return dir;
}

void MainWindow::runVerilator()
{
    if (!ensureRtlSources()) {
        return;
    }
    QStringList simFiles = effectiveSimFiles();
    std::string testbench = scene_->settings().testbench;
    if (testbench.empty()) {
        const circus::TestbenchMatch found = circus::findTestbenchForModule(
            scene_->settings().topModule, toStdStringList(simFiles), testbenchSearchDirs());
        if (found.isValid()) {
            const QString ext = QFileInfo(toQ(found.location.file)).suffix().toLower();
            if (ext == QStringLiteral("sv") || ext == QStringLiteral("v")) {
                testbench = found.testbenchName;
                const QString tbAbs = QFileInfo(toQ(found.location.file)).absoluteFilePath();
                if (!simFiles.contains(tbAbs)) {
                    simFiles << tbAbs;
                }
            }
        }
    }
    if (testbench.empty()) {
        testbench = "tb_" + scene_->settings().topModule;
    }
    if (!findModuleDeclarationInFiles(testbench, simFiles).isValid()) {
        QMessageBox::information(
            this, tr("Run Verilator"),
            tr("No testbench module %1 was found in the RTL/simulation sources.\n\n"
               "Generate RTL writes one, set \"testbench\"/\"simFiles\" in the diagram, "
               "or add your testbench with File > Set RTL Sources.")
                .arg(toQ(testbench)));
        return;
    }

    struct SimJob {
        circus::SimOptions options;
        circus::SimResult  result;
    };
    auto job = std::make_shared<SimJob>();
    job->options.topTestbench = testbench;
    job->options.sourceFiles = toStdStringList(simFiles);
    job->options.includeDirs = effectiveIncludeDirs(simFiles);
    job->options.cancelRequested = &cancelRequested_;
    job->options.workDir = simulationWorkDir().toStdString();

    log(tr("Simulation: building %1 with Verilator in %2...")
            .arg(toQ(testbench), toQ(job->options.workDir)));
    simToolbar_->setRunning(true);
    runInBackground(
        tr("Running Verilator..."),
        [job]() { job->result = circus::runVerilatorSimulation(job->options); },
        [this, job]() {
            logBlock(tr("Verilator output (exit code %1)").arg(job->result.exitCode),
                     toQ(job->result.outputLog));
            if (!job->result.ok) {
                statusBar()->showMessage(tr("Simulation failed. See the Output Log."), 8000);
                showLog();
                return;
            }
            if (job->result.vcdPath.empty()) {
                log(tr("Simulation finished but wrote no VCD. Does the testbench call $dumpfile?"));
                showLog();
                return;
            }
            loadVcd(toQ(job->result.vcdPath));
        });
}

void MainWindow::loadVcdDialog()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Load VCD Waveform"), projectDir(),
                                                      tr("VCD waveforms (*.vcd);;All files (*)"));
    if (!path.isEmpty()) {
        loadVcd(path);
    }
}

bool MainWindow::loadVcd(const QString& path, QString* errorOut)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Wait for the running task to finish before loading a waveform."), 4000);
        return false;
    }
    circus::VcdWaveform fresh;
    std::string error;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = fresh.loadFromFile(path.toStdString(), &error);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        return reportLoadError(this, tr("Load VCD"),
                               tr("Could not read %1:\n%2").arg(path, toQ(error)), errorOut);
    }

    // The scene points at waveform_: detach it before replacing the data.
    scene_->clearLiveValues();
    waveform_ = std::move(fresh);
    waveformLoaded_ = true;

    // Offer every 1-bit signal that looks like a clock; prefer the
    // diagram's clock name.
    const QString clockName = toQ(scene_->settings().clockName);
    QStringList candidates;
    QString preferred;
    for (const circus::VcdSignal& signal : waveform_.signals()) {
        const QString shortName = toQ(signal.shortName);
        const bool looksLikeClock = shortName == clockName || shortName.contains(QStringLiteral("clk"), Qt::CaseInsensitive) ||
                                    shortName.contains(QStringLiteral("clock"), Qt::CaseInsensitive);
        if (signal.width == 1 && looksLikeClock) {
            const QString fullName = toQ(signal.fullName);
            if (!candidates.contains(fullName)) {
                candidates << fullName;
            }
            if (preferred.isEmpty() && shortName == clockName) {
                preferred = fullName;
            }
        }
    }
    if (preferred.isEmpty() && !candidates.isEmpty()) {
        preferred = candidates.first();
    }
    simToolbar_->setClockCandidates(candidates, preferred);

    log(tr("Loaded %1: %2 signals, timescale %3.")
            .arg(path)
            .arg(waveform_.signals().size())
            .arg(toQ(waveform_.timescale())));
    updateBreadcrumbBar();
    recomputeCycles();
    return true;
}

void MainWindow::clearWaveform()
{
    scene_->clearLiveValues();
    waveform_ = {};
    waveformLoaded_ = false;
    simToolbar_->clearCycles();
    simToolbar_->setClockCandidates({}, {});
}

void MainWindow::recomputeCycles()
{
    if (!waveformLoaded_) {
        return;
    }
    const QString clock = simToolbar_->currentClock();
    std::vector<uint64_t> cycles;
    if (!clock.isEmpty()) {
        cycles = waveform_.extractClockCycles(clock.toStdString(), true);
    }
    if (cycles.empty()) {
        // No clock edges: step through every timestamp instead.
        cycles = waveform_.timestamps();
        log(clock.isEmpty() ? tr("No clock signal found; stepping through every timestamp.")
                            : tr("No rising edges on %1; stepping through every timestamp.").arg(clock));
    } else {
        log(tr("%1 cycles on %2.").arg(cycles.size()).arg(clock));
    }
    // setCycles() emits cycleChanged(0, ...), which pushes values to the scene.
    simToolbar_->setCycles(std::move(cycles), toQ(waveform_.timescale()));
    if (!simToolbar_->hasCycles()) {
        scene_->clearLiveValues();
        for (int i = 1; i < centralTabs_->count(); ++i) {
            if (auto* editor = qobject_cast<FsmEditorWidget*>(centralTabs_->widget(i))) {
                editor->clearLiveValues();
            }
        }
    }
}

void MainWindow::onCycleChanged(int cycleIndex, quint64 timestamp)
{
    if (waveformLoaded_) {
        scene_->updateLiveValues(waveform_, static_cast<uint64_t>(timestamp));
        updateOpenFsmTabsLiveValues(cycleIndex, static_cast<uint64_t>(timestamp));
    }
}

void MainWindow::goToCycle(int cycleIndex)
{
    if (waveformLoaded_) {
        simToolbar_->goToCycle(cycleIndex);
    }
}

bool MainWindow::selectElement(const QString& id)
{
    return scene_->selectElement(id) != nullptr;
}

// =============================================================================
// View settings (theme, UI scale, canvas display toggles)
// =============================================================================

void MainWindow::applyViewAppearance(ThemeMode mode, UiScale scale)
{
    QSettings settings;
    settings.setValue(QStringLiteral("view/theme"), themeModeToString(mode));
    settings.setValue(QStringLiteral("view/uiScale"), uiScaleToString(scale));

    if (auto* app = qobject_cast<QApplication*>(QApplication::instance())) {
        applyCircusTheme(*app, mode, scale);
    }
    updateMainToolbarWidth();
    if (logView_ != nullptr) {
        logView_->setFont(monospaceFont(9.0));
    }
    if (scene_ != nullptr) {
        scene_->invalidate(scene_->sceneRect());
    }
    if (view_ != nullptr && view_->viewport() != nullptr) {
        view_->viewport()->update();
    }
    darkThemeAction_->setChecked(mode == ThemeMode::Dark);
    lightThemeAction_->setChecked(mode == ThemeMode::Light);
    uiScaleSmallAction_->setChecked(scale == UiScale::Small);
    uiScaleNormalAction_->setChecked(scale == UiScale::Normal);
    uiScaleLargeAction_->setChecked(scale == UiScale::Large);
    uiScaleXLargeAction_->setChecked(scale == UiScale::ExtraLarge);
}

void MainWindow::restoreViewSettings()
{
    const QSettings settings;
    const ThemeMode mode = currentThemeMode();
    const UiScale scale = currentUiScale();
    darkThemeAction_->setChecked(mode == ThemeMode::Dark);
    lightThemeAction_->setChecked(mode == ThemeMode::Light);
    uiScaleSmallAction_->setChecked(scale == UiScale::Small);
    uiScaleNormalAction_->setChecked(scale == UiScale::Normal);
    uiScaleLargeAction_->setChecked(scale == UiScale::Large);
    uiScaleXLargeAction_->setChecked(scale == UiScale::ExtraLarge);

    const bool showGrid = settings.value(QStringLiteral("view/showGrid"), true).toBool();
    const bool spotlight = settings.value(QStringLiteral("view/spotlightWires"), true).toBool();
    showGridAction_->setChecked(showGrid);
    spotlightWiresAction_->setChecked(spotlight);
    scene_->setShowGrid(showGrid);
    scene_->setSpotlightWires(spotlight);
}

// =============================================================================
// IDE integration
// =============================================================================

void MainWindow::populateIdes()
{
    ides_.clear();
    for (const circus::IdeInfo& ide : circus::detectInstalledIdes()) {
        if (ide.available) {
            ides_.push_back(ide);
        }
    }
    if (ides_.empty()) {
        // detectInstalledIdes() always adds "System Default"; this is a
        // safety net so the selector is never empty.
        ides_.push_back({"system", "System Default", "", true, ""});
    }

    const QString saved = QSettings().value(QStringLiteral("ide")).toString();
    int selected = 0;
    ideCombo_->clear();
    for (size_t i = 0; i < ides_.size(); ++i) {
        ideCombo_->addItem(toQ(ides_[i].displayName));
        if (toQ(ides_[i].id) == saved) {
            selected = static_cast<int>(i);
        }
    }
    ideCombo_->setCurrentIndex(selected);
    inspector_->setIdeName(toQ(ides_[static_cast<size_t>(selected)].displayName));
}

circus::IdeInfo MainWindow::currentIde() const
{
    const int index = ideCombo_->currentIndex();
    if (index >= 0 && index < static_cast<int>(ides_.size())) {
        return ides_[static_cast<size_t>(index)];
    }
    return ides_.front();
}

void MainWindow::openBlockSource(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr) {
        return;
    }
    circus::DiagramBlock block = item->block();
    circus::SourceLocation location = resolveSourceLocation(block.source);

    // Not linked yet: look for `module <name>` in the RTL sources and
    // remember the link on the block.
    if (!location.isValid() && block.kind == circus::BlockKind::Module) {
        location = findModuleDeclaration(block.moduleName);
        if (location.isValid()) {
            block.source = location;
            scene_->updateBlock(block);
            log(tr("Linked %1 to %2.").arg(toQ(block.instanceName), describeLocation(location)));
        }
    }
    if (!location.isValid()) {
        QMessageBox::information(
            this, tr("Open HDL"),
            tr("No HDL file is linked to %1.\n\nGenerate RTL, Import from RTL, or set the RTL "
               "sources (File > Set RTL Sources) so Circus can find \"module %2\".")
                .arg(toQ(block.instanceName), toQ(block.moduleName)));
        return;
    }
    openLocation(location);
}

void MainWindow::openSelectedOrTopHdl()
{
    const QList<QGraphicsItem*> selected = scene_->selectedItems();
    if (selected.size() == 1) {
        if (auto* block = qgraphicsitem_cast<BlockItem*>(selected.first());
            block != nullptr && (!block->isPin() || block->block().source.isValid())) {
            openBlockSource(block->id());
            return;
        }
    }

    const std::string top = scene_->settings().topModule;
    if (top.empty()) {
        QMessageBox::information(this, tr("Open HDL"),
                                 tr("Select a module or set a top module name to open its HDL."));
        return;
    }
    circus::SourceLocation location = findModuleDeclaration(top);
    if (!location.isValid()) {
        QMessageBox::information(
            this, tr("Open HDL"),
            tr("No HDL file was found declaring top module \"%1\".\n\n"
               "Select a module block, Generate RTL, Import from RTL, or set RTL sources "
               "(File > Set RTL Sources).")
                .arg(toQ(top)));
        return;
    }
    openLocation(location);
}

std::vector<std::string> MainWindow::testbenchSearchDirs(
    const circus::SourceLocation& extraSource) const
{
    std::vector<std::string> dirs;
    if (extraSource.isValid()) {
        const circus::SourceLocation resolved = resolveSourceLocation(extraSource);
        for (const std::string& d : circus::deriveSearchDirsFromSource(resolved.file)) {
            dirs.push_back(d);
        }
    }
    if (!currentFile_.isEmpty()) {
        dirs.push_back(QFileInfo(currentFile_).absolutePath().toStdString());
    }
    for (const QString& f : effectiveSimFiles()) {
        for (const std::string& d : circus::deriveSearchDirsFromSource(f.toStdString())) {
            dirs.push_back(d);
        }
    }
    return dirs;
}

std::vector<circus::TestbenchMatch> MainWindow::discoverTestbenches() const
{
    circus::Diagram resolved = scene_->diagram();
    for (circus::DiagramBlock& b : resolved.blocks) {
        if (b.source.isValid()) {
            b.source = resolveSourceLocation(b.source);
        }
    }
    const QStringList simFiles = effectiveSimFiles();
    std::vector<circus::TestbenchMatch> matches =
        circus::findTestbenchesForDiagram(resolved, toStdStringList(simFiles), testbenchSearchDirs());
    // Ensure an explicitly configured diagram testbench appears first as top-level.
    if (!resolved.testbench.empty()) {
        const circus::SourceLocation tbLoc =
            findModuleDeclarationInFiles(resolved.testbench, simFiles);
        if (tbLoc.isValid()) {
            const bool alreadyListed = std::any_of(
                matches.begin(), matches.end(), [&](const circus::TestbenchMatch& m) {
                    return m.testbenchName == resolved.testbench && m.location.file == tbLoc.file;
                });
            if (!alreadyListed) {
                circus::TestbenchMatch topMatch;
                topMatch.moduleName = resolved.topModule;
                topMatch.testbenchName = resolved.testbench;
                topMatch.location = tbLoc;
                topMatch.isTopLevel = true;
                matches.insert(matches.begin(), std::move(topMatch));
            }
        }
    }
    return matches;
}

void MainWindow::openTopTestbench()
{
    if (!scene_->settings().testbench.empty()) {
        const circus::SourceLocation tbLoc =
            findModuleDeclarationInFiles(scene_->settings().testbench, effectiveSimFiles());
        if (tbLoc.isValid()) {
            openLocation(tbLoc);
            return;
        }
    }
    const std::string top = scene_->settings().topModule;
    if (top.empty()) {
        QMessageBox::information(this, tr("Open Testbench"),
                                 tr("This diagram has no top module name set."));
        return;
    }
    openModuleTestbench(top);
}

void MainWindow::openBlockTestbench(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || item->isPin()) {
        return;
    }
    openModuleTestbench(item->block().moduleName, item->block().source);
}

void MainWindow::openModuleTestbench(const std::string& moduleName,
                                     const circus::SourceLocation& moduleSource)
{
    if (moduleName.empty()) {
        return;
    }
    std::vector<std::string> dirs = testbenchSearchDirs(moduleSource);
    // Also include directories derived from any linked block in the diagram so
    // a top-level testbench next to the RTL is found even when the diagram
    // JSON lives in another folder.
    for (const BlockItem* item : scene_->blockItems()) {
        if (item->block().source.isValid()) {
            const circus::SourceLocation resolved = resolveSourceLocation(item->block().source);
            for (const std::string& d :
                 circus::deriveSearchDirsFromSource(resolved.file)) {
                dirs.push_back(d);
            }
        }
    }
    const circus::TestbenchMatch match =
        circus::findTestbenchForModule(moduleName, toStdStringList(effectiveSimFiles()), dirs);
    if (!match.isValid()) {
        QMessageBox::information(
            this, tr("Open Testbench"),
            tr("No testbench was found for module \"%1\".\n\n"
               "Circus looks for tb_%1, %1_tb, testbench_%1, %1_testbench, test_%1, or sim_%1 "
               "(.sv, .v, .cpp, .py) in the design's RTL sources and nearby folders.\n\n"
               "Use RTL > Generate RTL to create a top-level testbench, or add your testbench "
               "files via File > Set RTL Sources.")
                .arg(toQ(moduleName)));
        return;
    }
    openLocation(match.location);
}

void MainWindow::populateTestbenchMenu()
{
    openTestbenchMenu_->clear();
    const std::vector<circus::TestbenchMatch> matches = discoverTestbenches();
    if (matches.empty()) {
        QAction* emptyAction = openTestbenchMenu_->addAction(tr("No testbenches found"));
        emptyAction->setEnabled(false);
        openTestbenchMenu_->addSeparator();
        openTestbenchMenu_->addAction(rtlSourcesAction_);
        return;
    }

    bool addedTop = false;
    bool addedSeparator = false;
    for (const circus::TestbenchMatch& match : matches) {
        if (match.isTopLevel) {
            addedTop = true;
        } else if (addedTop && !addedSeparator) {
            openTestbenchMenu_->addSeparator();
            addedSeparator = true;
        }
        const QString label = match.isTopLevel
                                  ? tr("%1  (top: %2)")
                                        .arg(toQ(match.testbenchName), toQ(match.moduleName))
                                  : tr("%1  (%2)")
                                        .arg(toQ(match.testbenchName), toQ(match.moduleName));
        QAction* action = openTestbenchMenu_->addAction(label);
        action->setData(toQ(match.location.file));
        action->setToolTip(describeLocation(match.location));
        const circus::SourceLocation loc = match.location;
        connect(action, &QAction::triggered, this, [this, loc]() { openLocation(loc); });
    }
}

void MainWindow::openLocation(const circus::SourceLocation& location)
{
    const circus::SourceLocation resolved = resolveSourceLocation(location);
    const circus::IdeInfo ide = currentIde();
    const QString editor = toQ(ide.displayName);
    const QString where = describeLocation(resolved);

    // Ask before launching: afterwards a freshly started editor would count.
    const QString otherDisplay = toQ(circus::otherDisplayOfRunningEditor(ide));

    std::string error;
    if (!circus::openFileInIde(ide, resolved.file, std::max(1, resolved.line), &error)) {
        log(tr("Could not open %1 in %2: %3").arg(where, editor, toQ(error)));
        QMessageBox::warning(this, tr("Open HDL"),
                             tr("Could not open %1 in %2:\n%3").arg(where, editor, toQ(error)));
        return;
    }

    // The editor took the file, but its only running instance shows it on
    // another display (see otherDisplayOfRunningEditor). Say so: reporting
    // "Opened" while nothing appears on this screen would be wrong.
    if (!otherDisplay.isEmpty()) {
        log(tr("%1 is running on display %2, not on this screen: %3 opened there.")
                .arg(editor, otherDisplay, where));
        QMessageBox::warning(
            this, tr("Open HDL"),
            tr("%1 is already running on another display (%2), so it opened %3 there, "
               "not on this screen.\n\n"
               "Quit that %1 and try again, or choose another editor with "
               "\"Open HDL in\" in the toolbar.")
                .arg(editor, otherDisplay, where));
        return;
    }
    statusBar()->showMessage(tr("Opened %1 in %2").arg(where, editor), 4000);
}

// =============================================================================
// Problems and log
// =============================================================================

void MainWindow::showFindings(const std::vector<circus::Finding>& findings)
{
    problemsList_->clear();
    if (findings.empty()) {
        auto* item = new QListWidgetItem(style()->standardIcon(QStyle::SP_DialogApplyButton),
                                         tr("No mismatches: the diagram matches the RTL."));
        problemsList_->addItem(item);
        problemsDock_->setWindowTitle(tr("Problems"));
        problemsDock_->raise();
        return;
    }

    int errors = 0;
    for (const circus::Finding& finding : findings) {
        const bool isError = finding.severity == circus::FindingSeverity::Error;
        errors += isError ? 1 : 0;
        QString text = QStringLiteral("[%1] %2").arg(toQ(finding.code), toQ(finding.message));
        if (finding.location.isValid()) {
            QString shownLoc = describeLocation(finding.location);
            const QString base = projectDir();
            if (!base.isEmpty()) {
                const QString rel = QDir(base).relativeFilePath(toQ(finding.location.file));
                if (!rel.startsWith(QStringLiteral(".."))) {
                    shownLoc = QStringLiteral("%1:%2").arg(rel).arg(finding.location.line);
                }
            }
            text += QStringLiteral("    (%1)").arg(shownLoc);
        }
        auto* item = new QListWidgetItem(
            style()->standardIcon(isError ? QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxWarning),
            text);
        // Stash where this finding points, for clicks and double-clicks.
        item->setData(kRoleElementId, toQ(finding.elementId));
        item->setData(kRoleFile, toQ(finding.location.file));
        item->setData(kRoleLine, finding.location.line);
        problemsList_->addItem(item);
    }
    problemsDock_->setWindowTitle(tr("Problems (%1 errors, %2 warnings)")
                                      .arg(errors)
                                      .arg(static_cast<int>(findings.size()) - errors));
    problemsDock_->show();
    problemsDock_->raise();
}

bool MainWindow::reportMissingSlang(const circus::ElaborateResult& result)
{
    if (!result.slangMissing) {
        return false;
    }
    log(toQ(result.diagnostics));
    showProblemsNote(tr("slang is not installed, or not on PATH. Circus needs it to import and check SystemVerilog. "
                        "Get it from github.com/MikePopoloski/slang"),
                     true);
    return true;
}

void MainWindow::showProblemsNote(const QString& text, bool isError)
{
    problemsList_->clear();
    problemsList_->addItem(new QListWidgetItem(
        style()->standardIcon(isError ? QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxInformation),
        text));
    problemsDock_->setWindowTitle(tr("Problems"));
    if (isError) {
        problemsDock_->show();
        problemsDock_->raise();
    }
}

void MainWindow::onProblemClicked(QListWidgetItem* item)
{
    // Switch back to the Block Diagram tab before selecting the offending element.
    const QString elementId = item->data(kRoleElementId).toString();
    if (elementId.isEmpty()) {
        return;
    }
    centralTabs_->setCurrentIndex(0);
    if (QGraphicsItem* element = scene_->selectElement(elementId)) {
        view_->centerOn(element);
    } else {
        statusBar()->showMessage(tr("%1 is not on the canvas any more.").arg(elementId), 4000);
    }
}

void MainWindow::onProblemDoubleClicked(QListWidgetItem* item)
{
    // Open the RTL line the finding points at; otherwise the block's HDL.
    const circus::SourceLocation location{item->data(kRoleFile).toString().toStdString(),
                                          item->data(kRoleLine).toInt()};
    if (location.isValid()) {
        openLocation(location);
        return;
    }
    const QString elementId = item->data(kRoleElementId).toString();
    if (scene_->findBlockItem(elementId) != nullptr) {
        openBlockSource(elementId);
    }
}

void MainWindow::log(const QString& text)
{
    logView_->appendPlainText(
        QStringLiteral("[%1] %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), text));
}

void MainWindow::logBlock(const QString& heading, const QString& text)
{
    log(heading);
    const QString body = text.trimmed();
    if (!body.isEmpty()) {
        logView_->appendPlainText(body);
    }
}

void MainWindow::showLog()
{
    logDock_->show();
    logDock_->raise();
}

// =============================================================================
// Background tasks
// =============================================================================

void MainWindow::runInBackground(const QString& busyText, std::function<void()> work,
                                 std::function<void()> onDone)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Another task is still running."), 4000);
        return;
    }
    cancelRequested_.store(false);
    setBusy(true, busyText);

    // QThread::create() wraps a function in a thread object; start() runs
    // it on a new OS thread.
    auto error = std::make_shared<std::exception_ptr>();
    worker_ = QThread::create([work = std::move(work), error]() {
        try {
            work();
        } catch (...) {
            *error = std::current_exception();
        }
    });
    // Parent it to the window so it is cleaned up even if the window closes
    // before the queued `finished` handler runs.
    worker_->setParent(this);
    // `finished` is emitted from the worker thread. Because the receiver
    // (`this`) lives on the GUI thread, Qt queues the lambda to run there,
    // where touching widgets is safe.
    connect(worker_, &QThread::finished, this, [this, error, onDone = std::move(onDone)]() {
        worker_->deleteLater();
        worker_ = nullptr;
        simToolbar_->setRunning(false);
        setBusy(false);
        if (cancelRequested_.load()) {
            return;
        }
        if (*error) {
            QString detail = tr("Unknown error");
            try {
                std::rethrow_exception(*error);
            } catch (const std::exception& e) {
                detail = QString::fromLocal8Bit(e.what());
            } catch (...) {
            }
            logBlock(tr("Background task failed"), detail);
            statusBar()->showMessage(tr("Task failed. See the Output Log."), 8000);
            showLog();
            return;
        }
        onDone();
    });
    worker_->start();
}

void MainWindow::setBusy(bool busy, const QString& text)
{
    for (QAction* action : busyActions_) {
        action->setEnabled(!busy);
    }
    if (simToolbar_ != nullptr) {
        simToolbar_->setEnabled(!busy);
    }
    navigateUpAction_->setEnabled(!busy && !hierarchyStack_.empty());
    breadcrumbBar_->setEnabled(!busy);
    if (busy) {
        QApplication::setOverrideCursor(Qt::BusyCursor);
        statusBar()->showMessage(text);
    } else {
        QApplication::restoreOverrideCursor();
        statusBar()->clearMessage();
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (worker_ != nullptr) {
        const auto answer = QMessageBox::question(
            this, tr("Task Running"),
            tr("A slang or Verilator task is still running. Cancel it and quit?"));
        if (answer != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        cancelRequested_.store(true);
        if (worker_ != nullptr && worker_->isRunning()) {
            worker_->wait();
        }
    }
    if (!maybeSave() || !confirmDiscardModifiedAncestors(0, tr("quit"))) {
        event->ignore();
        return;
    }
    event->accept();
}

// =============================================================================
// Nested module drill-down & hierarchy navigation
// =============================================================================

QString MainWindow::activeWaveformScopePath() const
{
    QStringList parts;
    if (hierarchyStack_.empty()) {
        if (!scene_->settings().vcdScope.empty()) {
            parts << toQ(scene_->settings().vcdScope);
        }
    } else {
        if (!hierarchyStack_.front().diagram.vcdScope.empty()) {
            parts << toQ(hierarchyStack_.front().diagram.vcdScope);
        }
        for (const HierarchyFrame& frame : hierarchyStack_) {
            if (!frame.instanceName.empty()) {
                parts << toQ(frame.instanceName);
            }
        }
    }
    return parts.join(QLatin1Char('.'));
}

QString MainWindow::currentTopModule() const
{
    return toQ(scene_->settings().topModule);
}

std::string MainWindow::subdiagramLookupBasePath() const
{
    if (!currentFile_.isEmpty()) {
        return currentFile_.toStdString();
    }
    return projectDir().toStdString();
}

void MainWindow::invalidateRtlCacheIfStale()
{
    if (cachedRtlDesign_.has_value() && cachedRtlFiles_ != rtlFiles_) {
        cachedRtlDesign_.reset();
        cachedRtlFiles_.clear();
    }
}

bool MainWindow::confirmDiscardModifiedAncestors(size_t fromDepth, const QString& actionText)
{
    bool anyModified = false;
    for (size_t i = fromDepth; i < hierarchyStack_.size(); ++i) {
        if (hierarchyStack_[i].modified) {
            anyModified = true;
            break;
        }
    }
    if (!anyModified) {
        return true;
    }
    const auto answer = QMessageBox::question(
        this, tr("Unsaved Parent Diagram"),
        tr("An ancestor diagram in the module hierarchy has unsaved changes.\n\n"
           "Discard those changes and %1?")
            .arg(actionText),
        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
    return answer == QMessageBox::Discard;
}

void MainWindow::clearHierarchyStack()
{
    hierarchyStack_.clear();
    scene_->setWaveformScopePath({});
    updateBreadcrumbBar();
}

void MainWindow::refreshSubdiagramBadges()
{
    const std::string basePath = subdiagramLookupBasePath();
    for (BlockItem* item : scene_->blockItems()) {
        if (!item->isSubmodule()) {
            item->setHasSubdiagram(false);
            continue;
        }
        const std::string resolved = circus::resolveChildDiagramPath(item->block(), basePath);
        item->setHasSubdiagram(!resolved.empty());
    }
}

void MainWindow::updateBreadcrumbBar()
{
    const bool drilledIn = !hierarchyStack_.empty();
    navigateUpAction_->setEnabled(drilledIn && worker_ == nullptr);
    breadcrumbBar_->setVisible(drilledIn);

    // Clear previous breadcrumb widgets.
    while (QLayoutItem* child = breadcrumbTrailLayout_->takeAt(0)) {
        if (QWidget* w = child->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete child;
    }

    if (!drilledIn) {
        breadcrumbScopeLabel_->setVisible(false);
        return;
    }

    // Add clickable buttons for each ancestor level.
    for (int depth = 0; depth < static_cast<int>(hierarchyStack_.size()); ++depth) {
        const HierarchyFrame& frame = hierarchyStack_[static_cast<size_t>(depth)];
        QString label;
        if (depth == 0) {
            label = toQ(frame.parentTopModule.empty() ? "top" : frame.parentTopModule);
        } else {
            const HierarchyFrame& prev = hierarchyStack_[static_cast<size_t>(depth - 1)];
            label = tr("%1 (%2)").arg(toQ(prev.instanceName), toQ(prev.moduleName));
        }

        auto* btn = new QPushButton(label, breadcrumbBar_);
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setObjectName(QStringLiteral("breadcrumbDepth_%1").arg(depth));
        connect(btn, &QPushButton::clicked, this, [this, depth]() {
            navigateToHierarchyDepth(depth);
        });
        breadcrumbTrailLayout_->addWidget(btn);

        auto* sep = new QLabel(QStringLiteral("›"), breadcrumbBar_);
        breadcrumbTrailLayout_->addWidget(sep);
    }

    // Current (leaf) level shown as bold text.
    const HierarchyFrame& parent = hierarchyStack_.back();
    const QString curLabel = tr("%1 (%2)").arg(
        toQ(parent.instanceName.empty() ? scene_->settings().topModule : parent.instanceName),
        toQ(scene_->settings().topModule.empty() ? parent.moduleName : scene_->settings().topModule));
    auto* currentLbl = new QLabel(curLabel, breadcrumbBar_);
    currentLbl->setObjectName(QStringLiteral("breadcrumbCurrentLabel"));
    QFont f = currentLbl->font();
    f.setBold(true);
    currentLbl->setFont(f);
    breadcrumbTrailLayout_->addWidget(currentLbl);

    const QString scope = activeWaveformScopePath();
    if (waveformLoaded_ && !scope.isEmpty()) {
        breadcrumbScopeLabel_->setText(tr("VCD scope: %1").arg(scope));
        breadcrumbScopeLabel_->setVisible(true);
    } else {
        breadcrumbScopeLabel_->setVisible(false);
    }
}

void MainWindow::enterSubdiagram(const QString& blockId, const circus::Diagram& childDiagram,
                                 const QString& childFilePath, bool markChildModified)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr) {
        return;
    }
    const circus::DiagramBlock block = item->block();

    HierarchyFrame frame;
    frame.diagram = scene_->diagram();
    frame.filePath = currentFile_;
    frame.modified = isWindowModified();
    frame.rtlFiles = rtlFiles_;
    frame.selectedBlockId = blockId;
    frame.instanceName = block.instanceName;
    frame.moduleName = block.moduleName.empty() ? block.instanceName : block.moduleName;
    frame.parentTopModule = frame.diagram.topModule;
    hierarchyStack_.push_back(std::move(frame));

    // Merge any RTL files next to the child diagram with the parent's RTL list
    // so mismatch checking and further drill-downs keep full design visibility.
    if (!childFilePath.isEmpty()) {
        const QString childDir = QFileInfo(childFilePath).absolutePath();
        if (!childDiagram.rtlFiles.empty()) {
            rtlFiles_ = effectiveRtlFilesForDiagram(childDiagram, childDir);
        } else {
            QStringList merged = rtlFiles_;
            for (const QString& f : collectRtlFiles(childDir)) {
                if (!merged.contains(f)) {
                    merged << f;
                }
            }
            rtlFiles_ = orderRtlFiles(merged);
        }
        invalidateRtlCacheIfStale();
    }

    closeAllFsmTabs();
    scene_->setWireMode(false);
    scene_->loadDiagram(childDiagram);
    centralTabs_->setTabText(0, toQ(childDiagram.topModule.empty() ? "Block Diagram" : childDiagram.topModule));
    setCurrentFile(childFilePath);
    if (markChildModified) {
        setWindowModified(true);
    }

    const std::string scopePath = activeWaveformScopePath().toStdString();
    scene_->setWaveformScopePath(scopePath);
    if (simToolbar_->hasCycles()) {
        scene_->updateLiveValues(waveform_, simToolbar_->currentTime());
    }

    refreshSubdiagramBadges();
    updateBreadcrumbBar();
    showProblemsNote(tr("Check not run yet. Use RTL > Check Mismatches."), false);
    view_->fitDiagramInView();
}

bool MainWindow::openSubdiagram(const QString& blockId, bool interactive)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Wait for the running task to finish before navigating."), 4000);
        return false;
    }
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || !item->isSubmodule()) {
        return false;
    }

    const circus::DiagramBlock block = item->block();
    const std::string resolvedPath =
        circus::resolveChildDiagramPath(block, subdiagramLookupBasePath());

    if (!resolvedPath.empty()) {
        circus::Diagram child;
        std::string error;
        if (!circus::loadDiagramFromFile(resolvedPath, child, &error)) {
            if (interactive) {
                QMessageBox::warning(this, tr("Open Subdiagram"),
                                     tr("Could not open %1:\n%2").arg(toQ(resolvedPath), toQ(error)));
            }
            return false;
        }
        enterSubdiagram(blockId, child, toQ(resolvedPath), false);
        const QString scope = activeWaveformScopePath();
        log(tr("Drilled into %1 (%2) -> %3 (VCD scope: %4).")
                .arg(toQ(block.instanceName), toQ(block.moduleName), toQ(resolvedPath),
                     scope.isEmpty() ? tr("<root>") : scope));
        statusBar()->showMessage(
            tr("Opened %1 (%2). Press Alt+Up or click the breadcrumb to return.")
                .arg(toQ(block.instanceName), QFileInfo(toQ(resolvedPath)).fileName()),
            5000);
        return true;
    }

    if (!interactive) {
        return false;
    }

    // No subdiagram found on disk: ask the user how to proceed.
    const QString modName = toQ(block.moduleName.empty() ? block.instanceName : block.moduleName);
    const QString instName = toQ(block.instanceName);

    QMessageBox box(this);
    box.setWindowTitle(tr("Subdiagram for %1").arg(modName));
    box.setIcon(QMessageBox::Question);
    box.setText(tr("No diagram was found for module \"%1\" (instance \"%2\").").arg(modName, instName));
    box.setInformativeText(
        tr("Would you like to generate its diagram from RTL, open an existing .circus.json file, "
           "create a blank subdiagram, or open its HDL in %1?")
            .arg(toQ(currentIde().displayName)));

    QPushButton* generateBtn = box.addButton(tr("Generate from RTL"), QMessageBox::AcceptRole);
    QPushButton* openExistingBtn = box.addButton(tr("Open Existing..."), QMessageBox::ActionRole);
    QPushButton* blankBtn = box.addButton(tr("Create Blank"), QMessageBox::ActionRole);
    QPushButton* openHdlBtn =
        box.addButton(tr("Open HDL in %1").arg(toQ(currentIde().displayName)), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(generateBtn);

    box.exec();
    QAbstractButton* clicked = box.clickedButton();
    if (clicked == generateBtn) {
        generateSubdiagramFromRtl(blockId);
        return true;
    }
    if (clicked == openExistingBtn) {
        const QString chosen = QFileDialog::getOpenFileName(
            this, tr("Choose Subdiagram for %1").arg(modName), projectDir(),
            tr("Circus diagrams (*%1);;JSON files (*.json);;All files (*)").arg(kDiagramSuffix));
        if (chosen.isEmpty()) {
            return false;
        }
        circus::Diagram child;
        std::string error;
        if (!circus::loadDiagramFromFile(chosen.toStdString(), child, &error)) {
            QMessageBox::warning(this, tr("Open Subdiagram"),
                                 tr("Could not open %1:\n%2").arg(chosen, toQ(error)));
            return false;
        }
        if (QFileInfo(chosen).canonicalFilePath() == QFileInfo(currentFile_).canonicalFilePath()) {
            QMessageBox::warning(this, tr("Open Subdiagram"), tr("Choose a different file from the parent diagram."));
            return false;
        }
        if (BlockItem* current = scene_->findBlockItem(blockId)) {
            setSubdiagramLink(current, chosen);
        }
        enterSubdiagram(blockId, child, chosen, false);
        log(tr("Drilled into %1 (%2) -> %3.").arg(instName, modName, chosen));
        return true;
    }
    if (clicked == blankBtn) {
        return createBlankSubdiagram(blockId);
    }
    if (clicked == openHdlBtn) {
        openBlockSource(blockId);
        return false;
    }
    return false;
}

bool MainWindow::createBlankSubdiagram(const QString& blockId)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Wait for the running task to finish before navigating."), 4000);
        return false;
    }
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || !item->isSubmodule()) {
        return false;
    }

    const circus::Diagram parent = scene_->diagram();
    const circus::DiagramBlock block = item->block();

    circus::Diagram child;
    child.topModule = block.moduleName.empty() ? block.instanceName : block.moduleName;
    child.clockName = parent.clockName;
    child.resetName = parent.resetName;
    child.resetActiveLow = parent.resetActiveLow;
    child.interfaces = parent.interfaces;
    child.enums = parent.enums;

    // Seed input and output pins from the parent wires touching this block
    // (sorted deterministically by port name).
    struct PinSpec {
        int         width = 1;
        std::string enumType;
    };
    std::map<std::string, PinSpec> inPins;
    std::map<std::string, PinSpec> outPins;
    for (const circus::DiagramWire& w : parent.wires) {
        if (w.kind != circus::WireKind::Signal) {
            continue;
        }
        if (w.targetBlockId == block.id) {
            const std::string name = !w.targetPort.empty() ? w.targetPort : w.signalName;
            if (!name.empty()) {
                inPins.try_emplace(name, PinSpec{std::max(1, w.width), w.enumType});
            }
        }
        if (w.sourceBlockId == block.id) {
            const std::string name = !w.sourcePort.empty() ? w.sourcePort : w.signalName;
            if (!name.empty()) {
                outPins.try_emplace(name, PinSpec{std::max(1, w.width), w.enumType});
            }
        }
    }

    for (const auto& [name, spec] : inPins) {
        circus::DiagramBlock pin;
        pin.id = "pin_in_" + name;
        pin.kind = circus::BlockKind::InputPin;
        pin.instanceName = name;
        pin.width = spec.width;
        pin.enumType = spec.enumType;
        pin.w = 140.0;
        pin.h = 44.0;
        child.blocks.push_back(std::move(pin));
    }
    for (const auto& [name, spec] : outPins) {
        circus::DiagramBlock pin;
        pin.id = "pin_out_" + name;
        pin.kind = circus::BlockKind::OutputPin;
        pin.instanceName = name;
        pin.width = spec.width;
        pin.enumType = spec.enumType;
        pin.w = 140.0;
        pin.h = 44.0;
        child.blocks.push_back(std::move(pin));
    }

    circus::autoLayoutDiagram(child);
    enterSubdiagram(blockId, child, QString(), true);
    log(tr("Created blank subdiagram for %1 (%2 pins seeded from parent).")
            .arg(toQ(child.topModule))
            .arg(child.blocks.size()));
    statusBar()->showMessage(
        tr("Created subdiagram for %1. Press Ctrl+S to save as %1%2.")
            .arg(toQ(child.topModule), kDiagramSuffix),
        6000);
    return true;
}

QStringList MainWindow::gatherRtlFilesForBlock(const circus::DiagramBlock& block) const
{
    QStringList files;
    for (const QString& f : rtlFiles_) {
        if (QFileInfo::exists(f) && !files.contains(f)) {
            files << f;
        }
    }
    if (block.source.isValid()) {
        const QString srcFile = resolveProjectPath(block.source.file);
        if (QFileInfo::exists(srcFile)) {
            if (!files.contains(srcFile)) {
                files << srcFile;
            }
            if (files.size() <= 1) {
                for (const QString& sibling : collectRtlFiles(QFileInfo(srcFile).absolutePath())) {
                    if (!files.contains(sibling)) {
                        files << sibling;
                    }
                }
            }
        }
    }
    return orderRtlFiles(files);
}

void MainWindow::generateSubdiagramFromRtl(const QString& blockId)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Another task is still running."), 4000);
        return;
    }
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || !item->isSubmodule()) {
        return;
    }

    const circus::DiagramBlock block = item->block();
    const std::string targetModule =
        block.moduleName.empty() ? block.instanceName : block.moduleName;
    const std::string parentTop = scene_->settings().topModule;

    QStringList files = gatherRtlFilesForBlock(block);
    if (files.isEmpty()) {
        if (!ensureRtlSources()) {
            return;
        }
        files = gatherRtlFilesForBlock(block);
    }
    if (files.isEmpty()) {
        return;
    }
    // Fast path: reuse the already-elaborated RTL design if it matches and
    // already contains the requested submodule.
    if (cachedRtlDesign_.has_value() && cachedRtlFiles_ == files &&
        cachedRtlDesign_->findModule(targetModule) != nullptr) {
        const circus::Diagram child = circus::diagramFromRtl(*cachedRtlDesign_, targetModule);
        enterSubdiagram(blockId, child, QString(), true);
        rtlFiles_ = files;
        scene_->setRtlEnums(cachedRtlDesign_->enums);
        log(tr("Generated subdiagram for %1 from cached RTL (%2 blocks, %3 wires).")
                .arg(toQ(targetModule))
                .arg(child.blocks.size())
                .arg(child.wires.size()));
        statusBar()->showMessage(
            tr("Generated %1 from RTL. Press Ctrl+S to save as %1%2.")
                .arg(toQ(targetModule), kDiagramSuffix),
            7000);
        return;
    }

    struct SubdiagramJob {
        std::vector<std::string> sourceFiles;
        std::vector<std::string> includeDirs;
        std::string              parentTop;
        std::string              targetModule;
        circus::ElaborateResult  result;
        circus::Diagram          diagram;
    };
    auto job = std::make_shared<SubdiagramJob>();
    const uint64_t revision = diagramRevision_;
    for (const QString& f : files) {
        job->sourceFiles.push_back(f.toStdString());
    }
    job->includeDirs = effectiveIncludeDirs(files);
    job->parentTop =
        scene_->settings().elaborationTop.empty() ? parentTop : scene_->settings().elaborationTop;
    job->targetModule = targetModule;

    log(tr("Generating subdiagram for %1 from %2 RTL file(s)...")
            .arg(toQ(targetModule))
            .arg(files.size()));
    runInBackground(
        tr("Generating subdiagram for %1 with slang...").arg(toQ(targetModule)),
        [job]() {
            // Elaborate from the parent top module first so parameterized
            // instantiations keep their exact parent parameter values and every
            // submodule beneath it is elaborated at once. Fall back to
            // elaborating `targetModule` directly when needed.
            if (!job->parentTop.empty() && job->parentTop != job->targetModule) {
                circus::ElaborateOptions parentOpts;
                parentOpts.sourceFiles = job->sourceFiles;
                parentOpts.includeDirs = job->includeDirs;
                parentOpts.topModule = job->parentTop;
                circus::ElaborateResult parentRes = circus::elaborateRtlWithSlang(parentOpts);
                if (parentRes.ok && parentRes.design.findModule(job->targetModule) != nullptr) {
                    job->result = std::move(parentRes);
                    job->diagram = circus::diagramFromRtl(job->result.design, job->targetModule);
                    return;
                }
            }

            circus::ElaborateOptions directOpts;
            directOpts.sourceFiles = job->sourceFiles;
            directOpts.includeDirs = job->includeDirs;
            directOpts.topModule = job->targetModule;
            job->result = circus::elaborateRtlWithSlang(directOpts);
            if (job->result.ok && job->result.design.findModule(job->targetModule) != nullptr) {
                job->diagram = circus::diagramFromRtl(job->result.design, job->targetModule);
            }
        },
        [this, job, blockId, files, revision]() {
            if (reportMissingSlang(job->result)) {
                return;
            }
            if (!job->result.ok || job->result.design.findModule(job->targetModule) == nullptr) {
                const QString diag = job->result.diagnostics.empty()
                                         ? tr("Module \"%1\" was not found in the elaborated RTL.")
                                               .arg(toQ(job->targetModule))
                                         : toQ(job->result.diagnostics);
                logBlock(tr("Subdiagram generation failed for %1").arg(toQ(job->targetModule)), diag);
                showProblemsNote(
                    tr("Could not generate subdiagram for %1. See the Output Log.")
                        .arg(toQ(job->targetModule)),
                    true);
                showLog();
                return;
            }

            if (diagramRevision_ != revision) {
                statusBar()->showMessage(tr("The parent diagram changed. Generate the subdiagram again."), 7000);
                return;
            }
            enterSubdiagram(blockId, job->diagram, QString(), true);
            rtlFiles_ = files;
            cachedRtlDesign_ = job->result.design;
            cachedRtlFiles_ = files;
            scene_->setRtlEnums(job->result.design.enums);
            log(tr("Generated subdiagram for %1: %2 blocks, %3 wires.")
                    .arg(toQ(job->targetModule))
                    .arg(job->diagram.blocks.size())
                    .arg(job->diagram.wires.size()));
            statusBar()->showMessage(
                tr("Generated %1 from RTL. Press Ctrl+S to save as %1%2.")
                    .arg(toQ(job->targetModule), kDiagramSuffix),
                8000);
        });
}

bool MainWindow::navigateUp()
{
    if (hierarchyStack_.empty()) {
        return false;
    }
    return navigateToHierarchyDepth(static_cast<int>(hierarchyStack_.size()) - 1);
}

bool MainWindow::navigateToHierarchyDepth(int targetDepth)
{
    if (worker_ != nullptr) {
        statusBar()->showMessage(tr("Wait for the running task to finish before navigating."), 4000);
        return false;
    }
    if (targetDepth < 0 || targetDepth >= static_cast<int>(hierarchyStack_.size())) {
        return false;
    }
    if (!maybeSave() ||
        !confirmDiscardModifiedAncestors(static_cast<size_t>(targetDepth) + 1,
                                         tr("jump to the selected parent diagram"))) {
        return false;
    }

    HierarchyFrame restored = std::move(hierarchyStack_[static_cast<size_t>(targetDepth)]);
    hierarchyStack_.resize(static_cast<size_t>(targetDepth));

    rtlFiles_ = restored.rtlFiles;
    invalidateRtlCacheIfStale();
    closeAllFsmTabs();
    scene_->setWireMode(false);
    scene_->loadDiagram(restored.diagram);
    centralTabs_->setTabText(0, toQ(restored.diagram.topModule.empty() ? "Block Diagram" : restored.diagram.topModule));
    setCurrentFile(restored.filePath);
    if (restored.modified) {
        setWindowModified(true);
    }

    const std::string scopePath = activeWaveformScopePath().toStdString();
    scene_->setWaveformScopePath(scopePath);
    if (simToolbar_->hasCycles()) {
        scene_->updateLiveValues(waveform_, simToolbar_->currentTime());
    }

    refreshSubdiagramBadges();
    updateBreadcrumbBar();
    showProblemsNote(tr("Check not run yet. Use RTL > Check Mismatches."), false);
    view_->fitDiagramInView();
    if (!restored.selectedBlockId.isEmpty()) {
        scene_->selectElement(restored.selectedBlockId);
    }
    return true;
}

void MainWindow::linkSubdiagram(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || !item->isSubmodule()) {
        return;
    }
    const QString chosen = QFileDialog::getOpenFileName(
        this, tr("Link Subdiagram for %1").arg(toQ(item->block().moduleName)), projectDir(),
        tr("Circus diagrams (*%1);;JSON files (*.json);;All files (*)").arg(kDiagramSuffix));
    if (chosen.isEmpty()) {
        return;
    }
    if (BlockItem* current = scene_->findBlockItem(blockId)) {
        setSubdiagramLink(current, chosen);
    }
}

void MainWindow::setSubdiagramLink(BlockItem* item, const QString& path)
{
    // Store a clean relative path when the target lives near the parent diagram.
    QString stored = path;
    const QString baseDir = projectDir();
    if (!baseDir.isEmpty()) {
        const QString rel = QDir(baseDir).relativeFilePath(path);
        if (!rel.startsWith(QStringLiteral("../../../"))) {
            stored = rel;
        }
    }

    circus::DiagramBlock updated = item->block();
    updated.childDiagram = stored.toStdString();
    scene_->updateBlock(updated);
    refreshSubdiagramBadges();
    inspector_->refresh();
    log(tr("Linked subdiagram for %1 -> %2").arg(toQ(updated.instanceName), stored));
}

void MainWindow::clearSubdiagram(const QString& blockId)
{
    BlockItem* item = scene_->findBlockItem(blockId);
    if (item == nullptr || item->block().childDiagram.empty()) {
        return;
    }
    circus::DiagramBlock updated = item->block();
    updated.childDiagram.clear();
    scene_->updateBlock(updated);
    refreshSubdiagramBadges();
    inspector_->refresh();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::ShortcutOverride) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const auto mods = ke->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier);
        if (mods == Qt::NoModifier && !ke->text().isEmpty() && ke->text().front().isPrint()) {
            QWidget* fw = QApplication::focusWidget();
            if (fw != nullptr && (fw == this || isAncestorOf(fw)) &&
                qobject_cast<QGraphicsView*>(fw) == nullptr) {
                // Keep bare/Shift single-key canvas shortcuts from stealing typing in tables,
                // combos, lists, or text fields.
                event->accept();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

QString MainWindow::controlsHelpText() const
{
    QStringList lines;
    lines << tr("Navigation (All Canvases)");
    lines << tr("  Wheel / two-finger scroll: zoom around cursor");
    lines << tr("  Drag empty canvas / Middle-drag / Space + drag: pan");
    lines << tr("  Shift + drag: multi-select");
    lines << tr("  Delete / Backspace: delete selection (canvas or table rows)");
    lines << tr("  Esc: cancel mode, close inline editor, or clear selection");
    lines << QString();

    lines << tr("Block Diagram");
    lines << tr("  Double-click or Enter on FSM: open FSM editor");
    lines << tr("  Double-click or Enter on submodule: open/generate subdiagram");
    lines << tr("  Double-click or Enter on comb/reg/pin: open HDL in IDE");
    lines << tr("  Double-click bundle wire: expand/collapse grouped signals");
    lines << tr("  F2 on selected block/pin/wire: rename in Inspector");
    lines << tr("  Right-click block, wire, or empty canvas (or double-click canvas): context menu");
    lines << QString();

    lines << tr("FSM Editor");
    lines << tr("  Double-click empty canvas: add state and rename inline");
    lines << tr("  Double-click state or Enter / F2: rename state inline");
    lines << tr("  Drag from state border (or Alt+drag / W): draw transition (drag out & back for self-loop)");
    lines << tr("  Click condition pill (or double-click / Enter / F2 on transition): edit condition inline");
    lines << tr("  Click transition arrow line + Delete: delete transition");
    lines << tr("  Drag transition line: bend curve directly (right-click -> Reset Curve)");
    lines << tr("  Outputs Matrix: Delete clears selected cells; right-click column header to rename/remove");
    lines << tr("  3-Block HDL tab: read-only live view; double-click next_state / output blocks to jump back");
    lines << QString();

    lines << tr("Keyboard Shortcuts");
    QSet<QString> seen;
    for (const QAction* act : findChildren<QAction*>()) {
        const QList<QKeySequence> seqs = act->shortcuts();
        if (seqs.isEmpty()) continue;
        QStringList keys;
        for (const QKeySequence& s : seqs) {
            if (!s.isEmpty()) keys << s.toString(QKeySequence::NativeText);
        }
        if (keys.isEmpty()) continue;
        QString label = act->text();
        label.remove(QLatin1Char('&'));
        const int tabPos = label.indexOf(QLatin1Char('\t'));
        if (tabPos >= 0) label = label.left(tabPos);
        const QString entry = QStringLiteral("  %1: %2").arg(keys.join(QStringLiteral(" / ")), label);
        if (!seen.contains(entry)) {
            seen.insert(entry);
            lines << entry;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace circus::ui
