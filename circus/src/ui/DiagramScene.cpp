// =============================================================================
// DiagramScene.cpp - Canvas model, wire mode, live values and findings.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/DiagramScene.hpp"

#include "core/FsmGenerator.hpp"
#include "core/ValueFormatter.hpp"
#include "core/VcdWaveform.hpp"
#include "ui/Theme.hpp"

#include <QGraphicsLineItem>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <map>

namespace circus::ui {

namespace {

// Background grid spacing in scene units.
constexpr double kMinorGrid = 20.0;
constexpr double kMajorGrid = 100.0;

// Shown in place of a value the waveform does not have.
const QString kMissingValue = QStringLiteral("—"); // em dash

// One value read from the waveform, ready for display.
struct LiveReading {
    QString   text = kMissingValue;
    LiveState state = LiveState::Missing;
    QString   source; // Waveform signal, bit range and time (for tooltips)
    int       width = 0; // Actual bit width of the resolved waveform signal/slice
};

// True when a bit string contains unknown (x) or high-impedance (z) bits.
bool hasUnknownBits(const std::string& bits)
{
    return bits.find_first_of("xXzZ") != std::string::npos;
}

// "tb.dut.pc_stored [31:2] @ t=125" or "tb.dut.instr [31:20] @ t=125":
// names the exact waveform signal, its effective bit range, and the time.
QString describeSource(const circus::VcdSignal& signal,
                       const circus::VcdResolvedSignal& resolved,
                       uint64_t time)
{
    QString range;
    if (resolved.width > 1 || resolved.msb != resolved.lsb) {
        range = QStringLiteral(" [%1:%2]").arg(resolved.msb).arg(resolved.lsb);
    } else {
        range = QStringLiteral(" [%1]").arg(resolved.msb);
    }
    return QStringLiteral("%1%2 @ t=%3").arg(QString::fromStdString(signal.fullName), range).arg(time);
}

// True when `name` ends with a bracketed bit/index selector like "[31:20]" or
// "[2]". When a wire names an explicit slice/index that cannot be resolved, we
// must not silently fall back to an unsliced source/target port signal.
bool hasTrailingBracketSelector(const std::string& name)
{
    const std::size_t open = name.rfind('[');
    return open != std::string::npos && open > 0 && name.back() == ']';
}

// Returns the first candidate in `candidates` that resolves (whole signal or
// packed bit-slice) inside `scopePath`, or std::nullopt if none matches.
std::optional<circus::VcdResolvedSignal> findFirstSignal(
    const circus::VcdWaveform& waveform,
    const std::vector<std::string>& candidates,
    const std::string& scopePath)
{
    for (const std::string& name : candidates) {
        if (name.empty()) {
            continue;
        }
        if (auto resolved = waveform.resolveSignalInScope(name, scopePath)) {
            return resolved;
        }
    }
    return std::nullopt;
}

// Reads one signal (first matching candidate name) at `time` and formats it.
LiveReading readSignal(const circus::VcdWaveform& waveform, uint64_t time,
                       const std::vector<std::string>& candidates, const std::string& scopePath,
                       circus::ValueFormat format, const circus::EnumDef* enumDef)
{
    LiveReading reading;
    const auto resolved = findFirstSignal(waveform, candidates, scopePath);
    if (!resolved) {
        std::string tried;
        for (const std::string& name : candidates) {
            if (!name.empty()) {
                tried += (tried.empty() ? "" : ", ") +
                         (scopePath.empty() ? name : scopePath + "." + name);
            }
        }
        reading.source = QStringLiteral("Not in waveform at t=%1 (looked for: %2)")
                             .arg(time)
                             .arg(QString::fromStdString(tried.empty() ? "unnamed" : tried));
        return reading;
    }

    const circus::VcdSignal& signal =
        waveform.signals()[static_cast<size_t>(resolved->signalIndex)];
    reading.source = describeSource(signal, *resolved, time);
    reading.width = resolved->width;
    const std::optional<std::string> bits = waveform.valueAtTime(*resolved, time);
    if (!bits) {
        reading.source += QStringLiteral(" (no value yet)");
        return reading;
    }
    // Format with the resolved signal/slice width: that is the width of the real bits.
    reading.text = QString::fromStdString(circus::formatSignalValue(*bits, resolved->width, format, enumDef));
    reading.state = hasUnknownBits(*bits) ? LiveState::HasXZ : LiveState::Known;
    return reading;
}

// Hierarchical name of one wire end: "u_alu.op" on a module port, or the
// top-level port name on a pin.
std::string endpointSignalName(const BlockItem* block, const std::string& port)
{
    if (block == nullptr) {
        return {};
    }
    const circus::DiagramBlock& b = block->block();
    if (b.kind == circus::BlockKind::Module) {
        return port.empty() ? std::string() : b.instanceName + "." + port;
    }
    return b.instanceName;
}

void centerNewBlock(circus::DiagramBlock& block, const QPointF& center)
{
    const QPointF position = BlockItem::snappedPosition(center - QPointF(block.w / 2.0, block.h / 2.0));
    block.x = position.x();
    block.y = position.y();
}

} // namespace

DiagramScene::DiagramScene(QObject* parent) : QGraphicsScene(parent)
{
    // The canvas has no fixed size: it follows the diagram. `changed` fires
    // (once per event-loop turn) after any item is added, moved, resized or
    // removed, which covers every way the diagram can grow or shrink.
    refreshSceneRect();
    connect(this, &QGraphicsScene::changed, this, &DiagramScene::refreshSceneRect);

    // Spotlight connected wires whenever a block or wire is selected: keeps
    // large RTL datapaths (100+ wires) immediately legible while tracing a bug
    // down to one signal.
    connect(this, &QGraphicsScene::selectionChanged, this, [this]() {
        if (loading_) return;
        applyWireSpotlight();
    });
}

DiagramScene::~DiagramScene()
{
    // Suppress selectionChanged / changed handlers while ~QGraphicsScene()
    // deletes child items one by one, preventing dangling-pointer access in
    // applyWireSpotlight() or refreshSceneRect().
    loading_ = true;
    disconnect(this, nullptr, this, nullptr);
    blocks_.clear();
    wires_.clear();
}

// ============================================================================
// Load and save
// ============================================================================

void DiagramScene::loadDiagram(const circus::Diagram& diagram)
{
    loading_ = true;
    cancelPendingWire();

    // QGraphicsScene::clear() deletes every item it holds.
    blocks_.clear();
    wires_.clear();
    expandedGroups_.clear();
    clear();
    waveform_ = nullptr;

    settings_ = diagram;
    settings_.blocks.clear();
    settings_.wires.clear();

    for (circus::DiagramBlock block : diagram.blocks) {
        if (block.id.empty() || findBlockItem(QString::fromStdString(block.id)) != nullptr) {
            block.id = uniqueId("b_");
        }
        addBlockItem(block);
    }
    int skipped = 0;
    for (circus::DiagramWire wire : diagram.wires) {
        const QString id = QString::fromStdString(wire.id);
        if (wire.id.empty() || findBlockItem(id) != nullptr || findWireItem(id) != nullptr) {
            wire.id = uniqueId("w_");
        }
        if (addWireItem(wire) == nullptr) {
            ++skipped;
        }
    }
    loading_ = false;
    rebuildWireGrouping();
    // Callers fit the view right after loading, before `changed` is delivered.
    refreshSceneRect();

    if (skipped > 0) {
        Q_EMIT statusMessage(tr("%n wire(s) skipped: they name a block that does not exist.", "", skipped));
    }
    clearUndoHistory();
    Q_EMIT settingsChanged();
    Q_EMIT liveValuesChanged();
}

circus::Diagram DiagramScene::diagram() const
{
    circus::Diagram result = settings_;
    for (const BlockItem* block : blocks_) {
        result.blocks.push_back(block->block());
    }
    for (const WireItem* wire : wires_) {
        result.wires.push_back(wire->wire());
    }
    return result;
}

void DiagramScene::setSettings(const circus::Diagram& settings)
{
    pushUndoSnapshot();
    settings_ = settings;
    settings_.blocks.clear();
    settings_.wires.clear();
    refreshLiveValues();
    markModified();
    Q_EMIT settingsChanged();
}

// ============================================================================
// Lookup
// ============================================================================

BlockItem* DiagramScene::findBlockItem(const QString& id) const
{
    for (BlockItem* block : blocks_) {
        if (block->id() == id) {
            return block;
        }
    }
    return nullptr;
}

WireItem* DiagramScene::findWireItem(const QString& id) const
{
    for (WireItem* wire : wires_) {
        if (wire->id() == id) {
            return wire;
        }
    }
    return nullptr;
}

const circus::EnumDef* DiagramScene::findEnum(const std::string& name) const
{
    if (name.empty()) {
        return nullptr;
    }
    if (const circus::EnumDef* found = settings_.findEnum(name)) {
        return found;
    }
    for (const circus::EnumDef& e : rtlEnums_) {
        if (e.name == name || (!e.packageName.empty() && e.packageName + "::" + e.name == name)) {
            return &e;
        }
    }
    // "pkg::name" written on a wire, while the enum is stored without its
    // package: retry with the bare name.
    const size_t colons = name.rfind("::");
    if (colons != std::string::npos) {
        return findEnum(name.substr(colons + 2));
    }
    return nullptr;
}

QStringList DiagramScene::availableEnumNames() const
{
    QStringList names;
    for (const circus::EnumDef& e : settings_.enums) {
        names << QString::fromStdString(e.name);
    }
    for (const circus::EnumDef& e : rtlEnums_) {
        names << QString::fromStdString(e.name);
    }
    names.removeDuplicates();
    names.sort();
    return names;
}

void DiagramScene::setRtlEnums(const std::vector<circus::EnumDef>& enums)
{
    rtlEnums_ = enums;
    refreshLiveValues();
    Q_EMIT settingsChanged();
}

// ============================================================================
// Editing
// ============================================================================

BlockItem* DiagramScene::addBlockItem(const circus::DiagramBlock& block)
{
    auto* item = new BlockItem(block);
    // addItem() hands ownership to the scene: it deletes the item later.
    addItem(item);
    item->setFlag(QGraphicsItem::ItemIsMovable, !wireMode_ && !readOnly_);
    blocks_.append(item);

    // Signal-to-signal connection: forward the block's request unchanged.
    connect(item, &BlockItem::openSubdiagramRequested, this, &DiagramScene::openSubdiagramRequested);
    connect(item, &BlockItem::openSourceRequested, this, &DiagramScene::openSourceRequested);
    connect(item, &BlockItem::editFsmRequested, this, &DiagramScene::editFsmRequested);
    connect(item, &BlockItem::openTestbenchRequested, this, &DiagramScene::openTestbenchRequested);
    // Queued: the item must not be deleted inside its own context menu
    // handler, so the deletion runs after that handler returns.
    connect(
        item, &BlockItem::deleteRequested, this,
        [this](const QString& id) {
            if (readOnly_) return;
            if (BlockItem* target = findBlockItem(id)) {
                pushUndoSnapshot();
                removeBlockItem(target);
                rebuildWireGrouping();
                markModified();
            }
        },
        Qt::QueuedConnection);
    connect(item, &BlockItem::moved, this, [this]() {
        if (dragInProgress_) {
            dragMoved_ = true;
        }
        markModified();
    });
    return item;
}

WireItem* DiagramScene::addWireItem(const circus::DiagramWire& wire)
{
    BlockItem* source = findBlockItem(QString::fromStdString(wire.sourceBlockId));
    BlockItem* target = findBlockItem(QString::fromStdString(wire.targetBlockId));
    if (source == nullptr || target == nullptr) {
        return nullptr;
    }
    auto* item = new WireItem(wire, source, target);
    addItem(item);
    wires_.append(item);
    // The grouping pass lays out ports and routes wires after attachment.
    source->attachWire(item);
    if (target != source) {
        target->attachWire(item);
    }
    return item;
}

void DiagramScene::removeWireItem(WireItem* wire)
{
    BlockItem* source = wire->sourceBlock();
    BlockItem* target = wire->targetBlock();
    // A surviving bundle representative may still refer to this wire.
    for (WireItem* attached : source->wires()) {
        if (attached != wire && attached->groupMembers().contains(wire)) {
            attached->clearGroup();
        }
    }
    source->detachWire(wire);
    if (target != source) {
        target->detachWire(wire);
    }
    wires_.removeAll(wire);
    // Deleting a QGraphicsItem also removes it from its scene.
    delete wire;
}

void DiagramScene::removeBlockItem(BlockItem* block)
{
    if (pendingSource_ == block) {
        cancelPendingWire();
    }
    // Copy the list: removeWireItem() changes block->wires() as it goes.
    const QList<WireItem*> attached = block->wires();
    for (WireItem* wire : attached) {
        removeWireItem(wire);
    }
    blocks_.removeAll(block);
    delete block;
}

BlockItem* DiagramScene::addNewBlock(circus::BlockKind kind, const QPointF& scenePos)
{
    pushUndoSnapshot();
    circus::DiagramBlock block;
    block.id = uniqueId("b_");
    block.kind = kind;

    switch (kind) {
        case circus::BlockKind::Module: {
            // Find the first N whose instance name "u_blockN" is still free
            // (uniqueName() returns its argument unchanged when it is free).
            int n = 1;
            while (uniqueName("u_block" + std::to_string(n)) != "u_block" + std::to_string(n)) {
                ++n;
            }
            block.moduleName = "block" + std::to_string(n);
            block.instanceName = "u_block" + std::to_string(n);
            block.w = 180.0;
            block.h = 90.0;
            break;
        }
        case circus::BlockKind::InputPin:
            block.instanceName = uniqueName("data_in");
            block.w = 160.0;
            block.h = 46.0;
            break;
        case circus::BlockKind::OutputPin:
            block.instanceName = uniqueName("data_out");
            block.w = 160.0;
            block.h = 46.0;
            break;
    }
    centerNewBlock(block, scenePos);

    BlockItem* item = addBlockItem(block);
    clearSelection();
    item->setSelected(true);
    refreshLiveValues();
    markModified();
    return item;
}

BlockItem* DiagramScene::addNewRegisterBlock(const QPointF& scenePos)
{
    pushUndoSnapshot();
    circus::DiagramBlock block;
    block.id = uniqueId("proc_reg_");
    block.kind = circus::BlockKind::Module;
    block.moduleName = "always_ff";
    int n = 1;
    while (uniqueName("reg" + std::to_string(n)) != "reg" + std::to_string(n)) {
        ++n;
    }
    block.instanceName = "reg" + std::to_string(n);
    block.shape = circus::BlockShape::FlipFlop;
    block.w = 160.0;
    block.h = 90.0;
    centerNewBlock(block, scenePos);

    BlockItem* item = addBlockItem(block);
    clearSelection();
    item->setSelected(true);
    refreshLiveValues();
    markModified();
    return item;
}

BlockItem* DiagramScene::addNewCombBlock(const QPointF& scenePos)
{
    pushUndoSnapshot();
    circus::DiagramBlock block;
    block.id = uniqueId("proc_comb_");
    block.kind = circus::BlockKind::Module;
    block.moduleName = "always_comb";
    int n = 1;
    while (uniqueName("comb" + std::to_string(n)) != "comb" + std::to_string(n)) {
        ++n;
    }
    block.instanceName = "comb" + std::to_string(n);
    block.shape = circus::BlockShape::Rectangle;
    block.w = 160.0;
    block.h = 90.0;
    centerNewBlock(block, scenePos);

    BlockItem* item = addBlockItem(block);
    clearSelection();
    item->setSelected(true);
    refreshLiveValues();
    markModified();
    return item;
}

BlockItem* DiagramScene::addNewFsmBlock(const QPointF& scenePos)
{
    pushUndoSnapshot();
    circus::DiagramBlock block;
    block.id = uniqueId("b_fsm_");
    block.kind = circus::BlockKind::Module;
    int n = 1;
    while (uniqueName("u_fsm" + std::to_string(n)) != "u_fsm" + std::to_string(n)) {
        ++n;
    }
    block.moduleName = (n == 1) ? "fsm_ctrl" : ("fsm_ctrl_" + std::to_string(n));
    block.instanceName = "u_fsm" + std::to_string(n);
    block.shape = circus::BlockShape::Control;
    block.description = "Finite State Machine";
    block.w = 190.0;
    block.h = 96.0;
    centerNewBlock(block, scenePos);
    block.fsm = circus::makeDefaultFsmSpec();

    BlockItem* item = addBlockItem(block);
    clearSelection();
    item->setSelected(true);
    refreshLiveValues();
    markModified();
    return item;
}

WireItem* DiagramScene::connectBlocks(BlockItem* source, BlockItem* target)
{
    using circus::BlockKind;

    // Users often click an output pin first: swap so data flows correctly.
    if (source->block().kind == BlockKind::OutputPin || target->block().kind == BlockKind::InputPin) {
        std::swap(source, target);
    }
    if (source->block().kind == BlockKind::OutputPin) {
        Q_EMIT statusMessage(tr("An output pin can only receive a wire, not drive one."));
        return nullptr;
    }
    if (target->block().kind == BlockKind::InputPin) {
        Q_EMIT statusMessage(tr("An input pin can only drive a wire, not receive one."));
        return nullptr;
    }
    if (source == target && source->isPin()) {
        Q_EMIT statusMessage(tr("A pin cannot be wired to itself."));
        return nullptr;
    }

    circus::DiagramWire wire;
    wire.id = uniqueId("w_");
    wire.sourceBlockId = source->block().id;
    wire.targetBlockId = target->block().id;

    // Name the net after a pin when one end is a pin, so the net and the
    // top-level port agree. Otherwise pick a fresh "sig" name.
    const BlockItem* pin = nullptr;
    if (source->block().kind == BlockKind::InputPin) {
        pin = source;
    } else if (target->block().kind == BlockKind::OutputPin) {
        pin = target;
    }
    if (pin != nullptr) {
        wire.signalName = pin->block().instanceName;
        wire.width = pin->block().width;
        wire.enumType = pin->block().enumType;
    } else {
        wire.signalName = uniqueName("sig");
    }
    // Module ports default to the net name (".data(data)" style).
    if (!source->isPin()) {
        wire.sourcePort = wire.signalName;
    }
    if (!target->isPin()) {
        wire.targetPort = wire.signalName;
    }

    pushUndoSnapshot();
    WireItem* item = addWireItem(wire);
    if (item != nullptr) {
        rebuildWireGrouping();
        clearSelection();
        // If this new wire grouped into a collapsed bundle, select the visible
        // bundle representative (or expand it so the user can edit it).
        if (!item->isVisible()) {
            setGroupExpanded(pairKeyFor(item), true);
        }
        item->setSelected(true);
        refreshLiveValues();
        markModified();
        Q_EMIT statusMessage(tr("Connected %1 -> %2. Click another source block, or press Esc.")
                               .arg(QString::fromStdString(source->block().instanceName),
                                    QString::fromStdString(target->block().instanceName)));
    }
    return item;
}

void DiagramScene::updateBlock(const circus::DiagramBlock& block)
{
    BlockItem* item = findBlockItem(QString::fromStdString(block.id));
    if (item == nullptr) {
        return;
    }
    pushUndoSnapshot();
    const bool shapeChanged = item->block().shape != block.shape;
    item->setBlock(block);
    // Wire labels and tooltips mention block names: refresh them too.
    for (WireItem* wire : item->wires()) {
        wire->setWire(wire->wire());
    }
    if (shapeChanged) {
        rebuildWireGrouping();
    }
    refreshLiveValues();
    markModified();
}

void DiagramScene::updateBlockFsmSilent(const QString& blockId, const circus::FsmSpec& fsm)
{
    BlockItem* item = findBlockItem(blockId);
    if (item == nullptr) {
        return;
    }
    circus::DiagramBlock updated = item->block();
    updated.fsm = fsm;
    item->setBlock(updated);
    markModified();
}

void DiagramScene::updateWire(const circus::DiagramWire& wire)
{
    WireItem* item = findWireItem(QString::fromStdString(wire.id));
    if (item == nullptr) {
        return;
    }
    pushUndoSnapshot();
    const bool pinChanged = (item->wire().pinned != wire.pinned);
    item->setWire(wire);
    if (pinChanged) {
        rebuildWireGrouping();
    } else {
        // Port names may have changed: re-lay out the dots on both ends.
        item->sourceBlock()->refreshPorts();
        item->targetBlock()->refreshPorts();
    }
    refreshLiveValues();
    markModified();
}

void DiagramScene::deleteSelection()
{
    if (readOnly_) {
        return;
    }
    QList<BlockItem*> blocksToDelete;
    QList<WireItem*> wiresToDelete;

    // qgraphicsitem_cast checks the item's type() and returns nullptr when
    // it is not the requested class.
    for (QGraphicsItem* item : selectedItems()) {
        if (auto* block = qgraphicsitem_cast<BlockItem*>(item)) {
            blocksToDelete.append(block);
        } else if (auto* wire = qgraphicsitem_cast<WireItem*>(item)) {
            wiresToDelete.append(wire);
        }
    }
    if (blocksToDelete.isEmpty() && wiresToDelete.isEmpty()) {
        return;
    }

    pushUndoSnapshot();
    const qsizetype wireCount = wires_.size();
    // Delete wires first; removeBlockItem() handles wires of deleted blocks.
    for (WireItem* wire : wiresToDelete) {
        removeWireItem(wire);
    }
    for (BlockItem* block : blocksToDelete) {
        removeBlockItem(block);
    }
    rebuildWireGrouping();
    Q_EMIT statusMessage(tr("Deleted %1 block(s) and %2 wire(s).")
                           .arg(blocksToDelete.size())
                           .arg(wireCount - wires_.size()));
    markModified();
}

void DiagramScene::deleteWire(QString id)
{
    WireItem* wire = findWireItem(id);
    if (readOnly_ || wire == nullptr) {
        return;
    }
    const QString name = QString::fromStdString(wire->wire().signalName);
    pushUndoSnapshot();
    removeWireItem(wire);
    rebuildWireGrouping();
    markModified();
    Q_EMIT statusMessage(tr("Deleted wire %1.").arg(name.isEmpty() ? id : name));
}

// ============================================================================
// Undo / Redo
// ============================================================================

void DiagramScene::clearUndoHistory()
{
    const bool hadHistory = !undoStack_.empty() || !redoStack_.empty();
    undoStack_.clear();
    redoStack_.clear();
    dragInProgress_ = false;
    dragMoved_ = false;
    if (hadHistory) {
        Q_EMIT undoRedoChanged();
    }
}

void DiagramScene::pushUndoSnapshot()
{
    if (loading_ || restoringHistory_) {
        return;
    }
    undoStack_.push_back(diagram());
    if (undoStack_.size() > kMaxUndoDepth) {
        undoStack_.erase(undoStack_.begin());
    }
    redoStack_.clear();
    Q_EMIT undoRedoChanged();
}

void DiagramScene::restoreSnapshot(const circus::Diagram& snapshot)
{
    const circus::VcdWaveform* savedWaveform = waveform_;
    const uint64_t savedTime = liveTime_;
    const QSet<QString> savedExpanded = expandedGroups_;

    restoringHistory_ = true;
    loading_ = true;
    cancelPendingWire();

    blocks_.clear();
    wires_.clear();
    clear();

    settings_ = snapshot;
    settings_.blocks.clear();
    settings_.wires.clear();

    for (const circus::DiagramBlock& block : snapshot.blocks) {
        addBlockItem(block);
    }
    for (const circus::DiagramWire& wire : snapshot.wires) {
        addWireItem(wire);
    }

    waveform_ = savedWaveform;
    liveTime_ = savedTime;
    expandedGroups_ = savedExpanded;

    loading_ = false;
    restoringHistory_ = false;

    rebuildWireGrouping();
    refreshSceneRect();
    if (waveform_ != nullptr) {
        refreshLiveValues();
    } else {
        Q_EMIT liveValuesChanged();
    }
    Q_EMIT settingsChanged();
}

bool DiagramScene::undo()
{
    if (undoStack_.empty()) {
        return false;
    }
    redoStack_.push_back(diagram());
    if (redoStack_.size() > kMaxUndoDepth) {
        redoStack_.erase(redoStack_.begin());
    }
    circus::Diagram target = std::move(undoStack_.back());
    undoStack_.pop_back();

    restoreSnapshot(target);
    Q_EMIT undoRedoChanged();
    Q_EMIT diagramModified();
    return true;
}

bool DiagramScene::redo()
{
    if (redoStack_.empty()) {
        return false;
    }
    undoStack_.push_back(diagram());
    if (undoStack_.size() > kMaxUndoDepth) {
        undoStack_.erase(undoStack_.begin());
    }
    circus::Diagram target = std::move(redoStack_.back());
    redoStack_.pop_back();

    restoreSnapshot(target);
    Q_EMIT undoRedoChanged();
    Q_EMIT diagramModified();
    return true;
}

void DiagramScene::setWireMode(bool enabled)
{
    if (readOnly_) {
        enabled = false;
    }
    if (wireMode_ == enabled) {
        return;
    }
    wireMode_ = enabled;
    cancelPendingWire();
    // While wiring, clicks pick blocks instead of dragging them.
    for (BlockItem* block : blocks_) {
        block->setFlag(QGraphicsItem::ItemIsMovable, !enabled && !readOnly_);
    }
    Q_EMIT wireModeChanged(enabled);
    Q_EMIT statusMessage(enabled ? tr("Wire mode: click the block the wire starts from (Esc to stop).")
                               : tr("Wire mode off."));
}

void DiagramScene::setReadOnly(bool readOnly)
{
    if (readOnly_ == readOnly) {
        return;
    }
    readOnly_ = readOnly;
    if (readOnly_ && wireMode_) {
        setWireMode(false);
    }
    for (BlockItem* block : blocks_) {
        block->setFlag(QGraphicsItem::ItemIsMovable, !wireMode_ && !readOnly_);
    }
}

QGraphicsItem* DiagramScene::selectElement(const QString& id)
{
    QGraphicsItem* item = findBlockItem(id);
    if (item == nullptr) {
        WireItem* wire = findWireItem(id);
        if (wire != nullptr && !wire->isVisible()) {
            // If selecting a hidden wire inside a collapsed bundle, select the
            // visible bundle representative instead so it highlights cleanly.
            for (WireItem* sibling : groupWiresFor(wire)) {
                if (sibling->isVisible() && sibling->isGrouped()) {
                    wire = sibling;
                    break;
                }
            }
        }
        item = wire;
    }
    clearSelection();
    if (item != nullptr) {
        item->setSelected(true);
    }
    return item;
}

// ============================================================================
// Signal grouping & external pinning
// ============================================================================

QString DiagramScene::pairKeyFor(const WireItem* wire)
{
    if (wire == nullptr || wire->sourceBlock() == nullptr || wire->targetBlock() == nullptr) {
        return {};
    }
    // Canonical undirected pair key: guarantees strictly ONE collapsed wire
    // between any two submodules even when signals flow in both directions.
    QString first = wire->sourceBlock()->id();
    QString second = wire->targetBlock()->id();
    if (first > second) {
        first.swap(second);
    }
    // Length prefix keeps arbitrary file-supplied IDs unambiguous.
    return QString::number(first.size()) + QLatin1Char(':') + first + second;
}

QList<WireItem*> DiagramScene::groupWiresFor(const WireItem* wire) const
{
    const QString key = pairKeyFor(wire);
    QList<WireItem*> result;
    if (key.isEmpty()) {
        return result;
    }
    for (WireItem* candidate : wires_) {
        if (pairKeyFor(candidate) == key) {
            result.append(candidate);
        }
    }
    return result;
}

bool DiagramScene::isGroupExpanded(const QString& pairKey) const
{
    return expandedGroups_.contains(pairKey);
}

void DiagramScene::setGroupExpanded(const QString& pairKey, bool expanded)
{
    if (pairKey.isEmpty()) {
        return;
    }
    if (expanded) {
        expandedGroups_.insert(pairKey);
    } else {
        expandedGroups_.remove(pairKey);
    }
    rebuildWireGrouping();
    // Re-trigger selection spotlight & Inspector refresh for whichever wire is visible.
    const auto visible = std::find_if(wires_.cbegin(), wires_.cend(), [&pairKey](WireItem* wire) {
        return wire->isVisible() && !wire->wire().pinned && pairKeyFor(wire) == pairKey;
    });
    if (visible != wires_.cend()) {
        selectElement((*visible)->id());
    }
    Q_EMIT statusMessage(expanded ? tr("Expanded grouped connection on canvas.")
                                  : tr("Collapsed connection into a single wire."));
}

bool DiagramScene::toggleGroupExpandedForWire(WireItem* wire)
{
    const QList<WireItem*> group = groupWiresFor(wire);
    if (group.size() <= 1) {
        return false;
    }
    const QString key = pairKeyFor(wire);
    setGroupExpanded(key, !isGroupExpanded(key));
    return true;
}

void DiagramScene::setWirePinned(const QString& wireId, bool pinned)
{
    WireItem* item = findWireItem(wireId);
    if (readOnly_ || item == nullptr) {
        return;
    }
    circus::DiagramWire w = item->wire();
    if (w.pinned == pinned) {
        return;
    }
    const bool wasSelected = item->isSelected();
    pushUndoSnapshot();
    w.pinned = pinned;
    item->setWire(w);
    rebuildWireGrouping();
    if (pinned || wasSelected) {
        selectElement(wireId);
    }
    markModified();
    Q_EMIT statusMessage(pinned ? tr("Pinned %1 externally on canvas.").arg(QString::fromStdString(w.signalName))
                                : tr("Unpinned %1 back into its grouped connection.").arg(QString::fromStdString(w.signalName)));
}

void DiagramScene::rebuildWireGrouping()
{
    // Partition all wires by their undirected {blockA, blockB} pair so there is
    // strictly at most ONE collapsed wire between any two submodules until the
    // user clicks it to expand or extract/pin a specific signal.
    std::map<QString, QList<WireItem*>> byPair;
    for (WireItem* wire : wires_) {
        byPair[pairKeyFor(wire)].append(wire);
    }

    for (const auto& [pairKey, group] : byPair) {
        const bool expanded = expandedGroups_.contains(pairKey);
        const bool touchesPin = !group.isEmpty() &&
                                ((group.first()->sourceBlock() != nullptr &&
                                  group.first()->sourceBlock()->isPin()) ||
                                 (group.first()->targetBlock() != nullptr &&
                                  group.first()->targetBlock()->isPin()));
        if (expanded) {
            for (WireItem* wire : group) {
                wire->clearGroup();
                wire->setCollapsed(false);
                wire->setVisible(true);
            }
            continue;
        }

        // Default collapsed mode: pinned (extracted) signals stand out on their
        // own wire with full signal + live value labels; all remaining unpinned
        // signals collapse into strictly ONE clean wire.
        QList<WireItem*> unpinned;
        for (WireItem* wire : group) {
            if (wire->wire().pinned) {
                wire->clearGroup();
                wire->setCollapsed(false);
                wire->setVisible(true);
            } else {
                unpinned.append(wire);
            }
        }

        if (unpinned.size() == 1) {
            WireItem* only = unpinned.first();
            only->clearGroup();
            only->setCollapsed(!touchesPin);
            only->setVisible(true);
        } else if (unpinned.size() > 1) {
            // Check whether signals flow in both directions between the two
            // blocks, and prefer a forward-going (left-to-right) wire as the
            // visible representative so bidirectional buses route cleanly
            // forward instead of looping underneath.
            const QString firstSrc = unpinned.first()->sourceBlock()->id();
            bool bidirectional = false;
            WireItem* rep = unpinned.first();
            for (WireItem* w : unpinned) {
                if (w->sourceBlock()->id() != firstSrc) {
                    bidirectional = true;
                }
                if (w->sourceBlock()->x() <= w->targetBlock()->x() &&
                    rep->sourceBlock()->x() > rep->targetBlock()->x()) {
                    rep = w;
                }
            }
            rep->setVisible(true);
            rep->setGroupMembers(unpinned, bidirectional);
            rep->setCollapsed(!touchesPin);
            for (WireItem* w : unpinned) {
                if (w == rep) continue;
                w->clearGroup();
                w->setCollapsed(false);
                w->setSelected(false);
                w->setVisible(false);
            }
        }
    }

    // Classify visible unpinned submodule-to-submodule wires into primary
    // adjacent-stage datapath wires vs. Top/Bottom Shared Perimeter Bus Rails
    // (long multi-column jumps and backward feedback arcs). All bus wires
    // leaving the same source block on the same rail side share ONE horizontal
    // track with T-junction dots (like the Control bus in textbook schematics).
    double minBlockY = std::numeric_limits<double>::max();
    double maxBlockY = std::numeric_limits<double>::lowest();
    for (const BlockItem* block : blocks_) {
        const QRectF r = block->sceneBoundingRect();
        minBlockY = std::min(minBlockY, r.top());
        maxBlockY = std::max(maxBlockY, r.bottom());
    }
    const double midY = (minBlockY < maxBlockY) ? (minBlockY + maxBlockY) * 0.5 : 0.0;

    struct BusEntry {
        WireItem* wire;
        QString   sourceId;
        bool      isTop;
    };
    QList<BusEntry> busEntries;
    std::map<std::pair<QString, bool>, int> trunkCounts;
    for (WireItem* w : wires_) {
        if (!w->isVisible() || w->sourceBlock() == nullptr || w->targetBlock() == nullptr) {
            w->setBusRail(false, 0.0, true, false);
            continue;
        }
        const bool touchesPin = w->sourceBlock()->isPin() || w->targetBlock()->isPin();
        if (touchesPin || w->wire().pinned) {
            w->setBusRail(false, 0.0, true, false);
            continue;
        }
        const double srcX = w->sourceBlock()->sceneBoundingRect().center().x();
        const double dstX = w->targetBlock()->sceneBoundingRect().center().x();
        const bool longSpan = std::abs(dstX - srcX) > 580.0;
        const bool backward = dstX < srcX - 40.0;
        if (longSpan || backward) {
            const double avgY = (w->sourceBlock()->sceneBoundingRect().center().y() +
                                 w->targetBlock()->sceneBoundingRect().center().y()) *
                                0.5;
            const bool isControl = w->sourceBlock()->block().shape == circus::BlockShape::Control;
            const bool isTop = isControl || avgY < midY;
            const QString srcId = w->sourceBlock()->id();
            busEntries.append({w, srcId, isTop});
            ++trunkCounts[{srcId, isTop}];
        } else {
            w->setBusRail(false, 0.0, true, false);
        }
    }

    // First mark which wires are bus rails so blocks can compute their compact
    // iconic heights (excluding bus-rail wires from the left/right port list).
    for (const BusEntry& entry : busEntries) {
        const bool sharedTrunk = trunkCounts[{entry.sourceId, entry.isTop}] > 1;
        entry.wire->setBusRail(true, 0.0, entry.isTop, sharedTrunk);
    }
    for (BlockItem* block : blocks_) {
        block->refreshPorts(false);
    }

    // Re-measure vertical bounds on the compact block heights so the shared
    // top/bottom perimeter rails hug the schematic tightly.
    minBlockY = std::numeric_limits<double>::max();
    maxBlockY = std::numeric_limits<double>::lowest();
    for (const BlockItem* block : blocks_) {
        const QRectF r = block->sceneBoundingRect();
        minBlockY = std::min(minBlockY, r.top());
        maxBlockY = std::max(maxBlockY, r.bottom());
    }

    // Assign one shared horizontal railY track per (sourceBlock, top/bottom).
    std::map<QString, double> topRailBySource;
    std::map<QString, double> botRailBySource;
    int topTrack = 0;
    int botTrack = 0;
    for (const BusEntry& entry : busEntries) {
        double railY = 0.0;
        if (entry.isTop) {
            auto it = topRailBySource.find(entry.sourceId);
            if (it == topRailBySource.end()) {
                railY = minBlockY - 28.0 - static_cast<double>(topTrack) * 14.0;
                topRailBySource[entry.sourceId] = railY;
                ++topTrack;
            } else {
                railY = it->second;
            }
        } else {
            auto it = botRailBySource.find(entry.sourceId);
            if (it == botRailBySource.end()) {
                railY = maxBlockY + 28.0 + static_cast<double>(botTrack) * 14.0;
                botRailBySource[entry.sourceId] = railY;
                ++botTrack;
            } else {
                railY = it->second;
            }
        }
        const bool sharedTrunk = trunkCounts[{entry.sourceId, entry.isTop}] > 1;
        entry.wire->setShowBusAtRest(showAllBusWires_);
        entry.wire->setBusRail(true, railY, entry.isTop, sharedTrunk);
    }
    // Re-route all visible wires now that every block has its final compact height.
    for (WireItem* w : wires_) {
        if (w->isVisible()) {
            w->updatePath();
        }
    }
    applyWireSpotlight();
}

BlockItem* DiagramScene::blockAt(const QPointF& scenePos) const
{
    // items() returns everything under the point, topmost first. Skip the
    // rubber-band line and wires; take the first block.
    for (QGraphicsItem* item : items(scenePos)) {
        if (auto* block = qgraphicsitem_cast<BlockItem*>(item)) {
            return block;
        }
    }
    return nullptr;
}

void DiagramScene::cancelPendingWire()
{
    pendingSource_ = nullptr;
    if (rubberBand_ != nullptr) {
        delete rubberBand_;
        rubberBand_ = nullptr;
    }
}

std::string DiagramScene::uniqueId(const std::string& prefix) const
{
    for (int n = static_cast<int>(blocks_.size() + wires_.size()) + 1;; ++n) {
        const std::string id = prefix + std::to_string(n);
        const QString qid = QString::fromStdString(id);
        if (findBlockItem(qid) == nullptr && findWireItem(qid) == nullptr) {
            return id;
        }
    }
}

std::string DiagramScene::uniqueName(const std::string& base) const
{
    // Instance names, pin names and net names share one namespace in the
    // top module, so check all of them.
    auto taken = [this](const std::string& name) {
        for (const BlockItem* block : blocks_) {
            if (block->block().instanceName == name) {
                return true;
            }
        }
        for (const WireItem* wire : wires_) {
            if (wire->wire().signalName == name) {
                return true;
            }
        }
        return false;
    };
    if (!taken(base)) {
        return base;
    }
    for (int n = 2;; ++n) {
        const std::string candidate = base + "_" + std::to_string(n);
        if (!taken(candidate)) {
            return candidate;
        }
    }
}

void DiagramScene::refreshSceneRect()
{
    // itemsBoundingRect() is the smallest rectangle around every block and
    // wire (empty for an empty canvas, which leaves the margin around 0,0).
    // setSceneRect() does nothing when the rectangle did not change.
    setSceneRect(itemsBoundingRect().adjusted(-kCanvasMargin, -kCanvasMargin,
                                              kCanvasMargin, kCanvasMargin));
}

void DiagramScene::markModified()
{
    if (!loading_) {
        Q_EMIT diagramModified();
    }
}

// ============================================================================
// Simulation values and findings
// ============================================================================

void DiagramScene::setWaveformScopePath(const std::string& scopePath)
{
    if (waveformScopePath_ == scopePath) {
        return;
    }
    waveformScopePath_ = scopePath;
    if (waveform_ != nullptr) {
        refreshLiveValues();
    }
}

void DiagramScene::updateLiveValues(const circus::VcdWaveform& waveform, uint64_t time)
{
    waveform_ = &waveform;
    liveTime_ = time;
    refreshLiveValues();
}

void DiagramScene::refreshLiveValues()
{
    if (waveform_ == nullptr) {
        return;
    }
    const circus::VcdWaveform& waveform = *waveform_;
    const uint64_t time = liveTime_;

    // ---- Wires ----
    for (WireItem* item : wires_) {
        const circus::DiagramWire& wire = item->wire();
        // Names to try, most specific first: the net, then each port.
        // If `signalName` explicitly selects a bit-slice or index (e.g.
        // "instr[31:20]"), never fall back to an unsliced source/target port
        // signal that would silently display the wrong bits.
        std::vector<std::string> names = {wire.signalName};
        if (!hasTrailingBracketSelector(wire.signalName)) {
            names.push_back(endpointSignalName(item->sourceBlock(), wire.sourcePort));
            names.push_back(endpointSignalName(item->targetBlock(), wire.targetPort));
        }

        const auto* iface = wire.kind == circus::WireKind::Interface
            ? settings_.findInterface(wire.interfaceName) : nullptr;
        LiveReading reading;
        if (wire.kind == circus::WireKind::Interface && iface != nullptr && !iface->signals.empty()) {
            // Interface bundle: read each member ("valid=1 ready=0 data=0x2A").
            QStringList parts;
            QStringList sources;
            bool anyFound = false;
            bool anyUnknown = false;
            for (const circus::InterfaceSignal& member : iface->signals) {
                std::vector<std::string> memberNames;
                for (const std::string& prefix : names) {
                    if (!prefix.empty()) {
                        memberNames.push_back(prefix + "." + member.name);
                    }
                }
                const LiveReading part = readSignal(waveform, time, memberNames, waveformScopePath_,
                                                    wire.displayFormat, findEnum(member.enumType));
                parts << QString::fromStdString(member.name) + QLatin1Char('=') + part.text;
                sources << QStringLiteral("%1: %2").arg(
                    QString::fromStdString(member.name), part.source);
                anyFound = anyFound || part.state != LiveState::Missing;
                anyUnknown = anyUnknown || part.state == LiveState::HasXZ;
            }
            reading.text = parts.join(QLatin1Char(' '));
            reading.state = !anyFound ? LiveState::Missing
                                      : (anyUnknown ? LiveState::HasXZ : LiveState::Known);
            reading.source = sources.join(QLatin1Char('\n'));
        } else if (wire.kind == circus::WireKind::Interface) {
            const QString interfaceName = QString::fromStdString(wire.interfaceName);
            reading.source = iface == nullptr
                ? tr("No definition for interface %1 at t=%2.")
                      .arg(interfaceName.isEmpty() ? tr("(unnamed)") : interfaceName).arg(time)
                : tr("Interface %1 has no members to read at t=%2.").arg(interfaceName).arg(time);
        } else {
            reading = readSignal(waveform, time, names, waveformScopePath_, wire.displayFormat,
                                 findEnum(wire.enumType));
        }
        item->setLiveValue(reading.text, reading.state, reading.source, reading.width);
    }

    // Refresh compact live summaries on collapsed multi-signal bundle wires.
    for (WireItem* item : wires_) {
        if (item->isGrouped()) {
            item->refreshGroupSummary();
        }
    }

    // ---- Pins: the top-level port of the same name ----
    for (BlockItem* block : blocks_) {
        if (!block->isPin()) {
            continue;
        }
        const circus::DiagramBlock& data = block->block();
        const LiveReading reading = readSignal(waveform, time, {data.instanceName},
                                               waveformScopePath_, block->displayFormat(),
                                               findEnum(data.enumType));
        block->setLiveValue(reading.text, reading.state, reading.source, reading.width);
    }

    Q_EMIT liveValuesChanged();
}

void DiagramScene::clearLiveValues()
{
    waveform_ = nullptr;
    for (WireItem* wire : wires_) {
        wire->clearLiveValue();
    }
    for (WireItem* wire : wires_) {
        if (wire->isGrouped()) {
            wire->refreshGroupSummary();
        }
    }
    for (BlockItem* block : blocks_) {
        block->clearLiveValue();
    }
    Q_EMIT liveValuesChanged();
}

void DiagramScene::setFindings(const std::vector<circus::Finding>& findings)
{
    std::map<std::string, QStringList> messagesById;
    for (const circus::Finding& finding : findings) {
        if (!finding.elementId.empty()) {
            messagesById[finding.elementId] << QString::fromStdString(finding.message);
        }
    }
    auto applyFinding = [&messagesById](auto* item, const std::string& id) {
        const auto message = messagesById.find(id);
        if (message != messagesById.end()) {
            item->setFlagged(true, message->second.join(QLatin1Char('\n')));
        } else {
            item->setFlagged(false);
        }
    };
    for (BlockItem* block : blocks_) {
        applyFinding(block, block->block().id);
    }
    for (WireItem* wire : wires_) {
        applyFinding(wire, wire->wire().id);
    }
    for (WireItem* wire : wires_) {
        if (wire->isGrouped()) {
            wire->refreshGroupSummary();
        }
    }
    for (BlockItem* block : blocks_) {
        block->update(); // Finding highlights can reveal hidden bus rails.
    }
}

void DiagramScene::clearFindings()
{
    setFindings({});
}

// ============================================================================
// Background and input events
// ============================================================================

void DiagramScene::setShowGrid(bool enabled)
{
    if (showGrid_ == enabled) {
        return;
    }
    showGrid_ = enabled;
    invalidate(sceneRect(), QGraphicsScene::BackgroundLayer);
}

void DiagramScene::setSpotlightWires(bool enabled)
{
    if (spotlightWires_ == enabled) {
        return;
    }
    spotlightWires_ = enabled;
    applyWireSpotlight();
}

void DiagramScene::setShowAllBusWires(bool enabled)
{
    if (showAllBusWires_ == enabled) {
        return;
    }
    showAllBusWires_ = enabled;
    for (WireItem* w : wires_) {
        w->setShowBusAtRest(enabled);
    }
    for (BlockItem* b : blocks_) {
        b->update();
    }
}

void DiagramScene::applyWireSpotlight()
{
    const QList<QGraphicsItem*> sel = selectedItems();
    if (!spotlightWires_ || sel.isEmpty()) {
        for (WireItem* w : wires_) {
            w->setSpotlighted(false);
            w->setOpacity(1.0);
            w->setZValue(w->isBusRail() ? -0.5 : 0.0);
        }
        for (BlockItem* b : blocks_) {
            b->update();
        }
        return;
    }
    const QSet<QGraphicsItem*> selected(sel.cbegin(), sel.cend());
    for (WireItem* w : wires_) {
        const bool focus = selected.contains(w) || selected.contains(w->sourceBlock()) ||
                           selected.contains(w->targetBlock());
        w->setSpotlighted(focus);
        w->setOpacity(focus ? 1.0 : 0.12);
        w->setZValue(focus ? 5.0 : -1.0);
    }
    for (BlockItem* b : blocks_) {
        b->update();
    }
}

void DiagramScene::drawBackground(QPainter* painter, const QRectF& rect)
{
    // `rect` is the exposed area in scene coordinates. Fill it, then draw
    // only the grid that falls inside it.
    painter->fillRect(rect, colors::canvas());
    if (!showGrid_) {
        return;
    }

    // The painter's transform includes the view zoom: m11() is the scale.
    const double zoom = painter->worldTransform().m11();

    // Major grid lines every 100 units, hidden when zoomed far out.
    if (kMajorGrid * zoom >= 16.0) {
        QPen linePen(colors::gridMajor(), 1.0);
        linePen.setCosmetic(true); // 1 screen pixel wide at any zoom
        painter->setPen(linePen);
        const double left = std::floor(rect.left() / kMajorGrid) * kMajorGrid;
        const double top = std::floor(rect.top() / kMajorGrid) * kMajorGrid;
        for (double x = left; x <= rect.right(); x += kMajorGrid) {
            painter->drawLine(QPointF(x, rect.top()), QPointF(x, rect.bottom()));
        }
        for (double y = top; y <= rect.bottom(); y += kMajorGrid) {
            painter->drawLine(QPointF(rect.left(), y), QPointF(rect.right(), y));
        }
    }

    // Minor dots every 20 units, hidden when they would crowd together.
    if (kMinorGrid * zoom >= 8.0) {
        QPen dotPen(colors::gridDot(), 2.0);
        dotPen.setCosmetic(true);
        dotPen.setCapStyle(Qt::RoundCap);
        painter->setPen(dotPen);
        QVector<QPointF> dots;
        const double left = std::floor(rect.left() / kMinorGrid) * kMinorGrid;
        const double top = std::floor(rect.top() / kMinorGrid) * kMinorGrid;
        for (double x = left; x <= rect.right(); x += kMinorGrid) {
            for (double y = top; y <= rect.bottom(); y += kMinorGrid) {
                dots.append(QPointF(x, y));
            }
        }
        painter->drawPoints(dots.constData(), static_cast<int>(dots.size()));
    }
}

void DiagramScene::mousePressEvent(QGraphicsSceneMouseEvent* event)
{
    if (!wireMode_) {
        if (event->button() == Qt::LeftButton && !readOnly_ &&
            blockAt(event->scenePos()) != nullptr) {
            dragStartSnapshot_ = diagram();
            dragInProgress_ = true;
            dragMoved_ = false;
        }
        // Normal mode: the base class does selection and dragging.
        QGraphicsScene::mousePressEvent(event);
        return;
    }

    if (event->button() == Qt::RightButton) {
        cancelPendingWire();
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QGraphicsScene::mousePressEvent(event);
        return;
    }

    // Accepting the event stops the view from starting a rubber-band
    // selection behind our back.
    event->accept();
    BlockItem* hit = blockAt(event->scenePos());

    if (pendingSource_ == nullptr) {
        // First click: remember the source and start the preview line.
        if (hit == nullptr) {
            Q_EMIT statusMessage(tr("Wire mode: click the block the wire starts from."));
            return;
        }
        pendingSource_ = hit;
        const QPointF start = hit->sceneBoundingRect().center();
        rubberBand_ = addLine(QLineF(start, event->scenePos()));
        QPen pen(colors::accent(), 1.5, Qt::DashLine);
        pen.setCosmetic(true);
        rubberBand_->setPen(pen);
        rubberBand_->setZValue(10.0); // Above blocks and wires
        Q_EMIT statusMessage(tr("Wire from %1: click the target block (Esc cancels).")
                               .arg(QString::fromStdString(hit->block().instanceName)));
        return;
    }

    // Second click: connect, or cancel when clicking empty canvas.
    BlockItem* source = pendingSource_;
    cancelPendingWire();
    if (hit == nullptr) {
        Q_EMIT statusMessage(tr("Wire cancelled."));
        return;
    }
    connectBlocks(source, hit);
}

void DiagramScene::mouseMoveEvent(QGraphicsSceneMouseEvent* event)
{
    // Stretch the preview line to the mouse while a wire is pending.
    if (rubberBand_ != nullptr) {
        QLineF line = rubberBand_->line();
        line.setP2(event->scenePos());
        rubberBand_->setLine(line);
    }
    QGraphicsScene::mouseMoveEvent(event);
}

void DiagramScene::mouseReleaseEvent(QGraphicsSceneMouseEvent* event)
{
    QGraphicsScene::mouseReleaseEvent(event);
    if (dragInProgress_ && event->button() == Qt::LeftButton) {
        dragInProgress_ = false;
        if (dragMoved_) {
            dragMoved_ = false;
            rebuildWireGrouping();
            if (!loading_ && !restoringHistory_) {
                undoStack_.push_back(std::move(dragStartSnapshot_));
                if (undoStack_.size() > kMaxUndoDepth) {
                    undoStack_.erase(undoStack_.begin());
                }
                redoStack_.clear();
                Q_EMIT undoRedoChanged();
            }
        }
        dragStartSnapshot_ = {};
    }
}

void DiagramScene::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event)
{
    if (!readOnly_ && !wireMode_ && event->button() == Qt::LeftButton &&
        items(event->scenePos()).isEmpty()) {
        Q_EMIT canvasContextMenuRequested(event->scenePos(), event->screenPos());
        event->accept();
        return;
    }
    QGraphicsScene::mouseDoubleClickEvent(event);
}

