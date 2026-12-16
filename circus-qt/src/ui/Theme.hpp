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
// Theme.hpp - The Circus dark theme: application palette, stylesheet, and the
//             shared colors the diagram canvas paints with.
// =============================================================================
// Two kinds of styling live here:
//
//   1. Widget styling (menus, docks, buttons, inputs). Applied once at startup
//      by applyCircusDarkTheme(), which sets the Fusion style, a dark QPalette
//      and a QSS stylesheet on the QApplication.
//
//   2. Canvas colors (blocks, wires, value pills, grid). QGraphicsItems paint
//      themselves with QPainter and never read QSS, so their colors are plain
//      functions in the `circus::ui::colors` namespace below. Change a color
//      here and every block and wire picks it up on the next repaint.
// =============================================================================

#include <QColor>
#include <QFont>

class QApplication;

namespace circus::ui {

// Applies the Fusion style, the dark palette and the stylesheet to `app`.
// Call once in main(), after constructing QApplication and before creating
// any window.
void applyCircusDarkTheme(QApplication& app);

// Returns the system monospace font at `pointSize`. Used for every waveform
// value, bit range and signal name so digits line up.
QFont monospaceFont(qreal pointSize = 9.0);

// -----------------------------------------------------------------------------
// Canvas colors. Each function returns one color; the comment says where it
// shows up. Values are written as QColor(red, green, blue[, alpha]) with the
// hex equivalent in the comment.
// -----------------------------------------------------------------------------
namespace colors {

// --- Canvas background and grid ---------------------------------------------
inline QColor canvas()        { return QColor(17, 21, 28); }       // #11151c deep slate canvas
inline QColor gridDot()       { return QColor(42, 50, 63); }       // #2a323f minor grid dots
inline QColor gridMajor()     { return QColor(30, 37, 48); }       // #1e2530 major grid lines

// --- Blocks (module cards and pins) -----------------------------------------
inline QColor cardFill()      { return QColor(28, 34, 45); }       // #1c222d module body
inline QColor cardBorder()    { return QColor(52, 62, 78); }       // #343e4e module outline
inline QColor cardHover()     { return QColor(84, 100, 124); }     // #54647c outline under mouse
inline QColor moduleHeader()  { return QColor(36, 64, 99); }       // #244063 module title strip
inline QColor inputPinFill()  { return QColor(24, 56, 52); }       // #183834 input pin body
inline QColor inputPinEdge()  { return QColor(52, 160, 140); }     // #34a08c input pin outline
inline QColor outputPinFill() { return QColor(58, 44, 24); }       // #3a2c18 output pin body
inline QColor outputPinEdge() { return QColor(214, 150, 64); }     // #d69640 output pin outline
inline QColor portDot()       { return QColor(120, 170, 220); }    // #78aadc port connection dots

// --- Text on the canvas ------------------------------------------------------
inline QColor textPrimary()   { return QColor(226, 232, 240); }    // #e2e8f0 titles and names
inline QColor textMuted()     { return QColor(140, 152, 170); }    // #8c98aa subtitles, port names
inline QColor textDim()       { return QColor(92, 104, 122); }     // #5c687a descriptions, missing data

// --- Highlights ----------------------------------------------------------------
inline QColor accent()        { return QColor(56, 189, 248); }     // #38bdf8 selection glow, source link
inline QColor accentSoft()    { return QColor(56, 189, 248, 60); } // #38bdf8 @ 24% selection halo
inline QColor error()         { return QColor(248, 92, 92); }      // #f85c5c mismatch findings
inline QColor errorSoft()     { return QColor(248, 92, 92, 55); }  // #f85c5c @ 22% mismatch halo

// --- Wires -------------------------------------------------------------------
inline QColor signalWire()    { return QColor(125, 139, 161); }    // #7d8ba1 plain signal wire
inline QColor interfaceWire() { return QColor(167, 139, 250); }    // #a78bfa interface bundle
inline QColor interfaceCore() { return QColor(46, 36, 82); }       // #2e2452 dark core of a bundle

// --- Value pills (wire labels and pin values) ---------------------------------
inline QColor pillFill()      { return QColor(14, 18, 24, 235); }  // #0e1218 label background
inline QColor pillBorder()    { return QColor(58, 68, 84); }       // #3a4454 label outline
inline QColor valueLive()     { return QColor(74, 222, 128); }     // #4ade80 known simulation value
inline QColor valueUnknown()  { return QColor(251, 191, 36); }     // #fbbf24 value containing x or z

} // namespace colors
} // namespace circus::ui
