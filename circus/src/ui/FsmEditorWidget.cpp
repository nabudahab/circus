// =============================================================================
// FsmEditorWidget.cpp - Interactive FSM workspace (States, Matrix, 3-Block, SV)
// =============================================================================

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/FsmEditorWidget.hpp"

#include "core/FsmGenerator.hpp"
#include "core/VcdWaveform.hpp"
#include "ui/DiagramScene.hpp"
#include "ui/DiagramView.hpp"
#include "ui/FsmScene.hpp"
#include "ui/Theme.hpp"

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QSyntaxHighlighter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCharFormat>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace circus::ui {

namespace {

// Lightweight SystemVerilog syntax highlighter for the live preview pane.
class SvHighlighter : public QSyntaxHighlighter {
public:
    explicit SvHighlighter(QTextDocument* parent) : QSyntaxHighlighter(parent) {
        QTextCharFormat kwFmt;
        kwFmt.setForeground(QColor(125, 211, 252));
        kwFmt.setFontWeight(QFont::Bold);

        const QStringList keywords = {
            QStringLiteral("module"), QStringLiteral("endmodule"),
            QStringLiteral("input"), QStringLiteral("output"), QStringLiteral("inout"),
            QStringLiteral("logic"), QStringLiteral("typedef"), QStringLiteral("enum"),
            QStringLiteral("always_ff"), QStringLiteral("always_comb"),
            QStringLiteral("posedge"), QStringLiteral("negedge"),
            QStringLiteral("begin"), QStringLiteral("end"),
            QStringLiteral("if"), QStringLiteral("else"),
            QStringLiteral("unique"), QStringLiteral("case"), QStringLiteral("endcase"),
            QStringLiteral("default"), QStringLiteral("assign"), QStringLiteral("import")
        };
        for (const QString& kw : keywords) {
            rules_.push_back({QRegularExpression(QStringLiteral("\\b%1\\b").arg(kw)), kwFmt});
        }

        QTextCharFormat numFmt;
        numFmt.setForeground(QColor(251, 191, 36));
        rules_.push_back({QRegularExpression(QStringLiteral("\\b\\d+'[bdhoBDHO][0-9a-fA-FxXzZ_]+\\b")), numFmt});
        rules_.push_back({QRegularExpression(QStringLiteral("'[01xXzZ]")), numFmt});

        QTextCharFormat commentFmt;
        commentFmt.setForeground(QColor(115, 130, 150));
        commentFmt.setFontItalic(true);
        rules_.push_back({QRegularExpression(QStringLiteral("//[^\n]*")), commentFmt});
    }

protected:
    void highlightBlock(const QString& text) override {
        for (const auto& rule : rules_) {
            auto it = rule.pattern.globalMatch(text);
            while (it.hasNext()) {
                const auto m = it.next();
                setFormat(m.capturedStart(), m.capturedLength(), rule.format);
            }
        }
    }

private:
    struct Rule {
        QRegularExpression pattern;
        QTextCharFormat    format;
    };
    QVector<Rule> rules_;
};

struct ColorPreset {
    const char* label;
    const char* hex;
};

constexpr ColorPreset kStateColorPresets[] = {
    {"Default",  ""},
    {"Green",    "#1b3a2b"},
    {"Purple",   "#332544"},
    {"Amber",    "#423118"},
    {"Crimson",  "#462328"},
    {"Blue",     "#1e344d"},
    {"Teal",     "#1a3c40"},
    {"Olive",    "#38361a"}
};

QString decodeStateFromWaveform(const circus::VcdWaveform& waveform,
                                int signalIndex,
                                const circus::FsmSpec& fsm,
                                const circus::EnumDef& stateEnum,
                                uint64_t time) {
    const auto raw = waveform.valueAtTime(signalIndex, time);
    if (!raw || raw->empty() || raw->find_first_not_of("01") != std::string::npos) {
        return {};
    }

    if (fsm.encoding == circus::FsmEncoding::OneHot) {
        const size_t bit = raw->find('1');
        if (bit != std::string::npos && bit == raw->rfind('1')) {
            const size_t index = raw->size() - 1 - bit;
            if (index < fsm.states.size()) {
                return QString::fromStdString(fsm.states[index].name);
            }
        }
        return {};
    }
    if (raw->size() > 64) {
        return {};
    }
    uint64_t value = 0;
    for (const char bit : *raw) {
        value = (value << 1) | static_cast<uint64_t>(bit - '0');
    }
    const auto name = stateEnum.lookup(value);
    return name ? QString::fromStdString(*name) : QString();
}

} // namespace

// =============================================================================
// Construction
// =============================================================================

FsmEditorWidget::FsmEditorWidget(const QString& blockId, QWidget* parent)
    : QWidget(parent), blockId_(blockId) {
    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(16, 16));
    toolbar->setMovable(false);
    buildToolbar(toolbar);
    rootLayout->addWidget(toolbar);

    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    rootLayout->addWidget(mainSplitter_, 1);

    // ---- Left tabs: State Diagram | Outputs Matrix | 3-Block HDL ----
    leftTabs_ = new QTabWidget(mainSplitter_);
    leftTabs_->setObjectName(QStringLiteral("fsmLeftTabs"));

    fsmScene_ = new FsmScene(this);
    fsmView_ = new DiagramView(fsmScene_, leftTabs_);
    leftTabs_->addTab(fsmView_, tr("State Diagram"));

    leftTabs_->addTab(buildOutputsMatrixTab(), tr("Outputs Matrix"));

    threeBlockScene_ = new DiagramScene(this);
    threeBlockScene_->setReadOnly(true);
    threeBlockView_ = new DiagramView(threeBlockScene_, leftTabs_);
    leftTabs_->addTab(threeBlockView_, tr("3-Block HDL"));

    connect(threeBlockScene_, &DiagramScene::openSourceRequested, this, [this](const QString& blkId) {
        if (blkId == QStringLiteral("b_next_state")) {
            leftTabs_->setCurrentIndex(0);
        } else if (blkId == QStringLiteral("b_output_logic")) {
            leftTabs_->setCurrentIndex(1);
        }
    });
    connect(threeBlockScene_, &DiagramScene::openSubdiagramRequested, this, [this](const QString& blkId) {
        if (blkId == QStringLiteral("b_next_state")) {
            leftTabs_->setCurrentIndex(0);
        } else if (blkId == QStringLiteral("b_output_logic")) {
            leftTabs_->setCurrentIndex(1);
        }
    });

    // ---- Right tabs: Inspector | Live SystemVerilog (collapsible & hidden by default) ----
    rightTabs_ = new QTabWidget(mainSplitter_);
    rightTabs_->setObjectName(QStringLiteral("fsmRightTabs"));
    rightTabs_->addTab(buildInspectorPane(), tr("Inspector"));
    rightTabs_->addTab(buildSvPreviewPane(), tr("SystemVerilog"));
    rightTabs_->setVisible(false);

    mainSplitter_->addWidget(leftTabs_);
    mainSplitter_->addWidget(rightTabs_);
    mainSplitter_->setCollapsible(0, false);
    mainSplitter_->setCollapsible(1, true);
    mainSplitter_->setStretchFactor(0, 3);
    mainSplitter_->setStretchFactor(1, 2);

    installRightPanelFilters();

    // ---- Connections ----
    connect(fsmScene_, &FsmScene::specModified, this, &FsmEditorWidget::onSceneModified);
    connect(fsmScene_, &QGraphicsScene::selectionChanged, this, &FsmEditorWidget::onSelectionChanged);
    connect(fsmScene_, &FsmScene::undoRedoChanged, this, &FsmEditorWidget::updateUndoRedoButtons);
    connect(fsmScene_, &FsmScene::transitionModeChanged, this, [this](bool on) {
        transitionModeAction_->setChecked(on);
        fsmView_->setIdleCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    });
    connect(fsmScene_, &FsmScene::statusMessage, this, &FsmEditorWidget::statusMessage);
    connect(fsmScene_, &FsmScene::stateDoubleClicked, this, &FsmEditorWidget::openInlineStateEditor);
    connect(fsmScene_, &FsmScene::canvasDoubleClicked, this, [this](const QPointF& scenePos) {
        closeInlinePopup(true);
        if (FsmStateItem* st = fsmScene_->addNewState(scenePos)) {
            openInlineStateEditor(st->id());
        }
    });
    connect(fsmScene_, &FsmScene::transitionClicked, this, &FsmEditorWidget::openInlineTransitionEditor);
    connect(fsmScene_, &FsmScene::transitionCreated, this, &FsmEditorWidget::openInlineTransitionEditor);
    connect(fsmScene_, &FsmScene::stateContextMenuRequested, this, &FsmEditorWidget::showStateContextMenu);
    connect(fsmScene_, &FsmScene::transitionContextMenuRequested, this, &FsmEditorWidget::showTransitionContextMenu);
    connect(fsmScene_, &FsmScene::canvasContextMenuRequested, this, &FsmEditorWidget::showCanvasContextMenu);

    connect(fsmView_, &DiagramView::zoomChanged, this, [this](double factor) {
        closeInlinePopup(true);
        if (leftTabs_->currentIndex() == 0) {
            Q_EMIT zoomChanged(factor);
        }
    });
    connect(threeBlockView_, &DiagramView::zoomChanged, this, [this](double factor) {
        if (leftTabs_->currentIndex() == 2) {
            Q_EMIT zoomChanged(factor);
        }
    });
    connect(fsmView_->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, [this](int) { closeInlinePopup(true); });
    connect(fsmView_->verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this](int) { closeInlinePopup(true); });

    if (qApp != nullptr) {
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
            if (inlinePopup_ == nullptr || closingInlinePopup_) return;
            if (now != nullptr && (now == inlinePopup_ || inlinePopup_->isAncestorOf(now))) {
                return;
            }
            if (inlineEdit_ != nullptr && inlineEdit_->completer() != nullptr &&
                inlineEdit_->completer()->popup() != nullptr && now != nullptr &&
                (now == inlineEdit_->completer()->popup() ||
                 inlineEdit_->completer()->popup()->isAncestorOf(now))) {
                return;
            }
            closeInlinePopup(true);
        });
    }

    connect(outputsMatrix_, &QTableWidget::cellChanged,
            this, &FsmEditorWidget::onOutputsMatrixCellChanged);
    connect(leftTabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        closeInlinePopup(true);
        if (idx == 2) {
            if (threeBlockDirty_) {
                refreshThreeBlockDiagram();
            }
            threeBlockView_->fitDiagramInView();
        }
        Q_EMIT zoomChanged(currentZoomFactor());
    });
    connect(rightTabs_, &QTabWidget::currentChanged, this, [this](int) {
        syncSidePanelActions();
    });
    connect(mainSplitter_, &QSplitter::splitterMoved, this, [this](int, int) {
        const QList<int> sizes = mainSplitter_->sizes();
        if (sizes.size() >= 2 && sizes[1] <= 0 && rightTabs_->isVisible()) {
            rightTabs_->setVisible(false);
            syncSidePanelActions();
        } else if (sizes.size() >= 2 && sizes[1] > 100) {
            lastSidePanelWidth_ = sizes[1];
        }
    });
    syncSidePanelActions();
}

FsmEditorWidget::~FsmEditorWidget() {
    populating_ = true;
    closeInlinePopup(false);
    if (fsmScene_ != nullptr) {
        fsmScene_->disconnect(this);
    }
    if (threeBlockScene_ != nullptr) {
        threeBlockScene_->clearLiveValues();
    }
}

