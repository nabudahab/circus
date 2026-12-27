#pragma once

// Core headers use `signals` as a member name, so turn off Qt's legacy
// lowercase keyword macros before any Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

// =============================================================================
// SvgShapeLoader.hpp - Built-in EDA block silhouettes & custom .svg loader
// =============================================================================
// Builds crisp vector QPainterPath outlines for Module blocks:
//   - Rectangle : standard rounded module card
//   - Alu       : classic V-notched ALU trapezoid
//   - Mux       : tapered trapezoid multiplexer
//   - Control   : chamfered octagonal control/decoder block
//   - RegFile   : rounded register bank card
//   - FlipFlop  : register/flip-flop box (clock triangle drawn on bottom edge)
//   - CustomSvg : vector silhouette parsed from a user-supplied .svg file
//                 (supports <path>, <polygon>, <polyline>, <rect>, <circle>,
//                 <ellipse> without requiring the optional Qt6Svg module)
// =============================================================================

#include "core/Types.hpp"

#include <QPainterPath>
#include <QRectF>
#include <QString>

namespace circus::ui {

// Builds the vector silhouette for `shape` fitted to `rect`.
// When `shape == BlockShape::CustomSvg`, loads and caches the `.svg` file at
// `customSvgPath` (falling back to a rounded rectangle if the file is missing
// or unreadable).
QPainterPath buildBlockShapePath(circus::BlockShape shape,
                                 const QRectF& rect,
                                 const QString& customSvgPath = QString(),
                                 double cornerRadius = 8.0);

// Parses a `.svg` file into a normalized unit-space QPainterPath (cached by
// absolute path while watched). Returns an empty path on error and writes a
// short reason to `errorOut` if provided.
QPainterPath loadSvgVectorPath(const QString& filePath, QString* errorOut = nullptr);

// Computes the exact X coordinate on the left or right boundary of `shape` at
// vertical position `y` inside `rect` so port dots sit cleanly on slanted or
// notched silhouettes (such as ALU and Mux).
double shapeEdgeX(circus::BlockShape shape, const QRectF& rect, double y, bool rightEdge);

} // namespace circus::ui
