// =============================================================================
// FsmScene.cpp - Interactive QGraphicsScene for FSM state transition diagrams
// =============================================================================

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/FsmScene.hpp"

#include "core/FsmGenerator.hpp"
#include "ui/Theme.hpp"

#include <QCursor>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsPathItem>
#include <QGraphicsPolygonItem>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace circus::ui {

namespace {

constexpr double kGridStep = 20.0;
constexpr double kPi = 3.14159265358979323846;

double snapGrid(double v) {
    return std::round(v / kGridStep) * kGridStep;
}

QColor parseStateTint(const std::string& hex, bool isLight) {
    if (!hex.empty()) {
        QColor c(QString::fromStdString(hex));
        if (c.isValid()) {
            if (isLight) {
                return c.lighter(220);
            }
            return c;
        }
    }
    return isLight ? QColor(255, 255, 255) : QColor(24, 29, 38);
}

QColor stateBorderForTint(const std::string& hex, bool isReset, bool isLight) {
    if (isReset) {
        return isLight ? QColor(15, 23, 42) : QColor(236, 242, 248);
    }
    if (!hex.empty()) {
        QColor c(QString::fromStdString(hex));
        if (c.isValid()) {
            return isLight ? c.darker(115) : c.lighter(175);
        }
    }
    return isLight ? QColor(100, 116, 139) : QColor(148, 163, 184);
}

QPolygonF makeArrowHead(const QPointF& tip, const QPointF& dirUnit, double size = 10.0) {
    const QPointF perp(-dirUnit.y(), dirUnit.x());
    const QPointF base = tip - dirUnit * size;
    const QPointF left = base + perp * (size * 0.45);
    const QPointF right = base - perp * (size * 0.45);
    return QPolygonF({tip, left, right});
}

bool sameOutputAssigns(const std::vector<circus::FsmOutputAssign>& a,
                       const std::vector<circus::FsmOutputAssign>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].signal != b[i].signal || a[i].value != b[i].value ||
            a[i].condition != b[i].condition) {
            return false;
        }
    }
    return true;
}

bool samePorts(const std::vector<circus::FsmPort>& a,
               const std::vector<circus::FsmPort>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].dir != b[i].dir || a[i].width != b[i].width ||
            a[i].enumType != b[i].enumType || a[i].defaultValue != b[i].defaultValue) {
            return false;
        }
    }
    return true;
}

bool sameStateProps(const circus::FsmState& a, const circus::FsmState& b) {
    return a.name == b.name && a.color == b.color &&
           std::abs(a.radius - b.radius) < 1e-6 &&
           sameOutputAssigns(a.outputs, b.outputs);
}

bool sameTransitionProps(const circus::FsmTransition& a, const circus::FsmTransition& b) {
    return a.condition == b.condition && a.priority == b.priority &&
           std::abs(a.ctrlOffsetX - b.ctrlOffsetX) < 1e-6 &&
           std::abs(a.ctrlOffsetY - b.ctrlOffsetY) < 1e-6 &&
           sameOutputAssigns(a.mealyOutputs, b.mealyOutputs);
}

bool sameMetaSettings(const circus::FsmSpec& a, const circus::FsmSpec& b) {
    return a.stateTypeName == b.stateTypeName &&
           a.encoding == b.encoding &&
           a.resetKind == b.resetKind &&
           a.exposeStatePort == b.exposeStatePort &&
           a.showOutputsOnStates == b.showOutputsOnStates &&
           a.resetStateId == b.resetStateId &&
           samePorts(a.inputs, b.inputs) &&
           samePorts(a.outputs, b.outputs);
}

} // namespace

// =============================================================================
// FsmStateItem
// =============================================================================

FsmStateItem::FsmStateItem(const circus::FsmState& state, QGraphicsItem* parent)
    : QGraphicsObject(parent), state_(state) {
    setPos(state_.x, state_.y);
    setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
    setAcceptHoverEvents(true);
    setZValue(2.0);
}

void FsmStateItem::setState(const circus::FsmState& state) {
    prepareGeometryChange();
    state_ = state;
    state_.x = pos().x();
    state_.y = pos().y();
    for (FsmTransitionItem* tr : transitions_) {
        tr->rebuildGeometry();
    }
    update();
}

void FsmStateItem::setResetState(bool isReset) {
    if (isReset_ == isReset) return;
    prepareGeometryChange();
    isReset_ = isReset;
    update();
}

void FsmStateItem::setShowOutputs(bool show) {
    if (showOutputs_ == show) return;
    prepareGeometryChange();
    showOutputs_ = show;
    for (FsmTransitionItem* tr : transitions_) {
        tr->rebuildGeometry();
    }
    update();
}

void FsmStateItem::setSimActive(bool active) {
    if (simActive_ == active) return;
    simActive_ = active;
    update();
}

void FsmStateItem::setDropTarget(bool target) {
    if (dropTarget_ == target) return;
    dropTarget_ = target;
    update();
}

bool FsmStateItem::isOnConnectorRim(const QPointF& itemLocalPos) const {
    const double r = effectiveRadius();
    const double d = std::hypot(itemLocalPos.x(), itemLocalPos.y());
    const double inner = std::max(18.0, r - 10.0);
    return d > inner && d <= r + 10.0;
}

QStringList FsmStateItem::formattedOutputLines() const {
    QStringList lines;
    if (!showOutputs_) return lines;
    for (const auto& oa : state_.outputs) {
        if (oa.signal.empty() || oa.value.empty()) continue;
        QString line = QStringLiteral("%1 = %2")
                           .arg(QString::fromStdString(oa.signal),
                                QString::fromStdString(oa.value));
        if (!oa.condition.empty()) {
            line = QStringLiteral("if (%1) %2")
                       .arg(QString::fromStdString(oa.condition), line);
        }
        if (line.size() > 28) {
            line = line.left(26) + QStringLiteral("...");
        }
        lines.append(line);
        if (lines.size() >= 6) {
            if (static_cast<int>(state_.outputs.size()) > 6) {
                lines.append(QStringLiteral("+%1 more").arg(state_.outputs.size() - 6));
            }
            break;
        }
    }
    return lines;
}

double FsmStateItem::effectiveRadius() const {
    double r = std::max(40.0, state_.radius);
    if (showOutputs_ && !state_.outputs.empty()) {
        const int extra = std::min<int>(6, static_cast<int>(state_.outputs.size()));
        r = std::max(r, 48.0 + extra * 7.0);
    }
    const QString name = QString::fromStdString(state_.name);
    if (name.size() > 8) {
        r = std::max(r, 42.0 + (name.size() - 6) * 4.5);
    }
    return std::min(r, 115.0);
}

void FsmStateItem::addTransition(FsmTransitionItem* tr) {
    if (tr != nullptr && !transitions_.contains(tr)) {
        transitions_.append(tr);
    }
}

