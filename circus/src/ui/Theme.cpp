// =============================================================================
// Theme.cpp - Dark & Light Fusion palettes, UI scale, and QSS stylesheets.
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/Theme.hpp"

#include <QApplication>
#include <QFontDatabase>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QStyle>
#include <QStyleFactory>

#include <cmath>

namespace circus::ui {

namespace {

ThemeMode gThemeMode = ThemeMode::Dark;
UiScale   gUiScale   = UiScale::Normal;
qreal     gBaseFontPt = 0.0;

QPalette makeDarkPalette()
{
    QPalette p;
    p.setColor(QPalette::Window, QColor(22, 27, 35));            // #161b23
    p.setColor(QPalette::WindowText, QColor(214, 222, 233));     // #d6dee9
    p.setColor(QPalette::Base, QColor(15, 19, 25));              // #0f1319
    p.setColor(QPalette::AlternateBase, QColor(26, 31, 40));     // #1a1f28
    p.setColor(QPalette::Text, QColor(222, 228, 237));           // #dee4ed
    p.setColor(QPalette::PlaceholderText, QColor(98, 110, 128)); // #626e80
    p.setColor(QPalette::Button, QColor(34, 41, 53));            // #222935
    p.setColor(QPalette::ButtonText, QColor(214, 222, 233));     // #d6dee9
    p.setColor(QPalette::BrightText, QColor(248, 92, 92));       // #f85c5c
    p.setColor(QPalette::Highlight, QColor(30, 105, 150));       // #1e6996
    p.setColor(QPalette::HighlightedText, QColor(240, 248, 255)); // #f0f8ff
    p.setColor(QPalette::Link, QColor(56, 189, 248));            // #38bdf8
    p.setColor(QPalette::LinkVisited, QColor(129, 140, 248));    // #818cf8
    p.setColor(QPalette::ToolTipBase, QColor(30, 36, 47));       // #1e242f
    p.setColor(QPalette::ToolTipText, QColor(226, 232, 240));    // #e2e8f0
    p.setColor(QPalette::Light, QColor(60, 70, 86));             // #3c4656
    p.setColor(QPalette::Midlight, QColor(46, 54, 67));          // #2e3643
    p.setColor(QPalette::Mid, QColor(34, 40, 51));               // #222833
    p.setColor(QPalette::Dark, QColor(12, 15, 20));              // #0c0f14
    p.setColor(QPalette::Shadow, QColor(0, 0, 0));               // #000000

    const QColor disabledText(90, 100, 116);                     // #5a6474
    p.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor(40, 48, 60));
    return p;
}

QPalette makeLightPalette()
{
    QPalette p;
    p.setColor(QPalette::Window, QColor(241, 245, 249));         // #f1f5f9
    p.setColor(QPalette::WindowText, QColor(15, 23, 42));        // #0f172a
    p.setColor(QPalette::Base, QColor(255, 255, 255));           // #ffffff
    p.setColor(QPalette::AlternateBase, QColor(248, 250, 252));  // #f8fafc
    p.setColor(QPalette::Text, QColor(15, 23, 42));              // #0f172a
    p.setColor(QPalette::PlaceholderText, QColor(148, 163, 184));// #94a3b8
    p.setColor(QPalette::Button, QColor(226, 232, 240));         // #e2e8f0
    p.setColor(QPalette::ButtonText, QColor(15, 23, 42));        // #0f172a
    p.setColor(QPalette::BrightText, QColor(220, 38, 38));       // #dc2626
    p.setColor(QPalette::Highlight, QColor(2, 132, 199));        // #0284c7
    p.setColor(QPalette::HighlightedText, QColor(255, 255, 255));// #ffffff
    p.setColor(QPalette::Link, QColor(2, 132, 199));             // #0284c7
    p.setColor(QPalette::LinkVisited, QColor(109, 40, 217));     // #6d28d9
    p.setColor(QPalette::ToolTipBase, QColor(255, 255, 255));    // #ffffff
    p.setColor(QPalette::ToolTipText, QColor(15, 23, 42));       // #0f172a
    p.setColor(QPalette::Light, QColor(255, 255, 255));
    p.setColor(QPalette::Midlight, QColor(241, 245, 249));
    p.setColor(QPalette::Mid, QColor(203, 213, 225));
    p.setColor(QPalette::Dark, QColor(148, 163, 184));
    p.setColor(QPalette::Shadow, QColor(100, 116, 139));

    const QColor disabledText(148, 163, 184);                    // #94a3b8
    p.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor(203, 213, 225));
    return p;
}

