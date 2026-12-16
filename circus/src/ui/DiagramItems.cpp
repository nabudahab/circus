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
    setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
    // Hover events drive the subtle outline highlight under the mouse.
    setAcceptHoverEvents(true);
    // Blocks sit above wires so wires tuck neatly under the cards.
    setZValue(1.0);

    setPos(block_.x, block_.y);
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
    refreshPorts();
}

void BlockItem::detachWire(WireItem* wire)
{
    wires_.removeAll(wire);
    refreshPorts();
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
    struct Entry {
        QString name;
        double  peerY;
    };
    QList<Entry> entries;
    for (const WireItem* wire : wires_) {
        if (!wire->isVisible() || wire->isBusRail() || wire->sourceBlock() != this) {
            continue;
        }
        const QString name = portNameFor(wire, true);
        const double peerY = wire->targetBlock() != nullptr
                                 ? wire->targetBlock()->sceneBoundingRect().center().y()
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

void BlockItem::refreshPorts()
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

    for (WireItem* wire : wires_) {
        wire->updatePath();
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
    } else if (wire != nullptr && wire->isBusRail()) {
        // 4-sided anchoring: Top Control Rail wires attach along the top edge,
        // Bottom Feedback Rail wires attach along the bottom edge, sorted by
        // peer X so vertical stems never cross.
        const bool isTop = wire->isTopBusRail();
        QList<const WireItem*> edgeWires;
        for (const WireItem* w : wires_) {
            if (w->isVisible() && w->isBusRail() && w->isTopBusRail() == isTop) {
                edgeWires.append(w);
            }
        }
        auto peerX = [this](const WireItem* w) {
            const BlockItem* peer = (w->sourceBlock() == this) ? w->targetBlock() : w->sourceBlock();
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
    } else if (wireLeavesHere) {
        const int row = std::max<qsizetype>(0, cachedOutputPorts_.indexOf(portNameFor(wire, true)));
        const double y = portRowY(row);
        local = QPointF(shapeEdgeX(block_.shape, bodyRect(), y, true), y);
    } else {
        const int row = std::max<qsizetype>(0, cachedInputPorts_.indexOf(portNameFor(wire, false)));
        const double y = portRowY(row);
        local = QPointF(shapeEdgeX(block_.shape, bodyRect(), y, false), y);
    }
    // mapToScene converts from this item's local coordinates to the scene.
    return mapToScene(local);
}

void BlockItem::setFlagged(bool flagged, const QString& message)
{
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

void BlockItem::setLiveValue(const QString& value, LiveState state, const QString& source)
{
    liveValue_ = value;
    liveState_ = state;
    liveSource_ = source;
    updateToolTip();
    update();
}

void BlockItem::clearLiveValue()
{
    liveValue_.clear();
    liveSource_.clear();
    liveState_ = LiveState::Missing;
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
    if (isPin()) {
        QPainterPath path;
        path.addRoundedRect(bodyRect(), kCornerRadius, kCornerRadius);
        return path;
    }
    return buildBlockShapePath(block_.shape, bodyRect(),
                               QString::fromStdString(block_.customSvgPath), kCornerRadius);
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
    const QPainterPath card = buildBlockShapePath(
        block_.shape, body, QString::fromStdString(block_.customSvgPath), kCornerRadius);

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
    const double badgeReserve = (hasSubdiagram_ ? 22.0 : 0.0) + (block_.source.isValid() ? 30.0 : 0.0) + 14.0;
    const QRectF titleRect(body.left() + 10, body.top(), std::max(24.0, body.width() - badgeReserve), kHeaderHeight);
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
        drawDot(QPointF(body.right(), y));
        painter->setPen(colors::textMuted());
        painter->drawText(QRectF(body.right() - 10 - labelWidth, y - kPortRowHeight / 2, labelWidth,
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
        painter->setPen(QPen(QColor(0x4a, 0x67, 0x7c), 1.0));
        painter->setBrush(QColor(0x16, 0x20, 0x2a, 220));
        painter->drawRoundedRect(pill, bh / 2.0, bh / 2.0);
        painter->setFont(badgeFont);
        painter->setPen(QColor(0x7c, 0xa8, 0xc2));
        painter->drawText(pill, Qt::AlignCenter, text);
    }
}

void BlockItem::paintPin(QPainter* painter)
{
    const QRectF body = bodyRect();
    const bool input = block_.kind == circus::BlockKind::InputPin;
    const bool selected = isSelected();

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

    // Glow for selection or a mismatch finding.
    if (flagged_ || selected) {
        QPen glow(flagged_ ? colors::errorSoft() : colors::accentSoft(), 6.0);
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
        const QFont valueFont = monospaceFont(8.5);
        const QFontMetricsF metrics(valueFont);
        const QString text = metrics.elidedText(liveValue_, Qt::ElideMiddle, body.width() - 16);
        const double pillWidth = metrics.horizontalAdvance(text) + 16;
        const QRectF pill(body.left() + 4, body.bottom() + kPinPillGap, pillWidth, kPillHeight);

        painter->setPen(QPen(colors::pillBorder(), 1.0));
        painter->setBrush(colors::pillFill());
        painter->drawRoundedRect(pill, kPillHeight / 2, kPillHeight / 2);
        painter->setFont(valueFont);
        painter->setPen(colorForLiveState(liveState_));
        painter->drawText(pill, Qt::AlignCenter, text);
    }
}

QVariant BlockItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemPositionChange) {
        // The position is about to change: round it to the snap grid. The
        // value we return is the position Qt actually applies.
        const QPointF requested = value.toPointF();
        return QPointF(std::round(requested.x() / kSnap) * kSnap,
                       std::round(requested.y() / kSnap) * kSnap);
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

void BlockItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event)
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
    event->accept();
}

void BlockItem::contextMenuEvent(QGraphicsSceneContextMenuEvent* event)
{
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
    updateLabelGeometry();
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

    if (busRail_) {
        // Long-range (multi-column) or backward feedback wire: start and end
        // sit on the top/bottom edges of their blocks, so the wire goes
        // straight up/down to the shared perimeter bus rail, horizontally along
        // railY_, and straight into the target's top/bottom edge.
        points = {start,
                  QPointF(start.x(), railY_),
                  QPointF(end.x(), railY_),
                  end};
    } else if (end.x() - start.x() >= 2 * stub) {
        // Primary adjacent-column datapath wire: all wires fanning out from the
        // same source block share ONE clean vertical trunk X coordinate, just
        // like textbook CPU schematics, instead of staggered parallel ladders.
        const double span = end.x() - start.x();
        const double trunkX = start.x() + stub + 24.0 + static_cast<double>(srcHash % 5) * 18.0;
        const double midX = std::round(std::clamp(trunkX, start.x() + stub, end.x() - stub));
        (void)span;
        points = {start, QPointF(midX, start.y()), QPointF(midX, end.y()), end};
    } else {
        // Same-column or short backward route: neat loop around the pair.
        const double below = std::max(source_->sceneBoundingRect().bottom(),
                                      target_->sceneBoundingRect().bottom()) +
                             22.0 + static_cast<double>(wireHash % 5) * 12.0;
        const double outStub = stub + static_cast<double>(srcHash % 4) * 10.0;
        const double inStub = stub + static_cast<double>(wireHash % 4) * 10.0;
        points = {start,
                  QPointF(start.x() + outStub, start.y()),
                  QPointF(start.x() + outStub, below),
                  QPointF(end.x() - inStub, below),
                  QPointF(end.x() - inStub, end.y()),
                  end};
    }

    // setPath() notifies the scene about the geometry change by itself.
    setPath(roundedPolyline(points, 10.0));
    updateLabelGeometry();
}

QString WireItem::editLabel() const
{
    if (isGrouped()) {
        return QStringLiteral("%1 signals ▸").arg(groupMembers_.size());
    }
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
}

void WireItem::clearGroup()
{
    if (groupMembers_.isEmpty() && !bidirectional_ && groupLiveSummary_.isEmpty()) {
        return;
    }
    groupMembers_.clear();
    bidirectional_ = false;
    groupLiveSummary_.clear();
    updateLabelGeometry();
    updateToolTip();
    update();
}

void WireItem::setCollapsed(bool collapsed)
{
    if (collapsed_ == collapsed) {
        return;
    }
    collapsed_ = collapsed;
    updateLabelGeometry();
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
    updateLabelGeometry();
    update();
}

void WireItem::setShowBusAtRest(bool show)
{
    if (showBusAtRest_ == show) {
        return;
    }
    showBusAtRest_ = show;
    updateLabelGeometry();
    update();
}

bool WireItem::isHiddenTunnel() const
{
    return busRail_ && !showBusAtRest_ && !wire_.pinned && !isSelected() && !hovered_ && !spotlighted_ &&
           !flagged_;
}

void WireItem::setSpotlighted(bool spotlighted)
{
    if (spotlighted_ == spotlighted) {
        return;
    }
    spotlighted_ = spotlighted;
    updateLabelGeometry();
    update();
}

void WireItem::refreshGroupSummary()
{
    if (!isGrouped()) {
        groupLiveSummary_.clear();
        return;
    }
    QStringList previews;
    bool anyLive = false;
    for (const WireItem* member : groupMembers_) {
        if (!member->hasLiveValue()) continue;
        anyLive = true;
        if (member->liveValue().isEmpty() || member->liveValue() == QStringLiteral("—")) continue;
        const QString shortName = QString::fromStdString(
            !member->wire().targetPort.empty() ? member->wire().targetPort : member->wire().signalName);
        const QString entry = QStringLiteral("%1=%2").arg(shortName, member->liveValue());
        if (!member->wire().enumType.empty()) {
            previews.prepend(entry);
        } else {
            previews.append(entry);
        }
    }
    if (anyLive && !previews.isEmpty()) {
        QStringList shown = previews.mid(0, 2);
        if (previews.size() > 2) {
            shown << QStringLiteral("…");
        }
        groupLiveSummary_ = shown.join(QStringLiteral(", "));
    } else {
        groupLiveSummary_.clear();
    }
    updateLabelGeometry();
    updateToolTip();
    update();
}

void WireItem::setFlagged(bool flagged, const QString& message)
{
    flagged_ = flagged;
    flagMessage_ = flagged ? message : QString();
    updateToolTip();
    update();
}

void WireItem::setLiveValue(const QString& value, LiveState state, const QString& source)
{
    liveActive_ = true;
    liveValue_ = value;
    liveState_ = state;
    liveSource_ = source;
    updateLabelGeometry();
    updateToolTip();
    update();
}

void WireItem::clearLiveValue()
{
    liveActive_ = false;
    liveValue_.clear();
    liveSource_.clear();
    liveState_ = LiveState::Missing;
    updateLabelGeometry();
    updateToolTip();
    update();
}

namespace {

// The two halves of a wire label: a muted name and a bright value.
struct LabelParts {
    QString name;
    QString value;
};

constexpr double kLabelMaxWidth = 280.0;
constexpr double kLabelPadX = 7.0;

} // namespace

// Splits the wire's label into the name part and the (optional) value part.
static LabelParts labelPartsFor(const WireItem& item)
{
    if (item.isGrouped()) {
        const QString head = QStringLiteral("%1 signals ▸").arg(item.groupMembers().size());
        if (!item.hasLiveValue()) {
            return {head, QString()};
        }
        QStringList previews;
        for (const WireItem* member : item.groupMembers()) {
            if (!member->hasLiveValue() || member->liveValue().isEmpty() ||
                member->liveValue() == QStringLiteral("—")) {
                continue;
            }
            const QString shortName = QString::fromStdString(
                !member->wire().targetPort.empty() ? member->wire().targetPort
                                                   : member->wire().signalName);
            const QString entry = QStringLiteral("%1=%2").arg(shortName, member->liveValue());
            if (!member->wire().enumType.empty()) {
                previews.prepend(entry);
            } else {
                previews.append(entry);
            }
        }
        if (previews.isEmpty()) {
            return {head, QString()};
        }
        QStringList shown = previews.mid(0, 2);
        if (previews.size() > 2) {
            shown << QStringLiteral("…");
        }
        return {head + QStringLiteral("  "), shown.join(QStringLiteral(", "))};
    }
    if (!item.hasLiveValue()) {
        return {item.editLabel(), QString()};
    }
    const circus::DiagramWire& w = item.wire();
    const std::string& name = w.signalName.empty() ? w.interfaceName : w.signalName;
    const QString prefix = w.pinned ? QStringLiteral("[pin] ") : QString();
    return {prefix + QString::fromStdString(name) + QStringLiteral(": "), item.liveValue()};
}

void WireItem::updateLabelGeometry()
{
    // The label rectangle is part of boundingRect(), so warn the scene first.
    prepareGeometryChange();

    if (path().isEmpty() || isHiddenTunnel()) {
        labelRect_ = QRectF();
        return;
    }

    // In collapsed mode, unpinned submodule-to-submodule wires stay visually
    // quiet until selected, hovered, spotlighted, flagged, or pinned/extracted:
    //   - Background bus/feedback rail or single-signal wire: no pill at all.
    //   - Primary multi-signal bundle: tiny compact count badge (e.g. "5").
    const bool quietCollapsed =
        collapsed_ && !wire_.pinned && !isSelected() && !hovered_ && !spotlighted_ && !flagged_;
    if (quietCollapsed) {
        if (!isGrouped() || busRail_) {
            labelRect_ = QRectF();
            return;
        }
        const QFontMetricsF metrics(monospaceFont(7.5));
        const QString badge = bidirectional_
                                  ? QStringLiteral("%1↔").arg(groupMembers_.size())
                                  : QString::number(groupMembers_.size());
        const double width = std::max(18.0, metrics.horizontalAdvance(badge) + 10.0);
        const double height = metrics.height() + 4.0;
        const QPointF mid = path().pointAtPercent(0.5);
        labelRect_ = QRectF(mid.x() - width / 2.0, mid.y() - height / 2.0, width, height);
        return;
    }

    const QFontMetricsF metrics(monospaceFont(8.0));
    const LabelParts parts = labelPartsFor(*this);
    const double textWidth = std::min(
        kLabelMaxWidth, metrics.horizontalAdvance(parts.name) + metrics.horizontalAdvance(parts.value));
    const double width = textWidth + 2 * kLabelPadX;
    const double height = metrics.height() + 6.0;

    // Center the pill on the point halfway along the route.
    const QPointF mid = path().pointAtPercent(0.5);
    labelRect_ = QRectF(mid.x() - width / 2.0, mid.y() - height / 2.0, width, height);
}

void WireItem::updateToolTip()
{
    QStringList lines;
    if (isGrouped()) {
        const QString srcName = source_ != nullptr ? QString::fromStdString(source_->block().instanceName)
                                                   : QStringLiteral("?");
        const QString dstName = target_ != nullptr ? QString::fromStdString(target_->block().instanceName)
                                                   : QStringLiteral("?");
        lines << QStringLiteral("Grouped connection: %1  ->  %2  (%3 signals)")
                     .arg(srcName, dstName)
                     .arg(groupMembers_.size());
        for (const WireItem* member : groupMembers_) {
            QString row = QStringLiteral("  • %1").arg(member->editLabel());
            if (member->hasLiveValue()) {
                row += QStringLiteral("  =  %1").arg(member->liveValue());
            }
            lines << row;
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
    return path().boundingRect().adjusted(-10, -10, 10, 10).united(labelRect_.adjusted(-2, -2, 2, 2));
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
    const bool highlighted = selected || hovered_ || spotlighted_ || wire_.pinned;
    const bool quietBus = busRail_ && !highlighted && !flagged_;
    const QPainterPath route = path();

    // Calm schematic color hierarchy:
    //   - Primary datapath wire at rest: refined muted slate-grey.
    //   - Background bus/control/feedback rail at rest: subtle dashed steel-teal.
    //   - Selected, hovered, spotlighted, or pinned wire: crisp bright cyan.
    QColor stroke = isInterface ? colors::interfaceWire() : colors::signalWire();
    if (flagged_) {
        stroke = colors::error();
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

    // 1. Soft halo when selected or flagged.
    if (selected || flagged_) {
        painter->setPen(makePen(flagged_ ? colors::errorSoft() : colors::accentSoft(),
                                isInterface ? 11.0 : 8.0));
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
        painter->setPen(makePen(stroke, highlighted ? 1.8 : 1.1, Qt::DashLine));
        painter->drawPath(route);
    } else if (isGrouped()) {
        painter->setPen(makePen(stroke, highlighted ? 2.4 : 1.9));
        painter->drawPath(route);
    } else {
        painter->setPen(makePen(stroke, highlighted ? 2.1 : 1.5));
        painter->drawPath(route);
    }

    // 2b. T-junction dots where shared-trunk bus wires tap into their common
    //     horizontal perimeter rail.
    if (busRail_ && sharedTrunk_ && source_ != nullptr && target_ != nullptr) {
        const QPointF startPt = route.pointAtPercent(0.0);
        const QPointF endPt = route.currentPosition();
        painter->setPen(Qt::NoPen);
        painter->setBrush(stroke);
        const double dotR = highlighted ? 3.2 : 2.3;
        painter->drawEllipse(QPointF(startPt.x(), railY_), dotR, dotR);
        painter->drawEllipse(QPointF(endPt.x(), railY_), dotR, dotR);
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
            collapsed_ && !wire_.pinned && !selected && !hovered_ && !spotlighted_ && !flagged_;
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
            const LabelParts parts = labelPartsFor(*this);

            painter->setPen(QPen(flagged_ ? colors::error() : (selected ? colors::accent() : colors::pillBorder()),
                                 1.0));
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
                painter->setPen(colorForLiveState(liveState_));
                painter->drawText(valueArea, Qt::AlignVCenter | Qt::AlignLeft,
                                  metrics.elidedText(parts.value, Qt::ElideRight, valueArea.width()));
            }
        }
    }
}

QVariant WireItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemSelectedHasChanged && collapsed_) {
        updateLabelGeometry();
    }
    return QGraphicsPathItem::itemChange(change, value);
}

void WireItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = true;
    if (collapsed_) {
        updateLabelGeometry();
    }
    update();
    QGraphicsPathItem::hoverEnterEvent(event);
}

void WireItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = false;
    if (collapsed_) {
        updateLabelGeometry();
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
