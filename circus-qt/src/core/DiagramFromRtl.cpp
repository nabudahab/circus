// =============================================================================
// DiagramFromRtl.cpp - Builds an editable block Diagram from elaborated RTL
// =============================================================================
// Given an elaborated RtlDesign and a target module, builds a complete visual
// block diagram covering BOTH structural hierarchy and inline RTL logic:
//   * every submodule instance becomes a Module block,
//   * every top-level port (except clock/reset) becomes an input/output pin,
//   * every shared interface instance between two+ submodules becomes an
//     interface wire from initiator to target,
//   * every single-user local interface (e.g. `alu_if aluif()` attached only
//     to `alu`) is unpacked into its directional member signals (`aluif.op`,
//     `aluif.port_a`, `aluif.port_out`, `aluif.zero`, ...),
//   * every `always_comb` (mux/combinational logic) and `always_ff` (register)
//     block inside the module becomes a navigable block with its exact RTL
//     source line,
//   * continuous `assign` glue statements are traced via backward BFS so
//     submodules, registers, and `always_comb` blocks connect cleanly across
//     intermediate wires without drawing transitive spaghetti.
// =============================================================================

#include "core/SlangFrontend.hpp"

#include "core/DiagramIO.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <queue>
#include <set>
#include <string>
#include <vector>