void FsmStateItem::removeTransition(FsmTransitionItem* tr) {
    transitions_.removeAll(tr);
}

QRectF FsmStateItem::boundingRect() const {
    const double r = effectiveRadius() + 18.0;
    const double leftPad = isReset_ ? 34.0 : 0.0;
    return QRectF(-r - leftPad, -r, 2.0 * r + leftPad, 2.0 * r);
}

QPainterPath FsmStateItem::shape() const {
    const double r = effectiveRadius() + 10.0;
    QPainterPath p;
    p.addEllipse(QPointF(0.0, 0.0), r, r);
    return p;
}

void FsmStateItem::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    const double r = effectiveRadius();
    const bool light = colors::isLight();

    // Live simulation glow halo when this state is active in the VCD waveform.
    if (simActive_) {
        QColor glow = colors::valueLive();
        glow.setAlpha(65);
        painter->setPen(Qt::NoPen);
        painter->setBrush(glow);
        painter->drawEllipse(QPointF(0.0, 0.0), r + 10.0, r + 10.0);
    }

    // Drop target halo while dragging a new transition onto this state.
    if (dropTarget_) {
        QColor halo = colors::accent();
        halo.setAlpha(75);
        painter->setPen(QPen(colors::accent(), 2.0, Qt::DashLine));
        painter->setBrush(halo);
        painter->drawEllipse(QPointF(0.0, 0.0), r + 8.0, r + 8.0);
    }

    // Selection glow ring.
    if (isSelected()) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(colors::accentSoft());
        painter->drawEllipse(QPointF(0.0, 0.0), r + 6.0, r + 6.0);
    }

    // Main circle fill & border.
    const QColor fill = parseStateTint(state_.color, light);
    QColor border = stateBorderForTint(state_.color, isReset_, light);
    double penW = isReset_ ? 2.2 : 1.6;
    if (simActive_) {
        border = colors::valueLive();
        penW = 2.8;
    } else if (dropTarget_) {
        border = colors::accent();
        penW = 2.6;
    } else if (isSelected()) {
        border = colors::accent();
        penW = 2.4;
    } else if (hovered_) {
        border = colors::accent().lighter(115);
        penW = 2.0;
    }

    painter->setBrush(fill);
    painter->setPen(QPen(border, penW));
    painter->drawEllipse(QPointF(0.0, 0.0), r, r);

    // Subtle outer connector affordance when hovering a state circle so users
    // immediately see they can drag from the border to draw a transition.
    if (hovered_ && !dropTarget_) {
        QColor ringColor = colors::accent();
        ringColor.setAlpha(rimHovered_ ? 160 : 75);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(ringColor, rimHovered_ ? 1.5 : 1.1, Qt::DotLine));
        painter->drawEllipse(QPointF(0.0, 0.0), r + 4.0, r + 4.0);

        if (rimHovered_) {
            const QPointF handlePos(r * std::cos(rimAngle_), r * std::sin(rimAngle_));
            painter->setBrush(colors::accent());
            painter->setPen(QPen(light ? QColor(255, 255, 255) : QColor(15, 23, 42), 1.6));
            painter->drawEllipse(handlePos, 5.5, 5.5);
        }
    }

    // Double inner ring + short entry arrow for reset state.
    if (isReset_) {
        QPen innerPen(border, 1.1);
        innerPen.setStyle(Qt::SolidLine);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(innerPen);
        painter->drawEllipse(QPointF(0.0, 0.0), r - 4.5, r - 4.5);

        const QPointF start(-r - 26.0, 0.0);
        const QPointF tip(-r - 1.0, 0.0);
        painter->setPen(QPen(border, 1.6));
        painter->drawLine(start, tip);
        painter->setBrush(border);
        painter->setPen(Qt::NoPen);
        painter->drawPolygon(makeArrowHead(tip, QPointF(1.0, 0.0), 8.0));
    }

    // State title & optional Moore/Mealy output lines.
    const QString title = state_.name.empty()
        ? QStringLiteral("STATE")
        : QString::fromStdString(state_.name);
    const QStringList outLines = formattedOutputLines();

    QFont titleFont = monospaceFont(outLines.isEmpty() ? 11.0 : 9.5);
    titleFont.setBold(true);

    if (outLines.isEmpty()) {
        painter->setFont(titleFont);
        painter->setPen(colors::textPrimary());
        painter->drawText(QRectF(-r + 8.0, -r + 8.0, 2.0 * (r - 8.0), 2.0 * (r - 8.0)),
                          Qt::AlignCenter | Qt::TextWordWrap, title);
    } else {
        QFont outFont = monospaceFont(7.6);
        const QFontMetricsF titleFm(titleFont);
        const QFontMetricsF outFm(outFont);
        const double lineH = outFm.height() + 1.0;
        const double totalH = titleFm.height() + 4.0 + outLines.size() * lineH;
        double y = -totalH / 2.0;

        painter->setFont(titleFont);
        painter->setPen(colors::textPrimary());
        painter->drawText(QRectF(-r + 10.0, y, 2.0 * (r - 10.0), titleFm.height() + 2.0),
                          Qt::AlignHCenter | Qt::AlignVCenter, title);
        y += titleFm.height() + 4.0;

        painter->setFont(outFont);
        painter->setPen(colors::textMuted());
        for (const QString& line : outLines) {
            painter->drawText(QRectF(-r + 10.0, y, 2.0 * (r - 10.0), lineH),
                              Qt::AlignHCenter | Qt::AlignVCenter, line);
            y += lineH;
        }
    }

    if (simActive_) {
        QFont badgeFont = monospaceFont(7.5);
        badgeFont.setBold(true);
        painter->setFont(badgeFont);
        const QRectF badge(-26.0, r - 18.0, 52.0, 14.0);
        painter->setBrush(colors::valueLive());
        painter->setPen(Qt::NoPen);
        painter->drawRoundedRect(badge, 6.0, 6.0);
        painter->setPen(QColor(10, 20, 14));
        painter->drawText(badge, Qt::AlignCenter, QStringLiteral("ACTIVE"));
    }
}

QVariant FsmStateItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemPositionChange) {
        QPointF pt = value.toPointF();
        return QPointF(snapGrid(pt.x()), snapGrid(pt.y()));
    }
    if (change == ItemPositionHasChanged) {
        const QPointF pt = value.toPointF();
        state_.x = pt.x();
        state_.y = pt.y();
        for (FsmTransitionItem* tr : transitions_) {
            tr->rebuildGeometry();
        }
    }
    return QGraphicsObject::itemChange(change, value);
}

void FsmStateItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = true;
    const bool onRim = isOnConnectorRim(event->pos());
    rimHovered_ = onRim;
    if (onRim) {
        rimAngle_ = std::atan2(event->pos().y(), event->pos().x());
        setCursor(Qt::CrossCursor);
    } else {
        unsetCursor();
    }
    update();
    QGraphicsObject::hoverEnterEvent(event);
}

