// =============================================================================
// InspectorPanel.cpp - Context-sensitive property editors for the canvas.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/InspectorPanel.hpp"

#include "core/ValueFormatter.hpp"
#include "ui/DiagramItems.hpp"
#include "ui/DiagramScene.hpp"
#include "ui/SvgShapeLoader.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>
#include <set>

namespace circus::ui {

namespace {

// ---- Small conversion helpers --------------------------------------------------

// Removes every selected row from `table` (falling back to currentRow) in descending order.
void removeSelectedRows(QTableWidget* table)
{
    if (table == nullptr) return;
    std::set<int, std::greater<int>> rows;
    if (auto* sm = table->selectionModel()) {
        for (const QModelIndex& idx : sm->selectedIndexes()) {
            if (idx.isValid()) rows.insert(idx.row());
        }
    }
    if (rows.empty() && table->currentRow() >= 0) {
        rows.insert(table->currentRow());
    }
    if (rows.empty()) return;
    const int lowest = *rows.rbegin();
    for (int r : rows) {
        if (r >= 0 && r < table->rowCount()) {
            table->removeRow(r);
        }
    }
    if (table->rowCount() > 0) {
        table->setCurrentCell(std::min(lowest, table->rowCount() - 1), 0);
    }
}

// Intercepts Delete/Backspace on a dialog QTableWidget when not editing a cell.
class TableDeleteFilter : public QObject {
public:
    explicit TableDeleteFilter(QTableWidget* table) : QObject(table), table_(table) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == table_ && event->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) {
                QWidget* fw = QApplication::focusWidget();
                if (fw == nullptr || table_->viewport() == nullptr ||
                    !table_->viewport()->isAncestorOf(fw) ||
                    qobject_cast<QLineEdit*>(fw) == nullptr) {
                    removeSelectedRows(table_);
                    return true;
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QTableWidget* table_ = nullptr;
};

QString toQ(const std::string& text)
{
    return QString::fromStdString(text);
}

// Trims surrounding spaces: names typed into the Inspector never keep them.
std::string toStd(const QString& text)
{
    return text.trimmed().toStdString();
}

// ---- Widget factory helpers ------------------------------------------------------

// Large title at the top of a page ("Module", "Wire", ...).
QLabel* makeTitle(const QString& text)
{
    auto* label = new QLabel(text);
    label->setObjectName(QStringLiteral("inspectorTitle")); // Styled in Theme.cpp
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

// Grey explanatory text that wraps to the panel width.
QLabel* makeHint(const QString& text)
{
    auto* label = new QLabel(text);
    label->setObjectName(QStringLiteral("inspectorHint"));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

// The big monospace live value readout and the small source line below it.
QLabel* makeLiveValueLabel()
{
    auto* label = new QLabel;
    label->setObjectName(QStringLiteral("liveValue"));
    label->setTextFormat(Qt::PlainText);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

QLabel* makeLiveSourceLabel()
{
    auto* label = makeHint(QString());
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

// Fills `combo` with the six display formats; each item's data is the
// ValueFormat as an int.
void fillFormatCombo(QComboBox* combo)
{
    combo->addItem(QObject::tr("Auto (Enum)"), static_cast<int>(circus::ValueFormat::Auto));
    combo->addItem(QObject::tr("Enum"), static_cast<int>(circus::ValueFormat::Enum));
    combo->addItem(QObject::tr("Hex"), static_cast<int>(circus::ValueFormat::Hex));
    combo->addItem(QObject::tr("Binary"), static_cast<int>(circus::ValueFormat::Binary));
    combo->addItem(QObject::tr("Unsigned Decimal"), static_cast<int>(circus::ValueFormat::UnsignedDecimal));
    combo->addItem(QObject::tr("Signed Decimal"), static_cast<int>(circus::ValueFormat::SignedDecimal));
}

void selectFormat(QComboBox* combo, circus::ValueFormat format)
{
    const int index = combo->findData(static_cast<int>(format));
    combo->setCurrentIndex(std::max(0, index));
}

circus::ValueFormat selectedFormat(const QComboBox* combo)
{
    return static_cast<circus::ValueFormat>(combo->currentData().toInt());
}

// Signals use width + enum; interfaces use the interface type.
void setWireKindFields(bool isInterface, QSpinBox* width, QComboBox* enumCombo, QComboBox* ifaceCombo)
{
    width->setEnabled(!isInterface);
    enumCombo->setEnabled(!isInterface);
    ifaceCombo->setEnabled(isInterface);
}

// Parses an enum value typed by the user: decimal ("10"), hex ("0x0A") or
// a SystemVerilog literal ("4'b1010").
std::optional<uint64_t> parseEnumValue(const QString& text)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        return std::nullopt;
    }
    bool ok = false;
    if (t.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
        const qulonglong value = t.mid(2).toULongLong(&ok, 16);
        return ok ? std::optional<uint64_t>(value) : std::nullopt;
    }
    const qulonglong value = t.toULongLong(&ok, 10);
    if (ok) {
        return value;
    }
    return circus::parseSvLiteral(t.toStdString());
}

// =============================================================================
// EnumEditorDialog - edit one enum: name, package, width and value table.
// =============================================================================
// A modal QDialog. exec() returns QDialog::Accepted after OK passes
// validation; result() then holds the edited enum.
class EnumEditorDialog : public QDialog {
public:
    EnumEditorDialog(const circus::EnumDef& initial, QWidget* parent)
        : QDialog(parent), result_(initial)
    {
        setWindowTitle(tr("Edit Enum"));
        resize(440, 460);

        auto* layout = new QVBoxLayout(this);

        // Name, package and width in a two-column form.
        auto* form = new QFormLayout;
        nameEdit_ = new QLineEdit(toQ(initial.name));
        nameEdit_->setPlaceholderText(tr("e.g. alu_op_t"));
        packageEdit_ = new QLineEdit(toQ(initial.packageName));
        packageEdit_->setPlaceholderText(tr("optional, e.g. alu_pkg"));
        widthSpin_ = new QSpinBox;
        widthSpin_->setRange(1, std::max(64, initial.width));
        widthSpin_->setValue(std::max(1, initial.width));
        widthSpin_->setSuffix(tr(" bits"));
        form->addRow(tr("Name"), nameEdit_);
        form->addRow(tr("Package"), packageEdit_);
        form->addRow(tr("Width"), widthSpin_);
        layout->addLayout(form);

        // Value -> enumerator table.
        table_ = new QTableWidget(0, 2);
        table_->setHorizontalHeaderLabels({tr("Value"), tr("Name")});
        table_->horizontalHeader()->setStretchLastSection(true);
        table_->verticalHeader()->setVisible(false);
        for (const auto& [value, name] : initial.values) {
            addRow(QString::number(value), toQ(name));
        }
        layout->addWidget(table_, 1);

        // Add / remove row buttons.
        auto* rowButtons = new QHBoxLayout;
        auto* addButton = new QPushButton(tr("Add Value"));
        auto* removeButton = new QPushButton(tr("Remove Selected"));
        rowButtons->addWidget(addButton);
        rowButtons->addWidget(removeButton);
        rowButtons->addStretch();
        layout->addLayout(rowButtons);
        layout->addWidget(makeHint(tr("Values accept decimal (10), hex (0x0A) or SystemVerilog "
                                      "literals (4'b1010).")));

        connect(addButton, &QPushButton::clicked, this, [this]() {
            // Suggest the next unused value.
            addRow(QString::number(table_->rowCount()), QString());
            table_->editItem(table_->item(table_->rowCount() - 1, 1));
        });
        table_->installEventFilter(new TableDeleteFilter(table_));
        connect(removeButton, &QPushButton::clicked, this, [this]() {
            removeSelectedRows(table_);
        });

        // OK / Cancel. accepted -> accept() runs our validating override.
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
    }

    circus::EnumDef result() const { return result_; }

    // Validates the form; stays open with a message when something is wrong.
    void accept() override
    {
        circus::EnumDef def = result_; // Keeps the source location
        def.name = toStd(nameEdit_->text());
        def.packageName = toStd(packageEdit_->text());
        def.width = widthSpin_->value();
        def.values.clear();

        if (def.name.empty()) {
            QMessageBox::warning(this, windowTitle(), tr("The enum needs a name."));
            return;
        }
        std::set<std::string> names;
        for (int row = 0; row < table_->rowCount(); ++row) {
            const QString valueText = table_->item(row, 0) ? table_->item(row, 0)->text() : QString();
            const std::string name = toStd(table_->item(row, 1) ? table_->item(row, 1)->text() : QString());
            const std::optional<uint64_t> value = parseEnumValue(valueText);
            if (!value) {
                QMessageBox::warning(this, windowTitle(),
                                     tr("Row %1: \"%2\" is not a number.").arg(row + 1).arg(valueText));
                return;
            }
            if (def.width < 64 && *value >= (uint64_t{1} << def.width)) {
                QMessageBox::warning(this, windowTitle(),
                                     tr("Row %1: %2 does not fit in %3 bits.")
                                         .arg(row + 1)
                                         .arg(*value)
                                         .arg(def.width));
                return;
            }
            if (name.empty()) {
                QMessageBox::warning(this, windowTitle(), tr("Row %1 needs a name.").arg(row + 1));
                return;
            }
            if (def.values.count(*value) != 0 || names.count(name) != 0) {
                QMessageBox::warning(this, windowTitle(),
                                     tr("Row %1 repeats a value or a name.").arg(row + 1));
                return;
            }
            def.values[*value] = name;
            names.insert(name);
        }
        result_ = def;
        QDialog::accept();
    }

private:
    void addRow(const QString& value, const QString& name)
    {
        const int row = table_->rowCount();
        table_->insertRow(row);
        table_->setItem(row, 0, new QTableWidgetItem(value));
        table_->setItem(row, 1, new QTableWidgetItem(name));
    }

    circus::EnumDef result_;
    QLineEdit*      nameEdit_ = nullptr;
    QLineEdit*      packageEdit_ = nullptr;
    QSpinBox*       widthSpin_ = nullptr;
    QTableWidget*   table_ = nullptr;
};

// =============================================================================
// InterfaceEditorDialog - edit one SystemVerilog interface and its signals.
// =============================================================================
class InterfaceEditorDialog : public QDialog {
public:
    InterfaceEditorDialog(const circus::InterfaceDef& initial, QWidget* parent)
        : QDialog(parent), result_(initial)
    {
        setWindowTitle(tr("Edit Interface"));
        resize(560, 480);

        auto* layout = new QVBoxLayout(this);

        auto* form = new QFormLayout;
        nameEdit_ = new QLineEdit(toQ(initial.name));
        nameEdit_->setPlaceholderText(tr("e.g. stream"));
        clockEdit_ = new QLineEdit(toQ(initial.clock));
        resetEdit_ = new QLineEdit(toQ(initial.reset));
        initiatorEdit_ = new QLineEdit(toQ(initial.initiatorModport));
        targetEdit_ = new QLineEdit(toQ(initial.targetModport));
        form->addRow(tr("Name"), nameEdit_);
        form->addRow(tr("Clock"), clockEdit_);
        form->addRow(tr("Reset"), resetEdit_);
        form->addRow(tr("Initiator modport"), initiatorEdit_);
        form->addRow(tr("Target modport"), targetEdit_);
        layout->addLayout(form);

        // Signal table: Name | Direction | Width | Enum type. Direction and
        // width use real widgets inside the cells (setCellWidget).
        table_ = new QTableWidget(0, 4);
        table_->setHorizontalHeaderLabels({tr("Signal"), tr("Direction"), tr("Width"), tr("Enum type")});
        table_->horizontalHeader()->setStretchLastSection(true);
        table_->verticalHeader()->setVisible(false);
        for (const circus::InterfaceSignal& signal : initial.signals) {
            addRow(signal);
        }
        layout->addWidget(table_, 1);

        auto* rowButtons = new QHBoxLayout;
        auto* addButton = new QPushButton(tr("Add Signal"));
        auto* removeButton = new QPushButton(tr("Remove Selected"));
        rowButtons->addWidget(addButton);
        rowButtons->addWidget(removeButton);
        rowButtons->addStretch();
        layout->addLayout(rowButtons);
        layout->addWidget(makeHint(tr("Direction is seen from the initiator: \"output\" means the "
                                      "initiator drives the signal and the target receives it.")));

        connect(addButton, &QPushButton::clicked, this, [this]() {
            circus::InterfaceSignal signal;
            signal.name = "sig" + std::to_string(table_->rowCount());
            addRow(signal);
        });
        table_->installEventFilter(new TableDeleteFilter(table_));
        connect(removeButton, &QPushButton::clicked, this, [this]() {
            removeSelectedRows(table_);
        });

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
    }

    circus::InterfaceDef result() const { return result_; }

    void accept() override
    {
        circus::InterfaceDef def = result_; // Keeps the source location
        def.name = toStd(nameEdit_->text());
        def.clock = toStd(clockEdit_->text());
        def.reset = toStd(resetEdit_->text());
        def.initiatorModport = toStd(initiatorEdit_->text());
        def.targetModport = toStd(targetEdit_->text());
        def.signals.clear();

        if (def.name.empty() || def.initiatorModport.empty() || def.targetModport.empty()) {
            QMessageBox::warning(this, windowTitle(), tr("Name and both modports are required."));
            return;
        }
        std::set<std::string> names;
        for (int row = 0; row < table_->rowCount(); ++row) {
            circus::InterfaceSignal signal;
            signal.name = toStd(table_->item(row, 0) ? table_->item(row, 0)->text() : QString());
            if (signal.name.empty() || names.count(signal.name) != 0) {
                QMessageBox::warning(this, windowTitle(),
                                     tr("Row %1 needs a unique signal name.").arg(row + 1));
                return;
            }
            names.insert(signal.name);
            // cellWidget() returns QWidget*; qobject_cast checks the real type.
            if (auto* dir = qobject_cast<QComboBox*>(table_->cellWidget(row, 1))) {
                signal.dir = static_cast<circus::PortDir>(dir->currentData().toInt());
            }
            if (auto* width = qobject_cast<QSpinBox*>(table_->cellWidget(row, 2))) {
                signal.width = width->value();
            }
            signal.enumType = toStd(table_->item(row, 3) ? table_->item(row, 3)->text() : QString());
            def.signals.push_back(signal);
        }
        result_ = def;
        QDialog::accept();
    }

private:
    void addRow(const circus::InterfaceSignal& signal)
    {
        const int row = table_->rowCount();
        table_->insertRow(row);
        table_->setItem(row, 0, new QTableWidgetItem(toQ(signal.name)));

        auto* dir = new QComboBox;
        dir->addItem(QStringLiteral("output"), static_cast<int>(circus::PortDir::Output));
        dir->addItem(QStringLiteral("input"), static_cast<int>(circus::PortDir::Input));
        dir->addItem(QStringLiteral("inout"), static_cast<int>(circus::PortDir::Inout));
        dir->setCurrentIndex(std::max(0, dir->findData(static_cast<int>(signal.dir))));
        table_->setCellWidget(row, 1, dir); // The table takes ownership

        auto* width = new QSpinBox;
        width->setRange(1, std::max(4096, signal.width));
        width->setValue(std::max(1, signal.width));
        table_->setCellWidget(row, 2, width);

        table_->setItem(row, 3, new QTableWidgetItem(toQ(signal.enumType)));
    }

    circus::InterfaceDef result_;
    QLineEdit*           nameEdit_ = nullptr;
    QLineEdit*           clockEdit_ = nullptr;
    QLineEdit*           resetEdit_ = nullptr;
    QLineEdit*           initiatorEdit_ = nullptr;
    QLineEdit*           targetEdit_ = nullptr;
    QTableWidget*        table_ = nullptr;
};

} // namespace

// =============================================================================
// InspectorPanel
// =============================================================================

InspectorPanel::InspectorPanel(DiagramScene* scene, QWidget* parent)
    : QWidget(parent), scene_(scene)
{
    // A QStackedWidget shows exactly one of its child pages at a time.
    stack_ = new QStackedWidget;
    diagramPage_ = buildDiagramPage();
    modulePage_ = buildModulePage();
    pinPage_ = buildPinPage();
    wirePage_ = buildWirePage();
    stack_->addWidget(diagramPage_);
    stack_->addWidget(modulePage_);
    stack_->addWidget(pinPage_);
    stack_->addWidget(wirePage_);

    // A scroll area keeps long pages usable in a short window.
    // setWidgetResizable(true) stretches the page to the panel's width.
    auto* scroll = new QScrollArea;
    scroll->setWidget(stack_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(scroll);

    setMinimumWidth(300);

    // Follow the canvas: selection picks the page; settings changes (enums,
    // interfaces, a newly loaded diagram) refill the combos; new live
    // values update the readout.
    connect(scene_, &QGraphicsScene::selectionChanged, this, &InspectorPanel::refresh);
    connect(scene_, &DiagramScene::settingsChanged, this, &InspectorPanel::refresh);
    connect(scene_, &DiagramScene::liveValuesChanged, this, &InspectorPanel::refreshLiveValue);
    // Block/wire counts on the diagram page.
    connect(scene_, &DiagramScene::diagramModified, this, [this]() {
        if (currentId_.isEmpty()) {
            diagramStats_->setText(tr("%1 blocks, %2 wires")
                                       .arg(scene_->blockItems().size())
                                       .arg(scene_->wireItems().size()));
        }
    });

    refresh();
}

void InspectorPanel::setIdeName(const QString& name)
{
    ideName_ = name;
    openHdlButton_->setText(tr("Open HDL in %1").arg(name));
    openModuleTbButton_->setText(tr("Open Testbench in %1").arg(name));
    openTopTbButton_->setText(tr("Open Top Testbench in %1").arg(name));
}

// -----------------------------------------------------------------------------
// Page construction
// -----------------------------------------------------------------------------

QWidget* InspectorPanel::buildDiagramPage()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(makeTitle(tr("Diagram")));
    layout->addWidget(makeHint(tr("Select a block or wire to edit it. Double-click a module to "
                                  "open its subdiagram or FSM; press F2 to rename.")));
    diagramStats_ = makeHint(QString());
    layout->addWidget(diagramStats_);

    // Top-level settings.
    auto* topGroup = new QGroupBox(tr("Top Module"));
    auto* form = new QFormLayout(topGroup);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    topEdit_ = new QLineEdit;
    clockEdit_ = new QLineEdit;
    resetEdit_ = new QLineEdit;
    resetLowCheck_ = new QCheckBox(tr("Reset is active-low"));
    form->addRow(tr("Name"), topEdit_);
    form->addRow(tr("Clock"), clockEdit_);
    form->addRow(tr("Reset"), resetEdit_);
    form->addRow(QString(), resetLowCheck_);
    openTopTbButton_ = new QPushButton(tr("Open Top Testbench in %1").arg(ideName_));
    openTopTbButton_->setObjectName(QStringLiteral("openTopTbButton"));
    openTopTbButton_->setMinimumHeight(30);
    form->addRow(openTopTbButton_);
    layout->addWidget(topGroup);

    // editingFinished fires on Enter or when the field loses focus.
    for (QLineEdit* edit : {topEdit_, clockEdit_, resetEdit_}) {
        connect(edit, &QLineEdit::editingFinished, this, &InspectorPanel::applyDiagramEdits);
    }
    connect(resetLowCheck_, &QCheckBox::toggled, this, &InspectorPanel::applyDiagramEdits);
    connect(openTopTbButton_, &QPushButton::clicked, this, &InspectorPanel::openTopTestbenchRequested);

    // A list with New / Edit / Remove buttons, used for interfaces and enums.
    auto makeListGroup = [this, layout](const QString& title, QListWidget*& list,
                                        auto onEdit, auto onRemove) {
        auto* group = new QGroupBox(title);
        auto* groupLayout = new QVBoxLayout(group);
        list = new QListWidget;
        list->setMinimumHeight(90);
        groupLayout->addWidget(list);
        auto* buttons = new QHBoxLayout;
        auto* newButton = new QPushButton(tr("New..."));
        auto* editButton = new QPushButton(tr("Edit..."));
        auto* removeButton = new QPushButton(tr("Remove"));
        buttons->addWidget(newButton);
        buttons->addWidget(editButton);
        buttons->addWidget(removeButton);
        groupLayout->addLayout(buttons);
        layout->addWidget(group);

        QListWidget* listPtr = list;
        auto selectedName = [listPtr]() {
            QListWidgetItem* item = listPtr->currentItem();
            return item != nullptr ? item->data(Qt::UserRole).toString() : QString();
        };
        connect(newButton, &QPushButton::clicked, this, [onEdit]() { onEdit(QString()); });
        connect(editButton, &QPushButton::clicked, this, [onEdit, selectedName]() {
            if (!selectedName().isEmpty()) {
                onEdit(selectedName());
            }
        });
        connect(list, &QListWidget::itemDoubleClicked, this, [onEdit](QListWidgetItem* item) {
            onEdit(item->data(Qt::UserRole).toString());
        });
        connect(removeButton, &QPushButton::clicked, this, [onRemove, selectedName]() {
            if (!selectedName().isEmpty()) {
                onRemove(selectedName());
            }
        });
    };

    makeListGroup(
        tr("Interfaces"), interfaceList_, [this](const QString& name) { editInterface(name); },
        [this](const QString& name) { removeInterface(name); });
    makeListGroup(
        tr("Enums"), enumList_, [this](const QString& name) { editEnum(name); },
        [this](const QString& name) { removeEnum(name); });
    interfaceList_->installEventFilter(this);
    enumList_->installEventFilter(this);

    layout->addStretch();
    return page;
}

QWidget* InspectorPanel::buildModulePage()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    moduleTitle_ = makeTitle(tr("Module"));
    layout->addWidget(moduleTitle_);

    auto* group = new QGroupBox(tr("Instance"));
    auto* form = new QFormLayout(group);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    moduleNameEdit_ = new QLineEdit;
    moduleNameEdit_->setPlaceholderText(tr("module type, e.g. alu"));
    instanceEdit_ = new QLineEdit;
    instanceEdit_->setPlaceholderText(tr("instance name, e.g. u_alu"));
    descriptionEdit_ = new QPlainTextEdit;
    descriptionEdit_->setPlaceholderText(tr("Optional note shown on the block"));
    descriptionEdit_->setFixedHeight(70);
    // Text edits default to an Expanding vertical policy, which would make
    // the whole group grow with the panel. Keep it fixed-height.
    descriptionEdit_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // Visual block silhouette selector (purely cosmetic, saved in .circus.json).
    moduleShapeCombo_ = new QComboBox;
    moduleShapeCombo_->addItem(tr("Rectangle"),            static_cast<int>(circus::BlockShape::Rectangle));
    moduleShapeCombo_->addItem(tr("ALU"),                  static_cast<int>(circus::BlockShape::Alu));
    moduleShapeCombo_->addItem(tr("Mux"),                  static_cast<int>(circus::BlockShape::Mux));
    moduleShapeCombo_->addItem(tr("Control / Decoder"),    static_cast<int>(circus::BlockShape::Control));
    moduleShapeCombo_->addItem(tr("Register File"),        static_cast<int>(circus::BlockShape::RegFile));
    moduleShapeCombo_->addItem(tr("Flip-Flop / Register"), static_cast<int>(circus::BlockShape::FlipFlop));
    moduleShapeCombo_->addItem(tr("Custom SVG..."),        static_cast<int>(circus::BlockShape::CustomSvg));

    customSvgRow_ = new QWidget;
    auto* svgLayout = new QHBoxLayout(customSvgRow_);
    svgLayout->setContentsMargins(0, 0, 0, 0);
    customSvgLabel_ = makeHint(tr("(no SVG chosen)"));
    browseSvgButton_ = new QPushButton(tr("Browse SVG..."));
    svgLayout->addWidget(customSvgLabel_, 1);
    svgLayout->addWidget(browseSvgButton_);
    customSvgRow_->setVisible(false);

    form->addRow(tr("Module"), moduleNameEdit_);
    form->addRow(tr("Instance"), instanceEdit_);
    form->addRow(tr("Shape"), moduleShapeCombo_);
    form->addRow(customSvgRow_);
    form->addRow(tr("Description"), descriptionEdit_);
    layout->addWidget(group);

    subdiagramGroup_ = new QGroupBox(tr("Subdiagram"));
    auto* subLayout = new QVBoxLayout(subdiagramGroup_);
    subdiagramLabel_ = makeHint(QString());
    subdiagramLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    subLayout->addWidget(subdiagramLabel_);
    openSubdiagramButton_ = new QPushButton(tr("Open Subdiagram"));
    openSubdiagramButton_->setObjectName(QStringLiteral("openSubdiagramButton"));
    openSubdiagramButton_->setProperty("accent", true);
    openSubdiagramButton_->setMinimumHeight(34);
    subLayout->addWidget(openSubdiagramButton_);
    auto* subBtnRow = new QHBoxLayout;
    linkSubdiagramButton_ = new QPushButton(tr("Link Existing..."));
    linkSubdiagramButton_->setObjectName(QStringLiteral("linkSubdiagramButton"));
    clearSubdiagramButton_ = new QPushButton(tr("Clear Link"));
    clearSubdiagramButton_->setObjectName(QStringLiteral("clearSubdiagramButton"));
    subBtnRow->addWidget(linkSubdiagramButton_);
    subBtnRow->addWidget(clearSubdiagramButton_);
    subLayout->addLayout(subBtnRow);
    layout->addWidget(subdiagramGroup_);

    auto* hdlGroup = new QGroupBox(tr("HDL & FSM"));
    auto* hdlLayout = new QVBoxLayout(hdlGroup);
    editFsmButton_ = new QPushButton(tr("Edit FSM State Diagram..."));
    editFsmButton_->setObjectName(QStringLiteral("editFsmButton"));
    editFsmButton_->setMinimumHeight(32);
    hdlLayout->addWidget(editFsmButton_);
    moduleSourceLabel_ = makeHint(QString());
    moduleSourceLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    hdlLayout->addWidget(moduleSourceLabel_);
    openHdlButton_ = new QPushButton(tr("Open HDL in %1").arg(ideName_));
    // The "accent" property selects the highlighted button style in Theme.cpp.
    openHdlButton_->setProperty("accent", true);
    openHdlButton_->setMinimumHeight(34);
    hdlLayout->addWidget(openHdlButton_);
    openModuleTbButton_ = new QPushButton(tr("Open Testbench in %1").arg(ideName_));
    openModuleTbButton_->setObjectName(QStringLiteral("openModuleTbButton"));
    openModuleTbButton_->setMinimumHeight(30);
    hdlLayout->addWidget(openModuleTbButton_);
    layout->addWidget(hdlGroup);
    layout->addStretch();

    connect(moduleNameEdit_, &QLineEdit::editingFinished, this, &InspectorPanel::applyModuleEdits);
    connect(instanceEdit_, &QLineEdit::editingFinished, this, &InspectorPanel::applyModuleEdits);
    connect(moduleShapeCombo_, &QComboBox::activated, this, &InspectorPanel::applyModuleEdits);
    connect(browseSvgButton_, &QPushButton::clicked, this, [this]() {
        const QPointer<BlockItem> item = currentBlock();
        if (item == nullptr) return;
        const QString file = QFileDialog::getOpenFileName(
            this, tr("Choose Custom Block Shape SVG"), QString(), tr("SVG Files (*.svg)"));
        if (file.isEmpty() || item == nullptr || item != currentBlock()) return;
        QString err;
        if (loadSvgVectorPath(file, &err).isEmpty()) {
            QMessageBox::warning(this, tr("Custom SVG Shape"), err);
            return;
        }
        circus::DiagramBlock block = item->block();
        block.shape = circus::BlockShape::CustomSvg;
        block.customSvgPath = file.toStdString();
        scene_->updateBlock(block);
        populating_ = true;
        showModule(item);
        populating_ = false;
    });
    // Commit description on focus-out instead of every keystroke so typing a sentence
    // does not flood the undo stack.
    descriptionEdit_->installEventFilter(this);
    connect(openSubdiagramButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT openSubdiagramRequested(currentId_);
        }
    });
    connect(linkSubdiagramButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT linkSubdiagramRequested(currentId_);
        }
    });
    connect(clearSubdiagramButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT clearSubdiagramRequested(currentId_);
        }
    });
    connect(editFsmButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT editFsmRequested(currentId_);
        }
    });
    connect(openHdlButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT openSourceRequested(currentId_);
        }
    });
    connect(openModuleTbButton_, &QPushButton::clicked, this, [this]() {
        if (!currentId_.isEmpty()) {
            Q_EMIT openTestbenchRequested(currentId_);
        }
    });
    return page;
}

