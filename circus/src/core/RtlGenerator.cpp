// =============================================================================
// RtlGenerator.cpp - Generates SystemVerilog-2012 RTL & testbench from Diagram
// =============================================================================

#include "core/RtlGenerator.hpp"
#include "core/FsmGenerator.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace circus {

namespace {

// -----------------------------------------------------------------------------
// Small SystemVerilog formatting helpers
// -----------------------------------------------------------------------------

// Converts an arbitrary string into a valid SystemVerilog identifier.
std::string sanitizeIdent(const std::string& raw, const std::string& fallback) {
    if (raw.empty()) {
        return fallback;
    }
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        return fallback;
    }
    if (std::isdigit(static_cast<unsigned char>(out[0]))) {
        out.insert(out.begin(), 'n');
        out.insert(out.begin() + 1, '_');
    }
    return out;
}

// Strips any leading `pkg::` qualifier from a type name.
std::string stripPackageQualifier(const std::string& typeName) {
    size_t sep = typeName.rfind("::");
    if (sep == std::string::npos) {
        return typeName;
    }
    return typeName.substr(sep + 2);
}

// Resolves a diagram enum reference to its unqualified name in `<top>_pkg`.
// Sets `usesPackageEnum` to true when the type comes from `diagram.enums`.
std::string resolveSignalType(const Diagram& diagram,
                              const std::string& enumType,
                              int width,
                              bool& usesPackageEnum) {
    if (!enumType.empty()) {
        if (const EnumDef* def = diagram.findEnum(enumType)) {
            usesPackageEnum = true;
            return stripPackageQualifier(def->name);
        }
        // Preserve externally defined type names untouched.
        return enumType;
    }
    const int safeWidth = std::max(1, width);
    if (safeWidth == 1) {
        return "logic";
    }
    return "logic [" + std::to_string(safeWidth - 1) + ":0]";
}

// Returns the zero literal suitable for a signal or enum type so strict SV
// compilers (slang / Verilator) accept default assignments without type errors.
std::string zeroLiteralForType(const Diagram& diagram, const std::string& enumType) {
    if (!enumType.empty()) {
        if (const EnumDef* def = diagram.findEnum(enumType)) {
            return stripPackageQualifier(def->name) + "'('0)";
        }
        return enumType + "'('0)";
    }
    return "'0";
}

// Reverses a port direction for the complementary interface modport.
PortDir complementDir(PortDir dir) {
    switch (dir) {
        case PortDir::Input:  return PortDir::Output;
        case PortDir::Output: return PortDir::Input;
        case PortDir::Inout:  return PortDir::Inout;
    }
    return PortDir::Input;
}

std::string pinSignalName(const DiagramBlock& block) {
    if (!block.instanceName.empty()) {
        return sanitizeIdent(block.instanceName, "pin");
    }
    return sanitizeIdent(block.id, "pin");
}

std::string moduleInstanceName(const DiagramBlock& block) {
    return !block.instanceName.empty() ? sanitizeIdent(block.instanceName, "u_inst")
                                       : sanitizeIdent("u_" + block.id, "u_inst");
}

std::string wireSourcePortName(const DiagramWire& w) {
    if (!w.sourcePort.empty())    return sanitizeIdent(w.sourcePort, "out_port");
    if (!w.signalName.empty())    return sanitizeIdent(w.signalName, "out_port");
    if (!w.interfaceName.empty()) return sanitizeIdent(w.interfaceName + "_out", "out_port");
    return sanitizeIdent("out_" + w.id, "out_port");
}

std::string wireTargetPortName(const DiagramWire& w) {
    if (!w.targetPort.empty())    return sanitizeIdent(w.targetPort, "in_port");
    if (!w.signalName.empty())    return sanitizeIdent(w.signalName, "in_port");
    if (!w.interfaceName.empty()) return sanitizeIdent(w.interfaceName + "_in", "in_port");
    return sanitizeIdent("in_" + w.id, "in_port");
}

// -----------------------------------------------------------------------------
// Inferred submodule port representation
// -----------------------------------------------------------------------------

struct InferredPort {
    std::string name;
    PortDir     dir = PortDir::Input;
    int         width = 1;
    std::string enumType;
    bool        isInterface = false;
    std::string interfaceName;
    std::string modportName;
    bool        isClock = false;
    bool        isReset = false;
};

// Sorts inferred module ports deterministically: clock, reset, signal inputs,
// signal outputs, signal inouts, and interface ports (alphabetical within group).
int portSortGroup(const InferredPort& p) {
    if (p.isClock) return 0;
    if (p.isReset) return 1;
    if (!p.isInterface) {
        switch (p.dir) {
            case PortDir::Input:  return 2;
            case PortDir::Output: return 3;
            case PortDir::Inout:  return 4;
        }
    }
    return 5;
}

