#pragma once

// =============================================================================
// ValueFormatter.hpp - Formats arbitrary-width bit vectors as Enum/Hex/Bin/Dec
// =============================================================================
// Requirement #6: Formats any wire's bit string (arbitrary width, 4-state
// 0/1/x/z) into:
//   - Enum label (e.g. "ADD", "SUB") when an EnumDef maps that numeric value
//   - Hexadecimal (e.g. "0x1A" or "0xXX")
//   - Binary (e.g. "4'b0101")
//   - Unsigned decimal (supports arbitrary widths cleanly!)
//   - Signed two's-complement decimal
// =============================================================================

#include "core/Types.hpp"
#include <cstdint>
#include <optional>
#include <string>

namespace circus {

// Converts known binary digits to uint64_t. Leading zeros do not count
// toward the 64-bit limit. Empty, unknown and overflowing values return nullopt.
std::optional<uint64_t> bitsToUint64(const std::string& bits);

// Parses a SystemVerilog integer literal (e.g. "4'b0101", "8'hFF", "32'd12",
// "2'sd1", or plain "5") into a uint64_t. Used when extracting enum values
// from slang AST JSON.
std::optional<uint64_t> parseSvLiteral(const std::string& literal);

// Formats a bit vector string according to `format` and optional `enumDef`.
// - If `bits` is empty, returns "—" (no data).
// - If `format` is Auto or Enum and `enumDef != nullptr` and the numeric value
//   matches an entry in `enumDef`, returns the enumerator name (e.g. "ADD").
// - Otherwise formats cleanly in the requested radix, preserving x/z visibly.
std::string formatSignalValue(const std::string& bits,
                              int width,
                              ValueFormat format,
                              const EnumDef* enumDef = nullptr);

// Human-readable name for a ValueFormat (for UI combo boxes and JSON).
std::string valueFormatToString(ValueFormat format);
ValueFormat valueFormatFromString(const std::string& text);

} // namespace circus