QWidget* InspectorPanel::buildPinPage()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    pinTitle_ = makeTitle(tr("Pin"));
    layout->addWidget(pinTitle_);

    auto* group = new QGroupBox(tr("Top-Level Port"));
    auto* form = new QFormLayout(group);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    pinNameEdit_ = new QLineEdit;
    pinWidthSpin_ = new QSpinBox;
    pinWidthSpin_->setRange(1, 4096);
    pinWidthSpin_->setKeyboardTracking(false);
    pinWidthSpin_->setSuffix(tr(" bits"));
    pinEnumCombo_ = new QComboBox;
    pinFormatCombo_ = new QComboBox;
    fillFormatCombo(pinFormatCombo_);
    form->addRow(tr("Name"), pinNameEdit_);
    form->addRow(tr("Width"), pinWidthSpin_);
    form->addRow(tr("Enum type"), pinEnumCombo_);
    form->addRow(tr("Display"), pinFormatCombo_);
    layout->addWidget(group);
    layout->addWidget(makeHint(tr("The display format is a view setting and is not saved with "
                                  "the diagram.")));

    auto* liveGroup = new QGroupBox(tr("Value at Current Cycle"));
    auto* liveLayout = new QVBoxLayout(liveGroup);
    pinLiveValue_ = makeLiveValueLabel();
    pinLiveSource_ = makeLiveSourceLabel();
    liveLayout->addWidget(pinLiveValue_);
    liveLayout->addWidget(pinLiveSource_);
    layout->addWidget(liveGroup);
    layout->addStretch();

    connect(pinNameEdit_, &QLineEdit::editingFinished, this, &InspectorPanel::applyPinEdits);
    connect(pinWidthSpin_, &QSpinBox::valueChanged, this, &InspectorPanel::applyPinEdits);
    // activated() fires only when the user picks an item, never when code
    // changes the selection, so filling the combo does not apply edits.
    connect(pinEnumCombo_, &QComboBox::activated, this, &InspectorPanel::applyPinEdits);
    connect(pinFormatCombo_, &QComboBox::activated, this, [this]() {
        if (BlockItem* item = currentBlock()) {
            item->setDisplayFormat(selectedFormat(pinFormatCombo_));
            scene_->refreshLiveValues();
        }
    });
    return page;
}