// Infers the deterministic port list for every unique submodule type in `diagram`.
std::map<std::string, std::vector<InferredPort>> inferAllSubmodulePorts(const Diagram& diagram) {
    // Collect unique module names in deterministic sorted order.
    std::map<std::string, std::map<std::string, InferredPort>> byModule;

    for (const auto& blk : diagram.blocks) {
        if (blk.kind != BlockKind::Module || blk.moduleName.empty()) {
            continue;
        }
        auto& portMap = byModule[blk.moduleName];
        if (!diagram.clockName.empty() && portMap.find(diagram.clockName) == portMap.end()) {
            InferredPort clk;
            clk.name    = diagram.clockName;
            clk.dir     = PortDir::Input;
            clk.width   = 1;
            clk.isClock = true;
            portMap[clk.name] = std::move(clk);
        }
        if (!diagram.resetName.empty() && portMap.find(diagram.resetName) == portMap.end()) {
            InferredPort rst;
            rst.name    = diagram.resetName;
            rst.dir     = PortDir::Input;
            rst.width   = 1;
            rst.isReset = true;
            portMap[rst.name] = std::move(rst);
        }
        if (blk.fsm.has_value()) {
            const FsmSpec& fsm = *blk.fsm;
            for (const auto& fp : fsm.inputs) {
                const std::string name = sanitizeIdent(fp.name, "");
                if (name.empty() || portMap.find(name) != portMap.end()) continue;
                InferredPort ip;
                ip.name     = name;
                ip.dir      = PortDir::Input;
                ip.width    = std::max(1, fp.width);
                ip.enumType = fp.enumType;
                portMap[ip.name] = std::move(ip);
            }
            for (const auto& fp : fsm.outputs) {
                const std::string name = sanitizeIdent(fp.name, "");
                if (name.empty() || portMap.find(name) != portMap.end()) continue;
                InferredPort op;
                op.name     = name;
                op.dir      = PortDir::Output;
                op.width    = std::max(1, fp.width);
                op.enumType = fp.enumType;
                portMap[op.name] = std::move(op);
            }
            if (fsm.exposeStatePort && portMap.find("state_o") == portMap.end()) {
                InferredPort sp;
                sp.name  = "state_o";
                sp.dir   = PortDir::Output;
                sp.width = fsmStateBitWidth(fsm);
                portMap[sp.name] = std::move(sp);
            }
        }
    }

    auto mergePort = [](std::map<std::string, InferredPort>& portMap, const InferredPort& candidate) {
        auto it = portMap.find(candidate.name);
        if (it == portMap.end()) {
            portMap[candidate.name] = candidate;
            return;
        }
        InferredPort& existing = it->second;
        if (!existing.isInterface && !candidate.isInterface) {
            if (existing.dir != candidate.dir) {
                existing.dir = PortDir::Inout;
            }
            existing.width = std::max(existing.width, candidate.width);
            if (existing.enumType.empty() && !candidate.enumType.empty()) {
                existing.enumType = candidate.enumType;
            }
        }
    };

    // Inspect every wire and accumulate ports on source/target module types.
    for (const auto& wire : diagram.wires) {
        const DiagramBlock* src = diagram.findBlock(wire.sourceBlockId);
        const DiagramBlock* dst = diagram.findBlock(wire.targetBlockId);

        // Fall back to connected pin width / enumType if left unset on the wire.
        int effectiveWidth = std::max(1, wire.width);
        std::string effectiveEnum = wire.enumType;
        if (src && src->kind == BlockKind::InputPin) {
            if (effectiveWidth == 1 && src->width > 1) effectiveWidth = src->width;
            if (effectiveEnum.empty() && !src->enumType.empty()) effectiveEnum = src->enumType;
        }
        if (dst && dst->kind == BlockKind::OutputPin) {
            if (effectiveWidth == 1 && dst->width > 1) effectiveWidth = dst->width;
            if (effectiveEnum.empty() && !dst->enumType.empty()) effectiveEnum = dst->enumType;
        }

        if (src && src->kind == BlockKind::Module && !src->moduleName.empty()) {
            InferredPort p;
            p.name = wireSourcePortName(wire);
            if (wire.kind == WireKind::Interface) {
                p.isInterface   = true;
                p.interfaceName = wire.interfaceName;
                if (const InterfaceDef* def = diagram.findInterface(wire.interfaceName)) {
                    p.modportName = def->signals.empty()
                        ? ""
                        : (def->initiatorModport.empty() ? "initiator" : def->initiatorModport);
                } else {
                    p.modportName = "initiator";
                }
            } else {
                p.dir      = PortDir::Output;
                p.width    = effectiveWidth;
                p.enumType = effectiveEnum;
            }
            mergePort(byModule[src->moduleName], p);
        }

        if (dst && dst->kind == BlockKind::Module && !dst->moduleName.empty()) {
            InferredPort p;
            p.name = wireTargetPortName(wire);
            if (wire.kind == WireKind::Interface) {
                p.isInterface   = true;
                p.interfaceName = wire.interfaceName;
                if (const InterfaceDef* def = diagram.findInterface(wire.interfaceName)) {
                    p.modportName = def->signals.empty()
                        ? ""
                        : (def->targetModport.empty() ? "target" : def->targetModport);
                } else {
                    p.modportName = "target";
                }
            } else {
                p.dir      = PortDir::Input;
                p.width    = effectiveWidth;
                p.enumType = effectiveEnum;
            }
            mergePort(byModule[dst->moduleName], p);
        }
    }

    // Flatten each module's port map into a deterministically ordered vector.
    std::map<std::string, std::vector<InferredPort>> result;
    for (auto& [modName, portMap] : byModule) {
        std::vector<InferredPort> ports;
        ports.reserve(portMap.size());
        for (auto& [_, port] : portMap) {
            ports.push_back(std::move(port));
        }
        std::sort(ports.begin(), ports.end(), [](const InferredPort& a, const InferredPort& b) {
            const int ga = portSortGroup(a);
            const int gb = portSortGroup(b);
            if (ga != gb) return ga < gb;
            return a.name < b.name;
        });
        result[modName] = std::move(ports);
    }

    return result;
}

