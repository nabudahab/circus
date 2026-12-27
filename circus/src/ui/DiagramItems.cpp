// =============================================================================
// DiagramItems.cpp - Painting, layout and interaction for BlockItem/WireItem.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/DiagramItems.hpp"

#include "ui/DiagramScene.hpp"
#include "ui/SvgShapeLoader.hpp"
#include "ui/Theme.hpp"

#include <QFontMetricsF>
#include <QGraphicsScene>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneMouseEvent>
#include <QMenu>
#include <QPainter>
#include <QPainterPathStroker>
#include <QStyleOptionGraphicsItem>

#include <algorithm>
#include <cmath>

namespace circus::ui {

namespace {

// ---- Module card layout (scene units, i.e. pixels at 100% zoom) -------------
constexpr double kHeaderHeight   = 26.0;  // Colored title strip
constexpr double kSubtitleHeight = 18.0;  // Instance name row
constexpr double kDescHeight     = 16.0;  // Optional description row
constexpr double kPortRowHeight  = 18.0;  // One row per port
constexpr double kBottomPadding  = 10.0;
constexpr double kMinModuleWidth = 170.0;
constexpr double kCornerRadius   = 8.0;
constexpr double kPortDotRadius  = 4.0;

// ---- Pin layout ---------------------------------------------------------------
constexpr double kPinWidth   = 160.0;
constexpr double kPinHeight  = 46.0;
constexpr double kPinTip     = 14.0;  // Length of the arrow tip on the right
constexpr double kPinPillGap = 4.0;   // Space between pin and its value pill
constexpr double kPillHeight = 18.0;

// Margin around the body that glow and port dots may paint into.
constexpr double kGlowMargin = 8.0;

// Returns the color for a live value in `state`.
QColor colorForLiveState(LiveState state)
{
    switch (state) {
        case LiveState::Known:   return colors::valueLive();
        case LiveState::HasXZ:   return colors::valueUnknown();
        case LiveState::Missing: return colors::textDim();
    }
    return colors::textDim();
}

// Builds a polyline through `points` whose corners are rounded with
// `radius`. Used for wire routes: straight segments joined by soft elbows.
QPainterPath roundedPolyline(const QVector<QPointF>& points, double radius)
{
    // Drop consecutive duplicate points, which would make zero-length
    // segments and confuse the corner math.
    QVector<QPointF> pts;
    for (const QPointF& p : points) {
        if (pts.isEmpty() || QLineF(pts.last(), p).length() > 0.01) {
            pts.append(p);
        }
    }

    QPainterPath path;
    if (pts.isEmpty()) {
        return path;
    }
    path.moveTo(pts.first());

    for (int i = 1; i + 1 < pts.size(); ++i) {
        const QPointF prev = pts[i - 1];
        const QPointF corner = pts[i];
        const QPointF next = pts[i + 1];

        const QLineF in(prev, corner);
        const QLineF out(corner, next);
        // The rounding may use at most half of each adjacent segment.
        const double r = std::min({radius, in.length() / 2.0, out.length() / 2.0});

        // Points `r` before and after the corner along each segment.
        const QPointF before = corner - (corner - prev) * (r / in.length());
        const QPointF after = corner + (next - corner) * (r / out.length());

        path.lineTo(before);
        path.quadTo(corner, after);
    }
    path.lineTo(pts.last());
    return path;
}

// Formats a bit range badge for `width`: "[7:0]" or "1 bit".
QString widthBadge(int width)
{
    if (width <= 1) {
        return QStringLiteral("1 bit");
    }
    return QStringLiteral("[%1:0]").arg(width - 1);
}

enum class BitLevel { None, High, Low };

BitLevel liveBitLevel(int width, bool liveActive, LiveState state, const QString& liveValue,
                      const std::string& enumType)
{
    if (!liveActive || width != 1 || !enumType.empty() || state != LiveState::Known) {
        return BitLevel::None;
    }
    const QString v = liveValue.trimmed();
    if (v == QStringLiteral("1") || v == QStringLiteral("1'b1") ||
        v == QStringLiteral("0x1") || v == QStringLiteral("1'h1")) {
        return BitLevel::High;
    }
    if (v == QStringLiteral("0") || v == QStringLiteral("1'b0") ||
        v == QStringLiteral("0x0") || v == QStringLiteral("1'h0")) {
        return BitLevel::Low;
    }
    return BitLevel::None;
}

QVector<QRectF> wireObstacles(QGraphicsScene* scene, const BlockItem* source, const BlockItem* target)
{
    QVector<QRectF> rects;
    if (auto* diagScene = qobject_cast<DiagramScene*>(scene)) {
        for (const BlockItem* blk : diagScene->blockItems()) {
            if (blk == nullptr || blk == source || blk == target) continue;
            rects.append(blk->sceneBoundingRect().adjusted(-12.0, -12.0, 12.0, 12.0));
        }
    }
    return rects;
}

bool hSegHits(double x1, double x2, double y, const QVector<QRectF>& obs)
{
    const double lo = std::min(x1, x2);
    const double hi = std::max(x1, x2);
    if (hi - lo < 1e-3) return false;
    for (const QRectF& r : obs) {
        if (y > r.top() && y < r.bottom() && hi > r.left() && lo < r.right()) {
            return true;
        }
    }
    return false;
}

bool vSegHits(double x, double y1, double y2, const QVector<QRectF>& obs)
{
    const double lo = std::min(y1, y2);
    const double hi = std::max(y1, y2);
    if (hi - lo < 1e-3) return false;
    for (const QRectF& r : obs) {
        if (x > r.left() && x < r.right() && hi > r.top() && lo < r.bottom()) {
            return true;
        }
    }
    return false;
}

double findClearHorizontalY(double x1, double x2, double desiredY,
                            const QVector<QRectF>& obs, double laneOffset)
{
    if (!hSegHits(x1, x2, desiredY, obs)) return desiredY;
    const double lo = std::min(x1, x2);
    const double hi = std::max(x1, x2);

    double upY = desiredY;
    for (int iter = 0; iter < 16; ++iter) {
        double nextTop = upY;
        bool hit = false;
        for (const QRectF& r : obs) {
            if (upY > r.top() && upY < r.bottom() && hi > r.left() && lo < r.right()) {
                nextTop = std::min(nextTop, r.top() - 6.0 - laneOffset);
                hit = true;
            }
        }
        if (!hit) break;
        upY = std::round(nextTop);
    }

    double downY = desiredY;
    for (int iter = 0; iter < 16; ++iter) {
        double nextBot = downY;
        bool hit = false;
        for (const QRectF& r : obs) {
            if (downY > r.top() && downY < r.bottom() && hi > r.left() && lo < r.right()) {
                nextBot = std::max(nextBot, r.bottom() + 6.0 + laneOffset);
                hit = true;
            }
        }
        if (!hit) break;
        downY = std::round(nextBot);
    }

    const bool upClear = !hSegHits(x1, x2, upY, obs);
    const bool downClear = !hSegHits(x1, x2, downY, obs);
    if (upClear && downClear) {
        return (std::abs(upY - desiredY) <= std::abs(downY - desiredY)) ? upY : downY;
    }
    return upClear ? upY : (downClear ? downY : desiredY);
}

double findClearVerticalX(double y1, double y2, double desiredX,
                          const QVector<QRectF>& obs, double laneOffset,
                          double minBound, double maxBound)
{
    const double clampedDesired = std::clamp(desiredX, minBound, maxBound);
    if (!vSegHits(clampedDesired, y1, y2, obs)) return clampedDesired;
    const double lo = std::min(y1, y2);
    const double hi = std::max(y1, y2);

    double leftX = clampedDesired;
    for (int iter = 0; iter < 16; ++iter) {
        double nextL = leftX;
        bool hit = false;
        for (const QRectF& r : obs) {
            if (leftX > r.left() && leftX < r.right() && hi > r.top() && lo < r.bottom()) {
                nextL = std::min(nextL, r.left() - 6.0 - laneOffset);
                hit = true;
            }
        }
        if (!hit) break;
        leftX = std::round(nextL);
    }

    double rightX = clampedDesired;
    for (int iter = 0; iter < 16; ++iter) {
        double nextR = rightX;
        bool hit = false;
        for (const QRectF& r : obs) {
            if (rightX > r.left() && rightX < r.right() && hi > r.top() && lo < r.bottom()) {
                nextR = std::max(nextR, r.right() + 6.0 + laneOffset);
                hit = true;
            }
        }
        if (!hit) break;
        rightX = std::round(nextR);
    }

    const bool leftOk = (leftX >= minBound && leftX <= maxBound && !vSegHits(leftX, y1, y2, obs));
    const bool rightOk = (rightX >= minBound && rightX <= maxBound && !vSegHits(rightX, y1, y2, obs));
    if (leftOk && rightOk) {
        return (std::abs(leftX - clampedDesired) <= std::abs(rightX - clampedDesired)) ? leftX : rightX;
    }
    if (leftOk) return leftX;
    if (rightOk) return rightX;
    return clampedDesired;
}

} // namespace

// =============================================================================
// BlockItem
// =============================================================================

BlockItem::BlockItem(const circus::DiagramBlock& block, QGraphicsItem* parent)
    : QGraphicsObject(parent), block_(block)
{
    // ItemIsMovable:            the user can drag the block.
    // ItemIsSelectable:         clicking selects it (the Inspector follows).
    // ItemSendsGeometryChanges: Qt calls itemChange() on every move, which we
    //                           use for grid snapping and wire re-routing.
    // Restore saved coordinates exactly. Snap subsequent moves to the grid.
    setPos(block_.x, block_.y);
    setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
    // Hover events drive the subtle outline highlight under the mouse.
    setAcceptHoverEvents(true);
    // Blocks sit above wires so wires tuck neatly under the cards.
    setZValue(1.0);

    refreshPorts();
    updateToolTip();
}

void BlockItem::setBlock(const circus::DiagramBlock& block)
{
    const bool nameChanged = (block_.instanceName != block.instanceName);
    block_ = block;
    // Keep x/y in step with where the item already is on the canvas.
    block_.x = pos().x();
    block_.y = pos().y();
    refreshPorts();
    if (nameChanged) {
        // Grouped wires include the peer's instanceName in their port label;
        // refresh each connected peer's cached port list so anchors stay aligned.
        QList<BlockItem*> peers;
        for (WireItem* wire : wires_) {
            BlockItem* peer = (wire->sourceBlock() == this) ? wire->targetBlock() : wire->sourceBlock();
            if (peer != nullptr && peer != this && !peers.contains(peer)) {
                peers.append(peer);
            }
        }
        for (BlockItem* peer : peers) {
            peer->refreshPorts();
        }
    }
    updateToolTip();
    update();
}

void BlockItem::attachWire(WireItem* wire)
{
    if (!wires_.contains(wire)) {
        wires_.append(wire);
    }
}

void BlockItem::detachWire(WireItem* wire)
{
    wires_.removeAll(wire);
}

QRectF BlockItem::bodyRect() const
{
    return QRectF(QPointF(0, 0), size_);
}

double BlockItem::headerAreaHeight() const
{
    const double desc = block_.description.empty() ? 0.0 : kDescHeight;
    return kHeaderHeight + 4.0 + kSubtitleHeight + desc + 6.0;
}

double BlockItem::portRowY(int index) const
{
    return headerAreaHeight() + (index + 0.5) * kPortRowHeight;
}

QString BlockItem::portNameFor(const WireItem* wire, bool wireLeavesHere) const
{
    // A collapsed multi-signal bundle attaches at one clean summary port.
    if (wire->isGrouped()) {
        const BlockItem* other = wireLeavesHere ? wire->targetBlock() : wire->sourceBlock();
        const QString peer = other != nullptr ? QString::fromStdString(other->block().instanceName)
                                              : QStringLiteral("bus");
        return QStringLiteral("%1 (%2)").arg(peer).arg(wire->groupMembers().size());
    }
    const circus::DiagramWire& w = wire->wire();
    std::string name = wireLeavesHere ? w.sourcePort : w.targetPort;
    if (name.empty()) {
        name = w.signalName;
    }
    if (name.empty()) {
        name = wireLeavesHere ? "out" : "in";
    }
    return QString::fromStdString(name);
}

QStringList BlockItem::inputPortNames() const
{
    // Sort input ports by the driving block's Y-center so wires arrive in
    // top-to-bottom order without crossing right outside the block edge.
    struct Entry {
        QString name;
        double  peerY;
    };
    QList<Entry> entries;
    for (const WireItem* wire : wires_) {
        if (!wire->isVisible() || wire->isBusRail() || wire->targetBlock() != this) {
            continue;
        }
        const QString name = portNameFor(wire, false);
        const double peerY = wire->sourceBlock() != nullptr
                                 ? wire->sourceBlock()->sceneBoundingRect().center().y()
                                 : 0.0;
        bool exists = false;
        for (const Entry& e : entries) {
            if (e.name == name) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            entries.append({name, peerY});
        }
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [](const Entry& a, const Entry& b) { return a.peerY < b.peerY; });
    QStringList names;
    for (const Entry& e : entries) names.append(e.name);
    return names;
}

QStringList BlockItem::outputPortNames() const
{
    // Sort output ports by the receiving block's Y-center to minimize crossings.
    // Include bus-rail wires as well so every fan-out branch of an output port
    // (such as ALU `port_out`) exits from ONE single port on the right edge.
    struct Entry {
        QString name;
        double  peerY;
        bool    hasPrimary;
    };
    QList<Entry> entries;
    for (const WireItem* wire : wires_) {
        if (!wire->isVisible() || wire->sourceBlock() != this) {
            continue;
        }
        const QString name = portNameFor(wire, true);
        const double peerY = wire->targetBlock() != nullptr
                                 ? wire->targetBlock()->sceneBoundingRect().center().y()
                                 : 0.0;
        const bool isPrimary = !wire->isBusRail();
        bool exists = false;
        for (Entry& e : entries) {
            if (e.name == name) {
                if (isPrimary && !e.hasPrimary) {
                    e.peerY = peerY;
                    e.hasPrimary = true;
                }
                exists = true;
                break;
            }
        }
        if (!exists) {
            entries.append({name, peerY, isPrimary});
        }
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [](const Entry& a, const Entry& b) { return a.peerY < b.peerY; });
    QStringList names;
    for (const Entry& e : entries) names.append(e.name);
    return names;
}

void BlockItem::refreshPorts(bool reroute)
{
    // Recompute and cache sorted input/output port lists once here instead of
    // re-scanning and re-sorting `wires_` on every anchorFor() / paint() call.
    cachedInputPorts_ = inputPortNames();
    cachedOutputPorts_ = outputPortNames();

    QSizeF newSize;
    if (isPin()) {
        newSize = QSizeF(kPinWidth, kPinHeight);
    } else {
        const int rows = std::max<qsizetype>({cachedInputPorts_.size(), cachedOutputPorts_.size(), 1});
        const double width = std::max(block_.w, kMinModuleWidth);
        // Compact iconic height driven by visible primary datapath + pinned
        // ports (bus-rail wires attach cleanly on the top/bottom edges instead
        // of bloating the card vertically).
        const double portHeight = headerAreaHeight() + rows * kPortRowHeight + kBottomPadding;
        const double height = std::max(88.0, portHeight);
        newSize = QSizeF(width, height);
    }

    // prepareGeometryChange() must be called before boundingRect() changes,
    // so the scene can repaint the old area and re-index the item.
    if (newSize != size_) {
        prepareGeometryChange();
        size_ = newSize;
    }
    update();

    if (reroute) {
        for (WireItem* wire : wires_) {
            if (wire->isVisible()) {
                wire->updatePath();
            }
        }
    }
}

QPointF BlockItem::anchorFor(const WireItem* wire, bool wireLeavesHere) const
{
    QPointF local;
    if (isPin()) {
        // Pins have one connection point: the right tip for wires leaving,
        // the left edge for wires arriving.
        local = wireLeavesHere ? QPointF(size_.width(), size_.height() / 2.0)
                               : QPointF(0.0, size_.height() / 2.0);
    } else if (wireLeavesHere) {
        // Outgoing wires always exit from their single named port on the right
        // edge (even when a branch routes onto a top/bottom bus rail), so one
        // output port never splits across multiple edges of the block.
        const int row = std::max<qsizetype>(0, cachedOutputPorts_.indexOf(portNameFor(wire, true)));
        const double y = portRowY(row);
        local = QPointF(shapeEdgeX(block_.shape, bodyRect(), y, true), y);
    } else if (wire != nullptr && wire->isBusRail()) {
        // Incoming bus-rail wires attach cleanly along the top or bottom edge,
        // sorted by driving block X so vertical stems never cross.
        const bool isTop = wire->isTopBusRail();
        QList<const WireItem*> edgeWires;
        for (const WireItem* w : wires_) {
            if (w->isVisible() && w->targetBlock() == this && w->isBusRail() &&
                w->isTopBusRail() == isTop) {
                edgeWires.append(w);
            }
        }
        auto peerX = [](const WireItem* w) {
            const BlockItem* peer = w->sourceBlock();
            return peer != nullptr ? peer->sceneBoundingRect().center().x() : 0.0;
        };
        std::stable_sort(edgeWires.begin(), edgeWires.end(),
                         [&](const WireItem* a, const WireItem* b) { return peerX(a) < peerX(b); });
        const int idx = std::max<qsizetype>(0, edgeWires.indexOf(wire));
        const int count = std::max<qsizetype>(1, edgeWires.size());
        const double margin = std::min(28.0, size_.width() * 0.22);
        const double usable = std::max(10.0, size_.width() - 2.0 * margin);
        const double x = (count == 1)
                             ? (size_.width() * 0.5)
                             : (margin + usable * static_cast<double>(idx) / static_cast<double>(count - 1));
        local = QPointF(x, isTop ? 0.0 : size_.height());
    } else {
        const int row = std::max<qsizetype>(0, cachedInputPorts_.indexOf(portNameFor(wire, false)));
        const double y = portRowY(row);
        local = QPointF(shapeEdgeX(block_.shape, bodyRect(), y, false), y);
    }
    // mapToScene converts from this item's local coordinates to the scene.
    return mapToScene(local);
}

int BlockItem::outputPortIndex(const WireItem* wire) const
{
    if (isPin() || wire == nullptr) {
        return 0;
    }
    const qsizetype idx = cachedOutputPorts_.indexOf(portNameFor(wire, true));
    return idx >= 0 ? static_cast<int>(idx) : 0;
}

int BlockItem::activeOutputFanOut(const WireItem* wire) const
{
    if (wire == nullptr) {
        return 0;
    }
    const QString port = isPin() ? QString() : portNameFor(wire, true);
    int count = 0;
    for (const WireItem* w : wires_) {
        if (!w->isVisible() || w->isHiddenTunnel() || w->sourceBlock() != this) {
            continue;
        }
        if (isPin() || portNameFor(w, true) == port) {
            ++count;
        }
    }
    return count;
}

void BlockItem::setFlagged(bool flagged, const QString& message)
{
    if (flagged == flagged_ && message == flagMessage_) {
        return;
    }
    flagged_ = flagged;
    flagMessage_ = flagged ? message : QString();
    updateToolTip();
    update();
}

void BlockItem::setHasSubdiagram(bool has)
{
    if (hasSubdiagram_ == has) {
        return;
    }
    hasSubdiagram_ = has;
    updateToolTip();
    update();
}

void BlockItem::setLiveValue(const QString& value, LiveState state, const QString& source,
                             int liveWidth)
{
    liveValue_ = value;
    liveState_ = state;
    liveSource_ = source;
    liveWidth_ = liveWidth;
    updateToolTip();
    update();
}

void BlockItem::clearLiveValue()
{
    liveValue_.clear();
    liveSource_.clear();
    liveState_ = LiveState::Missing;
    liveWidth_ = 0;
    updateToolTip();
    update();
}

void BlockItem::updateToolTip()
{
    QStringList lines;
    if (isPin()) {
        lines << QStringLiteral("%1 pin %2 %3")
                     .arg(block_.kind == circus::BlockKind::InputPin ? tr("Input") : tr("Output"),
                          QString::fromStdString(block_.instanceName), widthBadge(block_.width));
    } else {
        lines << QStringLiteral("%1 %2").arg(QString::fromStdString(block_.moduleName),
                                             QString::fromStdString(block_.instanceName));
    }
    if (block_.fsm.has_value()) {
        lines << tr("FSM (%1 states, %2 transitions) — double-click to edit state diagram")
                     .arg(block_.fsm->states.size())
                     .arg(block_.fsm->transitions.size());
    } else if (isSubmodule()) {
        if (!block_.childDiagram.empty()) {
            lines << tr("Subdiagram: %1").arg(QString::fromStdString(block_.childDiagram));
        }
        lines << (hasSubdiagram_ ? tr("Double-click to open subdiagram")
                                 : tr("Double-click to open or generate subdiagram"));
    }
    if (block_.source.isValid()) {
        lines << tr("HDL: %1:%2").arg(QString::fromStdString(block_.source.file))
                     .arg(block_.source.line);
        if (!isSubmodule() && !block_.fsm.has_value()) {
            lines << tr("Double-click to open in your IDE");
        }
    } else if (!isPin() && !block_.fsm.has_value()) {
        lines << tr("No HDL linked yet (Generate RTL or Import from RTL)");
    }
    if (!liveSource_.isEmpty()) {
        lines << tr("Value: %1  (%2)").arg(liveValue_, liveSource_);
    }
    if (flagged_ && !flagMessage_.isEmpty()) {
        lines << tr("Mismatch: %1").arg(flagMessage_);
    }
    setToolTip(lines.join(QLatin1Char('\n')));
}

QRectF BlockItem::boundingRect() const
{
    // Everything paint() draws must lie inside this rectangle. Pins also
    // draw their value pill under the body.
    QRectF r = bodyRect().adjusted(-kGlowMargin, -kGlowMargin, kGlowMargin, kGlowMargin);
    if (isPin()) {
        r.setBottom(r.bottom() + kPinPillGap + kPillHeight);
    }
    return r;
}

QPainterPath BlockItem::shape() const
{
    const QRectF body = bodyRect();
    if (!isPin()) {
        return buildBlockShapePath(block_.shape, body, QString::fromStdString(block_.customSvgPath),
                                   kCornerRadius);
    }
    // The pin is a flag pointing right, the direction signals flow.
    QPainterPath flag;
    flag.moveTo(body.left() + 6, body.top());
    flag.lineTo(body.right() - kPinTip, body.top());
    flag.lineTo(body.right(), body.center().y());
    flag.lineTo(body.right() - kPinTip, body.bottom());
    flag.lineTo(body.left() + 6, body.bottom());
    flag.quadTo(body.left(), body.bottom(), body.left(), body.bottom() - 6);
    flag.lineTo(body.left(), body.top() + 6);
    flag.quadTo(body.left(), body.top(), body.left() + 6, body.top());
    flag.closeSubpath();
    return flag;
}

void BlockItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
                      QWidget* widget)
{
    Q_UNUSED(option);
    Q_UNUSED(widget);
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (isPin()) {
        paintPin(painter);
    } else {
        paintModule(painter);
    }
}