void FsmStateItem::hoverMoveEvent(QGraphicsSceneHoverEvent* event) {
    const bool onRim = isOnConnectorRim(event->pos());
    const double angle = std::atan2(event->pos().y(), event->pos().x());
    if (onRim != rimHovered_ || (onRim && std::abs(angle - rimAngle_) > 0.03)) {
        rimHovered_ = onRim;
        rimAngle_ = angle;
        if (onRim) {
            setCursor(Qt::CrossCursor);
        } else {
            unsetCursor();
        }
        update();
    }
    QGraphicsObject::hoverMoveEvent(event);
}

void FsmStateItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = false;
    rimHovered_ = false;
    unsetCursor();
    update();
    QGraphicsObject::hoverLeaveEvent(event);
}

void FsmStateItem::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (auto* sc = qobject_cast<FsmScene*>(scene())) {
        Q_EMIT sc->stateDoubleClicked(id());
    }
    QGraphicsObject::mouseDoubleClickEvent(event);
}

// =============================================================================
// FsmTransitionItem
// =============================================================================

FsmTransitionItem::FsmTransitionItem(const circus::FsmTransition& transition,
                                     FsmStateItem* fromState,
                                     FsmStateItem* toState,
                                     QGraphicsItem* parent)
    : QGraphicsObject(parent), transition_(transition), from_(fromState), to_(toState) {
    setFlags(ItemIsSelectable);
    setAcceptHoverEvents(true);
    setCursor(Qt::PointingHandCursor);
    setZValue(1.0);
    rebuildGeometry();
}

void FsmTransitionItem::setTransition(const circus::FsmTransition& transition) {
    transition_ = transition;
    rebuildGeometry();
}

void FsmTransitionItem::setCurveBias(double bias) {
    if (std::abs(curveBias_ - bias) < 0.01) return;
    curveBias_ = bias;
    rebuildGeometry();
}

void FsmTransitionItem::setPriorityBadge(int displayRank, int siblingCount) {
    if (displayRank_ == displayRank && siblingCount_ == siblingCount) return;
    displayRank_ = displayRank;
    siblingCount_ = siblingCount;
    rebuildGeometry();
}

void FsmTransitionItem::setSimActive(bool active) {
    if (simActive_ == active) return;
    simActive_ = active;
    update();
}

QString FsmTransitionItem::labelText() const {
    QString cond = QString::fromStdString(transition_.condition).trimmed();
    if (cond.isEmpty()) {
        cond = QStringLiteral("(always)");
    }
    if (siblingCount_ > 1) {
        cond = QStringLiteral("[%1] %2").arg(displayRank_ + 1).arg(cond);
    }
    return cond;
}

void FsmTransitionItem::rebuildGeometry() {
    prepareGeometryChange();
    curvePath_ = QPainterPath();
    hitPath_ = QPainterPath();
    arrowHead_.clear();
    pillRect_ = QRectF();

    if (from_ == nullptr || to_ == nullptr) {
        cachedBounds_ = QRectF();
        update();
        return;
    }

    const QPointF p1 = from_->pos();
    const QPointF p2 = to_->pos();
    const double r1 = from_->effectiveRadius();
    const double r2 = to_->effectiveRadius();

    if (from_ == to_) {
        // Self-loop drawn cleanly above the state circle.
        const double loopSpread = 0.55;
        const double baseAngle = -kPi / 2.0 + curveBias_ * 0.012;
        const double aStart = baseAngle - loopSpread;
        const double aEnd   = baseAngle + loopSpread;

        const QPointF start(p1.x() + r1 * std::cos(aStart), p1.y() + r1 * std::sin(aStart));
        const QPointF end(p1.x() + r1 * std::cos(aEnd), p1.y() + r1 * std::sin(aEnd));

        const double loopReach = r1 + 66.0 + std::abs(curveBias_) * 0.5;
        const QPointF c1(p1.x() + loopReach * std::cos(aStart - 0.18) + transition_.ctrlOffsetX,
                         p1.y() + loopReach * std::sin(aStart - 0.18) + transition_.ctrlOffsetY);
        const QPointF c2(p1.x() + loopReach * std::cos(aEnd + 0.18) + transition_.ctrlOffsetX,
                         p1.y() + loopReach * std::sin(aEnd + 0.18) + transition_.ctrlOffsetY);

        curvePath_.moveTo(start);
        curvePath_.cubicTo(c1, c2, end);

        // Tangent at t=1 is (end - c2).
        QPointF tan = end - c2;
        const double len = std::hypot(tan.x(), tan.y());
        if (len > 1e-3) {
            tan /= len;
            arrowHead_ = makeArrowHead(end, tan, 10.0);
        }
        labelPos_ = curvePath_.pointAtPercent(0.5) + QPointF(0.0, -14.0);
    } else {
        const QPointF delta = p2 - p1;
        const double dist = std::hypot(delta.x(), delta.y());
        if (dist < 1.0) {
            cachedBounds_ = QRectF();
            update();
            return;
        }
        const QPointF unit = delta / dist;
        const QPointF perp(-unit.y(), unit.x());
        const QPointF mid = (p1 + p2) * 0.5;

        const double totalBias = curveBias_;
        const QPointF ctrl = mid + perp * totalBias +
                             QPointF(transition_.ctrlOffsetX, transition_.ctrlOffsetY);

        // Start on source circle perimeter toward ctrl; end on target perimeter from ctrl.
        QPointF vStart = ctrl - p1;
        double dStart = std::hypot(vStart.x(), vStart.y());
        if (dStart < 1e-3) vStart = unit, dStart = 1.0;
        const QPointF startPt = p1 + (vStart / dStart) * r1;

        QPointF vEnd = p2 - ctrl;
        double dEnd = std::hypot(vEnd.x(), vEnd.y());
        if (dEnd < 1e-3) vEnd = unit, dEnd = 1.0;
        const QPointF endDir = vEnd / dEnd;
        const QPointF endPt = p2 - endDir * (r2 + 1.0);

        curvePath_.moveTo(startPt);
        curvePath_.quadTo(ctrl, endPt);
        arrowHead_ = makeArrowHead(endPt, endDir, 10.0);

        // Exact midpoint of quadratic Bezier at t = 0.5.
        labelPos_ = 0.25 * startPt + 0.5 * ctrl + 0.25 * endPt;
    }

    // Compute pill rectangle for label text.
    const QString text = labelText();
    QFont font = monospaceFont(8.5);
    const QFontMetricsF fm(font);
    const double padX = 8.0;
    const double padY = 3.5;
    const double w = fm.horizontalAdvance(text) + 2.0 * padX;
    const double h = fm.height() + 2.0 * padY;
    pillRect_ = QRectF(labelPos_.x() - w / 2.0, labelPos_.y() - h / 2.0, w, h);

    QPainterPathStroker stroker;
    stroker.setWidth(14.0);
    hitPath_ = stroker.createStroke(curvePath_);
    hitPath_.addRoundedRect(pillRect_.adjusted(-3.0, -3.0, 3.0, 3.0), 6.0, 6.0);

    cachedBounds_ = curvePath_.boundingRect()
                        .united(arrowHead_.boundingRect())
                        .united(pillRect_)
                        .adjusted(-12.0, -12.0, 12.0, 12.0);
    update();
}