// -----------------------------------------------------------------------------
// SystemVerilog file builders
// -----------------------------------------------------------------------------

// Builds `<topModule>_pkg.sv` containing all enum typedefs declared in `diagram`.
std::string buildEnumPackageSv(const Diagram& diagram) {
    const std::string pkgName = diagram.topModule + "_pkg";
    std::ostringstream sv;

    sv << "// Generated by Circus from diagram `" << diagram.topModule << "`\n";
    sv << "package " << pkgName << ";\n\n";

    for (const auto& e : diagram.enums) {
        const std::string shortName = stripPackageQualifier(e.name);
        const int width = std::max(1, e.width);

        sv << "  typedef enum logic ";
        if (width > 1) {
            sv << "[" << (width - 1) << ":0] ";
        }
        sv << "{\n";

        if (e.values.empty()) {
            sv << "    " << sanitizeIdent(shortName + "_NONE", "ENUM_NONE")
               << " = " << width << "'d0\n";
        } else {
            size_t idx = 0;
            for (const auto& [val, label] : e.values) {
                sv << "    " << label << " = " << width << "'d" << val;
                if (idx + 1 < e.values.size()) {
                    sv << ",";
                }
                sv << "\n";
                ++idx;
            }
        }
        sv << "  } " << shortName << ";\n\n";
    }

    sv << "endpackage\n";
    return sv.str();
}

// Builds `<iface.name>.sv` with clock/reset ports, typed signals, and both modports.
std::string buildInterfaceSv(const Diagram& diagram, const InterfaceDef& iface) {
    const std::string clkName = !iface.clock.empty() ? iface.clock : diagram.clockName;
    const std::string rstName = !iface.reset.empty() ? iface.reset : diagram.resetName;

    // Determine signal types first so we know whether to import `<top>_pkg::*`.
    bool usesPkgEnum = false;
    std::vector<std::pair<std::string, std::string>> signalDecls;
    signalDecls.reserve(iface.signals.size());
    for (const auto& sig : iface.signals) {
        std::string typeStr = resolveSignalType(diagram, sig.enumType, sig.width, usesPkgEnum);
        signalDecls.emplace_back(std::move(typeStr), sig.name);
    }

    std::ostringstream sv;
    sv << "// Generated by Circus from diagram `" << diagram.topModule << "`\n";
    sv << "interface " << iface.name;

    std::vector<std::string> ifacePorts;
    if (!clkName.empty()) ifacePorts.push_back("input logic " + clkName);
    if (!rstName.empty()) ifacePorts.push_back("input logic " + rstName);

    if (!ifacePorts.empty()) {
        sv << " (\n";
        for (size_t i = 0; i < ifacePorts.size(); ++i) {
            sv << "  " << ifacePorts[i];
            if (i + 1 < ifacePorts.size()) sv << ",";
            sv << "\n";
        }
        sv << ");\n";
    } else {
        sv << ";\n";
    }

    if (usesPkgEnum && !diagram.enums.empty()) {
        sv << "  import " << diagram.topModule << "_pkg::*;\n\n";
    }

    for (const auto& [typeStr, sigName] : signalDecls) {
        sv << "  " << typeStr << " " << sigName << ";\n";
    }

    // Emit complementary initiator and target modports when signals exist.
    if (!iface.signals.empty()) {
        const std::string initMp = iface.initiatorModport.empty() ? "initiator" : iface.initiatorModport;
        const std::string targMp = iface.targetModport.empty() ? "target" : iface.targetModport;

        sv << "\n  modport " << initMp << " (\n";
        for (size_t i = 0; i < iface.signals.size(); ++i) {
            sv << "    " << portDirToString(iface.signals[i].dir) << " " << iface.signals[i].name;
            if (i + 1 < iface.signals.size()) sv << ",";
            sv << "\n";
        }
        sv << "  );\n";

        sv << "\n  modport " << targMp << " (\n";
        for (size_t i = 0; i < iface.signals.size(); ++i) {
            sv << "    " << portDirToString(complementDir(iface.signals[i].dir))
               << " " << iface.signals[i].name;
            if (i + 1 < iface.signals.size()) sv << ",";
            sv << "\n";
        }
        sv << "  );\n";
    }

    sv << "\nendinterface\n";
    return sv.str();
}

