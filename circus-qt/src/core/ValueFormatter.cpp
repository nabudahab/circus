// =============================================================================
// ValueFormatter.cpp - Formats arbitrary-width 4-state bit strings for display
// =============================================================================
// Every function here works on plain MSB-first strings of '0', '1', 'x', 'z'
// (the format VcdWaveform produces). Wide values (> 64 bits) never go through a
// fixed-size integer: hex is built nibble by nibble and decimal is built with
// schoolbook digit arithmetic, so a 512-bit bus formats exactly.
// =============================================================================

#include "core/ValueFormatter.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

namespace circus {

namespace {

// Lowercases a bit string so 'X'/'Z' from any source compare equal to 'x'/'z'.
std::string lowercase(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// Pads or truncates `bits` to exactly `width` characters, MSB first.
// Padding follows the IEEE 1364 VCD extension rule: a leading 'x' or 'z'
// extends with itself, anything else extends with '0'. Truncation keeps the
// least-significant (rightmost) bits.
std::string fitToWidth(const std::string& bits, int width) {
    if (width <= 0 || bits.empty()) {
        return bits;
    }
    const auto target = static_cast<std::size_t>(width);
    if (bits.size() == target) {
        return bits;
    }
    if (bits.size() > target) {
        return bits.substr(bits.size() - target);
    }
    const char lead = bits.front();
    const char fill = (lead == 'x' || lead == 'z') ? lead : '0';
    return std::string(target - bits.size(), fill) + bits;
}

bool containsChar(const std::string& bits, char c) {
    return bits.find(c) != std::string::npos;
}

// Returns "X" if any bit is unknown, "Z" if any bit is high-impedance, or an
// empty string if the value is fully known. Used by the decimal formats, which
// cannot represent partial unknowns, and keeps the result short enough to fit
// in a diagram pill.
std::string unknownMarker(const std::string& bits) {
    if (containsChar(bits, 'x')) return "X";
    if (containsChar(bits, 'z')) return "Z";
    return {};
}

// Converts a fully-known MSB-first binary string of any length to decimal.
//
// The decimal number is kept as a little-endian vector of base-10 digits.
// Walking the bits MSB to LSB, each step computes value = value * 2 + bit,
// which is the same as reading a binary number by hand. Doubling a decimal
// digit vector only needs a carry per digit, so there is no width limit.
std::string binaryToDecimal(const std::string& bits) {
    std::vector<int> digits{0}; // digits[0] is the ones place

    for (char bit : bits) {
        int carry = (bit == '1') ? 1 : 0; // "+ bit" enters as the first carry
        for (int& d : digits) {
            const int doubled = d * 2 + carry;
            d = doubled % 10;
            carry = doubled / 10;
        }
        if (carry != 0) {
            digits.push_back(carry);
        }
    }

    std::string text;
    text.reserve(digits.size());
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
        text.push_back(static_cast<char>('0' + *it));
    }
    return text;
}

// Negates a fully-known two's-complement bit string: invert every bit, then
// add one starting from the LSB. The result has the same width; for the most
// negative value (e.g. 1000) it yields the same pattern, which binaryToDecimal
// then reads as the correct unsigned magnitude (8).
std::string twosComplementNegate(const std::string& bits) {
    std::string result = bits;
    for (char& c : result) {
        c = (c == '1') ? '0' : '1';
    }
    for (auto it = result.rbegin(); it != result.rend(); ++it) {
        if (*it == '0') {
            *it = '1';
            break; // no further carry
        }
        *it = '0'; // 1 + 1 = 0, carry continues to the next bit
    }
    return result;
}

// Maps one group of up to four bits (MSB first) to a single hex character.
// Any 'x' makes the digit 'X'; all 'z' makes it 'Z'; any other mix of 'z'
// with known bits makes it '?' because no single digit describes it.
char nibbleToHex(const std::string& nibble) {
    if (containsChar(nibble, 'x')) {
        return 'X';
    }
    if (containsChar(nibble, 'z')) {
        const bool allZ = std::all_of(nibble.begin(), nibble.end(),
                                      [](char c) { return c == 'z'; });
        return allZ ? 'Z' : '?';
    }
    int value = 0;
    for (char c : nibble) {
        value = value * 2 + (c == '1' ? 1 : 0);
    }
    return "0123456789ABCDEF"[value];
}

// Formats bits as "0x..." with one hex digit per 4 bits. Groups are taken from
// the LSB upward so a non-multiple-of-4 width leaves the short group at the top
// (e.g. 6 bits "101111" -> groups "10" and "1111" -> 0x2F).
std::string formatHex(const std::string& bits) {
    std::string hex;
    std::size_t end = bits.size();
    while (end > 0) {
        const std::size_t start = (end >= 4) ? end - 4 : 0;
        hex.push_back(nibbleToHex(bits.substr(start, end - start)));
        end = start;
    }
    std::reverse(hex.begin(), hex.end());
    return "0x" + hex;
}

std::string formatBinary(const std::string& bits) {
    return std::to_string(bits.size()) + "'b" + bits;
}

std::string formatUnsigned(const std::string& bits) {
    const std::string marker = unknownMarker(bits);
    if (!marker.empty()) return marker;
    return binaryToDecimal(bits);
}

// Interprets bits as two's complement: if the sign (MSB) bit is set, the value
// is -(negated bits); otherwise it is the plain unsigned value.
std::string formatSigned(const std::string& bits) {
    const std::string marker = unknownMarker(bits);
    if (!marker.empty()) return marker;
    if (bits.front() == '1') {
        return "-" + binaryToDecimal(twosComplementNegate(bits));
    }
    return binaryToDecimal(bits);
}

// Digit value of one character in a SystemVerilog literal, or -1 if it is not
// a valid digit for that base (including x/z/? which have no numeric value).
int digitValue(char c, int base) {
    int value = -1;
    if (c >= '0' && c <= '9') {
        value = c - '0';
    } else if (c >= 'a' && c <= 'f') {
        value = 10 + (c - 'a');
    }
    return (value >= 0 && value < base) ? value : -1;
}

// Parses `digits` in `base` into a uint64_t, failing on overflow or bad digits.
std::optional<uint64_t> parseDigits(const std::string& digits, int base) {
    if (digits.empty()) {
        return std::nullopt;
    }
    uint64_t value = 0;
    const uint64_t ubase = static_cast<uint64_t>(base);
    for (char c : digits) {
        const int d = digitValue(c, base);
        if (d < 0) {
            return std::nullopt;
        }
        // Check value * base + d <= UINT64_MAX before computing it.
        if (value > (UINT64_MAX - static_cast<uint64_t>(d)) / ubase) {
            return std::nullopt;
        }
        value = value * ubase + static_cast<uint64_t>(d);
    }
    return value;
}

} // namespace

// Leading zeros beyond 64 bits are accepted (a 128-bit zero-extended value
// still fits); only significant bits past bit 63 make the value too large.
std::optional<uint64_t> bitsToUint64(const std::string& bits) {
    if (bits.empty()) {
        return std::nullopt;
    }
    const std::size_t firstOne = bits.find('1');
    if (firstOne != std::string::npos && bits.size() - firstOne > 64) {
        return std::nullopt;
    }
    uint64_t value = 0;
    for (char c : bits) {
        if (c == '0') {
            value <<= 1;
        } else if (c == '1') {
            value = (value << 1) | 1u;
        } else {
            return std::nullopt; // x, z or junk
        }
    }
    return value;
}

// Accepts "<size>'<s?><base><digits>" (size optional) or a plain decimal.
// Underscores and whitespace are ignored, as in SystemVerilog source.
std::optional<uint64_t> parseSvLiteral(const std::string& literal) {
    std::string text;
    for (char c : literal) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c))) continue;
        text.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (text.empty()) {
        return std::nullopt;
    }

    const std::size_t tick = text.find('\'');
    if (tick == std::string::npos) {
        return parseDigits(text, 10);
    }

    // Optional size before the tick, e.g. the "8" in 8'hFF.
    std::optional<uint64_t> size;
    if (tick > 0) {
        size = parseDigits(text.substr(0, tick), 10);
        if (!size || *size == 0) {
            return std::nullopt;
        }
    }

    std::size_t pos = tick + 1;
    if (pos < text.size() && text[pos] == 's') {
        ++pos; // signedness does not change the stored bit pattern
    }
    if (pos >= text.size()) {
        return std::nullopt;
    }

    int base = 0;
    switch (text[pos]) {
        case 'b': base = 2; break;
        case 'o': base = 8; break;
        case 'd': base = 10; break;
        case 'h': base = 16; break;
        default:  return std::nullopt; // includes unsized fills like '0 / '1
    }

    std::optional<uint64_t> value = parseDigits(text.substr(pos + 1), base);
    if (!value) {
        return std::nullopt;
    }
    // A sized literal keeps only its low `size` bits (e.g. 4'hFF == 4'hF).
    if (size && *size < 64) {
        *value &= (uint64_t{1} << *size) - 1;
    }
    return value;
}

