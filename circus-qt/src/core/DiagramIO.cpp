// =============================================================================
// DiagramIO.cpp - Save/load `.circus.json` diagrams and auto-layout helper
// =============================================================================

#include "core/DiagramIO.hpp"

#include "core/Json.hpp"
#include "core/ValueFormatter.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace circus {

namespace {

// -----------------------------------------------------------------------------
// Enum-to-string helpers for JSON persistence
// -----------------------------------------------------------------------------

std::string blockKindToString(BlockKind kind) {
    switch (kind) {
        case BlockKind::Module:    return "module";
        case BlockKind::InputPin:  return "input_pin";
        case BlockKind::OutputPin: return "output_pin";
    }
    return "module";
}

BlockKind blockKindFromString(const std::string& text) {
    if (text == "input_pin" || text == "input")   return BlockKind::InputPin;
    if (text == "output_pin" || text == "output") return BlockKind::OutputPin;
    return BlockKind::Module;
}

std::string wireKindToString(WireKind kind) {
    switch (kind) {
        case WireKind::Signal:    return "signal";
        case WireKind::Interface: return "interface";
    }
    return "signal";
}

WireKind wireKindFromString(const std::string& text) {
    if (text == "interface") return WireKind::Interface;
    return WireKind::Signal;
}

PortDir portDirFromString(const std::string& text) {
    if (text == "output") return PortDir::Output;
    if (text == "inout")  return PortDir::Inout;
    return PortDir::Input;
}

// -----------------------------------------------------------------------------
// Serialization helpers (Domain struct -> JsonValue)
// -----------------------------------------------------------------------------

JsonValue sourceLocationToJson(const SourceLocation& loc) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("file", loc.file);
    obj.set("line", loc.line);
    return obj;
}

SourceLocation sourceLocationFromJson(const JsonValue& obj) {
    SourceLocation loc;
    if (!obj.isObject()) {
        return loc;
    }
    loc.file = obj.atKey("file").asString();
    loc.line = static_cast<int>(obj.atKey("line").asInt(0));
    return loc;
}

// Serializes an EnumDef, preserving numeric enumerator order in an array so
// full 64-bit unsigned values survive round-trip cleanly.
JsonValue enumDefToJson(const EnumDef& e) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("name", e.name);
    if (!e.packageName.empty()) {
        obj.set("packageName", e.packageName);
    }
    obj.set("width", std::max(1, e.width));

    JsonValue valuesArr = JsonValue::makeArray();
    for (const auto& [numVal, label] : e.values) {
        JsonValue entry = JsonValue::makeObject();
        entry.set("name", label);
        // Store values that fit in signed 64-bit as JSON integers; larger
        // uint64 values are stored as decimal strings to avoid overflow.
        if (numVal <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            entry.set("value", static_cast<int64_t>(numVal));
        } else {
            entry.set("value", std::to_string(numVal));
        }
        valuesArr.push(std::move(entry));
    }
    obj.set("values", std::move(valuesArr));

    if (e.location.isValid()) {
        obj.set("location", sourceLocationToJson(e.location));
    }
    return obj;
}

// Parses a uint64_t from either a JSON integer or a decimal string.
bool parseUint64Field(const JsonValue& val, uint64_t& out) {
    if (val.isInt()) {
        int64_t signedVal = val.asInt();
        if (signedVal < 0) {
            return false;
        }
        out = static_cast<uint64_t>(signedVal);
        return true;
    }
    if (val.isString()) {
        const std::string s = val.asString();
        uint64_t parsed = 0;
        auto res = std::from_chars(s.data(), s.data() + s.size(), parsed);
        if (res.ec == std::errc{} && res.ptr == s.data() + s.size()) {
            out = parsed;
            return true;
        }
    }
    return false;
}