QRectF FsmTransitionItem::boundingRect() const {
    return cachedBounds_;
}

QPainterPath FsmTransitionItem::shape() const {
    return hitPath_;
}

void FsmTransitionItem::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) {
    if (curvePath_.isEmpty()) return;
    painter->setRenderHint(QPainter::Antialiasing, true);

    QColor lineColor = colors::isLight() ? QColor(71, 85, 105) : QColor(196, 208, 224);
    double penW = 1.6;
    if (simActive_) {
        lineColor = colors::valueLive();
        penW = 2.6;
    } else if (isSelected()) {
        lineColor = colors::accent();
        penW = 2.4;
    } else if (hovered_) {
        lineColor = colors::accent().lighter(115);
        penW = 2.0;
    }

    painter->setPen(QPen(lineColor, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(curvePath_);

    if (!arrowHead_.isEmpty()) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(lineColor);
        painter->drawPolygon(arrowHead_);
    }

    // Condition pill box (matching clean pill style).
    if (!pillRect_.isEmpty()) {
        const bool isUncond = QString::fromStdString(transition_.condition).trimmed().isEmpty();
        painter->setBrush(colors::pillFill());
        QColor pillEdge = (isSelected() || simActive_) ? lineColor : colors::pillBorder();
        painter->setPen(QPen(pillEdge, isSelected() ? 1.5 : 1.0));
        painter->drawRoundedRect(pillRect_, 5.0, 5.0);

        QFont font = monospaceFont(8.5);
        if (isUncond) font.setItalic(true);
        painter->setFont(font);
        painter->setPen(isUncond ? colors::textMuted() : colors::textPrimary());
        painter->drawText(pillRect_, Qt::AlignCenter, labelText());
    }
}

void FsmTransitionItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = true;
    update();
    QGraphicsObject::hoverEnterEvent(event);
}

void FsmTransitionItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = false;
    update();
    QGraphicsObject::hoverLeaveEvent(event);
}

// =============================================================================
// FsmScene
// =============================================================================

FsmScene::FsmScene(QObject* parent) : QGraphicsScene(parent) {
    refreshSceneRect();
}

FsmScene::~FsmScene() = default;

void FsmScene::loadSpec(const circus::FsmSpec& spec) {
    loading_ = true;
    cancelPendingTransition();
    dragInProgress_ = false;
    draggedState_ = nullptr;
    clickedTransition_ = nullptr;
    draggingTransitionCurve_ = false;
    clearSelection();

    for (FsmTransitionItem* tr : transitions_) {
        removeItem(tr);
        delete tr;
    }
    transitions_.clear();

    for (FsmStateItem* st : states_) {
        removeItem(st);
        delete st;
    }
    states_.clear();

    meta_ = spec;
    meta_.states.clear();
    meta_.transitions.clear();

    for (const auto& st : spec.states) {
        addStateItem(st);
    }
    for (const auto& tr : spec.transitions) {
        addTransitionItem(tr);
    }

    applyResetMarkers();
    refreshTransitionCurves();
    refreshSceneRect();
    loading_ = false;

    if (!activeSimState_.isEmpty()) {
        setSimulationState(activeSimState_, prevSimState_);
    }
}

circus::FsmSpec FsmScene::spec() const {
    circus::FsmSpec out = meta_;
    out.states.clear();
    out.transitions.clear();
    out.states.reserve(states_.size());
    for (const FsmStateItem* item : states_) {
        circus::FsmState st = item->state();
        st.x = item->pos().x();
        st.y = item->pos().y();
        out.states.push_back(std::move(st));
    }
    out.transitions.reserve(transitions_.size());
    for (const FsmTransitionItem* item : transitions_) {
        out.transitions.push_back(item->transition());
    }
    return out;
}

FsmStateItem* FsmScene::findStateItem(const QString& id) const {
    for (FsmStateItem* item : states_) {
        if (item->id() == id) return item;
    }
    return nullptr;
}

FsmTransitionItem* FsmScene::findTransitionItem(const QString& id) const {
    for (FsmTransitionItem* item : transitions_) {
        if (item->id() == id) return item;
    }
    return nullptr;
}

FsmStateItem* FsmScene::addStateItem(const circus::FsmState& st) {
    auto* item = new FsmStateItem(st);
    item->setShowOutputs(meta_.showOutputsOnStates);
    addItem(item);
    states_.append(item);
    return item;
}

FsmTransitionItem* FsmScene::addTransitionItem(const circus::FsmTransition& tr) {
    FsmStateItem* from = findStateItem(QString::fromStdString(tr.fromStateId));
    FsmStateItem* to   = findStateItem(QString::fromStdString(tr.toStateId));
    // Keep invalid edges in the specification so validation can report
    // their missing endpoints and unrelated edits can round-trip the data.
    auto* item = new FsmTransitionItem(tr, from, to);
    addItem(item);
    transitions_.append(item);
    if (from != nullptr) {
        from->addTransition(item);
    }
    if (to != nullptr && to != from) {
        to->addTransition(item);
    }
    return item;
}

FsmStateItem* FsmScene::addNewState(const QPointF& scenePos) {
    pushUndoSnapshot();
    circus::FsmState st;
    st.id     = uniqueId("st_");
    st.name   = uniqueStateName("S");
    st.x      = snapGrid(scenePos.x());
    st.y      = snapGrid(scenePos.y());
    st.radius = 52.0;

    if (states_.isEmpty()) {
        meta_.resetStateId = st.id;
    }

    FsmStateItem* item = addStateItem(st);
    applyResetMarkers();
    clearSelection();
    item->setSelected(true);
    markModified();
    return item;
}

FsmTransitionItem* FsmScene::addTransition(FsmStateItem* from, FsmStateItem* to) {
    if (from == nullptr || to == nullptr) return nullptr;

    pushUndoSnapshot();
    int maxPrio = -1;
    for (const FsmTransitionItem* existing : from->transitions()) {
        if (existing->fromState() == from) {
            maxPrio = std::max(maxPrio, existing->transition().priority);
        }
    }

    circus::FsmTransition tr;
    tr.id          = uniqueId("tr_");
    tr.fromStateId = from->state().id;
    tr.toStateId   = to->state().id;
    tr.condition   = "";
    tr.priority    = maxPrio < std::numeric_limits<int>::max() ? maxPrio + 1 : maxPrio;

    FsmTransitionItem* item = addTransitionItem(tr);
    refreshTransitionCurves();
    clearSelection();
    if (item != nullptr) {
        item->setSelected(true);
    }
    markModified();
    return item;
}