void FsmEditorWidget::buildToolbar(QToolBar* bar) {
    addStateAction_ = bar->addAction(tr("+ State"));
    addStateAction_->setToolTip(tr("Add a new state circle (or double-click empty canvas)"));
    connect(addStateAction_, &QAction::triggered, this, [this]() {
        leftTabs_->setCurrentIndex(0);
        closeInlinePopup(true);
        if (FsmStateItem* st = fsmScene_->addNewState(nextStatePos())) {
            openInlineStateEditor(st->id());
        }
    });

    transitionModeAction_ = bar->addAction(tr("Draw Transition"));
    transitionModeAction_->setCheckable(true);
    transitionModeAction_->setToolTip(
        tr("Draw a transition (W) — or drag from any state border / Alt+drag anytime"));
    connect(transitionModeAction_, &QAction::toggled, this, [this](bool on) {
        fsmScene_->setTransitionMode(on);
    });

    setResetAction_ = bar->addAction(tr("Set Reset State"));
    setResetAction_->setToolTip(tr("Mark the selected state as the FSM reset state"));
    connect(setResetAction_, &QAction::triggered, this, [this]() {
        for (QGraphicsItem* item : fsmScene_->selectedItems()) {
            if (auto* st = dynamic_cast<FsmStateItem*>(item)) {
                fsmScene_->setResetStateId(st->id());
                return;
            }
        }
        Q_EMIT statusMessage(tr("Select a state first to mark it as the reset state."));
    });

    bar->addSeparator();

    autoLayoutAction_ = bar->addAction(tr("Auto Layout"));
    autoLayoutAction_->setToolTip(tr("Arrange states cleanly from the reset state"));
    connect(autoLayoutAction_, &QAction::triggered, this, [this]() {
        closeInlinePopup(true);
        fsmScene_->autoLayout();
        fsmView_->fitDiagramInView();
    });

    showOutputsAction_ = bar->addAction(tr("Show Outputs"));
    showOutputsAction_->setCheckable(true);
    showOutputsAction_->setChecked(true);
    showOutputsAction_->setToolTip(tr("Show Moore/Mealy output assignments inside state circles"));
    connect(showOutputsAction_, &QAction::toggled, this, [this](bool on) {
        if (!populating_) {
            fsmScene_->setShowOutputsOnStates(on);
        }
    });

    syncPortsAction_ = bar->addAction(tr("Sync Canvas Wires"));
    syncPortsAction_->setToolTip(tr("Import any signals wired to this FSM block on the main diagram"));
    connect(syncPortsAction_, &QAction::triggered, this, [this]() {
        Q_EMIT syncPortsRequested(blockId_);
    });

    fitViewAction_ = bar->addAction(tr("Fit View"));
    fitViewAction_->setToolTip(tr("Fit diagram to view (F)"));
    connect(fitViewAction_, &QAction::triggered, this, [this]() {
        if (leftTabs_->currentIndex() == 2) {
            threeBlockView_->fitDiagramInView();
        } else {
            fsmView_->fitDiagramInView();
        }
    });

    bar->addSeparator();

    undoAction_ = bar->addAction(tr("Undo"));
    undoAction_->setToolTip(tr("Undo last FSM change (Ctrl+Z)"));
    undoAction_->setEnabled(false);
    connect(undoAction_, &QAction::triggered, this, [this]() { undo(); });

    redoAction_ = bar->addAction(tr("Redo"));
    redoAction_->setToolTip(tr("Redo FSM change (Ctrl+Shift+Z / Ctrl+Y)"));
    redoAction_->setEnabled(false);
    connect(redoAction_, &QAction::triggered, this, [this]() { redo(); });

    auto* spacer = new QWidget(bar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(spacer);

    inspectorPanelAction_ = bar->addAction(tr("Inspector"));
    inspectorPanelAction_->setObjectName(QStringLiteral("fsmInspectorToggleAction"));
    inspectorPanelAction_->setCheckable(true);
    inspectorPanelAction_->setToolTip(tr("Show or hide the optional FSM Inspector side panel"));
    connect(inspectorPanelAction_, &QAction::triggered, this, [this](bool checked) {
        if (checked) {
            setSidePanelVisible(true, 0);
        } else if (rightTabs_->isVisible() && rightTabs_->currentIndex() == 0) {
            setSidePanelVisible(false);
        } else {
            setSidePanelVisible(true, 0);
        }
    });

    svPanelAction_ = bar->addAction(tr("SystemVerilog"));
    svPanelAction_->setObjectName(QStringLiteral("fsmSvToggleAction"));
    svPanelAction_->setCheckable(true);
    svPanelAction_->setToolTip(tr("Show or hide the live SystemVerilog preview panel"));
    connect(svPanelAction_, &QAction::triggered, this, [this](bool checked) {
        if (checked) {
            setSidePanelVisible(true, 1);
        } else if (rightTabs_->isVisible() && rightTabs_->currentIndex() == 1) {
            setSidePanelVisible(false);
        } else {
            setSidePanelVisible(true, 1);
        }
    });
}

QWidget* FsmEditorWidget::buildOutputsMatrixTab() {
    auto* container = new QWidget(leftTabs_);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto* topRow = new QHBoxLayout();
    auto* addOutBtn = new QPushButton(tr("+ Output"), container);
    addOutBtn->setToolTip(tr("Add a new output signal column to this FSM"));
    auto* remOutBtn = new QPushButton(tr("- Remove Output"), container);
    remOutBtn->setToolTip(tr("Remove the currently selected output signal column"));
    auto* hint = new QLabel(tr("Edit cells to override state outputs; clear a cell to inherit Default."), container);
    hint->setObjectName(QStringLiteral("inspectorHint"));

    topRow->addWidget(addOutBtn);
    topRow->addWidget(remOutBtn);
    topRow->addSpacing(8);
    topRow->addWidget(hint, 1);
    layout->addLayout(topRow);

    outputsMatrix_ = new QTableWidget(container);
    outputsMatrix_->setObjectName(QStringLiteral("fsmOutputsMatrix"));
    outputsMatrix_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    outputsMatrix_->horizontalHeader()->setStretchLastSection(true);
    outputsMatrix_->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    outputsMatrix_->verticalHeader()->setDefaultSectionSize(28);
    layout->addWidget(outputsMatrix_, 1);

    connect(outputsMatrix_->horizontalHeader(), &QHeaderView::customContextMenuRequested,
            this, [this](const QPoint& pos) {
        const int col = outputsMatrix_->horizontalHeader()->logicalIndexAt(pos);
        circus::FsmSpec sp = fsmScene_->spec();
        if (col < 0 || col >= static_cast<int>(sp.outputs.size())) return;
        QMenu menu(this);
        QAction* renAct = menu.addAction(tr("Rename Output..."));
        QAction* remAct = menu.addAction(tr("Remove Output"));
        QAction* chosen = menu.exec(outputsMatrix_->horizontalHeader()->mapToGlobal(pos));
        if (chosen == renAct) {
            bool ok = false;
            const QString cur = QString::fromStdString(sp.outputs[static_cast<size_t>(col)].name);
            const QString next = QInputDialog::getText(
                this, tr("Rename Output"), tr("Output signal name:"), QLineEdit::Normal, cur, &ok).trimmed();
            if (ok && !next.isEmpty() && next != cur) {
                const std::string oldName = sp.outputs[static_cast<size_t>(col)].name;
                const std::string newName = next.toStdString();
                sp.outputs[static_cast<size_t>(col)].name = newName;
                for (auto& st : sp.states) {
                    for (auto& oa : st.outputs) {
                        if (oa.signal == oldName) oa.signal = newName;
                    }
                }
                for (auto& trItem : sp.transitions) {
                    for (auto& oa : trItem.mealyOutputs) {
                        if (oa.signal == oldName) oa.signal = newName;
                    }
                }
                fsmScene_->replaceSpec(sp);
            }
        } else if (chosen == remAct) {
            sp.outputs.erase(sp.outputs.begin() + col);
            fsmScene_->setMetaSettings(sp);
        }
    });

    connect(addOutBtn, &QPushButton::clicked, this, [this]() {
        circus::FsmSpec sp = fsmScene_->spec();
        std::set<std::string> used;
        for (const auto& p : sp.outputs) used.insert(p.name);
        std::string name;
        for (int i = 0;; ++i) {
            name = "out_" + std::to_string(i);
            if (used.count(name) == 0) break;
        }
        circus::FsmPort p;
        p.name = name;
        p.dir = circus::PortDir::Output;
        p.width = 1;
        p.defaultValue = "1'b0";
        sp.outputs.push_back(std::move(p));
        fsmScene_->setMetaSettings(sp);
    });
    connect(remOutBtn, &QPushButton::clicked, this, [this]() {
        const int col = outputsMatrix_->currentColumn();
        circus::FsmSpec sp = fsmScene_->spec();
        if (col >= 0 && col < static_cast<int>(sp.outputs.size())) {
            sp.outputs.erase(sp.outputs.begin() + col);
            fsmScene_->setMetaSettings(sp);
        }
    });

    return container;
}

QWidget* FsmEditorWidget::buildInspectorPane() {
    auto* container = new QWidget(this);
    auto* outerLayout = new QVBoxLayout(container);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    // Clear 3-way page switcher so users never lose track of FSM Settings vs selection.
    auto* navBar = new QWidget(container);
    auto* navLayout = new QHBoxLayout(navBar);
    navLayout->setContentsMargins(8, 6, 8, 6);
    navLayout->setSpacing(4);

    navFsmBtn_ = new QPushButton(tr("FSM"), navBar);
    navFsmBtn_->setCheckable(true);
    navFsmBtn_->setToolTip(tr("Edit FSM encoding, reset, and input/output ports"));

    navStateBtn_ = new QPushButton(tr("State"), navBar);
    navStateBtn_->setCheckable(true);
    navStateBtn_->setToolTip(tr("Edit properties of the selected state"));

    navTransBtn_ = new QPushButton(tr("Transition"), navBar);
    navTransBtn_->setCheckable(true);
    navTransBtn_->setToolTip(tr("Edit properties of the selected transition"));

    navLayout->addWidget(navFsmBtn_);
    navLayout->addWidget(navStateBtn_);
    navLayout->addWidget(navTransBtn_);
    outerLayout->addWidget(navBar);

    auto* scroll = new QScrollArea(container);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    inspectorStack_ = new QStackedWidget(scroll);
    fsmSettingsPage_ = buildFsmSettingsPage();
    statePage_       = buildStatePage();
    transitionPage_  = buildTransitionPage();

    inspectorStack_->addWidget(fsmSettingsPage_);
    inspectorStack_->addWidget(statePage_);
    inspectorStack_->addWidget(transitionPage_);

    scroll->setWidget(inspectorStack_);
    outerLayout->addWidget(scroll, 1);

    connect(navFsmBtn_, &QPushButton::clicked, this, [this]() {
        showFsmSettings();
    });
    connect(navStateBtn_, &QPushButton::clicked, this, [this]() {
        if (!selectedStateId_.isEmpty()) {
            if (FsmStateItem* st = fsmScene_->findStateItem(selectedStateId_)) {
                showStateProperties(st);
                return;
            }
        }
        for (QGraphicsItem* item : fsmScene_->selectedItems()) {
            if (auto* st = dynamic_cast<FsmStateItem*>(item)) {
                showStateProperties(st);
                return;
            }
        }
        syncInspectorNavButtons();
    });
    connect(navTransBtn_, &QPushButton::clicked, this, [this]() {
        if (!selectedTransitionId_.isEmpty()) {
            if (FsmTransitionItem* tr = fsmScene_->findTransitionItem(selectedTransitionId_)) {
                showTransitionProperties(tr);
                return;
            }
        }
        for (QGraphicsItem* item : fsmScene_->selectedItems()) {
            if (auto* tr = dynamic_cast<FsmTransitionItem*>(item)) {
                showTransitionProperties(tr);
                return;
            }
        }
        syncInspectorNavButtons();
    });

    return container;
}

QWidget* FsmEditorWidget::buildFsmSettingsPage() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    fsmHeaderLabel_ = new QLabel(tr("FSM Settings"), page);
    QFont hf = fsmHeaderLabel_->font();
    hf.setBold(true);
    hf.setPointSize(hf.pointSize() + 1);
    fsmHeaderLabel_->setFont(hf);
    layout->addWidget(fsmHeaderLabel_);

    auto* form = new QFormLayout();
    stateTypeEdit_ = new QLineEdit(page);
    stateTypeEdit_->setPlaceholderText(QStringLiteral("state_t"));
    form->addRow(tr("State Type:"), stateTypeEdit_);

    encodingCombo_ = new QComboBox(page);
    encodingCombo_->addItem(tr("Binary (compact)"), QStringLiteral("binary"));
    encodingCombo_->addItem(tr("One-Hot"), QStringLiteral("one_hot"));
    encodingCombo_->addItem(tr("Gray Code"), QStringLiteral("gray"));
    form->addRow(tr("Encoding:"), encodingCombo_);

    resetKindCombo_ = new QComboBox(page);
    resetKindCombo_->addItem(tr("Asynchronous"), QStringLiteral("async"));
    resetKindCombo_->addItem(tr("Synchronous"), QStringLiteral("sync"));
    form->addRow(tr("Reset:"), resetKindCombo_);

    exposeStateCheck_ = new QCheckBox(tr("Expose state_o debug output port"), page);
    form->addRow(QString(), exposeStateCheck_);
    layout->addLayout(form);

    // ---- Inputs group ----
    auto* inBox = new QGroupBox(tr("Input Ports"), page);
    auto* inLay = new QVBoxLayout(inBox);
    inputsTable_ = new QTableWidget(0, 2, inBox);
    inputsTable_->setObjectName(QStringLiteral("fsmInputsTable"));
    inputsTable_->setHorizontalHeaderLabels({tr("Name"), tr("Width")});
    inputsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    inputsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    inputsTable_->verticalHeader()->setVisible(false);
    inputsTable_->setMinimumHeight(110);
    inLay->addWidget(inputsTable_);

    auto* inBtnRow = new QHBoxLayout();
    auto* addInBtn = new QPushButton(tr("+ Input"), inBox);
    auto* remInBtn = new QPushButton(tr("- Remove"), inBox);
    remInBtn->setToolTip(tr("Remove selected input port(s) (Del)"));
    inBtnRow->addWidget(addInBtn);
    inBtnRow->addWidget(remInBtn);
    inBtnRow->addStretch();
    inLay->addLayout(inBtnRow);
    layout->addWidget(inBox);

    // ---- Outputs group ----
    auto* outBox = new QGroupBox(tr("Output Ports (with Latch-Free Defaults)"), page);
    auto* outLay = new QVBoxLayout(outBox);
    outputsTable_ = new QTableWidget(0, 3, outBox);
    outputsTable_->setObjectName(QStringLiteral("fsmOutputsTable"));
    outputsTable_->setHorizontalHeaderLabels({tr("Name"), tr("Width"), tr("Default")});
    outputsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    outputsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    outputsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    outputsTable_->verticalHeader()->setVisible(false);
    outputsTable_->setMinimumHeight(130);
    outLay->addWidget(outputsTable_);

    auto* outBtnRow = new QHBoxLayout();
    auto* addOutBtn = new QPushButton(tr("+ Output"), outBox);
    auto* remOutBtn = new QPushButton(tr("- Remove"), outBox);
    remOutBtn->setToolTip(tr("Remove selected output port(s) (Del)"));
    outBtnRow->addWidget(addOutBtn);
    outBtnRow->addWidget(remOutBtn);
    outBtnRow->addStretch();
    outLay->addLayout(outBtnRow);
    layout->addWidget(outBox);

    layout->addStretch();

    // Wiring edits back to FSM spec.
    connect(stateTypeEdit_, &QLineEdit::editingFinished, this, &FsmEditorWidget::applyFsmSettingsEdits);
    connect(encodingCombo_, &QComboBox::currentIndexChanged, this, &FsmEditorWidget::applyFsmSettingsEdits);
    connect(resetKindCombo_, &QComboBox::currentIndexChanged, this, &FsmEditorWidget::applyFsmSettingsEdits);
    connect(exposeStateCheck_, &QCheckBox::toggled, this, &FsmEditorWidget::applyFsmSettingsEdits);
    connect(inputsTable_, &QTableWidget::cellChanged, this, &FsmEditorWidget::applyFsmSettingsEdits);
    connect(outputsTable_, &QTableWidget::cellChanged, this, &FsmEditorWidget::applyFsmSettingsEdits);

    connect(addInBtn, &QPushButton::clicked, this, [this]() {
        const int row = inputsTable_->rowCount();
        {
            QSignalBlocker b(inputsTable_);
            inputsTable_->insertRow(row);
            inputsTable_->setItem(row, 0, new QTableWidgetItem(QStringLiteral("in_%1").arg(row)));
            inputsTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1")));
            inputsTable_->setCurrentCell(row, 0);
        }
        applyFsmSettingsEdits();
    });
    connect(remInBtn, &QPushButton::clicked, this, [this]() {
        removeSelectedTableRows(inputsTable_, [this]() { applyFsmSettingsEdits(); });
    });
    connect(addOutBtn, &QPushButton::clicked, this, [this]() {
        const int row = outputsTable_->rowCount();
        {
            QSignalBlocker b(outputsTable_);
            outputsTable_->insertRow(row);
            outputsTable_->setItem(row, 0, new QTableWidgetItem(QStringLiteral("out_%1").arg(row)));
            outputsTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1")));
            outputsTable_->setItem(row, 2, new QTableWidgetItem(QStringLiteral("1'b0")));
            outputsTable_->setCurrentCell(row, 0);
        }
        applyFsmSettingsEdits();
    });
    connect(remOutBtn, &QPushButton::clicked, this, [this]() {
        removeSelectedTableRows(outputsTable_, [this]() { applyFsmSettingsEdits(); });
    });

    return page;
}

