// =============================================================================
// test_ui.cpp - Automated tests for the canvas and the main toolbar
// =============================================================================
// Drives the real DiagramScene, DiagramView and MainWindow with synthetic
// mouse and wheel events, and checks:
//   1. The canvas follows the diagram: every block lies well inside the
//      scene rectangle, however far right or down it sits.
//   2. Every block can be dragged to the middle and to every corner of the
//      window, at every zoom from 5% to 600%.
//   3. Scrolling (mouse wheel or touchpad, with or without Ctrl) zooms around
//      the cursor and never scrolls the canvas.
//   4. Dragging pans, the canvas stays glued to the cursor, and a plain click
//      on empty canvas clears the selection.
//   5. The "Open HDL in" editor picker is always visible in the toolbar.
//
// Run through ctest, which sets QT_QPA_PLATFORM=offscreen: no display needed
// and no window appears. To run the canvas tests on your own diagrams too:
//   QT_QPA_PLATFORM=offscreen build/circus_ui_tests my.circus.json ...
// =============================================================================

// Core headers use `signals` as a member name, which clashes with Qt's
// `signals` keyword macro. It must come before any Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "core/DiagramIO.hpp"
#include "core/FsmGenerator.hpp"
#include "core/Types.hpp"
#include "ui/DiagramItems.hpp"
#include "ui/DiagramScene.hpp"
#include "ui/DiagramView.hpp"
#include "ui/FsmEditorWidget.hpp"
#include "ui/FsmScene.hpp"
#include "ui/MainWindow.hpp"
#include "ui/SimToolbar.hpp"
#include "ui/SvgShapeLoader.hpp"
#include "ui/Theme.hpp"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QToolBar>
#include <QToolButton>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

using circus::ui::BlockItem;
using circus::ui::DiagramScene;
using circus::ui::DiagramView;

namespace {

int gTestsPassed = 0;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        std::exit(1);
    }
}

void pass(const std::string& name)
{
    ++gTestsPassed;
    std::cout << "[PASS] " << name << "\n";
}

std::string describe(const QPointF& p)
{
    return "(" + std::to_string(p.x()) + ", " + std::to_string(p.y()) + ")";
}

// -----------------------------------------------------------------------------
// Fixture: a diagram as wide as the Prism single-cycle datapath
// -----------------------------------------------------------------------------
// Blocks span x = [60, 5678] and y = [60, 2356]. The old fixed scene rectangle
// ended at x = 5000, so the right-hand column could not be reached.
circus::Diagram wideDiagram()
{
    circus::Diagram diagram;
    diagram.topModule = "datapath";

    auto addBlock = [&diagram](const std::string& id, circus::BlockKind kind, double x, double y,
                               double w, double h) {
        circus::DiagramBlock block;
        block.id = id;
        block.kind = kind;
        block.moduleName = id;
        block.instanceName = (kind == circus::BlockKind::Module ? "u_" : "") + id;
        block.x = x;
        block.y = y;
        block.w = w;
        block.h = h;
        diagram.blocks.push_back(block);
    };
    addBlock("irq", circus::BlockKind::InputPin, 60, 1078, 140, 44);
    addBlock("fetch", circus::BlockKind::Module, 400, 60, 240, 300);
    addBlock("decode", circus::BlockKind::Module, 1500, 700, 260, 420);
    addBlock("alu", circus::BlockKind::Module, 2900, 1200, 220, 260);
    addBlock("csr", circus::BlockKind::Module, 4300, 2000, 240, 356);
    addBlock("halted", circus::BlockKind::OutputPin, 5538, 1132, 140, 44);

    auto addWire = [&diagram](const std::string& id, const std::string& from, const std::string& to,
                              const std::string& fromPort, const std::string& toPort) {
        circus::DiagramWire wire;
        wire.id = id;
        wire.sourceBlockId = from;
        wire.targetBlockId = to;
        wire.sourcePort = fromPort;
        wire.targetPort = toPort;
        wire.signalName = id;
        diagram.wires.push_back(wire);
    };
    addWire("w_irq", "irq", "fetch", "", "irq");
    addWire("w_instr", "fetch", "decode", "instr", "instr");
    addWire("w_op", "decode", "alu", "op", "op");
    addWire("w_result", "alu", "csr", "result", "wdata");
    addWire("w_halted", "csr", "halted", "halted", "");
    return diagram;
}

// -----------------------------------------------------------------------------
// Synthetic input
// -----------------------------------------------------------------------------

void sendMouse(DiagramView& view, QEvent::Type type, const QPoint& pos, Qt::MouseButton button,
               Qt::MouseButtons held, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent event(type, QPointF(pos), QPointF(view.viewport()->mapToGlobal(pos)), button, held,
                      modifiers);
    QApplication::sendEvent(view.viewport(), &event);
}

// Presses `button` at `from`, moves to `to` in `steps` straight steps, and
// releases. Calls `afterEachMove(cursor)` after every move, if given.
template <typename AfterMove>
void dragWith(DiagramView& view, Qt::MouseButton button, const QPoint& from, const QPoint& to,
              int steps, Qt::KeyboardModifiers modifiers, AfterMove afterEachMove)
{
    sendMouse(view, QEvent::MouseButtonPress, from, button, button, modifiers);
    for (int step = 1; step <= steps; ++step) {
        const QPoint cursor = from + (to - from) * step / steps;
        sendMouse(view, QEvent::MouseMove, cursor, Qt::NoButton, button, modifiers);
        afterEachMove(cursor);
    }
    sendMouse(view, QEvent::MouseButtonRelease, to, button, Qt::NoButton, modifiers);
}

void drag(DiagramView& view, Qt::MouseButton button, const QPoint& from, const QPoint& to,
          int steps = 8, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    dragWith(view, button, from, to, steps, modifiers, [](const QPoint&) {});
}

