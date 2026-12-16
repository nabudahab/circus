#pragma once

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

// =============================================================================
// FsmScene.hpp - Interactive QGraphicsScene for FSM state transition diagrams
// =============================================================================
// Renders an editable state transition diagram:
//   - FsmStateItem: circular state nodes with double-ring reset indicator,
//     optional color tint, optional inline Moore/Mealy output lines, and live
//     simulation active-state glow.
//   - FsmTransitionItem: curved/self-loop directed arrows with arrowheads and
//     rounded condition pills (plus priority badges when multiple edges leave
//     a state).
// =============================================================================

#include "core/Types.hpp"

#include <QGraphicsObject>
#include <QGraphicsScene>
#include <QList>
#include <QPainterPath>
#include <QString>

#include <vector>

class QGraphicsPathItem;
class QGraphicsPolygonItem;

namespace circus::ui {

class FsmScene;
class FsmTransitionItem;

// -----------------------------------------------------------------------------
// FsmStateItem - One circular state node
// -----------------------------------------------------------------------------
class FsmStateItem : public QGraphicsObject {
    Q_OBJECT

public:
    explicit FsmStateItem(const circus::FsmState& state, QGraphicsItem* parent = nullptr);

    const circus::FsmState& state() const { return state_; }
    QString id() const { return QString::fromStdString(state_.id); }
    void setState(const circus::FsmState& state);

    bool isResetState() const { return isReset_; }
    void setResetState(bool isReset);

    bool showOutputs() const { return showOutputs_; }
    void setShowOutputs(bool show);

    bool isSimActive() const { return simActive_; }
    void setSimActive(bool active);

    bool isDropTarget() const { return dropTarget_; }
    void setDropTarget(bool target);

    double effectiveRadius() const;
    // Returns true when `itemLocalPos` lies on the outer connector rim used to
    // drag-click a new transition directly from the circle border.
    bool isOnConnectorRim(const QPointF& itemLocalPos) const;

    void addTransition(FsmTransitionItem* tr);
    void removeTransition(FsmTransitionItem* tr);
    const QList<FsmTransitionItem*>& transitions() const { return transitions_; }

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverMoveEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;

private:
    QStringList formattedOutputLines() const;

    circus::FsmState          state_;
    bool                      isReset_ = false;
    bool                      showOutputs_ = true;
    bool                      simActive_ = false;
    bool                      dropTarget_ = false;
    bool                      hovered_ = false;
    bool                      rimHovered_ = false;
    double                    rimAngle_ = 0.0;
    QList<FsmTransitionItem*> transitions_;
};

// -----------------------------------------------------------------------------
// FsmTransitionItem - One directed edge (straight, curved, or self-loop)
// -----------------------------------------------------------------------------
class FsmTransitionItem : public QGraphicsObject {
    Q_OBJECT

public:
    FsmTransitionItem(const circus::FsmTransition& transition,
                      FsmStateItem* fromState,
                      FsmStateItem* toState,
                      QGraphicsItem* parent = nullptr);

    const circus::FsmTransition& transition() const { return transition_; }
    QString id() const { return QString::fromStdString(transition_.id); }
    FsmStateItem* fromState() const { return from_; }
    FsmStateItem* toState() const { return to_; }

    void setTransition(const circus::FsmTransition& transition);
    void setCurveBias(double bias);
    void setPriorityBadge(int displayRank, int siblingCount);
    void setSimActive(bool active);

    void rebuildGeometry();

    QPointF labelPos() const { return labelPos_; }
    QRectF pillRect() const { return pillRect_; }
    int siblingCount() const { return siblingCount_; }

    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    QString labelText() const;

    circus::FsmTransition transition_;
    FsmStateItem*         from_ = nullptr;
    FsmStateItem*         to_ = nullptr;
    double                curveBias_ = 0.0;
    int                   displayRank_ = 0;
    int                   siblingCount_ = 1;
    bool                  simActive_ = false;
    bool                  hovered_ = false;

    QPainterPath          curvePath_;
    QPainterPath          hitPath_;
    QPolygonF             arrowHead_;
    QPointF               labelPos_;
    QRectF                pillRect_;
    QRectF                cachedBounds_;
};

// -----------------------------------------------------------------------------
// FsmScene - Canvas scene owning states, transitions, and undo/redo history
// -----------------------------------------------------------------------------
class FsmScene : public QGraphicsScene {
    Q_OBJECT

public:
    explicit FsmScene(QObject* parent = nullptr);
    ~FsmScene() override;

    void loadSpec(const circus::FsmSpec& spec);
    circus::FsmSpec spec() const;

