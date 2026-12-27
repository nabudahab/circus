// =============================================================================
// DiagramIO.cpp - Save/load `.circus.json` diagrams and auto-layout helper
// =============================================================================

#include "core/DiagramIO.hpp"

#include "core/Json.hpp"
#include "core/ValueFormatter.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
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

JsonValue fsmPortToJson(const FsmPort& p) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("name", p.name);
    obj.set("dir", portDirToString(p.dir));
    obj.set("width", std::max(1, p.width));
    if (!p.enumType.empty()) {
        obj.set("enumType", p.enumType);
    }
    if (!p.defaultValue.empty()) {
        obj.set("defaultValue", p.defaultValue);
    }
    return obj;
}

FsmPort fsmPortFromJson(const JsonValue& obj, PortDir fallbackDir) {
    FsmPort p;
    p.name         = obj.atKey("name").asString();
    p.dir          = obj.hasKey("dir") ? portDirFromString(obj.atKey("dir").asString()) : fallbackDir;
    p.width        = std::max(1, static_cast<int>(obj.atKey("width").asInt(1)));
    p.enumType     = obj.atKey("enumType").asString();
    p.defaultValue = obj.atKey("defaultValue").asString();
    return p;
}

JsonValue fsmOutputAssignToJson(const FsmOutputAssign& a) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("signal", a.signal);
    obj.set("value", a.value);
    if (!a.condition.empty()) {
        obj.set("condition", a.condition);
    }
    return obj;
}

FsmOutputAssign fsmOutputAssignFromJson(const JsonValue& obj) {
    FsmOutputAssign a;
    a.signal    = obj.atKey("signal").asString();
    a.value     = obj.atKey("value").asString();
    a.condition = obj.atKey("condition").asString();
    return a;
}

JsonValue fsmSpecToJson(const FsmSpec& fsm) {
    JsonValue obj = JsonValue::makeObject();
    obj.set("stateTypeName", fsm.stateTypeName.empty() ? "state_t" : fsm.stateTypeName);
    obj.set("encoding", fsmEncodingToString(fsm.encoding));
    obj.set("resetKind", fsmResetKindToString(fsm.resetKind));
    if (fsm.exposeStatePort) {
        obj.set("exposeStatePort", true);
    }
    obj.set("showOutputsOnStates", fsm.showOutputsOnStates);
    if (!fsm.resetStateId.empty()) {
        obj.set("resetStateId", fsm.resetStateId);
    }

    JsonValue inputsArr = JsonValue::makeArray();
    for (const auto& p : fsm.inputs) {
        inputsArr.push(fsmPortToJson(p));
    }
    obj.set("inputs", std::move(inputsArr));

    JsonValue outputsArr = JsonValue::makeArray();
    for (const auto& p : fsm.outputs) {
        outputsArr.push(fsmPortToJson(p));
    }
    obj.set("outputs", std::move(outputsArr));

    JsonValue statesArr = JsonValue::makeArray();
    for (const auto& st : fsm.states) {
        JsonValue sObj = JsonValue::makeObject();
        sObj.set("id", st.id);
        sObj.set("name", st.name);
        if (!st.color.empty()) {
            sObj.set("color", st.color);
        }
        sObj.set("x", st.x);
        sObj.set("y", st.y);
        sObj.set("radius", st.radius > 10.0 ? st.radius : 52.0);
        if (!st.outputs.empty()) {
            JsonValue outArr = JsonValue::makeArray();
            for (const auto& oa : st.outputs) {
                outArr.push(fsmOutputAssignToJson(oa));
            }
            sObj.set("outputs", std::move(outArr));
        }
        statesArr.push(std::move(sObj));
    }
    obj.set("states", std::move(statesArr));

    JsonValue transArr = JsonValue::makeArray();
    for (const auto& tr : fsm.transitions) {
        JsonValue tObj = JsonValue::makeObject();
        tObj.set("id", tr.id);
        tObj.set("fromStateId", tr.fromStateId);
        tObj.set("toStateId", tr.toStateId);
        if (!tr.condition.empty()) {
            tObj.set("condition", tr.condition);
        }
        tObj.set("priority", tr.priority);
        if (tr.ctrlOffsetX != 0.0 || tr.ctrlOffsetY != 0.0) {
            tObj.set("ctrlOffsetX", tr.ctrlOffsetX);
            tObj.set("ctrlOffsetY", tr.ctrlOffsetY);
        }
        if (!tr.mealyOutputs.empty()) {
            JsonValue outArr = JsonValue::makeArray();
            for (const auto& oa : tr.mealyOutputs) {
                outArr.push(fsmOutputAssignToJson(oa));
            }
            tObj.set("mealyOutputs", std::move(outArr));
        }
        transArr.push(std::move(tObj));
    }
    obj.set("transitions", std::move(transArr));

    return obj;
}

