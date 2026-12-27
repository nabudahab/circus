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
// DiagramScene.hpp - The canvas model: every block and wire of one diagram.
// =============================================================================
// QGraphicsScene is Qt's container for graphics items. It does not draw
// anything on screen by itself; one or more QGraphicsViews (DiagramView)
// show it. The scene handles hit-testing, selection and mouse/key events.
//
// DiagramScene keeps the diagram in two parts:
//   - Diagram-level settings (top module, clock, reset, interfaces, enums)
//     in `settings_`, a circus::Diagram whose blocks and wires stay empty.
//   - Blocks and wires as BlockItem / WireItem objects, each holding its own
//     DiagramBlock / DiagramWire.
// diagram() puts both parts back together into one circus::Diagram.
// =============================================================================

#include "core/Types.hpp"
#include "ui/DiagramItems.hpp"

#include <QGraphicsScene>
#include <QList>
#include <QSet>

#include <vector>

class QGraphicsLineItem;

namespace circus {
class VcdWaveform;
}

namespace circus::ui {

class DiagramScene : public QGraphicsScene {
    Q_OBJECT

public:
    explicit DiagramScene(QObject* parent = nullptr);
    ~DiagramScene() override;

    // ---- Whole-diagram load and save ------------------------------------------

    // Replaces everything on the canvas with `diagram`.
    void loadDiagram(const circus::Diagram& diagram);
    // Assembles the current canvas into a circus::Diagram (for save, RTL
    // generation and mismatch checks). Blocks and wires keep canvas order.
    circus::Diagram diagram() const;

    // Diagram-level settings: top module, clock, reset, interfaces, enums.
    // The returned Diagram's blocks and wires are always empty.
    const circus::Diagram& settings() const { return settings_; }
    void setSettings(const circus::Diagram& settings);

    // ---- Lookup -----------------------------------------------------------------
    BlockItem* findBlockItem(const QString& id) const;
    WireItem* findWireItem(const QString& id) const;
    const QList<BlockItem*>& blockItems() const { return blocks_; }
    const QList<WireItem*>& wireItems() const { return wires_; }

    // Finds an enum by name in the diagram's enums, then in the enums the
    // last RTL elaboration reported. Returns nullptr when neither has it.
    const circus::EnumDef* findEnum(const std::string& name) const;
    // Every enum name the Inspector can offer, sorted.
    QStringList availableEnumNames() const;
    // Enums reported by RTL elaboration (used for value decoding only).
    void setRtlEnums(const std::vector<circus::EnumDef>& enums);

    // ---- Editing ------------------------------------------------------------------

    // Adds a new block of `kind` with a unique id and default names, centered
    // near `scenePos`. Returns the new item (owned by the scene).
    BlockItem* addNewBlock(circus::BlockKind kind, const QPointF& scenePos);
    // Adds an inline sequential register (`always_ff`, FlipFlop shape) or
    // combinational logic (`always_comb`) block centered near `scenePos`.
    BlockItem* addNewRegisterBlock(const QPointF& scenePos);
    BlockItem* addNewCombBlock(const QPointF& scenePos);
    // Adds a standalone FSM module block (`BlockShape::Control` + starter FsmSpec).
    BlockItem* addNewFsmBlock(const QPointF& scenePos);
    // Connects `source` to `target` with a new signal wire. Swaps the ends
    // when the user clicked them in the wrong order (e.g. output pin first).
    // Returns nullptr and emits statusMessage() if the connection is illegal.
    WireItem* connectBlocks(BlockItem* source, BlockItem* target);

    // Applies an Inspector edit to an existing block or wire (matched by id).
    void updateBlock(const circus::DiagramBlock& block);
    // Updates only a block's attached FsmSpec in place without pushing onto the
    // main diagram's undo stack (FsmScene owns its own fine-grained undo stack).
    void updateBlockFsmSilent(const QString& blockId, const circus::FsmSpec& fsm);
    void updateWire(const circus::DiagramWire& wire);

    // Deletes the selected blocks and wires (and wires attached to deleted
    // blocks).
    void deleteSelection();
    void deleteWire(QString id);

    // ---- Undo / Redo --------------------------------------------------------------
    bool canUndo() const { return !undoStack_.empty(); }
    bool canRedo() const { return !redoStack_.empty(); }
    bool undo();
    bool redo();
    void clearUndoHistory();

    // Wire mode: click a source block, then a target block, to draw a wire.
    void setWireMode(bool enabled);
    bool wireMode() const { return wireMode_; }

    // Read-only mode (used by the generated 3-Block HDL preview): keeps pan,
    // zoom, selection, and hover tooltips while blocking edits/deletes.
    void setReadOnly(bool readOnly);
    bool isReadOnly() const { return readOnly_; }

    // Selects `id` (a block or wire) and returns the item, or nullptr.
    QGraphicsItem* selectElement(const QString& id);

    // ---- Signal grouping & pinning ------------------------------------------------
    // By default, multiple unpinned wires between the same (source -> target)
    // blocks collapse into one grouped bundle wire. Clicking expands the
    // signals in the Inspector; double-clicking or toggling expands them on
    // the canvas; pinning pops one signal out as its own standalone wire.
    static QString pairKeyFor(const WireItem* wire);
    QList<WireItem*> groupWiresFor(const WireItem* wire) const;
    bool isGroupExpanded(const QString& pairKey) const;
    void setGroupExpanded(const QString& pairKey, bool expanded);
    bool toggleGroupExpandedForWire(WireItem* wire);
    void setWirePinned(const QString& wireId, bool pinned);
    void rebuildWireGrouping();

    // ---- Simulation and checks ----------------------------------------------------

