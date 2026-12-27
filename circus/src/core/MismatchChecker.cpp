// =============================================================================
// MismatchChecker.cpp - Static diagram-versus-RTL comparison
// =============================================================================
// The diagram is the designer's statement of intent, so this file only reports
// disagreements; it never edits either side.
//
// Severity: anything the diagram claims that the RTL does not do is an Error
// (missing instance/port/connection, wrong type, wrong width). Things the RTL
// has that the diagram does not show are Warnings (extra instance/port/
// connection), because leaving detail off a diagram can be deliberate.
//
// How connections are compared: the RTL is first turned into a Diagram by
// diagramFromRtl(), so both sides are lists of DiagramWires built by the same
// rules. Each wire is reduced to a key naming its two endpoints, and the two
// key sets are compared. Net names are ignored: a diagram may call a wire
// `data` while the RTL calls the net `data_q`.
//
// Findings are sorted by (severity, code, elementId, message) so the output
// order never depends on discovery order.
// =============================================================================

#include "core/MismatchChecker.hpp"

#include "core/SlangFrontend.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace circus {

namespace {

// One end of a wire, expressed by names rather than block ids so a diagram
// and an RTL-derived diagram can be compared.
struct Endpoint {
    bool        isPin = false;
    std::string name;  // instance name for modules, port name for pins
    std::string port;  // port on the module (empty for pins)

    // Stable text used both as a map key and in messages.
    std::string text() const {
        return isPin ? "pin " + name : name + "." + port;
    }
};

// A wire reduced to what the comparison needs.
struct Link {
    Endpoint            from;
    Endpoint            to;
    const DiagramWire*  wire = nullptr;

    // Key that ignores net names and wire kind: two links match when they join
    // the same two ports in the same direction.
    std::string key() const { return from.text() + " -> " + to.text(); }
    std::string reversedKey() const { return to.text() + " -> " + from.text(); }
};

// Builds an Endpoint for `block` with `port` on it.
Endpoint endpointFor(const DiagramBlock& block, const std::string& port) {
    Endpoint endpoint;
    endpoint.isPin = block.kind != BlockKind::Module;
    endpoint.name = block.instanceName;
    endpoint.port = endpoint.isPin ? "" : port;
    return endpoint;
}

// Converts every wire of `diagram` to a Link. A wire whose block id does not
// exist cannot be compared; it is reported through `problems` instead.
std::vector<Link> linksOf(const Diagram& diagram, std::vector<Finding>* problems) {
    std::map<std::string, const DiagramBlock*> blocksById;
    for (const auto& block : diagram.blocks) blocksById.emplace(block.id, &block);
    std::vector<Link> links;
    for (const DiagramWire& wire : diagram.wires) {
        const auto source = blocksById.find(wire.sourceBlockId);
        const auto target = blocksById.find(wire.targetBlockId);
        if (source == blocksById.end() || target == blocksById.end()) {
            if (problems != nullptr) {
                Finding finding;
                finding.severity = FindingSeverity::Error;
                finding.code = "invalid-wire";
                finding.elementId = wire.id;
                finding.message = "wire " + wire.id + " refers to a block that is not in the "
                                  "diagram; it was not compared with the RTL";
                problems->push_back(std::move(finding));
            }
            continue;
        }
        Link link;
        link.from = endpointFor(*source->second, wire.sourcePort);
        link.to = endpointFor(*target->second, wire.targetPort);
        link.wire = &wire;
        links.push_back(std::move(link));
    }
    return links;
}

// Short description of a wire for messages: "u_filter.out -> u_consumer.in".
std::string describeLink(const Link& link) {
    std::string text = link.from.text() + " -> " + link.to.text();
    if (link.wire != nullptr && link.wire->kind == WireKind::Interface) {
        text += " (interface " + link.wire->interfaceName + ")";
    }
    return text;
}

// Files a finding into `out`.
void addFinding(std::vector<Finding>& out, FindingSeverity severity, const std::string& code,
                const std::string& elementId, const std::string& message,
                const SourceLocation& location = {}) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.elementId = elementId;
    finding.message = message;
    finding.location = location;
    out.push_back(std::move(finding));
}

} // namespace