void DiagramScene::contextMenuEvent(QGraphicsSceneContextMenuEvent* event)
{
    if (readOnly_) {
        event->accept();
        return;
    }
    // Let BlockItem handle its own right-click menu.
    if (blockAt(event->scenePos()) != nullptr) {
        QGraphicsScene::contextMenuEvent(event);
        return;
    }
    for (QGraphicsItem* item : items(event->scenePos())) {
        if (auto* wire = qgraphicsitem_cast<WireItem*>(item)) {
            if (!wire->isSelected()) {
                clearSelection();
                wire->setSelected(true);
            }
            Q_EMIT wireContextMenuRequested(wire->id(), event->screenPos());
            event->accept();
            return;
        }
    }
    Q_EMIT canvasContextMenuRequested(event->scenePos(), event->screenPos());
    event->accept();
}

void DiagramScene::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        // First Escape drops a pending wire; the next one leaves wire mode.
        if (pendingSource_ != nullptr) {
            cancelPendingWire();
            Q_EMIT statusMessage(tr("Wire cancelled."));
        } else if (wireMode_) {
            setWireMode(false);
        } else {
            clearSelection();
        }
        event->accept();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        selectedItems().size() == 1) {
        if (auto* block = qgraphicsitem_cast<BlockItem*>(selectedItems().first())) {
            block->activate();
            event->accept();
            return;
        }
    }
    if (!readOnly_ && event->key() == Qt::Key_F2 && selectedItems().size() == 1) {
        if (auto* block = qgraphicsitem_cast<BlockItem*>(selectedItems().first())) {
            Q_EMIT renameRequested(block->id());
            event->accept();
            return;
        }
    }
    if (!readOnly_ && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) &&
        !selectedItems().isEmpty()) {
        deleteSelection();
        event->accept();
        return;
    }
    QGraphicsScene::keyPressEvent(event);
}

} // namespace circus::ui