EnumDef enumDefFromJson(const JsonValue& obj) {
    EnumDef e;
    e.name        = obj.atKey("name").asString();
    e.packageName = obj.atKey("packageName").asString();
    e.width       = std::max(1, static_cast<int>(obj.atKey("width").asInt(1)));

    const JsonValue& vals = obj.atKey("values");
    if (vals.isArray()) {
        for (const auto& entry : vals.asArray()) {
            uint64_t numVal = 0;
            std::string label = entry.atKey("name").asString();
            if (!label.empty() && parseUint64Field(entry.atKey("value"), numVal)) {
                e.values[numVal] = label;
            }
        }
    } else if (vals.isObject()) {
        // Also accept map-style {"0": "ADD", "1": "SUB"} for hand-written JSON.
        for (const auto& [keyStr, labelVal] : vals.asObject()) {
            uint64_t numVal = 0;
            auto res = std::from_chars(keyStr.data(), keyStr.data() + keyStr.size(), numVal);
            if (res.ec == std::errc{} && res.ptr == keyStr.data() + keyStr.size()) {
                e.values[numVal] = labelVal.asString();
            }
        }
    }

    if (obj.hasKey("location")) {
        e.location = sourceLocationFromJson(obj.atKey("location"));
    }
    return e;
}

JsonValue interfaceDefToJson(const InterfaceDef& iface) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("name", iface.name);
    obj.set("clock", iface.clock);
    obj.set("reset", iface.reset);
    obj.set("initiatorModport", iface.initiatorModport);
    obj.set("targetModport", iface.targetModport);

    JsonValue sigsArr = JsonValue::makeArray();
    for (const auto& sig : iface.signals) {
        JsonValue sigObj = JsonValue::makeObject();
        sigObj.set("name", sig.name);
        sigObj.set("dir", portDirToString(sig.dir));
        sigObj.set("width", std::max(1, sig.width));
        if (!sig.enumType.empty()) {
            sigObj.set("enumType", sig.enumType);
        }
        sigsArr.push(std::move(sigObj));
    }
    obj.set("signals", std::move(sigsArr));

    if (iface.location.isValid()) {
        obj.set("location", sourceLocationToJson(iface.location));
    }
    return obj;
}

InterfaceDef interfaceDefFromJson(const JsonValue& obj) {
    InterfaceDef iface;
    iface.name             = obj.atKey("name").asString();
    iface.clock            = obj.atKey("clock").asString("clk");
    iface.reset            = obj.atKey("reset").asString("rst_n");
    iface.initiatorModport = obj.atKey("initiatorModport").asString("initiator");
    iface.targetModport    = obj.atKey("targetModport").asString("target");

    for (const auto& sigObj : obj.atKey("signals").asArray()) {
        InterfaceSignal sig;
        sig.name     = sigObj.atKey("name").asString();
        sig.dir      = portDirFromString(sigObj.atKey("dir").asString("output"));
        sig.width    = std::max(1, static_cast<int>(sigObj.atKey("width").asInt(1)));
        sig.enumType = sigObj.atKey("enumType").asString();
        iface.signals.push_back(std::move(sig));
    }

    if (obj.hasKey("location")) {
        iface.location = sourceLocationFromJson(obj.atKey("location"));
    }
    return iface;
}

JsonValue blockToJson(const DiagramBlock& b) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("id", b.id);
    obj.set("kind", blockKindToString(b.kind));
    if (!b.moduleName.empty()) {
        obj.set("moduleName", b.moduleName);
    }
    obj.set("instanceName", b.instanceName);
    obj.set("width", std::max(1, b.width));
    if (!b.enumType.empty()) {
        obj.set("enumType", b.enumType);
    }
    if (!b.description.empty()) {
        obj.set("description", b.description);
    }
    obj.set("x", b.x);
    obj.set("y", b.y);
    obj.set("w", b.w);
    obj.set("h", b.h);
    if (b.shape != BlockShape::Rectangle) {
        obj.set("shape", blockShapeToString(b.shape));
    }
    if (!b.customSvgPath.empty()) {
        obj.set("customSvgPath", b.customSvgPath);
    }
    if (b.source.isValid()) {
        obj.set("source", sourceLocationToJson(b.source));
    }
    return obj;
}

