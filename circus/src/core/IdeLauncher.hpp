#pragma once

// =============================================================================
// IdeLauncher.hpp - Open HDL files in the user's chosen IDE (VS Code, Zed, etc.)
// =============================================================================
// Requirement #4: Clicking a module in the diagram opens its SystemVerilog
// file (at the exact declaration line!) in VS Code, Zed, Cursor, Sublime Text,
// or the system default editor — just like T3 Code's "Open in IDE" selector.
// =============================================================================

#include <string>
#include <vector>

namespace circus {

struct IdeInfo {
    std::string id;          // Stable key, e.g. "vscode", "zed", "cursor", "system"
    std::string displayName; // Shown in the toolbar dropdown, e.g. "VS Code", "Zed"
    std::string executable;  // Binary name or full path found on PATH
    bool        available = false;
    // Name of the editor's running program as the OS lists it ("code" for
    // VS Code, "zed-editor" for Zed). Empty when unknown ("System Default").
    // Used by otherDisplayOfRunningEditor().
    std::string processName = {};
};

// Probes PATH for supported editors (VS Code, Zed, Cursor, Sublime Text) and
// always appends a "System Default" entry.
std::vector<IdeInfo> detectInstalledIdes();

// Builds the exact command + argument list that will open `filePath` at 1-based
// `line` in `ide`. Exposed separately so unit tests can verify CLI flags
// without actually popping open an editor window.
std::vector<std::string> buildIdeCommand(const IdeInfo& ide,
                                         const std::string& filePath,
                                         int line = 1);

// Launches the chosen IDE as a detached background process so Circus stays
// responsive. Returns true if the editor's command was started. That is all
// it can know: see otherDisplayOfRunningEditor() for the case where the
// command works and the file still does not appear on this screen.
bool openFileInIde(const IdeInfo& ide,
                   const std::string& filePath,
                   int line = 1,
                   std::string* errorOut = nullptr);

// VS Code and Zed run as one instance per user. A second launch does not open
// a window of its own: it hands the file to the instance that is already
// running, and that instance shows it on *its* display. On a machine with
// more than one display session (the physical screen plus a VNC or remote
// desktop), that can be a screen the user is not looking at, and the editor's
// command still reports success.
//
// Returns the name of that other display (such as ":50") when `ide` is
// running, but only on displays other than the one this process uses. Returns
// "" when the editor is not running, runs on this display, or cannot be
// inspected. Linux only (it reads /proc); always "" elsewhere.
std::string otherDisplayOfRunningEditor(const IdeInfo& ide);

// Reduces an X11 display name to host and display number, dropping the
// screen: ":50.0" -> ":50", "host:10.1" -> "host:10". Other names (such as
// "wayland-0") come back unchanged.
std::string displayWithoutScreen(const std::string& display);

} // namespace circus