QString buildStyleSheet(ThemeMode mode, UiScale scale)
{
    const double s = uiScaleFactor(scale);
    const int titlePx = static_cast<int>(std::lround(14.0 * s));
    const int livePx  = static_cast<int>(std::lround(15.0 * s));

    if (mode == ThemeMode::Light) {
        return QStringLiteral(R"QSS(
/* ---- Main window and the separators between docks ---------------------- */
QMainWindow { background: #f1f5f9; }
QMainWindow::separator { background: #cbd5e1; width: 4px; height: 4px; }
QMainWindow::separator:hover { background: #0284c7; }

/* ---- Menu bar and drop-down menus ----------------------------------------- */
QMenuBar { background: #ffffff; border-bottom: 1px solid #cbd5e1; padding: 2px; color: #0f172a; }
QMenuBar::item { padding: 4px 10px; border-radius: 4px; background: transparent; }
QMenuBar::item:selected { background: #e2e8f0; }
QMenu { background: #ffffff; border: 1px solid #cbd5e1; padding: 4px; color: #0f172a; }
QMenu::item { padding: 5px 24px 5px 22px; border-radius: 4px; }
QMenu::item:selected { background: #0284c7; color: #ffffff; }
QMenu::item:disabled { color: #94a3b8; }
QMenu::separator { height: 1px; background: #e2e8f0; margin: 4px 8px; }

/* ---- Tool bars (main toolbar and the simulation bar) ----------------------- */
QToolBar { background: #f8fafc; border: none; border-bottom: 1px solid #cbd5e1;
           padding: 3px; spacing: 3px; }
QToolBar::separator { background: #cbd5e1; width: 1px; margin: 4px 6px; }
QToolButton { background: transparent; border: 1px solid transparent;
              border-radius: 5px; padding: 4px 6px; color: #0f172a; }
QToolButton:hover { background: #e2e8f0; border-color: #cbd5e1; }
QToolButton:pressed { background: #cbd5e1; }
QToolButton:checked { background: #e0f2fe; border-color: #0284c7; color: #0369a1; }
QToolButton:disabled { color: #94a3b8; }
QToolButton[secondary="true"] { background: #ffffff; border: 1px solid #cbd5e1; color: #0f172a;
                                padding: 4px 8px; }
QToolButton[secondary="true"]:hover { background: #f1f5f9; border-color: #94a3b8; }
QToolButton[secondary="true"]:pressed { background: #e2e8f0; }
QToolButton[secondary="true"][popupMode="1"] { padding-right: 22px; }
QToolButton[secondary="true"]::menu-button { border-left: 1px solid #cbd5e1; width: 18px;
                                             border-top-right-radius: 4px;
                                             border-bottom-right-radius: 4px; }
QToolButton[secondary="true"]::menu-button:hover { background: #e2e8f0; }

/* ---- Push buttons; set property accent="true" for the primary action ------- */
QPushButton { background: #ffffff; border: 1px solid #cbd5e1; border-radius: 5px;
              padding: 5px 12px; color: #0f172a; }
QPushButton:hover { background: #f1f5f9; border-color: #94a3b8; }
QPushButton:pressed { background: #e2e8f0; }
QPushButton:disabled { color: #94a3b8; border-color: #e2e8f0; }
QPushButton[accent="true"] { background: #0284c7; border-color: #0369a1; color: #ffffff;
                             font-weight: 600; }
QPushButton[accent="true"]:hover { background: #0369a1; }
QPushButton[accent="true"]:disabled { background: #bae6fd; border-color: #7dd3fc; color: #f8fafc; }

/* ---- Text inputs, spin boxes and combo boxes -------------------------------- */
QLineEdit, QSpinBox, QComboBox, QPlainTextEdit, QTextEdit {
    background: #ffffff; border: 1px solid #cbd5e1; border-radius: 4px;
    padding: 3px 6px; color: #0f172a; selection-background-color: #0284c7;
    selection-color: #ffffff; }
QLineEdit:focus, QSpinBox:focus, QComboBox:focus, QPlainTextEdit:focus, QTextEdit:focus {
    border-color: #0284c7; }
QLineEdit:read-only { color: #64748b; background: #f8fafc; }
QComboBox::drop-down { border: none; width: 18px; }
QComboBox QAbstractItemView { background: #ffffff; border: 1px solid #cbd5e1; color: #0f172a;
                              selection-background-color: #0284c7; selection-color: #ffffff; }

/* ---- Dock widgets: title bar of the Inspector, Problems and Output docks ---- */
QDockWidget { titlebar-close-icon: none; color: #475569; }
QDockWidget::title { background: #f8fafc; padding: 6px 8px; border-bottom: 1px solid #cbd5e1;
                     text-align: left; }

/* ---- Tabs (bottom dock: Problems / Output Log) ------------------------------ */
QTabWidget::pane { border: none; }
QTabBar::tab { background: #f8fafc; color: #64748b; padding: 6px 14px;
               border: none; border-bottom: 2px solid transparent; }
QTabBar::tab:selected { color: #0f172a; border-bottom-color: #0284c7; }
QTabBar::tab:hover { color: #0f172a; }

/* ---- Lists and tables (Problems list, enum and interface tables) ------------ */
QListWidget, QTableWidget { background: #ffffff; border: 1px solid #cbd5e1;
                            border-radius: 4px; outline: none; color: #0f172a; }
QListWidget::item { padding: 4px 6px; }
QListWidget::item:hover { background: #f1f5f9; }
QListWidget::item:selected { background: #e0f2fe; color: #0c4a6e; }
QHeaderView::section { background: #f8fafc; color: #475569; border: none;
                       border-right: 1px solid #cbd5e1; padding: 4px 6px; }

/* ---- Group boxes: sections inside the Inspector ----------------------------- */
QGroupBox { border: 1px solid #cbd5e1; border-radius: 6px; margin-top: 14px;
            padding: 10px 8px 8px 8px; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px;
                   color: #0284c7; font-weight: 600; }

/* ---- Labels with special roles (set via setObjectName) ---------------------- */
QLabel#inspectorTitle { font-size: %1px; font-weight: 600; color: #0f172a; }
QLabel#inspectorHint  { color: #64748b; }
QLabel#liveValue { font-family: monospace; font-size: %2px; color: #15803d;
                   background: #f8fafc; border: 1px solid #cbd5e1; border-radius: 4px;
                   padding: 6px 8px; }
QLabel#cycleReadout { font-family: monospace; color: #0f172a; padding: 0 8px; }

/* ---- Cycle slider in the simulation bar ------------------------------------- */
QSlider::groove:horizontal { height: 4px; background: #cbd5e1; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #0284c7; border-radius: 2px; }
QSlider::handle:horizontal { background: #0284c7; width: 12px; height: 12px;
                             margin: -5px 0; border-radius: 6px; }
QSlider::handle:horizontal:disabled { background: #cbd5e1; }

/* ---- Scroll bars: thin, rounded, unobtrusive -------------------------------- */
QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle:vertical, QScrollBar::handle:horizontal {
    background: #cbd5e1; border-radius: 4px; min-height: 24px; min-width: 24px; margin: 2px; }
QScrollBar::handle:hover { background: #94a3b8; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

/* ---- Status bar and tooltips ------------------------------------------------- */
QStatusBar { background: #f8fafc; border-top: 1px solid #cbd5e1; color: #475569; }
QToolTip { background: #ffffff; color: #0f172a; border: 1px solid #cbd5e1; padding: 4px; }

/* ---- Diagram view: no frame so the canvas runs edge to edge ----------------- */
QGraphicsView { border: none; }
)QSS")
            .arg(titlePx)
            .arg(livePx);
    }

    return QStringLiteral(R"QSS(
/* ---- Main window and the separators between docks ---------------------- */
QMainWindow { background: #161b23; }
QMainWindow::separator { background: #10141a; width: 4px; height: 4px; }
QMainWindow::separator:hover { background: #38bdf8; }

/* ---- Menu bar and drop-down menus ----------------------------------------- */
QMenuBar { background: #12161d; border-bottom: 1px solid #252c38; padding: 2px; }
QMenuBar::item { padding: 4px 10px; border-radius: 4px; background: transparent; }
QMenuBar::item:selected { background: #222935; }
QMenu { background: #1a1f28; border: 1px solid #2c3442; padding: 4px; }
QMenu::item { padding: 5px 24px 5px 22px; border-radius: 4px; }
QMenu::item:selected { background: #1e6996; color: #f0f8ff; }
QMenu::item:disabled { color: #5a6474; }
QMenu::separator { height: 1px; background: #2c3442; margin: 4px 8px; }

/* ---- Tool bars (main toolbar and the simulation bar) ----------------------- */
QToolBar { background: #12161d; border: none; border-bottom: 1px solid #252c38;
           padding: 3px; spacing: 3px; }
QToolBar::separator { background: #2c3442; width: 1px; margin: 4px 6px; }
QToolButton { background: transparent; border: 1px solid transparent;
              border-radius: 5px; padding: 4px 6px; color: #d6dee9; }
QToolButton:hover { background: #222935; border-color: #343e4e; }
QToolButton:pressed { background: #1a2230; }
QToolButton:checked { background: #13344a; border-color: #38bdf8; color: #e0f4ff; }
QToolButton:disabled { color: #5a6474; }
QToolButton[secondary="true"] { background: #1e2530; border: 1px solid #343e4e; color: #d6dee9;
                                padding: 4px 8px; }
QToolButton[secondary="true"]:hover { background: #283140; border-color: #4a5870; color: #f0f8ff; }
QToolButton[secondary="true"]:pressed { background: #171d26; }
QToolButton[secondary="true"][popupMode="1"] { padding-right: 22px; }
QToolButton[secondary="true"]::menu-button { border-left: 1px solid #343e4e; width: 18px;
                                             border-top-right-radius: 4px;
                                             border-bottom-right-radius: 4px; }
QToolButton[secondary="true"]::menu-button:hover { background: #283140; }

/* ---- Push buttons; set property accent="true" for the primary action ------- */
QPushButton { background: #222935; border: 1px solid #343e4e; border-radius: 5px;
              padding: 5px 12px; color: #d6dee9; }
QPushButton:hover { background: #2a3342; border-color: #4a5870; }
QPushButton:pressed { background: #1a2028; }
QPushButton:disabled { color: #5a6474; border-color: #262d39; }
QPushButton[accent="true"] { background: #0e4a6e; border-color: #38bdf8; color: #f0f8ff;
                             font-weight: 600; }
QPushButton[accent="true"]:hover { background: #135f8c; }
QPushButton[accent="true"]:disabled { background: #1a2530; border-color: #2a3a48; color: #5a6474; }

/* ---- Text inputs, spin boxes and combo boxes -------------------------------- */
QLineEdit, QSpinBox, QComboBox, QPlainTextEdit, QTextEdit {
    background: #0f1319; border: 1px solid #2c3442; border-radius: 4px;
    padding: 3px 6px; selection-background-color: #1e6996; }
QLineEdit:focus, QSpinBox:focus, QComboBox:focus, QPlainTextEdit:focus, QTextEdit:focus {
    border-color: #38bdf8; }
QLineEdit:read-only { color: #8c98aa; background: #141920; }
QComboBox::drop-down { border: none; width: 18px; }
QComboBox QAbstractItemView { background: #1a1f28; border: 1px solid #2c3442;
                              selection-background-color: #1e6996; }

/* ---- Dock widgets: title bar of the Inspector, Problems and Output docks ---- */
QDockWidget { titlebar-close-icon: none; color: #8c98aa; }
QDockWidget::title { background: #12161d; padding: 6px 8px; border-bottom: 1px solid #252c38;
                     text-align: left; }

/* ---- Tabs (bottom dock: Problems / Output Log) ------------------------------ */
QTabWidget::pane { border: none; }
QTabBar::tab { background: #12161d; color: #8c98aa; padding: 6px 14px;
               border: none; border-bottom: 2px solid transparent; }
QTabBar::tab:selected { color: #e2e8f0; border-bottom-color: #38bdf8; }
QTabBar::tab:hover { color: #e2e8f0; }

/* ---- Lists and tables (Problems list, enum and interface tables) ------------ */
QListWidget, QTableWidget { background: #0f1319; border: 1px solid #252c38;
                            border-radius: 4px; outline: none; }
QListWidget::item { padding: 4px 6px; }
QListWidget::item:hover { background: #1a212c; }
QListWidget::item:selected { background: #17324a; color: #f0f8ff; }
QHeaderView::section { background: #1a1f28; color: #8c98aa; border: none;
                       border-right: 1px solid #252c38; padding: 4px 6px; }

/* ---- Group boxes: sections inside the Inspector ----------------------------- */
QGroupBox { border: 1px solid #252c38; border-radius: 6px; margin-top: 14px;
            padding: 10px 8px 8px 8px; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px;
                   color: #38bdf8; font-weight: 600; }

/* ---- Labels with special roles (set via setObjectName) ---------------------- */
QLabel#inspectorTitle { font-size: %1px; font-weight: 600; color: #e2e8f0; }
QLabel#inspectorHint  { color: #8c98aa; }
QLabel#liveValue { font-family: monospace; font-size: %2px; color: #4ade80;
                   background: #0e1218; border: 1px solid #2c3442; border-radius: 4px;
                   padding: 6px 8px; }
QLabel#cycleReadout { font-family: monospace; color: #e2e8f0; padding: 0 8px; }

/* ---- Cycle slider in the simulation bar ------------------------------------- */
QSlider::groove:horizontal { height: 4px; background: #2c3442; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #1e6996; border-radius: 2px; }
QSlider::handle:horizontal { background: #38bdf8; width: 12px; height: 12px;
                             margin: -5px 0; border-radius: 6px; }
QSlider::handle:horizontal:disabled { background: #3c4656; }

/* ---- Scroll bars: thin, rounded, unobtrusive -------------------------------- */
QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle:vertical, QScrollBar::handle:horizontal {
    background: #2c3442; border-radius: 4px; min-height: 24px; min-width: 24px; margin: 2px; }
QScrollBar::handle:hover { background: #3c4a5e; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

/* ---- Status bar and tooltips ------------------------------------------------- */
QStatusBar { background: #12161d; border-top: 1px solid #252c38; color: #8c98aa; }
QToolTip { background: #1e242f; color: #e2e8f0; border: 1px solid #343e4e; padding: 4px; }

/* ---- Diagram view: no frame so the canvas runs edge to edge ----------------- */
QGraphicsView { border: none; }
)QSS")
        .arg(titlePx)
        .arg(livePx);
}

} // namespace

QString themeModeToString(ThemeMode mode)
{
    return mode == ThemeMode::Light ? QStringLiteral("light") : QStringLiteral("dark");
}

ThemeMode themeModeFromString(const QString& text)
{
    return text.compare(QStringLiteral("light"), Qt::CaseInsensitive) == 0 ? ThemeMode::Light
                                                                           : ThemeMode::Dark;
}

QString uiScaleToString(UiScale scale)
{
    switch (scale) {
        case UiScale::Small:      return QStringLiteral("small");
        case UiScale::Normal:     return QStringLiteral("normal");
        case UiScale::Large:      return QStringLiteral("large");
        case UiScale::ExtraLarge: return QStringLiteral("xlarge");
    }
    return QStringLiteral("normal");
}

UiScale uiScaleFromString(const QString& text)
{
    const QString lower = text.trimmed().toLower();
    if (lower == QStringLiteral("small"))  return UiScale::Small;
    if (lower == QStringLiteral("large"))  return UiScale::Large;
    if (lower == QStringLiteral("xlarge")) return UiScale::ExtraLarge;
    return UiScale::Normal;
}

double uiScaleFactor(UiScale scale)
{
    switch (scale) {
        case UiScale::Small:      return 0.90;
        case UiScale::Normal:     return 1.00;
        case UiScale::Large:      return 1.15;
        case UiScale::ExtraLarge: return 1.30;
    }
    return 1.00;
}

ThemeMode currentThemeMode()
{
    return gThemeMode;
}

UiScale currentUiScale()
{
    return gUiScale;
}

void applyCircusTheme(QApplication& app, ThemeMode mode, UiScale scale)
{
    gThemeMode = mode;
    gUiScale = scale;

    if (gBaseFontPt <= 0.0) {
        const qreal pt = app.font().pointSizeF();
        gBaseFontPt = pt > 0.0 ? pt : 10.0;
    }

    QFont font = app.font();
    font.setPointSizeF(gBaseFontPt * uiScaleFactor(scale));
    app.setFont(font);

    // Fusion renders identically everywhere and respects our palette fully.
    // Set it once so live theme switches never destroy an active QStyle.
    if (app.style() == nullptr ||
        app.style()->objectName().compare(QStringLiteral("fusion"), Qt::CaseInsensitive) != 0) {
        app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }
    app.setPalette(mode == ThemeMode::Light ? makeLightPalette() : makeDarkPalette());
    app.setStyleSheet(buildStyleSheet(mode, scale));
}

void applyCircusDarkTheme(QApplication& app)
{
    applyCircusTheme(app, ThemeMode::Dark, UiScale::Normal);
}

QFont monospaceFont(qreal pointSize)
{
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSizeF(pointSize * uiScaleFactor(gUiScale));
    return font;
}

QIcon appIcon()
{
    // Matches assets/icon.svg (64x64 viewBox) so Qt6::Svg is not required.
    QPainterPath canopy;
    canopy.moveTo(32.0, 3.0);
    canopy.cubicTo(28.0, 17.0, 17.0, 26.0, 3.0, 32.0);
    canopy.quadTo(0.0, 33.5, 3.0, 36.0);
    canopy.cubicTo(8.0, 40.0, 15.0, 39.0, 19.0, 35.0);
    canopy.quadTo(25.0, 39.0, 32.0, 39.0);
    canopy.quadTo(39.0, 39.0, 45.0, 35.0);
    canopy.cubicTo(49.0, 39.0, 56.0, 40.0, 61.0, 36.0);
    canopy.quadTo(64.0, 33.5, 61.0, 32.0);
    canopy.cubicTo(47.0, 26.0, 36.0, 17.0, 32.0, 3.0);
    canopy.closeSubpath();

    QPainterPath centerStripe;
    centerStripe.moveTo(32.0, 3.0);
    centerStripe.cubicTo(31.0, 15.0, 27.0, 26.0, 19.0, 35.0);
    centerStripe.quadTo(25.0, 39.0, 32.0, 39.0);
    centerStripe.quadTo(39.0, 39.0, 45.0, 35.0);
    centerStripe.cubicTo(37.0, 26.0, 33.0, 15.0, 32.0, 3.0);
    centerStripe.closeSubpath();

    QPainterPath curtains;
    curtains.moveTo(9.0, 42.0);
    curtains.quadTo(14.0, 43.0, 19.0, 40.0);
    curtains.quadTo(21.0, 41.0, 25.0, 42.0);
    curtains.lineTo(22.0, 59.0);
    curtains.lineTo(6.0, 59.0);
    curtains.quadTo(3.0, 59.0, 4.0, 56.0);
    curtains.closeSubpath();
    curtains.moveTo(39.0, 42.0);
    curtains.quadTo(43.0, 41.0, 45.0, 40.0);
    curtains.quadTo(50.0, 43.0, 55.0, 42.0);
    curtains.lineTo(60.0, 56.0);
    curtains.quadTo(61.0, 59.0, 58.0, 59.0);
    curtains.lineTo(42.0, 59.0);
    curtains.closeSubpath();

    QLinearGradient canopyGrad(0.1, 1.0, 0.86, 0.45);
    canopyGrad.setCoordinateMode(QGradient::ObjectMode);
    canopyGrad.setColorAt(0.0, QColor(0xAC, 0x14, 0x61));
    canopyGrad.setColorAt(1.0, QColor(0xFA, 0x41, 0x5F));

    QIcon icon;
    for (const int sz : {16, 24, 32, 48, 64, 128, 256}) {
        QPixmap pm(sz, sz);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(static_cast<qreal>(sz) / 64.0, static_cast<qreal>(sz) / 64.0);
        p.setPen(Qt::NoPen);
        p.setBrush(canopyGrad);
        p.drawPath(canopy);
        p.setBrush(QColor(0xFF, 0x94, 0x64));
        p.drawPath(centerStripe);
        p.setBrush(QColor(0xC4, 0x25, 0x60));
        p.drawPath(curtains);
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

} // namespace circus::ui
