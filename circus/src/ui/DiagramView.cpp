// =============================================================================
// DiagramView.cpp - Zoom around the cursor, drag-to-pan and fit-to-view.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/DiagramView.hpp"

#include "ui/DiagramScene.hpp"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace circus::ui {

DiagramView::DiagramView(QGraphicsScene* scene, QWidget* parent) : QGraphicsView(scene, parent)
{
    // Smooth edges on shapes and text.
    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing |
                   QPainter::SmoothPixmapTransform);
    // SmartViewportUpdate repaints only dirty regions instead of redrawing the
    // entire viewport on every tiny mouse move — much smoother on large diagrams.
    setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);
    // zoomAt() and the pan drag put the scene under the cursor themselves,
    // using the position each mouse or wheel event carries. Qt's own anchors
    // stay off: AnchorUnderMouse works from the last mouse move that reached
    // QGraphicsView, and a pan drag handles its moves here instead, so the
    // first zoom after a pan would anchor on the wrong point and jump.
    setTransformationAnchor(QGraphicsView::NoAnchor);
    // Resizing the window keeps the canvas where it is (top-left fixed).
    setResizeAnchor(QGraphicsView::NoAnchor);
    // Left-drag on empty canvas pans (mousePressEvent); the rubber band is
    // switched on only while Shift is held.
    setDragMode(QGraphicsView::NoDrag);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // Accept keyboard focus on click so Delete / Escape / Space reach us.
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true); // Needed for the wire-mode preview line.

    // The scene's rectangle follows the diagram; the pannable area follows it.
    connect(scene, &QGraphicsScene::sceneRectChanged, this,
            [this]() { updatePannableArea(visibleSceneRect()); });
    updatePannableArea(visibleSceneRect());
}

double DiagramView::zoomFactor() const
{
    // transform() maps scene to view; m11() is the horizontal scale.
    return transform().m11();
}

QRectF DiagramView::visibleSceneRect() const
{
    // viewport() is the drawing area inside the scrollbars.
    return mapToScene(viewport()->rect()).boundingRect();
}

void DiagramView::setIdleCursor(Qt::CursorShape shape)
{
    idleCursor_ = shape;
    if (panButton_ == Qt::NoButton && !spaceHeld_) {
        viewport()->setCursor(shape);
    }
}

// =============================================================================
// Pannable area, scrolling and zoom
// =============================================================================

void DiagramView::updatePannableArea(const QRectF& shown)
{
    if (scene() == nullptr) {
        return;
    }
    // One full window of empty canvas beyond the scene's rectangle on every
    // side. The area is then always larger than the window, so the scrollbars
    // always have room to move, and any block can be dragged across the whole
    // window. Uniting with `shown` keeps what is on screen inside the area:
    // QGraphicsView would otherwise scroll back to the nearest edge, which
    // the user would see as a jump.
    const QRectF area = scene()->sceneRect().adjusted(-shown.width(), -shown.height(),
                                                      shown.width(), shown.height());
    setSceneRect(area.united(shown));
}

void DiagramView::scrollScenePointTo(const QPointF& scenePoint, const QPoint& viewportPos)
{
    // How far the point is from where it should be, in window pixels.
    const QPoint offset = mapFromScene(scenePoint) - viewportPos;
    // A scrollbar's value is the window's position on the zoomed canvas:
    // raising it by N moves the drawing N pixels left (or up).
    if (offset.x() != 0) {
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() + offset.x());
    }
    if (offset.y() != 0) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() + offset.y());
    }
}

