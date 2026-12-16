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

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QSyntaxHighlighter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCharFormat>
#include <QToolBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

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

// Decodes a VCD binary string (e.g. "010") into an FSM state name if known.
// Handles arbitrary bit widths safely (including >64-state one-hot FSMs).
QString decodeStateFromWaveform(const circus::VcdWaveform& waveform,
                                const std::string& instanceName,
                                const circus::FsmSpec& fsm,
                                const circus::EnumDef& stateEnum,
                                uint64_t time) {
    const std::string candidates[] = {
        instanceName.empty() ? std::string("state") : (instanceName + ".state"),
        "state"
    };
    for (const std::string& path : candidates) {
        auto rawOpt = waveform.valueAtTime(path, time);
        if (!rawOpt.has_value() || rawOpt->empty()) continue;
        const std::string& raw = *rawOpt;

        // Validate 2-state bits (0/1 only; X/Z cannot map to a known state).
        bool allBinary = true;
        for (char c : raw) {
            if (c != '0' && c != '1') {
                allBinary = false;
                break;
            }
        }
        if (!allBinary) continue;

        if (fsm.encoding == circus::FsmEncoding::OneHot && raw.size() > 64) {
            // For >64-bit one-hot, find the sole '1' bit from LSB.
            int oneBitIndex = -1;
            int oneCount = 0;
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[raw.size() - 1 - i] == '1') {
                    oneBitIndex = static_cast<int>(i);
                    ++oneCount;
                }
            }
            if (oneCount == 1 && oneBitIndex >= 0 &&
                static_cast<size_t>(oneBitIndex) < fsm.states.size()) {
                return QString::fromStdString(fsm.states[static_cast<size_t>(oneBitIndex)].name);
            }
            continue;
        }

        if (raw.size() > 64) {
            // Reject >64-bit non-one-hot values cleanly instead of truncating.
            continue;
        }

        uint64_t val = 0;
        for (char c : raw) {
            val = (val << 1) | static_cast<uint64_t>(c - '0');
        }
        if (auto name = stateEnum.lookup(val)) {
            return QString::fromStdString(*name);
        }
    }
    return QString();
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

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    rootLayout->addWidget(splitter, 1);

    // ---- Left tabs: State Diagram | Outputs Matrix | 3-Block HDL ----
    leftTabs_ = new QTabWidget(splitter);
    leftTabs_->setObjectName(QStringLiteral("fsmLeftTabs"));

    fsmScene_ = new FsmScene(this);
    fsmView_ = new DiagramView(fsmScene_, leftTabs_);
    leftTabs_->addTab(fsmView_, tr("State Diagram"));

    outputsMatrix_ = new QTableWidget(leftTabs_);
    outputsMatrix_->setObjectName(QStringLiteral("fsmOutputsMatrix"));
    outputsMatrix_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    outputsMatrix_->horizontalHeader()->setStretchLastSection(true);
    outputsMatrix_->verticalHeader()->setDefaultSectionSize(28);
    leftTabs_->addTab(outputsMatrix_, tr("Outputs Matrix"));

    threeBlockScene_ = new DiagramScene(this);
    threeBlockView_ = new DiagramView(threeBlockScene_, leftTabs_);
    leftTabs_->addTab(threeBlockView_, tr("3-Block HDL"));

    // ---- Right tabs: Inspector | Live SystemVerilog ----
    rightTabs_ = new QTabWidget(splitter);
    rightTabs_->setObjectName(QStringLiteral("fsmRightTabs"));
    rightTabs_->addTab(buildInspectorPane(), tr("Inspector"));
    rightTabs_->addTab(buildSvPreviewPane(), tr("SystemVerilog"));

    splitter->addWidget(leftTabs_);
    splitter->addWidget(rightTabs_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({760, 440});

    // ---- Connections ----
    connect(fsmScene_, &FsmScene::specModified, this, &FsmEditorWidget::onSceneModified);
    connect(fsmScene_, &QGraphicsScene::selectionChanged, this, &FsmEditorWidget::onSelectionChanged);
    connect(fsmScene_, &FsmScene::undoRedoChanged, this, &FsmEditorWidget::updateUndoRedoButtons);
    connect(fsmScene_, &FsmScene::transitionModeChanged, this, [this](bool on) {
        transitionModeAction_->setChecked(on);
        fsmView_->setIdleCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    });
    connect(fsmScene_, &FsmScene::statusMessage, this, &FsmEditorWidget::statusMessage);
    connect(fsmScene_, &FsmScene::stateDoubleClicked, this, [this](const QString&) {
        rightTabs_->setCurrentIndex(0);
        if (stateNameEdit_ != nullptr) {
            stateNameEdit_->setFocus();
            stateNameEdit_->selectAll();
        }
    });
    connect(outputsMatrix_, &QTableWidget::cellChanged,
            this, &FsmEditorWidget::onOutputsMatrixCellChanged);
    connect(leftTabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (idx == 2) {
            if (threeBlockDirty_) {
                refreshThreeBlockDiagram();
            }
            threeBlockView_->fitDiagramInView();
        }
    });
}

