// =============================================================================
// main.cpp - Circus desktop application entry point.
// =============================================================================
// Usage:
//   circus                       start with an empty diagram
//   circus design.circus.json    open a diagram
//   circus path/to/project/      open a project folder (its first
//                                   *.circus.json and all of its RTL files)
// =============================================================================

// Core headers use `signals` as a member name (InterfaceDef::signals,
// VcdWaveform::signals()), which clashes with Qt's `signals` keyword macro.
// QT_NO_KEYWORDS turns Qt's lowercase keywords off; this file uses the
// equivalent Q_SIGNALS / Q_EMIT macros instead. It must come before any
// Qt include.
#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/MainWindow.hpp"
#include "ui/Theme.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QSettings>
#include <QTimer>

int main(int argc, char* argv[])
{
    // QApplication owns the event loop and must exist before any widget.
    QApplication app(argc, argv);

    // These names locate QSettings storage (e.g. ~/.config/Circus/Circus.conf),
    // where the chosen IDE is remembered, and match circus.desktop on Linux.
    QApplication::setApplicationName(QStringLiteral("Circus"));
    QApplication::setOrganizationName(QStringLiteral("Circus"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    QGuiApplication::setDesktopFileName(QStringLiteral("circus"));
    QApplication::setWindowIcon(circus::ui::appIcon());

    // Fusion style + saved theme (Dark/Light) & UI size, before any window exists.
    {
        const QSettings settings;
        const circus::ui::ThemeMode mode =
            circus::ui::themeModeFromString(settings.value(QStringLiteral("view/theme")).toString());
        const circus::ui::UiScale scale =
            circus::ui::uiScaleFromString(settings.value(QStringLiteral("view/uiScale")).toString());
        circus::ui::applyCircusTheme(app, mode, scale);
    }

    // QCommandLineParser handles --help, --version, optional path, and VCD options.
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Circus: block diagrams checked against RTL, with simulation values."));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption vcdOpt(QStringLiteral("vcd"),
                              QStringLiteral("Load a VCD waveform file at startup."),
                              QStringLiteral("file"));
    QCommandLineOption cycleOpt(QStringLiteral("cycle"),
                                QStringLiteral("Jump to a specific clock cycle index after loading VCD."),
                                QStringLiteral("index"));
    QCommandLineOption selectOpt(QStringLiteral("select"),
                                 QStringLiteral("Select a block or wire ID at startup."),
                                 QStringLiteral("id"));
    QCommandLineOption shotOpt(QStringLiteral("screenshot"),
                               QStringLiteral("Save a window screenshot to this PNG path and exit."),
                               QStringLiteral("png"));
    parser.addOption(vcdOpt);
    parser.addOption(cycleOpt);
    parser.addOption(selectOpt);
    parser.addOption(shotOpt);
    parser.addPositionalArgument(QStringLiteral("path"),
                                 QStringLiteral("A .circus.json diagram or a project folder to open."),
                                 QStringLiteral("[path]"));
    parser.process(app);

    circus::ui::MainWindow window;
    window.show();

    const QStringList positional = parser.positionalArguments();
    if (!positional.isEmpty()) {
        window.openPath(positional.first());
    }
    if (parser.isSet(vcdOpt)) {
        window.loadVcd(parser.value(vcdOpt));
    }
    if (parser.isSet(cycleOpt)) {
        bool ok = false;
        const int idx = parser.value(cycleOpt).toInt(&ok);
        if (ok) {
            window.goToCycle(idx);
        }
    }
    if (parser.isSet(selectOpt)) {
        window.selectElement(parser.value(selectOpt));
    }
    if (parser.isSet(shotOpt)) {
        const QString outPng = parser.value(shotOpt);
        // Wait one event-loop tick so layouts, fit-in-view, and paints settle first.
        QTimer::singleShot(150, &window, [&window, &app, outPng]() {
            window.grab().save(outPng);
            app.quit();
        });
    }

    // exec() runs the event loop until the last window closes.
    return app.exec();
}