void BlockItem::paintModule(QPainter* painter)
{
    const QRectF body = bodyRect();
    const bool selected = isSelected();
    const QPainterPath card = shape();

    // 1. Outer glow for selection or a mismatch finding.
    if (flagged_ || selected) {
        QPen glow(flagged_ ? colors::errorSoft() : colors::accentSoft(), 6.0);
        glow.setJoinStyle(Qt::RoundJoin);
        painter->setPen(glow);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(card);
    }

    // 2. Card body fill.
    painter->fillPath(card, colors::cardFill());

    // 3. Header strip, clipped to the silhouette's top region.
    //    Give each hardware block archetype a subtle, readable header tint.
    QPainterPath headerBox;
    headerBox.addRect(QRectF(body.left(), body.top(), body.width(), kHeaderHeight));
    QColor headerColor = colors::moduleHeader();
    if (flagged_) {
        headerColor = colors::errorHeader();
    } else if (block_.shape == circus::BlockShape::FlipFlop) {
        headerColor = colors::flipFlopHeader();
    } else if (block_.shape == circus::BlockShape::Alu) {
        headerColor = colors::aluHeader();
    } else if (block_.shape == circus::BlockShape::Mux) {
        headerColor = colors::muxHeader();
    } else if (block_.shape == circus::BlockShape::Control) {
        headerColor = colors::controlHeader();
    } else if (block_.shape == circus::BlockShape::RegFile) {
        headerColor = colors::regFileHeader();
    }
    painter->fillPath(card.intersected(headerBox), headerColor);

    // 3b. Shape-specific internal visual cues (purely decorative):
    //     - RegFile: subtle horizontal memory-bank divider lines.
    //     - FlipFlop: classic clock-edge triangle notch at bottom center.
    if (block_.shape == circus::BlockShape::RegFile) {
        painter->save();
        painter->setClipPath(card);
        QPen bankPen(colors::cardBorder(), 1.0, Qt::DashLine);
        painter->setPen(bankPen);
        const double startY = body.top() + kHeaderHeight + kSubtitleHeight + 10.0;
        for (double y = startY; y < body.bottom() - 8.0; y += 18.0) {
            painter->drawLine(QPointF(body.left() + 8.0, y), QPointF(body.right() - 8.0, y));
        }
        painter->restore();
    } else if (block_.shape == circus::BlockShape::FlipFlop) {
        const double cx = body.center().x();
        const double by = body.bottom();
        QPolygonF clkTri;
        clkTri << QPointF(cx - 8.0, by) << QPointF(cx, by - 10.0) << QPointF(cx + 8.0, by);
        painter->setPen(QPen(colors::accent().darker(120), 1.4));
        painter->setBrush(colors::canvas());
        painter->drawPolygon(clkTri);
    }

    // 4. Card outline: red when flagged, cyan when selected, lighter on hover.
    QColor border = colors::cardBorder();
    double borderWidth = 1.0;
    if (flagged_) {
        border = colors::error();
        borderWidth = 2.0;
    } else if (selected) {
        border = colors::accent();
        borderWidth = 1.6;
    } else if (hovered_) {
        border = colors::cardHover();
    }
    QPen borderPen(border, borderWidth);
    borderPen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(borderPen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(card);

    // 5. Title: the module type name, bold.
    QFont titleFont = painter->font();
    titleFont.setPointSizeF(9.5);
    titleFont.setBold(true);
    painter->setFont(titleFont);
    painter->setPen(colors::textPrimary());
    const double badgeWidth = block_.fsm.has_value()
        ? 34.0 : (hasSubdiagram_ ? 18.0 : 0.0) + (block_.source.isValid() ? 26.0 : 0.0);
    const QRectF titleRect(body.left() + 10, body.top(), body.width() - badgeWidth - 24.0,
                           kHeaderHeight);
    const QString title = QFontMetricsF(titleFont).elidedText(
        QString::fromStdString(block_.moduleName.empty() ? "(module)" : block_.moduleName),
        Qt::ElideRight, titleRect.width());
    painter->drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft, title);

    // 6. Header badges: FSM badge, nested-subdiagram icon, and/or "</>" HDL badge.
    double rightCursor = body.right() - 8.0;
    if (block_.fsm.has_value()) {
        painter->setFont(monospaceFont(7.5));
        painter->setPen(colors::accent());
        const QRectF badgeRect(rightCursor - 30.0, body.top(), 30.0, kHeaderHeight);
        painter->drawText(badgeRect, Qt::AlignVCenter | Qt::AlignRight, QStringLiteral("FSM"));
        rightCursor -= 34.0;
    } else if (hasSubdiagram_) {
        // Two overlapping rounded mini-cards signifying a drillable subdiagram.
        const double cy = body.top() + kHeaderHeight * 0.5;
        const QRectF backCard(rightCursor - 10.0, cy - 6.0, 9.0, 7.0);
        const QRectF frontCard(rightCursor - 13.0, cy - 2.0, 9.0, 7.0);
        painter->setPen(QPen(colors::accent(), 1.2));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(backCard, 1.5, 1.5);
        painter->setBrush(headerColor);
        painter->drawRoundedRect(frontCard, 1.5, 1.5);
        rightCursor -= 18.0;
    }
    if (block_.source.isValid() && !block_.fsm.has_value()) {
        painter->setFont(monospaceFont(7.5));
        painter->setPen(colors::accent());
        const QRectF badgeRect(rightCursor - 26.0, body.top(), 26.0, kHeaderHeight);
        painter->drawText(badgeRect, Qt::AlignVCenter | Qt::AlignRight, QStringLiteral("</>"));
    }

    // 7. Subtitle: the instance name.
    const QFont subtitleFont = monospaceFont(8.5);
    painter->setFont(subtitleFont);
    painter->setPen(colors::textMuted());
    const QRectF subtitleRect(body.left() + 10, body.top() + kHeaderHeight + 4,
                              body.width() - 20, kSubtitleHeight);
    painter->drawText(subtitleRect, Qt::AlignVCenter | Qt::AlignLeft,
                      QFontMetricsF(subtitleFont).elidedText(
                          QString::fromStdString(block_.instanceName), Qt::ElideRight,
                          subtitleRect.width()));

    // 8. Optional description, italic and dim.
    if (!block_.description.empty()) {
        QFont descFont = titleFont;
        descFont.setBold(false);
        descFont.setItalic(true);
        descFont.setPointSizeF(8.0);
        painter->setFont(descFont);
        painter->setPen(colors::textDim());
        const QRectF descRect(subtitleRect.left(), subtitleRect.bottom(), subtitleRect.width(),
                              kDescHeight);
        painter->drawText(descRect, Qt::AlignVCenter | Qt::AlignLeft,
                          QFontMetricsF(descFont).elidedText(
                              QString::fromStdString(block_.description), Qt::ElideRight,
                              descRect.width()));
    }

    // 9. Port dots on the edges, with port names just inside the card.
    const QFont portFont = monospaceFont(8.0);
    const QFontMetricsF portMetrics(portFont);
    painter->setFont(portFont);
    const double labelWidth = body.width() / 2.0 - 14.0;

    auto drawDot = [painter](const QPointF& center) {
        painter->setPen(QPen(colors::cardFill(), 1.5));
        painter->setBrush(colors::portDot());
        painter->drawEllipse(center, kPortDotRadius, kPortDotRadius);
    };

    const QStringList& inputs = cachedInputPorts_;
    for (int i = 0; i < inputs.size(); ++i) {
        const double y = portRowY(i);
        const double edgeX = shapeEdgeX(block_.shape, body, y, false);
        drawDot(QPointF(edgeX, y));
        painter->setPen(colors::textMuted());
        painter->drawText(QRectF(edgeX + 10, y - kPortRowHeight / 2, labelWidth, kPortRowHeight),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          portMetrics.elidedText(inputs[i], Qt::ElideRight, labelWidth));
    }

    const QStringList& outputs = cachedOutputPorts_;
    for (int i = 0; i < outputs.size(); ++i) {
        const double y = portRowY(i);
        const double edgeX = shapeEdgeX(block_.shape, body, y, true);
        drawDot(QPointF(edgeX, y));
        painter->setPen(colors::textMuted());
        painter->drawText(QRectF(edgeX - 10 - labelWidth, y - kPortRowHeight / 2, labelWidth,
                                 kPortRowHeight),
                          Qt::AlignVCenter | Qt::AlignRight,
                          portMetrics.elidedText(outputs[i], Qt::ElideRight, labelWidth));
    }

    // 10. Subtle Net-Tunnel badge ("⇄ N") in the bottom-right corner when this
    //     block has long-range / control / feedback bus connections hidden at
    //     rest. Clicking the block immediately traces all of them live.
    int hiddenBuses = 0;
    for (const WireItem* w : wires_) {
        if (w->isVisible() && w->isHiddenTunnel()) {
            ++hiddenBuses;
        }
    }
    if (hiddenBuses > 0) {
        const QFont badgeFont = monospaceFont(7.5);
        const QFontMetricsF bm(badgeFont);
        const QString text = QStringLiteral("⇄ %1").arg(hiddenBuses);
        const double bw = bm.horizontalAdvance(text) + 10.0;
        const double bh = bm.height() + 4.0;
        const QRectF pill(body.right() - bw - 6.0, body.bottom() - bh - 5.0, bw, bh);
        painter->setPen(QPen(colors::pillBorder(), 1.0));
        painter->setBrush(colors::pillFill());
        painter->drawRoundedRect(pill, bh / 2.0, bh / 2.0);
        painter->setFont(badgeFont);
        painter->setPen(colors::textMuted());
        painter->drawText(pill, Qt::AlignCenter, text);
    }
}