// Sends one scroll step. A touchpad fills `pixelDelta`; a mouse wheel leaves
// it null and reports `angleDelta` (120 per notch). Returns whether the view
// accepted the event (an ignored one would go on to scroll the canvas).
bool sendWheel(DiagramView& view, const QPoint& pos, const QPoint& pixelDelta, const QPoint& angleDelta,
               Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QWheelEvent event(QPointF(pos), QPointF(view.viewport()->mapToGlobal(pos)), pixelDelta, angleDelta,
                      Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
    event.ignore();
    QApplication::sendEvent(view.viewport(), &event);
    return event.isAccepted();
}

// How many window pixels `scenePoint` is away from `viewportPos`, along the
// worse of the two axes. A scene point rarely falls exactly on a pixel, so a
// point that was grabbed and carried somewhere can read as 1 pixel off.
int pixelsApart(const DiagramView& view, const QPointF& scenePoint, const QPoint& viewportPos)
{
    const QPoint offset = view.mapFromScene(scenePoint) - viewportPos;
    return std::max(std::abs(offset.x()), std::abs(offset.y()));
}

// Sets the zoom through the wheel, as a user would, and checks it arrived.
void zoomTo(DiagramView& view, double zoom)
{
    const QPoint center = view.viewport()->rect().center();
    for (int guard = 0; guard < 400 && std::abs(view.zoomFactor() - zoom) > 1e-9; ++guard) {
        // The wheel angle (in notches) that takes the current zoom to `zoom`.
        const double notches = std::log(zoom / view.zoomFactor()) / std::log(DiagramView::kZoomPerNotch);
        const int angle = std::clamp(static_cast<int>(std::lround(notches * 120.0)), -1200, 1200);
        if (angle == 0) {
            break;
        }
        sendWheel(view, center, QPoint(), QPoint(0, angle));
    }
    check(std::abs(view.zoomFactor() - zoom) < zoom * 0.01,
          "could not reach zoom " + std::to_string(zoom) + ", got " + std::to_string(view.zoomFactor()));
}

// A viewport position with no block or wire under it, after scrolling the
// far top-left margin of the canvas into view.
QPoint emptyCanvasPoint(DiagramView& view, DiagramScene& scene)
{
    const QPointF beyondDiagram = scene.itemsBoundingRect().topLeft() - QPointF(1500, 1500);
    const QPoint center = view.viewport()->rect().center();
    const QPoint now = view.mapFromScene(beyondDiagram);
    drag(view, Qt::MiddleButton, now, center, 4);
    check(view.itemAt(center) == nullptr, "expected empty canvas beyond the diagram's corner");
    return center;
}

// -----------------------------------------------------------------------------
// Test 1: the scene rectangle follows the diagram
// -----------------------------------------------------------------------------
void testSceneRectFollowsDiagram(DiagramScene& scene, DiagramView& view, const std::string& label)
{
    const double margin = DiagramScene::kCanvasMargin;
    check(margin >= 4000.0, "the canvas margin should be at least 4000 scene units");

    // True when `block` and `margin` units around it lie inside both the
    // scene's rectangle and the view's pannable area.
    auto wellInside = [&](const BlockItem* block) {
        const QRectF needed = block->sceneBoundingRect().adjusted(-margin, -margin, margin, margin);
        // A hair of tolerance: the rectangle is built from the same numbers.
        const QRectF sceneRect = scene.sceneRect().adjusted(-0.5, -0.5, 0.5, 0.5);
        const QRectF pannable = view.sceneRect().adjusted(-0.5, -0.5, 0.5, 0.5);
        return sceneRect.contains(needed) && pannable.contains(needed);
    };

    check(!scene.blockItems().isEmpty(), label + ": the diagram has no blocks");
    double rightmost = 0.0;
    for (const BlockItem* block : scene.blockItems()) {
        rightmost = std::max(rightmost, block->sceneBoundingRect().right());
        check(wellInside(block), label + ": block " + block->id().toStdString() +
                                     " is not well inside the scene rectangle");
    }

    // Move a block far away: the rectangle follows once events are processed.
    BlockItem* moved = scene.blockItems().first();
    const QPointF home = moved->pos();
    moved->setPos(21000.0, -9000.0);
    QApplication::processEvents();
    check(wellInside(moved), label + ": the scene rectangle did not follow a moved block");

    // Move it back: the rectangle shrinks again (it is not grow-only).
    moved->setPos(home);
    QApplication::processEvents();
    check(scene.sceneRect().right() < 21000.0, label + ": the scene rectangle did not shrink back");

    // Add a block far below, then delete it.
    BlockItem* added = scene.addNewBlock(circus::BlockKind::Module, QPointF(900.0, 15000.0));
    QApplication::processEvents();
    check(wellInside(added), label + ": the scene rectangle did not follow an added block");
    scene.clearSelection();
    added->setSelected(true);
    scene.deleteSelection();
    QApplication::processEvents();
    check(scene.sceneRect().bottom() < 15000.0, label + ": the scene rectangle kept a deleted block");
    scene.clearSelection();

    pass(label + ": every block is at least " + std::to_string(static_cast<int>(margin)) +
         " units inside the scene rectangle (rightmost edge x = " +
         std::to_string(static_cast<int>(rightmost)) + ")");
}

// -----------------------------------------------------------------------------
// Test 2: every block can be dragged anywhere in the window, at any zoom
// -----------------------------------------------------------------------------
void testEveryBlockReachable(DiagramScene& scene, DiagramView& view, const std::string& label)
{
    const QRect window = view.viewport()->rect();
    const QPoint targets[] = {window.center(), window.topLeft(), window.topRight(),
                              window.bottomLeft(), window.bottomRight()};
    int drags = 0;
    for (const double zoom : {DiagramView::kMinZoom, 0.3, 1.0, DiagramView::kMaxZoom}) {
        zoomTo(view, zoom);
        // Scrolling needs a range: a 0..0 scrollbar is what froze panning.
        check(view.horizontalScrollBar()->maximum() > view.horizontalScrollBar()->minimum(),
              label + ": no horizontal scroll range at zoom " + std::to_string(zoom));
        check(view.verticalScrollBar()->maximum() > view.verticalScrollBar()->minimum(),
              label + ": no vertical scroll range at zoom " + std::to_string(zoom));

        for (const BlockItem* block : scene.blockItems()) {
            const QPointF blockCenter = block->sceneBoundingRect().center();
            for (const QPoint& target : targets) {
                // Grab the block's center with the middle button (which pans
                // even over a block) and carry it to the target.
                drag(view, Qt::MiddleButton, view.mapFromScene(blockCenter), target, 3);
                ++drags;
                check(pixelsApart(view, blockCenter, target) <= 1,
                      label + ": block " + block->id().toStdString() + " could not be dragged to " +
                          describe(target) + " at zoom " + std::to_string(zoom) + "; it stopped at " +
                          describe(view.mapFromScene(blockCenter)));
            }
        }
    }
    pass(label + ": every block reaches the window's center and corners at 5%, 30%, 100% and 600% (" +
         std::to_string(drags) + " drags)");
}

// -----------------------------------------------------------------------------
// Test 3: scrolling zooms around the cursor and never scrolls the canvas
// -----------------------------------------------------------------------------
void testScrollZooms(DiagramScene& scene, DiagramView& view, const std::string& label)
{
    view.fitDiagramInView();
    const QPoint cursor(617, 203); // Deliberately off-center.

    // Sends one scroll step at `cursor` and checks: the zoom changed by
    // exactly `expectedFactor`, the event was consumed, and the scene point
    // under the cursor did not move (so nothing scrolled).
    auto expectZoom = [&](const QPoint& pixelDelta, const QPoint& angleDelta,
                          Qt::KeyboardModifiers modifiers, double expectedFactor,
                          const std::string& what) {
        const double before = view.zoomFactor();
        const QPointF underCursor = view.mapToScene(cursor);
        check(sendWheel(view, cursor, pixelDelta, angleDelta, modifiers),
              label + ": " + what + " was not consumed, so the canvas would scroll");
        const double factor = view.zoomFactor() / before;
        check(std::abs(factor - expectedFactor) < 1e-9,
              label + ": " + what + " zoomed by " + std::to_string(factor) + ", expected " +
                  std::to_string(expectedFactor));
        check(pixelsApart(view, underCursor, cursor) <= 1,
              label + ": " + what + " moved the point under the cursor to " +
                  describe(view.mapFromScene(underCursor)));
    };

    const double perPixel = DiagramView::kZoomPerPixel;
    const double perNotch = DiagramView::kZoomPerNotch;

    // Touchpad two-finger scroll: this used to move the canvas up and down.
    expectZoom(QPoint(0, 30), QPoint(0, 60), Qt::NoModifier, std::pow(perPixel, 30), "touchpad scroll up");
    expectZoom(QPoint(0, -30), QPoint(0, -60), Qt::NoModifier, std::pow(perPixel, -30),
               "touchpad scroll down");
    expectZoom(QPoint(0, 12), QPoint(0, 24), Qt::ControlModifier, std::pow(perPixel, 12),
               "Ctrl + touchpad scroll");
    // A diagonal swipe zooms by its vertical part only.
    expectZoom(QPoint(25, 10), QPoint(50, 20), Qt::NoModifier, std::pow(perPixel, 10),
               "diagonal touchpad scroll");

    // Mouse wheel: one notch is 120.
    expectZoom(QPoint(), QPoint(0, 120), Qt::NoModifier, perNotch, "wheel notch up");
    expectZoom(QPoint(), QPoint(0, -120), Qt::NoModifier, 1.0 / perNotch, "wheel notch down");
    expectZoom(QPoint(), QPoint(0, 120), Qt::ControlModifier, perNotch, "Ctrl + wheel notch");
    // X11 touchpads report fractions of a notch and no pixel distance.
    expectZoom(QPoint(), QPoint(0, 15), Qt::NoModifier, std::pow(perNotch, 15.0 / 120.0),
               "fractional wheel step");

    // A sideways scroll changes nothing at all.
    const int scrollX = view.horizontalScrollBar()->value();
    const int scrollY = view.verticalScrollBar()->value();
    expectZoom(QPoint(40, 0), QPoint(80, 0), Qt::NoModifier, 1.0, "sideways touchpad scroll");
    expectZoom(QPoint(), QPoint(120, 0), Qt::NoModifier, 1.0, "sideways wheel");
    check(view.horizontalScrollBar()->value() == scrollX && view.verticalScrollBar()->value() == scrollY,
          label + ": a sideways scroll moved the canvas");

    // Smoothness: a long touchpad swipe arrives as many small steps. Each
    // step changes the zoom by under 2%, and the canvas does not creep: after
    // 120 steps in and 120 back out, the point that started under the cursor
    // is under it again. (Re-reading the point under the cursor at every
    // step, instead of holding one anchor, lets it creep by several pixels.)
    // Start at 50%: the swipe multiplies the zoom by about 6.8, and must
    // stay under the 600% limit to keep zooming at every step.
    zoomTo(view, 0.5);
    const QPointF held = view.mapToScene(cursor);
    const double startZoom = view.zoomFactor();
    for (const int pixels : {4, -4}) {
        for (int step = 0; step < 120; ++step) {
            const double before = view.zoomFactor();
            sendWheel(view, cursor, QPoint(0, pixels), QPoint(0, pixels * 2));
            const double change = std::abs(view.zoomFactor() / before - 1.0);
            check(change > 0.0 && change < 0.02, label + ": a touchpad step jumped the zoom by " +
                                                   std::to_string(change * 100.0) + "%");
            // `held` sits within half a pixel of the anchor at the start,
            // and that distance scales with the zoom like everything else.
            const double allowed = 1.0 + 0.5 * view.zoomFactor() / startZoom;
            check(pixelsApart(view, held, cursor) <= allowed,
                  label + ": the point under the cursor crept to " + describe(view.mapFromScene(held)) +
                      " during a smooth zoom");
        }
    }
    check(std::abs(view.zoomFactor() / startZoom - 1.0) < 1e-6,
          label + ": zooming in and back out did not return to the same zoom");
    check(pixelsApart(view, held, cursor) <= 1,
          label + ": after zooming in and back out the point under the cursor is at " +
              describe(view.mapFromScene(held)));

    // The zoom stops at its limits. Do it over the rightmost block, from 5%
    // to 600% and back: the block must stay under the cursor all the way.
    double rightEdge = 0.0;
    const BlockItem* rightmost = nullptr;
    for (const BlockItem* block : scene.blockItems()) {
        if (block->sceneBoundingRect().right() > rightEdge) {
            rightEdge = block->sceneBoundingRect().right();
            rightmost = block;
        }
    }
    zoomTo(view, DiagramView::kMinZoom);
    drag(view, Qt::MiddleButton, view.mapFromScene(rightmost->sceneBoundingRect().center()), cursor, 3);
    auto rightmostUnderCursor = [&]() {
        return rightmost->sceneBoundingRect().contains(view.mapToScene(cursor));
    };
    check(rightmostUnderCursor(), label + ": could not bring the rightmost block under the cursor");
    for (int notch = 0; notch < 60; ++notch) {
        sendWheel(view, cursor, QPoint(), QPoint(0, 120));
        check(rightmostUnderCursor(), label + ": zooming in over the rightmost block lost it at zoom " +
                                          std::to_string(view.zoomFactor()));
    }
    check(std::abs(view.zoomFactor() - DiagramView::kMaxZoom) < 1e-9, label + ": zoom-in limit not reached");
    for (int notch = 0; notch < 80; ++notch) {
        sendWheel(view, cursor, QPoint(), QPoint(0, -120));
        check(rightmostUnderCursor(), label + ": zooming out over the rightmost block lost it at zoom " +
                                          std::to_string(view.zoomFactor()));
    }
    check(std::abs(view.zoomFactor() - DiagramView::kMinZoom) < 1e-9, label + ": zoom-out limit not reached");

    pass(label + ": wheel and touchpad scrolling zoom around the cursor and never scroll the canvas");
}

// -----------------------------------------------------------------------------
// Test 4: dragging pans; clicking empty canvas clears the selection
// -----------------------------------------------------------------------------
void testDragPans(DiagramScene& scene, DiagramView& view, const std::string& label)
{
    zoomTo(view, 0.6);
    BlockItem* block = scene.blockItems().first();
    const QPointF blockCenter = block->sceneBoundingRect().center();
    const QPoint windowCenter = view.viewport()->rect().center();

    // --- Left-drag on empty canvas: the grabbed point follows the cursor on
    //     every single move, and the selection survives the drag.
    const QPoint empty = emptyCanvasPoint(view, scene);
    scene.clearSelection();
    block->setSelected(true);
    const QPointF grabbed = view.mapToScene(empty);
    dragWith(view, Qt::LeftButton, empty, empty + QPoint(-233, 141), 47, Qt::NoModifier,
             [&](const QPoint& cursor) {
                 check(pixelsApart(view, grabbed, cursor) == 0,
                       label + ": the canvas slipped under the cursor during a left-drag pan");
             });
    check(block->isSelected(), label + ": a pan drag cleared the selection");

    // --- Zooming straight after a pan must not jump: the point under the
    //     cursor stays put. (Qt's AnchorUnderMouse got this wrong.)
    const QPoint afterPan = empty + QPoint(-233, 141);
    const QPointF underCursor = view.mapToScene(afterPan);
    sendWheel(view, afterPan, QPoint(0, 20), QPoint(0, 40));
    check(pixelsApart(view, underCursor, afterPan) <= 1, label + ": the first zoom after a pan jumped");
    sendWheel(view, afterPan, QPoint(0, -20), QPoint(0, -40));

    // --- A click on empty canvas, without moving, clears the selection and
    //     does not move the canvas.
    check(view.itemAt(afterPan) == nullptr, label + ": expected empty canvas for the click test");
    const QPointF beforeClick = view.mapToScene(afterPan);
    sendMouse(view, QEvent::MouseButtonPress, afterPan, Qt::LeftButton, Qt::LeftButton);
    sendMouse(view, QEvent::MouseMove, afterPan + QPoint(2, 1), Qt::NoButton, Qt::LeftButton);
    sendMouse(view, QEvent::MouseButtonRelease, afterPan + QPoint(2, 1), Qt::LeftButton, Qt::NoButton);
    check(scene.selectedItems().isEmpty(), label + ": a click on empty canvas kept the selection");
    check(pixelsApart(view, beforeClick, afterPan) == 0, label + ": a click moved the canvas");

    // --- Shift + left-drag on empty canvas selects; it does not pan.
    const QPointF beforeShift = view.mapToScene(afterPan);
    drag(view, Qt::LeftButton, afterPan, afterPan + QPoint(90, 70), 6, Qt::ShiftModifier);
    check(pixelsApart(view, beforeShift, afterPan) == 0, label + ": Shift + drag panned the canvas");

    // --- Middle-drag starting over a block pans; the block stays put.
    drag(view, Qt::MiddleButton, view.mapFromScene(blockCenter), windowCenter, 4);
    const QPointF blockPos = block->pos();
    check(view.itemAt(windowCenter) != nullptr, label + ": expected the block under the window center");
    drag(view, Qt::MiddleButton, windowCenter, windowCenter + QPoint(120, -80), 10);
    check(block->pos() == blockPos, label + ": a middle-drag moved the block");
    check(pixelsApart(view, blockCenter, windowCenter + QPoint(120, -80)) == 0,
          label + ": a middle-drag over a block did not pan");

    const QPoint chordStart = view.mapFromScene(blockCenter);
    const QPoint chordEnd = chordStart + QPoint(-40, 20);
    sendMouse(view, QEvent::MouseButtonPress, chordStart, Qt::MiddleButton, Qt::MiddleButton);
    sendMouse(view, QEvent::MouseButtonPress, chordStart, Qt::LeftButton, Qt::MiddleButton | Qt::LeftButton);
    sendMouse(view, QEvent::MouseButtonRelease, chordStart, Qt::LeftButton, Qt::MiddleButton);
    sendMouse(view, QEvent::MouseMove, chordEnd, Qt::NoButton, Qt::MiddleButton);
    sendMouse(view, QEvent::MouseButtonRelease, chordEnd, Qt::MiddleButton, Qt::NoButton);
    check(pixelsApart(view, blockCenter, chordEnd) == 0,
          label + ": releasing a second button ended the middle-button pan");

    // --- Space + left-drag over a block pans too.
    drag(view, Qt::MiddleButton, view.mapFromScene(blockCenter), windowCenter, 4);
    QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(&view, &spaceDown);
    drag(view, Qt::LeftButton, windowCenter, windowCenter + QPoint(-150, 60), 10);
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(&view, &spaceUp);
    check(block->pos() == blockPos, label + ": Space + drag moved the block");
    check(pixelsApart(view, blockCenter, windowCenter + QPoint(-150, 60)) == 0,
          label + ": Space + drag over a block did not pan");

    // --- A plain left-drag on a block still moves the block, not the canvas.
    drag(view, Qt::MiddleButton, view.mapFromScene(blockCenter), windowCenter, 4);
    const QPointF emptyCorner = view.mapToScene(QPoint(5, 5));
    drag(view, Qt::LeftButton, windowCenter, windowCenter + QPoint(60, 40), 10);
    check(block->pos() != blockPos, label + ": a left-drag on a block did not move it");
    check(pixelsApart(view, emptyCorner, QPoint(5, 5)) == 0, label + ": moving a block panned the canvas");
    block->setPos(blockPos);
    scene.clearSelection();
    QApplication::processEvents();

    pass(label + ": drags pan with the canvas glued to the cursor; clicks clear the selection");
}

// Runs the four canvas tests on one diagram.
void testCanvas(const circus::Diagram& diagram, const std::string& label)
{
    DiagramScene scene;
    DiagramView view(&scene);
    view.resize(1000, 700);
    view.show();
    QApplication::processEvents();

    scene.loadDiagram(diagram);
    view.fitDiagramInView();
    QApplication::processEvents();

    // Fit View shows the whole diagram.
    const QRectF shown = view.visibleSceneRect();
    check(shown.contains(scene.itemsBoundingRect()), label + ": Fit View does not show the whole diagram");

    testSceneRectFollowsDiagram(scene, view, label);
    testEveryBlockReachable(scene, view, label);
    testScrollZooms(scene, view, label);
    testDragPans(scene, view, label);
}

// -----------------------------------------------------------------------------
// Test 5: the editor picker is always visible in the toolbar
// -----------------------------------------------------------------------------
void testEditorPickerAlwaysVisible()
{
    circus::ui::MainWindow window;
    check(window.minimumWidth() <= 1280,
          "the window's minimum width (" + std::to_string(window.minimumWidth()) +
              ") should allow a 1280-pixel window");

    auto* toolbar = window.findChild<QToolBar*>(QStringLiteral("mainToolbar"));
    auto* picker = window.findChild<QComboBox*>(QStringLiteral("ideCombo"));
    check(toolbar != nullptr && picker != nullptr, "main toolbar or editor picker not found");
    check(picker->count() > 0, "the editor picker lists no editors");

    // Try the narrowest window the user can make, then common sizes. A
    // request below the minimum is raised to the minimum by Qt.
    window.show();
    auto checkAtWidth = [&](int width) {
        window.resize(width, 800);
        QApplication::processEvents();

        // The picker's rectangle, in window coordinates.
        const QRect pickerRect(picker->mapTo(&window, QPoint(0, 0)), picker->size());
        check(picker->isVisible(), "the editor picker is hidden at window width " +
                                       std::to_string(window.width()));
        check(window.rect().contains(pickerRect),
              "the editor picker is cut off at window width " + std::to_string(window.width()));

        // Qt's overflow (">>") button appears when toolbar items do not fit.
        auto* overflow = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        check(overflow == nullptr || !overflow->isVisible(),
              "toolbar items overflow at window width " + std::to_string(window.width()));
    };
    for (const int width : {200, 1280, 1440}) {
        checkAtWidth(width);
    }
    const auto scale = circus::ui::currentUiScale();
    auto* large = window.findChild<QAction*>(QStringLiteral("uiScaleLargeAction"));
    auto* normal = window.findChild<QAction*>(QStringLiteral("uiScaleNormalAction"));
    check(large && normal, "UI size actions should exist");
    large->trigger();
    check(window.minimumWidth() <= 1280, "switching to large text should preserve the 1280-pixel layout");
    checkAtWidth(1280);
    normal->trigger();
    checkAtWidth(1280);
    circus::ui::applyCircusTheme(*qApp, circus::ui::ThemeMode::Dark, scale);
    QSettings().remove(QStringLiteral("view/uiScale"));
    pass("the \"Open HDL in\" editor picker is fully visible from the minimum window width (" +
         std::to_string(window.minimumWidth()) + " px) up");
}

void testSimulationToolbar()
{
    using circus::ui::SimToolbar;
    SimToolbar toolbar;
    auto* readout = toolbar.findChild<QLabel*>(QStringLiteral("cycleReadout"));
    check(readout != nullptr && !toolbar.hasCycles(), "new simulation toolbar should be empty");
    int emissions = 0;
    QObject::connect(&toolbar, &SimToolbar::cycleChanged, [&emissions](int, quint64) { ++emissions; });
    toolbar.setCycles({0, std::numeric_limits<uint64_t>::max()}, QStringLiteral("100 ps"));
    check(emissions == 1 && toolbar.currentTime() == 0 && readout->text().contains(QStringLiteral("0 ps")),
          "loading cycles should emit once at zero");
    toolbar.goToCycle(20);
    check(emissions == 2 && toolbar.currentCycle() == 1 &&
              readout->text().contains(QStringLiteral("1844674407370955161500 ps")),
          "cycle index should clamp and large times should stay exact");
    toolbar.setCycles({}, QStringLiteral("1 ns"));
    check(emissions == 2 && !toolbar.hasCycles() && toolbar.currentCycle() == 0 &&
              readout->text() == QStringLiteral("No waveform loaded"),
          "an empty cycle list should reset controls and readout");
    pass("Simulation toolbar resets empty timelines, clamps playback, and displays exact times");
}

// -----------------------------------------------------------------------------
// Test 6: Open Testbench menu & buttons discover top + internal testbenches
// -----------------------------------------------------------------------------
void testOpenTestbenchMenu()
{
    QTemporaryDir tmp;
    check(tmp.isValid(), "could not create temporary project dir for testbench UI test");
    const QDir root(tmp.path());
    check(root.mkpath(QStringLiteral("rtl")) && root.mkpath(QStringLiteral("tb")),
          "could not create rtl/ and tb/ subdirs");

    auto writeFile = [](const QString& path, const QString& text) {
        QFile f(path);
        check(f.open(QIODevice::WriteOnly | QIODevice::Text),
              "could not write " + path.toStdString());
        QTextStream(&f) << text;
    };

    const QString socSv = root.filePath(QStringLiteral("rtl/soc.sv"));
    const QString aluSv = root.filePath(QStringLiteral("rtl/alu.sv"));
    const QString tbSoc = root.filePath(QStringLiteral("tb/tb_soc.sv"));
    const QString tbAlu = root.filePath(QStringLiteral("tb/alu_tb.sv"));
    writeFile(socSv, QStringLiteral("module soc; endmodule\n"));
    writeFile(aluSv, QStringLiteral("module alu; endmodule\n"));
    writeFile(tbSoc, QStringLiteral("module tb_soc;\nendmodule\n"));
    writeFile(tbAlu, QStringLiteral("module alu_tb;\nendmodule\n"));

    circus::Diagram diagram;
    diagram.topModule = "soc";
    circus::DiagramBlock alu;
    alu.id = "b_alu";
    alu.kind = circus::BlockKind::Module;
    alu.moduleName = "alu";
    alu.instanceName = "u_alu";
    alu.source = {aluSv.toStdString(), 1};
    diagram.blocks.push_back(alu);

    circus::DiagramBlock dec;
    dec.id = "b_dec";
    dec.kind = circus::BlockKind::Module;
    dec.moduleName = "decoder";
    dec.instanceName = "u_dec";
    diagram.blocks.push_back(dec);

    const QString diagPath = root.filePath(QStringLiteral("soc.circus.json"));
    std::string error;
    check(circus::saveDiagramToFile(diagram, diagPath.toStdString(), &error),
          "could not save test diagram: " + error);

    circus::ui::MainWindow window;
    check(window.openPath(diagPath), "MainWindow::openPath failed on test diagram");

    auto* tbMenu = window.findChild<QMenu*>(QStringLiteral("openTestbenchMenu"));
    auto* mainHdlBtn = window.findChild<QToolButton*>(QStringLiteral("openHdlToolbarButton"));
    auto* mainTbBtn = window.findChild<QToolButton*>(QStringLiteral("openTestbenchButton"));
    auto* topTbBtn = window.findChild<QPushButton*>(QStringLiteral("openTopTbButton"));
    auto* modTbBtn = window.findChild<QPushButton*>(QStringLiteral("openModuleTbButton"));
    check(tbMenu != nullptr && mainHdlBtn != nullptr && mainTbBtn != nullptr &&
              topTbBtn != nullptr && modTbBtn != nullptr,
          "expected Open HDL / Open Testbench menu and buttons to exist");
    check(mainTbBtn->menu() == tbMenu,
          "Main toolbar Open Testbench button should share openTestbenchMenu");

    // Verify Register and Combinational block helpers create the expected blocks.
    DiagramScene blockScene;
    BlockItem* regItem = blockScene.addNewRegisterBlock(QPointF(100, 100));
    check(regItem != nullptr && regItem->block().moduleName == "always_ff" &&
              regItem->block().shape == circus::BlockShape::FlipFlop,
          "addNewRegisterBlock should create an always_ff FlipFlop block");
    BlockItem* combItem = blockScene.addNewCombBlock(QPointF(300, 100));
    check(combItem != nullptr && combItem->block().moduleName == "always_comb" &&
              combItem->block().shape == circus::BlockShape::Rectangle,
          "addNewCombBlock should create an always_comb block");

    // Trigger dynamic menu population just like Qt does right before showing it.
    Q_EMIT tbMenu->aboutToShow();
    QList<QAction*> nonSep;
    for (QAction* a : tbMenu->actions()) {
        if (!a->isSeparator()) {
            nonSep << a;
        }
    }
    check(nonSep.size() == 2,
          "expected 2 testbench entries (top soc + internal alu), got " +
              std::to_string(nonSep.size()));
    check(nonSep[0]->text().contains(QStringLiteral("tb_soc")) &&
              nonSep[0]->text().contains(QStringLiteral("top: soc")),
          "first testbench menu item should be top-level tb_soc, got: " +
              nonSep[0]->text().toStdString());
    check(nonSep[1]->text().contains(QStringLiteral("alu_tb")) &&
              nonSep[1]->text().contains(QStringLiteral("alu")),
          "second testbench menu item should be internal alu_tb, got: " +
              nonSep[1]->text().toStdString());

    pass("Open Testbench menu lists top-level and existing internal module testbenches");
}

// -----------------------------------------------------------------------------
// Test 7: Undo (Ctrl+Z) and Redo (Ctrl+Shift+Z / Ctrl+Y)
// -----------------------------------------------------------------------------
void testUndoRedo()
{
    DiagramScene scene;
    DiagramView view(&scene);
    view.resize(900, 600);
    view.show();
    QApplication::processEvents();

    check(!scene.canUndo() && !scene.canRedo(), "fresh scene should have empty undo/redo stacks");

    // 1. Add two blocks and connect them.
    BlockItem* b1 = scene.addNewBlock(circus::BlockKind::Module, QPointF(100, 100));
    const QString b1Id = b1->id();
    BlockItem* b2 = scene.addNewRegisterBlock(QPointF(400, 100));
    check(scene.blockItems().size() == 2, "expected 2 blocks after adding");
    check(scene.canUndo() && !scene.canRedo(), "canUndo should be true after adding blocks");

    circus::ui::WireItem* w = scene.connectBlocks(b1, b2);
    check(w != nullptr && scene.wireItems().size() == 1, "expected 1 wire after connecting");

    // 2. Drag b1 across the canvas: should coalesce into ONE undo step.
    view.fitDiagramInView();
    QApplication::processEvents();
    const QPointF beforeDrag = b1->pos();
    const QPoint startPx = view.mapFromScene(b1->sceneBoundingRect().center());
    drag(view, Qt::LeftButton, startPx, startPx + QPoint(80, 40), 8);
    QApplication::processEvents();
    check(b1->pos() != beforeDrag, "dragging b1 should move it");

    // Undo drag -> restores b1 to its pre-drag position in one step.
    check(scene.undo(), "undo drag should succeed");
    BlockItem* b1AfterUndoDrag = scene.findBlockItem(b1Id);
    check(b1AfterUndoDrag != nullptr && b1AfterUndoDrag->pos() == beforeDrag,
          "one undo should revert the entire drag");
    check(scene.canRedo(), "canRedo should be true after undo");

    // Redo drag -> moves it back.
    check(scene.redo(), "redo drag should succeed");
    b1AfterUndoDrag = scene.findBlockItem(b1Id);
    check(b1AfterUndoDrag != nullptr && b1AfterUndoDrag->pos() != beforeDrag,
          "redo should re-apply the drag");

    // Undo drag, undo wire, undo register -> back to 1 block, 0 wires.
    check(scene.undo(), "undo 1 (drag)");
    check(scene.undo(), "undo 2 (wire)");
    check(scene.wireItems().isEmpty(), "wire should be gone after undo");
    check(scene.undo(), "undo 3 (register)");
    check(scene.blockItems().size() == 1, "only first module should remain");

    // New edit after undo clears redo stack.
    scene.addNewCombBlock(QPointF(300, 200));
    check(!scene.canRedo(), "new edit after undo must clear redo stack");
    check(scene.blockItems().size() == 2, "expected 2 blocks after adding comb block");

    // Verify MainWindow actions and shortcuts (Ctrl+Z, Ctrl+Shift+Z, Ctrl+Y).
    circus::ui::MainWindow window;
    auto* undoAct = window.findChild<QAction*>(QStringLiteral("undoAction"));
    auto* redoAct = window.findChild<QAction*>(QStringLiteral("redoAction"));
    check(undoAct != nullptr && redoAct != nullptr, "MainWindow should expose undoAction and redoAction");
    check(!undoAct->isEnabled() && !redoAct->isEnabled(), "undo/redo start disabled");
    check(undoAct->shortcut() == QKeySequence::Undo, "undoAction should bind Ctrl+Z");
    const QList<QKeySequence> redoKeys = redoAct->shortcuts();
    check(redoKeys.contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)) &&
              redoKeys.contains(QKeySequence(Qt::CTRL | Qt::Key_Y)),
          "redoAction should bind both Ctrl+Shift+Z and Ctrl+Y");

    pass("Undo (Ctrl+Z) and Redo (Ctrl+Shift+Z / Ctrl+Y) work across adds, wires, and drags");
}