DiagramBlock blockFromJson(const JsonValue& obj) {
    DiagramBlock b;
    b.id            = obj.atKey("id").asString();
    b.kind          = blockKindFromString(obj.atKey("kind").asString("module"));
    b.shape         = blockShapeFromString(obj.atKey("shape").asString("rectangle"));
    b.customSvgPath = obj.atKey("customSvgPath").asString();
    b.moduleName    = obj.atKey("moduleName").asString();
    b.instanceName = obj.atKey("instanceName").asString();
    b.width        = std::max(1, static_cast<int>(obj.atKey("width").asInt(1)));
    b.enumType     = obj.atKey("enumType").asString();
    b.description  = obj.atKey("description").asString();
    b.x            = obj.atKey("x").asDouble(0.0);
    b.y            = obj.atKey("y").asDouble(0.0);
    b.w            = obj.atKey("w").asDouble(180.0);
    b.h            = obj.atKey("h").asDouble(90.0);
    if (b.w <= 0.0) b.w = 180.0;
    if (b.h <= 0.0) b.h = 90.0;
    if (obj.hasKey("source")) {
        b.source = sourceLocationFromJson(obj.atKey("source"));
    }
    return b;
}

JsonValue wireToJson(const DiagramWire& w) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("id", w.id);
    obj.set("sourceBlockId", w.sourceBlockId);
    obj.set("targetBlockId", w.targetBlockId);
    if (!w.sourcePort.empty()) {
        obj.set("sourcePort", w.sourcePort);
    }
    if (!w.targetPort.empty()) {
        obj.set("targetPort", w.targetPort);
    }
    obj.set("kind", wireKindToString(w.kind));
    if (!w.signalName.empty()) {
        obj.set("signalName", w.signalName);
    }
    if (!w.interfaceName.empty()) {
        obj.set("interfaceName", w.interfaceName);
    }
    obj.set("width", std::max(1, w.width));
    if (!w.enumType.empty()) {
        obj.set("enumType", w.enumType);
    }
    obj.set("displayFormat", valueFormatToString(w.displayFormat));
    if (w.pinned) {
        obj.set("pinned", true);
    }
    return obj;
}

DiagramWire wireFromJson(const JsonValue& obj) {
    DiagramWire w;
    w.id            = obj.atKey("id").asString();
    w.sourceBlockId = obj.atKey("sourceBlockId").asString();
    w.targetBlockId = obj.atKey("targetBlockId").asString();
    w.sourcePort    = obj.atKey("sourcePort").asString();
    w.targetPort    = obj.atKey("targetPort").asString();
    w.kind          = wireKindFromString(obj.atKey("kind").asString("signal"));
    w.signalName    = obj.atKey("signalName").asString();
    w.interfaceName = obj.atKey("interfaceName").asString();
    w.width         = std::max(1, static_cast<int>(obj.atKey("width").asInt(1)));
    w.enumType      = obj.atKey("enumType").asString();
    w.displayFormat = valueFormatFromString(obj.atKey("displayFormat").asString("Auto"));
    w.pinned        = obj.atKey("pinned").asBool(false);
    return w;
}

} // namespace

// -----------------------------------------------------------------------------
// Public save / load API
// -----------------------------------------------------------------------------

bool saveDiagramToFile(const Diagram& diagram,
                       const std::string& filePath,
                       std::string* errorOut) {
    namespace fs = std::filesystem;

    JsonValue root = JsonValue::makeObject();
    root.set("formatVersion", 1);
    root.set("topModule", diagram.topModule);
    root.set("clockName", diagram.clockName);
    root.set("resetName", diagram.resetName);
    root.set("resetActiveLow", diagram.resetActiveLow);

    JsonValue enumsArr = JsonValue::makeArray();
    for (const auto& e : diagram.enums) {
        enumsArr.push(enumDefToJson(e));
    }
    root.set("enums", std::move(enumsArr));

    JsonValue ifacesArr = JsonValue::makeArray();
    for (const auto& iface : diagram.interfaces) {
        ifacesArr.push(interfaceDefToJson(iface));
    }
    root.set("interfaces", std::move(ifacesArr));

    JsonValue blocksArr = JsonValue::makeArray();
    for (const auto& block : diagram.blocks) {
        blocksArr.push(blockToJson(block));
    }
    root.set("blocks", std::move(blocksArr));

    JsonValue wiresArr = JsonValue::makeArray();
    for (const auto& wire : diagram.wires) {
        wiresArr.push(wireToJson(wire));
    }
    root.set("wires", std::move(wiresArr));

    // Create parent directories automatically when saving into a new path.
    fs::path outPath(filePath);
    if (outPath.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(outPath.parent_path(), ec);
        if (ec) {
            if (errorOut) {
                *errorOut = "Failed to create directory '" + outPath.parent_path().string() +
                            "': " + ec.message();
            }
            return false;
        }
    }

    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (errorOut) {
            *errorOut = "Failed to open '" + filePath + "' for writing";
        }
        return false;
    }

    out << root.dump(2) << '\n';
    out.flush();
    if (!out.good()) {
        if (errorOut) {
            *errorOut = "Failed while writing diagram file '" + filePath + "'";
        }
        return false;
    }

    if (errorOut) {
        errorOut->clear();
    }
    return true;
}