FsmEditorWidget::~FsmEditorWidget() {
    if (threeBlockScene_ != nullptr) {
        threeBlockScene_->clearLiveValues();
    }
}

void FsmEditorWidget::buildToolbar(QToolBar* bar) {
    addStateAction_ = bar->addAction(tr("+ State"));
    addStateAction_->setToolTip(tr("Add a new state circle to the FSM diagram"));
    connect(addStateAction_, &QAction::triggered, this, [this]() {
        leftTabs_->setCurrentIndex(0);
        fsmScene_->addNewState(nextStatePos());
    });

    transitionModeAction_ = bar->addAction(tr("Draw Transition"));
    transitionModeAction_->setCheckable(true);
    transitionModeAction_->setToolTip(tr("Click a source state, then a target state (same state for self-loop)"));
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
    connect(fitViewAction_, &QAction::triggered, this, [this]() {
        if (leftTabs_->currentIndex() == 2) {
            threeBlockView_->fitDiagramInView();
        } else {
            fsmView_->fitDiagramInView();
        }
    });

    bar->addSeparator();

    undoAction_ = bar->addAction(tr("Undo"));
    undoAction_->setEnabled(false);
    connect(undoAction_, &QAction::triggered, this, [this]() { fsmScene_->undo(); });

    redoAction_ = bar->addAction(tr("Redo"));
    redoAction_->setEnabled(false);
    connect(redoAction_, &QAction::triggered, this, [this]() { fsmScene_->redo(); });
}