void DiagramView::zoomAt(const QPoint& viewportPos, double factor)
{
    const double current = zoomFactor();
    const double target = std::clamp(current * factor, kMinZoom, kMaxZoom);
    if (std::abs(target - current) < 1e-9) {
        return; // Already at a zoom limit.
    }

    // Remember what is under the cursor, zoom, then scroll it back there.
    //
    // A touchpad swipe is hundreds of small zoom steps at one cursor position,
    // and scrollbars move in whole pixels. Reading the point under the cursor
    // afresh at every step would let the half-pixel rounding of each step add
    // up, and the canvas would creep. So the anchor of the previous step is
    // kept for as long as it is still exactly under the cursor; any pan,
    // cursor move or other scroll in between fails that test and re-reads it.
    if (mapFromScene(zoomAnchor_) != viewportPos) {
        zoomAnchor_ = mapToScene(viewportPos);
    }
    const QPointF anchor = zoomAnchor_;
    setTransform(QTransform::fromScale(target, target));

    // The part of the scene the window shows once `anchor` is back under the
    // cursor. It must be pannable before we scroll, or the scroll is cut short.
    const QPointF shownTopLeft = anchor - QPointF(viewportPos) / target;
    const QSizeF shownSize = QSizeF(viewport()->size()) / target;
    updatePannableArea(QRectF(shownTopLeft, shownSize));

    scrollScenePointTo(anchor, viewportPos);
    Q_EMIT zoomChanged(target);
}

void DiagramView::resetZoom()
{
    zoomAt(viewport()->rect().center(), 1.0 / zoomFactor());
}

void DiagramView::fitDiagramInView()
{
    if (scene() == nullptr) {
        return;
    }
    const QPoint windowCenter = viewport()->rect().center();
    const QRectF bounds = scene()->itemsBoundingRect();
    if (bounds.isEmpty()) {
        // Nothing drawn yet: show the origin at 100%.
        resetZoom();
        scrollScenePointTo(QPointF(0, 0), windowCenter);
        return;
    }
    // The zoom at which the diagram plus a 60-unit border just fits, but
    // never above 150%: a tiny diagram should not fill the window.
    const QRectF target = bounds.adjusted(-60, -60, 60, 60);
    const QSizeF window = viewport()->size();
    const double fit = std::min(window.width() / target.width(), window.height() / target.height());
    const double zoom = std::clamp(fit, kMinZoom, 1.5);

    // Zoom around the diagram's center, then bring that center to the middle
    // of the window. zoomAt() does nothing when the zoom is already right.
    zoomAt(mapFromScene(bounds.center()), zoom / zoomFactor());
    scrollScenePointTo(bounds.center(), windowCenter);
}

void DiagramView::resizeEvent(QResizeEvent* event)
{
    QGraphicsView::resizeEvent(event);
    // A larger window shows more of the scene, so it needs a wider margin.
    updatePannableArea(visibleSceneRect());
}

// =============================================================================
// Mouse and wheel
// =============================================================================

void DiagramView::wheelEvent(QWheelEvent* event)
{
    // Every scroll gesture zooms around the cursor, with or without Ctrl.
    // Nothing here scrolls the canvas: that is what dragging is for. The
    // event is always accepted, so QGraphicsView never gets to scroll either.
    //
    // A touchpad reports pixelDelta(): the distance the fingers moved, in many
    // small steps, which gives a continuous zoom. A mouse wheel (and every
    // touchpad on X11) reports only angleDelta(), in eighths of a degree; one
    // wheel notch is 120, and X11 touchpads send small fractions of a notch.
    // Positive y means "scroll up / away from you" and zooms in.
    double factor = 1.0;
    if (event->pixelDelta().y() != 0) {
        factor = std::pow(kZoomPerPixel, event->pixelDelta().y());
    } else if (event->angleDelta().y() != 0) {
        factor = std::pow(kZoomPerNotch, event->angleDelta().y() / 120.0);
    }
    if (factor != 1.0) {
        zoomAt(event->position().toPoint(), factor);
    }
    event->accept();
}

void DiagramView::beginPan(const QPoint& viewportPos, Qt::MouseButton button,
                           bool startedOnEmptyCanvas)
{
    panButton_ = button;
    panStartedOnEmpty_ = startedOnEmptyCanvas;
    // A left click on empty canvas only becomes a drag once it has moved;
    // middle-drag and Space+drag are drags from the start.
    panMoved_ = !startedOnEmptyCanvas;
    panPressPos_ = viewportPos;
    // The cursor holds this scene point until the button is released.
    panAnchor_ = mapToScene(viewportPos);
    if (panMoved_) {
        viewport()->setCursor(Qt::ClosedHandCursor);
    }
}

