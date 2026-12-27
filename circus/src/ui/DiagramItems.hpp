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
// DiagramItems.hpp - The two things drawn on the canvas: blocks and wires.
// =============================================================================
// Qt's Graphics View framework splits drawing into three classes:
//
//   QGraphicsItem   - one shape on the canvas (a block, a wire). It knows its
//                     own bounding box and paints itself with QPainter.
//   QGraphicsScene  - the container holding every item (see DiagramScene).
//   QGraphicsView   - the scrollable, zoomable widget showing the scene
//                     (see DiagramView).
//
// BlockItem  - a module instance card, or a top-level input/output pin.
// WireItem   - an arrow from one block to another, carrying a signal or an
//              interface bundle, with a label and a live value pill.
//
// Ownership: each item stores its own copy of the diagram data it draws
// (a DiagramBlock or a DiagramWire). DiagramScene assembles the full
// circus::Diagram from these copies when the diagram is saved or checked.
// =============================================================================

#include "core/Types.hpp"

#include <QGraphicsObject>
#include <QGraphicsPathItem>
#include <QList>
#include <QString>

namespace circus::ui {

class WireItem;

// What a live value shown on the canvas represents. The color of the value
// follows this: green for Known, amber for HasXZ, dim grey for Missing.
enum class LiveState {
    Known,   // Fully 0/1 value read from the waveform
    HasXZ,   // Value read from the waveform, but some bits are x or z
    Missing  // The waveform has no matching signal or no value at this time
};

// -----------------------------------------------------------------------------
// BlockItem - a draggable card for a Module, InputPin or OutputPin.
// -----------------------------------------------------------------------------
// It derives from QGraphicsObject (QGraphicsItem + QObject) rather than plain
// QGraphicsItem only so it can Q_EMIT Qt signals, such as "open my HDL source".
//
// Local coordinates: (0, 0) is the top-left corner of the card; the item's
// pos() is the card's top-left corner in the scene.
class BlockItem : public QGraphicsObject {
    // Q_OBJECT tells moc (Qt's meta-object compiler) to generate the code
    // behind `signals:`. CMAKE_AUTOMOC runs moc on this header for us.
    Q_OBJECT

public:
    // A unique number so qgraphicsitem_cast<BlockItem*>() can recognise us.
    enum { Type = UserType + 1 };
    int type() const override { return Type; }

    // Grid spacing (scene units) that dragged blocks snap to.
    static constexpr double kSnap = 10.0;
    static QPointF snappedPosition(const QPointF& position);

    explicit BlockItem(const circus::DiagramBlock& block, QGraphicsItem* parent = nullptr);

    // The block data with x/y kept in step with the item's position.
    const circus::DiagramBlock& block() const { return block_; }
    QString id() const { return QString::fromStdString(block_.id); }
    bool isPin() const { return block_.kind != circus::BlockKind::Module; }
    bool isSubmodule() const { return circus::isSubmoduleBlock(block_); }

    // Visual badge indicating that a nested subdiagram exists for this module.
    void setHasSubdiagram(bool has);
    bool hasSubdiagram() const { return hasSubdiagram_; }

    // Replaces the block data (after an Inspector edit) and repaints.
    void setBlock(const circus::DiagramBlock& block);

    // Primary action shared by double-click and pressing Enter on a selected block.
    void activate();

    // Wires attached to this block. DiagramScene refreshes ports and routes
    // after adding or removing connections.
    void attachWire(WireItem* wire);
    void detachWire(WireItem* wire);
    const QList<WireItem*>& wires() const { return wires_; }

    // Recomputes size and port positions after a wire or port name changed,
    // then re-routes every attached wire.
    void refreshPorts(bool reroute = true);

    // Scene position where `wire` meets this block: the right edge when the
    // wire leaves this block (`wireLeavesHere`), the left edge when it
    // arrives (or top/bottom edge for incoming bus rails).
    QPointF anchorFor(const WireItem* wire, bool wireLeavesHere) const;

    // 0-based row index of `wire`'s output port on the right edge (0 for pins).
    int outputPortIndex(const WireItem* wire) const;
    // Number of currently drawn (visible and not hidden-tunnel) wires leaving
    // this block from the same output port as `wire`.
    int activeOutputFanOut(const WireItem* wire) const;