    // Sets the dot-separated VCD instance scope for live value lookups (empty
    // at the root diagram; e.g. "core" or "core.u_alu" when drilled down).
    void setWaveformScopePath(const std::string& scopePath);
    const std::string& waveformScopePath() const { return waveformScopePath_; }

    // Shows the value of every wire and pin at simulation time `time`.
    // The scene remembers `waveform` (owned by the caller, who must keep it
    // alive or call clearLiveValues()) so format changes can refresh values.
    void updateLiveValues(const circus::VcdWaveform& waveform, uint64_t time);
    // Re-formats live values after a display format changed.
    void refreshLiveValues();
    // Removes all live values (no waveform loaded).
    void clearLiveValues();
    bool hasLiveValues() const { return waveform_ != nullptr; }

    // Outlines in red every block and wire named by a finding.
    void setFindings(const std::vector<circus::Finding>& findings);
    void clearFindings();

    // ---- Canvas display options ---------------------------------------------------
    bool showGrid() const { return showGrid_; }
    void setShowGrid(bool enabled);
    bool spotlightWires() const { return spotlightWires_; }
    void setSpotlightWires(bool enabled);
    bool showAllBusWires() const { return showAllBusWires_; }
    void setShowAllBusWires(bool enabled);

    // ---- Canvas size ----------------------------------------------------------------
    // sceneRect() is always the diagram's bounding box plus this much empty
    // canvas on every side, in scene units. It follows the diagram as blocks
    // are loaded, added, moved or deleted, so no block can end up outside it.
    static constexpr double kCanvasMargin = 4000.0;

Q_SIGNALS:
    // Any change the user should save (block moved, edited, added, deleted).
    void diagramModified();
    // Undo/redo availability changed.
    void undoRedoChanged();
    // Settings (interfaces, enums, top/clock/reset) changed.
    void settingsChanged();
    // A submodule block asked to open (or generate) its nested subdiagram.
    void openSubdiagramRequested(const QString& blockId);
    // A block asked to open its HDL source (double-click or context menu).
    void openSourceRequested(const QString& blockId);
    // An FSM block asked to open its state transition diagram editor.
    void editFsmRequested(const QString& blockId);
    // A block asked to open its testbench (context menu).
    void openTestbenchRequested(const QString& blockId);
    // User pressed F2 on a single selected block/pin to rename it.
    void renameRequested(const QString& blockId);
    // Right-click on a wire or right-click/double-click on empty canvas.
    void wireContextMenuRequested(const QString& wireId, const QPoint& screenPos);
    void canvasContextMenuRequested(const QPointF& scenePos, const QPoint& screenPos);
    // Wire mode turned on or off (also when the user presses Escape).
    void wireModeChanged(bool enabled);
    // Live values were recomputed (the Inspector refreshes its readout).
    void liveValuesChanged();
    // A short message for the status bar.
    void statusMessage(const QString& message);

protected:
    // Paints the dark dot grid behind all items.
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    // Mouse handling for wire mode; normal selection/drag otherwise.
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;
    // Delete/Backspace deletes the selection; Escape cancels wire mode.
    void keyPressEvent(QKeyEvent* event) override;

private:
    // Adds an existing DiagramBlock / DiagramWire as an item.
    BlockItem* addBlockItem(const circus::DiagramBlock& block);
    WireItem* addWireItem(const circus::DiagramWire& wire);
    void removeWireItem(WireItem* wire);
    void removeBlockItem(BlockItem* block);
    // The topmost block under `scenePos`, or nullptr.
    BlockItem* blockAt(const QPointF& scenePos) const;
    // Stops the pending wire (removes the rubber-band line).
    void cancelPendingWire();
    // Returns a fresh id like "b_3" or "w_7" not used on the canvas.
    std::string uniqueId(const std::string& prefix) const;
    // Returns `base` or `base_2`, `base_3`... so instance/pin names stay unique.
    std::string uniqueName(const std::string& base) const;
    // Emits diagramModified() unless a whole diagram is being loaded.
    void markModified();
    // Captures the current diagram onto the undo stack before a mutation.
    void pushUndoSnapshot();
    // Restores a snapshot from undo/redo while preserving any loaded waveform.
    void restoreSnapshot(const circus::Diagram& snapshot);
    // Recomputes sceneRect() from the items (see kCanvasMargin).
    void refreshSceneRect();
    // Applies or clears selection-based wire dimming.
    void applyWireSpotlight();

    static constexpr size_t kMaxUndoDepth = 100;

    circus::Diagram   settings_;   // Diagram-level fields only
    QList<BlockItem*> blocks_;     // In canvas order (owned by the scene)
    QList<WireItem*>  wires_;      // In canvas order (owned by the scene)
    std::vector<circus::EnumDef> rtlEnums_;

    bool               wireMode_ = false;
    bool               readOnly_ = false;
    BlockItem*         pendingSource_ = nullptr; // First click in wire mode
    QGraphicsLineItem* rubberBand_ = nullptr;    // Preview line while wiring
    bool               loading_ = false;

    const circus::VcdWaveform* waveform_ = nullptr; // Not owned
    uint64_t                   liveTime_ = 0;
    std::string                waveformScopePath_;  // Active instance scope when drilled in
    QSet<QString>              expandedGroups_;     // Pair keys currently expanded on canvas

    std::vector<circus::Diagram> undoStack_;
    std::vector<circus::Diagram> redoStack_;
    bool                         restoringHistory_ = false;
    bool                         dragInProgress_ = false;
    bool                         dragMoved_ = false;
    circus::Diagram              dragStartSnapshot_;
    bool                         showGrid_ = true;
    bool                         spotlightWires_ = true;
    bool                         showAllBusWires_ = false;
};

} // namespace circus::ui