// -----------------------------------------------------------------------------
// Test 8: View settings (Light/Dark theme, UI size, grid, wire spotlight)
// -----------------------------------------------------------------------------
void testViewSettings()
{
    circus::ui::MainWindow window;
    auto* darkAct = window.findChild<QAction*>(QStringLiteral("darkThemeAction"));
    auto* lightAct = window.findChild<QAction*>(QStringLiteral("lightThemeAction"));
    auto* smallAct = window.findChild<QAction*>(QStringLiteral("uiScaleSmallAction"));
    auto* normalAct = window.findChild<QAction*>(QStringLiteral("uiScaleNormalAction"));
    auto* largeAct = window.findChild<QAction*>(QStringLiteral("uiScaleLargeAction"));
    auto* xlargeAct = window.findChild<QAction*>(QStringLiteral("uiScaleXLargeAction"));
    auto* gridAct = window.findChild<QAction*>(QStringLiteral("showGridAction"));
    auto* spotlightAct = window.findChild<QAction*>(QStringLiteral("spotlightWiresAction"));
    check(darkAct != nullptr && lightAct != nullptr && smallAct != nullptr &&
              normalAct != nullptr && largeAct != nullptr && xlargeAct != nullptr &&
              gridAct != nullptr && spotlightAct != nullptr,
          "expected all View menu setting actions to exist");

    // Defaults: Dark theme, Normal UI scale, grid on, spotlight on.
    check(circus::ui::currentThemeMode() == circus::ui::ThemeMode::Dark, "default theme should be Dark");
    check(circus::ui::colors::canvas().lightness() < 50, "dark canvas should be dark");

    // Switch to Light mode.
    lightAct->trigger();
    check(circus::ui::currentThemeMode() == circus::ui::ThemeMode::Light, "theme should switch to Light");
    check(circus::ui::colors::canvas().lightness() > 200, "light canvas should be bright");
    check(QSettings().value(QStringLiteral("view/theme")).toString() == QStringLiteral("light"),
          "light theme should persist to QSettings");

    // Switch UI sizes and verify font point size scales monotonically.
    smallAct->trigger();
    const qreal ptSmall = QApplication::font().pointSizeF();
    normalAct->trigger();
    const qreal ptNormal = QApplication::font().pointSizeF();
    largeAct->trigger();
    const qreal ptLarge = QApplication::font().pointSizeF();
    xlargeAct->trigger();
    const qreal ptXLarge = QApplication::font().pointSizeF();
    check(ptSmall < ptNormal && ptNormal < ptLarge && ptLarge < ptXLarge,
          "UI scale actions should scale application font size monotonically");
    check(QSettings().value(QStringLiteral("view/uiScale")).toString() == QStringLiteral("xlarge"),
          "UI scale should persist to QSettings");

    // Toggle canvas grid and wire spotlight.
    gridAct->setChecked(false);
    spotlightAct->setChecked(false);
    check(!QSettings().value(QStringLiteral("view/showGrid"), true).toBool(),
          "showGrid=false should persist");
    check(!QSettings().value(QStringLiteral("view/spotlightWires"), true).toBool(),
          "spotlightWires=false should persist");

    // Restore defaults.
    darkAct->trigger();
    normalAct->trigger();
    gridAct->setChecked(true);
    spotlightAct->setChecked(true);
    check(circus::ui::currentThemeMode() == circus::ui::ThemeMode::Dark, "theme should restore to Dark");

    pass("View settings: Light/Dark theme, UI scale, grid, and wire spotlight apply and persist");
}