QWidget* InspectorPanel::buildWirePage()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(makeTitle(tr("Wire")));
    wireEnds_ = makeHint(QString());
    layout->addWidget(wireEnds_);

    // Grouped signals between the same two blocks (visible whenever 2+ signals
    // share this source -> target pair). Clicking a row inspects that individual
    // signal; "Expand on Canvas" splits the bundle wire into separate wires.
    wireGroupBox_ = new QGroupBox(tr("Grouped Signals"));
    auto* grpLayout = new QVBoxLayout(wireGroupBox_);
    wireGroupList_ = new QListWidget;
    wireGroupList_->setMaximumHeight(160);
    wireGroupToggleBtn_ = new QPushButton(tr("Expand on Canvas"));
    grpLayout->addWidget(wireGroupList_);
    grpLayout->addWidget(wireGroupToggleBtn_);
    wireGroupBox_->setVisible(false);
    layout->addWidget(wireGroupBox_);

    // Connection: net name and the port on each end.
    auto* group = new QGroupBox(tr("Connection"));
    auto* form = new QFormLayout(group);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    signalEdit_ = new QLineEdit;
    signalEdit_->setPlaceholderText(tr("net or interface instance name"));
    sourcePortEdit_ = new QLineEdit;
    sourcePortEdit_->setPlaceholderText(tr("port on the source module"));
    targetPortEdit_ = new QLineEdit;
    targetPortEdit_->setPlaceholderText(tr("port on the target module"));
    kindCombo_ = new QComboBox;
    kindCombo_->addItem(tr("Signal"), static_cast<int>(circus::WireKind::Signal));
    kindCombo_->addItem(tr("Interface"), static_cast<int>(circus::WireKind::Interface));
    wirePinCheck_ = new QCheckBox(tr("Pin signal externally on canvas"));
    wirePinCheck_->setToolTip(
        tr("Keep this signal drawn as its own standalone wire even when sibling "
           "signals between the same two blocks are collapsed into a bundle."));
    form->addRow(tr("Signal"), signalEdit_);
    form->addRow(tr("Source port"), sourcePortEdit_);
    form->addRow(tr("Target port"), targetPortEdit_);
    form->addRow(tr("Kind"), kindCombo_);
    form->addRow(wirePinCheck_);
    layout->addWidget(group);

    // Type: width or interface, enum type and edit buttons.
    auto* typeGroup = new QGroupBox(tr("Type"));
    auto* typeForm = new QFormLayout(typeGroup);
    typeForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    wireWidthSpin_ = new QSpinBox;
    wireWidthSpin_->setRange(1, 4096);
    wireWidthSpin_->setKeyboardTracking(false);
    wireWidthSpin_->setSuffix(tr(" bits"));
    typeForm->addRow(tr("Width"), wireWidthSpin_);

    interfaceCombo_ = new QComboBox;
    auto* ifaceEditButton = new QPushButton(tr("Edit Interface..."));
    typeForm->addRow(tr("Interface"), interfaceCombo_);
    typeForm->addRow(ifaceEditButton);

    wireEnumCombo_ = new QComboBox;
    auto* enumEditButton = new QPushButton(tr("Edit Enum..."));
    auto* enumNewButton = new QPushButton(tr("New Enum..."));
    auto* enumButtons = new QHBoxLayout;
    enumButtons->addWidget(enumEditButton);
    enumButtons->addWidget(enumNewButton);
    typeForm->addRow(tr("Enum type"), wireEnumCombo_);
    typeForm->addRow(enumButtons);
    layout->addWidget(typeGroup);

    // Display radix and live value.
    auto* liveGroup = new QGroupBox(tr("Value at Current Cycle"));
    auto* liveLayout = new QVBoxLayout(liveGroup);
    auto* formatForm = new QFormLayout;
    formatForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    formatCombo_ = new QComboBox;
    fillFormatCombo(formatCombo_);
    formatForm->addRow(tr("Display"), formatCombo_);
    liveLayout->addLayout(formatForm);
    wireLiveValue_ = makeLiveValueLabel();
    wireLiveSource_ = makeLiveSourceLabel();
    liveLayout->addWidget(wireLiveValue_);
    liveLayout->addWidget(wireLiveSource_);
    layout->addWidget(liveGroup);

    auto* deleteButton = new QPushButton(tr("Delete Wire"));
    layout->addWidget(deleteButton);
    layout->addStretch();

    // ---- Connections ----
    for (QLineEdit* edit : {signalEdit_, sourcePortEdit_, targetPortEdit_}) {
        connect(edit, &QLineEdit::editingFinished, this, &InspectorPanel::applyWireEdits);
    }
    connect(wireWidthSpin_, &QSpinBox::valueChanged, this, &InspectorPanel::applyWireEdits);
    for (QComboBox* combo : {kindCombo_, interfaceCombo_, wireEnumCombo_, formatCombo_}) {
        connect(combo, &QComboBox::activated, this, &InspectorPanel::applyWireEdits);
    }
    connect(wirePinCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (populating_ || currentId_.isEmpty()) return;
        const QString wireId = currentId_;
        scene_->setWirePinned(wireId, checked);
        if (WireItem* w = scene_->findWireItem(wireId)) {
            populating_ = true;
            showWire(w);
            populating_ = false;
            refreshLiveValue();
        }
    });
    connect(wireGroupList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* row) {
        if (row == nullptr) return;
        const QString wireId = row->data(Qt::UserRole).toString();
        if (WireItem* w = scene_->findWireItem(wireId)) {
            populating_ = true;
            showWire(w);
            populating_ = false;
            refreshLiveValue();
        }
    });
    connect(wireGroupToggleBtn_, &QPushButton::clicked, this, [this]() {
        if (wireGroupPairKey_.isEmpty()) return;
        const bool nowExpanded = !scene_->isGroupExpanded(wireGroupPairKey_);
        scene_->setGroupExpanded(wireGroupPairKey_, nowExpanded);
        refresh();
    });

    // Edit the selected interface, or create one when none is selected, and
    // point this wire at the result.
    connect(ifaceEditButton, &QPushButton::clicked, this, [this]() {
        const QString saved = editInterface(interfaceCombo_->currentData().toString());
        if (!saved.isEmpty()) {
            fillInterfaceCombo(interfaceCombo_, saved.toStdString());
            applyWireEdits();
        }
    });
    connect(enumEditButton, &QPushButton::clicked, this, [this]() {
        const QString saved = editEnum(wireEnumCombo_->currentData().toString());
        if (!saved.isEmpty()) {
            fillEnumCombo(wireEnumCombo_, saved.toStdString());
            applyWireEdits();
        }
    });
    connect(enumNewButton, &QPushButton::clicked, this, [this]() {
        const QString saved = editEnum(QString());
        if (!saved.isEmpty()) {
            fillEnumCombo(wireEnumCombo_, saved.toStdString());
            applyWireEdits();
        }
    });
    connect(deleteButton, &QPushButton::clicked, this, [this]() {
        scene_->deleteWire(currentId_);
        refresh();
    });
    return page;
}

