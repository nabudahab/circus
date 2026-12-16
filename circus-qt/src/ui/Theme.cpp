// =============================================================================
// Theme.cpp - Dark Fusion palette + QSS stylesheet for every Circus widget.
// =============================================================================
// How Qt styling works, in three layers (each later layer overrides the
// earlier one):
//
//   1. QStyle "Fusion"  - Qt's built-in cross-platform widget renderer. It
//                         looks the same on Linux, macOS and Windows and fully
//                         honours the palette, unlike native styles.
//   2. QPalette         - The color roles (Window, Base, Text, Highlight...)
//                         every widget reads when it paints.
//   3. QSS stylesheet   - CSS-like rules for borders, padding and per-widget
//                         touches the palette cannot express.
//
// To retune a color, change it in `makePalette()` (widgets) or in the
// stylesheet below. Canvas colors live in Theme.hpp.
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
#include <QPalette>
#include <QStyleFactory>

namespace circus::ui {

namespace {

// Builds the dark palette. Each line names the role and where it shows up.
QPalette makePalette()
{
    QPalette p;

    // Window: background of the main window, docks, toolbars and dialogs.
    p.setColor(QPalette::Window, QColor(22, 27, 35));            // #161b23
    // WindowText: ordinary label text on Window backgrounds.
    p.setColor(QPalette::WindowText, QColor(214, 222, 233));     // #d6dee9
    // Base: background of text inputs, lists and tables.
    p.setColor(QPalette::Base, QColor(15, 19, 25));              // #0f1319
    // AlternateBase: every other row in lists and tables.
    p.setColor(QPalette::AlternateBase, QColor(26, 31, 40));     // #1a1f28
    // Text: text typed into inputs, and list/table item text.
    p.setColor(QPalette::Text, QColor(222, 228, 237));           // #dee4ed
    // PlaceholderText: grey hint text in empty line edits.
    p.setColor(QPalette::PlaceholderText, QColor(98, 110, 128)); // #626e80
    // Button: face of push buttons, combo boxes and tool buttons.
    p.setColor(QPalette::Button, QColor(34, 41, 53));            // #222935
    // ButtonText: text drawn on buttons.
    p.setColor(QPalette::ButtonText, QColor(214, 222, 233));     // #d6dee9
    // BrightText: high-contrast text (Fusion uses it for some warnings).
    p.setColor(QPalette::BrightText, QColor(248, 92, 92));       // #f85c5c
    // Highlight: selected list rows, selected text, focused slider handle.
    p.setColor(QPalette::Highlight, QColor(30, 105, 150));       // #1e6996
    // HighlightedText: text on top of Highlight.
    p.setColor(QPalette::HighlightedText, QColor(240, 248, 255)); // #f0f8ff
    // Link / LinkVisited: hyperlinks in labels and tooltips.
    p.setColor(QPalette::Link, QColor(56, 189, 248));            // #38bdf8
    p.setColor(QPalette::LinkVisited, QColor(129, 140, 248));    // #818cf8
    // ToolTipBase / ToolTipText: hover tooltips.
    p.setColor(QPalette::ToolTipBase, QColor(30, 36, 47));       // #1e242f
    p.setColor(QPalette::ToolTipText, QColor(226, 232, 240));    // #e2e8f0
    // Light / Midlight / Mid / Dark / Shadow: Fusion's 3D bevel shades.
    p.setColor(QPalette::Light, QColor(60, 70, 86));             // #3c4656
    p.setColor(QPalette::Midlight, QColor(46, 54, 67));          // #2e3643
    p.setColor(QPalette::Mid, QColor(34, 40, 51));               // #222833
    p.setColor(QPalette::Dark, QColor(12, 15, 20));              // #0c0f14
    p.setColor(QPalette::Shadow, QColor(0, 0, 0));               // #000000

    // Disabled state: dim text so greyed-out actions read as unavailable.
    const QColor disabledText(90, 100, 116);                     // #5a6474
    p.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor(40, 48, 60));

    return p;
}

// The stylesheet. Each rule has a comment naming what it styles. Colors match
// the palette above and the canvas colors in Theme.hpp.
const char* kStyleSheet = R"QSS(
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
QLabel#inspectorTitle { font-size: 14px; font-weight: 600; color: #e2e8f0; }
QLabel#inspectorHint  { color: #8c98aa; }
QLabel#liveValue { font-family: monospace; font-size: 15px; color: #4ade80;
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
)QSS";

} // namespace

void applyCircusDarkTheme(QApplication& app)
{
    // Fusion renders identically everywhere and respects our palette fully.
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app.setPalette(makePalette());
    app.setStyleSheet(QString::fromUtf8(kStyleSheet));
}

QFont monospaceFont(qreal pointSize)
{
    // systemFont(FixedFont) picks the platform's monospace face
    // (DejaVu Sans Mono, Menlo, Consolas...).
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSizeF(pointSize);
    return font;
}

} // namespace circus::ui