QWidget* FsmEditorWidget::buildStatePage() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    auto* hdr = new QLabel(tr("State Properties"), page);
    QFont hf = hdr->font();
    hf.setBold(true);
    hf.setPointSize(hf.pointSize() + 1);
    hdr->setFont(hf);
    layout->addWidget(hdr);

    auto* form = new QFormLayout();
    stateNameEdit_ = new QLineEdit(page);
    form->addRow(tr("State Name:"), stateNameEdit_);

    stateResetCheck_ = new QCheckBox(tr("Initial / Reset State"), page);
    form->addRow(QString(), stateResetCheck_);

    stateColorCombo_ = new QComboBox(page);
    for (const auto& preset : kStateColorPresets) {
        stateColorCombo_->addItem(tr(preset.label), QString::fromLatin1(preset.hex));
    }
    form->addRow(tr("Circle Color:"), stateColorCombo_);

    stateRadiusSpin_ = new QSpinBox(page);
    stateRadiusSpin_->setRange(36, 110);
    stateRadiusSpin_->setKeyboardTracking(false);
    stateRadiusSpin_->setSuffix(QStringLiteral(" px"));
    form->addRow(tr("Radius:"), stateRadiusSpin_);
    layout->addLayout(form);

    auto* outBox = new QGroupBox(tr("Outputs in This State (Moore & Conditional Mealy)"), page);
    auto* outLay = new QVBoxLayout(outBox);
    stateOutputsTable_ = new QTableWidget(0, 3, outBox);
    stateOutputsTable_->setObjectName(QStringLiteral("fsmStateOutputsTable"));
    stateOutputsTable_->setHorizontalHeaderLabels({tr("Signal"), tr("Value"), tr("If Condition (opt)")});
    stateOutputsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    stateOutputsTable_->verticalHeader()->setVisible(false);
    stateOutputsTable_->setMinimumHeight(160);
    outLay->addWidget(stateOutputsTable_);

    auto* btnRow = new QHBoxLayout();
    auto* addBtn = new QPushButton(tr("+ Output Assign"), outBox);
    auto* remBtn = new QPushButton(tr("- Remove"), outBox);
    remBtn->setToolTip(tr("Remove selected output assignment(s) (Del)"));
    btnRow->addWidget(addBtn);
    btnRow->addWidget(remBtn);
    btnRow->addStretch();
    outLay->addLayout(btnRow);
    layout->addWidget(outBox);

    layout->addStretch();

    connect(stateNameEdit_, &QLineEdit::editingFinished, this, &FsmEditorWidget::applyStateEdits);
    connect(stateResetCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (!populating_ && on && !selectedStateId_.isEmpty()) {
            fsmScene_->setResetStateId(selectedStateId_);
        }
    });
    connect(stateColorCombo_, &QComboBox::currentIndexChanged, this, &FsmEditorWidget::applyStateEdits);
    connect(stateRadiusSpin_, qOverload<int>(&QSpinBox::valueChanged), this, &FsmEditorWidget::applyStateEdits);
    connect(stateOutputsTable_, &QTableWidget::cellChanged, this, &FsmEditorWidget::applyStateEdits);

    connect(addBtn, &QPushButton::clicked, this, [this]() {
        const auto sp = fsmScene_->spec();
        const QString defaultSig = sp.outputs.empty()
            ? QStringLiteral("out_0")
            : QString::fromStdString(sp.outputs.front().name);
        const int row = stateOutputsTable_->rowCount();
        {
            QSignalBlocker b(stateOutputsTable_);
            stateOutputsTable_->insertRow(row);
            stateOutputsTable_->setItem(row, 0, new QTableWidgetItem(defaultSig));
            stateOutputsTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1'b1")));
            stateOutputsTable_->setItem(row, 2, new QTableWidgetItem(QString()));
            stateOutputsTable_->setCurrentCell(row, 0);
        }
        applyStateEdits();
    });
    connect(remBtn, &QPushButton::clicked, this, [this]() {
        removeSelectedTableRows(stateOutputsTable_, [this]() { applyStateEdits(); });
    });

    return page;
}

QWidget* FsmEditorWidget::buildTransitionPage() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    auto* hdr = new QLabel(tr("Transition Properties"), page);
    QFont hf = hdr->font();
    hf.setBold(true);
    hf.setPointSize(hf.pointSize() + 1);
    hdr->setFont(hf);
    layout->addWidget(hdr);

    transEndsLabel_ = new QLabel(page);
    transEndsLabel_->setFont(monospaceFont(9.5));
    layout->addWidget(transEndsLabel_);

    auto* form = new QFormLayout();
    transCondEdit_ = new QLineEdit(page);
    transCondEdit_->setFont(monospaceFont(9.5));
    transCondEdit_->setPlaceholderText(tr("e.g. ~dwait && halt  (blank = unconditional)"));
    form->addRow(tr("Guard Condition:"), transCondEdit_);

    transPrioritySpin_ = new QSpinBox(page);
    transPrioritySpin_->setRange(std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
    transPrioritySpin_->setKeyboardTracking(false);
    transPrioritySpin_->setToolTip(tr("Lower priority is evaluated first in if / else if"));
    form->addRow(tr("Priority:"), transPrioritySpin_);

    transCtrlXSpin_ = new QDoubleSpinBox(page);
    transCtrlXSpin_->setRange(-500.0, 500.0);
    transCtrlXSpin_->setSingleStep(15.0);
    transCtrlXSpin_->setKeyboardTracking(false);
    form->addRow(tr("Curve Offset X:"), transCtrlXSpin_);

    transCtrlYSpin_ = new QDoubleSpinBox(page);
    transCtrlYSpin_->setRange(-500.0, 500.0);
    transCtrlYSpin_->setSingleStep(15.0);
    transCtrlYSpin_->setKeyboardTracking(false);
    form->addRow(tr("Curve Offset Y:"), transCtrlYSpin_);

    auto* resetCurveBtn = new QPushButton(tr("Reset Curve"), page);
    form->addRow(QString(), resetCurveBtn);
    layout->addLayout(form);

    auto* mealyBox = new QGroupBox(tr("Mealy Outputs on Transition"), page);
    auto* mealyLay = new QVBoxLayout(mealyBox);
    transMealyTable_ = new QTableWidget(0, 3, mealyBox);
    transMealyTable_->setObjectName(QStringLiteral("fsmTransMealyTable"));
    transMealyTable_->setHorizontalHeaderLabels({tr("Signal"), tr("Value"), tr("If Condition (opt)")});
    transMealyTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    transMealyTable_->verticalHeader()->setVisible(false);
    transMealyTable_->setMinimumHeight(130);
    mealyLay->addWidget(transMealyTable_);

    auto* btnRow = new QHBoxLayout();
    auto* addBtn = new QPushButton(tr("+ Mealy Output"), mealyBox);
    auto* remBtn = new QPushButton(tr("- Remove"), mealyBox);
    remBtn->setToolTip(tr("Remove selected Mealy output(s) (Del)"));
    btnRow->addWidget(addBtn);
    btnRow->addWidget(remBtn);
    btnRow->addStretch();
    mealyLay->addLayout(btnRow);
    layout->addWidget(mealyBox);

    layout->addStretch();

    connect(transCondEdit_, &QLineEdit::editingFinished, this, &FsmEditorWidget::applyTransitionEdits);
    connect(transPrioritySpin_, qOverload<int>(&QSpinBox::valueChanged), this, &FsmEditorWidget::applyTransitionEdits);
    connect(transCtrlXSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &FsmEditorWidget::applyTransitionEdits);
    connect(transCtrlYSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &FsmEditorWidget::applyTransitionEdits);
    connect(transMealyTable_, &QTableWidget::cellChanged, this, &FsmEditorWidget::applyTransitionEdits);

    connect(resetCurveBtn, &QPushButton::clicked, this, [this]() {
        {
            const QSignalBlocker blockX(transCtrlXSpin_);
            const QSignalBlocker blockY(transCtrlYSpin_);
            transCtrlXSpin_->setValue(0.0);
            transCtrlYSpin_->setValue(0.0);
        }
        applyTransitionEdits();
    });
    connect(addBtn, &QPushButton::clicked, this, [this]() {
        const auto sp = fsmScene_->spec();
        const QString defaultSig = sp.outputs.empty()
            ? QStringLiteral("out_0")
            : QString::fromStdString(sp.outputs.front().name);
        const int row = transMealyTable_->rowCount();
        {
            QSignalBlocker b(transMealyTable_);
            transMealyTable_->insertRow(row);
            transMealyTable_->setItem(row, 0, new QTableWidgetItem(defaultSig));
            transMealyTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1'b1")));
            transMealyTable_->setItem(row, 2, new QTableWidgetItem(QString()));
            transMealyTable_->setCurrentCell(row, 0);
        }
        applyTransitionEdits();
    });
    connect(remBtn, &QPushButton::clicked, this, [this]() {
        removeSelectedTableRows(transMealyTable_, [this]() { applyTransitionEdits(); });
    });

    return page;
}