// -----------------------------------------------------------------------------
// Showing the selection
// -----------------------------------------------------------------------------

void InspectorPanel::showPage(QWidget* page)
{
    // A QStackedWidget is normally as tall as its tallest page, which would
    // stretch short pages. Hidden pages get the Ignored size policy so only
    // the visible page decides the panel's size.
    for (QWidget* candidate : {diagramPage_, modulePage_, pinPage_, wirePage_}) {
        const auto policy = candidate == page ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        candidate->setSizePolicy(policy, policy);
    }
    stack_->setCurrentWidget(page);
    stack_->adjustSize();
}

void InspectorPanel::refresh()
{
    populating_ = true;

    const QList<QGraphicsItem*> selected = scene_->selectedItems();
    BlockItem* block = nullptr;
    WireItem* wire = nullptr;
    if (selected.size() == 1) {
        block = qgraphicsitem_cast<BlockItem*>(selected.first());
        wire = qgraphicsitem_cast<WireItem*>(selected.first());
    }

    if (block != nullptr && !block->isPin()) {
        showModule(block);
    } else if (block != nullptr) {
        showPin(block);
    } else if (wire != nullptr) {
        showWire(wire);
    } else {
        showDiagram();
    }

    populating_ = false;
    refreshLiveValue();
}

void InspectorPanel::showDiagram()
{
    currentId_.clear();
    showPage(diagramPage_);

    const circus::Diagram& settings = scene_->settings();
    topEdit_->setText(toQ(settings.topModule));
    clockEdit_->setText(toQ(settings.clockName));
    resetEdit_->setText(toQ(settings.resetName));
    resetLowCheck_->setChecked(settings.resetActiveLow);
    diagramStats_->setText(
        tr("%1 blocks, %2 wires").arg(scene_->blockItems().size()).arg(scene_->wireItems().size()));

    interfaceList_->clear();
    for (const circus::InterfaceDef& iface : settings.interfaces) {
        auto* item = new QListWidgetItem(
            tr("%1   (%2 signals)").arg(toQ(iface.name)).arg(iface.signals.size()));
        item->setData(Qt::UserRole, toQ(iface.name));
        interfaceList_->addItem(item); // The list takes ownership
    }
    enumList_->clear();
    for (const circus::EnumDef& e : settings.enums) {
        auto* item = new QListWidgetItem(
            tr("%1   (%2 values, %3 bits)").arg(toQ(e.name)).arg(e.values.size()).arg(e.width));
        item->setData(Qt::UserRole, toQ(e.name));
        enumList_->addItem(item);
    }
}