bool loadDiagramFromFile(const std::string& filePath,
                         Diagram& diagramOut,
                         std::string* errorOut) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        if (errorOut) {
            *errorOut = "Failed to open diagram file '" + filePath + "'";
        }
        return false;
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        if (errorOut) {
            *errorOut = "Failed while reading diagram file '" + filePath + "'";
        }
        return false;
    }

    std::string parseError;
    JsonValue root = JsonValue::parse(buffer.str(), &parseError);
    if (!parseError.empty()) {
        if (errorOut) {
            *errorOut = parseError;
        }
        return false;
    }
    if (!root.isObject()) {
        if (errorOut) {
            *errorOut = "Diagram file '" + filePath + "' must contain a top-level JSON object";
        }
        return false;
    }

    // Build into a fresh Diagram first so `diagramOut` stays untouched on error.
    Diagram loaded;
    loaded.topModule      = root.atKey("topModule").asString("top");
    loaded.clockName      = root.atKey("clockName").asString("clk");
    loaded.resetName      = root.atKey("resetName").asString("rst_n");
    loaded.resetActiveLow = root.atKey("resetActiveLow").asBool(true);

    for (const auto& enumObj : root.atKey("enums").asArray()) {
        loaded.enums.push_back(enumDefFromJson(enumObj));
    }
    for (const auto& ifaceObj : root.atKey("interfaces").asArray()) {
        loaded.interfaces.push_back(interfaceDefFromJson(ifaceObj));
    }
    for (const auto& blockObj : root.atKey("blocks").asArray()) {
        loaded.blocks.push_back(blockFromJson(blockObj));
    }
    for (const auto& wireObj : root.atKey("wires").asArray()) {
        loaded.wires.push_back(wireFromJson(wireObj));
    }

    diagramOut = std::move(loaded);
    if (errorOut) {
        errorOut->clear();
    }
    return true;
}

// -----------------------------------------------------------------------------
// Layered left-to-right auto-layout
// -----------------------------------------------------------------------------