// Builds `<moduleName>.sv` from its inferred port list with safe default drivers.
std::string buildSubmoduleSv(const Diagram& diagram,
                             const std::string& moduleName,
                             const std::vector<InferredPort>& ports) {
    bool usesPkgEnum = false;
    std::vector<std::string> portLines;
    std::vector<std::string> defaultAssigns;

    for (const auto& p : ports) {
        if (p.isInterface) {
            std::string ifaceType = p.interfaceName;
            if (!p.modportName.empty()) {
                ifaceType += "." + p.modportName;
            }
            portLines.push_back(ifaceType + " " + p.name);

            // Drive output signals of the interface modport to safe zeros so the
            // skeleton compiles and simulates cleanly right away.
            if (const InterfaceDef* def = diagram.findInterface(p.interfaceName)) {
                const std::string initMp = def->initiatorModport.empty() ? "initiator" : def->initiatorModport;
                const bool isInitiator = (p.modportName == initMp);
                for (const auto& sig : def->signals) {
                    const PortDir effectiveDir = isInitiator ? sig.dir : complementDir(sig.dir);
                    if (effectiveDir == PortDir::Output) {
                        if (!sig.enumType.empty() && diagram.findEnum(sig.enumType) != nullptr) {
                            usesPkgEnum = true;
                        }
                        defaultAssigns.push_back(
                            "assign " + p.name + "." + sig.name + " = " +
                            zeroLiteralForType(diagram, sig.enumType) + ";");
                    }
                }
            }
        } else {
            const std::string typeStr = resolveSignalType(diagram, p.enumType, p.width, usesPkgEnum);
            portLines.push_back(portDirToString(p.dir) + " " + typeStr + " " + p.name);

            if (p.dir == PortDir::Output) {
                defaultAssigns.push_back(
                    "assign " + p.name + " = " + zeroLiteralForType(diagram, p.enumType) + ";");
            }
        }
    }

    std::ostringstream sv;
    sv << "// Generated by Circus from diagram `" << diagram.topModule << "`\n";
    sv << "module " << moduleName;
    if (usesPkgEnum && !diagram.enums.empty()) {
        sv << "\n  import " << diagram.topModule << "_pkg::*;\n";
    } else {
        sv << " ";
    }

    if (!portLines.empty()) {
        sv << "(\n";
        for (size_t i = 0; i < portLines.size(); ++i) {
            sv << "  " << portLines[i];
            if (i + 1 < portLines.size()) sv << ",";
            sv << "\n";
        }
        sv << ");\n\n";
    } else {
        sv << ";\n\n";
    }

    sv << "  // =========================================================================\n";
    sv << "  // TODO: Implement `" << moduleName << "` RTL logic here.\n";
    sv << "  // Default assignments below keep the scaffold lint- and simulation-clean.\n";
    sv << "  // =========================================================================\n";
    for (const auto& stmt : defaultAssigns) {
        sv << "  " << stmt << "\n";
    }
    sv << "\nendmodule\n";
    return sv.str();
}

