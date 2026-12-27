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
// DiagramView.hpp - The zoomable, pannable widget that shows a DiagramScene.
// =============================================================================
// QGraphicsView is a scroll area that renders a QGraphicsScene. The scene
// holds the items; the view decides which part is visible and at what zoom.
//
// Controls (designed to feel like Figma / KiCad / Google Maps):
//   - Left-drag on empty canvas  pan: the canvas follows the cursor
//   - Left-drag on a block       move the block
//   - Shift + left-drag          rubber-band multi-select
//   - Middle-drag / Space+drag   pan anywhere (even starting over a block)
//   - Mouse wheel                zoom around the cursor
//   - Touchpad two-finger scroll zoom around the cursor (with or without Ctrl)
//
// Scrolling always zooms and never moves the canvas; dragging moves it.
//
// How far can the user pan? QGraphicsView only scrolls inside its "scene
// rectangle" and refuses to scroll at all when that rectangle fits in the
// window. So this view keeps its own scene rectangle, the pannable area:
// the scene's rectangle (diagram + DiagramScene::kCanvasMargin) plus one
// full window of empty canvas on every side. It is recomputed whenever the
// diagram, the zoom or the window size changes, so at any zoom the user can
// drag every block to any spot in the window, or right out of it.
// =============================================================================

#include <QGraphicsView>

namespace circus::ui {

class DiagramView : public QGraphicsView {
    Q_OBJECT

public:
    explicit DiagramView(QGraphicsScene* scene, QWidget* parent = nullptr);

    // Zooms and scrolls so every block and wire is visible (capped at 150%).
    void fitDiagramInView();
    // Resets the zoom to 100%, keeping the middle of the window in place.
    void resetZoom();
    // Current zoom factor (1.0 = 100%).
    double zoomFactor() const;
    // The part of the scene the window shows right now, in scene units.
    QRectF visibleSceneRect() const;
    // Cursor shown when not panning (a crosshair in wire mode).
    void setIdleCursor(Qt::CursorShape shape);

    // Zoom limits and speeds. One wheel notch zooms by kZoomPerNotch; a
    // touchpad zooms by kZoomPerPixel for every pixel of two-finger scroll,
    // so 100 pixels of scroll is about +50%.
    static constexpr double kMinZoom = 0.05;
    static constexpr double kMaxZoom = 6.0;
    static constexpr double kZoomPerNotch = 1.15;
    static constexpr double kZoomPerPixel = 1.004;

Q_SIGNALS:
    // Emitted after every zoom change (for a zoom readout in the status bar).
    void zoomChanged(double factor);

protected:
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    // Multiplies the zoom by `factor` (clamped to [kMinZoom, kMaxZoom]) and
    // keeps the scene point under `viewportPos` exactly where it is.
    void zoomAt(const QPoint& viewportPos, double factor);
    // Scrolls so `scenePoint` is drawn at `viewportPos` (window pixels). Stops
    // at the edge of the pannable area.
    void scrollScenePointTo(const QPointF& scenePoint, const QPoint& viewportPos);
    // Recomputes the pannable area for a window showing `shown` (scene
    // units). `shown` itself is always included, so the view never jumps.
    void updatePannableArea(const QRectF& shown);
    // Starts a pan drag that holds the scene point under `viewportPos`.
    void beginPan(const QPoint& viewportPos, Qt::MouseButton button, bool startedOnEmptyCanvas);

    Qt::MouseButton panButton_ = Qt::NoButton; // Button that started the current pan
    bool    panMoved_ = false;          // The drag moved past the click threshold
    bool    panStartedOnEmpty_ = false; // Left button went down on empty canvas
    bool    spaceHeld_ = false;         // Space bar is down (Space + drag pans)
    QPoint  panPressPos_;               // Where the button went down (click vs drag)
    QPointF panAnchor_;                 // Scene point the cursor holds while panning
    QPointF zoomAnchor_;                // Scene point the last zoom step held (see zoomAt)
    Qt::CursorShape idleCursor_ = Qt::ArrowCursor;
};

} // namespace circus::ui
