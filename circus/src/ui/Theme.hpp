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
// Theme.hpp - Circus Dark & Light themes, UI scale, and canvas colors.
// =============================================================================
// Two kinds of styling live here:
//
//   1. Widget styling (menus, docks, buttons, inputs). Applied at startup or
//      on live theme/scale changes by applyCircusTheme(), which sets the Fusion
//      style, a Dark or Light QPalette, a scaled application font, and a QSS
//      stylesheet on QApplication.
//
//   2. Canvas colors (blocks, wires, value pills, grid). QGraphicsItems paint
//      themselves with QPainter and never read QSS, so their colors are plain
//      functions in `circus::ui::colors` that follow `currentThemeMode()`.
// =============================================================================

#include <QColor>
#include <QFont>
#include <QIcon>
#include <QString>

class QApplication;

namespace circus::ui {

enum class ThemeMode {
    Dark,
    Light
};

enum class UiScale {
    Small,      // 90%
    Normal,     // 100%
    Large,      // 115%
    ExtraLarge  // 130%
};

// Serialization helpers for QSettings persistence.
QString   themeModeToString(ThemeMode mode);
ThemeMode themeModeFromString(const QString& text);
QString   uiScaleToString(UiScale scale);
UiScale   uiScaleFromString(const QString& text);
double    uiScaleFactor(UiScale scale);

// Current active theme and UI scale.
ThemeMode currentThemeMode();
UiScale   currentUiScale();

// Applies the Fusion style, palette, scaled font, and stylesheet to `app`.
// Safe to call at startup and again live whenever the user switches theme or
// UI size from the View menu.
void applyCircusTheme(QApplication& app, ThemeMode mode, UiScale scale = UiScale::Normal);

// Convenience wrapper that applies the default Dark theme at Normal scale.
void applyCircusDarkTheme(QApplication& app);

// Returns the system monospace font at `pointSize` (scaled by currentUiScale()).
QFont monospaceFont(qreal pointSize = 9.0);

// Returns the Circus application icon rendered from the brand vector geometry
// at standard desktop sizes (works without Qt6::Svg).
QIcon appIcon();

// -----------------------------------------------------------------------------
// Canvas colors. Each function returns a color tuned for currentThemeMode().
// -----------------------------------------------------------------------------
namespace colors {

inline bool isLight() { return currentThemeMode() == ThemeMode::Light; }

// --- Canvas background and grid ---------------------------------------------
inline QColor canvas()        { return isLight() ? QColor(244, 247, 251)     : QColor(17, 21, 28); }
inline QColor gridDot()       { return isLight() ? QColor(203, 213, 225)     : QColor(42, 50, 63); }
inline QColor gridMajor()     { return isLight() ? QColor(226, 232, 240)     : QColor(30, 37, 48); }

// --- Blocks (module cards and pins) -----------------------------------------
inline QColor cardFill()      { return isLight() ? QColor(255, 255, 255)     : QColor(28, 34, 45); }
inline QColor cardBorder()    { return isLight() ? QColor(186, 198, 214)     : QColor(52, 62, 78); }
inline QColor cardHover()     { return isLight() ? QColor(100, 116, 139)     : QColor(84, 100, 124); }
inline QColor moduleHeader()  { return isLight() ? QColor(219, 234, 254)     : QColor(36, 64, 99); }
inline QColor flipFlopHeader(){ return isLight() ? QColor(204, 251, 241)     : QColor(0x28, 0x3b, 0x38); }
inline QColor aluHeader()     { return isLight() ? QColor(237, 233, 254)     : QColor(0x3a, 0x2f, 0x4b); }
inline QColor muxHeader()     { return isLight() ? QColor(254, 243, 199)     : QColor(0x3c, 0x35, 0x24); }
inline QColor controlHeader() { return isLight() ? QColor(250, 232, 255)     : QColor(0x3b, 0x28, 0x3a); }
inline QColor regFileHeader() { return isLight() ? QColor(224, 242, 254)     : QColor(0x22, 0x38, 0x48); }
inline QColor errorHeader()   { return isLight() ? QColor(254, 202, 202)     : QColor(95, 35, 35); }
inline QColor inputPinFill()  { return isLight() ? QColor(220, 252, 231)     : QColor(24, 56, 52); }
inline QColor inputPinEdge()  { return isLight() ? QColor(22, 163, 74)       : QColor(52, 160, 140); }
inline QColor outputPinFill() { return isLight() ? QColor(254, 243, 199)     : QColor(58, 44, 24); }
inline QColor outputPinEdge() { return isLight() ? QColor(217, 119, 6)       : QColor(214, 150, 64); }
inline QColor portDot()       { return isLight() ? QColor(2, 132, 199)       : QColor(120, 170, 220); }

// --- Text on the canvas ------------------------------------------------------
inline QColor textPrimary()   { return isLight() ? QColor(15, 23, 42)        : QColor(226, 232, 240); }
inline QColor textMuted()     { return isLight() ? QColor(71, 85, 105)       : QColor(140, 152, 170); }
inline QColor textDim()       { return isLight() ? QColor(100, 116, 139)     : QColor(126, 141, 163); }

// --- Highlights ----------------------------------------------------------------
inline QColor accent()        { return isLight() ? QColor(2, 132, 199)       : QColor(56, 189, 248); }
inline QColor accentSoft()    { return isLight() ? QColor(2, 132, 199, 55)   : QColor(56, 189, 248, 60); }
inline QColor error()         { return isLight() ? QColor(220, 38, 38)       : QColor(248, 92, 92); }
inline QColor errorSoft()     { return isLight() ? QColor(220, 38, 38, 50)   : QColor(248, 92, 92, 55); }

// --- Wires -------------------------------------------------------------------
inline QColor signalWire()    { return isLight() ? QColor(71, 85, 105)       : QColor(0x63, 0x7b, 0x90); }
inline QColor quietBusWire()  { return isLight() ? QColor(100, 116, 139, 95) : QColor(0x4f, 0x82, 0x99, 64); }
inline QColor interfaceWire() { return isLight() ? QColor(124, 58, 237)      : QColor(167, 139, 250); }
inline QColor interfaceCore() { return isLight() ? QColor(237, 233, 254)     : QColor(46, 36, 82); }

// --- Value pills (wire labels and pin values) ---------------------------------
inline QColor pillFill()      { return isLight() ? QColor(255, 255, 255, 242): QColor(14, 18, 24, 235); }
inline QColor pillBorder()    { return isLight() ? QColor(186, 198, 214)     : QColor(58, 68, 84); }
inline QColor valueLive()     { return isLight() ? QColor(21, 128, 61)       : QColor(74, 222, 128); }
inline QColor valueUnknown()  { return isLight() ? QColor(180, 83, 9)        : QColor(251, 191, 36); }

// --- 1-bit live signal levels (lit high vs de-energized low) ------------------
inline QColor bitHigh()       { return isLight() ? QColor(22, 163, 74)       : QColor(74, 222, 128); }
inline QColor bitHighGlow()   { return isLight() ? QColor(22, 163, 74, 65)   : QColor(74, 222, 128, 72); }
inline QColor bitLow()        { return isLight() ? QColor(148, 163, 184)     : QColor(64, 75, 92); }
inline QColor bitLowText()    { return isLight() ? QColor(100, 116, 139)     : QColor(108, 122, 142); }

} // namespace colors
} // namespace circus::ui
