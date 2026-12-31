# ==============================================================================
# Circus Qt6 / C++20 Build Configuration
# ==============================================================================
# This CMakeLists.txt splits Circus into two layers:
#   1. circus_core       - Pure C++20 library (no Qt dependency). Handles RTL
#                          elaboration via slang, diagram <-> SystemVerilog
#                          generation, mismatch checking, Verilator simulation,
#                          VCD waveform parsing, enum/radix formatting, and IDE
#                          launching. Always builds and runs tests.
#   2. circus            - Native Qt6 Widgets desktop application built on top
#                          of circus_core. Automatically built when Qt6 is
#                          installed (e.g., `sudo apt install qt6-base-dev`).
#                          Its widgets live in the circus_ui library, which
#                          circus_ui_tests also links.
# ==============================================================================

cmake_minimum_required(VERSION 3.20)
project(circus VERSION 0.5.0 LANGUAGES CXX)

# Use clean, modern C++20 across all targets (no compiler-specific extensions).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json so editors like VS Code / Zed / clangd can index
# every header and source file cleanly.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Enable helpful compiler warnings so subtle bugs get caught early.
if(MSVC)
    add_compile_options(/W4)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# ------------------------------------------------------------------------------
# 1. Pure C++20 Core Engine Library (circus_core)
# ------------------------------------------------------------------------------
add_library(circus_core STATIC
    src/core/Json.cpp
    src/core/DiagramIO.cpp
    src/core/FsmGenerator.cpp
    src/core/RtlGenerator.cpp
    src/core/SlangFrontend.cpp
    src/core/DiagramFromRtl.cpp
    src/core/MismatchChecker.cpp
    src/core/VerilatorSim.cpp
    src/core/VcdWaveform.cpp
    src/core/ValueFormatter.cpp
    src/core/IdeLauncher.cpp
    src/core/TestbenchFinder.cpp
)

target_include_directories(circus_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# ------------------------------------------------------------------------------
# 2. Automated Core Engine Tests (always built, no Qt6 required)
# ------------------------------------------------------------------------------
enable_testing()

add_executable(circus_core_tests
    tests/test_core.cpp
)
target_link_libraries(circus_core_tests PRIVATE circus_core)
target_compile_definitions(circus_core_tests PRIVATE
    CIRCUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

add_test(NAME circus_core_tests COMMAND circus_core_tests)

# ------------------------------------------------------------------------------
# 3. Native Qt6 Desktop Application (circus)
# ------------------------------------------------------------------------------
# Look for Qt6 Core, Gui, and Widgets. Using QUIET lets CMake succeed and still
# build/test circus_core if Qt6 is not yet installed on the machine.
find_package(Qt6 COMPONENTS Core Gui Widgets QUIET)

if(Qt6_FOUND)
    message(STATUS "Qt6 ${Qt6_VERSION} found -> building circus desktop app")

    # Tell CMake to automatically run Qt's Meta-Object Compiler (MOC) whenever a
    # header uses the Q_OBJECT macro (required for signals and slots).
    set(CMAKE_AUTOMOC ON)

    # Everything in src/ui is built once, as a static library, and linked
    # into both the application and its UI tests.
    add_library(circus_ui STATIC
        src/ui/Theme.cpp
        src/ui/SvgShapeLoader.cpp
        src/ui/DiagramItems.cpp
        src/ui/DiagramScene.cpp
        src/ui/DiagramView.cpp
        src/ui/FsmScene.cpp
        src/ui/FsmEditorWidget.cpp
        src/ui/InspectorPanel.cpp
        src/ui/SimToolbar.cpp
        src/ui/MainWindow.cpp
    )

    target_link_libraries(circus_ui PUBLIC
        circus_core
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
    )

    # Disable Qt's legacy `signals`/`slots`/`emit` macros so they never collide
    # with C++ identifiers like `InterfaceDef::signals` or `VcdWaveform::signals()`.
    target_compile_definitions(circus_ui PUBLIC QT_NO_KEYWORDS)

    add_executable(circus src/main.cpp)
    target_link_libraries(circus PRIVATE circus_ui)
    target_compile_definitions(circus PRIVATE CIRCUS_VERSION="${PROJECT_VERSION}")

    # UI tests: canvas size, wheel zoom, drag panning and the toolbar. They
    # drive the real widgets with synthetic mouse and wheel events on Qt's
    # "offscreen" platform, so they need no display and open no window.
    add_executable(circus_ui_tests tests/test_ui.cpp)
    target_link_libraries(circus_ui_tests PRIVATE circus_ui)
    target_compile_definitions(circus_ui_tests PRIVATE
        CIRCUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    )
    add_test(NAME circus_ui_tests COMMAND circus_ui_tests)
    set_tests_properties(circus_ui_tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )

    # On macOS / Windows, avoid popping up an extra console terminal behind GUI.
    set_target_properties(circus PROPERTIES
        WIN32_EXECUTABLE ON
        MACOSX_BUNDLE ON
    )

    if(APPLE)
        set(CIRCUS_ICON ${CMAKE_CURRENT_SOURCE_DIR}/../assets/circus.icns)
        target_sources(circus PRIVATE ${CIRCUS_ICON})
        set_source_files_properties(${CIRCUS_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        set_target_properties(circus PROPERTIES
            OUTPUT_NAME Circus
            MACOSX_BUNDLE_BUNDLE_NAME Circus
            MACOSX_BUNDLE_GUI_IDENTIFIER com.nabudahab.circus
            MACOSX_BUNDLE_ICON_FILE circus.icns
            MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
            MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        )
    endif()

    if(UNIX AND NOT APPLE)
        include(GNUInstallDirs)
        install(TARGETS circus RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        install(FILES circus.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
        install(FILES ../assets/icon.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME circus.svg)
    endif()
else()
    message(WARNING
        "Qt6 was not found — building circus_core and tests only.\n"
        "To build the desktop GUI on Ubuntu/Debian, install:\n"
        "  sudo apt install -y qt6-base-dev qt6-base-dev-tools\n"
        "Then re-run cmake and build."
    )
endif()