// -----------------------------------------------------------------------------
// Test 9: SvgShapeLoader (built-in EDA silhouettes + custom .svg parsing)
// -----------------------------------------------------------------------------
void testSvgShapeLoader()
{
    const QRectF box(0.0, 0.0, 180.0, 120.0);
    for (circus::BlockShape shape : {circus::BlockShape::Rectangle, circus::BlockShape::Alu,
                                     circus::BlockShape::Mux, circus::BlockShape::Control,
                                     circus::BlockShape::RegFile, circus::BlockShape::FlipFlop}) {
        const QPainterPath p = circus::ui::buildBlockShapePath(shape, box, QString(), 8.0);
        check(!p.isEmpty(), "built-in block shape should produce a non-empty QPainterPath");
        check(p.boundingRect().width() > 100.0 && p.boundingRect().height() > 80.0,
              "built-in block shape should fill the requested rect");
    }

    // Valid custom SVG with M/L/H/V/C/Q/Z and <polygon>.
    QTemporaryDir dir;
    check(dir.isValid(), "could not create temporary dir for SVG test");
    const QString svgPath = dir.filePath(QStringLiteral("custom_unit.svg"));
    {
        QFile f(svgPath);
        check(f.open(QIODevice::WriteOnly | QIODevice::Text), "could not write custom SVG");
        QTextStream ts(&f);
        ts << "<svg viewBox=\"0 0 100 100\">"
           << "<path d=\"M 0,0 L 100,20 H 90 V 80 C 80,90 20,90 10,80 Q 0,50 0,0 Z\"/>"
           << "<polygon points=\"10,10 20,10 15,20\"/>"
           << "</svg>";
    }
    QString err;
    const QPainterPath loaded = circus::ui::loadSvgVectorPath(svgPath, &err);
    check(!loaded.isEmpty() && err.isEmpty(), "valid custom SVG should load cleanly");
    check(loaded.boundingRect().width() <= 1.05 && loaded.boundingRect().height() <= 1.05,
          "loaded SVG path should be normalized to [0,1]x[0,1]");

    // Reject missing and malformed SVGs cleanly.
    const QPainterPath missing =
        circus::ui::loadSvgVectorPath(dir.filePath(QStringLiteral("nope.svg")), &err);
    check(missing.isEmpty() && !err.isEmpty(), "missing SVG should fail with an error");

    const QString badSvgPath = dir.filePath(QStringLiteral("bad.svg"));
    {
        QFile f(badSvgPath);
        check(f.open(QIODevice::WriteOnly | QIODevice::Text), "could not write bad SVG");
        QTextStream ts(&f);
        ts << "<svg><path d=\"M +-5,0\"/><path d=\"M 0,1e400\"/></svg>";
    }
    const QPainterPath badLoaded = circus::ui::loadSvgVectorPath(badSvgPath, &err);
    check(badLoaded.isEmpty(), "malformed SVG with +-5 / overflow should produce an empty path");
    const QString parseError = err;
    err.clear();
    check(!parseError.isEmpty() && circus::ui::loadSvgVectorPath(badSvgPath, &err).isEmpty() &&
              err == parseError, "cached SVG failures must preserve the error message");

    pass("SvgShapeLoader: built-in EDA silhouettes, custom SVG parsing, and malformed input rejection");
}