FsmSpec fsmSpecFromJson(const JsonValue& obj) {
    FsmSpec fsm;
    fsm.stateTypeName       = obj.atKey("stateTypeName").asString("state_t");
    fsm.encoding            = fsmEncodingFromString(obj.atKey("encoding").asString("binary"));
    fsm.resetKind           = fsmResetKindFromString(obj.atKey("resetKind").asString("async"));
    fsm.exposeStatePort     = obj.atKey("exposeStatePort").asBool(false);
    fsm.showOutputsOnStates = obj.atKey("showOutputsOnStates").asBool(true);
    fsm.resetStateId        = obj.atKey("resetStateId").asString();

    for (const auto& pObj : obj.atKey("inputs").asArray()) {
        FsmPort p = fsmPortFromJson(pObj, PortDir::Input);
        p.dir = PortDir::Input;
        if (!p.name.empty()) {
            fsm.inputs.push_back(std::move(p));
        }
    }
    for (const auto& pObj : obj.atKey("outputs").asArray()) {
        FsmPort p = fsmPortFromJson(pObj, PortDir::Output);
        p.dir = PortDir::Output;
        if (!p.name.empty()) {
            fsm.outputs.push_back(std::move(p));
        }
    }
    for (const auto& sObj : obj.atKey("states").asArray()) {
        FsmState st;
        st.id     = sObj.atKey("id").asString();
        st.name   = sObj.atKey("name").asString();
        st.color  = sObj.atKey("color").asString();
        st.x      = sObj.atKey("x").asDouble(0.0);
        st.y      = sObj.atKey("y").asDouble(0.0);
        st.radius = sObj.atKey("radius").asDouble(52.0);
        if (st.radius < 20.0) st.radius = 52.0;
        for (const auto& oaObj : sObj.atKey("outputs").asArray()) {
            FsmOutputAssign oa = fsmOutputAssignFromJson(oaObj);
            if (!oa.signal.empty()) {
                st.outputs.push_back(std::move(oa));
            }
        }
        if (!st.id.empty()) {
            fsm.states.push_back(std::move(st));
        }
    }
    for (const auto& tObj : obj.atKey("transitions").asArray()) {
        FsmTransition tr;
        tr.id          = tObj.atKey("id").asString();
        tr.fromStateId = tObj.atKey("fromStateId").asString();
        tr.toStateId   = tObj.atKey("toStateId").asString();
        tr.condition   = tObj.atKey("condition").asString();
        tr.priority    = static_cast<int>(tObj.atKey("priority").asInt(0));
        tr.ctrlOffsetX = tObj.atKey("ctrlOffsetX").asDouble(0.0);
        tr.ctrlOffsetY = tObj.atKey("ctrlOffsetY").asDouble(0.0);
        for (const auto& oaObj : tObj.atKey("mealyOutputs").asArray()) {
            FsmOutputAssign oa = fsmOutputAssignFromJson(oaObj);
            if (!oa.signal.empty()) {
                tr.mealyOutputs.push_back(std::move(oa));
            }
        }
        if (!tr.id.empty()) {
            fsm.transitions.push_back(std::move(tr));
        }
    }
    return fsm;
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
    if (!b.childDiagram.empty()) {
        obj.set("childDiagram", b.childDiagram);
    }
    if (b.source.isValid()) {
        obj.set("source", sourceLocationToJson(b.source));
    }
    if (b.fsm.has_value()) {
        obj.set("fsm", fsmSpecToJson(*b.fsm));
    }
    return obj;
}