// Builds `<topModule>.sv` declaring top-level ports, internal nets/interfaces,
// and every submodule instance with named `.port(signal)` connections.
std::string buildTopModuleSv(
    const Diagram& diagram,
    const std::map<std::string, std::vector<InferredPort>>& submodulePorts) {

    bool usesPkgEnum = false;
    std::vector<std::string> topPortLines;
    std::set<std::string> reservedNames;

    if (!diagram.clockName.empty()) {
        topPortLines.push_back("input logic " + diagram.clockName);
        reservedNames.insert(diagram.clockName);
    }
    if (!diagram.resetName.empty()) {
        topPortLines.push_back("input logic " + diagram.resetName);
        reservedNames.insert(diagram.resetName);
    }

    // Collect top-level InputPin and OutputPin declarations.
    for (const auto& blk : diagram.blocks) {
        if (blk.kind != BlockKind::InputPin && blk.kind != BlockKind::OutputPin) {
            continue;
        }
        const std::string name = pinSignalName(blk);
        if (!reservedNames.insert(name).second) {
            continue;
        }
        const std::string dirStr = (blk.kind == BlockKind::InputPin) ? "input" : "output";
        const std::string typeStr = resolveSignalType(diagram, blk.enumType, blk.width, usesPkgEnum);
        topPortLines.push_back(dirStr + " " + typeStr + " " + name);
    }
    for (const auto& blk : diagram.blocks) {
        if (blk.kind == BlockKind::Module && !blk.moduleName.empty()) {
            reservedNames.insert(moduleInstanceName(blk));
        }
    }

    // Count how many wires leave each (sourceModuleId, sourcePort) so single-fanout
    // Module -> OutputPin wires can connect directly to the output pin, while
    // multi-fanout drivers use a single internal wire plus `assign`.
    std::map<std::pair<std::string, std::string>, int> sourceFanout;
    for (const auto& w : diagram.wires) {
        const DiagramBlock* src = diagram.findBlock(w.sourceBlockId);
        if (src && src->kind == BlockKind::Module) {
            ++sourceFanout[{src->id, wireSourcePortName(w)}];
        }
    }

    struct InternalSignal {
        std::string name;
        std::string typeStr;
    };
    struct InternalInterface {
        std::string name;
        std::string interfaceName;
    };

    std::vector<InternalSignal>    internalSignals;
    std::vector<InternalInterface> internalInterfaces;
    std::vector<std::string>       assignStmts;

    // Maps (moduleBlockId, portName) -> signal/interface name bound in top module.
    std::map<std::pair<std::string, std::string>, std::string> instPortBinding;

    auto allocateUniqueInternalName = [&](const std::string& desired) -> std::string {
        std::string base = sanitizeIdent(desired, "net");
        std::string candidate = base;
        int suffix = 1;
        while (!reservedNames.insert(candidate).second) {
            candidate = base + "_" + std::to_string(suffix++);
        }
        return candidate;
    };

    for (const auto& w : diagram.wires) {
        const DiagramBlock* src = diagram.findBlock(w.sourceBlockId);
        const DiagramBlock* dst = diagram.findBlock(w.targetBlockId);
        if (!src || !dst) {
            continue;
        }

        if (src->kind == BlockKind::InputPin) {
            const std::string netName = pinSignalName(*src);
            if (dst->kind == BlockKind::OutputPin) {
                assignStmts.push_back("assign " + pinSignalName(*dst) + " = " + netName + ";");
            } else if (dst->kind == BlockKind::Module) {
                instPortBinding[{dst->id, wireTargetPortName(w)}] = netName;
            }
            continue;
        }

        if (src->kind == BlockKind::Module) {
            const std::string srcPort = wireSourcePortName(w);
            const auto srcKey = std::make_pair(src->id, srcPort);

            std::string netName;
            auto existingIt = instPortBinding.find(srcKey);
            if (existingIt != instPortBinding.end()) {
                // Reuse the driver's already-allocated net so fanout never creates
                // duplicate `.port(...)` connections on the driving instance.
                netName = existingIt->second;
            } else if (dst->kind == BlockKind::OutputPin && sourceFanout[srcKey] == 1 &&
                       w.kind == WireKind::Signal) {
                netName = pinSignalName(*dst);
                instPortBinding[srcKey] = netName;
            } else {
                const std::string preferred = !w.signalName.empty()
                    ? w.signalName
                    : ("w_" + sanitizeIdent(w.id, "net"));
                netName = allocateUniqueInternalName(preferred);
                instPortBinding[srcKey] = netName;

                if (w.kind == WireKind::Interface) {
                    internalInterfaces.push_back({netName, w.interfaceName});
                } else {
                    int effWidth = std::max(1, w.width);
                    std::string effEnum = w.enumType;
                    if (dst->kind == BlockKind::OutputPin) {
                        if (effWidth == 1 && dst->width > 1) effWidth = dst->width;
                        if (effEnum.empty() && !dst->enumType.empty()) effEnum = dst->enumType;
                    }
                    std::string typeStr = resolveSignalType(diagram, effEnum, effWidth, usesPkgEnum);
                    internalSignals.push_back({netName, std::move(typeStr)});
                }
            }

            if (dst->kind == BlockKind::OutputPin) {
                const std::string outName = pinSignalName(*dst);
                if (outName != netName) {
                    assignStmts.push_back("assign " + outName + " = " + netName + ";");
                }
            } else if (dst->kind == BlockKind::Module) {
                instPortBinding[{dst->id, wireTargetPortName(w)}] = netName;
            }
        }
    }

    // Emit the top-level module source.
    std::ostringstream sv;
    sv << "// Generated by Circus from diagram `" << diagram.topModule << "`\n";
    sv << "module " << diagram.topModule;
    if (usesPkgEnum && !diagram.enums.empty()) {
        sv << "\n  import " << diagram.topModule << "_pkg::*;\n";
    } else {
        sv << " ";
    }

    if (!topPortLines.empty()) {
        sv << "(\n";
        for (size_t i = 0; i < topPortLines.size(); ++i) {
            sv << "  " << topPortLines[i];
            if (i + 1 < topPortLines.size()) sv << ",";
            sv << "\n";
        }
        sv << ");\n\n";
    } else {
        sv << ";\n\n";
    }

    if (!internalSignals.empty()) {
        sv << "  // Internal signals\n";
        for (const auto& sig : internalSignals) {
            sv << "  " << sig.typeStr << " " << sig.name << ";\n";
        }
        sv << "\n";
    }

    if (!internalInterfaces.empty()) {
        sv << "  // Interface instances\n";
        for (const auto& inst : internalInterfaces) {
            const InterfaceDef* def = diagram.findInterface(inst.interfaceName);
            const std::string ifaceClk = (def && !def->clock.empty()) ? def->clock : diagram.clockName;
            const std::string ifaceRst = (def && !def->reset.empty()) ? def->reset : diagram.resetName;

            std::vector<std::string> connArgs;
            if (!ifaceClk.empty() && !diagram.clockName.empty()) {
                connArgs.push_back("." + ifaceClk + "(" + diagram.clockName + ")");
            }
            if (!ifaceRst.empty() && !diagram.resetName.empty()) {
                connArgs.push_back("." + ifaceRst + "(" + diagram.resetName + ")");
            }

            sv << "  " << inst.interfaceName << " " << inst.name << " (";
            for (size_t i = 0; i < connArgs.size(); ++i) {
                if (i > 0) sv << ", ";
                sv << connArgs[i];
            }
            sv << ");\n";
        }
        sv << "\n";
    }

    if (!assignStmts.empty()) {
        sv << "  // Direct pin assignments\n";
        for (const auto& stmt : assignStmts) {
            sv << "  " << stmt << "\n";
        }
        sv << "\n";
    }

    // Emit every submodule instance with deterministic named port connections.
    for (const auto& blk : diagram.blocks) {
        if (blk.kind != BlockKind::Module || blk.moduleName.empty()) {
            continue;
        }
        auto modIt = submodulePorts.find(blk.moduleName);
        sv << "  " << blk.moduleName << " " << moduleInstanceName(blk) << " (\n";
        if (modIt != submodulePorts.end()) {
            const auto& ports = modIt->second;
            for (size_t i = 0; i < ports.size(); ++i) {
                const auto& p = ports[i];
                std::string arg;
                if (p.isClock) {
                    arg = diagram.clockName;
                } else if (p.isReset) {
                    arg = diagram.resetName;
                } else {
                    auto bindIt = instPortBinding.find({blk.id, p.name});
                    if (bindIt != instPortBinding.end()) {
                        arg = bindIt->second;
                    } else if (!p.isInterface && p.dir == PortDir::Input) {
                        arg = zeroLiteralForType(diagram, p.enumType);
                        if (diagram.findEnum(p.enumType) != nullptr) {
                            arg = diagram.topModule + "_pkg::" + arg;
                        }
                    }
                }

                sv << "    ." << p.name << "(" << arg << ")";
                if (i + 1 < ports.size()) sv << ",";
                sv << "\n";
            }
        }
        sv << "  );\n\n";
    }

    sv << "endmodule\n";
    return sv.str();
}