void FsmScene::updateState(const circus::FsmState& state) {
    FsmStateItem* item = findStateItem(QString::fromStdString(state.id));
    if (item == nullptr) return;
    if (sameStateProps(item->state(), state)) return;
    pushUndoSnapshot();
    item->setState(state);
    markModified();
}

void FsmScene::updateTransition(const circus::FsmTransition& transition) {
    FsmTransitionItem* item = findTransitionItem(QString::fromStdString(transition.id));
    if (item == nullptr) return;
    if (sameTransitionProps(item->transition(), transition)) return;
    pushUndoSnapshot();
    item->setTransition(transition);
    refreshTransitionCurves();
    markModified();
}

void FsmScene::setResetStateId(const QString& stateId) {
    const std::string target = stateId.toStdString();
    if (meta_.resetStateId == target) return;
    pushUndoSnapshot();
    meta_.resetStateId = target;
    applyResetMarkers();
    markModified();
}

void FsmScene::setShowOutputsOnStates(bool show) {
    if (meta_.showOutputsOnStates == show) return;
    pushUndoSnapshot();
    meta_.showOutputsOnStates = show;
    for (FsmStateItem* st : states_) {
        st->setShowOutputs(show);
    }
    markModified();
}

void FsmScene::setMetaSettings(const circus::FsmSpec& metaOnly) {
    if (sameMetaSettings(meta_, metaOnly)) return;
    pushUndoSnapshot();
    meta_.stateTypeName       = metaOnly.stateTypeName;
    meta_.encoding            = metaOnly.encoding;
    meta_.resetKind           = metaOnly.resetKind;
    meta_.exposeStatePort     = metaOnly.exposeStatePort;
    meta_.showOutputsOnStates = metaOnly.showOutputsOnStates;
    meta_.resetStateId        = metaOnly.resetStateId;
    meta_.inputs              = metaOnly.inputs;
    meta_.outputs             = metaOnly.outputs;
    for (FsmStateItem* st : states_) {
        st->setShowOutputs(meta_.showOutputsOnStates);
    }
    applyResetMarkers();
    markModified();
}

void FsmScene::replaceSpec(const circus::FsmSpec& newSpec) {
    pushUndoSnapshot();
    loadSpec(newSpec);
    markModified();
}

void FsmScene::deleteSelection() {
    const QList<QGraphicsItem*> sel = selectedItems();
    if (sel.isEmpty()) return;

    pushUndoSnapshot();
    cancelPendingTransition();
    dragInProgress_ = false;
    draggedState_ = nullptr;
    clickedTransition_ = nullptr;
    draggingTransitionCurve_ = false;

    QList<FsmStateItem*> doomedStates;
    QList<FsmTransitionItem*> doomedTransitions;
    for (QGraphicsItem* item : sel) {
        if (auto* st = dynamic_cast<FsmStateItem*>(item)) {
            doomedStates.append(st);
        } else if (auto* tr = dynamic_cast<FsmTransitionItem*>(item)) {
            doomedTransitions.append(tr);
        }
    }

    for (FsmStateItem* st : doomedStates) {
        for (FsmTransitionItem* tr : st->transitions()) {
            if (!doomedTransitions.contains(tr)) {
                doomedTransitions.append(tr);
            }
        }
    }

    for (FsmTransitionItem* tr : doomedTransitions) {
        if (tr->fromState()) tr->fromState()->removeTransition(tr);
        if (tr->toState())   tr->toState()->removeTransition(tr);
        transitions_.removeAll(tr);
        removeItem(tr);
        delete tr;
    }

    for (FsmStateItem* st : doomedStates) {
        if (meta_.resetStateId == st->state().id) {
            meta_.resetStateId.clear();
        }
        states_.removeAll(st);
        removeItem(st);
        delete st;
    }

    if (meta_.resetStateId.empty() && !states_.isEmpty()) {
        meta_.resetStateId = states_.first()->state().id;
    }

    applyResetMarkers();
    refreshTransitionCurves();
    markModified();
}

void FsmScene::autoLayout() {
    if (states_.isEmpty()) return;
    pushUndoSnapshot();
    circus::FsmSpec current = spec();
    circus::autoLayoutFsmStates(current);
    loadSpec(current);
    markModified();
}

void FsmScene::setTransitionMode(bool enabled) {
    if (transitionMode_ == enabled) return;
    transitionMode_ = enabled;
    if (!transitionMode_) {
        cancelPendingTransition();
    }
    Q_EMIT transitionModeChanged(transitionMode_);
    Q_EMIT statusMessage(transitionMode_
                             ? tr("Transition mode (W): drag or click source to target state (Esc to cancel).")
                             : tr("Tip: drag from a state's border (or Alt+drag) to draw a transition; click a condition pill or press Enter/F2 to edit."));
}

bool FsmScene::undo() {
    if (undoStack_.empty()) return false;
    redoStack_.push_back(spec());
    circus::FsmSpec prev = std::move(undoStack_.back());
    undoStack_.pop_back();
    restoreSnapshot(prev);
    return true;
}

bool FsmScene::redo() {
    if (redoStack_.empty()) return false;
    undoStack_.push_back(spec());
    circus::FsmSpec next = std::move(redoStack_.back());
    redoStack_.pop_back();
    restoreSnapshot(next);
    return true;
}

void FsmScene::setSimulationState(const QString& activeStateName,
                                  const QString& previousStateName) {
    activeSimState_ = activeStateName;
    prevSimState_ = previousStateName;

    for (FsmStateItem* st : states_) {
        const bool match = !activeStateName.isEmpty() &&
            QString::fromStdString(st->state().name) == activeStateName;
        st->setSimActive(match);
    }

    // Two state samples only identify an edge when the state changed and
    // a single transition connects the samples.
    FsmTransitionItem* inferred = nullptr;
    if (!activeStateName.isEmpty() && !previousStateName.isEmpty() &&
        activeStateName != previousStateName) {
        for (FsmTransitionItem* tr : transitions_) {
            if (tr->fromState() == nullptr || tr->toState() == nullptr ||
                QString::fromStdString(tr->fromState()->state().name) != previousStateName ||
                QString::fromStdString(tr->toState()->state().name) != activeStateName) {
                continue;
            }
            if (inferred != nullptr) {
                inferred = nullptr;
                break;
            }
            inferred = tr;
        }
    }
    for (FsmTransitionItem* tr : transitions_) {
        tr->setSimActive(tr == inferred);
    }
}