DiagramBlock blockFromJson(const JsonValue& obj) {
    DiagramBlock b;
    b.id            = obj.atKey("id").asString();
    b.kind          = blockKindFromString(obj.atKey("kind").asString("module"));
    b.shape         = blockShapeFromString(obj.atKey("shape").asString("rectangle"));
    b.customSvgPath = obj.atKey("customSvgPath").asString();
    b.childDiagram  = obj.atKey("childDiagram").asString();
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
    if (obj.hasKey("fsm") && obj.atKey("fsm").isObject()) {
        b.fsm = fsmSpecFromJson(obj.atKey("fsm"));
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
    if (!diagram.elaborationTop.empty()) {
        root.set("elaborationTop", diagram.elaborationTop);
    }
    if (!diagram.testbench.empty()) {
        root.set("testbench", diagram.testbench);
    }
    if (!diagram.vcdScope.empty()) {
        root.set("vcdScope", diagram.vcdScope);
    }
    auto setStringList = [&](const char* key, const std::vector<std::string>& items) {
        if (items.empty()) return;
        JsonValue arr = JsonValue::makeArray();
        for (const auto& s : items) arr.push(s);
        root.set(key, std::move(arr));
    };
    setStringList("rtlFiles", diagram.rtlFiles);
    setStringList("simFiles", diagram.simFiles);
    setStringList("includeDirs", diagram.includeDirs);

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
    // The editor also opens plain .json paths. Don't let an unrelated document
    // or a newer diagram format appear as an empty design that Save can replace.
    if (!root.hasKey("topModule") && !root.hasKey("blocks") && !root.hasKey("wires")) {
        if (errorOut) *errorOut = "No diagram fields found in '" + filePath + "'";
        return false;
    }
    if (root.hasKey("formatVersion") && root.atKey("formatVersion").asDouble() != 1.0) {
        if (errorOut) *errorOut = "Unsupported diagram format version in '" + filePath + "'";
        return false;
    }
    if (root.hasKey("topModule") && !root.atKey("topModule").isString()) {
        if (errorOut) *errorOut = "Diagram topModule must be a string";
        return false;
    }
    for (const char* key : {"blocks", "wires", "enums", "interfaces"}) {
        if (!root.hasKey(key)) continue;
        const auto& field = root.atKey(key);
        if (!field.isArray() || !std::all_of(field.asArray().begin(), field.asArray().end(),
                                              [](const JsonValue& item) { return item.isObject(); })) {
            if (errorOut) *errorOut = std::string("Diagram field '") + key + "' must be an array of objects";
            return false;
        }
    }

    // Build into a fresh Diagram first so `diagramOut` stays untouched on error.
    Diagram loaded;
    loaded.topModule      = root.atKey("topModule").asString("top");
    loaded.clockName      = root.atKey("clockName").asString("clk");
    loaded.resetName      = root.atKey("resetName").asString("rst_n");
    loaded.resetActiveLow = root.atKey("resetActiveLow").asBool(true);
    loaded.elaborationTop = root.atKey("elaborationTop").asString("");
    loaded.testbench      = root.atKey("testbench").asString("");
    loaded.vcdScope       = root.atKey("vcdScope").asString("");
    auto readStringList = [&](const char* key, std::vector<std::string>& out) {
        for (const auto& item : root.atKey(key).asArray()) {
            const std::string s = item.asString("");
            if (!s.empty()) out.push_back(s);
        }
    };
    readStringList("rtlFiles", loaded.rtlFiles);
    readStringList("simFiles", loaded.simFiles);
    readStringList("includeDirs", loaded.includeDirs);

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
// Sugiyama-style layered left-to-right auto-layout (hardware-aware)
// -----------------------------------------------------------------------------
// Turns any RTL-imported or hand-built diagram into a clean, compact schematic:
//   Phase 1: Size each block from its *grouped* unique neighbor connections
//            (matching Circus's default 1-wire-per-block-pair bundling so
//            high-fanout control units don't turn into giant skyscrapers).
//   Phase 2: Hardware-aware cycle breaking — detect feedback loops and reverse
//            back-edges preferentially at FlipFlop (`always_ff`) registers and
//            RegFile writeback loops so forward dataflow stays left-to-right.
//   Phase 3: Balanced longest-path layering (ASAP + ALAP slack compaction) so
//            the graph uses compact columns instead of 14 nearly-empty ones.
//   Phase 4: Forward and backward barycenter sweeps reduce wire crossings.
//   Phase 5: Vertical Y-relaxation — gently pulls each block toward the average
//            Y-center of its connected neighbors while strictly preserving
//            non-overlapping vertical gaps.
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

    // Phase 1: Count *grouped* incoming/outgoing connections per block.
    // Unpinned wires between the same (src -> dst) collapse to 1 visual wire;
    // pinned wires each count as their own visible port.
    std::vector<std::set<size_t>> uniqueInNeighbors(blockCount);
    std::vector<std::set<size_t>> uniqueOutNeighbors(blockCount);
    std::vector<int> pinnedIn(blockCount, 0);
    std::vector<int> pinnedOut(blockCount, 0);
    std::map<std::pair<size_t, size_t>, int> edgeWeight;

    for (const auto& w : diagram.wires) {
        auto srcIt = idToIndex.find(w.sourceBlockId);
        auto dstIt = idToIndex.find(w.targetBlockId);
        if (srcIt == idToIndex.end() || dstIt == idToIndex.end()) continue;
        const size_t u = srcIt->second;
        const size_t v = dstIt->second;
        if (u == v) continue;
        edgeWeight[{u, v}] += 1;
        if (w.pinned) {
            ++pinnedOut[u];
            ++pinnedIn[v];
        } else {
            uniqueOutNeighbors[u].insert(v);
            uniqueInNeighbors[v].insert(u);
        }
    }

    // Partition blocks into InputPins, Modules, and OutputPins with compact,
    // readable dimensions sized to their grouped port counts.
    std::vector<size_t> inputPins;
    std::vector<size_t> modules;
    std::vector<size_t> outputPins;
    std::vector<int>    moduleLocalIndex(blockCount, -1);

    for (size_t i = 0; i < blockCount; ++i) {
        auto& b = diagram.blocks[i];
        switch (b.kind) {
            case BlockKind::InputPin:
                b.w = std::max(140.0, 24.0 + static_cast<double>(b.instanceName.size()) * 8.5);
                b.h = 44.0;
                inputPins.push_back(i);
                break;
            case BlockKind::OutputPin:
                b.w = std::max(140.0, 24.0 + static_cast<double>(b.instanceName.size()) * 8.5);
                b.h = 44.0;
                outputPins.push_back(i);
                break;
            case BlockKind::Module: {
                const int inPorts  = static_cast<int>(uniqueInNeighbors[i].size()) + pinnedIn[i];
                const int outPorts = static_cast<int>(uniqueOutNeighbors[i].size()) + pinnedOut[i];
                const int maxSidePorts = std::max({inPorts, outPorts, 1});
                const size_t titleChars = std::max(b.moduleName.size(), b.instanceName.size());
                b.w = std::clamp(48.0 + static_cast<double>(titleChars) * 8.5, 185.0, 260.0);
                // Compact iconic height: bus-rail wires attach on top/bottom
                // edges instead of bloating the left/right port list, so cap
                // auto-layout card height cleanly around 180px.
                const double extraDesc = b.description.empty() ? 0.0 : 16.0;
                const int visibleRows = std::min(maxSidePorts, 5);
                b.h = std::max(88.0, 62.0 + extraDesc + static_cast<double>(visibleRows) * 22.0);
                moduleLocalIndex[i] = static_cast<int>(modules.size());
                modules.push_back(i);
                break;
            }
        }
    }

    // Phase 2: Build the module-to-module directed graph and break feedback
    // cycles in a hardware-aware way (preferring to break edges that feed back
    // into FlipFlop registers or RegFile writeback ports).
    const size_t modCount = modules.size();
    std::vector<std::set<size_t>> rawAdj(modCount);
    for (const auto& [uv, weight] : edgeWeight) {
        (void)weight;
        const int u = moduleLocalIndex[uv.first];
        const int v = moduleLocalIndex[uv.second];
        if (u >= 0 && v >= 0 && u != v) {
            rawAdj[static_cast<size_t>(u)].insert(static_cast<size_t>(v));
        }
    }

    // Priority score for choosing the next node when breaking a cycle:
    //   - Lower score = placed earlier (further left).
    //   - Control/decode/fetch/regfile start earlier; FlipFlops/exceptions/
    //     writeback sit later so feedback edges naturally flow backward.
    auto startPriority = [&](size_t modIdx) -> int {
        const auto& blk = diagram.blocks[modules[modIdx]];
        if (blk.shape == BlockShape::Control) return 0;
        if (blk.shape == BlockShape::RegFile) return 1;
        if (blk.shape == BlockShape::Alu)     return 2;
        if (blk.shape == BlockShape::Mux)     return 3;
        if (blk.shape == BlockShape::FlipFlop) return 4;
        return 2;
    };

    // Build a clean DAG (`dagAdj`) by ordering modules with a deterministic
    // topological peel + hardware-aware cycle breaker. Edges going from a
    // later node to an earlier node in this order are treated as feedback arcs.
    std::vector<int> remIn(modCount, 0);
    for (size_t u = 0; u < modCount; ++u) {
        for (size_t v : rawAdj[u]) ++remIn[v];
    }

    std::vector<bool> placed(modCount, false);
    std::vector<size_t> topoOrder;
    topoOrder.reserve(modCount);
    std::vector<int> topoRank(modCount, 0);

    while (topoOrder.size() < modCount) {
        size_t best = modCount;
        for (size_t u = 0; u < modCount; ++u) {
            if (placed[u]) continue;
            if (best == modCount) {
                best = u;
                continue;
            }
            // Prefer zero in-degree first; otherwise smallest remaining in-degree,
            // breaking ties by hardware stage priority (Control -> RegFile -> ALU -> FF).
            const bool uZero = (remIn[u] == 0);
            const bool bZero = (remIn[best] == 0);
            if (uZero != bZero) {
                if (uZero) best = u;
            } else if (remIn[u] != remIn[best]) {
                if (remIn[u] < remIn[best]) best = u;
            } else if (startPriority(u) != startPriority(best)) {
                if (startPriority(u) < startPriority(best)) best = u;
            }
        }
        placed[best] = true;
        topoRank[best] = static_cast<int>(topoOrder.size());
        topoOrder.push_back(best);
        for (size_t v : rawAdj[best]) {
            if (!placed[v]) --remIn[v];
        }
    }

    // Keep only forward edges (u -> v where topoRank[u] < topoRank[v]) in the DAG.
    std::vector<std::vector<size_t>> dagAdj(modCount);
    std::vector<std::vector<size_t>> dagPred(modCount);
    for (size_t u = 0; u < modCount; ++u) {
        for (size_t v : rawAdj[u]) {
            if (topoRank[u] < topoRank[v]) {
                dagAdj[u].push_back(v);
                dagPred[v].push_back(u);
            }
        }
    }

    // Phase 3: Balanced layering (ASAP + slack compaction).
    // Standard longest-path layering can create long chains of 1-node columns
    // (12+ columns wide). We compute ASAP layers, then cap the total number of
    // module columns to a readable aspect ratio (~4–6 columns for 15–30 blocks)
    // by folding nodes with slack into balanced columns while keeping edges
    // flowing left-to-right wherever possible.
    std::vector<int> modLayer(modCount, 0);
    for (size_t u : topoOrder) {
        for (size_t v : dagAdj[u]) {
            modLayer[v] = std::max(modLayer[v], modLayer[u] + 1);
        }
    }

    int maxModLayer = 0;
    for (int l : modLayer) maxModLayer = std::max(maxModLayer, l);

    // Pull source-only / slack nodes rightward toward their consumers (ALAP
    // tightening) so wires stay short instead of spanning 6 empty columns.
    for (auto it = topoOrder.rbegin(); it != topoOrder.rend(); ++it) {
        const size_t u = *it;
        if (dagAdj[u].empty()) continue;
        int minSuccLayer = maxModLayer;
        for (size_t v : dagAdj[u]) {
            minSuccLayer = std::min(minSuccLayer, modLayer[v]);
        }
        if (minSuccLayer - 1 > modLayer[u]) {
            modLayer[u] = minSuccLayer - 1;
        }
    }

    // Compact sparse tail/middle layers when the graph has many columns with
    // only 1-2 blocks: target ~sqrt(N) balanced module columns (e.g. 5 for 20
    // modules) so the schematic fills a clean widescreen aspect ratio without
    // leaving sparse 1-2 block holes in the middle.
    const int targetCols = std::max(3, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(modCount)))));
    if (maxModLayer + 1 > targetCols && maxModLayer > 0) {
        for (size_t u = 0; u < modCount; ++u) {
            modLayer[u] = (modLayer[u] * (targetCols - 1) + maxModLayer / 2) / maxModLayer;
        }
        maxModLayer = 0;
        for (int l : modLayer) maxModLayer = std::max(maxModLayer, l);
    }

    // Light column load-balancing: if a column has significantly more blocks
    // than an adjacent column and a block can slide without violating any
    // forward DAG edge, move it to even out column heights.
    if (maxModLayer >= 1) {
        const int numModCols = maxModLayer + 1;
        std::vector<int> colCount(static_cast<size_t>(numModCols), 0);
        for (int l : modLayer) ++colCount[static_cast<size_t>(l)];
        for (int pass = 0; pass < 3; ++pass) {
            for (size_t u = 0; u < modCount; ++u) {
                const int c = modLayer[u];
                int minAllowed = 0;
                int maxAllowed = maxModLayer;
                for (size_t p : dagPred[u]) {
                    minAllowed = std::max(minAllowed, modLayer[p] + 1);
                }
                for (size_t v : dagAdj[u]) {
                    maxAllowed = std::min(maxAllowed, modLayer[v] - 1);
                }
                // Try sliding left or right into a less-crowded legal column.
                int bestCol = c;
                if (c + 1 <= maxAllowed && colCount[static_cast<size_t>(c + 1)] + 1 < colCount[static_cast<size_t>(c)]) {
                    bestCol = c + 1;
                } else if (c - 1 >= minAllowed && colCount[static_cast<size_t>(c - 1)] + 1 < colCount[static_cast<size_t>(c)]) {
                    bestCol = c - 1;
                }
                if (bestCol != c) {
                    --colCount[static_cast<size_t>(c)];
                    ++colCount[static_cast<size_t>(bestCol)];
                    modLayer[u] = bestCol;
                }
            }
        }
    }

    // Assign final column numbers: InputPins (col 0), Modules, OutputPins (last).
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
        const size_t idx = modules[m];
        const int col = moduleStartCol + modLayer[m];
        blockCol[idx] = col;
        columns[static_cast<size_t>(col)].push_back(idx);
    }
    for (size_t idx : outputPins) {
        blockCol[idx] = outputCol;
        columns[static_cast<size_t>(outputCol)].push_back(idx);
    }

    // Build weighted neighbor lists across ALL blocks (pins + modules) for
    // Sugiyama crossing minimization and vertical Y-relaxation.
    std::vector<std::vector<std::pair<size_t, int>>> leftNeighbors(blockCount);
    std::vector<std::vector<std::pair<size_t, int>>> rightNeighbors(blockCount);
    for (const auto& [uv, w] : edgeWeight) {
        const size_t u = uv.first;
        const size_t v = uv.second;
        if (blockCol[u] < blockCol[v]) {
            leftNeighbors[v].push_back({u, w});
            rightNeighbors[u].push_back({v, w});
        } else if (blockCol[v] < blockCol[u]) {
            // Feedback arc: still keep u and v vertically close!
            leftNeighbors[u].push_back({v, w});
            rightNeighbors[v].push_back({u, w});
        }
    }

    // Phase 4: Multi-pass forward & backward Sugiyama barycenter sweeps to
    // minimize wire crossings across all columns.
    std::vector<double> orderPos(blockCount, 0.0);
    auto refreshOrderPos = [&]() {
        for (int c = 0; c < numCols; ++c) {
            const auto& col = columns[static_cast<size_t>(c)];
            for (size_t r = 0; r < col.size(); ++r) {
                orderPos[col[r]] = static_cast<double>(r);
            }
        }
    };
    refreshOrderPos();

    std::vector<double> score(blockCount);
    auto sortColumnByBarycenter = [&](int c, bool useLeft) {
        auto& col = columns[static_cast<size_t>(c)];
        if (col.size() <= 1) return;
        for (size_t idx : col) {
            const auto& nbrs = useLeft ? leftNeighbors[idx] : rightNeighbors[idx];
            if (nbrs.empty()) {
                score[idx] = orderPos[idx];
            } else {
                double num = 0.0;
                double den = 0.0;
                for (const auto& [nbr, w] : nbrs) {
                    num += orderPos[nbr] * static_cast<double>(w);
                    den += static_cast<double>(w);
                }
                score[idx] = num / den;
            }
        }
        std::stable_sort(col.begin(), col.end(), [&](size_t a, size_t b) {
            return score[a] < score[b];
        });
        for (size_t r = 0; r < col.size(); ++r) {
            orderPos[col[r]] = static_cast<double>(r);
        }
    };

    for (int sweep = 0; sweep < 6; ++sweep) {
        for (int c = 1; c < numCols; ++c) sortColumnByBarycenter(c, true);
        for (int c = numCols - 2; c >= 0; --c) sortColumnByBarycenter(c, false);
    }

    // Phase 5: Initial coordinate placement + vertical Y-relaxation.
    // Generous horizontal channels leave room for wire labels & routing lanes;
    // vertical relaxation aligns connected blocks cleanly with zero overlap.
    constexpr double kStartX        = 60.0;
    constexpr double kStartY        = 60.0;
    constexpr double kHorizontalGap = 250.0;
    constexpr double kVerticalGap   = 56.0;

    std::vector<double> colWidth(static_cast<size_t>(numCols), 0.0);
    std::vector<double> colHeight(static_cast<size_t>(numCols), 0.0);
    for (int c = 0; c < numCols; ++c) {
        double h = 0.0;
        for (size_t idx : columns[static_cast<size_t>(c)]) {
            colWidth[static_cast<size_t>(c)] = std::max(colWidth[static_cast<size_t>(c)], diagram.blocks[idx].w);
            h += diagram.blocks[idx].h + kVerticalGap;
        }
        if (h > 0.0) h -= kVerticalGap;
        colHeight[static_cast<size_t>(c)] = h;
    }

    double maxColHeight = 0.0;
    for (double h : colHeight) maxColHeight = std::max(maxColHeight, h);

    double xCursor = kStartX;
    for (int c = 0; c < numCols; ++c) {
        const auto& colBlocks = columns[static_cast<size_t>(c)];
        double yCursor = kStartY + std::max(0.0, (maxColHeight - colHeight[static_cast<size_t>(c)]) * 0.5);
        for (size_t idx : colBlocks) {
            auto& blk = diagram.blocks[idx];
            blk.x = xCursor + (colWidth[static_cast<size_t>(c)] - blk.w) * 0.5;
            blk.y = yCursor;
            yCursor += blk.h + kVerticalGap;
        }
        if (!colBlocks.empty()) {
            xCursor += colWidth[static_cast<size_t>(c)] + kHorizontalGap;
        }
    }

    // Iterative Y-relaxation: gently pull each block toward its neighbors'
    // weighted average Y-center, then enforce top-to-bottom non-overlap gaps.
    for (int iter = 0; iter < 4; ++iter) {
        for (int c = 0; c < numCols; ++c) {
            const auto& col = columns[static_cast<size_t>(c)];
            if (col.empty()) continue;

            // Compute desired Y for each block in this column.
            for (size_t idx : col) {
                double num = 0.0;
                double den = 0.0;
                for (const auto& [nbr, w] : leftNeighbors[idx]) {
                    num += (diagram.blocks[nbr].y + diagram.blocks[nbr].h * 0.5) * static_cast<double>(w);
                    den += static_cast<double>(w);
                }
                for (const auto& [nbr, w] : rightNeighbors[idx]) {
                    num += (diagram.blocks[nbr].y + diagram.blocks[nbr].h * 0.5) * static_cast<double>(w);
                    den += static_cast<double>(w);
                }
                if (den > 0.0) {
                    const double desiredCenterY = num / den;
                    const double currentCenterY = diagram.blocks[idx].y + diagram.blocks[idx].h * 0.5;
                    const double blended = currentCenterY * 0.4 + desiredCenterY * 0.6;
                    diagram.blocks[idx].y = blended - diagram.blocks[idx].h * 0.5;
                }
            }

            // Enforce minimum vertical spacing top-to-bottom (preserving order).
            for (size_t r = 1; r < col.size(); ++r) {
                const auto& prev = diagram.blocks[col[r - 1]];
                auto& curr = diagram.blocks[col[r]];
                const double minY = prev.y + prev.h + kVerticalGap;
                if (curr.y < minY) {
                    curr.y = minY;
                }
            }
        }
    }

    // Normalize top margin so the topmost block always sits cleanly at kStartY.
    double minY = std::numeric_limits<double>::max();
    for (const auto& blk : diagram.blocks) {
        minY = std::min(minY, blk.y);
    }
    if (minY < std::numeric_limits<double>::max()) {
        const double shiftY = kStartY - minY;
        for (auto& blk : diagram.blocks) {
            blk.y = std::round((blk.y + shiftY) / 10.0) * 10.0;
            blk.x = std::round(blk.x / 10.0) * 10.0;
        }
    }
}