void DiagramView::mousePressEvent(QMouseEvent* event)
{
    const bool wireMode = (idleCursor_ == Qt::CrossCursor);
    const bool shiftHeld = (event->modifiers() & Qt::ShiftModifier) != 0;
    const QPoint pos = event->position().toPoint();

    if (panButton_ != Qt::NoButton) {
        event->accept();
        return;
    }

    // 1. Middle button, or Space + Left button, ALWAYS pans (even over blocks).
    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && spaceHeld_)) {
        beginPan(pos, event->button(), false);
        event->accept();
        return;
    }

    // 2. Left click on empty canvas (not in Wire Mode and not Shift-selecting):
    //    begin a pan drag. If the user releases without moving, we clear the
    //    selection just like a normal empty-canvas click.
    if (event->button() == Qt::LeftButton && !wireMode && !shiftHeld && itemAt(pos) == nullptr) {
        beginPan(pos, event->button(), true);
        event->accept();
        return;
    }

    // 3. Shift + Left drag on empty canvas enables rubber-band multi-select.
    if (event->button() == Qt::LeftButton && shiftHeld && !wireMode && itemAt(pos) == nullptr) {
        setDragMode(QGraphicsView::RubberBandDrag);
    } else {
        setDragMode(QGraphicsView::NoDrag);
    }

    QGraphicsView::mousePressEvent(event);
}

void DiagramView::mouseMoveEvent(QMouseEvent* event)
{
    if (panButton_ != Qt::NoButton) {
        const QPoint pos = event->position().toPoint();
        if (!panMoved_ && (pos - panPressPos_).manhattanLength() >= 4) {
            panMoved_ = true;
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
        // The scene point grabbed at the start stays under the cursor.
        if (panMoved_) {
            scrollScenePointTo(panAnchor_, pos);
        }
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

void DiagramView::mouseReleaseEvent(QMouseEvent* event)
{
    if (panButton_ != Qt::NoButton) {
        event->accept();
        if (event->button() != panButton_) {
            return;
        }
        const bool wasClickOnEmpty = panStartedOnEmpty_ && !panMoved_;
        panButton_ = Qt::NoButton;
        panStartedOnEmpty_ = false;
        panMoved_ = false;
        viewport()->setCursor(spaceHeld_ ? Qt::OpenHandCursor : idleCursor_);
        if (wasClickOnEmpty && scene() != nullptr) {
            scene()->clearSelection();
        }
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
    if (dragMode() == QGraphicsView::RubberBandDrag) {
        setDragMode(QGraphicsView::NoDrag);
    }
}

void DiagramView::keyPressEvent(QKeyEvent* event)
{
    // Holding Space switches the cursor to a hand: left-drag then pans anywhere.
    if (event->key() == Qt::Key_Space) {
        if (!event->isAutoRepeat()) {
            spaceHeld_ = true;
            if (panButton_ == Qt::NoButton) {
                viewport()->setCursor(Qt::OpenHandCursor);
            }
        }
        event->accept();
        return;
    }
    // Other keys (Delete, Escape...) go to the scene via the base class.
    QGraphicsView::keyPressEvent(event);
}

void DiagramView::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space) {
        if (!event->isAutoRepeat()) {
            spaceHeld_ = false;
            if (panButton_ == Qt::NoButton) {
                viewport()->setCursor(idleCursor_);
            }
        }
        event->accept();
        return;
    }
    QGraphicsView::keyReleaseEvent(event);
}

void DiagramView::changeEvent(QEvent* event)
{
    QGraphicsView::changeEvent(event);
    if (event->type() == QEvent::FontChange) {
        if (const auto* diagram = qobject_cast<DiagramScene*>(scene())) {
            for (WireItem* wire : diagram->wireItems()) {
                if (wire->isVisible()) {
                    wire->refreshLabelGeometry();
                }
            }
        }
    }
}

void DiagramView::focusOutEvent(QFocusEvent* event)
{
    // The widget may never receive Space's release after focus moves elsewhere.
    spaceHeld_ = false;
    if (panButton_ == Qt::NoButton) {
        viewport()->setCursor(idleCursor_);
    }
    QGraphicsView::focusOutEvent(event);
}

} // namespace circus::ui