void InspectorPanel::showModule(const BlockItem* item)
{
    const circus::DiagramBlock& block = item->block();
    currentId_ = item->id();
    showPage(modulePage_);

    moduleTitle_->setText(block.fsm.has_value()
                              ? tr("FSM  %1").arg(toQ(block.instanceName))
                              : tr("Module  %1").arg(toQ(block.instanceName)));
    if (block.fsm.has_value()) {
        editFsmButton_->setText(tr("Edit FSM State Diagram (%1 states)...")
                                    .arg(block.fsm->states.size()));
        editFsmButton_->setProperty("accent", true);
    } else {
        editFsmButton_->setText(tr("Convert to FSM..."));
        editFsmButton_->setProperty("accent", false);
    }
    editFsmButton_->style()->unpolish(editFsmButton_);
    editFsmButton_->style()->polish(editFsmButton_);
    moduleNameEdit_->setText(toQ(block.moduleName));
    instanceEdit_->setText(toQ(block.instanceName));
    moduleShapeCombo_->setCurrentIndex(
        std::max(0, moduleShapeCombo_->findData(static_cast<int>(block.shape))));
    customSvgRow_->setVisible(block.shape == circus::BlockShape::CustomSvg);
    customSvgLabel_->setText(block.customSvgPath.empty()
                                 ? tr("(no SVG chosen)")
                                 : QFileInfo(toQ(block.customSvgPath)).fileName());
    QString svgError;
    if (block.shape == circus::BlockShape::CustomSvg && !block.customSvgPath.empty() &&
        loadSvgVectorPath(toQ(block.customSvgPath), &svgError).isEmpty()) {
        customSvgLabel_->setText(svgError);
    }
    customSvgLabel_->setToolTip(toQ(block.customSvgPath));
    descriptionEdit_->setPlainText(toQ(block.description));

    const bool isSub = item->isSubmodule();
    subdiagramGroup_->setVisible(isSub);
    if (isSub) {
        if (!block.childDiagram.empty()) {
            subdiagramLabel_->setText(
                item->hasSubdiagram()
                    ? tr("Linked: %1").arg(toQ(block.childDiagram))
                    : tr("Linked (file not found): %1").arg(toQ(block.childDiagram)));
        } else if (item->hasSubdiagram()) {
            subdiagramLabel_->setText(
                tr("Found a matching subdiagram in this folder."));
        } else {
            subdiagramLabel_->setText(
                tr("No subdiagram yet. Open to generate from RTL, link one, or start blank."));
        }
        openSubdiagramButton_->setText(
            item->hasSubdiagram() ? tr("Open Subdiagram") : tr("Open / Generate Subdiagram..."));
        clearSubdiagramButton_->setEnabled(!block.childDiagram.empty());
    }

    if (block.source.isValid()) {
        moduleSourceLabel_->setText(
            tr("%1 : line %2").arg(toQ(block.source.file)).arg(block.source.line));
    } else {
        moduleSourceLabel_->setText(tr("Not linked yet. Generate RTL or Import from RTL links it; "
                                       "the button also searches the project's RTL files."));
    }
}