std::string formatSignalValue(const std::string& rawBits,
                              int width,
                              ValueFormat format,
                              const EnumDef* enumDef) {
    if (rawBits.empty()) {
        return "—"; // em dash: no data at this time
    }
    const std::string bits = fitToWidth(lowercase(rawBits), width);

    const bool wantsEnum = (format == ValueFormat::Auto || format == ValueFormat::Enum);
    if (wantsEnum && enumDef != nullptr) {
        if (const auto value = bitsToUint64(bits)) {
            if (auto name = enumDef->lookup(*value)) {
                return *name;
            }
        }
        // An explicit Enum view with an unmapped value is an illegal encoding;
        // show the raw hex behind a "?" so it stands out on the diagram.
        if (format == ValueFormat::Enum) {
            return "? (" + formatHex(bits) + ")";
        }
    }

    switch (format) {
        case ValueFormat::Binary:          return formatBinary(bits);
        case ValueFormat::UnsignedDecimal: return formatUnsigned(bits);
        case ValueFormat::SignedDecimal:   return formatSigned(bits);
        case ValueFormat::Hex:             return formatHex(bits);
        case ValueFormat::Auto:
        case ValueFormat::Enum:
            break;
    }

    // Auto (or Enum with no table): a single bit reads best as itself.
    if (bits.size() == 1) {
        return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(bits[0]))));
    }
    return formatHex(bits);
}

std::string valueFormatToString(ValueFormat format) {
    switch (format) {
        case ValueFormat::Auto:            return "Auto";
        case ValueFormat::Enum:            return "Enum";
        case ValueFormat::Hex:             return "Hex";
        case ValueFormat::Binary:          return "Binary";
        case ValueFormat::UnsignedDecimal: return "Unsigned";
        case ValueFormat::SignedDecimal:   return "Signed";
    }
    return "Auto";
}

// Case-insensitive inverse of valueFormatToString, with a few common aliases.
// Unknown text falls back to Auto.
ValueFormat valueFormatFromString(const std::string& text) {
    const std::string key = lowercase(text);
    if (key == "enum") return ValueFormat::Enum;
    if (key == "hex" || key == "hexadecimal") return ValueFormat::Hex;
    if (key == "binary" || key == "bin") return ValueFormat::Binary;
    if (key == "unsigned" || key == "unsigneddecimal" || key == "udec" || key == "dec" ||
        key == "decimal") {
        return ValueFormat::UnsignedDecimal;
    }
    if (key == "signed" || key == "signeddecimal" || key == "sdec") {
        return ValueFormat::SignedDecimal;
    }
    return ValueFormat::Auto;
}

} // namespace circus