void BlockItem::paintPin(QPainter* painter)
{
    const QRectF body = bodyRect();
    const bool input = block_.kind == circus::BlockKind::InputPin;
    const bool selected = isSelected();

    const QPainterPath flag = shape();

    const int effectiveWidth = (liveWidth_ > 0) ? liveWidth_ : block_.width;
    const BitLevel bitLvl =
        liveBitLevel(effectiveWidth, !liveValue_.isEmpty(), liveState_, liveValue_, block_.enumType);

    // Glow for selection, mismatch finding, or a lit-up 1-bit high pin.
    if (flagged_ || selected || bitLvl == BitLevel::High) {
        QColor glowColor = flagged_ ? colors::errorSoft()
                                    : (selected ? colors::accentSoft() : colors::bitHighGlow());
        QPen glow(glowColor, 6.0);
        glow.setJoinStyle(Qt::RoundJoin);
        painter->setPen(glow);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(flag);
    }

    QColor edge = input ? colors::inputPinEdge() : colors::outputPinEdge();
    double edgeWidth = 1.3;
    if (flagged_) {
        edge = colors::error();
        edgeWidth = 2.0;
    } else if (selected) {
        edge = colors::accent();
        edgeWidth = 1.8;
    } else if (bitLvl == BitLevel::High) {
        edge = colors::bitHigh();
        edgeWidth = 2.0;
    } else if (bitLvl == BitLevel::Low) {
        edge = colors::bitLow();
    } else if (hovered_) {
        edge = edge.lighter(130);
    }
    QPen edgePen(edge, edgeWidth);
    edgePen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(edgePen);
    painter->setBrush(input ? colors::inputPinFill() : colors::outputPinFill());
    painter->drawPath(flag);

    // Row 1: direction tag and pin name.
    const double textLeft = body.left() + 10;
    const double textWidth = body.width() - kPinTip - 16;
    QFont nameFont = painter->font();
    nameFont.setPointSizeF(9.0);
    nameFont.setBold(true);
    painter->setFont(nameFont);
    painter->setPen(colors::textPrimary());
    painter->drawText(QRectF(textLeft, body.top() + 4, textWidth, 18),
                      Qt::AlignVCenter | Qt::AlignLeft,
                      QFontMetricsF(nameFont).elidedText(
                          QString::fromStdString(block_.instanceName), Qt::ElideRight, textWidth));

    // Row 2: "IN [7:0] alu_op_t" badge.
    QString badge = (input ? QStringLiteral("IN  ") : QStringLiteral("OUT ")) + widthBadge(block_.width);
    if (!block_.enumType.empty()) {
        badge += QStringLiteral("  ") + QString::fromStdString(block_.enumType);
    }
    const QFont badgeFont = monospaceFont(7.5);
    painter->setFont(badgeFont);
    painter->setPen(input ? colors::inputPinEdge() : colors::outputPinEdge());
    painter->drawText(QRectF(textLeft, body.top() + 23, textWidth, 16),
                      Qt::AlignVCenter | Qt::AlignLeft,
                      QFontMetricsF(badgeFont).elidedText(badge, Qt::ElideRight, textWidth));

    // Live value pill under the pin while a waveform is loaded.
    if (!liveValue_.isEmpty()) {
        QFont valueFont = monospaceFont(8.5);
        if (bitLvl == BitLevel::High) {
            valueFont.setBold(true);
        }
        const QFontMetricsF metrics(valueFont);
        const QString text = metrics.elidedText(liveValue_, Qt::ElideMiddle, body.width() - 16);
        const double pillWidth = metrics.horizontalAdvance(text) + 16;
        const QRectF pill(body.left() + 4, body.bottom() + kPinPillGap, pillWidth, kPillHeight);

        const QColor pillBorder =
            bitLvl == BitLevel::High ? colors::bitHigh() : colors::pillBorder();
        const QColor valColor = bitLvl == BitLevel::High
                                    ? colors::bitHigh()
                                    : (bitLvl == BitLevel::Low ? colors::bitLowText()
                                                               : colorForLiveState(liveState_));

        painter->setPen(QPen(pillBorder, bitLvl == BitLevel::High ? 1.3 : 1.0));
        painter->setBrush(colors::pillFill());
        painter->drawRoundedRect(pill, kPillHeight / 2, kPillHeight / 2);
        painter->setFont(valueFont);
        painter->setPen(valColor);
        painter->drawText(pill, Qt::AlignCenter, text);
    }
}

