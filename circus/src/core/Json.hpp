#pragma once

// =============================================================================
// Json.hpp - Minimal, dependency-free JSON parser and serializer
// =============================================================================
// Why a small in-repo JSON helper instead of a third-party library?
//   - Zero network/package-manager downloads during CMake configure.
//   - Fast compile times and tiny build directory.
//   - Straightforward, readable C++20 that anyone can debug in a few minutes.
//
// Used by:
//   - SlangFrontend (parses `slang --ast-json` output)
//   - DiagramIO     (saves and loads `.circus.json` project/diagram files)
// =============================================================================

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace circus {

class JsonValue {
public:
    using Object = std::map<std::string, JsonValue>;
    using Array  = std::vector<JsonValue>;

    // Default-constructs a JSON `null`.
    JsonValue() : data_(std::monostate{}) {}
    JsonValue(std::nullptr_t) : data_(std::monostate{}) {}
    JsonValue(bool b) : data_(b) {}
    JsonValue(int i) : data_(static_cast<int64_t>(i)) {}
    JsonValue(int64_t i) : data_(i) {}
    JsonValue(double d) : data_(d) {}
    JsonValue(const char* s) : data_(std::string(s)) {}
    JsonValue(std::string s) : data_(std::move(s)) {}
    JsonValue(Array arr) : data_(std::move(arr)) {}
    JsonValue(Object obj) : data_(std::move(obj)) {}

    // Type checks
    bool isNull()   const { return std::holds_alternative<std::monostate>(data_); }
    bool isBool()   const { return std::holds_alternative<bool>(data_); }
    bool isInt()    const { return std::holds_alternative<int64_t>(data_); }
    bool isDouble() const { return std::holds_alternative<double>(data_); }
    bool isNumber() const { return isInt() || isDouble(); }
    bool isString() const { return std::holds_alternative<std::string>(data_); }
    bool isArray()  const { return std::holds_alternative<Array>(data_); }
    bool isObject() const { return std::holds_alternative<Object>(data_); }

    // Safe getters with fallback defaults (avoids throwing on missing fields).
    bool        asBool(bool fallback = false) const;
    int64_t     asInt(int64_t fallback = 0) const;
    double      asDouble(double fallback = 0.0) const;
    std::string asString(const std::string& fallback = "") const;

    // Direct container accessors (returns static empty container if wrong type).
    const Array&  asArray() const;
    const Object& asObject() const;

    // Object helpers: check key presence and look up child values safely.
    bool             hasKey(const std::string& key) const;
    const JsonValue& atKey(const std::string& key) const;

    // Mutable builder helpers for constructing JSON objects and arrays.
    static JsonValue makeObject() { return JsonValue(Object{}); }
    static JsonValue makeArray()  { return JsonValue(Array{}); }
    void set(const std::string& key, JsonValue value);
    void push(JsonValue value);

    // Parses a JSON string into a JsonValue. On error, populates `errorOut`
    // with a human-readable message (including line/column) and returns null.
    static JsonValue parse(const std::string& text, std::string* errorOut = nullptr);

    // Serializes this JsonValue to a human-readable indented JSON string.
    std::string dump(int indentSpaces = 2) const;

private:
    std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object> data_;
};

} // namespace circus
