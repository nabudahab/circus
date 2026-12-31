// =============================================================================
// test_core.cpp - End-to-end automated tests for all 6 Circus core requirements
// =============================================================================
// Runs real `slang` and real `verilator` on temporary fixtures as well as the
// repository's own `examples/pipe` design to verify:
//   1. Diagram -> SystemVerilog RTL + interface + enum pkg + testbench generation
//   2. Existing RTL -> Diagram import (with slang AST + auto-layout + source lines)
//   3. Verilator simulation -> VCD parsing -> cycle-by-cycle signal lookup
//   4. IDE detection and CLI command building (VS Code, Zed, Cursor, System),
//      and detecting an editor that is already running on another display
//   5. Diagram-vs-RTL mismatch checking (clean pass + deliberate mismatch cases)
//   6. Enum decoding ("ADD", "SUB", ...) + Hex/Binary/Unsigned/Signed formatting
//      for arbitrary bit widths (including >64-bit) and 4-state x/z values
// =============================================================================

#include "core/DiagramIO.hpp"
#include "core/FsmGenerator.hpp"
#include "core/IdeLauncher.hpp"
#include "core/Json.hpp"
#include "core/MismatchChecker.hpp"
#include "core/RtlGenerator.hpp"
#include "core/SlangFrontend.hpp"
#include "core/TestbenchFinder.hpp"
#include "core/Types.hpp"
#include "core/ValueFormatter.hpp"
#include "core/VcdWaveform.hpp"
#include "core/VerilatorSim.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

#ifdef __linux__
  #include <csignal>
  #include <sys/wait.h>
  #include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace circus;

namespace {

int gTestsPassed = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        std::exit(1);
    }
}

void pass(const std::string& name) {
    ++gTestsPassed;
    std::cout << "[PASS] " << name << "\n";
}

// Helper to write a text file into a temporary test directory.
void writeTextFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path);
    check(out.good(), "failed to open file for write: " + path.string());
    out << content;
}

// -----------------------------------------------------------------------------
// Test 1: JSON parser/serializer & DiagramIO round-trip
// -----------------------------------------------------------------------------
void testJsonAndDiagramIO(const fs::path& tmpRoot) {
    Diagram d;
    d.topModule = "alu_top";
    d.clockName = "clk";
    d.resetName = "rst_n";
    d.resetActiveLow = true;

    EnumDef opEnum;
    opEnum.name = "alu_op_t";
    opEnum.width = 2;
    opEnum.values = {{0, "ADD"}, {1, "SUB"}, {2, "AND"}, {3, "XOR"}};
    d.enums.push_back(opEnum);

    InterfaceDef stream;
    stream.name = "stream";
    stream.signals = {
        {"valid", PortDir::Output, 1, ""},
        {"ready", PortDir::Input,  1, ""},
        {"data",  PortDir::Output, 8, ""},
    };
    d.interfaces.push_back(stream);

    DiagramBlock pinOp;
    pinOp.id = "p_op";
    pinOp.kind = BlockKind::InputPin;
    pinOp.instanceName = "alu_op";
    pinOp.width = 2;
    pinOp.enumType = "alu_op_t";
    d.blocks.push_back(pinOp);

    DiagramBlock modAlu;
    modAlu.id = "b_alu";
    modAlu.kind = BlockKind::Module;
    modAlu.moduleName = "alu";
    modAlu.instanceName = "u_alu";
    modAlu.description = "2-bit opcode ALU";
    d.blocks.push_back(modAlu);

    DiagramWire w;
    w.id = "w_op";
    w.sourceBlockId = "p_op";
    w.targetBlockId = "b_alu";
    w.targetPort = "op";
    w.kind = WireKind::Signal;
    w.signalName = "alu_op";
    w.width = 2;
    w.enumType = "alu_op_t";
    w.displayFormat = ValueFormat::Enum;
    d.wires.push_back(w);

    autoLayoutDiagram(d);

    const fs::path file = tmpRoot / "roundtrip.circus.json";
    std::string err;
    check(saveDiagramToFile(d, file.string(), &err), "saveDiagramToFile: " + err);

    Diagram loaded;
    check(loadDiagramFromFile(file.string(), loaded, &err), "loadDiagramFromFile: " + err);
    check(loaded.topModule == "alu_top", "roundtrip topModule mismatch");
    check(loaded.blocks.size() == 2, "roundtrip blocks count");
    check(loaded.wires.size() == 1, "roundtrip wires count");
    check(loaded.wires[0].enumType == "alu_op_t", "roundtrip enumType");
    check(loaded.wires[0].displayFormat == ValueFormat::Enum, "roundtrip displayFormat");
    check(loaded.enums.size() == 1 && loaded.enums[0].lookup(1) == "SUB", "roundtrip enum lookup");
    check(loaded.interfaces.size() == 1 && loaded.interfaces[0].signals.size() == 3, "roundtrip interface");

    check(JsonValue::parse("9223372036854775808").asInt(42) == 42 &&
              JsonValue::parse("-1e100").asInt(42) == 42,
          "JSON numbers outside the signed integer range must use the fallback");
    for (const char* invalid : {R"({"unrelated":true})", R"({"topModule":"broken","blocks":{}})",
                                R"({"blocks":[],"wires":[null]})", R"({"formatVersion":2,"blocks":[]})"}) {
        writeTextFile(file, invalid);
        check(!loadDiagramFromFile(file.string(), loaded, &err) && !err.empty() &&
                  loaded.topModule == "alu_top" && loaded.blocks.size() == 2,
              "invalid diagram input must not replace an open design");
    }

    pass("JSON + DiagramIO round-trip & auto-layout");
}

// -----------------------------------------------------------------------------
// Test 2: ValueFormatter (Enums, Hex, Binary, Unsigned/Signed Dec, >64-bit, X/Z)
// -----------------------------------------------------------------------------
void testValueFormatter() {
    EnumDef opEnum;
    opEnum.name = "alu_op_t";
    opEnum.width = 4;
    opEnum.values = {{0, "ADD"}, {1, "SUB"}, {2, "AND"}, {3, "XOR"}};

    // Enum decoding in Auto and Enum modes
    check(formatSignalValue("0000", 4, ValueFormat::Auto, &opEnum) == "ADD", "enum Auto ADD");
    check(formatSignalValue("0001", 4, ValueFormat::Enum, &opEnum) == "SUB", "enum explicit SUB");
    check(formatSignalValue("0011", 4, ValueFormat::Auto, &opEnum) == "XOR", "enum Auto XOR");

    // Same signal viewed in Hex, Binary, Unsigned, Signed
    check(formatSignalValue("1111", 4, ValueFormat::Hex, &opEnum) == "0xF", "4-bit hex");
    check(formatSignalValue("1010", 4, ValueFormat::Binary, &opEnum) == "4'b1010", "4-bit binary");
    check(formatSignalValue("1111", 4, ValueFormat::UnsignedDecimal) == "15", "4-bit unsigned dec");
    check(formatSignalValue("1111", 4, ValueFormat::SignedDecimal) == "-1", "4-bit signed dec");
    check(formatSignalValue("1000", 4, ValueFormat::SignedDecimal) == "-8", "4-bit signed min");

    // 4-state x / z handling
    check(formatSignalValue("01x0", 4, ValueFormat::Binary) == "4'b01x0", "binary preserves x");
    check(formatSignalValue("xxxx", 4, ValueFormat::Hex).find('X') != std::string::npos, "hex preserves X");

    // Arbitrary width (> 64 bits): 72-bit value = 1 << 68 -> 0x100000000000000000
    std::string bits72 = "0001" + std::string(68, '0');
    check(formatSignalValue(bits72, 72, ValueFormat::Hex) == "0x100000000000000000", "72-bit hex");
    check(formatSignalValue(bits72, 72, ValueFormat::UnsignedDecimal) == "295147905179352825856",
          "72-bit unsigned decimal");

    // SV literal parsing used by SlangFrontend
    check(parseSvLiteral("4'b0101") == 5, "parseSvLiteral binary");
    check(parseSvLiteral("8'hA5") == 0xA5, "parseSvLiteral hex");
    check(parseSvLiteral("32'sd12") == 12, "parseSvLiteral signed decimal");

    pass("ValueFormatter (Enums, Hex, Binary, Dec, Signed, >64-bit, X/Z)");
}

// -----------------------------------------------------------------------------
// Test 3: Requirement #1 (Generate SystemVerilog RTL + TB from Diagram)
//         + elaborate generated RTL with slang + simulate with Verilator!
// -----------------------------------------------------------------------------
void testGenerateRtlAndSimulate(const fs::path& tmpRoot) {
    Diagram d;
    d.topModule = "mini_pipe";
    d.clockName = "clk";
    d.resetName = "rst_n";
    d.resetActiveLow = true;

    InterfaceDef stream;
    stream.name = "byte_stream";
    stream.clock = "clk";
    stream.reset = "rst_n";
    stream.signals = {
        {"valid", PortDir::Output, 1, ""},
        {"ready", PortDir::Input,  1, ""},
        {"data",  PortDir::Output, 8, ""},
    };
    d.interfaces.push_back(stream);

    d.blocks.push_back({"b_src", BlockKind::Module, "src_mod", "u_src", 1, "", "", 100, 100, 180, 90, {}, BlockShape::Rectangle, "", "", std::nullopt});
    d.blocks.push_back({"b_dst", BlockKind::Module, "dst_mod", "u_dst", 1, "", "", 400, 100, 180, 90, {}, BlockShape::Rectangle, "", "", std::nullopt});
    d.blocks.push_back({"p_out", BlockKind::OutputPin, "", "result", 8, "", "", 700, 120, 120, 40, {}, BlockShape::Rectangle, "", "", std::nullopt});

    DiagramWire wIf;
    wIf.id = "w_stream";
    wIf.sourceBlockId = "b_src";
    wIf.targetBlockId = "b_dst";
    wIf.sourcePort = "out_if";
    wIf.targetPort = "in_if";
    wIf.kind = WireKind::Interface;
    wIf.signalName = "u_byte_stream";
    wIf.interfaceName = "byte_stream";
    d.wires.push_back(wIf);

    DiagramWire wOut;
    wOut.id = "w_res";
    wOut.sourceBlockId = "b_dst";
    wOut.targetBlockId = "p_out";
    wOut.sourcePort = "result";
    wOut.kind = WireKind::Signal;
    wOut.signalName = "result";
    wOut.width = 8;
    d.wires.push_back(wOut);

    const fs::path outDir = tmpRoot / "gen_rtl";
    GenerateOptions genOpts;
    genOpts.outputDir = outDir.string();
    genOpts.generateTestbench = true;
    genOpts.overwriteExisting = false;

    auto gen = generateRtlFromDiagram(d, genOpts);
    check(gen.ok, "generateRtlFromDiagram failed: " + gen.error);
    check(gen.writtenFiles.size() >= 5, "expected interface + 2 modules + top + tb files");

    // Re-running with overwriteExisting=false must preserve all existing files.
    auto gen2 = generateRtlFromDiagram(d, genOpts);
    check(gen2.ok, "second generate call failed");
    check(gen2.writtenFiles.empty(), "overwriteExisting=false should not overwrite files");
    check(gen2.skippedFiles.size() == gen.writtenFiles.size(), "all files should be skipped");

    // Verify slang can elaborate the generated design cleanly.
    std::vector<std::string> rtlOnly;
    for (const auto& f : gen.writtenFiles) {
        if (fs::path(f).filename().string().rfind("tb_", 0) != 0) {
            rtlOnly.push_back(f);
        }
    }
    ElaborateOptions elabOpts;
    elabOpts.topModule = "mini_pipe";
    elabOpts.sourceFiles = rtlOnly;
    auto elab = elaborateRtlWithSlang(elabOpts);
    check(elab.ok, "slang failed on generated RTL: " + elab.diagnostics);

    // Generated RTL must match the originating diagram with zero mismatches!
    auto findings = checkDiagramAgainstRtl(d, elab.design);
    if (!findings.empty()) {
        for (const auto& f : findings) {
            std::cerr << "  unexpected finding [" << f.code << "]: " << f.message << "\n";
        }
    }
    check(findings.empty(), "generated RTL should have 0 mismatches against its own diagram");

    // Verify Verilator compiles and simulates the generated testbench and dumps VCD.
    SimOptions simOpts;
    simOpts.topTestbench = "tb_mini_pipe";
    simOpts.sourceFiles = gen.writtenFiles;
    simOpts.workDir = (tmpRoot / "gen_sim").string();
    auto sim = runVerilatorSimulation(simOpts);
    check(sim.ok, "Verilator simulation of generated TB failed:\n" + sim.outputLog);
    check(!sim.vcdPath.empty() && fs::exists(sim.vcdPath), "expected generated VCD file");

    pass("Req #1: Diagram -> SV RTL & TB generation (elaborates with slang + runs in Verilator)");
}