QWidget* FsmEditorWidget::buildSvPreviewPane() {
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    validationBanner_ = new QLabel(page);
    validationBanner_->setWordWrap(true);
    layout->addWidget(validationBanner_);
    // An edge with a missing endpoint has no curve to select on the canvas.
    removeBrokenEdge_ = new QPushButton(tr("Remove broken transition"), page);
    removeBrokenEdge_->setObjectName(QStringLiteral("removeBrokenTransition"));
    layout->addWidget(removeBrokenEdge_);
    connect(removeBrokenEdge_, &QPushButton::clicked, this, [this]() {
        if (auto* edge = firstBrokenTransition()) {
            fsmScene_->clearSelection();
            edge->setSelected(true);
            fsmScene_->deleteSelection();
        }
    });

    svPreviewEdit_ = new QPlainTextEdit(page);
    svPreviewEdit_->setObjectName(QStringLiteral("fsmSvPreview"));
    svPreviewEdit_->setReadOnly(true);
    svPreviewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    svPreviewEdit_->setFont(monospaceFont(9.0));
    new SvHighlighter(svPreviewEdit_->document());
    layout->addWidget(svPreviewEdit_, 1);

    auto* btnRow = new QHBoxLayout();
    copySvBtn_ = new QPushButton(tr("Copy SystemVerilog"), page);
    writeSvBtn_ = new QPushButton(tr("Write .sv File..."), page);
    btnRow->addWidget(copySvBtn_);
    btnRow->addWidget(writeSvBtn_);
    btnRow->addStretch();
    layout->addLayout(btnRow);

    connect(copySvBtn_, &QPushButton::clicked, this, [this]() {
        if (QClipboard* cb = QApplication::clipboard()) {
            cb->setText(svPreviewEdit_->toPlainText());
            Q_EMIT statusMessage(tr("Copied generated SystemVerilog to clipboard."));
        }
    });
    connect(writeSvBtn_, &QPushButton::clicked, this, [this]() {
        Q_EMIT writeSvRequested(blockId_);
    });

    return page;
}

// =============================================================================
// Loading, syncing, and live updates
// =============================================================================

void FsmEditorWidget::loadFromBlock(const circus::Diagram& parentDiagram,
                                    const circus::DiagramBlock& block) {
    closeInlinePopup(false);
    populating_ = true;
    parentContext_ = parentDiagram;
    blockMeta_ = block;
    blockId_ = QString::fromStdString(block.id);

    circus::FsmSpec spec = block.fsm.has_value() ? *block.fsm : circus::makeDefaultFsmSpec();
    fsmScene_->loadSpec(spec);
    showOutputsAction_->setChecked(spec.showOutputsOnStates);
    populating_ = false;

    writeSvBtn_->setText(tr("Write %1.sv...").arg(
        QString::fromStdString(block.moduleName.empty() ? "fsm" : block.moduleName)));

    refreshInspector();
    refreshOutputsMatrix();
    refreshThreeBlockDiagram();
    refreshSystemVerilogPreview();
    updateUndoRedoButtons();
    fsmView_->fitDiagramInView();
}

void FsmEditorWidget::commitInlineEdit() {
    closeInlinePopup(true);
}

void FsmEditorWidget::syncBlockContext(const circus::Diagram& parentDiagram,
                                       const circus::DiagramBlock& block) {
    const bool contextChanged =
        (parentContext_.topModule != parentDiagram.topModule) ||
        (parentContext_.clockName != parentDiagram.clockName) ||
        (parentContext_.resetName != parentDiagram.resetName) ||
        (parentContext_.resetActiveLow != parentDiagram.resetActiveLow) ||
        (parentContext_.enums.size() != parentDiagram.enums.size()) ||
        (blockMeta_.moduleName != block.moduleName) ||
        (blockMeta_.instanceName != block.instanceName) ||
        (blockMeta_.source.file != block.source.file) ||
        (blockMeta_.source.line != block.source.line);
    if (!contextChanged) {
        return;
    }

    parentContext_ = parentDiagram;
    blockMeta_.moduleName   = block.moduleName;
    blockMeta_.instanceName = block.instanceName;
    blockMeta_.source       = block.source;

    writeSvBtn_->setText(tr("Write %1.sv...").arg(
        QString::fromStdString(block.moduleName.empty() ? "fsm" : block.moduleName)));
    if (inspectorStack_->currentWidget() == fsmSettingsPage_) {
        fsmHeaderLabel_->setText(tr("FSM: %1 (%2)")
                                     .arg(QString::fromStdString(blockMeta_.moduleName),
                                          QString::fromStdString(blockMeta_.instanceName)));
    }
    threeBlockDirty_ = true;
    if (leftTabs_->currentIndex() == 2) {
        refreshThreeBlockDiagram();
    }
    refreshSystemVerilogPreview();
}

bool FsmEditorWidget::canUndo() const {
    return fsmScene_ != nullptr && fsmScene_->canUndo();
}

bool FsmEditorWidget::canRedo() const {
    return fsmScene_ != nullptr && fsmScene_->canRedo();
}

void FsmEditorWidget::undo() {
    closeInlinePopup(false);
    if (fsmScene_ != nullptr) fsmScene_->undo();
}

void FsmEditorWidget::redo() {
    closeInlinePopup(false);
    if (fsmScene_ != nullptr) fsmScene_->redo();
}