// Builds `tb_<topModule>.sv` with clock generation, reset pulse, deterministic
// 40-cycle stimulus, and VCD dump so Verilator can simulate out of the box.
std::string buildTestbenchSv(const Diagram& diagram) {
    const std::string tbName = "tb_" + diagram.topModule;
    bool usesPkgEnum = false;

    struct PinInfo {
        std::string name;
        std::string typeStr;
        std::string enumType;
        int         width = 1;
        bool        isInput = true;
    };

    std::vector<PinInfo> pins;
    std::set<std::string> seenNames;
    if (!diagram.clockName.empty()) seenNames.insert(diagram.clockName);
    if (!diagram.resetName.empty()) seenNames.insert(diagram.resetName);

    for (const auto& blk : diagram.blocks) {
        if (blk.kind != BlockKind::InputPin && blk.kind != BlockKind::OutputPin) {
            continue;
        }
        const std::string name = pinSignalName(blk);
        if (!seenNames.insert(name).second) {
            continue;
        }
        PinInfo info;
        info.name     = name;
        info.enumType = blk.enumType;
        info.width    = std::max(1, blk.width);
        info.isInput  = (blk.kind == BlockKind::InputPin);
        info.typeStr  = resolveSignalType(diagram, blk.enumType, blk.width, usesPkgEnum);
        pins.push_back(std::move(info));
    }

    std::ostringstream sv;
    sv << "// Generated by Circus testbench for `" << diagram.topModule << "`\n";
    sv << "`timescale 1ns/1ps\n\n";
    sv << "module " << tbName << ";\n";
    if (usesPkgEnum && !diagram.enums.empty()) {
        sv << "  import " << diagram.topModule << "_pkg::*;\n";
    }
    sv << "\n";

    if (!diagram.clockName.empty()) {
        sv << "  logic " << diagram.clockName << " = 1'b0;\n";
    }
    if (!diagram.resetName.empty()) {
        const std::string assertedVal = diagram.resetActiveLow ? "1'b0" : "1'b1";
        sv << "  logic " << diagram.resetName << " = " << assertedVal << ";\n";
    }

    for (const auto& p : pins) {
        sv << "  " << p.typeStr << " " << p.name;
        if (p.isInput) {
            sv << " = " << zeroLiteralForType(diagram, p.enumType);
        }
        sv << ";\n";
    }
    sv << "\n";

    // Instantiate DUT with named connections for clock, reset, and all pins.
    std::vector<std::string> dutConns;
    if (!diagram.clockName.empty()) {
        dutConns.push_back("." + diagram.clockName + "(" + diagram.clockName + ")");
    }
    if (!diagram.resetName.empty()) {
        dutConns.push_back("." + diagram.resetName + "(" + diagram.resetName + ")");
    }
    for (const auto& p : pins) {
        dutConns.push_back("." + p.name + "(" + p.name + ")");
    }

    sv << "  " << diagram.topModule << " dut (\n";
    for (size_t i = 0; i < dutConns.size(); ++i) {
        sv << "    " << dutConns[i];
        if (i + 1 < dutConns.size()) sv << ",";
        sv << "\n";
    }
    sv << "  );\n\n";

    // Clock oscillator (10 ns period).
    if (!diagram.clockName.empty()) {
        sv << "  always #5 " << diagram.clockName << " = ~" << diagram.clockName << ";\n\n";
    }

    sv << "  initial begin\n";
    sv << "    $dumpfile(\"" << diagram.topModule << ".vcd\");\n";
    sv << "    $dumpvars(0, " << tbName << ");\n\n";

    // Reset sequence honoring resetActiveLow.
    if (!diagram.resetName.empty()) {
        const std::string assertedVal   = diagram.resetActiveLow ? "1'b0" : "1'b1";
        const std::string deassertedVal = diagram.resetActiveLow ? "1'b1" : "1'b0";
        sv << "    // Assert reset for 2 cycles, then release\n";
        sv << "    " << diagram.resetName << " = " << assertedVal << ";\n";
        if (!diagram.clockName.empty()) {
            sv << "    repeat (2) @(posedge " << diagram.clockName << ");\n";
            sv << "    @(negedge " << diagram.clockName << ");\n";
        } else {
            sv << "    #20;\n";
        }
        sv << "    " << diagram.resetName << " = " << deassertedVal << ";\n\n";
    }

    // Run 40 cycles with clean, width-safe stimulus so the VCD shows activity.
    sv << "    // Run 40 cycles of deterministic stimulus\n";
    if (!diagram.clockName.empty()) {
        sv << "    for (int cycle = 0; cycle < 40; ++cycle) begin\n";
        sv << "      @(posedge " << diagram.clockName << ");\n";
        for (const auto& p : pins) {
            if (!p.isInput) continue;

            if (const EnumDef* enumDef = diagram.findEnum(p.enumType);
                enumDef && !enumDef->values.empty()) {
                // Cycle through valid enumerators cleanly without illegal enum casts.
                const size_t count = enumDef->values.size();
                if (count == 1) {
                    sv << "      " << p.name << " <= " << enumDef->values.begin()->second << ";\n";
                } else {
                    sv << "      case (cycle % " << count << ")\n";
                    size_t idx = 0;
                    for (const auto& [_, label] : enumDef->values) {
                        if (idx + 1 == count) {
                            sv << "        default: " << p.name << " <= " << label << ";\n";
                        } else {
                            sv << "        " << idx << ": " << p.name << " <= " << label << ";\n";
                        }
                        ++idx;
                    }
                    sv << "      endcase\n";
                }
            } else if (p.enumType.empty()) {
                if (p.width == 1) {
                    sv << "      " << p.name << " <= cycle[0];\n";
                } else if (p.width <= 32) {
                    sv << "      " << p.name << " <= cycle[" << (p.width - 1) << ":0];\n";
                } else {
                    sv << "      " << p.name << " <= {{" << (p.width - 32) << "{1'b0}}, cycle};\n";
                }
            }
        }
        sv << "    end\n\n";
        sv << "    @(posedge " << diagram.clockName << ");\n";
    } else {
        sv << "    #400;\n";
    }

    sv << "    $finish;\n";
    sv << "  end\n\n";
    sv << "endmodule\n";
    return sv.str();
}

} // namespace