// -----------------------------------------------------------------------------
// Test 4: Requirement #2 (Existing RTL -> Diagram) + Requirement #5 (Mismatch Checker)
//         tested against the repository's real `examples/pipe` design!
// -----------------------------------------------------------------------------
void testImportPipeAndMismatchChecker() {
    const fs::path pipeRtl = fs::path(CIRCUS_REPO_ROOT) / "examples/pipe/rtl";
    if (!fs::exists(pipeRtl)) {
        std::cout << "[SKIP] examples/pipe not found at " << pipeRtl << "\n";
        return;
    }

    ElaborateOptions opts;
    opts.topModule = "pipe";
    opts.sourceFiles = {
        (pipeRtl / "stream.sv").string(),
        (pipeRtl / "producer.sv").string(),
        (pipeRtl / "filter.sv").string(),
        (pipeRtl / "consumer.sv").string(),
        (pipeRtl / "pipe.sv").string(),
    };

    ElaborateOptions withoutSlang = opts;
    withoutSlang.slangBinary = "circus-no-such-slang";
    const ElaborateResult missing = elaborateRtlWithSlang(withoutSlang);
    check(!missing.ok && missing.slangMissing, "a slang that cannot be started must be reported as missing");

    auto elab = elaborateRtlWithSlang(opts);
    check(elab.ok, "slang failed on examples/pipe: " + elab.diagnostics);
    check(!elab.slangMissing, "a slang that ran is not missing");

    Diagram imported = diagramFromRtl(elab.design, "pipe");
    check(imported.topModule == "pipe", "imported topModule == pipe");
    check(imported.blocks.size() == 4, "pipe should have 3 modules + 1 output pin (total)");
    check(imported.wires.size() == 3, "pipe should have 2 interface wires + 1 output wire");

    // Check that every Module block has a valid source file+line for IDE jump (Req #4).
    for (const auto& b : imported.blocks) {
        if (b.kind == BlockKind::Module) {
            check(b.source.isValid(), "module " + b.instanceName + " missing source file:line");
        }
    }

    // Clean check: imported diagram vs its RTL must produce 0 findings.
    auto cleanFindings = checkDiagramAgainstRtl(imported, elab.design);
    if (!cleanFindings.empty()) {
        for (const auto& f : cleanFindings) {
            std::cerr << "  unexpected pipe finding [" << f.code << "]: " << f.message << "\n";
        }
    }
    check(cleanFindings.empty(), "imported pipe diagram should match RTL cleanly");

    // Deliberately break the diagram: remove one wire, add an extra bogus module,
    // and corrupt a pin's bit width -> MismatchChecker MUST catch all three!
    Diagram broken = imported;
    broken.wires.pop_back();
    broken.blocks.push_back({"b_ghost", BlockKind::Module, "ghost", "u_ghost", 1, "", "", 0, 0, 180, 90, {}, BlockShape::Rectangle, "", "", std::nullopt});
    for (auto& b : broken.blocks) {
        if (b.kind == BlockKind::OutputPin && b.instanceName == "total") {
            b.width = 8; // RTL has 16 bits!
        }
    }

    auto brokenFindings = checkDiagramAgainstRtl(broken, elab.design);
    bool sawMissingInstance = false;
    bool sawExtraConn = false;
    bool sawWidthMismatch = false;
    for (const auto& f : brokenFindings) {
        if (f.code == "missing-instance") sawMissingInstance = true;
        if (f.code == "extra-connection") sawExtraConn = true;
        if (f.code == "width-mismatch")   sawWidthMismatch = true;
    }
    check(sawMissingInstance, "checker must detect missing-instance (u_ghost)");
    check(sawExtraConn,       "checker must detect extra-connection (deleted wire)");
    check(sawWidthMismatch,   "checker must detect width-mismatch (total 8 vs 16)");

    pass("Req #2 & #5: Import examples/pipe from RTL + MismatchChecker catches all injected bugs");
}