void InspectorPanel::showPin(const BlockItem* item)
{
    const circus::DiagramBlock& block = item->block();
    currentId_ = item->id();
    showPage(pinPage_);

    pinTitle_->setText(block.kind == circus::BlockKind::InputPin ? tr("Input Pin") : tr("Output Pin"));
    pinNameEdit_->setText(toQ(block.instanceName));
    pinWidthSpin_->setMaximum(std::max(4096, block.width));
    pinWidthSpin_->setValue(std::max(1, block.width));
    fillEnumCombo(pinEnumCombo_, block.enumType);
    selectFormat(pinFormatCombo_, item->displayFormat());
}

void InspectorPanel::showWire(const WireItem* item)
{
    const circus::DiagramWire& wire = item->wire();
    currentId_ = item->id();
    showPage(wirePage_);

    showWireEnds(item);

    // Populate the Grouped Signals list whenever 2+ signals share (source -> target).
    const QList<WireItem*> siblings = scene_->groupWiresFor(item);
    wireGroupPairKey_ = DiagramScene::pairKeyFor(item);
    if (siblings.size() > 1) {
        wireGroupBox_->setTitle(tr("Connection Signals (%1)").arg(siblings.size()));
        wireGroupBox_->setVisible(true);
        const bool expanded = scene_->isGroupExpanded(wireGroupPairKey_);
        wireGroupToggleBtn_->setText(expanded ? tr("Collapse to 1 Wire") : tr("Expand All on Canvas"));
        wireGroupList_->clear();
        for (const WireItem* sib : siblings) {
            auto* row = new QListWidgetItem;
            row->setData(Qt::UserRole, sib->id());
            wireGroupList_->addItem(row);
            if (sib->id() == currentId_) {
                wireGroupList_->setCurrentItem(row);
            }
        }
    } else {
        wireGroupBox_->setVisible(false);
        wireGroupList_->clear();
    }
    wirePinCheck_->setChecked(wire.pinned);
    const bool touchesPin = (item->sourceBlock() != nullptr && item->sourceBlock()->isPin()) ||
                            (item->targetBlock() != nullptr && item->targetBlock()->isPin());
    wirePinCheck_->setEnabled(!touchesPin || siblings.size() > 1 || wire.pinned);

    signalEdit_->setText(toQ(wire.signalName));
    sourcePortEdit_->setText(toQ(wire.sourcePort));
    targetPortEdit_->setText(toQ(wire.targetPort));
    // Ports only exist on modules; a pin end has no port to name.
    sourcePortEdit_->setEnabled(item->sourceBlock() != nullptr && !item->sourceBlock()->isPin());
    targetPortEdit_->setEnabled(item->targetBlock() != nullptr && !item->targetBlock()->isPin());
    kindCombo_->setCurrentIndex(std::max(0, kindCombo_->findData(static_cast<int>(wire.kind))));
    wireWidthSpin_->setMaximum(std::max(4096, wire.width));
    wireWidthSpin_->setValue(std::max(1, wire.width));
    fillInterfaceCombo(interfaceCombo_, wire.interfaceName);
    fillEnumCombo(wireEnumCombo_, wire.enumType);
    selectFormat(formatCombo_, wire.displayFormat);
    setWireKindFields(wire.kind == circus::WireKind::Interface, wireWidthSpin_, wireEnumCombo_,
                      interfaceCombo_);
}