detail::SvFileWrite detail::writeSvFile(const std::string& path, const std::string& content,
                                       bool overwriteExisting, std::string& error) {
    // O_EXCL protects names created concurrently and dangling symlinks as well.
    const int flags = O_WRONLY | O_CREAT | (overwriteExisting ? O_TRUNC : O_EXCL);
    const int fd = ::open(path.c_str(), flags, 0666);
    if (fd < 0) {
        if (!overwriteExisting && errno == EEXIST) return SvFileWrite::Exists;
        error = "Failed to open '" + path + "' for writing";
        return SvFileWrite::Error;
    }

    std::FILE* out = ::fdopen(fd, "wb");
    if (out == nullptr) {
        ::close(fd);
        error = "Failed to open '" + path + "' for writing";
        return SvFileWrite::Error;
    }
    const bool wroteAll = std::fwrite(content.data(), 1, content.size(), out) == content.size();
    if (std::fclose(out) != 0 || !wroteAll) {
        error = "Failed while writing '" + path + "'";
        return SvFileWrite::Error;
    }
    return SvFileWrite::Written;
}

namespace {

// Validates that a generated filename stem cannot escape `outDir` via path
// separators, drive letters / NTFS ADS (`:`), or `..` traversal components.
bool buildSafeOutputPath(const std::filesystem::path& outDir,
                         const std::string& rawStem,
                         const std::string& suffix,
                         std::filesystem::path& outPath,
                         std::string& errorOut) {
    if (rawStem.empty() || rawStem == "." || rawStem == ".." ||
        rawStem.find('/') != std::string::npos ||
        rawStem.find('\\') != std::string::npos ||
        rawStem.find(':') != std::string::npos ||
        rawStem.find("..") != std::string::npos ||
        rawStem.find('\0') != std::string::npos) {
        errorOut = "Refusing to generate file with unsafe name: '" + rawStem + "'";
        return false;
    }
    const std::filesystem::path rel(rawStem + suffix);
    if (rel.has_root_name() || rel.has_root_directory() || !rel.parent_path().empty()) {
        errorOut = "Refusing to generate file with unsafe name: '" + rawStem + "'";
        return false;
    }
    outPath = outDir / rel;
    return true;
}

} // namespace