void autoLayoutDiagram(Diagram& diagram) {
    if (diagram.blocks.empty()) {
        return;
    }

    const size_t blockCount = diagram.blocks.size();

    // Map block ID -> index for fast wire endpoint lookups.
    std::map<std::string, size_t> idToIndex;
    for (size_t i = 0; i < blockCount; ++i) {
        idToIndex[diagram.blocks[i].id] = i;
    }

    // Count incoming/outgoing wires per block so tall modules automatically get
    // enough vertical height to avoid cramped port labels.
    std::vector<int> incomingCount(blockCount, 0);
    std::vector<int> outgoingCount(blockCount, 0);
    for (const auto& w : diagram.wires) {
        auto srcIt = idToIndex.find(w.sourceBlockId);
        auto dstIt = idToIndex.find(w.targetBlockId);
        if (srcIt != idToIndex.end()) {
            ++outgoingCount[srcIt->second];
        }
        if (dstIt != idToIndex.end()) {
            ++incomingCount[dstIt->second];
        }
    }

    // Partition blocks into InputPins, Modules, and OutputPins while sizing each
    // block cleanly for readability.
    std::vector<size_t> inputPins;
    std::vector<size_t> modules;
    std::vector<size_t> outputPins;
    std::vector<int>    moduleLocalIndex(blockCount, -1);

    for (size_t i = 0; i < blockCount; ++i) {
        auto& b = diagram.blocks[i];
        switch (b.kind) {
            case BlockKind::InputPin:
                b.w = std::max(140.0, 24.0 + static_cast<double>(b.instanceName.size()) * 9.0);
                b.h = 44.0;
                inputPins.push_back(i);
                break;
            case BlockKind::OutputPin:
                b.w = std::max(140.0, 24.0 + static_cast<double>(b.instanceName.size()) * 9.0);
                b.h = 44.0;
                outputPins.push_back(i);
                break;
            case BlockKind::Module: {
                const int maxSidePorts = std::max(incomingCount[i], outgoingCount[i]);
                const size_t titleChars = std::max(b.moduleName.size(), b.instanceName.size());
                b.w = std::max(190.0, 48.0 + static_cast<double>(titleChars) * 9.0);
                b.h = std::max(90.0, 52.0 + static_cast<double>(maxSidePorts) * 24.0);
                moduleLocalIndex[i] = static_cast<int>(modules.size());
                modules.push_back(i);
                break;
            }
        }
    }

    // Build a deduplicated directed graph between Module blocks so topological
    // layering reflects dataflow from left to right.
    const size_t modCount = modules.size();
    std::vector<std::set<size_t>> adj(modCount);
    std::vector<int> inDegree(modCount, 0);

    for (const auto& w : diagram.wires) {
        auto srcIt = idToIndex.find(w.sourceBlockId);
        auto dstIt = idToIndex.find(w.targetBlockId);
        if (srcIt == idToIndex.end() || dstIt == idToIndex.end()) {
            continue;
        }
        int u = moduleLocalIndex[srcIt->second];
        int v = moduleLocalIndex[dstIt->second];
        if (u >= 0 && v >= 0 && u != v) {
            if (adj[static_cast<size_t>(u)].insert(static_cast<size_t>(v)).second) {
                ++inDegree[static_cast<size_t>(v)];
            }
        }
    }

    // Kahn's topological layering with graceful cycle breaking:
    //   1. Start from all zero-in-degree modules at layer 0.
    //   2. Relax downstream modules to `max(layer[v], layer[u] + 1)`.
    //   3. If a feedback cycle prevents some modules from reaching in-degree 0,
    //      pick the remaining module with the smallest remaining in-degree
    //      (tie-breaking deterministically) and resume relaxation.
    std::vector<int>  modLayer(modCount, 0);
    std::vector<bool> visited(modCount, false);
    std::queue<size_t> ready;

    for (size_t u = 0; u < modCount; ++u) {
        if (inDegree[u] == 0) {
            ready.push(u);
            visited[u] = true;
        }
    }

    size_t visitedCount = ready.size();
    auto drainQueue = [&]() {
        while (!ready.empty()) {
            size_t u = ready.front();
            ready.pop();
            for (size_t v : adj[u]) {
                if (visited[v]) {
                    continue;
                }
                modLayer[v] = std::max(modLayer[v], modLayer[u] + 1);
                --inDegree[v];
                if (inDegree[v] <= 0) {
                    visited[v] = true;
                    ++visitedCount;
                    ready.push(v);
                }
            }
        }
    };

    drainQueue();

    // Break any remaining feedback cycles deterministically without looping forever.
    while (visitedCount < modCount) {
        size_t bestNode = modCount;
        for (size_t u = 0; u < modCount; ++u) {
            if (visited[u]) {
                continue;
            }
            if (bestNode == modCount ||
                inDegree[u] < inDegree[bestNode] ||
                (inDegree[u] == inDegree[bestNode] && modLayer[u] > modLayer[bestNode])) {
                bestNode = u;
            }
        }
        visited[bestNode] = true;
        ++visitedCount;
        ready.push(bestNode);
        drainQueue();
    }

    // Assign final column numbers:
    //   - Column 0: InputPins (if any exist)
    //   - Middle columns: Modules ordered by topological layer
    //   - Rightmost column: OutputPins (if any exist)
    int maxModLayer = 0;
    for (int layer : modLayer) {
        maxModLayer = std::max(maxModLayer, layer);
    }

    const int moduleStartCol = inputPins.empty() ? 0 : 1;
    int outputCol = 0;
    if (!modules.empty()) {
        outputCol = moduleStartCol + maxModLayer + 1;
    } else if (!inputPins.empty()) {
        outputCol = 1;
    }

    const int numCols = outputPins.empty()
        ? (modules.empty() ? (inputPins.empty() ? 0 : 1) : moduleStartCol + maxModLayer + 1)
        : outputCol + 1;

    std::vector<int> blockCol(blockCount, 0);
    std::vector<std::vector<size_t>> columns(static_cast<size_t>(numCols));

    for (size_t idx : inputPins) {
        blockCol[idx] = 0;
        columns[0].push_back(idx);
    }
    for (size_t m = 0; m < modCount; ++m) {
        size_t idx = modules[m];
        int col = moduleStartCol + modLayer[m];
        blockCol[idx] = col;
        columns[static_cast<size_t>(col)].push_back(idx);
    }
    for (size_t idx : outputPins) {
        blockCol[idx] = outputCol;
        columns[static_cast<size_t>(outputCol)].push_back(idx);
    }

    // Build incoming-edge lookup across all blocks (pins + modules) so we can
    // order each column by predecessor barycenter to minimize wire crossings.
    std::vector<std::vector<size_t>> predecessors(blockCount);
    for (const auto& w : diagram.wires) {
        auto srcIt = idToIndex.find(w.sourceBlockId);
        auto dstIt = idToIndex.find(w.targetBlockId);
        if (srcIt != idToIndex.end() && dstIt != idToIndex.end()) {
            if (blockCol[srcIt->second] < blockCol[dstIt->second]) {
                predecessors[dstIt->second].push_back(srcIt->second);
            }
        }
    }

    // Generous horizontal and vertical gaps leave clear room on every wire for
    // live simulation value pill badges (e.g. "ALU_ADD" or "0xDEADBEEF").
    constexpr double kStartX        = 60.0;
    constexpr double kStartY        = 60.0;
    constexpr double kHorizontalGap = 180.0;
    constexpr double kVerticalGap   = 64.0;

    // Track column widths and temporary Y centers for barycenter ordering.
    std::vector<double> colWidth(static_cast<size_t>(numCols), 0.0);
    std::vector<double> colHeight(static_cast<size_t>(numCols), 0.0);
    std::vector<double> approxCenterY(blockCount, 0.0);

    for (int c = 0; c < numCols; ++c) {
        auto& colBlocks = columns[static_cast<size_t>(c)];
        if (c > 0 && colBlocks.size() > 1) {
            std::stable_sort(colBlocks.begin(), colBlocks.end(), [&](size_t a, size_t b) {
                auto barycenter = [&](size_t idx) -> double {
                    const auto& preds = predecessors[idx];
                    if (preds.empty()) {
                        return std::numeric_limits<double>::max();
                    }
                    double sum = 0.0;
                    for (size_t p : preds) {
                        sum += approxCenterY[p];
                    }
                    return sum / static_cast<double>(preds.size());
                };
                return barycenter(a) < barycenter(b);
            });
        }

        double yCursor = 0.0;
        double maxW = 0.0;
        for (size_t idx : colBlocks) {
            const auto& blk = diagram.blocks[idx];
            maxW = std::max(maxW, blk.w);
            approxCenterY[idx] = yCursor + blk.h * 0.5;
            yCursor += blk.h + kVerticalGap;
        }
        colWidth[static_cast<size_t>(c)] = maxW;
        colHeight[static_cast<size_t>(c)] = colBlocks.empty() ? 0.0 : (yCursor - kVerticalGap);
    }

    double maxColHeight = 0.0;
    for (double h : colHeight) {
        maxColHeight = std::max(maxColHeight, h);
    }

    // Place every block with horizontally separated columns and vertically
    // centered alignment relative to the tallest column.
    double xCursor = kStartX;
    for (int c = 0; c < numCols; ++c) {
        const auto& colBlocks = columns[static_cast<size_t>(c)];
        const double verticalOffset = (maxColHeight - colHeight[static_cast<size_t>(c)]) * 0.5;
        double yCursor = kStartY + std::max(0.0, verticalOffset);

        for (size_t idx : colBlocks) {
            auto& blk = diagram.blocks[idx];
            // Center narrower blocks within their column for tidy alignment.
            const double xOffset = (colWidth[static_cast<size_t>(c)] - blk.w) * 0.5;
            blk.x = xCursor + xOffset;
            blk.y = yCursor;
            yCursor += blk.h + kVerticalGap;
        }

        if (!colBlocks.empty()) {
            xCursor += colWidth[static_cast<size_t>(c)] + kHorizontalGap;
        }
    }
}

} // namespace circus