// -----------------------------------------------------------------------------
// Test 10: Undirected single-wire collapsing, Net Tunnels, Click-to-Trace & Pin
// -----------------------------------------------------------------------------
void testGroupingTunnelsAndPinning()
{
    circus::Diagram diag;
    diag.topModule = "tunnel_test";

    auto addMod = [&](const std::string& id, double x, double y) {
        circus::DiagramBlock b;
        b.id = id;
        b.kind = circus::BlockKind::Module;
        b.moduleName = id;
        b.instanceName = id;
        b.x = x;
        b.y = y;
        b.w = 180.0;
        b.h = 100.0;
        diag.blocks.push_back(b);
    };
    addMod("col0", 62.5, 101.25);
    addMod("col1", 460.0, 100.0);
    addMod("col2", 900.0, 100.0); // > 580px from col0 -> becomes a Net Tunnel

    auto addWire = [&](const std::string& id, const std::string& src, const std::string& dst,
                       const std::string& sig) {
        circus::DiagramWire w;
        w.id = id;
        w.sourceBlockId = src;
        w.targetBlockId = dst;
        w.sourcePort = sig;
        w.targetPort = sig;
        w.signalName = sig;
        diag.wires.push_back(w);
    };
    // Bidirectional pair between col0 and col1 (2 forward + 1 reverse = 3 wires).
    addWire("w_fwd1", "col0", "col1", "sig_a");
    addWire("w_fwd2", "col0", "col1", "sig_b");
    addWire("w_rev1", "col1", "col0", "sig_ack");
    // Long-range wire from col0 to col2 (> 580px span).
    addWire("w_long", "col0", "col2", "ctrl_bus");

    DiagramScene scene;
    scene.loadDiagram(diag);
    check(scene.diagram().blocks.front().x == 62.5 && scene.diagram().blocks.front().y == 101.25,
          "loading should preserve saved coordinates between grid lines");

    // 1. Bidirectional pair collapses to strictly ONE visible grouped wire.
    int visiblePairWires = 0;
    circus::ui::WireItem* bundleRep = nullptr;
    for (circus::ui::WireItem* w : scene.wireItems()) {
        if (w->id() == QStringLiteral("w_long")) continue;
        if (w->isVisible()) {
            ++visiblePairWires;
            bundleRep = w;
        }
    }
    check(visiblePairWires == 1 && bundleRep != nullptr,
          "bidirectional pair should collapse to strictly 1 visible wire");
    check(bundleRep->isGrouped() && bundleRep->isBidirectional(),
          "collapsed bidirectional bundle should be marked grouped and bidirectional");

    scene.setFindings({{circus::FindingSeverity::Error, "width-mismatch", "Hidden wire mismatch",
                        "w_fwd2", {}}});
    check(bundleRep->toolTip().contains(QStringLiteral("Hidden wire mismatch")),
          "a finding on a hidden wire should appear on its visible bundle");
    scene.clearFindings();
    check(!bundleRep->toolTip().contains(QStringLiteral("Hidden wire mismatch")),
          "clearing findings should remove hidden wire findings from the bundle");

    // 2. Long-range wire is a hidden Net Tunnel at rest, materializes on select,
    //    and respects setShowAllBusWires(true).
    circus::ui::WireItem* longWire = scene.findWireItem(QStringLiteral("w_long"));
    check(longWire != nullptr && longWire->isBusRail(), "long-span wire should be classified as a bus rail");
    check(longWire->isHiddenTunnel(), "bus rail should be a hidden net tunnel at rest");
    check(longWire->shape().isEmpty(), "hidden net tunnel should not intercept clicks on empty canvas");

    scene.selectElement(QStringLiteral("col0"));
    check(!longWire->isHiddenTunnel(), "selecting col0 should spotlight its tunneled wire");
    scene.findBlockItem(QStringLiteral("col1"))->setSelected(true);
    check(!longWire->isHiddenTunnel(), "selecting two blocks should spotlight both sets of wires");
    scene.clearSelection();
    check(longWire->isHiddenTunnel(), "clearing selection should return bus rail to hidden tunnel");

    scene.setShowAllBusWires(true);
    check(!longWire->isHiddenTunnel(), "Show Bus Rails Always should reveal tunneled wires at rest");
    scene.setShowAllBusWires(false);
    check(longWire->isHiddenTunnel(), "disabling Show Bus Rails Always should re-hide tunneled wires");

    // 3. Pinning a signal extracts it onto its own visible wire; unpinning collapses it back.
    scene.setWirePinned(QStringLiteral("w_fwd2"), true);
    int visibleAfterPin = 0;
    for (circus::ui::WireItem* w : scene.wireItems()) {
        if (w->id() != QStringLiteral("w_long") && w->isVisible()) ++visibleAfterPin;
    }
    check(visibleAfterPin == 2, "pinning one signal should yield 1 pinned wire + 1 collapsed bundle");
    scene.setWirePinned(QStringLiteral("w_fwd2"), false);
    int visibleAfterUnpin = 0;
    for (circus::ui::WireItem* w : scene.wireItems()) {
        if (w->id() != QStringLiteral("w_long") && w->isVisible()) ++visibleAfterUnpin;
    }
    check(visibleAfterUnpin == 1, "unpinning should collapse back to 1 wire");

    check(scene.undo() && scene.findWireItem(QStringLiteral("w_fwd2"))->wire().pinned,
          "one undo should restore a pin removed from a grouped wire");
    check(scene.redo() && !scene.findWireItem(QStringLiteral("w_fwd2"))->wire().pinned,
          "redo should restore the collapsed wire");
    scene.selectElement(QStringLiteral("w_fwd1"));
    scene.deleteWire(QStringLiteral("w_fwd2"));
    check(scene.findWireItem(QStringLiteral("w_fwd2")) == nullptr &&
              scene.findWireItem(QStringLiteral("w_fwd1"))->isSelected(),
          "deleting a hidden wire by ID should preserve its selected bundle representative");
    check(scene.undo() && scene.findWireItem(QStringLiteral("w_fwd2")) != nullptr,
          "undo should restore a deleted hidden wire");

    pass("Grouping, Net Tunnels, Click-to-Trace, and external signal pinning");
}

void testSinglePortOutputFanOut()
{
    circus::Diagram diag;
    diag.topModule = "fanout_top";
    auto addMod = [&](const std::string& id, double x, double y, circus::BlockShape shape) {
        circus::DiagramBlock b;
        b.id = id;
        b.kind = circus::BlockKind::Module;
        b.moduleName = id;
        b.instanceName = id;
        b.shape = shape;
        b.x = x;
        b.y = y;
        b.w = 180;
        b.h = 90;
        diag.blocks.push_back(b);
    };
    addMod("alu", 400, 500, circus::BlockShape::Alu);
    addMod("hold", 720, 500, circus::BlockShape::FlipFlop);
    addMod("pc_mux", 1300, 120, circus::BlockShape::Mux);
    addMod("wb_mux", 1300, 880, circus::BlockShape::Mux);

    auto addOut = [&](const std::string& id, const std::string& dst, const std::string& dstPort,
                      bool pinned) {
        circus::DiagramWire w;
        w.id = id;
        w.sourceBlockId = "alu";
        w.sourcePort = "port_out";
        w.targetBlockId = dst;
        w.targetPort = dstPort;
        w.signalName = "alu_out";
        w.width = 32;
        w.pinned = pinned;
        diag.wires.push_back(w);
    };
    addOut("w_hold", "hold", "addr", true);
    addOut("w_pc", "pc_mux", "jalr", false);
    addOut("w_wb", "wb_mux", "alu", false);

    DiagramScene scene;
    scene.loadDiagram(diag);

    auto* aluBlock = scene.findBlockItem(QStringLiteral("alu"));
    auto* wHold = scene.findWireItem(QStringLiteral("w_hold"));
    auto* wPc = scene.findWireItem(QStringLiteral("w_pc"));
    auto* wWb = scene.findWireItem(QStringLiteral("w_wb"));
    check(aluBlock != nullptr && wHold != nullptr && wPc != nullptr && wWb != nullptr,
          "fan-out fixture blocks and wires must exist");
    check(!wHold->isBusRail() && wPc->isBusRail() && wWb->isBusRail(),
          "long pc/wb wires should classify as bus rails while direct hold wire does not");

    const QPointF pHold = aluBlock->anchorFor(wHold, true);
    const QPointF pPc = aluBlock->anchorFor(wPc, true);
    const QPointF pWb = aluBlock->anchorFor(wWb, true);
    check(QLineF(pHold, pPc).length() < 0.5,
          "top bus-rail wire from alu.port_out must exit from the exact same port anchor as direct wire");
    check(QLineF(pHold, pWb).length() < 0.5,
          "bottom bus-rail wire from alu.port_out must exit from the exact same port anchor as direct wire");
    check(std::abs(pHold.x() - aluBlock->sceneBoundingRect().right()) < 12.0,
          "alu.port_out anchor must sit on the right edge of the ALU block");

    // Also verify opening the self-contained prism-singlecycle datapath picks up
    // its vcdScope and discovers tb_core_tile in the Testbench menu.
    circus::ui::MainWindow window;
    const QString dpPath =
        QStringLiteral(CIRCUS_REPO_ROOT "/examples/prism-singlecycle/datapath.circus.json");
    check(window.openPath(dpPath), "failed to open self-contained prism-singlecycle/datapath.circus.json");
    QApplication::processEvents();
    check(window.activeWaveformScopePath() == QStringLiteral("core"),
          "datapath.circus.json root vcdScope should be 'core'");
    auto* tbMenu = window.findChild<QMenu*>(QStringLiteral("openTestbenchMenu"));
    check(tbMenu != nullptr, "openTestbenchMenu must exist");
    QMetaObject::invokeMethod(tbMenu, "aboutToShow", Qt::DirectConnection);
    bool foundTb = false;
    for (QAction* act : tbMenu->actions()) {
        if (act->text().contains(QStringLiteral("tb_core_tile"))) {
            foundTb = true;
            break;
        }
    }
    check(foundTb, "Open Testbench menu must discover tb_core_tile for prism-singlecycle/datapath.circus.json");

    pass("Single-port output fan-out anchor sharing and prism-singlecycle project setup");
}

