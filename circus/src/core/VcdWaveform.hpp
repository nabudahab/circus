#pragma once

// =============================================================================
// VcdWaveform.hpp - Plain C++20 VCD waveform reader & clock-cycle indexer
// =============================================================================
// Reads standard IEEE 1364 VCD files produced by Verilator (or Icarus, Vivado
// xsim, Questa, etc.) and indexes signal changes by timestamp and by clock
// cycle so Circus can scrub cycle-by-cycle and display any wire's exact bits
// (including arbitrary widths > 64 bits and 4-state 0/1/x/z values).
// =============================================================================

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace circus {

// Metadata for one signal declared in a VCD header ($var ... $end).
struct VcdSignal {
    std::string idCode;   // Short VCD identifier symbol (e.g. "!", "#")
    std::string fullName; // Dot-separated hierarchy path, e.g. "tb_pipe.dut.total"
    std::string shortName;// Leaf signal name, e.g. "total"
    int         width = 1;
    int         msb   = 0; // Declared left bound (e.g. 31 in [31:2], width-1 by default)
    int         lsb   = 0; // Declared right bound (e.g. 2 in [31:2], 0 by default)
};

// Result of resolving a signal name (optionally with a packed bit-slice such as
// "instr[31:20]" or "flags[2]") against a VcdWaveform.
struct VcdResolvedSignal {
    int  signalIndex = -1; // Index into VcdWaveform::signals()
    int  msb         = 0;  // Effective left bound (signal's msb or slice left)
    int  lsb         = 0;  // Effective right bound (signal's lsb or slice right)
    int  width       = 0;  // Effective bit width
    bool isSlice     = false;
};

// One value change event for a signal at a specific simulation timestamp.
struct VcdSample {
    uint64_t    time = 0;
    std::string bits; // MSB-first bit string using '0', '1', 'x', 'z'
};

class VcdWaveform {
public:
    // Loads and parses a `.vcd` file from disk.
    // Returns true on success; populates `errorOut` on failure.
    bool loadFromFile(const std::string& filePath, std::string* errorOut = nullptr);

    // Metadata queries
    const std::string&            timescale() const { return timescale_; }
    uint64_t                      maxTime() const { return maxTime_; }
    const std::vector<VcdSignal>& signals() const { return signals_; }

    // Finds a signal by exact hierarchical name, or by best suffix match
    // (e.g., querying "u_alu.op" matches "tb_top.dut.u_alu.op").
    // Returns -1 if no signal matches.
    int findSignalIndex(const std::string& nameOrSuffix) const;

    // Returns true if the waveform contains any signal inside the dot-separated
    // instance scope `scopePath` (e.g., "core" or "core.u_alu").
    bool hasScope(const std::string& scopePath) const;

    // Finds a signal within `scopePath` (when non-empty). Prefers a direct
    // `<scopePath>.<nameOrSuffix>` match, then any boundary-aligned suffix
    // inside `scopePath`. If `hasScope(scopePath)` is true, never leaks a match
    // from a sibling instance; if the waveform has no such scope at all (e.g. a
    // unit-level VCD for the child module), falls back to `findSignalIndex`.
    int findSignalIndexInScope(const std::string& nameOrSuffix,
                               const std::string& scopePath) const;

    // Resolves `nameOrSuffix` inside `scopePath`, trying a whole-signal match
    // first (so unpacked array $vars like "regs[0]" stay intact) and then
    // falling back to a packed bit-slice suffix "[hi:lo]" or "[idx]" against
    // the base signal's declared [msb:lsb] bounds.
    std::optional<VcdResolvedSignal> resolveSignalInScope(
        const std::string& nameOrSuffix,
        const std::string& scopePath = "") const;

    // Returns the bit string (MSB-first, e.g. "0101" or "x") of `signalIndex`
    // at simulation timestamp `time`. Returns std::nullopt if no value exists
    // at or before `time`.
    std::optional<std::string> valueAtTime(int signalIndex, uint64_t time) const;

    // Returns the bit string of a resolved signal (slicing if `isSlice` is true).
    std::optional<std::string> valueAtTime(const VcdResolvedSignal& resolved,
                                           uint64_t time) const;

    // Convenience overload: resolves by signal name/suffix (including bit-slices)
    // and queries `time`.
    std::optional<std::string> valueAtTime(const std::string& nameOrSuffix,
                                           uint64_t time) const;

    // Scans a clock signal (defaulting to the first signal named "clk" if
    // `clockName` is empty) and returns the timestamps of every rising edge
    // (0 -> 1 transition). Each entry index corresponds to clock cycle 0, 1, 2...
    std::vector<uint64_t> extractClockCycles(const std::string& clockName = "clk",
                                             bool risingEdge = true) const;

    // Returns all unique simulation timestamps present in the waveform.
    const std::vector<uint64_t>& timestamps() const { return timestamps_; }

private:
    std::string timescale_ = "1ns";
    uint64_t    maxTime_   = 0;

    std::vector<VcdSignal> signals_;
    // Maps VCD short idCode -> shared history index using transparent lookup
    // so value-change parsing does zero per-change string allocations.
    std::map<std::string, int, std::less<>> idToHistoryIndex_;
    // Maps signalIndex -> shared history index in `histories_`.
    std::vector<int> signalHistoryIndex_;
    // One chronologically sorted value-change history per unique VCD idCode
    // (shared across all signal aliases with the same idCode).
    std::vector<std::vector<VcdSample>> histories_;
    // Declared width of each unique idCode (max across its aliases).
    std::vector<int> historyWidths_;
    // All unique timestamps encountered in the dump.
    std::vector<uint64_t> timestamps_;
};

} // namespace circus