void FsmEditorWidget::deleteSelection() {
    // If the user has focus on one of the right-panel tables (and is not editing text
    // inside a cell), Delete removes the selected row(s) just like clicking "- Remove".
    QWidget* fw = QApplication::focusWidget();
    auto isEditingCell = [](const QTableWidget* tbl) {
        if (tbl == nullptr || tbl->viewport() == nullptr) return false;
        QWidget* cur = QApplication::focusWidget();
        return cur != nullptr && tbl->viewport()->isAncestorOf(cur) &&
               (qobject_cast<QLineEdit*>(cur) != nullptr ||
                qobject_cast<QAbstractSpinBox*>(cur) != nullptr);
    };
    auto isTableFocused = [fw, &isEditingCell](QTableWidget* tbl) {
        if (tbl == nullptr || fw == nullptr) return false;
        if (isEditingCell(tbl)) return false;
        return fw == tbl || tbl->isAncestorOf(fw);
    };
    if (isTableFocused(inputsTable_)) {
        removeSelectedTableRows(inputsTable_, [this]() { applyFsmSettingsEdits(); });
        return;
    }
    if (isTableFocused(outputsTable_)) {
        removeSelectedTableRows(outputsTable_, [this]() { applyFsmSettingsEdits(); });
        return;
    }
    if (isTableFocused(stateOutputsTable_)) {
        removeSelectedTableRows(stateOutputsTable_, [this]() { applyStateEdits(); });
        return;
    }
    if (isTableFocused(transMealyTable_)) {
        removeSelectedTableRows(transMealyTable_, [this]() { applyTransitionEdits(); });
        return;
    }
    if (isTableFocused(outputsMatrix_)) {
        QKeyEvent delEv(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        eventFilter(outputsMatrix_, &delEv);
        return;
    }

    if (fsmScene_ != nullptr && leftTabs_->currentIndex() == 0) {
        closeInlinePopup(false);
        fsmScene_->deleteSelection();
    }
}

void FsmEditorWidget::selectAll() {
    if (leftTabs_->currentIndex() == 1 && outputsMatrix_ != nullptr) {
        outputsMatrix_->selectAll();
        return;
    }
    if (fsmScene_ != nullptr && leftTabs_->currentIndex() == 0) {
        for (FsmStateItem* st : fsmScene_->stateItems()) {
            st->setSelected(true);
        }
        for (FsmTransitionItem* tr : fsmScene_->transitionItems()) {
            tr->setSelected(true);
        }
    }
}

void FsmEditorWidget::toggleTransitionMode() {
    if (leftTabs_->currentIndex() != 0) {
        leftTabs_->setCurrentIndex(0);
    }
    if (fsmScene_ != nullptr) {
        fsmScene_->setTransitionMode(!fsmScene_->transitionMode());
    }
}

double FsmEditorWidget::currentZoomFactor() const {
    if (leftTabs_ != nullptr && leftTabs_->currentIndex() == 2 && threeBlockView_ != nullptr) {
        return threeBlockView_->zoomFactor();
    }
    return fsmView_ != nullptr ? fsmView_->zoomFactor() : 1.0;
}

bool FsmEditorWidget::isSidePanelVisible() const {
    return rightTabs_ != nullptr && rightTabs_->isVisible();
}

void FsmEditorWidget::setSidePanelVisible(bool visible, int tabIndex) {
    if (rightTabs_ == nullptr || mainSplitter_ == nullptr) return;
    if (visible) {
        if (tabIndex >= 0 && tabIndex < rightTabs_->count()) {
            rightTabs_->setCurrentIndex(tabIndex);
        }
        rightTabs_->setVisible(true);
        const int total = std::max(600, mainSplitter_->width());
        const int panelW = std::clamp(lastSidePanelWidth_, 300, std::max(340, total / 2));
        mainSplitter_->setSizes({std::max(260, total - panelW), panelW});
    } else {
        if (rightTabs_->isVisible() && rightTabs_->width() > 100) {
            lastSidePanelWidth_ = rightTabs_->width();
        }
        rightTabs_->setVisible(false);
    }
    syncSidePanelActions();
}

void FsmEditorWidget::syncSidePanelActions() {
    const bool vis = isSidePanelVisible();
    const int idx = rightTabs_ ? rightTabs_->currentIndex() : 0;
    if (inspectorPanelAction_ != nullptr) {
        QSignalBlocker b(inspectorPanelAction_);
        inspectorPanelAction_->setChecked(vis && idx == 0);
    }
    if (svPanelAction_ != nullptr) {
        QSignalBlocker b(svPanelAction_);
        svPanelAction_->setChecked(vis && idx == 1);
    }
    Q_EMIT sidePanelVisibilityChanged(vis);
}

void FsmEditorWidget::syncInspectorNavButtons() {
    if (navFsmBtn_ == nullptr || navStateBtn_ == nullptr || navTransBtn_ == nullptr) return;
    const QWidget* cur = inspectorStack_->currentWidget();
    bool hasSelectedState = false;
    bool hasSelectedTrans = false;
    for (QGraphicsItem* item : fsmScene_->selectedItems()) {
        if (dynamic_cast<FsmStateItem*>(item) != nullptr) hasSelectedState = true;
        if (dynamic_cast<FsmTransitionItem*>(item) != nullptr) hasSelectedTrans = true;
    }
    navFsmBtn_->setChecked(cur == fsmSettingsPage_);
    navStateBtn_->setChecked(cur == statePage_);
    navTransBtn_->setChecked(cur == transitionPage_);
    navStateBtn_->setEnabled(hasSelectedState || !selectedStateId_.isEmpty());
    navTransBtn_->setEnabled(hasSelectedTrans || !selectedTransitionId_.isEmpty());
}

void FsmEditorWidget::removeSelectedTableRows(QTableWidget* table,
                                              const std::function<void()>& applyFn) {
    if (table == nullptr) return;

    // Close any open cell editor cleanly before removing rows.
    if (QWidget* editor = table->indexWidget(table->currentIndex())) {
        editor->clearFocus();
    }

    std::set<int, std::greater<int>> rows;
    if (auto* sm = table->selectionModel()) {
        for (const QModelIndex& idx : sm->selectedIndexes()) {
            if (idx.isValid()) {
                rows.insert(idx.row());
            }
        }
    }
    if (rows.empty() && table->currentRow() >= 0) {
        rows.insert(table->currentRow());
    }
    if (rows.empty()) return;

    const int lowestRemoved = *rows.rbegin();
    {
        QSignalBlocker b(table);
        for (int r : rows) {
            if (r >= 0 && r < table->rowCount()) {
                table->removeRow(r);
            }
        }
        if (table->rowCount() > 0) {
            const int nextRow = std::min(lowestRemoved, table->rowCount() - 1);
            table->setCurrentCell(nextRow, 0);
        }
    }
    applyFn();
}

void FsmEditorWidget::installRightPanelFilters() {
    const QList<QObject*> targets = {
        inputsTable_, outputsTable_, stateOutputsTable_, transMealyTable_, outputsMatrix_,
        stateTypeEdit_, stateNameEdit_, transCondEdit_, svPreviewEdit_,
        stateRadiusSpin_, transPrioritySpin_, transCtrlXSpin_, transCtrlYSpin_,
        stateRadiusSpin_ ? stateRadiusSpin_->findChild<QLineEdit*>() : nullptr,
        transPrioritySpin_ ? transPrioritySpin_->findChild<QLineEdit*>() : nullptr,
        transCtrlXSpin_ ? transCtrlXSpin_->findChild<QLineEdit*>() : nullptr,
        transCtrlYSpin_ ? transCtrlYSpin_->findChild<QLineEdit*>() : nullptr
    };
    for (QObject* obj : targets) {
        if (obj != nullptr) {
            obj->installEventFilter(this);
        }
    }
}

bool FsmEditorWidget::eventFilter(QObject* watched, QEvent* event) {
    const QEvent::Type t = event->type();

    // ---- Inline floating canvas editor (Enter commits, Esc cancels, Ctrl+Z undoes if unmodified) ----
    if (inlinePopup_ != nullptr &&
        (watched == inlineEdit_ || watched == inlinePrioritySpin_ ||
         (inlinePrioritySpin_ != nullptr && watched == inlinePrioritySpin_->findChild<QLineEdit*>()))) {
        if (t == QEvent::KeyPress || t == QEvent::ShortcutOverride) {
            auto* ke = static_cast<QKeyEvent*>(event);
            const bool isUndo = ke->matches(QKeySequence::Undo);
            const bool isRedo = ke->matches(QKeySequence::Redo) ||
                                ((ke->modifiers() & Qt::ControlModifier) &&
                                 ((ke->key() == Qt::Key_Z && (ke->modifiers() & Qt::ShiftModifier)) ||
                                  ke->key() == Qt::Key_Y));
            if (isUndo || isRedo) {
                const bool hasLocalTextEdit = (watched == inlineEdit_ && inlineEdit_ != nullptr &&
                                               inlineEdit_->isModified() &&
                                               (isUndo ? inlineEdit_->isUndoAvailable()
                                                       : inlineEdit_->isRedoAvailable()));
                if (!hasLocalTextEdit) {
                    if (t == QEvent::ShortcutOverride) {
                        ke->ignore();
                        return true;
                    }
                    if (isUndo && canUndo()) {
                        undo();
                        return true;
                    }
                    if (isRedo && canRedo()) {
                        redo();
                        return true;
                    }
                }
            }
            if (t == QEvent::KeyPress) {
                if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
                    closeInlinePopup(true);
                    return true;
                }
                if (ke->key() == Qt::Key_Escape) {
                    closeInlinePopup(false);
                    return true;
                }
            }
        }
        return QWidget::eventFilter(watched, event);
    }

    // ---- Right-panel tables: Delete/Backspace deletes selected rows ----
    if (t == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) {
            auto handleTableDelete = [this](QTableWidget* tbl, const std::function<void()>& fn) {
                QWidget* cur = QApplication::focusWidget();
                if (cur != nullptr && tbl->viewport() != nullptr && tbl->viewport()->isAncestorOf(cur) &&
                    (qobject_cast<QLineEdit*>(cur) != nullptr ||
                     qobject_cast<QAbstractSpinBox*>(cur) != nullptr)) {
                    return false;
                }
                removeSelectedTableRows(tbl, fn);
                return true;
            };
            if (watched == inputsTable_) {
                if (handleTableDelete(inputsTable_, [this]() { applyFsmSettingsEdits(); })) return true;
            } else if (watched == outputsTable_) {
                if (handleTableDelete(outputsTable_, [this]() { applyFsmSettingsEdits(); })) return true;
            } else if (watched == stateOutputsTable_) {
                if (handleTableDelete(stateOutputsTable_, [this]() { applyStateEdits(); })) return true;
            } else if (watched == transMealyTable_) {
                if (handleTableDelete(transMealyTable_, [this]() { applyTransitionEdits(); })) return true;
            } else if (watched == outputsMatrix_) {
                QWidget* cur = QApplication::focusWidget();
                if (cur != nullptr && outputsMatrix_->viewport() != nullptr &&
                    outputsMatrix_->viewport()->isAncestorOf(cur) &&
                    qobject_cast<QLineEdit*>(cur) != nullptr) {
                    return false;
                }
                const QList<QModelIndex> sel = outputsMatrix_->selectionModel()
                                                   ? outputsMatrix_->selectionModel()->selectedIndexes()
                                                   : QList<QModelIndex>{};
                if (sel.isEmpty()) return true;
                circus::FsmSpec sp = fsmScene_->spec();
                bool changed = false;
                for (const QModelIndex& idx : sel) {
                    const int r = idx.row();
                    const int c = idx.column();
                    if (c < 0 || c >= static_cast<int>(sp.outputs.size())) continue;
                    if (r == 0) {
                        if (!sp.outputs[static_cast<size_t>(c)].defaultValue.empty()) {
                            sp.outputs[static_cast<size_t>(c)].defaultValue.clear();
                            changed = true;
                        }
                    } else if (r - 1 >= 0 && r - 1 < static_cast<int>(sp.states.size())) {
                        auto& outs = sp.states[static_cast<size_t>(r - 1)].outputs;
                        const std::string& outName = sp.outputs[static_cast<size_t>(c)].name;
                        const auto prevSize = outs.size();
                        outs.erase(std::remove_if(outs.begin(), outs.end(),
                                                  [&](const circus::FsmOutputAssign& oa) {
                                                      return oa.signal == outName && oa.condition.empty();
                                                  }),
                                   outs.end());
                        if (outs.size() != prevSize) changed = true;
                    }
                }
                if (changed) {
                    fsmScene_->replaceSpec(sp);
                }
                return true;
            }
        }
    }

    // ---- Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y inside right-panel widgets & Outputs Matrix ----
    if (t == QEvent::ShortcutOverride || t == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const bool isUndo = ke->matches(QKeySequence::Undo);
        const bool isRedo = ke->matches(QKeySequence::Redo) ||
                            ((ke->modifiers() & Qt::ControlModifier) &&
                             ((ke->key() == Qt::Key_Z && (ke->modifiers() & Qt::ShiftModifier)) ||
                              ke->key() == Qt::Key_Y));
        if (isUndo || isRedo) {
            // Allow QLineEdit's own text undo ONLY for uncommitted typing in a non-spinbox line edit.
            if (auto* le = qobject_cast<QLineEdit*>(watched)) {
                const bool inSpinBox = (qobject_cast<QAbstractSpinBox*>(le->parentWidget()) != nullptr);
                const bool localAvail = isUndo ? le->isUndoAvailable() : le->isRedoAvailable();
                if (!inSpinBox && !le->isReadOnly() && le->isModified() && localAvail) {
                    return QWidget::eventFilter(watched, event);
                }
            }
            if (t == QEvent::ShortcutOverride) {
                // Prevent QLineEdit / QPlainTextEdit from swallowing MainWindow's Ctrl+Z.
                ke->ignore();
                return true;
            }
            if (isUndo && canUndo()) {
                undo();
                return true;
            }
            if (isRedo && canRedo()) {
                redo();
                return true;
            }
        }
    }

    return QWidget::eventFilter(watched, event);
}

// =============================================================================
// Floating inline canvas editors & context menus
// =============================================================================