QWidget* FsmEditorWidget::buildInspectorPane() {
    auto* scroll = new QScrollArea(this);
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
    return scroll;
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
    inputsTable_->setHorizontalHeaderLabels({tr("Name"), tr("Width")});
    inputsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    inputsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    inputsTable_->verticalHeader()->setVisible(false);
    inputsTable_->setMinimumHeight(110);
    inLay->addWidget(inputsTable_);

    auto* inBtnRow = new QHBoxLayout();
    auto* addInBtn = new QPushButton(tr("+ Input"), inBox);
    auto* remInBtn = new QPushButton(tr("- Remove"), inBox);
    inBtnRow->addWidget(addInBtn);
    inBtnRow->addWidget(remInBtn);
    inBtnRow->addStretch();
    inLay->addLayout(inBtnRow);
    layout->addWidget(inBox);

    // ---- Outputs group ----
    auto* outBox = new QGroupBox(tr("Output Ports (with Latch-Free Defaults)"), page);
    auto* outLay = new QVBoxLayout(outBox);
    outputsTable_ = new QTableWidget(0, 3, outBox);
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
        QSignalBlocker b(inputsTable_);
        inputsTable_->insertRow(row);
        inputsTable_->setItem(row, 0, new QTableWidgetItem(QStringLiteral("in_%1").arg(row)));
        inputsTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1")));
        applyFsmSettingsEdits();
    });
    connect(remInBtn, &QPushButton::clicked, this, [this]() {
        const int row = inputsTable_->currentRow();
        if (row >= 0) {
            {
                QSignalBlocker b(inputsTable_);
                inputsTable_->removeRow(row);
            }
            applyFsmSettingsEdits();
        }
    });
    connect(addOutBtn, &QPushButton::clicked, this, [this]() {
        const int row = outputsTable_->rowCount();
        QSignalBlocker b(outputsTable_);
        outputsTable_->insertRow(row);
        outputsTable_->setItem(row, 0, new QTableWidgetItem(QStringLiteral("out_%1").arg(row)));
        outputsTable_->setItem(row, 1, new QTableWidgetItem(QStringLiteral("1")));
        outputsTable_->setItem(row, 2, new QTableWidgetItem(QStringLiteral("1'b0")));
        applyFsmSettingsEdits();
    });
    connect(remOutBtn, &QPushButton::clicked, this, [this]() {
        const int row = outputsTable_->currentRow();
        if (row >= 0) {
            {
                QSignalBlocker b(outputsTable_);
                outputsTable_->removeRow(row);
            }
            applyFsmSettingsEdits();
        }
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
    stateRadiusSpin_->setSuffix(QStringLiteral(" px"));
    form->addRow(tr("Radius:"), stateRadiusSpin_);
    layout->addLayout(form);

    auto* outBox = new QGroupBox(tr("Outputs in This State (Moore & Conditional Mealy)"), page);
    auto* outLay = new QVBoxLayout(outBox);
    stateOutputsTable_ = new QTableWidget(0, 3, outBox);
    stateOutputsTable_->setHorizontalHeaderLabels({tr("Signal"), tr("Value"), tr("If Condition (opt)")});
    stateOutputsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    stateOutputsTable_->verticalHeader()->setVisible(false);
    stateOutputsTable_->setMinimumHeight(160);
    outLay->addWidget(stateOutputsTable_);

    auto* btnRow = new QHBoxLayout();
    auto* addBtn = new QPushButton(tr("+ Output Assign"), outBox);
    auto* remBtn = new QPushButton(tr("- Remove"), outBox);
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
        }
        applyStateEdits();
    });
    connect(remBtn, &QPushButton::clicked, this, [this]() {
        const int row = stateOutputsTable_->currentRow();
        if (row >= 0) {
            {
                QSignalBlocker b(stateOutputsTable_);
                stateOutputsTable_->removeRow(row);
            }
            applyStateEdits();
        }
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
    transPrioritySpin_->setRange(0, 99);
    transPrioritySpin_->setToolTip(tr("Lower priority is evaluated first in if / else if"));
    form->addRow(tr("Priority:"), transPrioritySpin_);

    transCtrlXSpin_ = new QDoubleSpinBox(page);
    transCtrlXSpin_->setRange(-500.0, 500.0);
    transCtrlXSpin_->setSingleStep(15.0);
    form->addRow(tr("Curve Offset X:"), transCtrlXSpin_);

    transCtrlYSpin_ = new QDoubleSpinBox(page);
    transCtrlYSpin_->setRange(-500.0, 500.0);
    transCtrlYSpin_->setSingleStep(15.0);
    form->addRow(tr("Curve Offset Y:"), transCtrlYSpin_);

    auto* resetCurveBtn = new QPushButton(tr("Reset Curve"), page);
    form->addRow(QString(), resetCurveBtn);
    layout->addLayout(form);

    auto* mealyBox = new QGroupBox(tr("Mealy Outputs on Transition"), page);
    auto* mealyLay = new QVBoxLayout(mealyBox);
    transMealyTable_ = new QTableWidget(0, 2, mealyBox);
    transMealyTable_->setHorizontalHeaderLabels({tr("Signal"), tr("Value")});
    transMealyTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    transMealyTable_->verticalHeader()->setVisible(false);
    transMealyTable_->setMinimumHeight(130);
    mealyLay->addWidget(transMealyTable_);

    auto* btnRow = new QHBoxLayout();
    auto* addBtn = new QPushButton(tr("+ Mealy Output"), mealyBox);
    auto* remBtn = new QPushButton(tr("- Remove"), mealyBox);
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
        transCtrlXSpin_->setValue(0.0);
        transCtrlYSpin_->setValue(0.0);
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
        }
        applyTransitionEdits();
    });
    connect(remBtn, &QPushButton::clicked, this, [this]() {
        const int row = transMealyTable_->currentRow();
        if (row >= 0) {
            {
                QSignalBlocker b(transMealyTable_);
                transMealyTable_->removeRow(row);
            }
            applyTransitionEdits();
        }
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
    if (fsmScene_ != nullptr) fsmScene_->undo();
}

void FsmEditorWidget::redo() {
    if (fsmScene_ != nullptr) fsmScene_->redo();
}

void FsmEditorWidget::deleteSelection() {
    if (fsmScene_ != nullptr && leftTabs_->currentIndex() == 0) {
        fsmScene_->deleteSelection();
    }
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
                                       uint64_t time,
                                       uint64_t prevTime,
                                       bool hasPrevTime) {
    const circus::FsmSpec sp = fsmScene_->spec();
    const circus::EnumDef stEnum = circus::fsmStateEnumDef(sp);
    const QString curState = decodeStateFromWaveform(waveform, blockMeta_.instanceName, sp, stEnum, time);
    const QString prevState = hasPrevTime
        ? decodeStateFromWaveform(waveform, blockMeta_.instanceName, sp, stEnum, prevTime)
        : QString();

    fsmScene_->setSimulationState(curState, prevState);
    if (threeBlockScene_ != nullptr) {
        if (threeBlockDirty_) {
            refreshThreeBlockDiagram();
        }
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
    blockMeta_.fsm = sp;
    if (!applyingInspectorEdit_) {
        refreshInspector();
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
}

void FsmEditorWidget::showStateProperties(const FsmStateItem* item) {
    populating_ = true;
    selectedStateId_ = item->id();
    selectedTransitionId_.clear();
    inspectorStack_->setCurrentWidget(statePage_);

    const circus::FsmState& st = item->state();
    stateNameEdit_->setText(QString::fromStdString(st.name));
    stateResetCheck_->setChecked(item->isResetState());

    const int colorIdx = stateColorCombo_->findData(QString::fromStdString(st.color));
    stateColorCombo_->setCurrentIndex(colorIdx >= 0 ? colorIdx : 0);
    stateRadiusSpin_->setValue(static_cast<int>(std::round(st.radius)));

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
    transPrioritySpin_->setValue(tr.priority);
    transCtrlXSpin_->setValue(tr.ctrlOffsetX);
    transCtrlYSpin_->setValue(tr.ctrlOffsetY);

    {
        QSignalBlocker b(transMealyTable_);
        transMealyTable_->setRowCount(static_cast<int>(tr.mealyOutputs.size()));
        for (int r = 0; r < static_cast<int>(tr.mealyOutputs.size()); ++r) {
            transMealyTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(tr.mealyOutputs[r].signal)));
            transMealyTable_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(tr.mealyOutputs[r].value)));
        }
    }

    populating_ = false;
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
}