// -----------------------------------------------------------------------------
// Test 5: Requirement #3 & #6 (Real Verilator ALU Enum simulation -> cycle-by-cycle
//         waveform playback decoding ALU_OP as "ADD", "SUB", "AND", "XOR"!)
// -----------------------------------------------------------------------------
void testAluEnumCyclePlayback(const fs::path& tmpRoot) {
    const fs::path dir = tmpRoot / "alu_enum";
    const fs::path pkgFile = dir / "alu_pkg.sv";
    const fs::path aluFile = dir / "alu.sv";
    const fs::path topFile = dir / "alu_top.sv";
    const fs::path tbFile  = dir / "tb_alu_top.sv";

    writeTextFile(pkgFile, R"(
package alu_pkg;
  typedef enum logic [1:0] {
    ADD = 2'd0,
    SUB = 2'd1,
    AND = 2'd2,
    XOR = 2'd3
  } alu_op_t;
endpackage
)");

    writeTextFile(aluFile, R"(
module alu (
  input  logic clk,
  input  alu_pkg::alu_op_t op,
  input  logic [7:0] a,
  input  logic [7:0] b,
  output logic [7:0] y
);
  always_ff @(posedge clk) begin
    case (op)
      alu_pkg::ADD: y <= a + b;
      alu_pkg::SUB: y <= a - b;
      alu_pkg::AND: y <= a & b;
      alu_pkg::XOR: y <= a ^ b;
    endcase
  end
endmodule
)");

    writeTextFile(topFile, R"(
module alu_top (
  input  logic clk,
  input  alu_pkg::alu_op_t alu_op,
  input  logic [7:0] a,
  input  logic [7:0] b,
  output logic [7:0] y
);
  alu u_alu (.clk(clk), .op(alu_op), .a(a), .b(b), .y(y));
endmodule
)");

    writeTextFile(tbFile, R"(
`timescale 1ns/1ps
module tb_alu_top;
  logic clk = 1'b0;
  always #5 clk = ~clk;

  alu_pkg::alu_op_t alu_op = alu_pkg::ADD;
  logic [7:0] a = 8'd10;
  logic [7:0] b = 8'd3;
  logic [7:0] y;

  alu_top dut (.clk(clk), .alu_op(alu_op), .a(a), .b(b), .y(y));

  initial begin
    $dumpfile("tb_alu_top.vcd");
    $dumpvars(0, tb_alu_top);
    @(negedge clk); alu_op = alu_pkg::ADD;
    @(negedge clk); alu_op = alu_pkg::SUB;
    @(negedge clk); alu_op = alu_pkg::AND;
    @(negedge clk); alu_op = alu_pkg::XOR;
    @(negedge clk);
    $finish;
  end
endmodule
)");

    // 1. Elaborate with slang and confirm enum values were extracted automatically.
    ElaborateOptions elabOpts;
    elabOpts.topModule = "alu_top";
    elabOpts.sourceFiles = {pkgFile.string(), aluFile.string(), topFile.string()};
    auto elab = elaborateRtlWithSlang(elabOpts);
    check(elab.ok, "slang failed on alu_enum: " + elab.diagnostics);

    const EnumDef* opEnum = elab.design.findEnum("alu_op_t");
    check(opEnum != nullptr, "slang should extract alu_op_t EnumDef");
    check(opEnum->lookup(0) == "ADD" && opEnum->lookup(1) == "SUB" &&
          opEnum->lookup(2) == "AND" && opEnum->lookup(3) == "XOR",
          "enum member names must match ADD/SUB/AND/XOR");

    // 2. Run Verilator simulation and load VCD.
    SimOptions simOpts;
    simOpts.topTestbench = "tb_alu_top";
    simOpts.sourceFiles = {pkgFile.string(), aluFile.string(), topFile.string(), tbFile.string()};
    simOpts.workDir = (dir / "sim_build").string();
    auto sim = runVerilatorSimulation(simOpts);
    check(sim.ok, "Verilator failed on tb_alu_top:\n" + sim.outputLog);

    VcdWaveform wave;
    std::string err;
    check(wave.loadFromFile(sim.vcdPath, &err), "VcdWaveform::loadFromFile failed: " + err);

    auto cycles = wave.extractClockCycles("clk");
    check(cycles.size() >= 4, "expected at least 4 rising clock edges");

    // 3. Step through clock cycles and verify ALU_OP decodes to ADD, SUB, AND, XOR!
    bool sawAdd = false, sawSub = false, sawAnd = false, sawXor = false;
    for (uint64_t t : cycles) {
        auto bits = wave.valueAtTime("alu_op", t);
        check(bits.has_value(), "alu_op should have a value at every clock edge");
        std::string label = formatSignalValue(*bits, 2, ValueFormat::Auto, opEnum);
        if (label == "ADD") sawAdd = true;
        if (label == "SUB") sawSub = true;
        if (label == "AND") sawAnd = true;
        if (label == "XOR") sawXor = true;
    }
    check(sawAdd && sawSub && sawAnd && sawXor,
          "expected to observe ADD, SUB, AND, and XOR across clock cycles");

    pass("Req #3 & #6: Verilator VCD cycle-by-cycle playback decodes ALU_OP as ADD/SUB/AND/XOR");
}

// -----------------------------------------------------------------------------
// Test 6: Requirement #4 (IDE Launcher detection & CLI flag building)
// -----------------------------------------------------------------------------
void testIdeLauncher() {
    auto ides = detectInstalledIdes();
    check(!ides.empty(), "detectInstalledIdes should always include at least System Default");

    IdeInfo vscode{"vscode", "VS Code", "code", true, "code"};
    auto vsCmd = buildIdeCommand(vscode, "/tmp/alu.sv", 42);
    check(vsCmd.size() == 3 && vsCmd[1] == "--goto" && vsCmd[2] == "/tmp/alu.sv:42",
          "VS Code command should use --goto file:line");

    IdeInfo zed{"zed", "Zed", "zed", true, "zed-editor"};
    auto zedCmd = buildIdeCommand(zed, "/tmp/alu.sv", 42);
    check(zedCmd.size() == 2 && zedCmd[1] == "/tmp/alu.sv:42",
          "Zed command should pass file:line");

    pass("Req #4: IDE Launcher detection & VS Code / Zed command formatting");
}

#ifdef __linux__
// Starts a copy of `sleep` named `binary` with DISPLAY set to `display`, and
// waits until the kernel lists it under its new name. Returns its pid.
pid_t startFakeEditor(const fs::path& binary, const std::string& display) {
    const pid_t pid = ::fork();
    check(pid >= 0, "fork failed");
    if (pid == 0) {
        ::setenv("DISPLAY", display.c_str(), 1);
        ::execl(binary.c_str(), binary.c_str(), "30", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    // Until exec finishes, /proc/<pid>/comm still shows this test's name.
    const fs::path comm = fs::path("/proc") / std::to_string(pid) / "comm";
    for (int attempt = 0; attempt < 200; ++attempt) {
        std::ifstream in(comm);
        std::string name;
        std::getline(in, name);
        if (name == binary.filename().string()) {
            return pid;
        }
        ::usleep(10 * 1000);
    }
    check(false, "fake editor did not start: " + binary.string());
    return pid;
}

void stopFakeEditor(pid_t pid) {
    ::kill(pid, SIGKILL);
    ::waitpid(pid, nullptr, 0);
}
#endif

// -----------------------------------------------------------------------------
// Test 7: an editor that is already running on another display
// -----------------------------------------------------------------------------
// The mistake this guards against: `code --goto file:line` succeeds, VS Code's
// one running instance opens the file on a VNC display, nothing appears on the
// user's screen, and Circus reports "Opened".
void testEditorOnOtherDisplay([[maybe_unused]] const fs::path& tmpRoot) {
    check(displayWithoutScreen(":50.0") == ":50", "screen number should be dropped");
    check(displayWithoutScreen(":1") == ":1", "display without a screen is unchanged");
    check(displayWithoutScreen("host.example:10.1") == "host.example:10",
          "only the part after the colon is a screen");
    check(displayWithoutScreen("wayland-0") == "wayland-0", "Wayland names are unchanged");

#ifdef __linux__
    // A stand-in editor: `sleep` under a process name nothing else uses.
    const fs::path fakeEditor = tmpRoot / "circus_fake_ed";
    fs::copy_file("/bin/sleep", fakeEditor, fs::copy_options::overwrite_existing);
    const IdeInfo ide{"fake", "Fake Editor", fakeEditor.string(), true, "circus_fake_ed"};

    // Pretend this test runs on display :986.
    const char* savedDisplay = std::getenv("DISPLAY");
    const std::string restoreDisplay = savedDisplay ? savedDisplay : "";
    ::setenv("DISPLAY", ":986", 1);

    check(otherDisplayOfRunningEditor(ide).empty(), "an editor that is not running is on no display");

    pid_t pid = startFakeEditor(fakeEditor, ":987.0");
    check(otherDisplayOfRunningEditor(ide) == ":987",
          "an editor running only on :987 must be reported from :986");
    stopFakeEditor(pid);

    pid = startFakeEditor(fakeEditor, ":986.0");
    check(otherDisplayOfRunningEditor(ide).empty(), "an editor on this display is not reported");
    stopFakeEditor(pid);

    const IdeInfo systemDefault{"system", "System Default", "xdg-open", true, ""};
    check(otherDisplayOfRunningEditor(systemDefault).empty(),
          "an editor without a known process name is never reported");

    if (savedDisplay) {
        ::setenv("DISPLAY", restoreDisplay.c_str(), 1);
    } else {
        ::unsetenv("DISPLAY");
    }
#endif
    pass("Req #4: an editor already running on another display is detected");
}

// =============================================================================
// Test 8: Testbench discovery for top-level and internal modules
// =============================================================================
void testTestbenchFinder(const fs::path& tmpRoot) {
    const fs::path proj = tmpRoot / "tb_finder_proj";
    fs::create_directories(proj / "rtl" / "units");
    fs::create_directories(proj / "tb");
    fs::create_directories(proj / "sim");
    fs::create_directories(proj / "build");

    auto writeText = [](const fs::path& p, const std::string& content) {
        std::ofstream out(p);
        out << content;
    };

    const fs::path socSv = proj / "rtl" / "soc.sv";
    const fs::path aluSv = proj / "rtl" / "units" / "alu.sv";
    const fs::path rfSv  = proj / "rtl" / "units" / "regfile.sv";
    const fs::path decSv = proj / "rtl" / "units" / "decoder.sv";
    const fs::path tbSoc = proj / "tb" / "tb_soc.sv";
    const fs::path tbAlu = proj / "tb" / "alu_tb.sv";
    const fs::path tbRf  = proj / "sim" / "tb_regfile.cpp";
    const fs::path tbDecSkipped = proj / "build" / "tb_decoder.sv";

    writeText(socSv, "module soc; endmodule\n");
    writeText(aluSv, "module alu; endmodule\n");
    writeText(rfSv,  "module regfile; endmodule\n");
    writeText(decSv, "module decoder; endmodule\n");
    writeText(tbSoc, "// Top testbench\n// comment\nmodule tb_soc;\nendmodule\n");
    writeText(tbAlu, "// ALU unit testbench\nmodule automatic alu_tb;\nendmodule\n");
    writeText(tbRf,  "// Verilator C++ harness for regfile\nint main() { return 0; }\n");
    writeText(tbDecSkipped, "module tb_decoder;\nendmodule\n");

    // 1. Direct module lookups using search dir.
    const auto socMatch = findTestbenchForModule("soc", {}, {proj.string()});
    check(socMatch.isValid(), "should find tb_soc.sv");
    check(socMatch.testbenchName == "tb_soc", "expected testbenchName tb_soc");
    check(socMatch.location.line == 3, "expected module tb_soc on line 3");

    const auto aluMatch = findTestbenchForModule("alu", {}, {proj.string()});
    check(aluMatch.isValid(), "should find alu_tb.sv");
    check(aluMatch.testbenchName == "alu_tb", "expected testbenchName alu_tb");
    check(aluMatch.location.line == 2, "expected module alu_tb on line 2");
    const fs::path savedCwd = fs::current_path();
    fs::current_path(proj);
    const auto relativeDirs = deriveSearchDirsFromSource("rtl/units/alu.sv");
    fs::current_path(savedCwd);
    check(findTestbenchForModule("alu", {}, relativeDirs).isValid(),
          "relative rtl/units paths must include the project's sibling tb directory");

    const auto rfMatch = findTestbenchForModule("regfile", {}, {proj.string()});
    check(rfMatch.isValid(), "should find Verilator C++ tb_regfile.cpp");
    check(rfMatch.location.line == 1, "C++ testbench should default to line 1");

    const auto decMatch = findTestbenchForModule("decoder", {}, {proj.string()});
    check(!decMatch.isValid(), "testbenches inside build/ must be skipped");

    const auto combMatch = findTestbenchForModule("always_comb", {}, {proj.string()});
    check(!combMatch.isValid(), "synthetic always_comb blocks have no testbench");

    // 2. Diagram-level discovery using only linked block sources (no rtlFiles
    //    or extraSearchDirs): walks up from rtl/units/ to find sibling tb/ and sim/.
    Diagram diag;
    diag.topModule = "soc";
    auto addMod = [&](const std::string& id, const std::string& mod, const std::string& inst,
                      const fs::path& src) {
        DiagramBlock b;
        b.id = id;
        b.kind = BlockKind::Module;
        b.moduleName = mod;
        b.instanceName = inst;
        b.source = {src.string(), 1};
        diag.blocks.push_back(b);
    };
    addMod("b_alu1", "alu", "u_alu0", aluSv);
    addMod("b_alu2", "alu", "u_alu1", aluSv); // duplicate module type
    addMod("b_rf",   "regfile", "u_rf", rfSv);
    addMod("b_dec",  "decoder", "u_dec", decSv);
    addMod("b_comb", "always_comb", "always_comb_0", socSv);

    const auto all = findTestbenchesForDiagram(diag, {}, {});
    check(all.size() == 3, "expected 3 testbenches (top soc + internal alu, regfile)");
    check(all[0].isTopLevel && all[0].moduleName == "soc" && all[0].location.line == 3,
          "first match should be top-level soc");
    check(!all[1].isTopLevel && all[1].moduleName == "alu" && all[1].location.line == 2,
          "second match should be internal alu (sorted)");
    check(!all[2].isTopLevel && all[2].moduleName == "regfile",
          "third match should be internal regfile (sorted)");

    pass("TestbenchFinder: top-level and internal SV/C++ testbenches discovered deterministically");
}

void testMismatchCheckerAllRules() {
    // Build a synthetic RtlDesign with one top module, one interface, one
    // submodule instance, and two top ports so we can deterministically trigger
    // all remaining finding codes: module-type-mismatch, port-dir-mismatch,
    // interface-mismatch, and extra-top-port.
    RtlDesign rtl;
    rtl.topModule = "top";

    auto makePort = [](const std::string& name, PortDir dir, int width,
                       bool isIface = false, const std::string& iface = "",
                       const std::string& modport = "") {
        RtlPort p;
        p.name = name;
        p.dir = dir;
        p.width = width;
        p.isInterface = isIface;
        p.interfaceName = iface;
        p.modportName = modport;
        return p;
    };
    auto makeConn = [](const std::string& portName, const std::string& netName,
                       PortDir dir, int width, bool isIface = false,
                       const std::string& iface = "", const std::string& modport = "") {
        RtlConnection c;
        c.portName = portName;
        c.netName = netName;
        c.dir = dir;
        c.width = width;
        c.isInterface = isIface;
        c.interfaceName = iface;
        c.modportName = modport;
        return c;
    };

    RtlModule sub;
    sub.name = "worker";
    sub.ports.push_back(makePort("in_a", PortDir::Input, 8));
    sub.ports.push_back(makePort("bus", PortDir::Inout, 1, true, "stream_if", "target"));

    RtlModule top;
    top.name = "top";
    top.ports.push_back(makePort("clk", PortDir::Input, 1));
    top.ports.push_back(makePort("din", PortDir::Input, 8));
    top.ports.push_back(makePort("dout", PortDir::Output, 8));

    RtlInstance inst;
    inst.instanceName = "u_work";
    inst.moduleName = "worker";
    inst.connections.push_back(makeConn("in_a", "din", PortDir::Input, 8));
    inst.connections.push_back(makeConn("bus", "u_bus", PortDir::Inout, 1, true, "stream_if", "target"));
    top.instances.push_back(inst);

    rtl.modules.push_back(top);
    rtl.modules.push_back(sub);

    const Diagram clean = diagramFromRtl(rtl);
    check(checkDiagramAgainstRtl(clean, rtl).empty(),
          "clean diagramFromRtl should produce zero findings");

    auto hasCode = [](const std::vector<Finding>& findings, const std::string& code) {
        for (const auto& f : findings) {
            if (f.code == code) return true;
        }
        return false;
    };

    // 1. module-type-mismatch
    {
        Diagram mutated = clean;
        for (auto& b : mutated.blocks) {
            if (b.instanceName == "u_work") b.moduleName = "wrong_worker";
        }
        const auto findings = checkDiagramAgainstRtl(mutated, rtl);
        check(hasCode(findings, "module-type-mismatch"),
              "expected module-type-mismatch when block moduleName differs from RTL");
    }

    // 2. port-dir-mismatch (flip din from InputPin to OutputPin)
    {
        Diagram mutated = clean;
        for (auto& b : mutated.blocks) {
            if (b.instanceName == "din") b.kind = BlockKind::OutputPin;
        }
        const auto findings = checkDiagramAgainstRtl(mutated, rtl);
        check(hasCode(findings, "port-dir-mismatch"),
              "expected port-dir-mismatch when pin direction flips");
    }

    // 3. extra-top-port (remove dout pin from diagram)
    {
        Diagram mutated = clean;
        mutated.blocks.erase(
            std::remove_if(mutated.blocks.begin(), mutated.blocks.end(),
                           [](const DiagramBlock& b) { return b.instanceName == "dout"; }),
            mutated.blocks.end());
        const auto findings = checkDiagramAgainstRtl(mutated, rtl);
        check(hasCode(findings, "extra-top-port"),
              "expected extra-top-port when RTL top port is omitted from diagram");
    }

    // 4. interface-mismatch (declare an interface wire with the wrong interface type)
    {
        Diagram mutated = clean;
        DiagramBlock src;
        src.id = "b_src";
        src.kind = BlockKind::Module;
        src.moduleName = "src_mod";
        src.instanceName = "u_src";
        mutated.blocks.push_back(src);

        RtlInstance srcInst;
        srcInst.instanceName = "u_src";
        srcInst.moduleName = "src_mod";
        srcInst.connections.push_back(
            makeConn("bus", "u_bus", PortDir::Inout, 1, true, "stream_if", "initiator"));
        RtlDesign rtl2 = rtl;
        rtl2.modules[0].instances.push_back(srcInst);

        DiagramWire iw;
        iw.id = "w_iface";
        iw.kind = WireKind::Interface;
        iw.sourceBlockId = "b_src";
        iw.sourcePort = "bus";
        iw.targetBlockId = "b_u_work";
        iw.targetPort = "bus";
        iw.interfaceName = "wrong_if";
        mutated.wires.push_back(iw);

        const auto findings = checkDiagramAgainstRtl(mutated, rtl2);
        check(hasCode(findings, "interface-mismatch"),
              "expected interface-mismatch when diagram wire interfaceName differs from RTL");
    }

    pass("MismatchChecker: module-type-mismatch, port-dir-mismatch, extra-top-port, and interface-mismatch");
}

void testHardeningAndVcdEdgeCases(const fs::path& tmpRoot) {
    // 1. RtlGenerator rejects path traversal, separators, and drive/ADS colons.
    const fs::path genDir = tmpRoot / "rtl_safe_out";
    for (const char* badName : {"../escape", "sub/mod", "sub\\mod", "C:evil", ".."}) {
        Diagram bad;
        bad.topModule = badName;
        GenerateOptions opts;
        opts.outputDir = genDir.string();
        const GenerateResult res = generateRtlFromDiagram(bad, opts);
        check(!res.ok && !res.error.empty(),
              std::string("RtlGenerator should reject unsafe topModule name: ") + badName);
    }

    // 2. VerilatorSim handles missing binary and pre-cancelled atomic flag cleanly.
    {
        SimOptions opts;
        opts.topTestbench = "tb_dummy";
        opts.sourceFiles = {(tmpRoot / "nonexistent.sv").string()};
        opts.workDir = (tmpRoot / "sim_missing").string();
        opts.verilatorBinary = "no_such_verilator_binary_xyz";
        const SimResult res = runVerilatorSimulation(opts);
        check(!res.ok, "missing verilator binary should fail cleanly");
    }
    {
        std::atomic<bool> cancel{true};
        SimOptions opts;
        opts.topTestbench = "tb_dummy";
        opts.sourceFiles = {(tmpRoot / "nonexistent.sv").string()};
        opts.workDir = (tmpRoot / "sim_cancel").string();
        opts.cancelRequested = &cancel;
        const SimResult res = runVerilatorSimulation(opts);
        check(!res.ok && res.exitCode == 124,
              "pre-cancelled simulation should short-circuit with exit code 124");
    }

    // 3. VcdWaveform: aliased signals with different widths, out-of-order
    //    timestamps, >64-bit vectors, and rejecting a directory path.
    const fs::path vcdPath = tmpRoot / "edge_cases.vcd";
    {
        std::ofstream out(vcdPath);
        out << "$timescale 1 ns $end\n"
            << "$scope module tb $end\n"
            << "$var wire 1 ! clk $end\n"
            << "$var wire 8 # wide_alias [7:0] $end\n"
            << "$var wire 4 # narrow_alias $end\n"
            << "$var wire 72 $ bigbus $end\n"
            << "$var wire 30 % pc_stored [31:2] $end\n"
            << "$var wire 4 & glued[5:2] $end\n"
            << "$var wire 8 ' asc [0:7] $end\n"
            << "$upscope $end\n"
            << "$enddefinitions $end\n"
            << "#20\n"
            << "1!\n"
            << "b10100101 #\n"
            << "b111100001111000011110000111100001111000011110000111100001111000011110000 $\n"
            << "b100000000000000000000000000101 %\n"
            << "b1010 &\n"
            << "b11001010 '\n"
            << "#10\n" // Out of order!
            << "0!\n"
            << "b11 #\n"
            << "#30\n"
            << "0!\n";
    }
    VcdWaveform vcd;
    std::string err;
    check(vcd.loadFromFile(vcdPath.string(), &err), "failed to load edge_cases.vcd: " + err);
    {
        const int pcIdx = vcd.findSignalIndex("tb.pc_stored");
        check(pcIdx >= 0 && vcd.signals()[static_cast<size_t>(pcIdx)].msb == 31 &&
                  vcd.signals()[static_cast<size_t>(pcIdx)].lsb == 2,
              "separate $var [31:2] range should be preserved on VcdSignal");
        const int gluedIdx = vcd.findSignalIndex("tb.glued");
        check(gluedIdx >= 0 && vcd.signals()[static_cast<size_t>(gluedIdx)].msb == 5 &&
                  vcd.signals()[static_cast<size_t>(gluedIdx)].lsb == 2,
              "attached $var [5:2] range should be preserved on VcdSignal");
        const int ascIdx = vcd.findSignalIndex("tb.asc");
        check(ascIdx >= 0 && vcd.signals()[static_cast<size_t>(ascIdx)].msb == 0 &&
                  vcd.signals()[static_cast<size_t>(ascIdx)].lsb == 7,
              "ascending $var [0:7] range should be preserved on VcdSignal");

        // Packed bit-slice extraction across standard [7:0], non-zero-LSB [31:2],
        // and ascending [0:7] vectors, plus out-of-bounds rejection.
        // wide_alias @ t=20 is 10100101 ([7:0]): [7:4]=1010, [3:0]=0101, [2]=1, [1]=0
        check(vcd.valueAtTime("tb.wide_alias[7:4]", 20) == std::string("1010"),
              "bit-slice [7:4] should extract upper nibble");
        check(vcd.valueAtTime("tb.wide_alias[2]", 20) == std::string("1"),
              "single-bit slice [2] should extract bit 2");
        check(vcd.valueAtTime("tb.wide_alias[1]", 20) == std::string("0"),
              "single-bit slice [1] should extract bit 1");
        // pc_stored [31:2] @ t=20 is 1000...000101 (msb=31 -> '1', lsb=2 -> '1', bit 3 -> '0', bit 4 -> '1')
        check(vcd.valueAtTime("tb.pc_stored[31:30]", 20) == std::string("10"),
              "non-zero-LSB [31:2] slice [31:30] should index from msb=31");
        check(vcd.valueAtTime("tb.pc_stored[4:2]", 20) == std::string("101"),
              "non-zero-LSB [31:2] slice [4:2] should extract rightmost 3 bits");
        check(!vcd.resolveSignalInScope("tb.pc_stored[1:0]").has_value(),
              "out-of-range slice [1:0] on [31:2] signal must be rejected");
        check(!vcd.resolveSignalInScope("tb.wide_alias[8:4]").has_value(),
              "out-of-range slice [8:4] on [7:0] signal must be rejected");
        // asc [0:7] @ t=20 is 11001010: [0:3]=1100, [4:7]=1010, [5]=0
        check(vcd.valueAtTime("tb.asc[0:3]", 20) == std::string("1100"),
              "ascending [0:7] slice [0:3] should extract leftmost 4 bits");
        check(vcd.valueAtTime("tb.asc[5]", 20) == std::string("0"),
              "ascending [0:7] single-bit slice [5] should extract bit 5");
    }
    check(vcd.valueAtTime("tb.wide_alias", 10) == std::string("00000011"),
          "wide alias at t=10 should zero-extend to 8 bits");
    check(vcd.valueAtTime("tb.narrow_alias", 10) == std::string("0011"),
          "narrow alias at t=10 should slice to 4 bits");
    check(vcd.valueAtTime("tb.wide_alias", 20) == std::string("10100101"),
          "wide alias at t=20 should match full 8 bits");
    check(vcd.valueAtTime("tb.narrow_alias", 20) == std::string("0101"),
          "narrow alias at t=20 should keep low 4 bits");
    const auto bigVal = vcd.valueAtTime("tb.bigbus", 20);
    check(bigVal.has_value() && bigVal->size() == 72,
          "72-bit VCD signal should preserve all 72 bits");
    const auto cycles = vcd.extractClockCycles("clk", true);
    check(cycles.size() == 1 && cycles[0] == 20,
          "out-of-order VCD should still detect rising edge at t=20");
    check(vcd.extractClockCycles("clk", false) == std::vector<uint64_t>{30} &&
              vcd.valueAtTime("clk", 30) == "0",
          "identical values at t=10 and t=30 surround a different value at t=20");

    const std::string header = "$var wire 1 ! clk $end\n$enddefinitions $end\n";
    writeTextFile(vcdPath, header + "$dumpvars 0! $end\n");
    check(vcd.loadFromFile(vcdPath.string(), &err) && vcd.timestamps() == std::vector<uint64_t>{0} &&
              vcd.valueAtTime("clk", 0) == "0", "dumpvars without an explicit #0 needs a playback frame");
    writeTextFile(vcdPath, header + "#0 0! #20 0! #10 1! #20 1! #30 0!\n");
    check(vcd.loadFromFile(vcdPath.string(), &err) &&
              vcd.extractClockCycles() == std::vector<uint64_t>{10} &&
              vcd.extractClockCycles("clk", false) == std::vector<uint64_t>{30},
          "only settled clock values count after sorting repeated timestamps");
    for (const char* tail : {"b1010", "b", "#", "0", "1", "x", "Z"}) {
        writeTextFile(vcdPath, header + "#0 0! #10 1! " + tail);
        check(vcd.loadFromFile(vcdPath.string(), &err) && vcd.extractClockCycles() == std::vector<uint64_t>{10},
              "a truncated final token must leave completed waveform samples available");
    }
    for (const std::string& invalid : {header + "b2 !", header + "b1", header + "#", header + "1",
                                       header + "#0 0! # #10 1!", header + "#0 0! x 1!",
                                       std::string("$var wire 2147483648 ! data $end\n$enddefinitions $end")}) {
        writeTextFile(vcdPath, invalid);
        check(!vcd.loadFromFile(vcdPath.string(), &err) && !err.empty(),
              "malformed VCD vectors and overflowing widths must fail clearly");
    }

    VcdWaveform dirVcd;
    check(!dirVcd.loadFromFile(tmpRoot.string(), &err),
          "VcdWaveform must reject a directory path cleanly");

    pass("Hardening & VCD edge cases: safe RTL paths, cancel/missing Verilator, aliased/72-bit/out-of-order VCD");
}

void testNestedModuleSupport(const fs::path& tmpRoot) {
    const fs::path nestedDir = tmpRoot / "nested_modules";
    fs::create_directories(nestedDir / "sub");

    // 1. childDiagram JSON round-trip & block classification helpers.
    Diagram parent;
    parent.topModule = "core_tile";
    {
        DiagramBlock b;
        b.id = "b_core";
        b.kind = BlockKind::Module;
        b.moduleName = "datapath";
        b.instanceName = "core";
        b.childDiagram = "sub/custom_dp.circus.json";
        parent.blocks.push_back(b);
    }
    {
        DiagramBlock comb;
        comb.id = "b_comb";
        comb.kind = BlockKind::Module;
        comb.moduleName = "always_comb";
        comb.instanceName = "mux_logic";
        parent.blocks.push_back(comb);
    }
    {
        DiagramBlock pin;
        pin.id = "p_in";
        pin.kind = BlockKind::InputPin;
        pin.instanceName = "irq";
        parent.blocks.push_back(pin);
    }

    const fs::path parentFile = nestedDir / "core_tile.circus.json";
    std::string err;
    check(saveDiagramToFile(parent, parentFile.string(), &err),
          "save parent diagram failed: " + err);
    Diagram reloaded;
    check(loadDiagramFromFile(parentFile.string(), reloaded, &err),
          "load parent diagram failed: " + err);
    check(reloaded.blocks.size() == 3, "reloaded block count mismatch");
    check(reloaded.blocks[0].childDiagram == "sub/custom_dp.circus.json",
          "childDiagram must round-trip through JSON");
    check(isSubmoduleBlock(reloaded.blocks[0]), "normal module should be a submodule");
    check(!isSubmoduleBlock(reloaded.blocks[1]) && isInlineProcessBlock(reloaded.blocks[1]),
          "always_comb must be classified as inline process, not submodule");
    check(!isSubmoduleBlock(reloaded.blocks[2]), "pins are not submodules");

    // 2. Subdiagram resolution order: explicit > sibling <module> > sibling <instance>.
    Diagram stub;
    stub.topModule = "datapath";
    const fs::path explicitFile = nestedDir / "sub" / "custom_dp.circus.json";
    const fs::path siblingModFile = nestedDir / "datapath.circus.json";
    const fs::path siblingInstFile = nestedDir / "core.circus.json";
    check(saveDiagramToFile(stub, explicitFile.string(), &err), "save explicit subdiagram failed");
    check(saveDiagramToFile(stub, siblingModFile.string(), &err), "save sibling module subdiagram failed");
    check(saveDiagramToFile(stub, siblingInstFile.string(), &err), "save sibling instance subdiagram failed");

    check(resolveChildDiagramPath(reloaded.blocks[0], parentFile.string()) ==
              fs::weakly_canonical(explicitFile).string(),
          "explicit childDiagram must take priority over sibling files");
    const fs::path savedCwd = fs::current_path();
    fs::current_path(nestedDir);
    const std::string childPath = resolveChildDiagramPath(reloaded.blocks[0], parentFile.filename().string());
    fs::current_path(savedCwd);
    check(childPath == fs::weakly_canonical(explicitFile).string(),
          "a bare parent filename should resolve child diagrams from the working directory");

    DiagramBlock siblingModBlock = reloaded.blocks[0];
    siblingModBlock.childDiagram.clear();
    check(resolveChildDiagramPath(siblingModBlock, parentFile.string()) ==
              fs::weakly_canonical(siblingModFile).string(),
          "sibling <moduleName>.circus.json should auto-resolve");

    fs::remove(siblingModFile);
    check(resolveChildDiagramPath(siblingModBlock, parentFile.string()) ==
              fs::weakly_canonical(siblingInstFile).string(),
          "sibling <instanceName>.circus.json should resolve when module file is absent");

    // Must never resolve to the parent diagram itself or escape via path traversal.
    DiagramBlock selfBlock;
    selfBlock.id = "b_self";
    selfBlock.kind = BlockKind::Module;
    selfBlock.moduleName = "core_tile";
    selfBlock.instanceName = "core_tile";
    check(resolveChildDiagramPath(selfBlock, parentFile.string()).empty(),
          "resolveChildDiagramPath must not resolve to the parent file itself");

    DiagramBlock evilBlock;
    evilBlock.id = "b_evil";
    evilBlock.kind = BlockKind::Module;
    evilBlock.moduleName = "../nested_modules/core";
    evilBlock.instanceName = "..";
    check(resolveChildDiagramPath(evilBlock, parentFile.string()).empty(),
          "resolveChildDiagramPath must reject path separators in module/instance names");
    check(resolveChildDiagramPath(reloaded.blocks[1], parentFile.string()).empty(),
          "inline always_comb block must never resolve a child diagram");

    // 3. Scoped VCD lookup across multiple instances of the same submodule.
    const fs::path vcdPath = nestedDir / "multi_inst.vcd";
    {
        std::ofstream f(vcdPath);
        f << "$timescale 1ns $end\n"
          << "$scope module tb $end\n"
          << "  $scope module dut $end\n"
          << "    $var wire 1 ! clk $end\n"
          << "    $scope module core_a $end\n"
          << "      $var wire 8 \" only_a $end\n"
          << "      $scope module u_alu $end\n"
          << "        $var wire 8 # res $end\n"
          << "      $upscope $end\n"
          << "    $upscope $end\n"
          << "    $scope module core_b $end\n"
          << "      $scope module u_alu $end\n"
          << "        $var wire 8 $ res $end\n"
          << "      $upscope $end\n"
          << "    $upscope $end\n"
          << "  $upscope $end\n"
          << "$upscope $end\n"
          << "$enddefinitions $end\n"
          << "#0\n"
          << "0!\n"
          << "b10101010 \"\n"
          << "b00010001 #\n"
          << "b00100010 $\n"
          << "#10\n"
          << "1!\n";
    }
    VcdWaveform vcd;
    check(vcd.loadFromFile(vcdPath.string(), &err), "load multi_inst.vcd failed: " + err);
    check(vcd.hasScope("core_a") && vcd.hasScope("core_b") && vcd.hasScope("core_a.u_alu"),
          "hasScope should detect nested instance scopes");
    check(!vcd.hasScope("core"), "hasScope must respect dot boundaries ('core' != 'core_a')");

    const int resA = vcd.findSignalIndexInScope("u_alu.res", "core_a");
    const int resB = vcd.findSignalIndexInScope("u_alu.res", "core_b");
    check(resA >= 0 && vcd.valueAtTime(resA, 10) == std::string("00010001"),
          "scoped lookup in core_a should return core_a.u_alu.res (0x11)");
    check(resB >= 0 && vcd.valueAtTime(resB, 10) == std::string("00100010"),
          "scoped lookup in core_b should return core_b.u_alu.res (0x22)");

    const int deepA = vcd.findSignalIndexInScope("res", "core_a.u_alu");
    const int deepB = vcd.findSignalIndexInScope("res", "core_b.u_alu");
    check(deepA == resA && deepB == resB,
          "two-level scope lookup should match exact leaf signal");

    check(vcd.findSignalIndexInScope("only_a", "core_a") >= 0,
          "only_a should be found in core_a");
    check(vcd.findSignalIndexInScope("only_a", "core_b") == -1,
          "scoped lookup in existing core_b must NOT leak core_a's signal");
    check(vcd.findSignalIndexInScope("res", "unrelated_unit_scope") >= 0,
          "when scope is absent from a unit-level VCD, fallback should still resolve");

    // 4. Multi-level SystemVerilog elaboration + child diagramFromRtl().
    const fs::path svPath = nestedDir / "hierarchy.sv";
    {
        std::ofstream f(svPath);
        f << "module leaf_add(\n"
          << "    input  logic [7:0] a,\n"
          << "    input  logic [7:0] b,\n"
          << "    output logic [7:0] sum\n"
          << ");\n"
          << "    assign sum = a + b;\n"
          << "endmodule\n\n"
          << "module sub_core(\n"
          << "    input  logic       clk,\n"
          << "    input  logic       rst_n,\n"
          << "    input  logic [7:0] x,\n"
          << "    output logic [7:0] y\n"
          << ");\n"
          << "    leaf_add u_add (.a(x), .b(8'd1), .sum(y));\n"
          << "endmodule\n\n"
          << "module top_chip(\n"
          << "    input  logic       clk,\n"
          << "    input  logic       rst_n,\n"
          << "    input  logic [7:0] in_data,\n"
          << "    output logic [7:0] out_data\n"
          << ");\n"
          << "    sub_core u_core (.clk(clk), .rst_n(rst_n), .x(in_data), .y(out_data));\n"
          << "endmodule\n";
    }
    ElaborateOptions opts;
    opts.sourceFiles = {svPath.string()};
    opts.topModule = "top_chip";
    const ElaborateResult elab = elaborateRtlWithSlang(opts);
    check(elab.ok, "multi-level slang elaboration failed: " + elab.diagnostics);
    check(elab.design.findModule("top_chip") != nullptr &&
              elab.design.findModule("sub_core") != nullptr &&
              elab.design.findModule("leaf_add") != nullptr,
          "slang should elaborate all 3 hierarchy levels");
    const Diagram childDiag = diagramFromRtl(elab.design, "sub_core");
    check(childDiag.topModule == "sub_core", "child diagram topModule should be sub_core");
    bool foundUAdd = false;
    for (const DiagramBlock& b : childDiag.blocks) {
        if (b.kind == BlockKind::Module && b.instanceName == "u_add" && b.moduleName == "leaf_add") {
            foundUAdd = true;
        }
    }
    check(foundUAdd, "diagramFromRtl(design, 'sub_core') should contain u_add (leaf_add)");

    pass("Nested module support: childDiagram IO, resolution order, scoped VCD lookup, multi-level RTL");
}

void testFsmGeneratorEndToEnd(const fs::path& tmpRoot) {
    // 1. Build a cache-controller-style FSM with Moore + conditional Mealy outputs,
    //    transition priorities, and unconditional transitions.
    FsmSpec fsm;
    fsm.stateTypeName       = "cache_state_t";
    fsm.encoding            = FsmEncoding::OneHot;
    fsm.resetKind           = FsmResetKind::Async;
    fsm.exposeStatePort     = true;
    fsm.showOutputsOnStates = true;
    fsm.resetStateId        = "st_idle";

    fsm.inputs = {
        {"req",   PortDir::Input, 1, "", ""},
        {"dwait", PortDir::Input, 1, "", ""},
        {"dirty", PortDir::Input, 1, "", ""},
    };
    fsm.outputs = {
        {"mem_ren", PortDir::Output, 1, "", "1'b0"},
        {"mem_wen", PortDir::Output, 1, "", "1'b0"},
        {"done",    PortDir::Output, 1, "", "1'b0"},
        {"op_code", PortDir::Output, 2, "", "2'd0"},
    };

    fsm.states = {
        {"st_idle",  "IDLE",   "",        0.0,   0.0, 56.0, {}},
        {"st_fill0", "FILL_0", "#1b3a2b", 220.0, 0.0, 56.0, {
            {"mem_ren", "1'b1", ""},
            {"op_code", "2'd1", ""},
            {"done",    "1'b1", "!dwait"}, // Conditional Mealy output inside state
        }},
        {"st_wb0",   "WB_0",   "#423118", 220.0, 180.0, 56.0, {
            {"mem_wen", "1'b1", ""},
            {"op_code", "2'd2", ""},
        }},
        {"st_done",  "DONE",   "#332544", 440.0, 90.0, 56.0, {
            {"done",    "1'b1", ""},
            {"op_code", "2'd3", ""},
        }},
    };

    fsm.transitions = {
        {"tr_1", "st_idle",  "st_wb0",   "req && dirty",  0, 0.0, 0.0, {}},
        {"tr_2", "st_idle",  "st_fill0", "req && !dirty", 1, 0.0, 0.0, {}},
        {"tr_3", "st_wb0",   "st_fill0", "!dwait",        0, 0.0, 0.0, {}},
        {"tr_4", "st_fill0", "st_done",  "!dwait",        0, 0.0, 0.0, {}},
        {"tr_5", "st_done",  "st_idle",  "",              0, 0.0, 0.0, {}}, // Unconditional return
    };

    // Check encoding widths and values across Binary, OneHot, and Gray.
    check(fsmStateBitWidth(fsm) == 4, "4-state OneHot FSM must be 4 bits");
    check(fsmStateEncodingValue(fsm, 0) == 1 && fsmStateEncodingValue(fsm, 3) == 8,
          "OneHot encoding values should be powers of two");
    {
        FsmSpec binFsm = fsm;
        binFsm.encoding = FsmEncoding::Binary;
        check(fsmStateBitWidth(binFsm) == 2, "4-state Binary FSM must be 2 bits");
        check(fsmStateEncodingValue(binFsm, 2) == 2, "Binary encoding value mismatch");

        FsmSpec grayFsm = fsm;
        grayFsm.encoding = FsmEncoding::Gray;
        check(fsmStateBitWidth(grayFsm) == 2, "4-state Gray FSM must be 2 bits");
        check(fsmStateEncodingValue(grayFsm, 2) == 3 && fsmStateEncodingValue(grayFsm, 3) == 2,
              "Gray encoding values for indices 2,3 should be 3,2");
    }

    // Check validation passes cleanly on valid FSM and catches deliberate errors/warnings.
    {
        const FsmValidationResult okVal = validateFsm(fsm);
        check(okVal.ok && okVal.diagnostics.empty(), "valid FSM should produce zero diagnostics");

        FsmSpec bad = fsm;
        bad.states.push_back({"st_dup", "IDLE", "", 0, 0, 50, {}}); // duplicate + unreachable
        bad.transitions.push_back({"tr_shadow", "st_done", "st_wb0", "req", 1, 0, 0, {}});
        const FsmValidationResult badVal = validateFsm(bad);
        check(!badVal.ok, "FSM with duplicate state name must fail validation");
        auto hasDiag = [&](const std::string& code) {
            return std::any_of(badVal.diagnostics.begin(), badVal.diagnostics.end(),
                               [&](const FsmDiagnostic& d) { return d.code == code; });
        };
        check(hasDiag("duplicate-state-name"), "expected duplicate-state-name diagnostic");
        check(hasDiag("unreachable-state"),    "expected unreachable-state warning");
        check(hasDiag("shadowed-transition"),  "expected shadowed-transition warning");

        // Reserved SV keyword & sanitized-name collision checks.
        FsmSpec kwFsm = fsm;
        kwFsm.states.push_back({"st_kw", "default", "", 0, 0, 50, {}});
        kwFsm.states.push_back({"st_c1", "A B", "", 0, 0, 50, {}});
        kwFsm.states.push_back({"st_c2", "A-B", "", 0, 0, 50, {}});
        const FsmValidationResult kwVal = validateFsm(kwFsm);
        check(!kwVal.ok, "reserved SV keyword / colliding sanitized names should fail validation");
        check(std::any_of(kwVal.diagnostics.begin(), kwVal.diagnostics.end(),
                          [](const FsmDiagnostic& d) { return d.code == "reserved-state-name"; }),
              "expected reserved-state-name diagnostic");
        DiagramBlock kwBlk;
        kwBlk.moduleName = "kw_test";
        kwBlk.fsm = kwFsm;
        const std::string kwSv = generateFsmModuleSv(Diagram{}, kwBlk);
        check(kwSv.find("ST_default") != std::string::npos &&
              kwSv.find("A_B_2") != std::string::npos,
              "generateFsmModuleSv should safely disambiguate reserved/colliding state names");
    }

    // 2. Embed the FSM inside a top-level Diagram and test `.circus.json` round-trip.
    Diagram diag;
    diag.topModule      = "cache_top";
    diag.clockName      = "clk";
    diag.resetName      = "rst_n";
    diag.resetActiveLow = true;

    auto makePin = [](const std::string& id, BlockKind kind, const std::string& name, int w) {
        DiagramBlock b;
        b.id = id;
        b.kind = kind;
        b.instanceName = name;
        b.width = w;
        return b;
    };
    diag.blocks.push_back(makePin("in_req",   BlockKind::InputPin,  "req",     1));
    diag.blocks.push_back(makePin("in_dwait", BlockKind::InputPin,  "dwait",   1));
    diag.blocks.push_back(makePin("in_dirty", BlockKind::InputPin,  "dirty",   1));
    diag.blocks.push_back(makePin("out_ren",  BlockKind::OutputPin, "mem_ren", 1));
    diag.blocks.push_back(makePin("out_wen",  BlockKind::OutputPin, "mem_wen", 1));
    diag.blocks.push_back(makePin("out_done", BlockKind::OutputPin, "done",    1));
    diag.blocks.push_back(makePin("out_op",   BlockKind::OutputPin, "op_code", 2));
    diag.blocks.push_back(makePin("out_st",   BlockKind::OutputPin, "state_o", 4));

    DiagramBlock fsmBlk;
    fsmBlk.id           = "b_fsm";
    fsmBlk.kind         = BlockKind::Module;
    fsmBlk.moduleName   = "dcache_fsm";
    fsmBlk.instanceName = "u_fsm";
    fsmBlk.shape        = BlockShape::Control;
    fsmBlk.fsm          = fsm;
    diag.blocks.push_back(fsmBlk);

    auto addWire = [&](const std::string& id, const std::string& src, const std::string& srcPort,
                       const std::string& dst, const std::string& dstPort,
                       const std::string& sig, int w) {
        DiagramWire wire;
        wire.id = id;
        wire.sourceBlockId = src;
        wire.targetBlockId = dst;
        wire.sourcePort = srcPort;
        wire.targetPort = dstPort;
        wire.signalName = sig;
        wire.width = w;
        diag.wires.push_back(wire);
    };
    addWire("w_req",   "in_req",   "",        "b_fsm",   "req",     "req",     1);
    addWire("w_dwait", "in_dwait", "",        "b_fsm",   "dwait",   "dwait",   1);
    addWire("w_dirty", "in_dirty", "",        "b_fsm",   "dirty",   "dirty",   1);
    addWire("w_ren",   "b_fsm",    "mem_ren", "out_ren", "",        "mem_ren", 1);
    addWire("w_wen",   "b_fsm",    "mem_wen", "out_wen", "",        "mem_wen", 1);
    addWire("w_done",  "b_fsm",    "done",    "out_done","",        "done",    1);
    addWire("w_op",    "b_fsm",    "op_code", "out_op",  "",        "op_code", 2);
    addWire("w_st",    "b_fsm",    "state_o", "out_st",  "",        "state_o", 4);

    // JSON round-trip
    const fs::path jsonPath = tmpRoot / "cache_top.circus.json";
    std::string ioErr;
    check(saveDiagramToFile(diag, jsonPath.string(), &ioErr), "failed to save FSM diagram: " + ioErr);
    Diagram loaded;
    check(loadDiagramFromFile(jsonPath.string(), loaded, &ioErr), "failed to reload FSM diagram: " + ioErr);
    const DiagramBlock* loadedFsm = loaded.findBlock("b_fsm");
    check(loadedFsm != nullptr && loadedFsm->fsm.has_value(), "reloaded block missing FsmSpec");
    check(loadedFsm->fsm->states.size() == 4 && loadedFsm->fsm->transitions.size() == 5,
          "reloaded FSM state/transition count mismatch");
    check(loadedFsm->fsm->encoding == FsmEncoding::OneHot, "reloaded FSM encoding mismatch");
    check(loadedFsm->fsm->states[1].outputs.size() == 3 &&
          loadedFsm->fsm->states[1].outputs[2].condition == "!dwait",
          "reloaded conditional Mealy output mismatch");

    // 3. Verify canonical 3-block HDL diagram generation.
    const Diagram threeBlock = buildFsmThreeBlockDiagram(loaded, *loadedFsm);
    check(threeBlock.findBlock("b_next_state") != nullptr &&
          threeBlock.findBlock("b_state_reg") != nullptr &&
          threeBlock.findBlock("b_output_logic") != nullptr,
          "3-block HDL diagram should contain next_state_logic, state_reg, and output_logic");
    check(threeBlock.findEnum("cache_state_t") != nullptr,
          "3-block HDL diagram should include the state enum for VCD decoding");

    // 4. Generate full RTL (standalone dcache_fsm.sv + cache_top.sv + tb_cache_top.sv),
    //    elaborate with real slang, check zero mismatches, and simulate with real Verilator!
    const fs::path rtlDir = tmpRoot / "fsm_rtl";
    GenerateOptions genOpts;
    genOpts.outputDir = rtlDir.string();
    genOpts.generateTestbench = true;
    genOpts.overwriteExisting = true;
    const GenerateResult gen = generateRtlFromDiagram(loaded, genOpts);
    check(gen.ok, "generateRtlFromDiagram failed for FSM design: " + gen.error);

    const std::string fsmSvPath = (rtlDir / "dcache_fsm.sv").string();
    const std::string topSvPath = (rtlDir / "cache_top.sv").string();
    const std::string tbSvPath  = (rtlDir / "tb_cache_top.sv").string();
    check(fs::exists(fsmSvPath), "dcache_fsm.sv was not written");

    // Elaborate with real slang.
    ElaborateOptions elabOpts;
    elabOpts.topModule   = "cache_top";
    elabOpts.sourceFiles = {fsmSvPath, topSvPath};
    const auto elab = elaborateRtlWithSlang(elabOpts);
    check(elab.ok, "slang failed to elaborate generated FSM RTL: " + elab.diagnostics);

    // MismatchChecker must report zero Errors on the generated FSM + top module.
    const auto findings = checkDiagramAgainstRtl(loaded, elab.design);
    for (const auto& f : findings) {
        check(f.severity != FindingSeverity::Error,
              "unexpected mismatch error on generated FSM design: [" + f.code + "] " + f.message);
    }

    // Simulate with real Verilator and verify FSM state transitions in VCD.
    SimOptions simOpts;
    simOpts.sourceFiles  = {fsmSvPath, topSvPath, tbSvPath};
    simOpts.topTestbench = "tb_cache_top";
    simOpts.workDir      = (tmpRoot / "fsm_sim").string();
    const SimResult sim = runVerilatorSimulation(simOpts);
    check(sim.ok && fs::exists(sim.vcdPath),
          "Verilator failed on generated FSM design:\n" + sim.outputLog);

    VcdWaveform vcd;
    std::string vcdErr;
    check(vcd.loadFromFile(sim.vcdPath, &vcdErr), "failed to load FSM VCD: " + vcdErr);
    const auto cycles = vcd.extractClockCycles("clk", true);
    check(cycles.size() >= 10, "expected >= 10 clock cycles in FSM VCD");

    const EnumDef stEnum = fsmStateEnumDef(fsm);
    std::set<std::string> visitedStates;
    for (uint64_t t : cycles) {
        if (auto bits = vcd.valueAtTime("u_fsm.state", t)) {
            uint64_t val = 0;
            bool okBits = true;
            for (char c : *bits) {
                if (c == '0' || c == '1') val = (val << 1) | static_cast<uint64_t>(c - '0');
                else okBits = false;
            }
            if (okBits) {
                if (auto name = stEnum.lookup(val)) {
                    visitedStates.insert(*name);
                }
            }
        }
    }
    check(visitedStates.count("IDLE") > 0 && visitedStates.size() >= 2,
          "simulated FSM should visit IDLE and transition into active states");

    pass("FSM generator: encodings, validation, JSON round-trip, 3-block HDL, slang + MismatchChecker + Verilator simulation");
}

// -----------------------------------------------------------------------------
// Test 13: Diagram project setup fields, inline process MismatchChecker rules,
//          and self-contained examples/prism-singlecycle elaboration & check
// -----------------------------------------------------------------------------
void testProjectSetupAndInlineMismatchChecker(const fs::path& tmpRoot) {
    // 1. Round-trip project setup fields in .circus.json.
    Diagram proj;
    proj.topModule = "datapath";
    proj.elaborationTop = "tb_core_tile";
    proj.testbench = "tb_core_tile";
    proj.vcdScope = "core";
    proj.rtlFiles = {"rtl/datapath.sv", "rtl/core_tile.sv"};
    proj.simFiles = {"tb/tb_core_tile.sv"};
    proj.includeDirs = {"include"};

    const std::string projFile = (tmpRoot / "proj.circus.json").string();
    std::string err;
    check(saveDiagramToFile(proj, projFile, &err), "save proj.circus.json failed: " + err);
    Diagram loaded;
    check(loadDiagramFromFile(projFile, loaded, &err), "load proj.circus.json failed: " + err);
    check(loaded.elaborationTop == "tb_core_tile", "elaborationTop round-trip");
    check(loaded.testbench == "tb_core_tile", "testbench round-trip");
    check(loaded.vcdScope == "core", "vcdScope round-trip");
    check(loaded.rtlFiles == proj.rtlFiles, "rtlFiles round-trip");
    check(loaded.simFiles == proj.simFiles, "simFiles round-trip");
    check(loaded.includeDirs == proj.includeDirs, "includeDirs round-trip");

    // 2. Inline always_comb / always_ff MismatchChecker rules (pass + fail cases).
    const fs::path inlineDir = tmpRoot / "inline_check";
    const fs::path inlineSv = inlineDir / "inline_top.sv";
    writeTextFile(inlineSv, R"(
module inline_top (
    input  logic       clk,
    input  logic       rst_n,
    input  logic [7:0] a,
    input  logic [7:0] b,
    output logic [7:0] y
);
    logic [7:0] sum;
    assign sum = a + b;

    logic [7:0] mux_out;
    always_comb begin : pick_mux
        mux_out = sum;
    end

    always_ff @(posedge clk or negedge rst_n) begin : out_reg
        if (!rst_n) y <= 8'd0;
        else        y <= mux_out;
    end
endmodule
)");
    ElaborateOptions inOpts;
    inOpts.topModule = "inline_top";
    inOpts.sourceFiles = {inlineSv.string()};
    const ElaborateResult inElab = elaborateRtlWithSlang(inOpts);
    check(inElab.ok, "slang failed on inline_top.sv: " + inElab.diagnostics);

    // Passing case: imported diagram with inline always_comb/always_ff has 0 findings.
    Diagram importedInline = diagramFromRtl(inElab.design, "inline_top");
    auto cleanInline = checkDiagramAgainstRtl(importedInline, inElab.design);
    check(cleanInline.empty(), "imported inline_top diagram must have 0 findings");

    // Passing case: adding an inline always_comb helper for continuous assign `sum`.
    Diagram withAssign = importedInline;
    DiagramBlock sumHelper;
    sumHelper.id = "b_sum";
    sumHelper.kind = BlockKind::Module;
    sumHelper.moduleName = "always_comb";
    sumHelper.instanceName = "sum";
    withAssign.blocks.push_back(sumHelper);
    auto assignFindings = checkDiagramAgainstRtl(withAssign, inElab.design);
    check(assignFindings.empty(), "continuous-assign always_comb helper block should pass cleanly");

    // Failing case 1: wrong kind (drawing always_ff for an always_comb process).
    Diagram wrongKind = importedInline;
    for (auto& b : wrongKind.blocks) {
        if (b.instanceName == "pick_mux") b.moduleName = "always_ff";
    }
    auto kindFindings = checkDiagramAgainstRtl(wrongKind, inElab.design);
    bool sawTypeMismatch = false;
    for (const auto& f : kindFindings) {
        if (f.code == "module-type-mismatch") sawTypeMismatch = true;
    }
    check(sawTypeMismatch, "wrong inline process kind must trigger module-type-mismatch");

    // Failing case 2: nonexistent inline process block.
    Diagram ghostProc = importedInline;
    DiagramBlock ghost;
    ghost.id = "b_ghost_proc";
    ghost.kind = BlockKind::Module;
    ghost.moduleName = "always_comb";
    ghost.instanceName = "nonexistent_proc";
    ghostProc.blocks.push_back(ghost);
    auto ghostFindings = checkDiagramAgainstRtl(ghostProc, inElab.design);
    bool sawGhostMissing = false;
    for (const auto& f : ghostFindings) {
        if (f.code == "missing-instance" && f.elementId == "b_ghost_proc") sawGhostMissing = true;
    }
    check(sawGhostMissing, "nonexistent inline process block must trigger missing-instance");

    // Passing case: omitting an internal wire to/from an inline process block does not
    // spam extra-connection warnings, while drawing a bogus wire to it still errors.
    std::string combBlockId;
    std::string ffBlockId;
    for (const auto& b : importedInline.blocks) {
        if (b.moduleName == "always_comb") combBlockId = b.id;
        if (b.moduleName == "always_ff") ffBlockId = b.id;
    }
    check(!combBlockId.empty() && !ffBlockId.empty(),
          "importedInline should contain both always_comb and always_ff blocks");

    Diagram omittedInlineWire = importedInline;
    omittedInlineWire.wires.erase(
        std::remove_if(omittedInlineWire.wires.begin(), omittedInlineWire.wires.end(),
                       [&](const DiagramWire& w) {
                           return w.sourceBlockId == combBlockId || w.targetBlockId == combBlockId;
                       }),
        omittedInlineWire.wires.end());
    check(checkDiagramAgainstRtl(omittedInlineWire, inElab.design).empty(),
          "omitted wires on inline process blocks should not produce noisy extra-connection warnings");

    Diagram bogusInlineWire = importedInline;
    DiagramWire bogusWire;
    bogusWire.id = "w_bogus_inline";
    bogusWire.sourceBlockId = "pin_b";
    bogusWire.targetBlockId = ffBlockId;
    bogusWire.targetPort = "nonexistent_sig";
    bogusWire.signalName = "nonexistent_sig";
    bogusWire.width = 8;
    bogusInlineWire.wires.push_back(bogusWire);
    bool sawInlineMissingConn = false;
    for (const auto& f : checkDiagramAgainstRtl(bogusInlineWire, inElab.design)) {
        if (f.code == "missing-connection" && f.elementId == "w_bogus_inline") {
            sawInlineMissingConn = true;
        }
    }
    check(sawInlineMissingConn,
          "explicit bogus wire drawn to an inline process block must still trigger missing-connection");

    // The bundled diagrams must open the right HDL lines and elaborate from their own folders.
    for (const std::string name : {"prism-singlecycle/core_tile.circus.json",
                                   "prism-singlecycle/datapath.circus.json",
                                   "pwm-controller/pwm_top.circus.json"}) {
        const fs::path path = fs::path(CIRCUS_REPO_ROOT) / "examples" / name;
        const fs::path dir = path.parent_path();
        Diagram d;
        check(loadDiagramFromFile(path.string(), d, &err), "load " + name + " failed: " + err);
        for (const auto& block : d.blocks) {
            std::ifstream source(dir / block.source.file);
            std::string line;
            for (int i = 0; i < block.source.line && source; ++i) std::getline(source, line);
            const std::string expected = block.kind == BlockKind::Module ? block.moduleName : block.instanceName;
            const bool assignment = block.moduleName == "always_comb" &&
                                    line.find("assign " + block.instanceName) != std::string::npos;
            check(block.source.isValid() && source && (line.find(expected) != std::string::npos || assignment),
                  name + " has an incorrect HDL source link for " + block.id);
        }
        ElaborateOptions opts;
        opts.topModule = d.elaborationTop.empty() ? d.topModule : d.elaborationTop;
        for (const auto& f : d.rtlFiles) opts.sourceFiles.push_back((dir / f).string());
        for (const auto& f : d.simFiles) opts.sourceFiles.push_back((dir / f).string());
        for (const auto& inc : d.includeDirs) opts.includeDirs.push_back((dir / inc).string());
        const ElaborateResult elab = elaborateRtlWithSlang(opts);
        check(elab.ok, "slang failed on " + name + ": " + elab.diagnostics);
        const auto findings = checkDiagramAgainstRtl(d, elab.design);
        int errors = 0;
        for (const auto& f : findings) {
            if (f.severity == FindingSeverity::Error) {
                ++errors;
                std::cerr << "  unexpected error in " << name << " [" << f.code << "]: " << f.message << "\n";
            }
        }
        check(errors == 0, name + " must have 0 mismatch errors");
    }

    pass("Project setup, inline processes, Prism and PWM example checks and HDL links");
}

void testRtlImportSignedTypesAndNamedSignals(const fs::path& tmpRoot) {
    const fs::path path = tmpRoot / "import_signed_types.sv";
    writeTextFile(path, R"(
package states;
    typedef enum {NEGATIVE = -2, POSITIVE = 1} mode_t;
endpackage
module sample_clock(input logic tick, output logic y);
    assign y = tick;
endmodule
module signed_types(input logic clk, input logic clock, input logic [-1:-4] rst_n,
                    input states::mode_t mode, output logic y, output logic constant_o);
    sample_clock u_sample (.tick(clock), .y(y));
    always_comb begin : set_constant
        constant_o = 1'b0;
    end
endmodule
module no_clock(input logic data, output logic clk, a, b, output logic [1:0] x);
    assign clk = 1'b0;
    always_comb x[0] = 1'b0;
    always_comb x[1] = data;
    always_comb begin
        a = 1'b0;
        b = data;
        if (data) a = data;
    end
endmodule
module feedback(input logic clk, d, output logic [1:0] q);
    always_ff @(posedge clk) q[0] <= ~q[0];
    always_ff @(posedge clk) q[1] <= d;
endmodule
)");
    ElaborateOptions options;
    options.topModule = "signed_types";
    options.sourceFiles = {path.string()};
    const ElaborateResult rtl = elaborateRtlWithSlang(options);
    check(rtl.ok, "elaborate signed types: " + rtl.diagnostics);
    const Diagram diagram = diagramFromRtl(rtl.design);
    const EnumDef* mode = diagram.findEnum("states::mode_t");
    check(mode != nullptr && mode->width == 32 && mode->lookup(0xfffffffeULL) == "NEGATIVE",
          "signed int enum retains its type width and negative member bits");
    const DiagramBlock* multiBitReset = diagram.findBlock("pin_rst_n");
    check(diagram.clockName == "clk" && diagram.resetName.empty() && multiBitReset != nullptr &&
              multiBitReset->width == 4,
          "a multibit port with a negative index range remains a data pin");
    check(diagram.findBlock("proc_set_constant") != nullptr,
          "an always_comb constant driver is drawn as an inline process");
    const auto clockLink = std::find_if(diagram.wires.begin(), diagram.wires.end(),
        [](const DiagramWire& wire) {
            return wire.sourceBlockId == "pin_clock" && wire.targetBlockId == "b_u_sample" &&
                   wire.targetPort == "tick";
        });
    check(clockLink != diagram.wires.end(), "the secondary clock's connection remains visible");
    check(checkDiagramAgainstRtl(diagram, rtl.design).empty(), "imported signed types match RTL");
    Diagram edited = diagram;
    DiagramWire incorrect = *clockLink;
    incorrect.id = "wrong_parallel_width";
    incorrect.width = 2;
    edited.wires.push_back(incorrect);
    const auto findings = checkDiagramAgainstRtl(edited, rtl.design);
    check(findings.size() == 1 && findings.front().code == "width-mismatch" &&
              findings.front().elementId == incorrect.id,
          "a second wire on the same endpoints still has its width checked");

    options.topModule = "no_clock";
    const ElaborateResult noClock = elaborateRtlWithSlang(options);
    check(noClock.ok, "elaborate output named clk: " + noClock.diagnostics);
    const Diagram noClockDiagram = diagramFromRtl(noClock.design);
    check(noClockDiagram.clockName.empty() && noClockDiagram.findBlock("pin_clk") != nullptr,
          "an output named clk is visible when there is no clock input");
    check(noClockDiagram.findBlock("proc_comb_b") && !noClockDiagram.findBlock("proc_comb_a"),
          "constant defaults must not change the names of imported processes");
    check(std::any_of(noClockDiagram.wires.begin(), noClockDiagram.wires.end(),
                      [](const DiagramWire& w) {
                          return w.sourceBlockId == "pin_data" && w.targetBlockId == "proc_comb_x";
                      }), "a constant bit driver must not steal the original data process name");
    options.topModule = "feedback";
    const auto feedback = elaborateRtlWithSlang(options);
    check(feedback.ok, "elaborate self-feedback registers: " + feedback.diagnostics);
    const Diagram regs = diagramFromRtl(feedback.design);
    check(std::any_of(regs.wires.begin(), regs.wires.end(), [](const DiagramWire& w) {
              return w.sourceBlockId == "pin_d" && w.targetBlockId == "proc_reg_q_2";
          }), "a self-feedback register must keep its place before the next bit's data register");
    pass("Slang import preserves signed types, constant drivers, and visible clock-like pins");
}

void testRtlGenerationDistinctNetsAndSafeFiles(const fs::path& tmpRoot) {
    Diagram diagram;
    diagram.topModule = "generated_nets";
    for (const char* name : {"u_src_a", "u_src_b", "u_dst_a", "u_dst_b"}) {
        DiagramBlock block;
        block.id = name;
        block.moduleName = block.id.starts_with("u_src") ? "source_leaf" : "sink_leaf";
        block.instanceName = name;
        diagram.blocks.push_back(block);
    }
    for (const char* lane : {"a", "b"}) {
        DiagramWire wire;
        wire.id = std::string("lane_") + lane;
        wire.sourceBlockId = std::string("u_src_") + lane;
        wire.targetBlockId = std::string("u_dst_") + lane;
        wire.sourcePort = "data_o";
        wire.targetPort = "data_i";
        wire.signalName = "u_src_a";
        wire.width = 4;
        diagram.wires.push_back(wire);
    }
    diagram.enums.push_back({"mode_t", "", 1, {{0, "MODE_IDLE"}, {1, "MODE_RUN"}}, {}});
    DiagramBlock fsm;
    fsm.id = "u_fsm";
    fsm.instanceName = fsm.id;
    fsm.moduleName = "mode_fsm";
    fsm.fsm = makeDefaultFsmSpec();
    fsm.fsm->inputs.push_back({"mode", PortDir::Input, 1, "mode_t", ""});
    diagram.blocks.push_back(fsm);

    const fs::path outDir = tmpRoot / "generated_distinct_nets";
    const GenerateResult generated = generateRtlFromDiagram(diagram, {outDir.string(), true, false});
    check(generated.ok, "generate independent same-named nets: " + generated.error);
    const ElaborateResult rtl = elaborateRtlWithSlang({"tb_generated_nets", generated.writtenFiles, {}});
    check(rtl.ok, "generated net names and unconnected enum input elaborate: " + rtl.diagnostics);
    check(checkDiagramAgainstRtl(diagram, rtl.design).empty(),
          "identically named diagram wires have separate RTL drivers and sinks");

    Diagram duplicate = diagram;
    InterfaceDef collidingInterface;
    collidingInterface.name = "source_leaf";
    duplicate.interfaces.push_back(collidingInterface);
    const fs::path conflictDir = tmpRoot / "generated_output_conflict";
    const GenerateResult collision = generateRtlFromDiagram(duplicate, {conflictDir.string(), false, true});
    check(!collision.ok && collision.writtenFiles.empty() && !fs::exists(conflictDir),
          "file-name conflicts are rejected before creating any outputs");

    const fs::path symlinkDir = tmpRoot / "generated_symlink";
    fs::create_directories(symlinkDir);
    const fs::path symlink = symlinkDir / "protected_top.sv";
    const fs::path missingTarget = symlinkDir / "missing.sv";
    fs::create_symlink(missingTarget, symlink);
    Diagram protectedDiagram;
    protectedDiagram.topModule = "protected_top";
    const GenerateResult preserved =
        generateRtlFromDiagram(protectedDiagram, {symlinkDir.string(), false, false});
    check(preserved.ok && preserved.writtenFiles.empty() && preserved.skippedFiles.size() == 1 &&
              fs::is_symlink(symlink) && !fs::exists(missingTarget),
          "RTL generation preserves a dangling symlink and leaves its target absent");
    std::string error;
    check(!writeFsmModuleSvFile(diagram, fsm, symlink.string(), false, &error) &&
              error.find("already exists") != std::string::npos && !fs::exists(missingTarget),
          "standalone FSM export also protects a dangling symlink");
    pass("RTL generation allocates distinct nets and preserves existing output paths");
}

void testFsmTransitionGuardsAndIdentity(const fs::path& tmpRoot) {
    DiagramBlock block;
    block.moduleName = "guarded_fsm";
    block.fsm = makeDefaultFsmSpec();
    FsmSpec& fsm = *block.fsm;
    fsm.inputs.push_back({"allow", PortDir::Input, 1, "", ""});
    fsm.transitions.front().mealyOutputs.push_back({"busy", "1'b1", "allow"});

    Diagram diagram;
    std::string sv = generateFsmModuleSv(diagram, block);
    check(sv.find("if (allow) begin\n            busy = 1'b1;") != std::string::npos,
          "transition-level assignments keep their additional guard inside the winning branch");
    const Diagram canonical = buildFsmThreeBlockDiagram(diagram, block);
    check(std::any_of(canonical.wires.begin(), canonical.wires.end(), [](const DiagramWire& wire) {
        return wire.sourceBlockId == "in_allow" && wire.targetBlockId == "b_output_logic";
    }), "the 3-block view shows the input used in the assignment guard");

    fsm.transitions.insert(fsm.transitions.begin(),
                           {"dangling", "st_idle", "unknown", "", -1, 0, 0,
                            {{"busy", "1'bx", ""}}});
    sv = generateFsmModuleSv(diagram, block);
    check(sv.find("1'bx") == std::string::npos, "dangling transitions cannot change Mealy outputs");
    const fs::path path = tmpRoot / "guarded_fsm.sv";
    writeTextFile(path, sv);
    const auto elaborated = elaborateRtlWithSlang({block.moduleName, {path.string()}, {}});
    check(elaborated.ok, "guarded FSM source elaborates: " + elaborated.diagnostics);

    fsm.transitions.front() = {"always_idle", "st_idle", "st_idle", "", -1, 0, 0, {}};
    const auto validation = validateFsm(fsm);
    check(validation.ok && std::any_of(validation.diagnostics.begin(), validation.diagnostics.end(),
        [](const FsmDiagnostic& diagnostic) {
            return diagnostic.code == "unreachable-state" && diagnostic.elementId == "st_active";
        }), "reachability uses the same unconditional priority as code generation");
    fsm.states.back().id = fsm.states.front().id;
    fsm.transitions.back().id = fsm.transitions.front().id;
    const auto duplicate = validateFsm(fsm);
    for (const char* code : {"invalid-state-id", "invalid-transition-id"}) {
        check(!duplicate.ok && std::any_of(duplicate.diagnostics.begin(), duplicate.diagnostics.end(),
            [code](const FsmDiagnostic& diagnostic) { return diagnostic.code == code; }),
            std::string("duplicate FSM identity reports ") + code);
    }

    FsmSpec wide;
    wide.encoding = FsmEncoding::OneHot;
    wide.states.resize(65);
    check(fsmStateEnumDef(wide).values.size() == 64 && !fsmStateEnumDef(wide).lookup(0),
          "one-hot states outside the enum lookup range do not claim the all-zero encoding");
    pass("FSM generation preserves transition guards and validates graph identity and priority");
}

} // namespace

int main() {
    const fs::path tmpRoot = fs::temp_directory_path() / "circus_core_tests";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::create_directories(tmpRoot, ec);

    testRtlImportSignedTypesAndNamedSignals(tmpRoot);
    testRtlGenerationDistinctNetsAndSafeFiles(tmpRoot);
    testFsmTransitionGuardsAndIdentity(tmpRoot);
    testJsonAndDiagramIO(tmpRoot);
    testValueFormatter();
    testGenerateRtlAndSimulate(tmpRoot);
    testImportPipeAndMismatchChecker();
    testAluEnumCyclePlayback(tmpRoot);
    testIdeLauncher();
    testEditorOnOtherDisplay(tmpRoot);
    testTestbenchFinder(tmpRoot);
    testMismatchCheckerAllRules();
    testHardeningAndVcdEdgeCases(tmpRoot);
    testNestedModuleSupport(tmpRoot);
    testFsmGeneratorEndToEnd(tmpRoot);
    testProjectSetupAndInlineMismatchChecker(tmpRoot);

    fs::remove_all(tmpRoot, ec);
    std::cout << "\nAll " << gTestsPassed << " core tests passed.\n";
    return 0;
}