QPointF BlockItem::snappedPosition(const QPointF& position)
{
    return QPointF(std::round(position.x() / kSnap) * kSnap,
                   std::round(position.y() / kSnap) * kSnap);
}

QVariant BlockItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemPositionChange) {
        // The position is about to change: round it to the snap grid. The
        // value we return is the position Qt actually applies.
        return snappedPosition(value.toPointF());
    }
    if (change == ItemPositionHasChanged) {
        // The block moved: record it, refresh connected peers' Y-sorted port
        // caches, and drag all attached wires along.
        block_.x = pos().x();
        block_.y = pos().y();
        QList<BlockItem*> peers;
        for (WireItem* wire : wires_) {
            BlockItem* peer = (wire->sourceBlock() == this) ? wire->targetBlock() : wire->sourceBlock();
            if (peer != nullptr && peer != this && !peers.contains(peer)) {
                peers.append(peer);
            }
        }
        for (BlockItem* peer : peers) {
            peer->refreshPorts();
        }
        for (WireItem* wire : wires_) {
            wire->updatePath();
        }
        Q_EMIT moved(id());
    }
    if (change == ItemSelectedHasChanged) {
        update(); // Repaint the selection glow.
    }
    return QGraphicsObject::itemChange(change, value);
}

void BlockItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = true;
    update();
    QGraphicsObject::hoverEnterEvent(event);
}

void BlockItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = false;
    update();
    QGraphicsObject::hoverLeaveEvent(event);
}

void BlockItem::activate()
{
    // FSM blocks open their state diagram editor; regular submodule blocks drill
    // into (or offer to generate) their nested diagram; inline process blocks
    // (`always_comb`/`always_ff`) and pins jump straight to their HDL source.
    if (!isPin() && block_.fsm.has_value()) {
        Q_EMIT editFsmRequested(id());
    } else if (isSubmodule()) {
        Q_EMIT openSubdiagramRequested(id());
    } else {
        Q_EMIT openSourceRequested(id());
    }
}

void BlockItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event)
{
    activate();
    event->accept();
}

void BlockItem::contextMenuEvent(QGraphicsSceneContextMenuEvent* event)
{
    if (auto* diagScene = qobject_cast<DiagramScene*>(scene());
        diagScene != nullptr && diagScene->isReadOnly()) {
        event->accept();
        return;
    }

    // Select the block under the mouse so the Inspector shows what the
    // menu acts on.
    if (!isSelected()) {
        if (scene() != nullptr) {
            scene()->clearSelection();
        }
        setSelected(true);
    }

    QMenu menu;
    QAction* subdiagramAction = nullptr;
    QAction* editFsmAction = nullptr;
    if (!isPin()) {
        editFsmAction = menu.addAction(block_.fsm.has_value()
                                           ? tr("Edit FSM State Diagram...")
                                           : tr("Convert to FSM..."));
    }
    if (isSubmodule()) {
        subdiagramAction = menu.addAction(
            hasSubdiagram_ ? tr("Open Subdiagram") : tr("Open / Generate Subdiagram..."));
    }
    if (editFsmAction != nullptr || subdiagramAction != nullptr) {
        menu.addSeparator();
    }
    QAction* openAction = menu.addAction(tr("Open HDL in IDE"));
    openAction->setEnabled(!isPin() || block_.source.isValid());
    QAction* openTbAction = menu.addAction(tr("Open Testbench in IDE"));
    openTbAction->setEnabled(!isPin());
    menu.addSeparator();
    QAction* deleteAction = menu.addAction(tr("Delete"));

    // exec() shows the menu at the mouse and blocks until the user picks.
    QAction* chosen = menu.exec(event->screenPos());
    if (chosen != nullptr && chosen == editFsmAction) {
        Q_EMIT editFsmRequested(id());
    } else if (chosen != nullptr && chosen == subdiagramAction) {
        Q_EMIT openSubdiagramRequested(id());
    } else if (chosen == openAction) {
        Q_EMIT openSourceRequested(id());
    } else if (chosen == openTbAction) {
        Q_EMIT openTestbenchRequested(id());
    } else if (chosen == deleteAction) {
        Q_EMIT deleteRequested(id());
    }
    event->accept();
}

// =============================================================================
// WireItem
// =============================================================================

WireItem::WireItem(const circus::DiagramWire& wire, BlockItem* source, BlockItem* target)
    : wire_(wire), source_(source), target_(target)
{
    // Wires can be selected (to edit them in the Inspector) but not dragged:
    // they follow their blocks.
    setFlag(ItemIsSelectable, true);
    setAcceptHoverEvents(true);
    // Below blocks (z = 1) so routes slide under the cards.
    setZValue(0.0);
    updateToolTip();
}

void WireItem::setWire(const circus::DiagramWire& wire)
{
    wire_ = wire;
    refreshLabelGeometry();
    updateToolTip();
    update();
}

