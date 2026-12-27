// =============================================================================
// Json.cpp - Recursive-descent JSON parser and indented serializer
// =============================================================================

#include "core/Json.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace circus {

// -----------------------------------------------------------------------------
// Safe getters and container accessors
// -----------------------------------------------------------------------------

bool JsonValue::asBool(bool fallback) const {
    if (const auto* val = std::get_if<bool>(&data_)) {
        return *val;
    }
    return fallback;
}

int64_t JsonValue::asInt(int64_t fallback) const {
    if (const auto* val = std::get_if<int64_t>(&data_)) {
        return *val;
    }
    if (const auto* val = std::get_if<double>(&data_)) {
        // INT64_MAX rounds up to 2^63 as a double, so exclude that endpoint.
        if (*val >= -0x1p63 && *val < 0x1p63) {
            return static_cast<int64_t>(*val);
        }
    }
    return fallback;
}

double JsonValue::asDouble(double fallback) const {
    if (const auto* val = std::get_if<double>(&data_)) {
        return *val;
    }
    if (const auto* val = std::get_if<int64_t>(&data_)) {
        return static_cast<double>(*val);
    }
    return fallback;
}

std::string JsonValue::asString(const std::string& fallback) const {
    if (const auto* val = std::get_if<std::string>(&data_)) {
        return *val;
    }
    return fallback;
}

const JsonValue::Array& JsonValue::asArray() const {
    static const Array kEmptyArray;
    if (const auto* arr = std::get_if<Array>(&data_)) {
        return *arr;
    }
    return kEmptyArray;
}

const JsonValue::Object& JsonValue::asObject() const {
    static const Object kEmptyObject;
    if (const auto* obj = std::get_if<Object>(&data_)) {
        return *obj;
    }
    return kEmptyObject;
}

bool JsonValue::hasKey(const std::string& key) const {
    const auto* obj = std::get_if<Object>(&data_);
    if (!obj) {
        return false;
    }
    return obj->find(key) != obj->end();
}

const JsonValue& JsonValue::atKey(const std::string& key) const {
    static const JsonValue kNullValue;
    const auto* obj = std::get_if<Object>(&data_);
    if (!obj) {
        return kNullValue;
    }
    auto it = obj->find(key);
    if (it == obj->end()) {
        return kNullValue;
    }
    return it->second;
}

void JsonValue::set(const std::string& key, JsonValue value) {
    // Automatically promote to an Object if the caller didn't pre-initialize.
    if (!isObject()) {
        data_ = Object{};
    }
    std::get<Object>(data_)[key] = std::move(value);
}

void JsonValue::push(JsonValue value) {
    // Automatically promote to an Array if the caller didn't pre-initialize.
    if (!isArray()) {
        data_ = Array{};
    }
    std::get<Array>(data_).push_back(std::move(value));
}

// -----------------------------------------------------------------------------
// Recursive-descent JSON parser
// -----------------------------------------------------------------------------

namespace {

// Upper bound on nesting depth to prevent stack overflow on malformed inputs,
// while comfortably supporting deep `slang --ast-json` trees.
constexpr int kMaxParseDepth = 512;

// Encodes a single Unicode code point (U+0000..U+10FFFF) as UTF-8 bytes.
void appendUtf8(std::string& out, uint32_t codePoint) {
    if (codePoint <= 0x7Fu) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    } else if (codePoint <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    }
}

// Converts a single ASCII hex digit into its 0..15 numeric value, or -1 if invalid.
int hexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

// Stateful parser over a string_view so large inputs never trigger substring copies.
class JsonParser {
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    // Parses the complete document and rejects trailing non-whitespace tokens.
    bool parseDocument(JsonValue& outValue) {
        skipWhitespace();
        if (eof()) {
            return fail("Empty JSON input");
        }
        if (!parseValue(outValue, 0)) {
            return false;
        }
        skipWhitespace();
        if (!eof()) {
            return fail("Unexpected trailing characters after JSON value");
        }
        return true;
    }

    const std::string& error() const { return error_; }

private:
    bool eof() const { return pos_ >= input_.size(); }