void InspectorPanel::showWireEnds(const WireItem* item)
{
    const circus::DiagramWire& wire = item->wire();
    auto endText = [](const BlockItem* block, const std::string& port) {
        if (block == nullptr) {
            return QStringLiteral("?");
        }
        QString text = toQ(block->block().instanceName);
        if (!port.empty()) {
            text += QLatin1Char('.') + toQ(port);
        }
        return text;
    };
    wireEnds_->setText(QStringLiteral("%1   →   %2")
                           .arg(endText(item->sourceBlock(), wire.sourcePort),
                                endText(item->targetBlock(), wire.targetPort)));
}

void InspectorPanel::refreshLiveValue()
{
    const bool live = scene_->hasLiveValues();
    if (WireItem* wire = currentWire()) {
        showLiveReadout(wireLiveValue_, wireLiveSource_, live, wire->liveValue(), wire->liveSource());
        // Keep live values inside the Grouped Signals list in sync as the user scrubs cycles.
        if (!wireGroupBox_->isHidden()) {
            for (int i = 0; i < wireGroupList_->count(); ++i) {
                QListWidgetItem* row = wireGroupList_->item(i);
                const WireItem* sib = scene_->findWireItem(row->data(Qt::UserRole).toString());
                if (sib == nullptr) continue;
                const circus::DiagramWire& sw = sib->wire();
                QString label = toQ(sw.signalName.empty() ? sw.targetPort : sw.signalName);
                if (sw.kind == circus::WireKind::Signal && sw.width > 1) {
                    label += QStringLiteral(" [%1b]").arg(sw.width);
                }
                if (sib->hasLiveValue()) label += QStringLiteral("  =  %1").arg(sib->liveValue());
                if (sw.pinned) label += QStringLiteral("  [pinned]");
                row->setText(label);
                row->setToolTip(sib->hasLiveValue()
                    ? QStringLiteral("%1\n%2").arg(label, sib->liveSource())
                    : label);
            }
        }
    } else if (BlockItem* block = currentBlock(); block != nullptr && block->isPin()) {
        showLiveReadout(pinLiveValue_, pinLiveSource_, live, block->liveValue(), block->liveSource());
    }
}

void InspectorPanel::showLiveReadout(QLabel* valueLabel, QLabel* sourceLabel, bool live,
                                     const QString& value, const QString& source)
{
    if (!live) {
        valueLabel->setText(QStringLiteral("—"));
        sourceLabel->setText(tr("No waveform loaded. Run Verilator or load a VCD."));
        return;
    }
    valueLabel->setText(value);
    sourceLabel->setText(source);
}

// -----------------------------------------------------------------------------
// Applying edits
// -----------------------------------------------------------------------------

void InspectorPanel::applyDiagramEdits()
{
    if (populating_) {
        return;
    }
    circus::Diagram settings = scene_->settings();
    const std::string top = toStd(topEdit_->text());
    const std::string clock = toStd(clockEdit_->text());
    const std::string reset = toStd(resetEdit_->text());
    const bool resetLow = resetLowCheck_->isChecked();
    // Leaving a field without changing it must not mark the diagram modified.
    if (top == settings.topModule && clock == settings.clockName && reset == settings.resetName &&
        resetLow == settings.resetActiveLow) {
        return;
    }
    settings.topModule = top;
    settings.clockName = clock;
    settings.resetName = reset;
    settings.resetActiveLow = resetLow;
    scene_->setSettings(settings);
}

void InspectorPanel::applyModuleEdits()
{
    BlockItem* item = currentBlock();
    if (populating_ || item == nullptr) {
        return;
    }
    circus::DiagramBlock block = item->block();
    const std::string moduleName = toStd(moduleNameEdit_->text());
    const std::string instanceName = toStd(instanceEdit_->text());
    const std::string description = descriptionEdit_->toPlainText().toStdString();
    const auto shape = static_cast<circus::BlockShape>(moduleShapeCombo_->currentData().toInt());
    customSvgRow_->setVisible(shape == circus::BlockShape::CustomSvg);
    if (moduleName == block.moduleName && instanceName == block.instanceName &&
        description == block.description && shape == block.shape) {
        return;
    }
    block.moduleName = moduleName;
    block.instanceName = instanceName;
    block.description = description;
    block.shape = shape;
    scene_->updateBlock(block);
    moduleTitle_->setText(block.fsm.has_value()
                              ? tr("FSM  %1").arg(toQ(block.instanceName))
                              : tr("Module  %1").arg(toQ(block.instanceName)));
    if (block.fsm.has_value()) {
        editFsmButton_->setText(tr("Edit FSM State Diagram (%1 states)...")
                                    .arg(block.fsm->states.size()));
        editFsmButton_->setProperty("accent", true);
    } else {
        editFsmButton_->setText(tr("Convert to FSM..."));
        editFsmButton_->setProperty("accent", false);
    }
    editFsmButton_->style()->unpolish(editFsmButton_);
    editFsmButton_->style()->polish(editFsmButton_);
}

void InspectorPanel::applyPinEdits()
{
    BlockItem* item = currentBlock();
    if (populating_ || item == nullptr) {
        return;
    }
    circus::DiagramBlock block = item->block();
    const std::string name = toStd(pinNameEdit_->text());
    const int width = pinWidthSpin_->value();
    const std::string enumType = toStd(pinEnumCombo_->currentData().toString());
    if (name == block.instanceName && width == block.width && enumType == block.enumType) {
        return;
    }
    block.instanceName = name;
    block.width = width;
    block.enumType = enumType;
    scene_->updateBlock(block);
}

void InspectorPanel::applyWireEdits()
{
    WireItem* item = currentWire();
    if (populating_ || item == nullptr) {
        return;
    }
    const circus::DiagramWire before = item->wire();
    circus::DiagramWire wire = before;
    wire.signalName = toStd(signalEdit_->text());
    wire.sourcePort = toStd(sourcePortEdit_->text());
    wire.targetPort = toStd(targetPortEdit_->text());
    wire.kind = static_cast<circus::WireKind>(kindCombo_->currentData().toInt());
    wire.width = wireWidthSpin_->value();
    wire.interfaceName = toStd(interfaceCombo_->currentData().toString());
    wire.enumType = toStd(wireEnumCombo_->currentData().toString());
    wire.displayFormat = selectedFormat(formatCombo_);

    setWireKindFields(wire.kind == circus::WireKind::Interface, wireWidthSpin_, wireEnumCombo_,
                      interfaceCombo_);

    const bool unchanged = wire.signalName == before.signalName && wire.sourcePort == before.sourcePort &&
                           wire.targetPort == before.targetPort && wire.kind == before.kind &&
                           wire.width == before.width && wire.interfaceName == before.interfaceName &&
                           wire.enumType == before.enumType && wire.displayFormat == before.displayFormat;
    if (!unchanged) {
        scene_->updateWire(wire);
        showWireEnds(item);
        refreshLiveValue();
    }
}

// -----------------------------------------------------------------------------
// Enum and interface definitions
// -----------------------------------------------------------------------------

QString InspectorPanel::editEnum(const QString& name)
{
    // Start from the existing definition (diagram or RTL), or a fresh one.
    circus::EnumDef initial;
    const circus::EnumDef* existing = name.isEmpty() ? nullptr : scene_->findEnum(name.toStdString());
    if (existing != nullptr) {
        initial = *existing;
    } else {
        initial.name = "new_enum_t";
        initial.width = 2;
        initial.values = {{0, "IDLE"}, {1, "BUSY"}};
    }

    EnumEditorDialog dialog(initial, this);
    // exec() runs the dialog modally and returns when it closes.
    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }
    const circus::EnumDef result = dialog.result();

    circus::Diagram settings = scene_->settings();
    auto sameName = [](const std::string& wanted) {
        return [wanted](const circus::EnumDef& e) { return e.name == wanted; };
    };
    // Refuse a rename onto another enum's name.
    if (result.name != name.toStdString() &&
        std::any_of(settings.enums.begin(), settings.enums.end(), sameName(result.name))) {
        QMessageBox::warning(this, tr("Edit Enum"),
                             tr("An enum named %1 already exists.").arg(toQ(result.name)));
        return {};
    }
    auto it = std::find_if(settings.enums.begin(), settings.enums.end(), sameName(name.toStdString()));
    if (it != settings.enums.end()) {
        *it = result;
    } else {
        settings.enums.push_back(result);
    }
    scene_->setSettings(settings);

    if (!name.isEmpty() && result.name != name.toStdString()) {
        renameEnumReferences(name.toStdString(), result.name);
    }
    return toQ(result.name);
}