void FsmEditorWidget::applyStateEdits() {
    if (populating_ || selectedStateId_.isEmpty()) return;
    FsmStateItem* item = fsmScene_->findStateItem(selectedStateId_);
    if (item == nullptr) return;

    circus::FsmState st = item->state();
    st.name   = stateNameEdit_->text().trimmed().toStdString();
    st.color  = stateColorCombo_->currentData().toString().toStdString();
    st.radius = static_cast<double>(stateRadiusSpin_->value());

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
        const QString sig = sigIt ? sigIt->text().trimmed() : QString();
        const QString val = valIt ? valIt->text().trimmed() : QString();
        if (sig.isEmpty()) continue;
        circus::FsmOutputAssign oa;
        oa.signal = sig.toStdString();
        oa.value  = val.isEmpty() ? "1'b0" : val.toStdString();
        tr.mealyOutputs.push_back(std::move(oa));
    }

    applyingInspectorEdit_ = true;
    fsmScene_->updateTransition(tr);
    applyingInspectorEdit_ = false;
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

void FsmEditorWidget::refreshSystemVerilogPreview() {
    const circus::DiagramBlock snap = currentBlockSnapshot();
    const circus::FsmValidationResult val = circus::validateFsm(*snap.fsm);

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
    svPreviewEdit_->setPlainText(sv);
}

void FsmEditorWidget::updateUndoRedoButtons() {
    if (undoAction_) undoAction_->setEnabled(fsmScene_->canUndo());
    if (redoAction_) redoAction_->setEnabled(fsmScene_->canRedo());
    Q_EMIT undoRedoChanged();
}

QPointF FsmEditorWidget::nextStatePos() const {
    const int n = fsmScene_->stateItems().size();
    const double angle = (n % 8) * (3.1415926535 / 4.0);
    const double ring = 140.0 + (n / 8) * 140.0;
    return QPointF(std::cos(angle) * ring, std::sin(angle) * ring);
}

} // namespace circus::ui