    char peek() const { return eof() ? '\0' : input_[pos_]; }

    // Consumes one character while keeping 1-based line/column counters accurate.
    char get() {
        char c = input_[pos_++];
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else {
            ++col_;
        }
        return c;
    }

    bool fail(const std::string& message) {
        if (error_.empty()) {
            error_ = "JSON parse error at line " + std::to_string(line_) +
                     ", column " + std::to_string(col_) + ": " + message;
        }
        return false;
    }

    void skipWhitespace() {
        while (!eof()) {
            char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                get();
            } else {
                break;
            }
        }
    }

    // Dispatches to the appropriate value parser based on the next character.
    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxParseDepth) {
            return fail("Maximum JSON nesting depth exceeded");
        }

        skipWhitespace();
        if (eof()) {
            return fail("Unexpected end of input while expecting a value");
        }

        char c = peek();
        switch (c) {
            case '{': return parseObject(out, depth + 1);
            case '[': return parseArray(out, depth + 1);
            case '"': {
                std::string str;
                if (!parseString(str)) {
                    return false;
                }
                out = JsonValue(std::move(str));
                return true;
            }
            case 't': return parseLiteral("true", JsonValue(true), out);
            case 'f': return parseLiteral("false", JsonValue(false), out);
            case 'n': return parseLiteral("null", JsonValue(nullptr), out);
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return parseNumber(out);
                }
                return fail(std::string("Unexpected character '") + c + "'");
        }
    }

    bool parseLiteral(std::string_view expected, JsonValue value, JsonValue& out) {
        for (char expectedChar : expected) {
            if (eof() || peek() != expectedChar) {
                return fail("Expected literal '" + std::string(expected) + "'");
            }
            get();
        }
        out = std::move(value);
        return true;
    }

    // Parses a 4-hex-digit Unicode escape sequence (the digits after `\u`).
    bool parseHex4(uint32_t& codeUnitOut) {
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            if (eof()) {
                return fail("Unexpected end of input inside \\uXXXX escape");
            }
            int digit = hexDigitValue(peek());
            if (digit < 0) {
                return fail("Invalid hex digit inside \\uXXXX escape");
            }
            get();
            value = (value << 4) | static_cast<uint32_t>(digit);
        }
        codeUnitOut = value;
        return true;
    }

    // Parses a double-quoted JSON string, copying unescaped runs in bulk so
    // long strings inside slang AST dumps remain linear-time.
    bool parseString(std::string& out) {
        if (eof() || peek() != '"') {
            return fail("Expected '\"' to start string");
        }
        get(); // Consume opening quote.

        out.clear();
        while (!eof()) {
            // Fast path: scan forward until quote, backslash, or control char.
            size_t chunkStart = pos_;
            while (!eof()) {
                unsigned char uc = static_cast<unsigned char>(input_[pos_]);
                if (uc == '"' || uc == '\\' || uc < 0x20u) {
                    break;
                }
                ++pos_;
                ++col_;
            }
            if (pos_ > chunkStart) {
                out.append(input_.data() + chunkStart, pos_ - chunkStart);
            }

            if (eof()) {
                return fail("Unterminated string literal");
            }

            char c = peek();
            if (c == '"') {
                get(); // Consume closing quote.
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return fail("Unescaped control character in string literal");
            }

            // Handle backslash escape sequence.
            get(); // Consume '\\'.
            if (eof()) {
                return fail("Unterminated escape sequence in string literal");
            }

            char esc = get();
            switch (esc) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint32_t codeUnit = 0;
                    if (!parseHex4(codeUnit)) {
                        return false;
                    }
                    // Decode UTF-16 surrogate pairs (e.g. emoji or supplementary planes).
                    if (codeUnit >= 0xD800u && codeUnit <= 0xDBFFu) {
                        if (pos_ + 1 >= input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                            return fail("High surrogate \\uXXXX must be followed by low surrogate");
                        }
                        get(); // '\\'
                        get(); // 'u'
                        uint32_t lowUnit = 0;
                        if (!parseHex4(lowUnit)) {
                            return false;
                        }
                        if (lowUnit < 0xDC00u || lowUnit > 0xDFFFu) {
                            return fail("Invalid low surrogate after high surrogate \\uXXXX");
                        }
                        uint32_t combined = 0x10000u + (((codeUnit - 0xD800u) << 10) | (lowUnit - 0xDC00u));
                        appendUtf8(out, combined);
                    } else if (codeUnit >= 0xDC00u && codeUnit <= 0xDFFFu) {
                        return fail("Unexpected unpaired low surrogate \\uXXXX");
                    } else {
                        appendUtf8(out, codeUnit);
                    }
                    break;
                }
                default:
                    return fail(std::string("Invalid escape sequence '\\") + esc + "'");
            }
        }

        return fail("Unterminated string literal");
    }

    // Parses a JSON number (integer or floating-point with optional exponent).
    bool parseNumber(JsonValue& out) {
        size_t startPos = pos_;
        bool isFloat = false;

        if (peek() == '-') {
            get();
        }

        if (eof()) {
            return fail("Unexpected end of input in number");
        }

        // RFC 8259: leading zero may not be followed by another digit.
        if (peek() == '0') {
            get();
            if (!eof() && peek() >= '0' && peek() <= '9') {
                return fail("Leading zeros are not allowed in JSON numbers");
            }
        } else if (peek() >= '1' && peek() <= '9') {
            while (!eof() && peek() >= '0' && peek() <= '9') {
                get();
            }
        } else {
            return fail("Expected digit in number");
        }

        // Optional fractional part.
        if (!eof() && peek() == '.') {
            isFloat = true;
            get();
            if (eof() || peek() < '0' || peek() > '9') {
                return fail("Expected digit after decimal point");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                get();
            }
        }

        // Optional exponent part.
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            isFloat = true;
            get();
            if (!eof() && (peek() == '+' || peek() == '-')) {
                get();
            }
            if (eof() || peek() < '0' || peek() > '9') {
                return fail("Expected digit in number exponent");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') {
                get();
            }
        }

        std::string_view token = input_.substr(startPos, pos_ - startPos);

        // Fast, locale-independent integer path via std::from_chars.
        if (!isFloat) {
            int64_t intVal = 0;
            auto res = std::from_chars(token.data(), token.data() + token.size(), intVal);
            if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
                out = JsonValue(intVal);
                return true;
            }
            // Fall through to double if the integer exceeds signed 64-bit range.
        }

        // Parse floating-point using the classic "C" locale so decimal points work
        // even after Qt initializes a non-English OS locale.
        std::istringstream iss{std::string(token)};
        iss.imbue(std::locale::classic());
        double dblVal = 0.0;
        iss >> dblVal;
        if (iss.fail() || !std::isfinite(dblVal)) {
            return fail("Number out of range: " + std::string(token));
        }

        out = JsonValue(dblVal);
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        get(); // Consume '['.
        JsonValue::Array arr;

        skipWhitespace();
        if (!eof() && peek() == ']') {
            get();
            out = JsonValue(std::move(arr));
            return true;
        }

        while (true) {
            JsonValue elem;
            if (!parseValue(elem, depth)) {
                return false;
            }
            arr.push_back(std::move(elem));

            skipWhitespace();
            if (eof()) {
                return fail("Unterminated array (expected ',' or ']')");
            }
            char c = peek();
            if (c == ']') {
                get();
                out = JsonValue(std::move(arr));
                return true;
            }
            if (c != ',') {
                return fail("Expected ',' or ']' in array");
            }
            get(); // Consume ','.
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        get(); // Consume '{'.
        JsonValue::Object obj;

        skipWhitespace();
        if (!eof() && peek() == '}') {
            get();
            out = JsonValue(std::move(obj));
            return true;
        }

        while (true) {
            skipWhitespace();
            if (eof() || peek() != '"') {
                return fail("Expected string key in object");
            }
            std::string key;
            if (!parseString(key)) {
                return false;
            }

            skipWhitespace();
            if (eof() || peek() != ':') {
                return fail("Expected ':' after object key '" + key + "'");
            }
            get(); // Consume ':'.

            JsonValue val;
            if (!parseValue(val, depth)) {
                return false;
            }
            obj.insert_or_assign(std::move(key), std::move(val));

            skipWhitespace();
            if (eof()) {
                return fail("Unterminated object (expected ',' or '}')");
            }
            char c = peek();
            if (c == '}') {
                get();
                out = JsonValue(std::move(obj));
                return true;
            }
            if (c != ',') {
                return fail("Expected ',' or '}' in object");
            }
            get(); // Consume ','.
        }
    }

    std::string_view input_;
    size_t           pos_  = 0;
    int              line_ = 1;
    int              col_  = 1;
    std::string      error_;
};