GenerateResult generateRtlFromDiagram(const Diagram& diagram,
                                      const GenerateOptions& options) {
    namespace fs = std::filesystem;

    GenerateResult result;

    if (diagram.topModule.empty()) {
        result.error = "Cannot generate RTL: diagram topModule name is empty";
        return result;
    }
    if (options.outputDir.empty()) {
        result.error = "Cannot generate RTL: outputDir is empty";
        return result;
    }

    const fs::path outDir(options.outputDir);
    std::set<fs::path> paths;
    std::vector<std::pair<fs::path, std::string>> files;
    auto addFile = [&](const std::string& stem, const std::string& suffix, std::string content) {
        fs::path path;
        if (!buildSafeOutputPath(outDir, stem, suffix, path, result.error)) return false;
        if (!paths.insert(path).second) {
            result.error = "Multiple generated outputs use '" + path.string() + "'";
            return false;
        }
        files.emplace_back(std::move(path), std::move(content));
        return true;
    };

    // 1. Optional enum package (`<topModule>_pkg.sv`)
    if (!diagram.enums.empty()) {
        if (!addFile(diagram.topModule, "_pkg.sv", buildEnumPackageSv(diagram))) {
            return result;
        }
    }

    // 2. SystemVerilog interface files (`<iface.name>.sv`)
    for (const auto& iface : diagram.interfaces) {
        if (iface.name.empty()) {
            continue;
        }
        if (!addFile(iface.name, ".sv", buildInterfaceSv(diagram, iface))) {
            return result;
        }
    }

    // 3. Unique submodule files (`<moduleName>.sv`) — full FSM RTL when a block
    //    carries an FsmSpec, otherwise a clean module skeleton.
    const auto submodulePorts = inferAllSubmodulePorts(diagram);
    for (const auto& [modName, ports] : submodulePorts) {
        if (modName == diagram.topModule) {
            result.error = "Top module '" + modName + "' cannot instantiate itself";
            return result;
        }
        const DiagramBlock* fsmBlock = nullptr;
        for (const auto& blk : diagram.blocks) {
            if (blk.kind == BlockKind::Module && blk.moduleName == modName && blk.fsm.has_value()) {
                fsmBlock = &blk;
                break;
            }
        }
        std::string content;
        if (fsmBlock != nullptr) {
            std::vector<FsmPort> extraPorts;
            for (const auto& p : ports) {
                if (p.isClock || p.isReset || p.isInterface) continue;
                if (fsmBlock->fsm->exposeStatePort && p.name == "state_o") continue;
                FsmPort fp;
                fp.name     = p.name;
                fp.dir      = (p.dir == PortDir::Output) ? PortDir::Output : PortDir::Input;
                fp.width    = p.width;
                fp.enumType = p.enumType;
                extraPorts.push_back(std::move(fp));
            }
            content = generateFsmModuleSv(diagram, *fsmBlock, &extraPorts);
        } else {
            content = buildSubmoduleSv(diagram, modName, ports);
        }
        if (!addFile(modName, ".sv", std::move(content))) {
            return result;
        }
    }

    // 4. Top-level structural module (`<topModule>.sv`)
    if (!addFile(diagram.topModule, ".sv", buildTopModuleSv(diagram, submodulePorts))) {
        return result;
    }

    // 5. Optional Verilator-ready testbench (`tb_<topModule>.sv`)
    if (options.generateTestbench) {
        if (!addFile("tb_" + diagram.topModule, ".sv", buildTestbenchSv(diagram))) {
            return result;
        }
    }

    std::error_code ec;
    fs::create_directories(outDir, ec);
    if (ec) {
        result.error = "Failed to create output directory '" + options.outputDir +
                       "': " + ec.message();
        return result;
    }
    for (const auto& [path, content] : files) {
        const std::string file = path.string();
        switch (detail::writeSvFile(file, content, options.overwriteExisting, result.error)) {
            case detail::SvFileWrite::Written: result.writtenFiles.push_back(file); break;
            case detail::SvFileWrite::Exists:  result.skippedFiles.push_back(file); break;
            case detail::SvFileWrite::Error:   return result;
        }
    }

    result.ok = true;
    return result;
}

} // namespace circus