void FsmScene::refreshTransitionCurves() {
    // Group transitions by (from, to) pair and detect reverse edges (to -> from)
    // so parallel and bidirectional arrows curve cleanly apart without colliding.
    std::map<std::pair<QString, QString>, QList<FsmTransitionItem*>> pairGroups;
    std::map<QString, QList<FsmTransitionItem*>> bySource;
    for (FsmTransitionItem* tr : transitions_) {
        if (!tr->fromState() || !tr->toState()) continue;
        pairGroups[{tr->fromState()->id(), tr->toState()->id()}].append(tr);
        bySource[tr->fromState()->id()].append(tr);
    }

    // Assign deterministic priority ranks per source state.
    for (auto& [srcId, list] : bySource) {
        std::sort(list.begin(), list.end(), [](FsmTransitionItem* a, FsmTransitionItem* b) {
            if (a->transition().priority != b->transition().priority) {
                return a->transition().priority < b->transition().priority;
            }
            return a->transition().id < b->transition().id;
        });
        for (int i = 0; i < list.size(); ++i) {
            list[i]->setPriorityBadge(i, list.size());
        }
    }

    for (const auto& [pair, list] : pairGroups) {
        const bool isSelf = (pair.first == pair.second);
        const bool hasReverse = !isSelf && pairGroups.count({pair.second, pair.first}) > 0;
        const int n = list.size();
        for (int i = 0; i < n; ++i) {
            double bias = 0.0;
            if (isSelf) {
                bias = (i - (n - 1) / 2.0) * 32.0;
            } else if (hasReverse) {
                bias = 38.0 + i * 34.0;
            } else if (n > 1) {
                bias = (i - (n - 1) / 2.0) * 44.0;
            }
            list[i]->setCurveBias(bias);
        }
    }
}

void FsmScene::drawBackground(QPainter* painter, const QRectF& rect) {
    painter->fillRect(rect, colors::canvas());

    const double left   = std::floor(rect.left() / kGridStep) * kGridStep;
    const double top    = std::floor(rect.top() / kGridStep) * kGridStep;
    const double right  = rect.right();
    const double bottom = rect.bottom();

    painter->setPen(QPen(colors::gridMajor(), 0.7));
    const double majorStep = kGridStep * 5.0;
    const double mLeft = std::floor(rect.left() / majorStep) * majorStep;
    const double mTop  = std::floor(rect.top() / majorStep) * majorStep;
    for (double x = mLeft; x <= right; x += majorStep) {
        painter->drawLine(QPointF(x, top), QPointF(x, bottom));
    }
    for (double y = mTop; y <= bottom; y += majorStep) {
        painter->drawLine(QPointF(left, y), QPointF(right, y));
    }

    painter->setPen(QPen(colors::gridDot(), 1.5));
    QVector<QPointF> pts;
    const int nx = static_cast<int>((right - left) / kGridStep) + 1;
    const int ny = static_cast<int>((bottom - top) / kGridStep) + 1;
    if (nx * ny <= 12000) {
        pts.reserve(nx * ny);
        for (double x = left; x <= right; x += kGridStep) {
            for (double y = top; y <= bottom; y += kGridStep) {
                pts.append(QPointF(x, y));
            }
        }
        painter->drawPoints(pts.constData(), pts.size());
    }
}

FsmStateItem* FsmScene::stateAt(const QPointF& scenePos) const {
    for (QGraphicsItem* item : items(scenePos)) {
        if (auto* st = dynamic_cast<FsmStateItem*>(item)) {
            return st;
        }
    }
    return nullptr;
}

FsmTransitionItem* FsmScene::transitionAt(const QPointF& scenePos) const {
    for (QGraphicsItem* item : items(scenePos)) {
        if (auto* tr = dynamic_cast<FsmTransitionItem*>(item)) {
            return tr;
        }
    }
    return nullptr;
}

void FsmScene::setDropTargetState(FsmStateItem* target) {
    if (dropTargetState_ == target) return;
    if (dropTargetState_ != nullptr) {
        dropTargetState_->setDropTarget(false);
    }
    dropTargetState_ = target;
    if (dropTargetState_ != nullptr) {
        dropTargetState_->setDropTarget(true);
    }
}

void FsmScene::startTransitionPreview(FsmStateItem* from, const QPointF& cursorScenePos) {
    pendingFrom_ = from;
    if (previewPath_ == nullptr) {
        previewPath_ = addPath(QPainterPath(), QPen(colors::accent(), 2.2, Qt::DashLine, Qt::RoundCap));
        previewPath_->setZValue(5.0);
    }
    if (previewArrow_ == nullptr) {
        previewArrow_ = addPolygon(QPolygonF(), Qt::NoPen, QBrush(colors::accent()));
        previewArrow_->setZValue(5.1);
    }
    updateTransitionPreview(cursorScenePos);
}

void FsmScene::updateTransitionPreview(const QPointF& cursorScenePos) {
    if (pendingFrom_ == nullptr || previewPath_ == nullptr || previewArrow_ == nullptr) {
        return;
    }

    FsmStateItem* target = stateAt(cursorScenePos);
    const QPointF p1 = pendingFrom_->pos();
    const double r1 = pendingFrom_->effectiveRadius();

    if (target != pendingFrom_) {
        dragTransitionLeftSource_ = true;
    } else if (QLineF(p1, cursorScenePos).length() > r1 + 10.0) {
        dragTransitionLeftSource_ = true;
    }

    const bool isSelfLoopPreview = (target == pendingFrom_ && dragTransitionLeftSource_);
    setDropTargetState((target != nullptr && (target != pendingFrom_ || isSelfLoopPreview)) ? target : nullptr);

    QPainterPath path;
    QPolygonF arrow;
    if (isSelfLoopPreview) {
        const double loopSpread = 0.55;
        const double baseAngle = -kPi / 2.0;
        const double aStart = baseAngle - loopSpread;
        const double aEnd   = baseAngle + loopSpread;
        const QPointF start(p1.x() + r1 * std::cos(aStart), p1.y() + r1 * std::sin(aStart));
        const QPointF end(p1.x() + r1 * std::cos(aEnd), p1.y() + r1 * std::sin(aEnd));
        const double loopReach = r1 + 66.0;
        const QPointF c1(p1.x() + loopReach * std::cos(aStart - 0.18),
                         p1.y() + loopReach * std::sin(aStart - 0.18));
        const QPointF c2(p1.x() + loopReach * std::cos(aEnd + 0.18),
                         p1.y() + loopReach * std::sin(aEnd + 0.18));
        path.moveTo(start);
        path.cubicTo(c1, c2, end);
        QPointF tan = end - c2;
        const double len = std::hypot(tan.x(), tan.y());
        if (len > 1e-3) {
            arrow = makeArrowHead(end, tan / len, 10.0);
        }
    } else {
        QPointF endPt = cursorScenePos;
        if (target != nullptr && target != pendingFrom_) {
            const QPointF delta = target->pos() - p1;
            const double dist = std::hypot(delta.x(), delta.y());
            if (dist > 1e-3) {
                endPt = target->pos() - (delta / dist) * (target->effectiveRadius() + 2.0);
            }
        }
        const QPointF delta = endPt - p1;
        const double dist = std::hypot(delta.x(), delta.y());
        if (dist > r1 + 2.0) {
            const QPointF unit = delta / dist;
            const QPointF startPt = p1 + unit * r1;
            path.moveTo(startPt);
            path.lineTo(endPt);
            arrow = makeArrowHead(endPt, unit, 10.0);
        }
    }

    previewPath_->setPath(path);
    previewArrow_->setPolygon(arrow);
}