void WireItem::updatePath()
{
    if (source_ == nullptr || target_ == nullptr) {
        return;
    }

    const QPointF start = source_->anchorFor(this, true);
    const QPointF end = target_->anchorFor(this, false);
    constexpr double stub = 22.0; // Straight run out of / into a port

    QVector<QPointF> points;
    const size_t srcHash = std::hash<std::string>{}(wire_.sourceBlockId);
    const size_t wireHash = std::hash<std::string>{}(wire_.id);
    const int portIdx = source_->outputPortIndex(this);
    const double laneOffset = static_cast<double>(wireHash % 5) * 10.0;
    const QVector<QRectF> obs = wireObstacles(scene(), source_, target_);

    // Every branch leaving the same (sourceBlock, sourcePort) shares one single
    // horizontal stem out to fanOutX and splits cleanly from that junction.
    const double fanOutX = std::round(start.x() + stub + static_cast<double>(portIdx % 4) * 10.0);
    fanOutPt_ = QPointF(fanOutX, start.y());
    hasFanOutPt_ = true;

    if (busRail_) {
        // Long-range or backward bus-rail wire: exits horizontally from its
        // right-edge output port, turns vertically to the shared perimeter rail,
        // travels horizontally along railY_, and enters the target's top/bottom edge.
        double exitX = fanOutX;
        if (vSegHits(exitX, start.y(), railY_, obs)) {
            exitX = findClearVerticalX(start.y(), railY_, fanOutX, obs, laneOffset,
                                       start.x() + 12.0, std::max(start.x() + 300.0, end.x() + 120.0));
            fanOutPt_ = QPointF(exitX, start.y());
        }
        points = {start, QPointF(exitX, start.y()), QPointF(exitX, railY_)};
        railDropX_ = end.x();
        if (vSegHits(end.x(), railY_, end.y(), obs)) {
            const QRectF tRect = target_->sceneBoundingRect();
            const double approachY =
                topBusRail_ ? (tRect.top() - 16.0 - laneOffset * 0.5)
                            : (tRect.bottom() + 16.0 + laneOffset * 0.5);
            const double dropX = findClearVerticalX(
                railY_, approachY, end.x(), obs, laneOffset,
                tRect.left() - 260.0, tRect.right() + 260.0);
            railDropX_ = dropX;
            points << QPointF(dropX, railY_) << QPointF(dropX, approachY)
                   << QPointF(end.x(), approachY) << end;
        } else {
            points << QPointF(end.x(), railY_) << end;
        }
    } else if (end.x() - start.x() >= 2 * stub) {
        // Primary forward datapath wire: try a direct Z-route first; if any leg
        // crosses an intermediate module, detour cleanly through a clear corridor.
        const double trunkX =
            std::max(fanOutX, start.x() + stub + 24.0 + static_cast<double>(srcHash % 5) * 18.0);
        const double midX = findClearVerticalX(start.y(), end.y(), trunkX, obs, laneOffset,
                                               start.x() + stub, end.x() - stub);
        const bool directBlocked = hSegHits(start.x(), midX, start.y(), obs) ||
                                   vSegHits(midX, start.y(), end.y(), obs) ||
                                   hSegHits(midX, end.x(), end.y(), obs);
        if (!directBlocked) {
            if (midX < fanOutX) {
                fanOutPt_ = QPointF(midX, start.y());
            }
            points = {start, QPointF(midX, start.y()), QPointF(midX, end.y()), end};
        } else {
            const double desiredExitX = std::min(fanOutX, end.x() - stub);
            const double desiredEntryX = std::max(start.x() + stub, end.x() - stub - laneOffset * 0.4);
            double clearY = findClearHorizontalY(desiredExitX, desiredEntryX,
                                                 (start.y() + end.y()) * 0.5, obs, laneOffset);
            const double exitX = findClearVerticalX(start.y(), clearY, desiredExitX, obs, 0.0,
                                                    start.x() + 12.0, end.x() - 14.0);
            const double entryX = findClearVerticalX(clearY, end.y(), desiredEntryX, obs, 0.0,
                                                     start.x() + 14.0, end.x() - 12.0);
            clearY = findClearHorizontalY(exitX, entryX, clearY, obs, laneOffset);
            fanOutPt_ = QPointF(exitX, start.y());
            points = {start,
                      QPointF(exitX, start.y()),
                      QPointF(exitX, clearY),
                      QPointF(entryX, clearY),
                      QPointF(entryX, end.y()),
                      end};
        }
    } else {
        // Same-column or short backward route: exits along the same port stem
        // to fanOutX, then loops cleanly around any obstacles underneath.
        const double rawBelow = std::max(source_->sceneBoundingRect().bottom(),
                                         target_->sceneBoundingRect().bottom()) +
                                22.0 + static_cast<double>(wireHash % 5) * 12.0;
        const double inStub = stub + static_cast<double>(wireHash % 4) * 10.0;
        const double rawEntryX = end.x() - inStub;
        const double below = findClearHorizontalY(fanOutX, rawEntryX, rawBelow, obs, laneOffset);
        const double exitX = findClearVerticalX(start.y(), below, fanOutX, obs, 0.0,
                                                start.x() + 12.0, start.x() + 260.0);
        const double entryX = findClearVerticalX(below, end.y(), rawEntryX, obs, 0.0,
                                                 end.x() - 260.0, end.x() - 12.0);
        fanOutPt_ = QPointF(exitX, start.y());
        points = {start,
                  QPointF(exitX, start.y()),
                  QPointF(exitX, below),
                  QPointF(entryX, below),
                  QPointF(entryX, end.y()),
                  end};
    }

    // setPath() notifies the scene about the geometry change by itself.
    setPath(roundedPolyline(points, 10.0));
    refreshLabelGeometry();
}

QString WireItem::editLabel() const
{
    return isGrouped() ? QStringLiteral("%1 signals ▸").arg(groupMembers_.size()) : signalLabel();
}

QString WireItem::signalLabel() const
{
    if (wire_.kind == circus::WireKind::Interface) {
        const std::string& type = wire_.interfaceName.empty() ? wire_.signalName : wire_.interfaceName;
        // Name each end by its port, or by the pin/instance when unnamed.
        auto endName = [](const std::string& port, const BlockItem* block) {
            if (!port.empty()) {
                return QString::fromStdString(port);
            }
            return block != nullptr ? QString::fromStdString(block->block().instanceName)
                                    : QStringLiteral("?");
        };
        return QStringLiteral("%1 (%2 -> %3)")
            .arg(QString::fromStdString(type.empty() ? "interface" : type),
                 endName(wire_.sourcePort, source_), endName(wire_.targetPort, target_));
    }

    QString label = QString::fromStdString(wire_.signalName.empty() ? "(unnamed)" : wire_.signalName);
    if (wire_.pinned) {
        label.prepend(QStringLiteral("[pin] "));
    }
    if (wire_.width > 1) {
        label += QStringLiteral(" [%1:0]").arg(wire_.width - 1);
    }
    if (!wire_.enumType.empty()) {
        label += QStringLiteral(" : ") + QString::fromStdString(wire_.enumType);
    }
    return label;
}

void WireItem::setGroupMembers(const QList<WireItem*>& members, bool bidirectional)
{
    groupMembers_ = members;
    bidirectional_ = bidirectional;
    refreshGroupSummary();
    refreshLabelGeometry();
}

void WireItem::clearGroup()
{
    if (groupMembers_.isEmpty() && !bidirectional_ && groupLiveSummary_.isEmpty()) {
        return;
    }
    groupMembers_.clear();
    bidirectional_ = false;
    groupLiveSummary_.clear();
    groupLiveState_ = LiveState::Missing;
    groupFlagged_ = false;
    refreshLabelGeometry();
    updateToolTip();
    update();
}

void WireItem::setCollapsed(bool collapsed)
{
    if (collapsed_ == collapsed) {
        return;
    }
    collapsed_ = collapsed;
    refreshLabelGeometry();
    update();
}

void WireItem::setBusRail(bool isBus, double railY, bool topRail, bool sharedTrunk)
{
    if (busRail_ == isBus && railY_ == railY && topBusRail_ == topRail && sharedTrunk_ == sharedTrunk) {
        return;
    }
    busRail_ = isBus;
    railY_ = railY;
    topBusRail_ = topRail;
    sharedTrunk_ = sharedTrunk;
    setZValue(busRail_ ? -0.5 : 0.0);
    refreshLabelGeometry();
    update();
}

void WireItem::setShowBusAtRest(bool show)
{
    if (showBusAtRest_ == show) {
        return;
    }
    showBusAtRest_ = show;
    refreshLabelGeometry();
    update();
}

bool WireItem::isHiddenTunnel() const
{
    return busRail_ && !showBusAtRest_ && !wire_.pinned && !isSelected() && !hovered_ && !spotlighted_ &&
           !showsFinding();
}

void WireItem::setSpotlighted(bool spotlighted)
{
    if (spotlighted_ == spotlighted) {
        return;
    }
    spotlighted_ = spotlighted;
    refreshLabelGeometry();
    update();
}

void WireItem::refreshGroupSummary()
{
    if (!isGrouped()) {
        return;
    }
    QStringList previews;
    bool anyLive = false;
    bool groupFlagged = false;
    LiveState state = LiveState::Missing;
    for (const WireItem* member : groupMembers_) {
        groupFlagged = groupFlagged || member->isFlagged();
        if (!member->hasLiveValue()) {
            continue;
        }
        anyLive = true;
        if (member->liveState_ == LiveState::Missing) {
            continue;
        }
        if (state == LiveState::Missing || member->liveState_ == LiveState::HasXZ) {
            state = member->liveState_;
        }
        const QString shortName = QString::fromStdString(
            !member->wire().targetPort.empty() ? member->wire().targetPort : member->wire().signalName);
        const QString entry = QStringLiteral("%1=%2").arg(shortName, member->liveValue());
        if (!member->wire().enumType.empty()) {
            previews.prepend(entry);
        } else {
            previews.append(entry);
        }
    }
    QString summary;
    if (!previews.isEmpty()) {
        QStringList shown = previews.mid(0, 2);
        if (previews.size() > 2) {
            shown << QStringLiteral("…");
        }
        summary = shown.join(QStringLiteral(", "));
    } else if (anyLive) {
        summary = QStringLiteral("—");
    }
    const bool geometryChanged = summary != groupLiveSummary_ || groupFlagged != groupFlagged_;
    const bool colorChanged = state != groupLiveState_;
    groupLiveSummary_ = summary;
    groupLiveState_ = state;
    groupFlagged_ = groupFlagged;
    if (geometryChanged) {
        refreshLabelGeometry();
    }
    if (geometryChanged || colorChanged) {
        update();
    }
    updateToolTip();
}

void WireItem::setFlagged(bool flagged, const QString& message)
{
    if (flagged == flagged_ && message == flagMessage_) {
        return;
    }
    const bool visibilityChanged = flagged_ != flagged;
    flagged_ = flagged;
    flagMessage_ = flagged ? message : QString();
    if (visibilityChanged) {
        refreshLabelGeometry();
    }
    updateToolTip();
    update();
}