void testNestedModuleDrillDown()
{
    circus::ui::MainWindow window;
    window.resize(1280, 800);
    window.show();
    QApplication::processEvents();

    auto* scene = window.findChild<DiagramScene*>();
    auto* breadcrumbBar = window.findChild<QFrame*>(QStringLiteral("hierarchyBreadcrumbBar"));
    auto* upAction = window.findChild<QAction*>(QStringLiteral("navigateUpAction"));
    auto* scopeLabel = window.findChild<QLabel*>(QStringLiteral("breadcrumbScopeLabel"));
    check(scene != nullptr && breadcrumbBar != nullptr && upAction != nullptr && scopeLabel != nullptr,
          "hierarchy widgets and actions must exist on MainWindow");

    // 1. Open prism-singlecycle core_tile.circus.json and drill into b_core (datapath).
    const QString coreTilePath =
        QStringLiteral(CIRCUS_REPO_ROOT "/examples/prism-singlecycle/core_tile.circus.json");
    check(window.openPath(coreTilePath), "failed to open core_tile.circus.json");
    QApplication::processEvents();

    QString error;
    check(!window.openPath(coreTilePath + QStringLiteral(".missing"), &error) &&
              error.contains(QStringLiteral(".missing")), "missing diagrams should return a noninteractive error");
    check(!window.loadVcd(coreTilePath, &error) && error.contains(QStringLiteral("enddefinitions")),
          "invalid VCD input should return the parser error without a dialog");
    check(!window.selectElement(QStringLiteral("missing-block")) &&
              window.currentTopModule() == QStringLiteral("core_tile"),
          "failed startup requests should leave the open diagram intact");

    check(window.hierarchyDepth() == 0, "root diagram starts at hierarchy depth 0");
    check(!breadcrumbBar->isVisible(), "breadcrumb bar should be hidden at root level");
    check(!upAction->isEnabled(), "navigateUpAction should be disabled at root level");

    BlockItem* coreBlock = scene->findBlockItem(QStringLiteral("b_core"));
    check(coreBlock != nullptr, "core_tile should contain b_core");
    check(coreBlock->hasSubdiagram(),
          "b_core (datapath) should auto-detect sibling datapath.circus.json");

    check(window.openSubdiagram(QStringLiteral("b_core"), false),
          "drilling into b_core should open datapath.circus.json");
    QApplication::processEvents();

    check(window.hierarchyDepth() == 1, "drilling into b_core should reach hierarchy depth 1");
    check(window.currentTopModule() == QStringLiteral("datapath"),
          "drilled-in top module should be datapath");
    check(window.activeWaveformScopePath() == QStringLiteral("core"),
          "active VCD scope path should be 'core'");
    check(breadcrumbBar->isVisible(), "breadcrumb bar should become visible when drilled in");
    check(upAction->isEnabled(), "navigateUpAction should be enabled when drilled in");
    check(window.findChild<QPushButton*>(QStringLiteral("breadcrumbDepth_0")) != nullptr,
          "breadcrumb should include clickable root level button");

    // Navigate back up and verify parent selection is restored.
    check(window.navigateUp(), "navigateUp should return to core_tile");
    QApplication::processEvents();
    check(window.hierarchyDepth() == 0, "after navigateUp, hierarchy depth should be 0");
    check(window.currentTopModule() == QStringLiteral("core_tile"),
          "after navigateUp, top module should be core_tile");
    check(!breadcrumbBar->isVisible(), "breadcrumb bar should hide again at root");
    BlockItem* restoredCore = scene->findBlockItem(QStringLiteral("b_core"));
    check(restoredCore != nullptr && restoredCore->isSelected(),
          "navigating up should re-select the block that was drilled into");

    // 2. Scoped VCD replay across two instances of the same submodule + blank subdiagram + RTL generation.
    QTemporaryDir tmp;
    check(tmp.isValid(), "failed to create temp dir for drill-down UI test");

    circus::Diagram topDiag;
    topDiag.topModule = "dual_top";
    {
        circus::DiagramBlock inPin;
        inPin.id = "p_in";
        inPin.kind = circus::BlockKind::InputPin;
        inPin.instanceName = "din";
        inPin.width = 8;
        topDiag.blocks.push_back(inPin);

        circus::DiagramBlock instA;
        instA.id = "b_a";
        instA.kind = circus::BlockKind::Module;
        instA.moduleName = "leaf_unit";
        instA.instanceName = "u_a";
        topDiag.blocks.push_back(instA);

        circus::DiagramBlock instB;
        instB.id = "b_b";
        instB.kind = circus::BlockKind::Module;
        instB.moduleName = "leaf_unit";
        instB.instanceName = "u_b";
        topDiag.blocks.push_back(instB);

        circus::DiagramBlock genTarget;
        genTarget.id = "b_gen";
        genTarget.kind = circus::BlockKind::Module;
        genTarget.moduleName = "sub_pipe";
        genTarget.instanceName = "u_pipe";
        topDiag.blocks.push_back(genTarget);

        circus::DiagramWire wIn;
        wIn.id = "w_in";
        wIn.sourceBlockId = "p_in";
        wIn.targetBlockId = "b_gen";
        wIn.targetPort = "x";
        wIn.signalName = "din";
        wIn.width = 8;
        topDiag.wires.push_back(wIn);
    }
    circus::autoLayoutDiagram(topDiag);

    circus::Diagram leafDiag;
    leafDiag.topModule = "leaf_unit";
    {
        circus::DiagramBlock outPin;
        outPin.id = "p_val";
        outPin.kind = circus::BlockKind::OutputPin;
        outPin.instanceName = "val";
        outPin.width = 8;
        leafDiag.blocks.push_back(outPin);

        circus::DiagramBlock controller;
        controller.id = "b_fsm";
        controller.instanceName = "u_fsm";
        controller.moduleName = "controller";
        controller.fsm = circus::makeDefaultFsmSpec();
        leafDiag.blocks.push_back(controller);
    }

    const QString topPath = tmp.filePath(QStringLiteral("dual_top.circus.json"));
    const QString leafPath = tmp.filePath(QStringLiteral("leaf_unit.circus.json"));
    std::string err;
    check(circus::saveDiagramToFile(topDiag, topPath.toStdString(), &err),
          "save dual_top failed: " + err);
    check(circus::saveDiagramToFile(leafDiag, leafPath.toStdString(), &err),
          "save leaf_unit failed: " + err);

    const QString vcdPath = tmp.filePath(QStringLiteral("dual_top.vcd"));
    {
        QFile f(vcdPath);
        check(f.open(QIODevice::WriteOnly | QIODevice::Text), "open temp VCD failed");
        QTextStream out(&f);
        out << "$timescale 1ns $end\n"
            << "$scope module tb $end\n"
            << "  $scope module dut $end\n"
            << "    $var wire 1 ! clk $end\n"
            << "    $scope module u_a $end\n"
            << "      $var wire 8 \" val $end\n"
            << "      $scope module u_fsm $end\n"
            << "        $var reg 1 % state $end\n"
            << "      $upscope $end\n"
            << "    $upscope $end\n"
            << "    $scope module u_b $end\n"
            << "      $var wire 8 # val $end\n"
            << "      $scope module u_fsm $end\n"
            << "        $var reg 1 & state $end\n"
            << "      $upscope $end\n"
            << "    $upscope $end\n"
            << "  $upscope $end\n"
            << "$upscope $end\n"
            << "$enddefinitions $end\n"
            << "#0\n0!\nb10101010 \"\nb01010101 #\n0%\n1&\n"
            << "#10\n1!\n#20\n0!\nx&\n#30\n1!\n";
    }

    // Write SV files for RTL-generated drill-down of sub_pipe.
    const QString svPath = tmp.filePath(QStringLiteral("sub_pipe.sv"));
    {
        QFile f(svPath);
        check(f.open(QIODevice::WriteOnly | QIODevice::Text), "open temp SV failed");
        QTextStream out(&f);
        out << "module stage_inc(input logic [7:0] a, output logic [7:0] b);\n"
            << "  assign b = a + 8'd1;\n"
            << "endmodule\n"
            << "module sub_pipe(input logic clk, input logic rst_n, input logic [7:0] x, output logic [7:0] y);\n"
            << "  stage_inc u_inc(.a(x), .b(y));\n"
            << "endmodule\n";
    }

    check(window.openPath(topPath), "open dual_top.circus.json failed");
    check(window.loadVcd(vcdPath), "load dual_top.vcd failed");
    QApplication::processEvents();

    // Drill into u_a -> val must be 0xAA from tb.dut.u_a.val.
    check(window.openSubdiagram(QStringLiteral("b_a"), false), "drill into u_a failed");
    QApplication::processEvents();
    BlockItem* valPinA = scene->findBlockItem(QStringLiteral("p_val"));
    check(valPinA != nullptr && valPinA->liveValue() == QStringLiteral("0xAA"),
          "u_a.val should read 0xAA, got: " + (valPinA ? valPinA->liveValue().toStdString() : "<null>"));
    check(valPinA->liveSource().contains(QStringLiteral("u_a.val")),
          "u_a.val liveSource should name u_a.val");
    check(scopeLabel->isVisible() && scopeLabel->text().contains(QStringLiteral("u_a")),
          "breadcrumb scope label should show VCD scope u_a");
    auto* fsmA = window.openFsmEditor(QStringLiteral("b_fsm"));
    check(fsmA && fsmA->fsmScene()->findStateItem(QStringLiteral("st_idle"))->isSimActive(),
          "the FSM in u_a should highlight its IDLE state");

    // Back up, then drill into u_b -> val must be 0x55 from tb.dut.u_b.val.
    check(window.navigateUp(), "navigateUp from u_a failed");
    check(window.openSubdiagram(QStringLiteral("b_b"), false), "drill into u_b failed");
    QApplication::processEvents();
    BlockItem* valPinB = scene->findBlockItem(QStringLiteral("p_val"));
    check(valPinB != nullptr && valPinB->liveValue() == QStringLiteral("0x55"),
          "u_b.val should read 0x55, got: " + (valPinB ? valPinB->liveValue().toStdString() : "<null>"));
    check(valPinB->liveSource().contains(QStringLiteral("u_b.val")),
          "u_b.val liveSource should name u_b.val");
    auto* fsmB = window.openFsmEditor(QStringLiteral("b_fsm"));
    check(fsmB && fsmB->fsmScene()->findStateItem(QStringLiteral("st_active"))->isSimActive(),
          "the identically named FSM in u_b should highlight its own ACTIVE state");
    bool scopedFsmWire = false;
    for (auto* wire : fsmB->threeBlockScene()->wireItems()) {
        if (wire->wire().signalName == "state" &&
            wire->liveSource().contains(QStringLiteral("u_b.u_fsm.state"))) {
            scopedFsmWire = true;
        }
    }
    check(scopedFsmWire, "the 3-Block HDL state wire should use the same instance scope");
    window.goToCycle(1);
    for (auto* state : fsmB->fsmScene()->stateItems()) {
        check(!state->isSimActive(), "an unknown state must not pick up another instance's value");
    }
    check(window.navigateUp(), "navigateUp from u_b failed");

    // Create Blank subdiagram for b_gen -> should seed pin 'x' from parent wire.
    check(window.createBlankSubdiagram(QStringLiteral("b_gen")), "createBlankSubdiagram failed");
    QApplication::processEvents();
    check(window.hierarchyDepth() == 1 && window.currentTopModule() == QStringLiteral("sub_pipe"),
          "blank subdiagram should enter sub_pipe at depth 1");
    check(scene->findBlockItem(QStringLiteral("pin_in_x")) != nullptr,
          "blank subdiagram should seed parent-connected input pin x");
    // Clear modified flag so navigateToHierarchyDepth(0) won't pop a save prompt.
    window.setWindowModified(false);
    check(window.navigateToHierarchyDepth(0), "navigateToHierarchyDepth(0) failed");

    // Generate subdiagram from RTL for b_gen -> runs slang on background thread.
    window.generateSubdiagramFromRtl(QStringLiteral("b_gen"));
    QElapsedTimer timer;
    timer.start();
    while (window.hierarchyDepth() == 0 && timer.elapsed() < 15000) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    check(window.hierarchyDepth() == 1 && window.currentTopModule() == QStringLiteral("sub_pipe"),
          "generateSubdiagramFromRtl should drill into generated sub_pipe diagram");
    bool foundInc = false;
    for (BlockItem* b : scene->blockItems()) {
        if (!b->isPin() && b->block().instanceName == "u_inc" &&
            b->block().moduleName == "stage_inc") {
            foundInc = true;
        }
    }
    check(foundInc, "RTL-generated sub_pipe subdiagram should contain u_inc (stage_inc)");
    window.setWindowModified(false);
    check(window.navigateUp(), "navigateUp from generated sub_pipe failed");

    pass("Nested module drill-down, breadcrumbs, scoped VCD replay, blank seeding, and RTL generation");
}