std::vector<Finding> checkDiagramAgainstRtl(const Diagram& diagram, const RtlDesign& rtl) {
    std::vector<Finding> findings;

    // ---- top module ---------------------------------------------------------------
    const RtlModule* top = rtl.findModule(diagram.topModule);
    if (top == nullptr) {
        std::string available;
        for (const RtlModule& module : rtl.modules) {
            available += (available.empty() ? "" : ", ") + module.name;
        }
        addFinding(findings, FindingSeverity::Error, "missing-top", "",
                   "top module '" + diagram.topModule + "' is not in the RTL (modules found: " +
                       (available.empty() ? "none" : available) +
                       "); no other check was run");
        return findings;
    }

    // The RTL as a diagram: same wire rules as the user's diagram, so the two
    // can be compared link by link. Its clock/reset names come from the RTL.
    const Diagram rtlDiagram = diagramFromRtl(rtl, diagram.topModule);

    // Clock and reset are never drawn, so they are never compared.
    const std::set<std::string> ignoredPorts = {diagram.clockName, diagram.resetName,
                                                rtlDiagram.clockName, rtlDiagram.resetName};

    // ---- instances and inline process blocks ---------------------------------------
    std::map<std::string, const DiagramBlock*> diagramModules;
    std::map<std::string, const DiagramBlock*> diagramInlineBlocks;
    std::map<std::string, const DiagramBlock*> diagramPins;
    for (const DiagramBlock& block : diagram.blocks) {
        if (block.kind != BlockKind::Module) {
            diagramPins[block.instanceName] = &block;
        } else if (isInlineProcessBlock(block)) {
            diagramInlineBlocks[block.instanceName] = &block;
        } else {
            diagramModules[block.instanceName] = &block;
        }
    }

    // Interface instances are drawn as wires, not blocks, so skip them here.
    std::map<std::string, const RtlInstance*> rtlInstances;
    for (const RtlInstance& inst : top->instances) {
        if (!inst.isInterface) rtlInstances[inst.instanceName] = &inst;
    }

    // Inline `always_comb` / `always_ff` blocks extracted from the top module.
    std::map<std::string, const DiagramBlock*> rtlProcesses;
    for (const DiagramBlock& block : rtlDiagram.blocks) {
        if (isInlineProcessBlock(block)) {
            rtlProcesses[block.instanceName] = &block;
        }
    }

    for (const auto& [name, block] : diagramModules) {
        const auto found = rtlInstances.find(name);
        if (found == rtlInstances.end()) {
            addFinding(findings, FindingSeverity::Error, "missing-instance", block->id,
                       "diagram has instance '" + name + "' (" + block->moduleName +
                           ") but top module '" + top->name + "' does not instantiate it",
                       block->source);
        } else if (found->second->moduleName != block->moduleName) {
            addFinding(findings, FindingSeverity::Error, "module-type-mismatch", block->id,
                       "instance '" + name + "' is drawn as module '" + block->moduleName +
                           "' but the RTL instantiates '" + found->second->moduleName + "'",
                       found->second->instLocation);
        }
    }
    for (const auto& [name, block] : diagramInlineBlocks) {
        const auto found = rtlProcesses.find(name);
        if (found != rtlProcesses.end()) {
            if (found->second->moduleName != block->moduleName) {
                addFinding(findings, FindingSeverity::Error, "module-type-mismatch", block->id,
                           "inline block '" + name + "' is drawn as '" + block->moduleName +
                               "' but the RTL declares '" + found->second->moduleName + "'",
                           found->second->source);
            }
            continue;
        }
        // Continuous `assign` nets (e.g. `assign sequential_pc = pc + 4;`) may
        // also be drawn as inline `always_comb` helper blocks.
        if (block->moduleName == "always_comb" && top->signalTypes.count(name) > 0) {
            continue;
        }
        addFinding(findings, FindingSeverity::Error, "missing-instance", block->id,
                   "diagram has inline block '" + name + "' (" + block->moduleName +
                       ") but top module '" + top->name + "' has no matching process or net",
                   block->source);
    }
    for (const auto& [name, inst] : rtlInstances) {
        if (diagramModules.count(name) == 0) {
            addFinding(findings, FindingSeverity::Warning, "extra-instance", "",
                       "RTL instance '" + name + "' (" + inst->moduleName +
                           ") is not in the diagram",
                       inst->instLocation);
        }
    }

    // ---- top-level pins ---------------------------------------------------------------
    std::map<std::string, const RtlPort*> rtlPorts;
    for (const RtlPort& port : top->ports) {
        // Top-level interface ports have no pin shape, so they are not compared.
        if (port.isInterface || ignoredPorts.count(port.name) > 0) continue;
        rtlPorts[port.name] = &port;
    }

    for (const auto& [name, pin] : diagramPins) {
        if (ignoredPorts.count(name) > 0) continue;
        const auto found = rtlPorts.find(name);
        if (found == rtlPorts.end()) {
            addFinding(findings, FindingSeverity::Error, "missing-top-port", pin->id,
                       "diagram has pin '" + name + "' but top module '" + top->name +
                           "' has no such port",
                       pin->source);
            continue;
        }
        const RtlPort& port = *found->second;
        // The diagram has no inout pin, so an inout port satisfies either kind.
        const bool dirOk = port.dir == PortDir::Inout ||
                           (pin->kind == BlockKind::InputPin && port.dir == PortDir::Input) ||
                           (pin->kind == BlockKind::OutputPin && port.dir == PortDir::Output);
        if (!dirOk) {
            addFinding(findings, FindingSeverity::Error, "port-dir-mismatch", pin->id,
                       "pin '" + name + "' is drawn as an " +
                           (pin->kind == BlockKind::InputPin ? "input" : "output") +
                           " but the RTL port is " + portDirToString(port.dir),
                       port.location);
        }
        if (pin->width != port.width) {
            addFinding(findings, FindingSeverity::Error, "width-mismatch", pin->id,
                       "pin '" + name + "' is " + std::to_string(pin->width) +
                           " bits in the diagram but " + std::to_string(port.width) +
                           " bits in the RTL",
                       port.location);
        }
    }
    for (const auto& [name, port] : rtlPorts) {
        if (diagramPins.count(name) == 0) {
            addFinding(findings, FindingSeverity::Warning, "extra-top-port", "",
                       "RTL top port '" + name + "' is not in the diagram", port->location);
        }
    }

    // ---- wires and interface connections -----------------------------------------------
    const std::vector<Link> diagramLinks = linksOf(diagram, &findings);
    const std::vector<Link> rtlLinks = linksOf(rtlDiagram, nullptr);

    // Compare every drawn wire, while using endpoint keys to detect missing links.
    std::set<std::string> diagramKeys;
    std::map<std::string, const Link*> rtlByKey;
    for (const Link& link : diagramLinks) diagramKeys.insert(link.key());
    for (const Link& link : rtlLinks) rtlByKey.emplace(link.key(), &link);

    // A link can only be judged when both of its ends exist on the other side.
    // If an instance or pin is missing, that is already reported above, and
    // repeating it for every attached wire would only add noise.
    auto endpointInRtl = [&](const Endpoint& endpoint) {
        return endpoint.isPin
                   ? rtlPorts.count(endpoint.name) > 0
                   : (rtlInstances.count(endpoint.name) > 0 || rtlProcesses.count(endpoint.name) > 0);
    };
    // Extra-connection warnings compare real module instances and top-level pins
    // (consistent with `extra-instance`, which treats inline always_comb/always_ff
    // blocks as optional abstractions without a declared port interface). Wires the
    // designer explicitly draws to/from inline blocks are still checked above via
    // `endpointInRtl` for missing-connection and width-mismatch errors.
    auto endpointInDiagram = [&](const Endpoint& endpoint) {
        return endpoint.isPin ? diagramPins.count(endpoint.name) > 0
                              : diagramModules.count(endpoint.name) > 0;
    };

    // Where to point the user in the RTL for a link: the instance or process it touches.
    auto rtlLocationOf = [&](const Link& link) {
        for (const Endpoint* endpoint : {&link.from, &link.to}) {
            if (endpoint->isPin) continue;
            const auto found = rtlInstances.find(endpoint->name);
            if (found != rtlInstances.end()) return found->second->instLocation;
            const auto procFound = rtlProcesses.find(endpoint->name);
            if (procFound != rtlProcesses.end()) return procFound->second->source;
        }
        return top->location;
    };

    for (const Link& diagramLink : diagramLinks) {
        if (!endpointInRtl(diagramLink.from) || !endpointInRtl(diagramLink.to)) continue;
        const std::string& wireId = diagramLink.wire->id;

        const auto match = rtlByKey.find(diagramLink.key());
        if (match == rtlByKey.end()) {
            std::string message = "diagram wire " + describeLink(diagramLink) +
                                  " has no matching connection in the RTL";
            if (rtlByKey.count(diagramLink.reversedKey()) > 0) {
                message += " (the RTL connects them in the opposite direction)";
            }
            addFinding(findings, FindingSeverity::Error, "missing-connection", wireId, message,
                       rtlLocationOf(diagramLink));
            continue;
        }

        const DiagramWire& drawn = *diagramLink.wire;
        const DiagramWire& actual = *match->second->wire;
        if (drawn.kind != actual.kind ||
            (drawn.kind == WireKind::Interface && drawn.interfaceName != actual.interfaceName)) {
            const std::string drawnText = drawn.kind == WireKind::Interface
                                              ? "interface '" + drawn.interfaceName + "'"
                                              : "a plain signal";
            const std::string actualText = actual.kind == WireKind::Interface
                                               ? "interface '" + actual.interfaceName + "'"
                                               : "a plain signal";
            addFinding(findings, FindingSeverity::Error, "interface-mismatch", wireId,
                       "wire " + diagramLink.from.text() + " -> " + diagramLink.to.text() +
                           " is drawn as " + drawnText + " but the RTL connects " + actualText,
                       rtlLocationOf(diagramLink));
        } else if (drawn.kind == WireKind::Signal && drawn.width != actual.width) {
            addFinding(findings, FindingSeverity::Error, "width-mismatch", wireId,
                       "wire " + describeLink(diagramLink) + " is " + std::to_string(drawn.width) +
                           " bits in the diagram but " + std::to_string(actual.width) +
                           " bits in the RTL",
                       rtlLocationOf(diagramLink));
        }
    }

    for (const auto& [key, rtlLink] : rtlByKey) {
        if (!endpointInDiagram(rtlLink->from) || !endpointInDiagram(rtlLink->to)) continue;
        if (diagramKeys.count(key) > 0) continue;
        std::string message = "RTL connects " + describeLink(*rtlLink) + " but the diagram has no such wire";
        if (diagramKeys.count(rtlLink->reversedKey()) > 0) {
            message += " (the diagram draws the opposite direction)";
        }
        addFinding(findings, FindingSeverity::Warning, "extra-connection", "", message,
                   rtlLocationOf(*rtlLink));
    }

    // ---- deterministic order ------------------------------------------------------------
    // Severity first (errors before warnings), then code, element and message.
    std::stable_sort(findings.begin(), findings.end(), [](const Finding& a, const Finding& b) {
        if (a.severity != b.severity) return a.severity < b.severity;
        if (a.code != b.code) return a.code < b.code;
        if (a.elementId != b.elementId) return a.elementId < b.elementId;
        return a.message < b.message;
    });
    return findings;
}

} // namespace circus