namespace circus {

namespace {

// Lower-cases ASCII text for case-insensitive name matching.
std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// True for the conventional clock port names.
bool looksLikeClock(const std::string& name) {
    const std::string n = lowered(name);
    return n == "clk" || n == "clock";
}

// True for the conventional reset port names (active-low or active-high).
bool looksLikeReset(const std::string& name) {
    const std::string n = lowered(name);
    return n == "rst_n" || n == "rst" || n == "reset" || n == "reset_n" ||
           n == "resetn" || n == "rstn" || n == "n_rst" || n == "nrst";
}

// True for reset names that assert on a low level.
bool resetIsActiveLow(const std::string& name) {
    const std::string n = lowered(name);
    return n == "rst_n" || n == "reset_n" || n == "resetn" || n == "rstn" ||
           n == "n_rst" || n == "nrst";
}

// One end of a prospective wire: a block and the port on it.
struct Endpoint {
    std::string blockId;
    std::string port;     // empty for top-level pins
    int         width = 1;
    std::string enumType;
};

// Everything attached to one net/signal name in the top module.
struct NetEndpoints {
    std::vector<Endpoint> drivers; // outputs of modules/processes, or input pins
    std::vector<Endpoint> sinks;   // inputs of modules/processes, or output pins
};

// One block's attachment to a shared interface instance.
struct InterfaceUser {
    std::string blockId;
    std::string port;
    std::string modport;
    std::string interfaceName;
};

// Looks up an InterfaceDef by name inside `design.interfaces`.
const InterfaceDef* findInterfaceDef(const RtlDesign& design, const std::string& name) {
    for (const InterfaceDef& candidate : design.interfaces) {
        if (candidate.name == name) return &candidate;
    }
    return nullptr;
}

// Returns the direction of `sig` from the perspective of `modportName`.
// InterfaceSignal::dir is stored from the initiator modport's perspective, so
// a target modport flips Input <-> Output.
PortDir signalDirForModport(const InterfaceDef& def,
                            const InterfaceSignal& sig,
                            const std::string& modportName) {
    const bool isTarget = !modportName.empty() && !def.targetModport.empty() &&
                          modportName == def.targetModport &&
                          modportName != def.initiatorModport;
    if (!isTarget) return sig.dir;
    if (sig.dir == PortDir::Input) return PortDir::Output;
    if (sig.dir == PortDir::Output) return PortDir::Input;
    return PortDir::Inout;
}

// Looks up a signal's width and optional enumType from `top->signalTypes`,
// falling back to `fallbackWidth`/`fallbackEnum`.
void lookupSignalType(const RtlModule& top,
                      const std::string& sigName,
                      int& width,
                      std::string& enumType) {
    const auto it = top.signalTypes.find(sigName);
    if (it != top.signalTypes.end()) {
        if (it->second.width > 0) width = it->second.width;
        if (!it->second.enumType.empty()) enumType = it->second.enumType;
    }
}

// Formats a short human-readable summary of the outputs driven by a process
// block (shown as the block's subtitle on the canvas).
std::string summarizeOutputs(const std::vector<std::string>& outputs) {
    if (outputs.empty()) return "";
    std::string text = "drives: " + outputs[0];
    if (outputs.size() == 2) {
        text += ", " + outputs[1];
    } else if (outputs.size() > 2) {
        text += ", +" + std::to_string(outputs.size() - 1) + " more";
    }
    return text;
}

// Chooses a default hardware silhouette from the module/instance names.
// Purely visual: users can override any block's shape in the Inspector.
BlockShape inferDefaultShape(const std::string& moduleName, const std::string& instanceName) {
    const std::string m = lowered(moduleName);
    const std::string i = lowered(instanceName);
    if (m == "always_ff") return BlockShape::FlipFlop;
    if (m.find("alu") != std::string::npos || i == "alu") return BlockShape::Alu;
    if (m.find("mux") != std::string::npos || i.find("mux") != std::string::npos) {
        return BlockShape::Mux;
    }
    if (m.find("register_file") != std::string::npos || m.find("regfile") != std::string::npos ||
        i.find("registerfile") != std::string::npos || i.find("regfile") != std::string::npos) {
        return BlockShape::RegFile;
    }
    if (m.find("control") != std::string::npos || m.find("decode") != std::string::npos ||
        i.find("control") != std::string::npos) {
        return BlockShape::Control;
    }
    return BlockShape::Rectangle;
}

} // namespace

Diagram diagramFromRtl(const RtlDesign& design, const std::string& topModuleName) {
    Diagram diagram;
    diagram.topModule = topModuleName.empty() ? design.topModule : topModuleName;
    diagram.interfaces = design.interfaces;
    diagram.enums = design.enums;

    const RtlModule* top = design.findModule(diagram.topModule);
    if (top == nullptr) return diagram; // Nothing to draw; caller sees an empty diagram.

    // ---- 1. Clock and reset ---------------------------------------------------
    // Only the first of each is hidden; a second clock domain's clock stays
    // visible as a pin because it carries real structure.
    bool foundClock = false;
    bool foundReset = false;
    for (const RtlPort& port : top->ports) {
        if (port.isInterface || port.dir != PortDir::Input) continue;
        if (!foundClock && looksLikeClock(port.name)) {
            diagram.clockName = port.name;
            foundClock = true;
        } else if (!foundReset && looksLikeReset(port.name)) {
            diagram.resetName = port.name;
            diagram.resetActiveLow = resetIsActiveLow(port.name);
            foundReset = true;
        }
    }

    auto isClockOrReset = [&diagram](const std::string& sig) {
        return sig == diagram.clockName || sig == diagram.resetName ||
               looksLikeClock(sig) || looksLikeReset(sig);
    };

    // std::map keeps nets sorted by name, so wire order is deterministic.
    std::map<std::string, NetEndpoints> nets;
    std::map<std::string, std::vector<InterfaceUser>> interfaceUsers;

    // ---- 2. Top-level pins ----------------------------------------------------
    for (const RtlPort& port : top->ports) {
        // Interface ports of the top module have no pin shape on the canvas.
        if (port.isInterface) continue;
        if (port.name == diagram.clockName || port.name == diagram.resetName) continue;

        DiagramBlock pin;
        pin.id = "pin_" + port.name;
        pin.kind = port.dir == PortDir::Output ? BlockKind::OutputPin : BlockKind::InputPin;
        pin.instanceName = port.name;
        pin.width = port.width;
        pin.enumType = port.enumType;
        pin.source = port.location;
        diagram.blocks.push_back(pin);

        const Endpoint endpoint{pin.id, "", port.width, port.enumType};
        if (pin.kind == BlockKind::InputPin) {
            nets[port.name].drivers.push_back(endpoint);
        } else {
            nets[port.name].sinks.push_back(endpoint);
        }
    }

    // ---- 3. Submodule instances -----------------------------------------------
    for (const RtlInstance& inst : top->instances) {
        if (inst.isInterface) continue;

        DiagramBlock block;
        block.id = "b_" + inst.instanceName;
        block.kind = BlockKind::Module;
        block.shape = inferDefaultShape(inst.moduleName, inst.instanceName);
        block.moduleName = inst.moduleName;
        block.instanceName = inst.instanceName;
        // Prefer where the module is declared: that is the file a designer opens.
        block.source = inst.defLocation.isValid() ? inst.defLocation : inst.instLocation;
        diagram.blocks.push_back(block);

        for (const RtlConnection& conn : inst.connections) {
            if (conn.isInterface) {
                interfaceUsers[conn.netName].push_back(
                    {block.id, conn.portName, conn.modportName, conn.interfaceName});
                continue;
            }
            if (isClockOrReset(conn.netName)) continue;

            const Endpoint endpoint{block.id, conn.portName, conn.width, conn.enumType};
            NetEndpoints& net = nets[conn.netName];
            if (conn.dir == PortDir::Output || conn.dir == PortDir::Inout) {
                net.drivers.push_back(endpoint);
            }
            if (conn.dir == PortDir::Input || conn.dir == PortDir::Inout) {
                net.sinks.push_back(endpoint);
            }
        }
    }

    // ---- 4. Inline `always_comb` and `always_ff` blocks -----------------------
    // Pure structural wrappers (like `core_tile` or `examples/pipe`) have zero
    // process blocks; datapath-level modules (like Prism's `datapath.sv`) have
    // muxes and registers right inside the module body.
    std::set<std::string> processBlockIds;
    std::set<std::string> usedProcessNames;
    for (const RtlProcessBlock& proc : top->processes) {
        if (proc.outputs.empty()) continue;

        std::string uniqueName = proc.name;
        int suffix = 2;
        while (!usedProcessNames.insert(uniqueName).second) {
            uniqueName = proc.name + "_" + std::to_string(suffix++);
        }

        DiagramBlock block;
        block.id = "proc_" + uniqueName;
        block.kind = BlockKind::Module;
        block.shape = inferDefaultShape(proc.kind, uniqueName);
        block.moduleName = proc.kind; // "always_comb" or "always_ff"
        block.instanceName = uniqueName;
        block.description = summarizeOutputs(proc.outputs);
        block.source = proc.location;
        diagram.blocks.push_back(block);
        processBlockIds.insert(block.id);

        for (const std::string& outSig : proc.outputs) {
            if (isClockOrReset(outSig)) continue;
            int w = 1;
            std::string en;
            lookupSignalType(*top, outSig, w, en);
            nets[outSig].drivers.push_back({block.id, outSig, w, en});
        }
        for (const std::string& inSig : proc.inputs) {
            if (isClockOrReset(inSig)) continue;
            int w = 1;
            std::string en;
            lookupSignalType(*top, inSig, w, en);
            nets[inSig].sinks.push_back({block.id, inSig, w, en});
        }
    }

    int nextWireNumber = 1;
    auto nextWireId = [&nextWireNumber]() { return "w_" + std::to_string(nextWireNumber++); };
    std::set<std::string> drawn; // deduplicates (srcBlock.srcPort -> dstBlock.dstPort)

    // ---- 5. Interface wiring: multi-user bundles vs single-user local ifaces --
    // * If 2+ submodules share an interface instance (e.g. `core -> icache` via
    //   `fetch`), draw one clean Interface wire between them.
    // * If only 1 submodule uses a local interface instance (e.g. `alu(aluif)`
    //   where the parent module drives `aluif.op` / reads `aluif.port_out`),
    //   unpack each member signal into `nets["aluif.op"]` etc. so dataflow
    //   tracing connects it to the parent's muxes, registers, and other units!
    for (const auto& [ifaceInstName, users] : interfaceUsers) {
        std::string interfaceName;
        for (const InterfaceUser& user : users) {
            if (!user.interfaceName.empty()) {
                interfaceName = user.interfaceName;
                break;
            }
        }
        const InterfaceDef* def = findInterfaceDef(design, interfaceName);

        if (users.size() == 1 && def != nullptr) {
            const InterfaceUser& user = users.front();
            for (const InterfaceSignal& sig : def->signals) {
                const std::string scopedSig = ifaceInstName + "." + sig.name;
                if (isClockOrReset(sig.name)) continue;

                int w = sig.width;
                std::string en = sig.enumType;
                lookupSignalType(*top, scopedSig, w, en);

                const PortDir dir = signalDirForModport(*def, sig, user.modport);
                const Endpoint ep{user.blockId, sig.name, w, en};
                if (dir == PortDir::Output || dir == PortDir::Inout) {
                    nets[scopedSig].drivers.push_back(ep);
                }
                if (dir == PortDir::Input || dir == PortDir::Inout) {
                    nets[scopedSig].sinks.push_back(ep);
                }
            }
            continue;
        }

        const std::string initiatorModport = def != nullptr ? def->initiatorModport : "initiator";
        std::vector<const InterfaceUser*> initiators;
        std::vector<const InterfaceUser*> targets;
        for (const InterfaceUser& user : users) {
            (user.modport == initiatorModport ? initiators : targets).push_back(&user);
        }
        if (initiators.empty() && targets.size() > 1) {
            initiators.push_back(targets.front());
            targets.erase(targets.begin());
        }

        for (const InterfaceUser* from : initiators) {
            for (const InterfaceUser* to : targets) {
                if (from->blockId == to->blockId) continue;
                DiagramWire wire;
                wire.id = nextWireId();
                wire.sourceBlockId = from->blockId;
                wire.targetBlockId = to->blockId;
                wire.sourcePort = from->port;
                wire.targetPort = to->port;
                wire.kind = WireKind::Interface;
                wire.signalName = ifaceInstName;
                wire.interfaceName = interfaceName;
                wire.displayFormat = ValueFormat::Auto;
                diagram.wires.push_back(std::move(wire));
            }
        }
    }

    // ---- 6. Direct signal wires (exact same net/member name) ------------------
    // Track which (sinkBlock, sinkPort) pairs already have a direct driver so
    // step 7 only traces backward through `assign` glue for unresolved sinks.
    std::set<std::string> resolvedSinks;

    auto emitSignalWire = [&](const Endpoint& driver, const Endpoint& sink,
                              const std::string& signalName, int width,
                              const std::string& enumType) {
        if (driver.blockId == sink.blockId) return; // no self-loops
        const std::string key = driver.blockId + "." + driver.port + ">" +
                                sink.blockId + "." + sink.port;
        if (!drawn.insert(key).second) return;

        DiagramWire wire;
        wire.id = nextWireId();
        wire.sourceBlockId = driver.blockId;
        wire.targetBlockId = sink.blockId;
        wire.sourcePort = driver.port;
        wire.targetPort = sink.port;
        wire.kind = WireKind::Signal;
        wire.signalName = signalName;
        wire.width = width > 0 ? width : 1;
        wire.enumType = enumType;
        wire.displayFormat = ValueFormat::Auto;
        diagram.wires.push_back(std::move(wire));
        resolvedSinks.insert(sink.blockId + ":" + sink.port);
    };

    for (const auto& [netName, net] : nets) {
        for (const Endpoint& driver : net.drivers) {
            for (const Endpoint& sink : net.sinks) {
                int w = driver.width;
                std::string en = !driver.enumType.empty() ? driver.enumType : sink.enumType;
                lookupSignalType(*top, netName, w, en);
                emitSignalWire(driver, sink, netName, w, en);
            }
        }
    }

    // ---- 7. Trace continuous `assign` glue logic (bounded backward BFS) -------
    // Connects signals separated by simple `assign` aliases / 2-way muxes (e.g.
    // `full_ctif.control -> ctif.control -> aluif.op`, `full_imm -> imm ->
    // aluif.port_b`, `writeback -> rfif.write_data`).
    //
    // We intentionally cap fan-in (<= 3 RHS signals per assign) and depth (<= 2
    // hops) so huge multi-input boolean equations like `retire` don't explode
    // into hundreds of indirect wires, and we stop as soon as we hit the first
    // upstream block driver so intermediate muxes/registers stay in-line.
    if (!top->assignments.empty()) {
        std::map<std::string, std::vector<std::string>> assignRhsByLhs;
        for (const RtlAssignment& a : top->assignments) {
            std::vector<std::string> cleanRhs;
            for (const std::string& r : a.rhs) {
                if (isClockOrReset(r) || r == a.lhs) continue;
                if (std::find(cleanRhs.begin(), cleanRhs.end(), r) == cleanRhs.end()) {
                    cleanRhs.push_back(r);
                }
            }
            // Skip wide boolean glue expressions (e.g. 10-way stall/retire gates)
            // when expanding backwards so the diagram stays legible.
            if (cleanRhs.empty() || cleanRhs.size() > 3) continue;
            auto& rhsList = assignRhsByLhs[a.lhs];
            for (const std::string& r : cleanRhs) {
                if (std::find(rhsList.begin(), rhsList.end(), r) == rhsList.end()) {
                    rhsList.push_back(r);
                }
            }
        }

        constexpr int kMaxGlueDepth = 2;
        for (const auto& [sinkNet, net] : nets) {
            if (net.sinks.empty()) continue;

            // BFS backward from `sinkNet` through simple continuous `assign` edges.
            std::queue<std::pair<std::string, int>> frontier;
            std::set<std::string> visited;
            frontier.push({sinkNet, 0});
            visited.insert(sinkNet);

            std::vector<std::string> foundDriverNets;
            while (!frontier.empty()) {
                auto [cur, depth] = frontier.front();
                frontier.pop();

                if (cur != sinkNet) {
                    const auto drvIt = nets.find(cur);
                    if (drvIt != nets.end() && !drvIt->second.drivers.empty()) {
                        foundDriverNets.push_back(cur);
                        continue; // Stop here: don't bypass an intermediate block!
                    }
                }
                if (depth >= kMaxGlueDepth) continue;

                const auto rhsIt = assignRhsByLhs.find(cur);
                if (rhsIt == assignRhsByLhs.end()) continue;
                for (const std::string& prev : rhsIt->second) {
                    if (visited.insert(prev).second) {
                        frontier.push({prev, depth + 1});
                    }
                }
            }

            for (const Endpoint& sink : net.sinks) {
                for (const std::string& drvNet : foundDriverNets) {
                    const auto& drivers = nets.at(drvNet).drivers;
                    for (const Endpoint& driver : drivers) {
                        const std::string& wireSig =
                            (sinkNet.find('.') != std::string::npos) ? sinkNet : drvNet;
                        int w = sink.width > 1 ? sink.width : driver.width;
                        std::string en = !sink.enumType.empty() ? sink.enumType : driver.enumType;
                        lookupSignalType(*top, wireSig, w, en);
                        emitSignalWire(driver, sink, wireSig, w, en);
                    }
                }
            }
        }
    }

    // ---- 8. Prune disconnected process blocks ---------------------------------
    // Drops inline `always_comb`/`always_ff` blocks that ended up with no wires
    // (e.g. verification-only observation blocks or disabled generate branches).
    if (!processBlockIds.empty()) {
        std::set<std::string> connectedBlocks;
        for (const DiagramWire& w : diagram.wires) {
            connectedBlocks.insert(w.sourceBlockId);
            connectedBlocks.insert(w.targetBlockId);
        }
        diagram.blocks.erase(
            std::remove_if(diagram.blocks.begin(), diagram.blocks.end(),
                           [&](const DiagramBlock& b) {
                               return processBlockIds.count(b.id) > 0 &&
                                      connectedBlocks.count(b.id) == 0;
                           }),
            diagram.blocks.end());
    }

    // Give every block clean, non-overlapping coordinates right away.
    autoLayoutDiagram(diagram);
    return diagram;
}

// Chooses a default hardware silhouette from the module/instance names.
// Purely visual: users can override any block's shape in the Inspector.
BlockShape inferDefaultShape(const std::string& moduleName, const std::string& instanceName) {
    const std::string m = lowered(moduleName);
    const std::string i = lowered(instanceName);
    if (m == "always_ff") return BlockShape::FlipFlop;
    if (m.find("alu") != std::string::npos || i == "alu") return BlockShape::Alu;
    if (m.find("mux") != std::string::npos || i.find("mux") != std::string::npos) {
        return BlockShape::Mux;
    }
    if (m.find("register_file") != std::string::npos || m.find("regfile") != std::string::npos ||
        i.find("registerfile") != std::string::npos || i.find("regfile") != std::string::npos) {
        return BlockShape::RegFile;
    }
    if (m.find("control") != std::string::npos || m.find("decode") != std::string::npos ||
        i.find("control") != std::string::npos) {
        return BlockShape::Control;
    }
    return BlockShape::Rectangle;
}

} // namespace circus