QString InspectorPanel::editInterface(const QString& name)
{
    circus::InterfaceDef initial;
    const circus::InterfaceDef* existing =
        name.isEmpty() ? nullptr : scene_->settings().findInterface(name.toStdString());
    if (existing != nullptr) {
        initial = *existing;
    } else {
        // A typical valid/ready stream as a starting point.
        initial.name = "new_if";
        initial.clock = scene_->settings().clockName;
        initial.reset = scene_->settings().resetName;
        initial.signals = {{"valid", circus::PortDir::Output, 1, ""},
                           {"ready", circus::PortDir::Input, 1, ""},
                           {"data", circus::PortDir::Output, 8, ""}};
    }

    InterfaceEditorDialog dialog(initial, this);
    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }
    const circus::InterfaceDef result = dialog.result();

    circus::Diagram settings = scene_->settings();
    auto sameName = [](const std::string& wanted) {
        return [wanted](const circus::InterfaceDef& i) { return i.name == wanted; };
    };
    if (result.name != name.toStdString() &&
        std::any_of(settings.interfaces.begin(), settings.interfaces.end(), sameName(result.name))) {
        QMessageBox::warning(this, tr("Edit Interface"),
                             tr("An interface named %1 already exists.").arg(toQ(result.name)));
        return {};
    }
    auto it = std::find_if(settings.interfaces.begin(), settings.interfaces.end(),
                           sameName(name.toStdString()));
    if (it != settings.interfaces.end()) {
        *it = result;
    } else {
        settings.interfaces.push_back(result);
    }
    scene_->setSettings(settings);

    if (!name.isEmpty() && result.name != name.toStdString()) {
        renameInterfaceReferences(name.toStdString(), result.name);
    }
    return toQ(result.name);
}

void InspectorPanel::removeEnum(const QString& name)
{
    const std::string target = name.toStdString();
    int users = 0;
    for (const WireItem* wire : scene_->wireItems()) {
        users += wire->wire().enumType == target ? 1 : 0;
    }
    for (const BlockItem* block : scene_->blockItems()) {
        users += block->block().enumType == target ? 1 : 0;
    }
    const QString question =
        users > 0 ? tr("Remove enum %1? %2 wire(s) or pin(s) still use it and will show raw values.")
                        .arg(name)
                        .arg(users)
                  : tr("Remove enum %1?").arg(name);
    if (QMessageBox::question(this, tr("Remove Enum"), question) != QMessageBox::Yes) {
        return;
    }
    circus::Diagram settings = scene_->settings();
    std::erase_if(settings.enums, [&target](const circus::EnumDef& e) { return e.name == target; });
    scene_->setSettings(settings);
}

void InspectorPanel::removeInterface(const QString& name)
{
    const std::string target = name.toStdString();
    int users = 0;
    for (const WireItem* wire : scene_->wireItems()) {
        users += wire->wire().interfaceName == target ? 1 : 0;
    }
    const QString question =
        users > 0 ? tr("Remove interface %1? %2 wire(s) still use it.").arg(name).arg(users)
                  : tr("Remove interface %1?").arg(name);
    if (QMessageBox::question(this, tr("Remove Interface"), question) != QMessageBox::Yes) {
        return;
    }
    circus::Diagram settings = scene_->settings();
    std::erase_if(settings.interfaces,
                  [&target](const circus::InterfaceDef& i) { return i.name == target; });
    scene_->setSettings(settings);
}

void InspectorPanel::renameEnumReferences(const std::string& from, const std::string& to)
{
    // Copy the lists: updateWire/updateBlock do not change membership, but
    // iterating a copy keeps this obviously safe.
    const QList<WireItem*> wires = scene_->wireItems();
    for (WireItem* item : wires) {
        if (item->wire().enumType == from) {
            circus::DiagramWire wire = item->wire();
            wire.enumType = to;
            scene_->updateWire(wire);
        }
    }
    const QList<BlockItem*> blocks = scene_->blockItems();
    for (BlockItem* item : blocks) {
        if (item->block().enumType == from) {
            circus::DiagramBlock block = item->block();
            block.enumType = to;
            scene_->updateBlock(block);
        }
    }
}

void InspectorPanel::renameInterfaceReferences(const std::string& from, const std::string& to)
{
    const QList<WireItem*> wires = scene_->wireItems();
    for (WireItem* item : wires) {
        if (item->wire().interfaceName == from) {
            circus::DiagramWire wire = item->wire();
            wire.interfaceName = to;
            scene_->updateWire(wire);
        }
    }
}

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

void InspectorPanel::fillEnumCombo(QComboBox* combo, const std::string& current)
{
    combo->clear();
    combo->addItem(tr("(none)"), QString());
    for (const QString& name : scene_->availableEnumNames()) {
        combo->addItem(name, name);
    }
    // Keep the wire's own spelling selectable. A package-qualified name
    // such as "alu_pkg::alu_op_t" resolves to a listed enum; only a name no
    // enum matches is marked undefined.
    const QString wanted = toQ(current);
    int index = combo->findData(wanted);
    if (index < 0 && !wanted.isEmpty()) {
        const bool defined = scene_->findEnum(current) != nullptr;
        combo->addItem(defined ? wanted : tr("%1 (undefined)").arg(wanted), wanted);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(std::max(0, index));
}

void InspectorPanel::fillInterfaceCombo(QComboBox* combo, const std::string& current)
{
    combo->clear();
    combo->addItem(tr("(none)"), QString());
    for (const circus::InterfaceDef& iface : scene_->settings().interfaces) {
        combo->addItem(toQ(iface.name), toQ(iface.name));
    }
    const QString wanted = toQ(current);
    int index = combo->findData(wanted);
    if (index < 0 && !wanted.isEmpty()) {
        combo->addItem(tr("%1 (undefined)").arg(wanted), wanted);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(std::max(0, index));
}

BlockItem* InspectorPanel::currentBlock() const
{
    return currentId_.isEmpty() ? nullptr : scene_->findBlockItem(currentId_);
}

WireItem* InspectorPanel::currentWire() const
{
    return currentId_.isEmpty() ? nullptr : scene_->findWireItem(currentId_);
}

void InspectorPanel::focusPrimaryNameField()
{
    QLineEdit* target = nullptr;
    if (stack_->currentWidget() == modulePage_) {
        target = instanceEdit_;
    } else if (stack_->currentWidget() == pinPage_) {
        target = pinNameEdit_;
    } else if (stack_->currentWidget() == wirePage_) {
        target = signalEdit_;
    }
    if (target != nullptr) {
        target->setFocus();
        target->selectAll();
    }
}

bool InspectorPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == descriptionEdit_ && event->type() == QEvent::FocusOut) {
        applyModuleEdits();
    } else if ((watched == interfaceList_ || watched == enumList_) &&
               event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        auto* list = static_cast<QListWidget*>(watched);
        QListWidgetItem* item = list->currentItem();
        if (item != nullptr) {
            const QString name = item->data(Qt::UserRole).toString();
            if (!name.isEmpty()) {
                if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) {
                    if (watched == interfaceList_) removeInterface(name);
                    else removeEnum(name);
                    return true;
                }
                if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
                    if (watched == interfaceList_) editInterface(name);
                    else editEnum(name);
                    return true;
                }
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace circus::ui