void FsmEditorWidget::openInlineTransitionEditor(const QString& transitionId) {
    closeInlinePopup(true);
    FsmTransitionItem* trItem = fsmScene_->findTransitionItem(transitionId);
    if (trItem == nullptr || fsmView_ == nullptr || fsmView_->viewport() == nullptr) return;

    leftTabs_->setCurrentIndex(0);
    inlineTargetId_ = transitionId;
    inlineIsState_ = false;

    const circus::FsmTransition trans = trItem->transition();
    const circus::FsmSpec sp = fsmScene_->spec();

    const bool light = colors::isLight();
    inlinePopup_ = new QFrame(fsmView_->viewport());
    inlinePopup_->setObjectName(QStringLiteral("fsmInlineTransitionPopup"));
    inlinePopup_->setStyleSheet(
        light
            ? QStringLiteral("QFrame#fsmInlineTransitionPopup { background: #ffffff; border: 1.5px solid #0284c7; border-radius: 7px; }")
            : QStringLiteral("QFrame#fsmInlineTransitionPopup { background: #161b23; border: 1.5px solid #38bdf8; border-radius: 7px; }"));

    auto* vbox = new QVBoxLayout(inlinePopup_);
    vbox->setContentsMargins(6, 5, 6, 5);
    vbox->setSpacing(4);

    auto* row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);

    inlineEdit_ = new QLineEdit(inlinePopup_);
    inlineEdit_->setObjectName(QStringLiteral("fsmInlineConditionEdit"));
    inlineEdit_->setFont(monospaceFont(9.5));
    inlineEdit_->setPlaceholderText(tr("condition (blank = always)"));
    inlineEdit_->setText(QString::fromStdString(trans.condition));
    inlineEdit_->setModified(false);
    inlineEdit_->setMinimumWidth(210);
    inlineEdit_->installEventFilter(this);

    // Seed autocomplete with declared FSM input signals (plus negated forms).
    QStringList completions;
    for (const auto& inp : sp.inputs) {
        const QString name = QString::fromStdString(inp.name);
        if (!name.isEmpty()) {
            completions.append(name);
            completions.append(QStringLiteral("~") + name);
        }
    }
    if (!completions.isEmpty()) {
        auto* comp = new QCompleter(completions, inlineEdit_);
        comp->setCaseSensitivity(Qt::CaseInsensitive);
        comp->setFilterMode(Qt::MatchContains);
        inlineEdit_->setCompleter(comp);
    }
    row->addWidget(inlineEdit_, 1);

    if (trItem->siblingCount() > 1) {
        inlinePrioritySpin_ = new QSpinBox(inlinePopup_);
        inlinePrioritySpin_->setObjectName(QStringLiteral("fsmInlinePrioritySpin"));
        inlinePrioritySpin_->setPrefix(QStringLiteral("#"));
        inlinePrioritySpin_->setRange(std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
        inlinePrioritySpin_->setValue(trans.priority);
        inlinePrioritySpin_->setToolTip(tr("Evaluation priority (lower runs first)"));
        inlinePrioritySpin_->installEventFilter(this);
        if (auto* le = inlinePrioritySpin_->findChild<QLineEdit*>()) {
            le->installEventFilter(this);
        }
        row->addWidget(inlinePrioritySpin_);
    } else {
        inlinePrioritySpin_ = nullptr;
    }

    auto* delBtn = new QToolButton(inlinePopup_);
    delBtn->setObjectName(QStringLiteral("fsmInlineDeleteTransitionBtn"));
    delBtn->setText(QStringLiteral("×"));
    delBtn->setToolTip(tr("Delete this transition"));
    delBtn->setFocusPolicy(Qt::NoFocus);
    connect(delBtn, &QToolButton::clicked, this, [this, transitionId]() {
        closeInlinePopup(false);
        if (FsmTransitionItem* item = fsmScene_->findTransitionItem(transitionId)) {
            fsmScene_->clearSelection();
            item->setSelected(true);
            fsmScene_->deleteSelection();
        }
    });
    row->addWidget(delBtn);
    vbox->addLayout(row);

    // Quick-insert chips for declared input signals so adding conditions is 1 click.
    if (!sp.inputs.empty()) {
        auto* chipRow = new QHBoxLayout();
        chipRow->setContentsMargins(0, 0, 0, 0);
        chipRow->setSpacing(3);
        const int maxChips = std::min<int>(6, static_cast<int>(sp.inputs.size()));
        for (int i = 0; i < maxChips; ++i) {
            const QString sig = QString::fromStdString(sp.inputs[static_cast<size_t>(i)].name);
            auto* chip = new QToolButton(inlinePopup_);
            chip->setText(sig);
            chip->setFont(monospaceFont(8.0));
            chip->setFocusPolicy(Qt::NoFocus);
            chip->setToolTip(tr("Click to insert %1 (Shift+click for ~%1)").arg(sig));
            connect(chip, &QToolButton::clicked, this, [this, sig]() {
                if (inlineEdit_ == nullptr) return;
                const bool negate = (QApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
                const QString tok = negate ? (QStringLiteral("~") + sig) : sig;
                const QString cur = inlineEdit_->text().trimmed();
                if (inlineEdit_->hasSelectedText() && inlineEdit_->selectedText() == inlineEdit_->text()) {
                    inlineEdit_->setText(tok);
                } else if (cur.isEmpty()) {
                    inlineEdit_->setText(tok);
                } else {
                    inlineEdit_->setText(cur + QStringLiteral(" && ") + tok);
                }
                inlineEdit_->setModified(true);
                inlineEdit_->setFocus();
                inlineEdit_->end(false);
            });
            chipRow->addWidget(chip);
        }
        chipRow->addStretch();
        vbox->addLayout(chipRow);
    }

    inlinePopup_->adjustSize();
    const QPoint viewPt = fsmView_->mapFromScene(trItem->labelPos());
    const QSize sz = inlinePopup_->sizeHint();
    const QRect vp = fsmView_->viewport()->rect().adjusted(8, 8, -8, -8);
    const int x = std::clamp(viewPt.x() - sz.width() / 2, vp.left(), std::max(vp.left(), vp.right() - sz.width()));
    const int y = std::clamp(viewPt.y() - sz.height() / 2, vp.top(), std::max(vp.top(), vp.bottom() - sz.height()));
    inlinePopup_->move(x, y);
    inlinePopup_->show();
    inlinePopup_->raise();
    inlineEdit_->setFocus();
    inlineEdit_->selectAll();
}

void FsmEditorWidget::openInlineStateEditor(const QString& stateId) {
    closeInlinePopup(true);
    FsmStateItem* stItem = fsmScene_->findStateItem(stateId);
    if (stItem == nullptr || fsmView_ == nullptr || fsmView_->viewport() == nullptr) return;

    leftTabs_->setCurrentIndex(0);
    inlineTargetId_ = stateId;
    inlineIsState_ = true;

    const bool light = colors::isLight();
    inlinePopup_ = new QFrame(fsmView_->viewport());
    inlinePopup_->setObjectName(QStringLiteral("fsmInlineStatePopup"));
    inlinePopup_->setStyleSheet(
        light
            ? QStringLiteral("QFrame#fsmInlineStatePopup { background: #ffffff; border: 1.5px solid #0284c7; border-radius: 7px; }")
            : QStringLiteral("QFrame#fsmInlineStatePopup { background: #161b23; border: 1.5px solid #38bdf8; border-radius: 7px; }"));

    auto* row = new QHBoxLayout(inlinePopup_);
    row->setContentsMargins(6, 5, 6, 5);
    row->setSpacing(4);

    inlineEdit_ = new QLineEdit(inlinePopup_);
    inlineEdit_->setObjectName(QStringLiteral("fsmInlineStateNameEdit"));
    QFont f = monospaceFont(10.0);
    f.setBold(true);
    inlineEdit_->setFont(f);
    inlineEdit_->setAlignment(Qt::AlignCenter);
    inlineEdit_->setPlaceholderText(tr("STATE_NAME"));
    inlineEdit_->setText(QString::fromStdString(stItem->state().name));
    inlineEdit_->setModified(false);
    inlineEdit_->setMinimumWidth(140);
    inlineEdit_->installEventFilter(this);
    inlinePrioritySpin_ = nullptr;
    row->addWidget(inlineEdit_);

    inlinePopup_->adjustSize();
    const QPoint viewPt = fsmView_->mapFromScene(stItem->pos());
    const QSize sz = inlinePopup_->sizeHint();
    const QRect vp = fsmView_->viewport()->rect().adjusted(8, 8, -8, -8);
    const int x = std::clamp(viewPt.x() - sz.width() / 2, vp.left(), std::max(vp.left(), vp.right() - sz.width()));
    const int y = std::clamp(viewPt.y() - sz.height() / 2, vp.top(), std::max(vp.top(), vp.bottom() - sz.height()));
    inlinePopup_->move(x, y);
    inlinePopup_->show();
    inlinePopup_->raise();
    inlineEdit_->setFocus();
    inlineEdit_->selectAll();
}

void FsmEditorWidget::closeInlinePopup(bool commit) {
    if (closingInlinePopup_ || inlinePopup_ == nullptr) return;
    closingInlinePopup_ = true;

    QFrame* popup = inlinePopup_;
    QLineEdit* edit = inlineEdit_;
    QSpinBox* prio = inlinePrioritySpin_;
    const QString targetId = inlineTargetId_;
    const bool isState = inlineIsState_;

    const bool hadFocus = (QApplication::focusWidget() != nullptr &&
                           (QApplication::focusWidget() == popup ||
                            popup->isAncestorOf(QApplication::focusWidget())));

    inlinePopup_ = nullptr;
    inlineEdit_ = nullptr;
    inlinePrioritySpin_ = nullptr;
    inlineTargetId_.clear();
    inlineIsState_ = false;

    if (commit && edit != nullptr && !targetId.isEmpty()) {
        if (isState) {
            if (FsmStateItem* stItem = fsmScene_->findStateItem(targetId)) {
                const QString newName = edit->text().trimmed();
                if (!newName.isEmpty() && newName.toStdString() != stItem->state().name) {
                    circus::FsmState st = stItem->state();
                    st.name = newName.toStdString();
                    fsmScene_->updateState(st);
                }
            }
        } else {
            if (FsmTransitionItem* trItem = fsmScene_->findTransitionItem(targetId)) {
                circus::FsmTransition tr = trItem->transition();
                tr.condition = edit->text().trimmed().toStdString();
                if (prio != nullptr) {
                    prio->interpretText();
                    tr.priority = prio->value();
                }
                fsmScene_->updateTransition(tr);
            }
        }
    }

    popup->hide();
    popup->deleteLater();
    closingInlinePopup_ = false;

    if (hadFocus && fsmView_ != nullptr) {
        fsmView_->setFocus();
    }
}

void FsmEditorWidget::showStateContextMenu(const QString& stateId, const QPoint& screenPos) {
    closeInlinePopup(true);
    FsmStateItem* stItem = fsmScene_->findStateItem(stateId);
    if (stItem == nullptr) return;

    QMenu menu(this);
    QAction* renameAct = menu.addAction(tr("Rename State..."));
    connect(renameAct, &QAction::triggered, this, [this, stateId]() {
        openInlineStateEditor(stateId);
    });

    QAction* resetAct = menu.addAction(tr("Set as Reset State"));
    resetAct->setCheckable(true);
    resetAct->setChecked(stItem->isResetState());
    connect(resetAct, &QAction::triggered, this, [this, stateId]() {
        fsmScene_->setResetStateId(stateId);
    });

    QAction* selfLoopAct = menu.addAction(tr("Add Self-Loop"));
    connect(selfLoopAct, &QAction::triggered, this, [this, stateId]() {
        if (FsmStateItem* st = fsmScene_->findStateItem(stateId)) {
            if (FsmTransitionItem* tr = fsmScene_->addTransition(st, st)) {
                openInlineTransitionEditor(tr->id());
            }
        }
    });

    QAction* outputsAct = menu.addAction(tr("Edit Outputs in Matrix"));
    connect(outputsAct, &QAction::triggered, this, [this, stateId]() {
        leftTabs_->setCurrentIndex(1);
        const auto sp = fsmScene_->spec();
        for (int i = 0; i < static_cast<int>(sp.states.size()); ++i) {
            if (sp.states[static_cast<size_t>(i)].id == stateId.toStdString()) {
                if (outputsMatrix_->columnCount() > 0) {
                    outputsMatrix_->setCurrentCell(i + 1, 0);
                }
                break;
            }
        }
    });

    QMenu* colorMenu = menu.addMenu(tr("Circle Color"));
    const std::string curColor = stItem->state().color;
    for (const auto& preset : kStateColorPresets) {
        QAction* cAct = colorMenu->addAction(tr(preset.label));
        cAct->setCheckable(true);
        cAct->setChecked(curColor == preset.hex);
        const std::string hex = preset.hex;
        connect(cAct, &QAction::triggered, this, [this, stateId, hex]() {
            if (FsmStateItem* st = fsmScene_->findStateItem(stateId)) {
                circus::FsmState updated = st->state();
                updated.color = hex;
                fsmScene_->updateState(updated);
            }
        });
    }

    QAction* inspectAct = menu.addAction(tr("Open in Inspector"));
    connect(inspectAct, &QAction::triggered, this, [this, stateId]() {
        if (FsmStateItem* st = fsmScene_->findStateItem(stateId)) {
            fsmScene_->clearSelection();
            st->setSelected(true);
            setSidePanelVisible(true, 0);
        }
    });

    menu.addSeparator();
    QAction* delAct = menu.addAction(tr("Delete State"));
    connect(delAct, &QAction::triggered, this, [this, stateId]() {
        if (FsmStateItem* st = fsmScene_->findStateItem(stateId)) {
            fsmScene_->clearSelection();
            st->setSelected(true);
            fsmScene_->deleteSelection();
        }
    });

    menu.exec(screenPos);
}

void FsmEditorWidget::showTransitionContextMenu(const QString& transitionId, const QPoint& screenPos) {
    closeInlinePopup(true);
    FsmTransitionItem* trItem = fsmScene_->findTransitionItem(transitionId);
    if (trItem == nullptr) return;

    QMenu menu(this);
    QAction* editCondAct = menu.addAction(tr("Edit Condition..."));
    connect(editCondAct, &QAction::triggered, this, [this, transitionId]() {
        openInlineTransitionEditor(transitionId);
    });

    QAction* resetCurveAct = menu.addAction(tr("Reset Curve"));
    const auto& trans = trItem->transition();
    resetCurveAct->setEnabled(std::abs(trans.ctrlOffsetX) > 0.5 || std::abs(trans.ctrlOffsetY) > 0.5);
    connect(resetCurveAct, &QAction::triggered, this, [this, transitionId]() {
        if (FsmTransitionItem* item = fsmScene_->findTransitionItem(transitionId)) {
            circus::FsmTransition updated = item->transition();
            updated.ctrlOffsetX = 0.0;
            updated.ctrlOffsetY = 0.0;
            fsmScene_->updateTransition(updated);
        }
    });

    QAction* inspectAct = menu.addAction(tr("Edit Mealy Outputs / Details..."));
    connect(inspectAct, &QAction::triggered, this, [this, transitionId]() {
        if (FsmTransitionItem* item = fsmScene_->findTransitionItem(transitionId)) {
            fsmScene_->clearSelection();
            item->setSelected(true);
            setSidePanelVisible(true, 0);
        }
    });

    menu.addSeparator();
    QAction* delAct = menu.addAction(tr("Delete Transition"));
    connect(delAct, &QAction::triggered, this, [this, transitionId]() {
        if (FsmTransitionItem* item = fsmScene_->findTransitionItem(transitionId)) {
            fsmScene_->clearSelection();
            item->setSelected(true);
            fsmScene_->deleteSelection();
        }
    });

    menu.exec(screenPos);
}

void FsmEditorWidget::showCanvasContextMenu(const QPointF& scenePos, const QPoint& screenPos) {
    closeInlinePopup(true);
    QMenu menu(this);
    QAction* addAct = menu.addAction(tr("Add State Here"));
    connect(addAct, &QAction::triggered, this, [this, scenePos]() {
        if (FsmStateItem* st = fsmScene_->addNewState(scenePos)) {
            openInlineStateEditor(st->id());
        }
    });
    menu.addSeparator();
    QAction* layoutAct = menu.addAction(tr("Auto Layout"));
    connect(layoutAct, &QAction::triggered, this, [this]() {
        fsmScene_->autoLayout();
        fsmView_->fitDiagramInView();
    });
    QAction* fitAct = menu.addAction(tr("Fit View"));
    connect(fitAct, &QAction::triggered, this, [this]() { fsmView_->fitDiagramInView(); });
    menu.exec(screenPos);
}

void FsmEditorWidget::fitView() {
    if (leftTabs_->currentIndex() == 2) {
        if (threeBlockDirty_) refreshThreeBlockDiagram();
        threeBlockView_->fitDiagramInView();
    } else {
        fsmView_->fitDiagramInView();
    }
}

void FsmEditorWidget::resetZoom() {
    if (leftTabs_->currentIndex() == 2) {
        threeBlockView_->resetZoom();
    } else {
        fsmView_->resetZoom();
    }
}

DiagramScene* FsmEditorWidget::threeBlockScene() {
    if (threeBlockDirty_) {
        refreshThreeBlockDiagram();
    }
    return threeBlockScene_;
}

circus::FsmSpec FsmEditorWidget::currentSpec() const {
    return fsmScene_->spec();
}

QString FsmEditorWidget::generatedSystemVerilog() const {
    return svPreviewEdit_->toPlainText();
}

int FsmEditorWidget::syncPortsFromParent(const circus::Diagram& parentDiagram,
                                         const circus::DiagramBlock& block) {
    parentContext_ = parentDiagram;
    blockMeta_ = block;
    circus::FsmSpec sp = fsmScene_->spec();
    const int added = circus::syncFsmPortsFromDiagram(parentDiagram, block, sp);
    if (added > 0) {
        fsmScene_->setMetaSettings(sp);
    }
    return added;
}

void FsmEditorWidget::updateLiveValues(const circus::VcdWaveform& waveform,
                                       const std::string& parentScope,
                                       uint64_t time,
                                       std::optional<uint64_t> prevTime) {
    const std::string& instance = blockMeta_.instanceName;
    // A unit-level VCD can omit the parent hierarchy, but if the parent is
    // present the instance must be resolved within that exact hierarchy.
    std::string scope = parentScope;
    if (!scope.empty() && !waveform.hasScope(scope)) {
        scope.clear();
    }
    if (!instance.empty()) {
        scope = scope.empty() ? instance : scope + "." + instance;
    }
    if (!scope.empty() && !waveform.hasScope(scope)) {
        clearLiveValues();
        return;
    }

    const circus::FsmSpec sp = fsmScene_->spec();
    const circus::EnumDef stEnum = circus::fsmStateEnumDef(sp);
    int stateSignal = waveform.findSignalIndex(scope.empty() ? "state" : scope + ".state");
    if (stateSignal < 0 && sp.exposeStatePort) {
        stateSignal = waveform.findSignalIndex(scope.empty() ? "state_o" : scope + ".state_o");
    }
    const QString curState = decodeStateFromWaveform(waveform, stateSignal, sp, stEnum, time);
    const QString prevState = prevTime
        ? decodeStateFromWaveform(waveform, stateSignal, sp, stEnum, *prevTime)
        : QString();

    fsmScene_->setSimulationState(curState, prevState);
    if (threeBlockScene_ != nullptr) {
        if (threeBlockDirty_) {
            refreshThreeBlockDiagram();
        }
        threeBlockScene_->setWaveformScopePath(scope);
        threeBlockScene_->updateLiveValues(waveform, time);
    }
}

void FsmEditorWidget::clearLiveValues() {
    fsmScene_->setSimulationState(QString(), QString());
    if (threeBlockScene_ != nullptr) {
        threeBlockScene_->clearLiveValues();
    }
}

circus::DiagramBlock FsmEditorWidget::currentBlockSnapshot() const {
    circus::DiagramBlock snap = blockMeta_;
    snap.fsm = fsmScene_->spec();
    return snap;
}

void FsmEditorWidget::onSceneModified() {
    if (populating_) return;
    const circus::FsmSpec sp = fsmScene_->spec();
    {
        const QSignalBlocker blocker(showOutputsAction_);
        showOutputsAction_->setChecked(sp.showOutputsOnStates);
    }
    blockMeta_.fsm = sp;
    if (!applyingInspectorEdit_) {
        if (inspectorStack_->currentWidget() == fsmSettingsPage_) {
            showFsmSettings();
        } else {
            refreshInspector();
        }
    }
    refreshOutputsMatrix();
    threeBlockDirty_ = true;
    if (leftTabs_->currentIndex() == 2) {
        refreshThreeBlockDiagram();
    }
    refreshSystemVerilogPreview();
    updateUndoRedoButtons();
    Q_EMIT fsmSpecChanged(blockId_, sp);
}

void FsmEditorWidget::onSelectionChanged() {
    if (populating_) return;
    refreshInspector();
}

void FsmEditorWidget::refreshInspector() {
    const QList<QGraphicsItem*> sel = fsmScene_->selectedItems();
    if (sel.size() == 1) {
        if (auto* st = dynamic_cast<FsmStateItem*>(sel.first())) {
            showStateProperties(st);
            return;
        }
        if (auto* tr = dynamic_cast<FsmTransitionItem*>(sel.first())) {
            showTransitionProperties(tr);
            return;
        }
    }
    showFsmSettings();
}

void FsmEditorWidget::showFsmSettings() {
    populating_ = true;
    selectedStateId_.clear();
    selectedTransitionId_.clear();
    inspectorStack_->setCurrentWidget(fsmSettingsPage_);

    const circus::FsmSpec sp = fsmScene_->spec();
    fsmHeaderLabel_->setText(tr("FSM: %1 (%2)")
                                 .arg(QString::fromStdString(blockMeta_.moduleName),
                                      QString::fromStdString(blockMeta_.instanceName)));
    stateTypeEdit_->setText(QString::fromStdString(sp.stateTypeName));
    stateTypeEdit_->setModified(false);

    const QString encKey = QString::fromStdString(circus::fsmEncodingToString(sp.encoding));
    const int encIdx = encodingCombo_->findData(encKey);
    encodingCombo_->setCurrentIndex(encIdx >= 0 ? encIdx : 0);

    const QString rstKey = QString::fromStdString(circus::fsmResetKindToString(sp.resetKind));
    const int rstIdx = resetKindCombo_->findData(rstKey);
    resetKindCombo_->setCurrentIndex(rstIdx >= 0 ? rstIdx : 0);

    exposeStateCheck_->setChecked(sp.exposeStatePort);

    {
        QSignalBlocker b(inputsTable_);
        inputsTable_->setRowCount(static_cast<int>(sp.inputs.size()));
        for (int r = 0; r < static_cast<int>(sp.inputs.size()); ++r) {
            inputsTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(sp.inputs[r].name)));
            inputsTable_->setItem(r, 1, new QTableWidgetItem(QString::number(std::max(1, sp.inputs[r].width))));
        }
    }
    {
        QSignalBlocker b(outputsTable_);
        outputsTable_->setRowCount(static_cast<int>(sp.outputs.size()));
        for (int r = 0; r < static_cast<int>(sp.outputs.size()); ++r) {
            outputsTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(sp.outputs[r].name)));
            outputsTable_->setItem(r, 1, new QTableWidgetItem(QString::number(std::max(1, sp.outputs[r].width))));
            outputsTable_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(sp.outputs[r].defaultValue)));
        }
    }

    populating_ = false;
    syncInspectorNavButtons();
}