void WireItem::setLiveValue(const QString& value, LiveState state, const QString& source,
                            int liveWidth)
{
    const bool textChanged = !liveActive_ || value != liveValue_;
    const bool appearanceChanged = textChanged || state != liveState_ || liveWidth != liveWidth_;
    liveActive_ = true;
    liveValue_ = value;
    liveState_ = state;
    liveSource_ = source;
    liveWidth_ = liveWidth;
    if (!isGrouped()) {
        if (textChanged && isVisible()) {
            refreshLabelGeometry();
        }
        updateToolTip();
    }
    if (appearanceChanged) {
        update();
    }
}

void WireItem::clearLiveValue()
{
    liveActive_ = false;
    liveValue_.clear();
    liveSource_.clear();
    liveState_ = LiveState::Missing;
    liveWidth_ = 0;
    refreshLabelGeometry();
    updateToolTip();
    update();
}

namespace {

constexpr double kLabelMaxWidth = 280.0;
constexpr double kLabelPadX = 7.0;

} // namespace

WireItem::LabelParts WireItem::labelParts() const
{
    if (isGrouped()) {
        const QString name = editLabel();
        return {groupLiveSummary_.isEmpty() ? name : name + QStringLiteral("  "), groupLiveSummary_};
    }
    if (!hasLiveValue()) {
        return {editLabel(), QString()};
    }
    const circus::DiagramWire& w = wire();
    const std::string& name = w.signalName.empty() ? w.interfaceName : w.signalName;
    const QString prefix = w.pinned ? QStringLiteral("[pin] ") : QString();
    return {prefix + QString::fromStdString(name) + QStringLiteral(": "), liveValue()};
}

void WireItem::refreshLabelGeometry()
{
    auto setLabelRect = [this](const QRectF& rect) {
        if (labelRect_ != rect) {
            prepareGeometryChange();
            labelRect_ = rect;
        }
    };

    if (path().isEmpty() || isHiddenTunnel()) {
        setLabelRect({});
        return;
    }

    // Pick a sample along the route where the label pill does not cover any block.
    auto placePillClear = [&](double w, double h) -> QRectF {
        QVector<QRectF> allBlocks;
        if (auto* diagScene = qobject_cast<DiagramScene*>(scene())) {
            for (const BlockItem* blk : diagScene->blockItems()) {
                if (blk != nullptr) {
                    allBlocks.append(blk->sceneBoundingRect().adjusted(-4.0, -4.0, 4.0, 4.0));
                }
            }
        }
        constexpr double samples[] = {0.50, 0.42, 0.58, 0.34, 0.66, 0.25, 0.75, 0.18, 0.82};
        for (double t : samples) {
            const QPointF pt = path().pointAtPercent(t);
            const QRectF cand(pt.x() - w / 2.0, pt.y() - h / 2.0, w, h);
            bool overlaps = false;
            for (const QRectF& b : allBlocks) {
                if (cand.intersects(b)) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps) {
                return cand;
            }
        }
        const QPointF mid = path().pointAtPercent(0.5);
        return QRectF(mid.x() - w / 2.0, mid.y() - h / 2.0, w, h);
    };

    // In collapsed mode, unpinned submodule-to-submodule wires stay visually
    // quiet until selected, hovered, spotlighted, flagged, or pinned/extracted:
    //   - Background bus/feedback rail or single-signal wire: no pill at all.
    //   - Primary multi-signal bundle: tiny compact count badge (e.g. "5").
    const bool quietCollapsed =
        collapsed_ && !wire_.pinned && !isSelected() && !hovered_ && !spotlighted_ && !showsFinding();
    if (quietCollapsed) {
        if (!isGrouped() || busRail_) {
            setLabelRect({});
            return;
        }
        const QFontMetricsF metrics(monospaceFont(7.5));
        const QString badge = bidirectional_
                                  ? QStringLiteral("%1↔").arg(groupMembers_.size())
                                  : QString::number(groupMembers_.size());
        const double width = std::max(18.0, metrics.horizontalAdvance(badge) + 10.0);
        const double height = metrics.height() + 4.0;
        setLabelRect(placePillClear(width, height));
        return;
    }

    const QFontMetricsF metrics(monospaceFont(8.0));
    const LabelParts parts = labelParts();
    const double textWidth = std::min(
        kLabelMaxWidth, metrics.horizontalAdvance(parts.name) + metrics.horizontalAdvance(parts.value));
    const double width = textWidth + 2 * kLabelPadX;
    const double height = metrics.height() + 6.0;

    setLabelRect(placePillClear(width, height));
}

void WireItem::updateToolTip()
{
    QStringList lines;
    if (isGrouped()) {
        const QString srcName = source_ != nullptr ? QString::fromStdString(source_->block().instanceName)
                                                   : QStringLiteral("?");
        const QString dstName = target_ != nullptr ? QString::fromStdString(target_->block().instanceName)
                                                   : QStringLiteral("?");
        lines << QStringLiteral("Grouped connection: %1 %2 %3 (%4 signals)")
                     .arg(srcName, bidirectional_ ? QStringLiteral("↔") : QStringLiteral("→"), dstName)
                     .arg(groupMembers_.size());
        for (const WireItem* member : groupMembers_) {
            QString row = QStringLiteral("  • %1").arg(member->signalLabel());
            if (member->hasLiveValue()) {
                row += QStringLiteral("  =  %1 (%2)").arg(member->liveValue(), member->liveSource());
            }
            lines << row;
            if (member->isFlagged() && !member->flagMessage_.isEmpty()) {
                lines << QStringLiteral("    Mismatch: %1").arg(member->flagMessage_);
            }
        }
        lines << QStringLiteral("Click to inspect & pin signals; double-click to expand on canvas.");
        setToolTip(lines.join(QLatin1Char('\n')));
        return;
    }

    lines << editLabel();
    auto endText = [](const BlockItem* block, const std::string& port) {
        if (block == nullptr) {
            return QStringLiteral("?");
        }
        QString text = QString::fromStdString(block->block().instanceName);
        if (!port.empty()) {
            text += QLatin1Char('.') + QString::fromStdString(port);
        }
        return text;
    };
    lines << QStringLiteral("%1  ->  %2").arg(endText(source_, wire_.sourcePort),
                                              endText(target_, wire_.targetPort));
    if (liveActive_) {
        lines << QStringLiteral("Value: %1  (%2)").arg(liveValue_, liveSource_);
    }
    if (flagged_ && !flagMessage_.isEmpty()) {
        lines << QStringLiteral("Mismatch: %1").arg(flagMessage_);
    }
    setToolTip(lines.join(QLatin1Char('\n')));
}

QRectF WireItem::boundingRect() const
{
    // The stroke, the glow, the arrowhead and the label pill.
    const QRectF route = path().boundingRect().adjusted(-14, -14, 14, 14);
    return labelRect_.isEmpty() ? route : route.united(labelRect_.adjusted(-2, -2, 2, 2));
}

QPainterPath WireItem::shape() const
{
    // Hidden net-tunnel wires do not intercept clicks on empty canvas;
    // clicking either endpoint block spotlights them immediately.
    if (isHiddenTunnel()) {
        return QPainterPath();
    }
    // A 12px-wide band around the route plus the label pill is clickable,
    // so thin wires are still easy to select.
    QPainterPathStroker stroker;
    stroker.setWidth(12.0);
    QPainterPath area = stroker.createStroke(path());
    area.addRect(labelRect_);
    return area;
}

void WireItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    Q_UNUSED(option);
    Q_UNUSED(widget);
    if (isHiddenTunnel()) {
        return;
    }
    painter->setRenderHint(QPainter::Antialiasing, true);

    const bool isInterface = wire_.kind == circus::WireKind::Interface;
    const bool selected = isSelected();
    const bool flagged = showsFinding();
    const bool highlighted = selected || hovered_ || spotlighted_ || wire_.pinned;
    const bool quietBus = busRail_ && !highlighted && !flagged;
    const QPainterPath route = path();
    const int effectiveWidth = (liveWidth_ > 0) ? liveWidth_ : wire_.width;
    const BitLevel bitLvl =
        (!isInterface && !isGrouped())
            ? liveBitLevel(effectiveWidth, liveActive_, liveState_, liveValue_, wire_.enumType)
            : BitLevel::None;
    const bool unknown1Bit =
        (!isInterface && !isGrouped() && effectiveWidth == 1 && liveActive_ &&
         liveState_ == LiveState::HasXZ);

    // Calm schematic color hierarchy, plus lit-up / unlit visual states for 1-bit live signals:
    //   - 1-bit signal == 1: vibrant lit-up emerald green with a soft glow.
    //   - 1-bit signal == 0: dimmed unlit slate (unless selected/hovered).
    //   - 1-bit signal == X/Z: amber warning tone.
    QColor stroke = isInterface ? colors::interfaceWire() : colors::signalWire();
    if (flagged) {
        stroke = colors::error();
    } else if (bitLvl == BitLevel::High) {
        stroke = colors::bitHigh();
    } else if (unknown1Bit && !selected && !hovered_) {
        stroke = colors::valueUnknown();
    } else if (bitLvl == BitLevel::Low && !selected && !hovered_) {
        stroke = colors::bitLow();
    } else if (highlighted) {
        stroke = colors::accent();
    } else if (quietBus) {
        stroke = colors::quietBusWire();
    }

    auto makePen = [](const QColor& color, double width, Qt::PenStyle style = Qt::SolidLine) {
        QPen pen(color, width, style);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        return pen;
    };

    painter->setBrush(Qt::NoBrush);

    // 1. Soft halo when selected, flagged, or a 1-bit signal is lit up high (1).
    if (selected || flagged) {
        painter->setPen(makePen(flagged ? colors::errorSoft() : colors::accentSoft(),
                                isInterface ? 11.0 : 8.0));
        painter->drawPath(route);
    } else if (bitLvl == BitLevel::High) {
        painter->setPen(makePen(colors::bitHighGlow(), 6.5));
        painter->drawPath(route);
    }

    // 2. The wire itself. Bus/control/feedback rails use a clean dashed style;
    //    interfaces look like a hollow bus; primary datapath wires stay crisp.
    if (isInterface) {
        painter->setPen(makePen(stroke, 5.0));
        painter->drawPath(route);
        painter->setPen(makePen(colors::interfaceCore(), 1.8));
        painter->drawPath(route);
    } else if (busRail_) {
        const double w = (bitLvl == BitLevel::High) ? 2.1 : (highlighted ? 1.8 : 1.1);
        painter->setPen(makePen(stroke, w, Qt::DashLine));
        painter->drawPath(route);
    } else if (isGrouped()) {
        painter->setPen(makePen(stroke, highlighted ? 2.4 : 1.9));
        painter->drawPath(route);
    } else {
        const double w = (bitLvl == BitLevel::High)
                             ? 2.3
                             : (bitLvl == BitLevel::Low && !selected && !hovered_ ? 1.3
                                                                                  : (highlighted ? 2.1 : 1.5));
        painter->setPen(makePen(stroke, w));
        painter->drawPath(route);
    }

    // 2b. T-junction dots where shared-trunk bus wires tap into their common
    //     horizontal perimeter rail, plus a single fan-out junction dot outside
    //     any output port driving multiple visible branches.
    if (source_ != nullptr && target_ != nullptr) {
        const double dotR = highlighted ? 3.2 : 2.3;
        painter->setPen(Qt::NoPen);
        painter->setBrush(stroke);
        if (busRail_ && sharedTrunk_) {
            const double stemX = hasFanOutPt_ ? fanOutPt_.x() : route.pointAtPercent(0.0).x();
            painter->drawEllipse(QPointF(stemX, railY_), dotR, dotR);
            painter->drawEllipse(QPointF(railDropX_, railY_), dotR, dotR);
        }
        if (hasFanOutPt_ && source_->activeOutputFanOut(this) > 1) {
            painter->drawEllipse(fanOutPt_, dotR, dotR);
        }
    }

    // 3. Directional arrowhead at the target (and at the source when a
    //    collapsed bundle carries signals in both directions). Supports all
    //    4 port orientations (left/right datapath + top/bottom bus rails).
    if (!route.isEmpty()) {
        auto drawArrow = [&](const QPointF& tip, const QPointF& dir, double size) {
            const double len = std::hypot(dir.x(), dir.y());
            if (len < 1e-3) return;
            const QPointF u(dir.x() / len, dir.y() / len);
            const QPointF n(-u.y(), u.x());
            QPolygonF arrow;
            arrow << tip
                  << (tip - u * (1.7 * size) + n * size)
                  << (tip - u * (1.7 * size) - n * size);
            painter->setPen(Qt::NoPen);
            painter->setBrush(stroke);
            painter->drawPolygon(arrow);
        };

        const double size = isInterface ? 7.0 : (quietBus ? 4.2 : 5.2);
        const QPointF tip = route.currentPosition();
        const QPointF beforeTip = route.pointAtPercent(0.98);
        drawArrow(tip, tip - beforeTip, size);

        if (bidirectional_ && isGrouped()) {
            const QPointF startTip = route.pointAtPercent(0.0);
            const QPointF afterStart = route.pointAtPercent(0.02);
            drawArrow(startTip, startTip - afterStart, size);
        }
    }

    // 4. Label pill at the midpoint: compact count badge when collapsed, or
    //    full "name: VALUE" pill when pinned/extracted, selected, or hovered.
    if (!labelRect_.isEmpty()) {
        const bool quietCollapsed =
            collapsed_ && !wire_.pinned && !selected && !hovered_ && !spotlighted_ && !flagged;
        if (quietCollapsed && isGrouped()) {
            const QFont font = monospaceFont(7.5);
            const QString badge = bidirectional_
                                      ? QStringLiteral("%1↔").arg(groupMembers_.size())
                                      : QString::number(groupMembers_.size());
            painter->setPen(QPen(QColor(0x52, 0x67, 0x7a), 1.0));
            painter->setBrush(colors::pillFill());
            painter->drawRoundedRect(labelRect_, labelRect_.height() / 2.0, labelRect_.height() / 2.0);
            painter->setFont(font);
            painter->setPen(colors::textMuted());
            painter->drawText(labelRect_, Qt::AlignCenter, badge);
        } else {
            const QFont font = monospaceFont(8.0);
            const QFontMetricsF metrics(font);
            const LabelParts parts = labelParts();

            const QColor pillBorder =
                flagged ? colors::error()
                         : (selected ? colors::accent()
                                     : (bitLvl == BitLevel::High ? colors::bitHigh() : colors::pillBorder()));
            painter->setPen(QPen(pillBorder, bitLvl == BitLevel::High ? 1.3 : 1.0));
            painter->setBrush(colors::pillFill());
            painter->drawRoundedRect(labelRect_, labelRect_.height() / 2, labelRect_.height() / 2);

            painter->setFont(font);
            const QRectF textArea = labelRect_.adjusted(kLabelPadX, 0, -kLabelPadX, 0);
            if (parts.value.isEmpty()) {
                painter->setPen(isInterface ? colors::interfaceWire().lighter(115) : colors::textMuted());
                painter->drawText(textArea, Qt::AlignVCenter | Qt::AlignLeft,
                                  metrics.elidedText(parts.name, Qt::ElideRight, textArea.width()));
            } else {
                // Name in muted grey, then the value in its state color. The value
                // keeps its full width (up to half the pill); the name gets the rest.
                const double valueWidth = std::min(metrics.horizontalAdvance(parts.value), textArea.width() / 2);
                const double nameWidth =
                    std::min(metrics.horizontalAdvance(parts.name), textArea.width() - valueWidth);
                painter->setPen(colors::textMuted());
                painter->drawText(QRectF(textArea.left(), textArea.top(), nameWidth, textArea.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft,
                                  metrics.elidedText(parts.name, Qt::ElideRight, nameWidth));
                const QRectF valueArea(textArea.left() + nameWidth, textArea.top(),
                                       textArea.width() - nameWidth, textArea.height());
                QFont valFont = font;
                if (bitLvl == BitLevel::High) valFont.setBold(true);
                painter->setFont(valFont);
                const QColor valColor = bitLvl == BitLevel::High
                                            ? colors::bitHigh()
                                            : (bitLvl == BitLevel::Low ? colors::bitLowText()
                                                                       : colorForLiveState(isGrouped() ? groupLiveState_ : liveState_));
                painter->setPen(valColor);
                painter->drawText(valueArea, Qt::AlignVCenter | Qt::AlignLeft,
                                  metrics.elidedText(parts.value, Qt::ElideRight, valueArea.width()));
            }
        }
    }
}

QVariant WireItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemSelectedHasChanged && (collapsed_ || busRail_)) {
        refreshLabelGeometry();
    }
    return QGraphicsPathItem::itemChange(change, value);
}

void WireItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = true;
    if (collapsed_ || busRail_) {
        refreshLabelGeometry();
    }
    update();
    QGraphicsPathItem::hoverEnterEvent(event);
}

void WireItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = false;
    if (collapsed_ || busRail_) {
        refreshLabelGeometry();
    }
    update();
    QGraphicsPathItem::hoverLeaveEvent(event);
}

void WireItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event)
{
    // Double-clicking a grouped bundle (or any wire belonging to a multi-signal
    // block-to-block connection) toggles expanding/collapsing its wires on canvas.
    if (auto* diagScene = qobject_cast<DiagramScene*>(scene())) {
        if (diagScene->toggleGroupExpandedForWire(this)) {
            event->accept();
            return;
        }
    }
    QGraphicsPathItem::mouseDoubleClickEvent(event);
}

} // namespace circus::ui