void FsmScene::cancelPendingTransition() {
    pendingFrom_ = nullptr;
    dragTransitionActive_ = false;
    dragTransitionMoved_ = false;
    dragTransitionLeftSource_ = false;
    setDropTargetState(nullptr);
    if (previewPath_ != nullptr) {
        removeItem(previewPath_);
        delete previewPath_;
        previewPath_ = nullptr;
    }
    if (previewArrow_ != nullptr) {
        removeItem(previewArrow_);
        delete previewArrow_;
        previewArrow_ = nullptr;
    }
}

void FsmScene::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    if (transitionMode_ && event->button() == Qt::LeftButton) {
        FsmStateItem* hit = stateAt(event->scenePos());
        if (pendingFrom_ == nullptr) {
            if (hit != nullptr) {
                dragTransitionActive_ = true;
                dragTransitionMoved_ = false;
                dragTransitionLeftSource_ = false;
                dragTransitionPressPos_ = event->scenePos();
                startTransitionPreview(hit, event->scenePos());
                Q_EMIT statusMessage(tr("Drag to target state (or click another state; drag out & back for self-loop)."));
            }
        } else {
            if (hit != nullptr) {
                FsmStateItem* from = pendingFrom_;
                cancelPendingTransition();
                if (FsmTransitionItem* tr = addTransition(from, hit)) {
                    Q_EMIT transitionCreated(tr->id());
                }
            } else {
                cancelPendingTransition();
            }
        }
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        if (FsmStateItem* hit = stateAt(event->scenePos())) {
            const bool altHeld = (event->modifiers() & Qt::AltModifier) != 0;
            const bool shiftHeld = (event->modifiers() & Qt::ShiftModifier) != 0;
            const bool onRim = hit->isOnConnectorRim(hit->mapFromScene(event->scenePos()));
            // Keep Shift strictly for multi-selection (consistent with Block Diagram);
            // drag from the state's outer border or Alt+drag anywhere on it to connect.
            if (!shiftHeld && (altHeld || onRim)) {
                pendingFrom_ = hit;
                dragTransitionActive_ = true;
                dragTransitionMoved_ = false;
                dragTransitionLeftSource_ = false;
                dragTransitionPressPos_ = event->scenePos();
                event->accept();
                return;
            }
            dragInProgress_ = true;
            draggedState_ = hit;
            dragStartPos_ = hit->pos();
            dragStartSnapshot_ = spec();
        } else if (FsmTransitionItem* tr = transitionAt(event->scenePos())) {
            clickedTransition_ = tr;
            draggingTransitionCurve_ = false;
            transPressPos_ = event->scenePos();
            transOrigCtrl_ = QPointF(tr->transition().ctrlOffsetX, tr->transition().ctrlOffsetY);
            transDragSnapshot_ = spec();
        }
    }
    QGraphicsScene::mousePressEvent(event);
}

void FsmScene::mouseMoveEvent(QGraphicsSceneMouseEvent* event) {
    if (dragTransitionActive_ && pendingFrom_ != nullptr) {
        if (!dragTransitionMoved_ &&
            QLineF(dragTransitionPressPos_, event->scenePos()).length() >= 6.0) {
            dragTransitionMoved_ = true;
            if (previewPath_ == nullptr) {
                startTransitionPreview(pendingFrom_, event->scenePos());
                Q_EMIT statusMessage(tr("Release on a target state to create transition (drag out & back for self-loop)."));
            }
        }
        if (previewPath_ != nullptr) {
            updateTransitionPreview(event->scenePos());
        }
        event->accept();
        return;
    }

    if (transitionMode_ && pendingFrom_ != nullptr && previewPath_ != nullptr) {
        updateTransitionPreview(event->scenePos());
        event->accept();
        return;
    }

    if (clickedTransition_ != nullptr && (event->buttons() & Qt::LeftButton)) {
        const QPointF delta = event->scenePos() - transPressPos_;
        if (!draggingTransitionCurve_ && std::hypot(delta.x(), delta.y()) >= 6.0) {
            draggingTransitionCurve_ = true;
        }
        if (draggingTransitionCurve_) {
            // Quadratic Bezier midpoint shifts by 0.5 * ctrlOffset; self-loops shift ~1:1.
            const double scale = (clickedTransition_->fromState() == clickedTransition_->toState()) ? 1.0 : 2.0;
            circus::FsmTransition tr = clickedTransition_->transition();
            tr.ctrlOffsetX = std::clamp(transOrigCtrl_.x() + delta.x() * scale, -500.0, 500.0);
            tr.ctrlOffsetY = std::clamp(transOrigCtrl_.y() + delta.y() * scale, -500.0, 500.0);
            clickedTransition_->setTransition(tr);
            event->accept();
            return;
        }
    }

    QGraphicsScene::mouseMoveEvent(event);
}

void FsmScene::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    if (dragTransitionActive_ && event->button() == Qt::LeftButton) {
        FsmStateItem* from = pendingFrom_;
        const bool moved = dragTransitionMoved_;
        const bool leftSource = dragTransitionLeftSource_;
        FsmStateItem* target = stateAt(event->scenePos());

        if (transitionMode_ && !moved && target == from) {
            // In Draw Transition mode, a plain click on source keeps two-click mode active.
            dragTransitionActive_ = false;
            event->accept();
            return;
        }

        cancelPendingTransition();

        if (!moved) {
            // A short click on the rim simply selects the state.
            if (from != nullptr) {
                clearSelection();
                from->setSelected(true);
            }
        } else if (from != nullptr && target != nullptr &&
                   (target != from || leftSource)) {
            if (FsmTransitionItem* tr = addTransition(from, target)) {
                Q_EMIT transitionCreated(tr->id());
            }
        }
        event->accept();
        return;
    }

    if (clickedTransition_ != nullptr && event->button() == Qt::LeftButton) {
        FsmTransitionItem* tr = clickedTransition_;
        const bool draggedCurve = draggingTransitionCurve_;
        clickedTransition_ = nullptr;
        draggingTransitionCurve_ = false;

        QGraphicsScene::mouseReleaseEvent(event);

        if (draggedCurve) {
            undoStack_.push_back(std::move(transDragSnapshot_));
            if (undoStack_.size() > kMaxUndoDepth) {
                undoStack_.erase(undoStack_.begin());
            }
            redoStack_.clear();
            Q_EMIT undoRedoChanged();
            markModified();
        } else if (tr != nullptr && transitions_.contains(tr)) {
            const bool shiftHeld = (event->modifiers() & Qt::ShiftModifier) != 0;
            if (!shiftHeld) {
                clearSelection();
                tr->setSelected(true);
            }
            // Clicking the condition pill opens the inline editor in 1 click;
            // clicking the arrow line itself selects cleanly so Del deletes the transition.
            if (!shiftHeld && tr->pillRect().adjusted(-4.0, -4.0, 4.0, 4.0).contains(event->scenePos())) {
                Q_EMIT transitionClicked(tr->id());
            }
        }
        return;
    }

    QGraphicsScene::mouseReleaseEvent(event);
    if (dragInProgress_) {
        const bool moved = (draggedState_ != nullptr &&
                            QLineF(dragStartPos_, draggedState_->pos()).length() > 0.5);
        dragInProgress_ = false;
        draggedState_ = nullptr;
        if (moved) {
            undoStack_.push_back(std::move(dragStartSnapshot_));
            if (undoStack_.size() > kMaxUndoDepth) {
                undoStack_.erase(undoStack_.begin());
            }
            redoStack_.clear();
            Q_EMIT undoRedoChanged();
            markModified();
        }
    }
}