// -----------------------------------------------------------------------------
// Test 11: FSM editor workflow & cross-surface UX regressions
// -----------------------------------------------------------------------------
void testFsmEditorWorkflow()
{
    circus::ui::MainWindow window;
    window.resize(1360, 820);
    window.show();
    QApplication::processEvents();

    auto* addFsmAct = window.findChild<QAction*>(QStringLiteral("addFsmAction"));
    auto* centralTabs = window.findChild<QTabWidget*>(QStringLiteral("centralTabs"));
    auto* mainScene = window.findChild<DiagramScene*>();
    auto* inspectorDock = window.findChild<QDockWidget*>(QStringLiteral("inspectorDock"));
    auto* toggleInspAct = window.findChild<QAction*>(QStringLiteral("toggleInspectorAction"));
    auto* closeTabAct = window.findChild<QAction*>(QStringLiteral("closeTabAction"));
    auto* mainUndoAct = window.findChild<QAction*>(QStringLiteral("undoAction"));
    check(addFsmAct && centralTabs && mainScene && inspectorDock && toggleInspAct &&
              closeTabAct && mainUndoAct,
          "MainWindow missing FSM actions/widgets");

    // 1. Add an FSM block, rename it (to seed Block undo history), and open via Enter.
    addFsmAct->trigger();
    circus::ui::BlockItem* fsmBlk = mainScene->blockItems().first();
    check(fsmBlk->block().fsm.has_value(), "new FSM block should carry a default FsmSpec");
    circus::DiagramBlock renamed = fsmBlk->block();
    renamed.instanceName = "u_ctrl_v2";
    mainScene->updateBlock(renamed);
    fsmBlk = mainScene->findBlockItem(QString::fromStdString(renamed.id));
    mainScene->clearSelection();
    fsmBlk->setSelected(true);

    QKeyEvent enterOnBlock(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(mainScene, &enterOnBlock);
    QApplication::processEvents();
    auto* editor = qobject_cast<circus::ui::FsmEditorWidget*>(centralTabs->currentWidget());
    check(editor != nullptr && centralTabs->count() == 2,
          "pressing Enter on a selected FSM block should open its FSM tab");
    check(!editor->isSidePanelVisible() && inspectorDock->isHidden() && !addFsmAct->isEnabled(),
          "FSM tab should hide side panels and disable Block-only actions");

    auto* fsmScene = editor->fsmScene();
    QApplication::processEvents(); // The fit runs one event-loop pass after opening.
    DiagramView* stateView = nullptr;
    for (auto* view : editor->findChildren<DiagramView*>()) {
        if (view->scene() == fsmScene) {
            stateView = view;
            break;
        }
    }
    check(stateView && stateView->visibleSceneRect().contains(fsmScene->itemsBoundingRect()) &&
              stateView->zoomFactor() > 0.3,
          "a newly opened FSM tab should show the whole state diagram at a readable size");

    auto sendSceneMouse = [&](QEvent::Type type, const QPointF& pos, Qt::MouseButton btn, Qt::MouseButtons btns) {
        QGraphicsSceneMouseEvent ev(type);
        ev.setScenePos(pos);
        ev.setLastScenePos(pos);
        ev.setButton(btn);
        ev.setButtons(btns);
        QApplication::sendEvent(fsmScene, &ev);
        QApplication::processEvents();
    };

    // 2. Add state + drag-click transition from state rim -> inline condition commit.
    auto* stNew = fsmScene->addNewState(QPointF(280.0, 120.0));
    const QString newStateName = QString::fromStdString(stNew->state().name);
    auto* st0 = fsmScene->stateItems()[0];
    const QPointF st0Orig = st0->pos();
    const QPointF rimStart = st0->pos() + QPointF(st0->effectiveRadius() - 2.0, 0.0);
    sendSceneMouse(QEvent::GraphicsSceneMousePress, rimStart, Qt::LeftButton, Qt::LeftButton);
    sendSceneMouse(QEvent::GraphicsSceneMouseMove, (st0->pos() + stNew->pos()) * 0.5, Qt::NoButton, Qt::LeftButton);
    sendSceneMouse(QEvent::GraphicsSceneMouseRelease, stNew->pos(), Qt::LeftButton, Qt::NoButton);
    check(QLineF(st0->pos(), st0Orig).length() < 0.5, "rim drag should not move source state");

    auto* inlineEdit = editor->findChild<QLineEdit*>(QStringLiteral("fsmInlineConditionEdit"));
    check(inlineEdit != nullptr && inlineEdit->isVisible(),
          "drag-creating a transition should open the inline condition editor");
    inlineEdit->setText(QStringLiteral("go && ~busy"));
    inlineEdit->setModified(true);
    QKeyEvent enterCond(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(inlineEdit, &enterCond);
    QApplication::processEvents();

    auto* createdTr = fsmScene->transitionItems().last();
    check(createdTr->transition().condition == "go && ~busy", "Enter should commit inline condition");

    // Clicking the arrow line (outside pill) selects cleanly so Delete removes the transition.
    const QPointF arrowPt = st0->pos() + (stNew->pos() - st0->pos()) * 0.25;
    sendSceneMouse(QEvent::GraphicsSceneMousePress, arrowPt, Qt::LeftButton, Qt::LeftButton);
    sendSceneMouse(QEvent::GraphicsSceneMouseRelease, arrowPt, Qt::LeftButton, Qt::NoButton);
    check(editor->findChild<QLineEdit*>(QStringLiteral("fsmInlineConditionEdit")) == nullptr,
          "clicking arrow line should select without opening inline editor");
    const int trBeforeDel = fsmScene->transitionItems().size();
    QKeyEvent delTr(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(fsmScene, &delTr);
    check(fsmScene->transitionItems().size() == trBeforeDel - 1, "Delete should remove selected transition");
    check(fsmScene->undo(), "FSM undo should restore deleted transition");

    // Live SV preview, VCD highlight, and read-only 3-Block HDL tab.
    check(editor->generatedSystemVerilog().contains(newStateName),
          "live SV preview should reflect new state");
    fsmScene->setSimulationState(QStringLiteral("ACTIVE"), QStringLiteral("IDLE"));
    check(fsmScene->findStateItem(QStringLiteral("st_active"))->isSimActive(),
          "setSimulationState should highlight active state");
    auto* tbScene = editor->threeBlockScene();
    check(tbScene->isReadOnly() && tbScene->blockItems().size() >= 3, "3-Block HDL should be read-only");
    tbScene->blockItems().first()->setSelected(true);
    const int tbBefore = tbScene->blockItems().size();
    QApplication::sendEvent(tbScene, &delTr);
    check(tbScene->blockItems().size() == tbBefore, "Delete on read-only 3-Block HDL must be a no-op");

    // 3. ShortcutOverride protects tables; Outputs Matrix & Inspector table Delete + Ctrl+Z work.
    auto* matrix = editor->findChild<QTableWidget*>(QStringLiteral("fsmOutputsMatrix"));
    matrix->item(3, 0)->setText(QStringLiteral("1'b1"));
    matrix->setFocus();
    QKeyEvent overrideO(QEvent::ShortcutOverride, Qt::Key_O, Qt::NoModifier, QStringLiteral("o"));
    overrideO.ignore();
    QApplication::sendEvent(matrix, &overrideO);
    check(overrideO.isAccepted(), "ShortcutOverride should let focused tables receive plain letters");

    matrix->setCurrentCell(3, 0);
    QKeyEvent delKey(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(matrix, &delKey);
    QApplication::processEvents();
    check(matrix->item(3, 0)->text().isEmpty(), "Delete in Outputs Matrix should clear override cell");
    editor->undo();
    QApplication::processEvents();
    check(matrix->item(3, 0)->text() == QStringLiteral("1'b1"), "Undo should restore cleared matrix cell");

    toggleInspAct->trigger();
    QApplication::processEvents();
    check(editor->isSidePanelVisible() && inspectorDock->isHidden(),
          "View > Inspector on FSM tab should toggle FSM side panel");
    fsmScene->clearSelection();
    QApplication::processEvents();
    auto* inputsTable = editor->findChild<QTableWidget*>(QStringLiteral("fsmInputsTable"));
    const int inputsBefore = inputsTable->rowCount();
    inputsTable->setFocus();
    inputsTable->setCurrentCell(0, 0);
    QApplication::sendEvent(inputsTable, &delKey);
    QApplication::processEvents();
    check(inputsTable->rowCount() == inputsBefore - 1, "Delete should remove selected FSM input row");
    QKeyEvent undoKey(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
    QApplication::sendEvent(inputsTable, &undoKey);
    QApplication::processEvents();
    check(inputsTable->rowCount() == inputsBefore, "Ctrl+Z in table should restore deleted FSM input row");

    // 4. Returning to Block Diagram preserves live FSM edits across Block undo; deleting closes tab.
    centralTabs->setCurrentIndex(0);
    QApplication::processEvents();
    check(!inspectorDock->isHidden() && addFsmAct->isEnabled(),
          "returning to Block Diagram should restore dock and Block actions");
    mainUndoAct->trigger();
    QApplication::processEvents();
    fsmBlk = mainScene->findBlockItem(QString::fromStdString(renamed.id));
    check(fsmBlk && fsmBlk->block().fsm && fsmBlk->block().fsm->states.size() == 3,
          "Block Diagram undo must preserve live FSM spec edits");

    mainScene->selectElement(fsmBlk->id());
    mainScene->deleteSelection();
    check(centralTabs->count() == 1,
          "deleting an FSM block on the main canvas should close its orphaned FSM tab");

    pass("FSM Editor UI: drag-connect, inline edit, read-only 3-Block, table Delete/Ctrl+Z, Block undo preservation");
}

void testFsmSaveAndValidation()
{
    QTemporaryDir tmp;
    check(tmp.isValid(), "could not create an FSM persistence fixture");
    const QString path = tmp.filePath(QStringLiteral("controller.circus.json"));
    circus::Diagram diagram;
    circus::DiagramBlock block;
    block.id = "b_fsm";
    block.instanceName = "u_fsm";
    block.moduleName = "controller";
    block.fsm = circus::makeDefaultFsmSpec();
    block.fsm->states.front().x = 123.0;
    block.fsm->states.front().color = "#263c59";
    block.fsm->states.front().radius = 124.5;
    block.fsm->transitions.front().mealyOutputs.push_back({"busy", "1'b1", "done"});
    circus::FsmTransition invalid;
    invalid.id = "dangling_edge";
    invalid.fromStateId = "st_idle";
    invalid.toStateId = "st_1";
    block.fsm->transitions.push_back(invalid);
    diagram.blocks.push_back(block);
    check(circus::saveDiagramToFile(diagram, path.toStdString()), "could not write FSM diagram");

    circus::ui::MainWindow window;
    window.show();
    check(window.openPath(path), "could not open FSM persistence fixture");
    auto* editor = window.openFsmEditor(QStringLiteral("b_fsm"));
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("centralTabs"));
    auto* save = window.findChild<QAction*>(QStringLiteral("saveDiagramAction"));
    check(editor && tabs && save, "FSM persistence widgets should exist");
    QApplication::processEvents();
    check(tabs->tabText(1).contains(QStringLiteral("[FSM !]")),
          "an invalid FSM should show a validation badge when first opened");

    auto* scene = editor->fsmScene();
    auto* state = scene->findStateItem(QStringLiteral("st_idle"));
    check(state && state->pos().x() == 123.0, "opening an FSM should preserve off-grid coordinates");
    state->setSelected(true);
    auto* stateOutputs = editor->findChild<QTableWidget*>(QStringLiteral("fsmStateOutputsTable"));
    check(stateOutputs && stateOutputs->item(0, 1), "state outputs must be editable");
    stateOutputs->cellChanged(0, 1);
    check(state->state().color == "#263c59" && state->state().radius == 124.5,
          "Inspector edits must retain custom colors and nonstandard radii");
    QKeyEvent rename(QEvent::KeyPress, Qt::Key_F2, Qt::NoModifier);
    QApplication::sendEvent(scene, &rename);
    auto* edit = editor->findChild<QLineEdit*>(QStringLiteral("fsmInlineStateNameEdit"));
    check(edit && edit->isVisible(), "F2 should open the inline state name editor");
    edit->setText(QStringLiteral("WAITING"));
    edit->setModified(true);
    save->trigger();

    circus::Diagram persisted;
    check(circus::loadDiagramFromFile(path.toStdString(), persisted), "could not read saved FSM diagram");
    check(!window.isWindowModified() && persisted.blocks.size() == 1 && persisted.blocks.front().fsm,
          "successful save should persist one FSM and clear the modified flag");
    const auto& spec = *persisted.blocks.front().fsm;
    check(spec.states.front().name == "WAITING" && spec.states.front().x == 123.0 &&
              spec.findTransition("dangling_edge") != nullptr,
          "Save should commit the inline state name and round-trip untouched FSM data");
    scene->clearSelection();
    auto* edge = scene->findTransitionItem(QStringLiteral("tr_1"));
    check(edge != nullptr, "default FSM should have an editable transition");
    edge->setSelected(true);
    auto* outputs = editor->findChild<QTableWidget*>(QStringLiteral("fsmTransMealyTable"));
    check(outputs && outputs->item(0, 2) && outputs->item(0, 2)->text() == "done",
          "transition output conditions should appear in the Inspector");
    outputs->cellChanged(0, 1);
    check(edge->transition().mealyOutputs.front().condition == "done",
          "a no-op transition edit must retain the output guard");
    auto* added = scene->addNewState(QPointF(480.0, 120.0));
    check(added->id() != QStringLiteral("st_1"), "a new state must not bind a broken transition");
    auto* remove = editor->findChild<QPushButton*>(QStringLiteral("removeBrokenTransition"));
    check(remove && !remove->isHidden(), "a broken transition should be removable from validation");
    remove->click();
    check(!scene->findTransitionItem(QStringLiteral("dangling_edge")) &&
              scene->findStateItem(QStringLiteral("st_idle")) && remove->isHidden(),
          "removing a broken edge should leave its surviving state intact");
    check(scene->undo() && scene->findTransitionItem(QStringLiteral("dangling_edge")),
          "removal of a broken transition should be undoable");
    pass("FSM save commits inline edits and preserves loaded coordinates and validation errors");
}

// -----------------------------------------------------------------------------
// Test 12: Wires route cleanly around intermediate module blocks
// -----------------------------------------------------------------------------
void testWireObstacleAvoidance()
{
    circus::Diagram diag;
    diag.topModule = "route_test";
    diag.blocks = {
        {"b_src", circus::BlockKind::Module, "src_mod", "u_src", 1, "", "", 0.0, 200.0, 180.0, 90.0, {},
         circus::BlockShape::Rectangle, "", "", std::nullopt},
        {"b_mid", circus::BlockKind::Module, "mid_mod", "u_mid", 1, "", "", 360.0, 200.0, 180.0, 90.0, {},
         circus::BlockShape::Alu, "", "", std::nullopt},
        {"b_dst", circus::BlockKind::Module, "dst_mod", "u_dst", 1, "", "", 720.0, 200.0, 180.0, 90.0, {},
         circus::BlockShape::Mux, "", "", std::nullopt},
    };
    circus::DiagramWire w;
    w.id = "w_bypass";
    w.sourceBlockId = "b_src";
    w.targetBlockId = "b_dst";
    w.sourcePort = "en";
    w.targetPort = "en";
    w.signalName = "en";
    w.width = 1;
    w.pinned = true;
    diag.wires = {w};

    DiagramScene scene;
    scene.loadDiagram(diag);

    auto* midBlk = scene.findBlockItem(QStringLiteral("b_mid"));
    auto* wireItem = scene.findWireItem(QStringLiteral("w_bypass"));
    check(midBlk != nullptr && wireItem != nullptr && !wireItem->path().isEmpty(),
          "test scene should have obstacle block and routed wire");

    const QRectF midRect = midBlk->sceneBoundingRect();
    for (int i = 0; i <= 100; ++i) {
        check(!midRect.contains(wireItem->path().pointAtPercent(static_cast<double>(i) / 100.0)),
              "wire path must route around intermediate module instead of passing through it");
    }

    pass("Wire obstacle avoidance around intermediate modules");
}

void testAppIcon()
{
    const QIcon icon = circus::ui::appIcon();
    check(!icon.isNull(), "appIcon() should not be null");
    for (const int sz : {16, 32, 64, 128}) {
        const QImage img = icon.pixmap(sz, sz).toImage();
        check(img.width() == sz && img.height() == sz,
              "appIcon() pixmap should match requested size");
        bool hasVisiblePixel = false;
        for (int y = 0; y < img.height() && !hasVisiblePixel; ++y) {
            for (int x = 0; x < img.width(); ++x) {
                if (qAlpha(img.pixel(x, y)) > 0) {
                    hasVisiblePixel = true;
                    break;
                }
            }
        }
        check(hasVisiblePixel, "appIcon() pixmap should contain visible pixels");
    }
    pass("Application icon renders at standard desktop sizes");
}

// The mistake this guards against: without slang, the Problems list said that
// slang could not elaborate the RTL, as if the user's code were at fault.
void testMissingSlang()
{
    circus::ui::MainWindow window;
    check(window.openPath(QStringLiteral(CIRCUS_REPO_ROOT "/examples/pwm-controller")),
          "failed to open examples/pwm-controller");
    QAction* checkAction = nullptr;
    for (QAction* action : window.findChildren<QAction*>()) {
        if (action->text() == QStringLiteral("&Check Mismatches")) {
            checkAction = action;
        }
    }
    auto* problems = window.findChild<QDockWidget*>(QStringLiteral("problemsDock"))->findChild<QListWidget*>();
    check(checkAction != nullptr && problems != nullptr, "the check action and Problems list must exist");

    const QByteArray path = qgetenv("PATH");
    qputenv("PATH", "/circus-no-such-folder");
    checkAction->trigger();
    const auto reported = [problems]() {
        return problems->count() == 1 && problems->item(0)->text().contains(QStringLiteral("slang is not installed"));
    };
    QElapsedTimer timer;
    timer.start();
    while (!reported() && timer.elapsed() < 15000) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    qputenv("PATH", path);
    check(reported(), "the Problems list must say that slang is not installed");

    pass("A missing slang is reported as missing");
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);

    // Keep QSettings (the remembered editor) out of the user's real config.
    QTemporaryDir settingsDir;
    check(settingsDir.isValid(), "could not create a temporary settings folder");
    QApplication::setApplicationName(QStringLiteral("CircusUiTests"));
    QApplication::setOrganizationName(QStringLiteral("CircusUiTests"));
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settingsDir.path());

    // The same theme as the application: it sets fonts and paddings, which
    // decide how wide the toolbar is.
    circus::ui::applyCircusDarkTheme(app);

    // The fixture must reach past x = 5000, where the canvas used to end.
    const circus::Diagram fixture = wideDiagram();
    double fixtureRight = 0.0;
    for (const circus::DiagramBlock& block : fixture.blocks) {
        fixtureRight = std::max(fixtureRight, block.x + block.w);
    }
    check(fixtureRight > 5000.0, "the wide fixture should reach past x = 5000");
    testCanvas(fixture, "wide fixture");

    // Extra diagrams named on the command line.
    for (int i = 1; i < argc; ++i) {
        circus::Diagram diagram;
        std::string error;
        check(circus::loadDiagramFromFile(argv[i], diagram, &error),
              std::string("cannot load ") + argv[i] + ": " + error);
        testCanvas(diagram, argv[i]);
    }

    testEditorPickerAlwaysVisible();
    // Large text takes the toolbar past 1280 pixels unless it adapts.
    circus::ui::applyCircusTheme(app, circus::ui::ThemeMode::Dark, circus::ui::UiScale::Large);
    testEditorPickerAlwaysVisible();
    circus::ui::applyCircusDarkTheme(app);
    testSimulationToolbar();
    testOpenTestbenchMenu();
    testUndoRedo();
    testViewSettings();
    testSvgShapeLoader();
    testGroupingTunnelsAndPinning();
    testSinglePortOutputFanOut();
    testNestedModuleDrillDown();
    testFsmEditorWorkflow();
    testFsmSaveAndValidation();
    testWireObstacleAvoidance();
    testAppIcon();
    testMissingSlang();

    std::cout << "\nAll " << gTestsPassed << " UI tests passed.\n";
    return 0;
}