std::string resolveChildDiagramPath(const DiagramBlock& block,
                                    const std::string& parentDiagramPath) {
    if (!isSubmoduleBlock(block) || parentDiagramPath.empty()) {
        return {};
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path inputPath(parentDiagramPath);
    const bool parentIsFile = fs::is_regular_file(inputPath, ec);
    const fs::path parentDir = parentIsFile ? inputPath.parent_path() : inputPath;
    // A bare filename has an empty parent path. Joining it with a sibling
    // filename resolves that sibling in the current working directory.

    auto tryCandidate = [&](const fs::path& candidate) -> std::string {
        std::error_code candEc;
        if (!fs::is_regular_file(candidate, candEc)) {
            return {};
        }
        if (parentIsFile) {
            std::error_code eqEc;
            if (fs::equivalent(candidate, inputPath, eqEc) && !eqEc) {
                return {};
            }
        }
        std::error_code absEc;
        const fs::path normalized = fs::weakly_canonical(candidate, absEc);
        return (absEc ? candidate : normalized).string();
    };

    // 1. Explicit childDiagram field (relative to parentDir if not absolute).
    if (!block.childDiagram.empty()) {
        fs::path explicitPath(block.childDiagram);
        if (explicitPath.is_relative()) {
            explicitPath = parentDir / explicitPath;
        }
        if (std::string resolved = tryCandidate(explicitPath); !resolved.empty()) {
            return resolved;
        }
    }

    // Reject path separators in auto-discovered module/instance names so a
    // crafted name cannot probe outside `parentDir`.
    auto isSafeFileStem = [](const std::string& name) {
        return !name.empty() &&
               name.find('/') == std::string::npos &&
               name.find('\\') == std::string::npos &&
               name != "." && name != "..";
    };

    // 2. Sibling `<moduleName>.circus.json`.
    if (isSafeFileStem(block.moduleName)) {
        if (std::string resolved = tryCandidate(parentDir / (block.moduleName + ".circus.json"));
            !resolved.empty()) {
            return resolved;
        }
    }

    // 3. Sibling `<instanceName>.circus.json`.
    if (isSafeFileStem(block.instanceName) && block.instanceName != block.moduleName) {
        if (std::string resolved = tryCandidate(parentDir / (block.instanceName + ".circus.json"));
            !resolved.empty()) {
            return resolved;
        }
    }

    return {};
}

} // namespace circus