void FsmEditorWidget::showStateProperties(const FsmStateItem* item) {
    populating_ = true;
    selectedStateId_ = item->id();
    selectedTransitionId_.clear();
    inspectorStack_->setCurrentWidget(statePage_);

    const circus::FsmState& st = item->state();
    stateNameEdit_->setText(QString::fromStdString(st.name));
    stateNameEdit_->setModified(false);
    stateResetCheck_->setChecked(item->isResetState());

    const int presets = static_cast<int>(std::size(kStateColorPresets));
    if (stateColorCombo_->count() > presets) stateColorCombo_->removeItem(presets);
    const QString color = QString::fromStdString(st.color);
    if (stateColorCombo_->findData(color) < 0) stateColorCombo_->addItem(color, color);
    stateColorCombo_->setCurrentIndex(stateColorCombo_->findData(color));
    const int radius = static_cast<int>(std::clamp(std::round(st.radius), 0.0,
                                                   double(std::numeric_limits<int>::max())));
    stateRadiusSpin_->setRange(std::min(36, radius), std::max(110, radius));
    stateRadiusSpin_->setValue(radius);

    {
        QSignalBlocker b(stateOutputsTable_);
        stateOutputsTable_->setRowCount(static_cast<int>(st.outputs.size()));
        for (int r = 0; r < static_cast<int>(st.outputs.size()); ++r) {
            stateOutputsTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(st.outputs[r].signal)));
            stateOutputsTable_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(st.outputs[r].value)));
            stateOutputsTable_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(st.outputs[r].condition)));
        }
    }

    populating_ = false;
    syncInspectorNavButtons();
}

void FsmEditorWidget::showTransitionProperties(const FsmTransitionItem* item) {
    populating_ = true;
    selectedStateId_.clear();
    selectedTransitionId_ = item->id();
    inspectorStack_->setCurrentWidget(transitionPage_);

    const circus::FsmTransition& tr = item->transition();
    const QString fromName = item->fromState()
        ? QString::fromStdString(item->fromState()->state().name)
        : QStringLiteral("?");
    const QString toName = item->toState()
        ? QString::fromStdString(item->toState()->state().name)
        : QStringLiteral("?");
    transEndsLabel_->setText(QStringLiteral("%1  ->  %2").arg(fromName, toName));

    transCondEdit_->setText(QString::fromStdString(tr.condition));
    transCondEdit_->setModified(false);
    transPrioritySpin_->setValue(tr.priority);
    transCtrlXSpin_->setValue(tr.ctrlOffsetX);
    transCtrlYSpin_->setValue(tr.ctrlOffsetY);

    {
        QSignalBlocker b(transMealyTable_);
        transMealyTable_->setRowCount(static_cast<int>(tr.mealyOutputs.size()));
        for (int r = 0; r < static_cast<int>(tr.mealyOutputs.size()); ++r) {
            transMealyTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(tr.mealyOutputs[r].signal)));
            transMealyTable_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(tr.mealyOutputs[r].value)));
            transMealyTable_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(tr.mealyOutputs[r].condition)));
        }
    }

    populating_ = false;
    syncInspectorNavButtons();
}

void FsmEditorWidget::applyFsmSettingsEdits() {
    if (populating_) return;
    circus::FsmSpec sp = fsmScene_->spec();

    // Preserve any enumType attached to ports across table edits.
    std::map<std::string, std::string> inputEnums;
    std::map<std::string, std::string> outputEnums;
    for (const auto& p : sp.inputs)  if (!p.enumType.empty()) inputEnums[p.name]  = p.enumType;
    for (const auto& p : sp.outputs) if (!p.enumType.empty()) outputEnums[p.name] = p.enumType;

    sp.stateTypeName   = stateTypeEdit_->text().trimmed().toStdString();
    if (sp.stateTypeName.empty()) sp.stateTypeName = "state_t";
    sp.encoding        = circus::fsmEncodingFromString(encodingCombo_->currentData().toString().toStdString());
    sp.resetKind       = circus::fsmResetKindFromString(resetKindCombo_->currentData().toString().toStdString());
    sp.exposeStatePort = exposeStateCheck_->isChecked();

    sp.inputs.clear();
    for (int r = 0; r < inputsTable_->rowCount(); ++r) {
        const auto* nameIt = inputsTable_->item(r, 0);
        const auto* wIt    = inputsTable_->item(r, 1);
        const QString name = nameIt ? nameIt->text().trimmed() : QString();
        if (name.isEmpty()) continue;
        circus::FsmPort p;
        p.name  = name.toStdString();
        p.dir   = circus::PortDir::Input;
        p.width = std::max(1, wIt ? wIt->text().toInt() : 1);
        if (auto it = inputEnums.find(p.name); it != inputEnums.end()) p.enumType = it->second;
        sp.inputs.push_back(std::move(p));
    }

    sp.outputs.clear();
    for (int r = 0; r < outputsTable_->rowCount(); ++r) {
        const auto* nameIt = outputsTable_->item(r, 0);
        const auto* wIt    = outputsTable_->item(r, 1);
        const auto* defIt  = outputsTable_->item(r, 2);
        const QString name = nameIt ? nameIt->text().trimmed() : QString();
        if (name.isEmpty()) continue;
        circus::FsmPort p;
        p.name         = name.toStdString();
        p.dir          = circus::PortDir::Output;
        p.width        = std::max(1, wIt ? wIt->text().toInt() : 1);
        p.defaultValue = defIt ? defIt->text().trimmed().toStdString() : "";
        if (auto it = outputEnums.find(p.name); it != outputEnums.end()) p.enumType = it->second;
        sp.outputs.push_back(std::move(p));
    }

    applyingInspectorEdit_ = true;
    fsmScene_->setMetaSettings(sp);
    applyingInspectorEdit_ = false;
    stateTypeEdit_->setModified(false);
}