    // Mismatch highlight (red outline). `message` becomes the tooltip.
    void setFlagged(bool flagged, const QString& message = QString());
    bool isFlagged() const { return flagged_; }

    // Live simulation value shown on pins. `source` names the waveform
    // signal, bit range and time; `liveWidth` is the resolved VCD bit width.
    void setLiveValue(const QString& value, LiveState state, const QString& source,
                      int liveWidth = 0);
    void clearLiveValue();
    QString liveValue() const { return liveValue_; }
    QString liveSource() const { return liveSource_; }
    int liveWidth() const { return liveWidth_; }

    // Display radix for a pin's live value. Kept on the item only, because
    // DiagramBlock has no field for it, so it is not saved with the diagram.
    circus::ValueFormat displayFormat() const { return displayFormat_; }
    void setDisplayFormat(circus::ValueFormat format) { displayFormat_ = format; }

    // QGraphicsItem interface: bounding box and painting.
    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

Q_SIGNALS:
    // Double-click on a submodule block or "Open Subdiagram" from context menu.
    void openSubdiagramRequested(const QString& blockId);
    // Double-click on an inline process/pin or "Open HDL in IDE" from the context menu.
    void openSourceRequested(const QString& blockId);
    // Double-click on an FSM block, or "Edit FSM State Diagram" from context menu.
    void editFsmRequested(const QString& blockId);
    // "Open Testbench in IDE" from the context menu.
    void openTestbenchRequested(const QString& blockId);
    // "Delete" from the context menu. The scene deletes us later (queued),
    // because an item must not be deleted inside its own event handler.
    void deleteRequested(const QString& blockId);
    // Emitted whenever the block's position changes (while dragging too).
    void moved(const QString& blockId);

protected:
    // Snaps drags to the grid and re-routes wires as the block moves.
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;

private:
    // The card's rectangle in local coordinates (without glow margins).
    QRectF bodyRect() const;
    // Port labels on the left (wires arriving) and right (wires leaving),
    // one entry per distinct port name, in wire order.
    QStringList inputPortNames() const;
    QStringList outputPortNames() const;
    // Port name this block uses for `wire` (falls back to the signal name).
    QString portNameFor(const WireItem* wire, bool wireLeavesHere) const;
    // Local y coordinate of port row `index`.
    double portRowY(int index) const;
    // Height of the text area above the port rows.
    double headerAreaHeight() const;

    void paintModule(QPainter* painter);
    void paintPin(QPainter* painter);
    void updateToolTip();

    circus::DiagramBlock block_;
    QList<WireItem*>     wires_;
    QSizeF               size_;          // Current card size (grows with ports)
    bool                 hovered_ = false;
    bool                 flagged_ = false;
    bool                 hasSubdiagram_ = false;
    QString              flagMessage_;
    QString              liveValue_;
    QString              liveSource_;
    LiveState            liveState_ = LiveState::Missing;
    int                  liveWidth_ = 0;
    QStringList          cachedInputPorts_;  // Sorted input ports cached by refreshPorts()
    QStringList          cachedOutputPorts_; // Sorted output ports cached by refreshPorts()
    circus::ValueFormat  displayFormat_ = circus::ValueFormat::Auto;
};

// -----------------------------------------------------------------------------
// WireItem - an orthogonal, rounded-elbow arrow between two blocks.
// -----------------------------------------------------------------------------
// A plain QGraphicsPathItem (no signals needed). The midpoint carries a pill
// showing the wire label in edit mode ("data [7:0]", "stream (out -> in)")
// or the live value during replay ("alu_op: ADD").
class WireItem : public QGraphicsPathItem {
public:
    enum { Type = UserType + 2 };
    int type() const override { return Type; }

    WireItem(const circus::DiagramWire& wire, BlockItem* source, BlockItem* target);

    const circus::DiagramWire& wire() const { return wire_; }
    QString id() const { return QString::fromStdString(wire_.id); }
    BlockItem* sourceBlock() const { return source_; }
    BlockItem* targetBlock() const { return target_; }

