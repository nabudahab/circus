// =============================================================================
// FsmScene.cpp - Interactive QGraphicsScene for FSM state transition diagrams
// =============================================================================

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/FsmScene.hpp"

#include "core/FsmGenerator.hpp"
#include "ui/Theme.hpp"

#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsLineItem>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPen>

#include <algorithm>
#include <cmath>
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

} // namespace

// =============================================================================
// FsmStateItem
// =============================================================================

FsmStateItem::FsmStateItem(const circus::FsmState& state, QGraphicsItem* parent)
    : QGraphicsObject(parent), state_(state) {
    setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
    setAcceptHoverEvents(true);
    setZValue(2.0);
    setPos(state_.x, state_.y);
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
    prepareGeometryChange();
    simActive_ = active;
    update();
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
    const double r = effectiveRadius() + 16.0;
    const double leftPad = isReset_ ? 34.0 : 0.0;
    return QRectF(-r - leftPad, -r, 2.0 * r + leftPad, 2.0 * r);
}

QPainterPath FsmStateItem::shape() const {
    const double r = effectiveRadius() + 4.0;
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
    update();
    QGraphicsObject::hoverEnterEvent(event);
}

void FsmStateItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = false;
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
    if (from == nullptr || to == nullptr) {
        return nullptr;
    }
    auto* item = new FsmTransitionItem(tr, from, to);
    addItem(item);
    transitions_.append(item);
    from->addTransition(item);
    if (to != from) {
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
    refreshSceneRect();
    markModified();
    return item;
}

FsmTransitionItem* FsmScene::addTransition(FsmStateItem* from, FsmStateItem* to) {
    if (from == nullptr || to == nullptr) return nullptr;

    pushUndoSnapshot();
    int maxPrio = -1;
    for (const FsmTransitionItem* existing : transitions_) {
        if (existing->fromState() == from) {
            maxPrio = std::max(maxPrio, existing->transition().priority);
        }
    }

    circus::FsmTransition tr;
    tr.id          = uniqueId("tr_");
    tr.fromStateId = from->state().id;
    tr.toStateId   = to->state().id;
    tr.condition   = "";
    tr.priority    = maxPrio + 1;

    FsmTransitionItem* item = addTransitionItem(tr);
    refreshTransitionCurves();
    clearSelection();
    if (item != nullptr) {
        item->setSelected(true);
    }
    refreshSceneRect();
    markModified();
    return item;
}

void FsmScene::updateState(const circus::FsmState& state) {
    FsmStateItem* item = findStateItem(QString::fromStdString(state.id));
    if (item == nullptr) return;
    pushUndoSnapshot();
    item->setState(state);
    refreshTransitionCurves();
    markModified();
}

void FsmScene::updateTransition(const circus::FsmTransition& transition) {
    FsmTransitionItem* item = findTransitionItem(QString::fromStdString(transition.id));
    if (item == nullptr) return;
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
    meta_.showOutputsOnStates = show;
    for (FsmStateItem* st : states_) {
        st->setShowOutputs(show);
    }
    refreshTransitionCurves();
    markModified();
}

void FsmScene::setMetaSettings(const circus::FsmSpec& metaOnly) {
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

void FsmScene::deleteSelection() {
    const QList<QGraphicsItem*> sel = selectedItems();
    if (sel.isEmpty()) return;

    pushUndoSnapshot();
    cancelPendingTransition();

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
    refreshSceneRect();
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
                             ? tr("Transition mode: click a source state, then a target state (Esc to cancel).")
                             : tr("Selection mode."));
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

    for (FsmTransitionItem* tr : transitions_) {
        bool match = false;
        if (!activeStateName.isEmpty() && !previousStateName.isEmpty() &&
            tr->fromState() != nullptr && tr->toState() != nullptr) {
            match = (QString::fromStdString(tr->fromState()->state().name) == previousStateName &&
                     QString::fromStdString(tr->toState()->state().name) == activeStateName);
        }
        tr->setSimActive(match);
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
            list[i]->rebuildGeometry();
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

void FsmScene::cancelPendingTransition() {
    pendingFrom_ = nullptr;
    if (rubberBand_ != nullptr) {
        removeItem(rubberBand_);
        delete rubberBand_;
        rubberBand_ = nullptr;
    }
}

void FsmScene::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    if (transitionMode_ && event->button() == Qt::LeftButton) {
        FsmStateItem* hit = stateAt(event->scenePos());
        if (pendingFrom_ == nullptr) {
            if (hit != nullptr) {
                pendingFrom_ = hit;
                rubberBand_ = addLine(QLineF(hit->pos(), event->scenePos()),
                                      QPen(colors::accent(), 2.0, Qt::DashLine));
                rubberBand_->setZValue(5.0);
                Q_EMIT statusMessage(tr("Click target state (or same state for self-loop)."));
            }
        } else {
            if (hit != nullptr) {
                FsmStateItem* from = pendingFrom_;
                cancelPendingTransition();
                addTransition(from, hit);
            } else {
                cancelPendingTransition();
            }
        }
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        if (FsmStateItem* hit = stateAt(event->scenePos())) {
            dragInProgress_ = true;
            draggedState_ = hit;
            dragStartPos_ = hit->pos();
            dragStartSnapshot_ = spec();
        }
    }
    QGraphicsScene::mousePressEvent(event);
}

void FsmScene::mouseMoveEvent(QGraphicsSceneMouseEvent* event) {
    if (transitionMode_ && pendingFrom_ != nullptr && rubberBand_ != nullptr) {
        rubberBand_->setLine(QLineF(pendingFrom_->pos(), event->scenePos()));
        event->accept();
        return;
    }
    QGraphicsScene::mouseMoveEvent(event);
}

void FsmScene::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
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
            refreshSceneRect();
            markModified();
        }
    }
}

void FsmScene::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape && transitionMode_) {
        setTransitionMode(false);
        event->accept();
        return;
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
    for (const FsmTransitionItem* tr : transitions_) used.insert(tr->transition().id);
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
    restoringHistory_ = true;
    loadSpec(snapshot);
    restoringHistory_ = false;
    Q_EMIT undoRedoChanged();
    Q_EMIT specModified();
}

void FsmScene::markModified() {
    if (loading_) return;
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