void FsmEditorWidget::applyStateEdits() {
    if (populating_ || selectedStateId_.isEmpty()) return;
    FsmStateItem* item = fsmScene_->findStateItem(selectedStateId_);
    if (item == nullptr) return;

    circus::FsmState st = item->state();
    st.name   = stateNameEdit_->text().trimmed().toStdString();
    st.color  = stateColorCombo_->currentData().toString().toStdString();
    // Preserve fractional radii on unrelated edits in the integer-only Inspector.
    if (stateRadiusSpin_->value() != std::round(st.radius)) st.radius = stateRadiusSpin_->value();

    st.outputs.clear();
    for (int r = 0; r < stateOutputsTable_->rowCount(); ++r) {
        const auto* sigIt  = stateOutputsTable_->item(r, 0);
        const auto* valIt  = stateOutputsTable_->item(r, 1);
        const auto* condIt = stateOutputsTable_->item(r, 2);
        const QString sig  = sigIt ? sigIt->text().trimmed() : QString();
        const QString val  = valIt ? valIt->text().trimmed() : QString();
        if (sig.isEmpty()) continue;
        circus::FsmOutputAssign oa;
        oa.signal    = sig.toStdString();
        oa.value     = val.isEmpty() ? "1'b0" : val.toStdString();
        oa.condition = condIt ? condIt->text().trimmed().toStdString() : "";
        st.outputs.push_back(std::move(oa));
    }

    applyingInspectorEdit_ = true;
    fsmScene_->updateState(st);
    applyingInspectorEdit_ = false;
    stateNameEdit_->setModified(false);
}

void FsmEditorWidget::applyTransitionEdits() {
    if (populating_ || selectedTransitionId_.isEmpty()) return;
    FsmTransitionItem* item = fsmScene_->findTransitionItem(selectedTransitionId_);
    if (item == nullptr) return;

    circus::FsmTransition tr = item->transition();
    tr.condition   = transCondEdit_->text().trimmed().toStdString();
    tr.priority    = transPrioritySpin_->value();
    tr.ctrlOffsetX = transCtrlXSpin_->value();
    tr.ctrlOffsetY = transCtrlYSpin_->value();

    tr.mealyOutputs.clear();
    for (int r = 0; r < transMealyTable_->rowCount(); ++r) {
        const auto* sigIt = transMealyTable_->item(r, 0);
        const auto* valIt = transMealyTable_->item(r, 1);
        const auto* condIt = transMealyTable_->item(r, 2);
        const QString sig = sigIt ? sigIt->text().trimmed() : QString();
        const QString val = valIt ? valIt->text().trimmed() : QString();
        if (sig.isEmpty()) continue;
        circus::FsmOutputAssign oa;
        oa.signal = sig.toStdString();
        oa.value  = val.isEmpty() ? "1'b0" : val.toStdString();
        oa.condition = condIt ? condIt->text().trimmed().toStdString() : "";
        tr.mealyOutputs.push_back(std::move(oa));
    }

    applyingInspectorEdit_ = true;
    fsmScene_->updateTransition(tr);
    applyingInspectorEdit_ = false;
    transCondEdit_->setModified(false);
}

// =============================================================================
// Outputs Matrix (Default + States x Output Signals)
// =============================================================================

void FsmEditorWidget::refreshOutputsMatrix() {
    rebuildingMatrix_ = true;
    QSignalBlocker b(outputsMatrix_);

    const circus::FsmSpec sp = fsmScene_->spec();
    const int cols = static_cast<int>(sp.outputs.size());
    const int rows = 1 + static_cast<int>(sp.states.size());

    outputsMatrix_->clear();
    outputsMatrix_->setColumnCount(cols);
    outputsMatrix_->setRowCount(rows);

    QStringList colHeaders;
    for (const auto& out : sp.outputs) {
        if (out.width > 1) {
            colHeaders.append(QStringLiteral("%1 [%2:0]")
                                  .arg(QString::fromStdString(out.name))
                                  .arg(out.width - 1));
        } else {
            colHeaders.append(QString::fromStdString(out.name));
        }
    }
    outputsMatrix_->setHorizontalHeaderLabels(colHeaders);

    QStringList rowHeaders;
    rowHeaders.append(tr("Default"));
    for (const auto& st : sp.states) {
        QString label = QString::fromStdString(st.name);
        if (st.id == sp.resetStateId) {
            label += QStringLiteral(" (rst)");
        }
        rowHeaders.append(label);
    }
    outputsMatrix_->setVerticalHeaderLabels(rowHeaders);

    // Row 0: default output values.
    QFont defFont = monospaceFont(9.0);
    defFont.setBold(true);
    for (int c = 0; c < cols; ++c) {
        const QString def = sp.outputs[c].defaultValue.empty()
            ? QStringLiteral("'0")
            : QString::fromStdString(sp.outputs[c].defaultValue);
        auto* cell = new QTableWidgetItem(def);
        cell->setFont(defFont);
        outputsMatrix_->setItem(0, c, cell);
    }

    // Rows 1..N: state Moore overrides.
    for (int s = 0; s < static_cast<int>(sp.states.size()); ++s) {
        const auto& st = sp.states[s];
        for (int c = 0; c < cols; ++c) {
            const std::string& outName = sp.outputs[c].name;
            QString valText;
            for (const auto& oa : st.outputs) {
                if (oa.signal == outName && oa.condition.empty()) {
                    valText = QString::fromStdString(oa.value);
                    break;
                }
            }
            auto* cell = new QTableWidgetItem(valText);
            cell->setFont(monospaceFont(9.0));
            if (valText.isEmpty()) {
                cell->setToolTip(tr("Inherits Default value (type a value to override in %1)")
                                     .arg(QString::fromStdString(st.name)));
            }
            outputsMatrix_->setItem(s + 1, c, cell);
        }
    }

    rebuildingMatrix_ = false;
}

void FsmEditorWidget::onOutputsMatrixCellChanged(int row, int col) {
    if (rebuildingMatrix_ || populating_) return;

    circus::FsmSpec sp = fsmScene_->spec();
    if (col < 0 || col >= static_cast<int>(sp.outputs.size())) return;

    const auto* item = outputsMatrix_->item(row, col);
    const QString text = item ? item->text().trimmed() : QString();

    if (row == 0) {
        sp.outputs[col].defaultValue = text.toStdString();
        fsmScene_->setMetaSettings(sp);
        return;
    }

    const int stateIdx = row - 1;
    if (stateIdx < 0 || stateIdx >= static_cast<int>(sp.states.size())) return;

    circus::FsmState st = sp.states[stateIdx];
    const std::string& outName = sp.outputs[col].name;

    // Update or remove the Moore assignment for `outName` in this state.
    auto it = std::find_if(st.outputs.begin(), st.outputs.end(),
                           [&](const circus::FsmOutputAssign& oa) {
                               return oa.signal == outName && oa.condition.empty();
                           });
    if (text.isEmpty()) {
        if (it != st.outputs.end()) {
            st.outputs.erase(it);
        }
    } else if (it != st.outputs.end()) {
        it->value = text.toStdString();
    } else {
        st.outputs.push_back({outName, text.toStdString(), ""});
    }

    fsmScene_->updateState(st);
}

// =============================================================================
// 3-Block HDL Diagram & Live SystemVerilog Preview
// =============================================================================

void FsmEditorWidget::refreshThreeBlockDiagram() {
    if (threeBlockScene_ == nullptr) return;
    const circus::DiagramBlock snap = currentBlockSnapshot();
    const circus::Diagram threeBlock = circus::buildFsmThreeBlockDiagram(parentContext_, snap);
    threeBlockScene_->loadDiagram(threeBlock);
    threeBlockDirty_ = false;
}

FsmTransitionItem* FsmEditorWidget::firstBrokenTransition() const {
    for (auto* edge : fsmScene_->transitionItems()) {
        if (!edge->fromState() || !edge->toState()) return edge;
    }
    return nullptr;
}

void FsmEditorWidget::refreshSystemVerilogPreview() {
    const circus::DiagramBlock snap = currentBlockSnapshot();
    const circus::FsmValidationResult val = circus::validateFsm(*snap.fsm);
    auto* broken = firstBrokenTransition();
    removeBrokenEdge_->setVisible(broken != nullptr);
    if (broken) {
        const auto& edge = broken->transition();
        removeBrokenEdge_->setToolTip(tr("Remove %1 (%2 → %3). You can undo this change.")
            .arg(broken->id(), QString::fromStdString(edge.fromStateId), QString::fromStdString(edge.toStateId)));
    }

    int errors = 0;
    int warnings = 0;
    QString firstMsg;
    for (const auto& d : val.diagnostics) {
        if (d.severity == circus::FindingSeverity::Error) ++errors;
        else ++warnings;
        if (firstMsg.isEmpty()) firstMsg = QString::fromStdString(d.message);
    }

    if (errors > 0) {
        validationBanner_->setText(tr("Errors (%1): %2").arg(errors).arg(firstMsg));
        validationBanner_->setStyleSheet(QStringLiteral("color: #f87171; font-weight: bold;"));
    } else if (warnings > 0) {
        validationBanner_->setText(tr("Valid with %1 warning(s): %2").arg(warnings).arg(firstMsg));
        validationBanner_->setStyleSheet(QStringLiteral("color: #fbbf24; font-weight: bold;"));
    } else {
        validationBanner_->setText(
            tr("Valid FSM (%1 states, %2-bit %3 encoding)")
                .arg(snap.fsm->states.size())
                .arg(circus::fsmStateBitWidth(*snap.fsm))
                .arg(QString::fromStdString(circus::fsmEncodingToString(snap.fsm->encoding))));
        validationBanner_->setStyleSheet(QStringLiteral("color: #4ade80; font-weight: bold;"));
    }

    const QString sv = QString::fromStdString(circus::generateFsmModuleSv(parentContext_, snap));
    if (svPreviewEdit_->toPlainText() != sv) {
        svPreviewEdit_->setPlainText(sv);
    }
    if (validationErrorCount_ != errors) {
        validationErrorCount_ = errors;
        Q_EMIT validationErrorsChanged(errors);
    }
}

void FsmEditorWidget::updateUndoRedoButtons() {
    if (undoAction_) undoAction_->setEnabled(fsmScene_->canUndo());
    if (redoAction_) redoAction_->setEnabled(fsmScene_->canRedo());
    Q_EMIT undoRedoChanged();
}

QPointF FsmEditorWidget::nextStatePos() const {
    const int n = fsmScene_->stateItems().size();
    QPointF center(0.0, 0.0);
    if (fsmView_ != nullptr && fsmView_->viewport() != nullptr && !fsmView_->viewport()->rect().isEmpty()) {
        center = fsmView_->mapToScene(fsmView_->viewport()->rect().center());
    }
    const double angle = (n % 8) * (3.1415926535 / 4.0);
    const double ring = (n == 0) ? 0.0 : (100.0 + ((n - 1) / 8) * 120.0);
    return center + QPointF(std::cos(angle) * ring, std::sin(angle) * ring);
}

} // namespace circus::ui