    // Replaces the wire data (after an Inspector edit). The caller refreshes
    // the ports of both end blocks, which re-routes this wire.
    void setWire(const circus::DiagramWire& wire);

    // Recomputes the route from the current block anchors.
    void updatePath();

    // Mismatch highlight (red stroke). `message` becomes the tooltip.
    void setFlagged(bool flagged, const QString& message = QString());
    bool isFlagged() const { return flagged_; }

    // Live simulation value shown in the midpoint pill. `source` names the
    // waveform signal, bit range and time.
    void setLiveValue(const QString& value, LiveState state, const QString& source,
                      int liveWidth = 0);
    void clearLiveValue();
    bool hasLiveValue() const { return liveActive_; }
    QString liveValue() const { return liveValue_; }
    QString liveSource() const { return liveSource_; }
    int liveWidth() const { return liveWidth_; }

    // Grouped-bundle display mode: when multiple unpinned wires connect the
    // same pair of blocks (in either direction), one representative WireItem
    // represents the collapsed bundle while the other members stay hidden until
    // expanded or pinned/extracted externally.
    void setGroupMembers(const QList<WireItem*>& members, bool bidirectional = false);
    void clearGroup();
    bool isGrouped() const { return groupMembers_.size() > 1; }
    bool isBidirectional() const { return bidirectional_; }
    const QList<WireItem*>& groupMembers() const { return groupMembers_; }
    void refreshGroupSummary();
    void refreshLabelGeometry();

    // Collapsed mode: hides verbose signal/value text pills on unpinned
    // submodule-to-submodule wires until the user clicks, hovers, expands, or
    // extracts/pins a specific signal.
    void setCollapsed(bool collapsed);
    bool isCollapsed() const { return collapsed_; }

    // Bus-rail mode: long-range (multi-column) and backward feedback wires
    // stay tunneled (hidden at rest, indicated by a `⇄ N` badge on each block)
    // until clicked/spotlighted, hovered, pinned, or "Show Bus Rails" is toggled.
    void setBusRail(bool isBus, double railY = 0.0, bool topRail = true, bool sharedTrunk = false);
    void setShowBusAtRest(bool show);
    bool isBusRail() const { return busRail_; }
    bool isTopBusRail() const { return topBusRail_; }
    bool isHiddenTunnel() const;
    void setSpotlighted(bool spotlighted);

    // Text shown in edit mode, e.g. "data [7:0]", "stream (out -> in)", or
    // "3 signals ▸" when collapsed into a multi-signal bundle.
    QString editLabel() const;

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
               QWidget* widget) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;

private:
    struct LabelParts {
        QString name;
        QString value;
    };

    LabelParts labelParts() const;
    QString signalLabel() const;
    bool showsFinding() const { return flagged_ || groupFlagged_; }
    void updateToolTip();

    circus::DiagramWire wire_;
    BlockItem*          source_ = nullptr; // Not owned: the scene owns all items
    BlockItem*          target_ = nullptr;
    QRectF              labelRect_;        // Midpoint pill, in scene coordinates
    QPointF             fanOutPt_;         // Shared fan-out branch point outside source port
    bool                hasFanOutPt_ = false;
    bool                hovered_ = false;
    bool                flagged_ = false;
    QString             flagMessage_;
    bool                liveActive_ = false; // A waveform is loaded
    LiveState           liveState_ = LiveState::Missing;
    int                 liveWidth_ = 0;
    QString             liveValue_;
    QString             liveSource_;
    QList<WireItem*>    groupMembers_;     // Non-empty (>1) when collapsed bundle
    bool                bidirectional_ = false;
    bool                collapsed_ = false;
    bool                busRail_ = false;
    bool                topBusRail_ = true;
    bool                sharedTrunk_ = false;
    bool                showBusAtRest_ = false;
    double              railY_ = 0.0;
    double              railDropX_ = 0.0;
    bool                spotlighted_ = false;
    QString             groupLiveSummary_; // Compact live summary for collapsed pill
    LiveState           groupLiveState_ = LiveState::Missing;
    bool                groupFlagged_ = false;
};

} // namespace circus::ui