// -----------------------------------------------------------------------------
// Indented JSON serializer
// -----------------------------------------------------------------------------

// Appends a JSON-escaped double-quoted string directly onto `out`.
void appendEscapedString(std::string& out, const std::string& s) {
    static constexpr char kHexDigits[] = "0123456789abcdef";

    out.push_back('"');
    for (unsigned char uc : s) {
        switch (uc) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b");  break;
            case '\f': out.append("\\f");  break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:
                if (uc < 0x20u) {
                    out.append("\\u00");
                    out.push_back(kHexDigits[(uc >> 4) & 0x0Fu]);
                    out.push_back(kHexDigits[uc & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(uc));
                }
                break;
        }
    }
    out.push_back('"');
}

void appendIndent(std::string& out, int spaces) {
    if (spaces > 0) {
        out.append(static_cast<size_t>(spaces), ' ');
    }
}

// Recursively appends `val` into `out` so serialization stays O(N) in output size.
void dumpValue(const JsonValue& val, std::string& out, int indentSpaces, int depth) {
    if (val.isNull()) {
        out.append("null");
        return;
    }
    if (val.isBool()) {
        out.append(val.asBool() ? "true" : "false");
        return;
    }
    if (val.isInt()) {
        out.append(std::to_string(val.asInt()));
        return;
    }
    if (val.isDouble()) {
        double d = val.asDouble();
        if (!std::isfinite(d)) {
            out.append("null");
            return;
        }
        // Classic C locale guarantees '.' decimal separator regardless of OS locale.
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << std::setprecision(15) << d;
        out.append(oss.str());
        return;
    }
    if (val.isString()) {
        appendEscapedString(out, val.asString());
        return;
    }
    if (val.isArray()) {
        const auto& arr = val.asArray();
        if (arr.empty()) {
            out.append("[]");
            return;
        }
        out.push_back('[');
        const bool pretty = indentSpaces > 0;
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            if (pretty) {
                out.push_back('\n');
                appendIndent(out, (depth + 1) * indentSpaces);
            }
            dumpValue(arr[i], out, indentSpaces, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            appendIndent(out, depth * indentSpaces);
        }
        out.push_back(']');
        return;
    }
    if (val.isObject()) {
        const auto& obj = val.asObject();
        if (obj.empty()) {
            out.append("{}");
            return;
        }
        out.push_back('{');
        const bool pretty = indentSpaces > 0;
        bool first = true;
        for (const auto& [key, child] : obj) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            if (pretty) {
                out.push_back('\n');
                appendIndent(out, (depth + 1) * indentSpaces);
            }
            appendEscapedString(out, key);
            out.append(pretty ? ": " : ":");
            dumpValue(child, out, indentSpaces, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            appendIndent(out, depth * indentSpaces);
        }
        out.push_back('}');
    }
}

} // namespace

JsonValue JsonValue::parse(const std::string& text, std::string* errorOut) {
    JsonParser parser(text);
    JsonValue result;
    if (!parser.parseDocument(result)) {
        if (errorOut) {
            *errorOut = parser.error();
        }
        return JsonValue{};
    }
    if (errorOut) {
        errorOut->clear();
    }
    return result;
}

std::string JsonValue::dump(int indentSpaces) const {
    std::string out;
    out.reserve(256);
    dumpValue(*this, out, indentSpaces, 0);
    return out;
}

} // namespace circus