    FsmStateItem* findStateItem(const QString& id) const;
    FsmTransitionItem* findTransitionItem(const QString& id) const;
    const QList<FsmStateItem*>& stateItems() const { return states_; }
    const QList<FsmTransitionItem*>& transitionItems() const { return transitions_; }

    // Editing operations (all push onto undo stack and emit specModified).
    FsmStateItem* addNewState(const QPointF& scenePos);
    FsmTransitionItem* addTransition(FsmStateItem* from, FsmStateItem* to);
    void updateState(const circus::FsmState& state);
    void updateTransition(const circus::FsmTransition& transition);
    void setResetStateId(const QString& stateId);
    void setShowOutputsOnStates(bool show);
    void setMetaSettings(const circus::FsmSpec& metaOnly);
    void replaceSpec(const circus::FsmSpec& newSpec);
    void deleteSelection();
    void autoLayout();

    // Transition drawing mode (click source -> click target).
    void setTransitionMode(bool enabled);
    bool transitionMode() const { return transitionMode_; }

    // Undo / Redo
    bool canUndo() const { return !undoStack_.empty(); }
    bool canRedo() const { return !redoStack_.empty(); }
    bool undo();
    bool redo();

    // Simulation state highlighting (empty stateName clears highlight).
    void setSimulationState(const QString& activeStateName,
                            const QString& previousStateName = QString());

    void refreshTransitionCurves();

    static constexpr double kCanvasMargin = 2000.0;

Q_SIGNALS:
    void specModified();
    void undoRedoChanged();
    void transitionModeChanged(bool enabled);
    void statusMessage(const QString& message);
    void stateDoubleClicked(const QString& stateId);
    void canvasDoubleClicked(const QPointF& scenePos);
    void transitionClicked(const QString& transitionId);
    void transitionCreated(const QString& transitionId);
    void stateContextMenuRequested(const QString& stateId, const QPoint& screenPos);
    void transitionContextMenuRequested(const QString& transitionId, const QPoint& screenPos);
    void canvasContextMenuRequested(const QPointF& scenePos, const QPoint& screenPos);

protected:
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    FsmStateItem* addStateItem(const circus::FsmState& st);
    FsmTransitionItem* addTransitionItem(const circus::FsmTransition& tr);
    FsmStateItem* stateAt(const QPointF& scenePos) const;
    FsmTransitionItem* transitionAt(const QPointF& scenePos) const;
    void startTransitionPreview(FsmStateItem* from, const QPointF& cursorScenePos);
    void updateTransitionPreview(const QPointF& cursorScenePos);
    void cancelPendingTransition();
    void setDropTargetState(FsmStateItem* target);
    std::string uniqueId(const std::string& prefix) const;
    std::string uniqueStateName(const std::string& base) const;
    void pushUndoSnapshot();
    void restoreSnapshot(const circus::FsmSpec& snapshot);
    void markModified();
    void refreshSceneRect();
    void applyResetMarkers();

    static constexpr size_t kMaxUndoDepth = 100;

    circus::FsmSpec            meta_; // Non-graph fields: encoding, reset, ports, flags
    QList<FsmStateItem*>       states_;
    QList<FsmTransitionItem*>  transitions_;

    bool                       transitionMode_ = false;
    FsmStateItem*              pendingFrom_ = nullptr;
    bool                       dragTransitionActive_ = false; // Drag-to-connect (rim, Shift+drag, or mode)
    bool                       dragTransitionMoved_ = false;
    bool                       dragTransitionLeftSource_ = false;
    QPointF                    dragTransitionPressPos_;
    QGraphicsPathItem*         previewPath_ = nullptr;
    QGraphicsPolygonItem*      previewArrow_ = nullptr;
    FsmStateItem*              dropTargetState_ = nullptr;
    bool                       loading_ = false;
    bool                       restoringHistory_ = false;

    bool                       dragInProgress_ = false;
    FsmStateItem*              draggedState_ = nullptr;
    QPointF                    dragStartPos_;
    circus::FsmSpec            dragStartSnapshot_;

    FsmTransitionItem*         clickedTransition_ = nullptr;
    bool                       draggingTransitionCurve_ = false;
    QPointF                    transPressPos_;
    QPointF                    transOrigCtrl_;
    circus::FsmSpec            transDragSnapshot_;

    std::vector<circus::FsmSpec> undoStack_;
    std::vector<circus::FsmSpec> redoStack_;

    QString                    activeSimState_;
    QString                    prevSimState_;
};

} // namespace circus::ui