void FsmScene::mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) {
    if (event->button() == Qt::LeftButton && !transitionMode_) {
        if (FsmStateItem* st = stateAt(event->scenePos())) {
            Q_UNUSED(st);
            QGraphicsScene::mouseDoubleClickEvent(event);
            return;
        }
        if (FsmTransitionItem* tr = transitionAt(event->scenePos())) {
            clearSelection();
            tr->setSelected(true);
            Q_EMIT transitionClicked(tr->id());
            event->accept();
            return;
        }
        Q_EMIT canvasDoubleClicked(event->scenePos());
        event->accept();
        return;
    }
    QGraphicsScene::mouseDoubleClickEvent(event);
}

void FsmScene::contextMenuEvent(QGraphicsSceneContextMenuEvent* event) {
    if (FsmStateItem* st = stateAt(event->scenePos())) {
        if (!st->isSelected()) {
            clearSelection();
            st->setSelected(true);
        }
        Q_EMIT stateContextMenuRequested(st->id(), event->screenPos());
        event->accept();
        return;
    }
    if (FsmTransitionItem* tr = transitionAt(event->scenePos())) {
        if (!tr->isSelected()) {
            clearSelection();
            tr->setSelected(true);
        }
        Q_EMIT transitionContextMenuRequested(tr->id(), event->screenPos());
        event->accept();
        return;
    }
    Q_EMIT canvasContextMenuRequested(event->scenePos(), event->screenPos());
    event->accept();
}

void FsmScene::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        if (pendingFrom_ != nullptr) {
            cancelPendingTransition();
            event->accept();
            return;
        }
        if (transitionMode_) {
            setTransitionMode(false);
            event->accept();
            return;
        }
        if (!selectedItems().isEmpty()) {
            clearSelection();
            event->accept();
            return;
        }
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
         event->key() == Qt::Key_F2) &&
        selectedItems().size() == 1) {
        if (auto* st = dynamic_cast<FsmStateItem*>(selectedItems().first())) {
            Q_EMIT stateDoubleClicked(st->id());
            event->accept();
            return;
        }
        if (auto* tr = dynamic_cast<FsmTransitionItem*>(selectedItems().first())) {
            Q_EMIT transitionClicked(tr->id());
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        deleteSelection();
        event->accept();
        return;
    }
    QGraphicsScene::keyPressEvent(event);
}

std::string FsmScene::uniqueId(const std::string& prefix) const {
    std::set<std::string> used;
    for (const FsmStateItem* st : states_) used.insert(st->state().id);
    used.insert(meta_.resetStateId);
    for (const FsmTransitionItem* tr : transitions_) {
        used.insert(tr->transition().id);
        used.insert(tr->transition().fromStateId);
        used.insert(tr->transition().toStateId);
    }
    for (int i = 1;; ++i) {
        std::string cand = prefix + std::to_string(i);
        if (used.count(cand) == 0) return cand;
    }
}

std::string FsmScene::uniqueStateName(const std::string& base) const {
    std::set<std::string> used;
    for (const FsmStateItem* st : states_) used.insert(st->state().name);
    for (int i = 0;; ++i) {
        std::string cand = base + std::to_string(i);
        if (used.count(cand) == 0) return cand;
    }
}

void FsmScene::pushUndoSnapshot() {
    if (loading_ || restoringHistory_) return;
    undoStack_.push_back(spec());
    if (undoStack_.size() > kMaxUndoDepth) {
        undoStack_.erase(undoStack_.begin());
    }
    redoStack_.clear();
    Q_EMIT undoRedoChanged();
}

void FsmScene::restoreSnapshot(const circus::FsmSpec& snapshot) {
    QString prevSelectedState;
    QString prevSelectedTransition;
    const QList<QGraphicsItem*> sel = selectedItems();
    if (sel.size() == 1) {
        if (auto* st = dynamic_cast<FsmStateItem*>(sel.first())) {
            prevSelectedState = st->id();
        } else if (auto* tr = dynamic_cast<FsmTransitionItem*>(sel.first())) {
            prevSelectedTransition = tr->id();
        }
    }

    restoringHistory_ = true;
    loadSpec(snapshot);
    if (!prevSelectedState.isEmpty()) {
        if (FsmStateItem* st = findStateItem(prevSelectedState)) {
            st->setSelected(true);
        }
    } else if (!prevSelectedTransition.isEmpty()) {
        if (FsmTransitionItem* tr = findTransitionItem(prevSelectedTransition)) {
            tr->setSelected(true);
        }
    }
    restoringHistory_ = false;
    Q_EMIT undoRedoChanged();
    Q_EMIT specModified();
}

void FsmScene::markModified() {
    if (loading_) return;
    refreshSceneRect();
    Q_EMIT specModified();
}

void FsmScene::refreshSceneRect() {
    QRectF content;
    for (const FsmStateItem* st : states_) {
        content = content.united(st->sceneBoundingRect());
    }
    for (const FsmTransitionItem* tr : transitions_) {
        content = content.united(tr->sceneBoundingRect());
    }
    if (content.isEmpty()) {
        content = QRectF(-300.0, -200.0, 600.0, 400.0);
    }
    setSceneRect(content.adjusted(-kCanvasMargin, -kCanvasMargin, kCanvasMargin, kCanvasMargin));
}

void FsmScene::applyResetMarkers() {
    std::string effectiveReset = meta_.resetStateId;
    if (effectiveReset.empty() && !states_.isEmpty()) {
        effectiveReset = states_.first()->state().id;
    }
    for (FsmStateItem* st : states_) {
        st->setResetState(st->state().id == effectiveReset);
    }
}

} // namespace circus::ui
