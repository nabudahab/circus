// =============================================================================
// VcdWaveform.cpp - IEEE 1364 VCD reader
// =============================================================================
// The VCD format is a whitespace-separated token stream with two parts:
//
//   1. A header of `$keyword ... $end` commands declaring the timescale, the
//      scope hierarchy and every signal ($var) with a short identifier code.
//   2. A value section of `#<time>` markers followed by value changes:
//        0!  1!  x!  z!        scalar change for id "!"
//        b1010 #  B01x1 #      vector change for id "#"
//        r1.5 $                real change (ignored: Circus shows bit values)
//      plus $dumpvars/$dumpall/$dumpon/$dumpoff blocks whose bodies are the
//      same value changes, and $comment blocks that are skipped.
//
// The reader loads the whole file and walks it with a string_view tokenizer,
// so no per-token allocation happens except for values actually stored.
// =============================================================================

#include "core/VcdWaveform.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>

namespace circus {

namespace {

// Splits a text buffer into whitespace-separated tokens on demand.
class Tokenizer {
public:
    explicit Tokenizer(std::string_view text) : text_(text) {}

    // Returns the next token, or an empty view at end of input.
    std::string_view next() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            ++pos_;
        }
        const std::size_t start = pos_;
        while (pos_ < text_.size() && !std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            ++pos_;
        }
        return text_.substr(start, pos_ - start);
    }

    // Collects tokens up to (not including) the next "$end" and consumes it.
    std::vector<std::string_view> untilEnd() {
        std::vector<std::string_view> tokens;
        for (std::string_view tok = next(); !tok.empty() && tok != "$end"; tok = next()) {
            tokens.push_back(tok);
        }
        return tokens;
    }

    // Skips tokens up to and including the next "$end".
    void skipToEnd() {
        for (std::string_view tok = next(); !tok.empty() && tok != "$end"; tok = next()) {
        }
    }

private:
    std::string_view text_;
    std::size_t      pos_ = 0;
};

// Lowercases a value string so 'X'/'Z' (allowed by IEEE 1364) become 'x'/'z'.
std::string lowercaseValue(std::string_view value) {
    std::string out(value);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// Makes a VCD value exactly `width` bits wide, MSB first.
//
// VCD writers drop redundant leading characters of vector values. IEEE 1364
// (section 18.2.1) says how to restore them from the leftmost written bit:
//   '1' or '0' -> extend with '0'   (b101 on an 8-bit bus is 00000101)
//   'x'        -> extend with 'x'   (bx on an 8-bit bus is xxxxxxxx)
//   'z'        -> extend with 'z'
// A value longer than the declared width keeps its rightmost (LSB) bits.
std::string normalizeBits(std::string bits, int width) {
    const auto target = static_cast<std::size_t>(std::max(width, 1));
    if (bits.size() > target) {
        return bits.substr(bits.size() - target);
    }
    if (bits.size() < target) {
        const char lead = bits.empty() ? 'x' : bits.front();
        const char fill = (lead == 'x' || lead == 'z') ? lead : '0';
        bits.insert(0, target - bits.size(), fill);
    }
    return bits;
}

bool parseInt(std::string_view text, int& out) {
    const char* first = text.data();
    const char* last = text.data() + text.size();
    const auto result = std::from_chars(first, last, out);
    return result.ec == std::errc() && result.ptr == last;
}

// Parses a bracketed range token such as "[31:2]" or "[0:7]" (or a single bit
// index "[3]" when `allowSingle` is true) into (msb, lsb).
bool parseBracketRange(std::string_view token, int& msb, int& lsb, bool allowSingle) {
    if (token.size() < 3 || token.front() != '[' || token.back() != ']') {
        return false;
    }
    const std::string_view inner = token.substr(1, token.size() - 2);
    const std::size_t colon = inner.find(':');
    if (colon == std::string_view::npos) {
        if (!allowSingle) return false;
        int idx = 0;
        if (!parseInt(inner, idx)) return false;
        msb = idx;
        lsb = idx;
        return true;
    }
    int left = 0;
    int right = 0;
    if (!parseInt(inner.substr(0, colon), left) || !parseInt(inner.substr(colon + 1), right)) {
        return false;
    }
    msb = left;
    lsb = right;
    return true;
}

// Strips a trailing packed range such as "[31:2]" attached directly to `ref`,
// recording its (msb, lsb) if parsed. A single index such as "[0]" is kept as
// part of the reference name because it names an array element.
std::string splitAttachedRange(std::string_view ref, int& msb, int& lsb, bool& hasRange) {
    const std::size_t open = ref.rfind('[');
    if (open != std::string_view::npos && ref.back() == ']') {
        const std::string_view tail = ref.substr(open);
        if (parseBracketRange(tail, msb, lsb, /*allowSingle=*/false)) {
            hasRange = true;
            ref = ref.substr(0, open);
        }
    }
    return std::string(ref);
}

bool parseUint64(std::string_view text, uint64_t& out) {
    const char* first = text.data();
    const char* last = text.data() + text.size();
    const auto result = std::from_chars(first, last, out);
    return result.ec == std::errc() && result.ptr == last;
}

// True if `fullName` ends with `suffix` and the match starts at a hierarchy
// boundary, so "u_alu.op" matches "tb.dut.u_alu.op" but "op" never matches
// "tb.stop".
bool isBoundarySuffix(std::string_view fullName, std::string_view suffix) {
    if (suffix.empty() || suffix.size() > fullName.size()) {
        return false;
    }
    if (fullName.compare(fullName.size() - suffix.size(), suffix.size(), suffix) != 0) {
        return false;
    }
    if (suffix.size() == fullName.size()) {
        return true;
    }
    return fullName[fullName.size() - suffix.size() - 1] == '.';
}

std::size_t depthOf(const std::string& fullName) {
    return static_cast<std::size_t>(std::count(fullName.begin(), fullName.end(), '.'));
}

// If `fullName` resides inside the dot-separated hierarchy scope `scopePath`
// (on dot boundaries), returns the character index immediately after the '.'
// following `scopePath`. Otherwise returns std::nullopt.
std::optional<std::size_t> scopePrefixEnd(const std::string& fullName,
                                          const std::string& scopePath) {
    if (scopePath.empty() || fullName.size() <= scopePath.size() + 1) {
        return std::nullopt;
    }
    if (fullName.compare(0, scopePath.size(), scopePath) == 0 &&
        fullName[scopePath.size()] == '.') {
        return scopePath.size() + 1;
    }
    const std::string needle = "." + scopePath + ".";
    const std::size_t pos = fullName.find(needle);
    if (pos != std::string::npos) {
        return pos + needle.size();
    }
    return std::nullopt;
}

} // namespace

bool VcdWaveform::loadFromFile(const std::string& filePath, std::string* errorOut) {
    auto fail = [errorOut](const std::string& message) {
        if (errorOut != nullptr) {
            *errorOut = message;
        }
        return false;
    };

    std::error_code fsEc;
    if (!std::filesystem::is_regular_file(filePath, fsEc)) {
        return fail("cannot open VCD file (not a regular file): " + filePath);
    }
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file) {
        return fail("cannot open VCD file: " + filePath);
    }
    const std::streampos endPos = file.tellg();
    if (endPos < 0) {
        return fail("cannot determine size of VCD file: " + filePath);
    }
    std::string text(static_cast<std::size_t>(endPos), '\0');
    file.seekg(0, std::ios::beg);
    if (!text.empty() && !file.read(text.data(), static_cast<std::streamsize>(text.size()))) {
        return fail("failed reading VCD file: " + filePath);
    }

    // Start from a clean state so a reload never mixes two dumps.
    timescale_ = "1ns";
    maxTime_ = 0;
    signals_.clear();
    idToHistoryIndex_.clear();
    signalHistoryIndex_.clear();
    histories_.clear();
    historyWidths_.clear();
    timestamps_.clear();

    Tokenizer tokens(text);
    std::vector<std::string> scopeStack;
    bool sawDefinitionsEnd = false;

    // ---- Header: declarations up to $enddefinitions -------------------------
    for (std::string_view tok = tokens.next(); !tok.empty(); tok = tokens.next()) {
        if (tok == "$timescale") {
            // Writers emit "1ns", "1 ns" or split across lines; join the parts.
            std::string joined;
            for (std::string_view part : tokens.untilEnd()) {
                joined += part;
            }
            if (!joined.empty()) {
                timescale_ = joined;
            }
        } else if (tok == "$scope") {
            // $scope <type> <name> $end; the type (module, begin, ...) is unused.
            const auto parts = tokens.untilEnd();
            scopeStack.emplace_back(parts.empty() ? "" : std::string(parts.back()));
        } else if (tok == "$upscope") {
            tokens.skipToEnd();
            if (!scopeStack.empty()) {
                scopeStack.pop_back();
            }
        } else if (tok == "$var") {
            // $var <type> <width> <id> <ref> [range] $end
            const auto parts = tokens.untilEnd();
            if (parts.size() < 4) {
                return fail("malformed $var declaration in " + filePath);
            }
            uint64_t width = 1;
            if (!parseUint64(parts[1], width) || width == 0) {
                width = 1; // real/event variables may declare 0 or odd widths
            }
            if (width > std::numeric_limits<int>::max()) {
                return fail("signal width out of range in " + filePath);
            }

            VcdSignal sig;
            sig.idCode = std::string(parts[2]);
            sig.width = static_cast<int>(width);
            int msb = sig.width - 1;
            int lsb = 0;
            bool hasRange = false;
            sig.shortName = splitAttachedRange(parts[3], msb, lsb, hasRange);
            if (!hasRange && parts.size() >= 5) {
                parseBracketRange(parts[4], msb, lsb, /*allowSingle=*/true);
            }
            sig.msb = msb;
            sig.lsb = lsb;
            for (const std::string& scope : scopeStack) {
                sig.fullName += scope + ".";
            }
            sig.fullName += sig.shortName;

            // Several $var lines may share one id code (aliases, e.g. a port and
            // the net connected to it); they share ONE value-change history to
            // avoid duplicating every sample in RAM.
            auto [it, inserted] = idToHistoryIndex_.emplace(sig.idCode, static_cast<int>(histories_.size()));
            if (inserted) {
                histories_.emplace_back();
                historyWidths_.push_back(sig.width);
            } else {
                const auto hIdx = static_cast<std::size_t>(it->second);
                historyWidths_[hIdx] = std::max(historyWidths_[hIdx], sig.width);
            }
            signalHistoryIndex_.push_back(it->second);
            signals_.push_back(std::move(sig));
        } else if (tok == "$enddefinitions") {
            tokens.skipToEnd();
            sawDefinitionsEnd = true;
            break;
        } else if (!tok.empty() && tok.front() == '$') {
            // $date, $version, $comment and unknown commands: skip the body.
            tokens.skipToEnd();
        }
    }
    if (!sawDefinitionsEnd) {
        return fail("missing $enddefinitions in " + filePath);
    }

    uint64_t currentTime = 0;
    bool outOfOrder = false;

    // Records one value change into the shared history for `id` using
    // transparent string_view lookup (zero per-change map key allocations).
    auto recordChange = [&](std::string_view id, std::string value) {
        const auto found = idToHistoryIndex_.find(id);
        if (found == idToHistoryIndex_.end()) {
            return; // change for an undeclared id: ignore rather than abort
        }
        const auto hIdx = static_cast<std::size_t>(found->second);
        // A dumpvars block before the first # marker describes time zero.
        if (timestamps_.empty()) {
            timestamps_.push_back(currentTime);
        }
        std::vector<VcdSample>& history = histories_[hIdx];
        std::string bits = normalizeBits(std::move(value), historyWidths_[hIdx]);
        if (!history.empty() && history.back().time == currentTime) {
            // Several changes in one timestep: the last one is the settled value.
            history.back().bits = std::move(bits);
        } else if (outOfOrder || history.empty() || history.back().bits != bits) {
            // Only chronological dumps can safely skip repeated values here.
            history.push_back({currentTime, std::move(bits)});
        }
    };

    // ---- Value section -------------------------------------------------------
    // A simulation can stop partway through the final timestamp or value.
    // Keep completed samples only at EOF. Interior errors still fail the load.
    auto truncatedTail = [&]() {
        return tokens.next().empty() &&
               std::any_of(histories_.begin(), histories_.end(),
                           [](const auto& history) { return !history.empty(); });
    };
    const Tokenizer valueStart = tokens;
    for (std::string_view tok = tokens.next(); !tok.empty(); tok = tokens.next()) {
        const char head = tok.front();

        if (head == '#') {
            uint64_t time = 0;
            if (tok.size() == 1 && truncatedTail()) break;
            if (!parseUint64(tok.substr(1), time)) {
                return fail("bad timestamp '" + std::string(tok) + "' in " + filePath);
            }
            if (!outOfOrder && !timestamps_.empty() && time < timestamps_.back()) {
                // An earlier event can split two equal samples that were
                // already coalesced. Replay once without dropping repeats.
                outOfOrder = true;
                for (auto& history : histories_) history.clear();
                timestamps_.clear();
                currentTime = 0;
                tokens = valueStart;
                continue;
            }
            currentTime = time;
            if (timestamps_.empty() || timestamps_.back() != time) {
                timestamps_.push_back(time);
            }
        } else if (head == '$') {
            if (tok == "$comment") {
                tokens.skipToEnd();
            }
            // $dumpvars/$dumpall/$dumpon/$dumpoff open a block of ordinary
            // value changes, and $end closes it; both need no action here.
        } else if (head == 'b' || head == 'B') {
            const std::string_view id = tokens.next();
            if ((tok.size() == 1 && !id.empty()) || tok.find_first_not_of("01xXzZ", 1) != std::string_view::npos) {
                return fail("malformed vector change in " + filePath);
            }
            if (id.empty()) {
                if (truncatedTail()) break;
                return fail("missing vector identifier in " + filePath);
            }
            recordChange(id, lowercaseValue(tok.substr(1)));
        } else if (head == 'r' || head == 'R') {
            tokens.next(); // real values have no bit pattern to show; skip the id
        } else if (std::string_view("01xXzZ").find(head) != std::string_view::npos) {
            // Scalar change: value and id are glued together, e.g. "1!".
            if (tok.size() < 2) {
                if (truncatedTail()) break;
                return fail("scalar change without id in " + filePath);
            }
            recordChange(tok.substr(1), lowercaseValue(tok.substr(0, 1)));
        }
        // Anything else is not valid VCD; skip it to stay tolerant.
    }

    // Non-compliant dumps that step backwards in time still get sorted
    // histories, because valueAtTime relies on binary search.
    if (outOfOrder) {
        std::sort(timestamps_.begin(), timestamps_.end());
        timestamps_.erase(std::unique(timestamps_.begin(), timestamps_.end()), timestamps_.end());
        for (auto& history : histories_) {
            std::stable_sort(history.begin(), history.end(),
                             [](const VcdSample& a, const VcdSample& b) { return a.time < b.time; });
            // Keep the last assignment at each time for both playback and edge detection.
            auto first = std::unique(history.rbegin(), history.rend(),
                                     [](const VcdSample& a, const VcdSample& b) { return a.time == b.time; });
            history.erase(history.begin(), first.base());
        }
    }

    maxTime_ = timestamps_.empty() ? 0 : timestamps_.back();
    if (errorOut) errorOut->clear();
    return true;
}

int VcdWaveform::findSignalIndex(const std::string& nameOrSuffix) const {
    if (nameOrSuffix.empty()) {
        return -1;
    }

    // An exact name wins. Otherwise pick the suffix match closest to the top of
    // the hierarchy (fewest scope levels). Ties go to the lexicographically
    // smaller name, then the earlier declaration, so the choice is stable.
    int best = -1;
    for (std::size_t i = 0; i < signals_.size(); ++i) {
        const VcdSignal& candidate = signals_[i];
        if (candidate.fullName == nameOrSuffix) {
            return static_cast<int>(i);
        }
        if (!isBoundarySuffix(candidate.fullName, nameOrSuffix)) {
            continue;
        }
        if (best < 0) {
            best = static_cast<int>(i);
            continue;
        }
        const VcdSignal& current = signals_[static_cast<std::size_t>(best)];
        const std::size_t candidateDepth = depthOf(candidate.fullName);
        const std::size_t currentDepth = depthOf(current.fullName);
        if (candidateDepth < currentDepth ||
            (candidateDepth == currentDepth && candidate.fullName < current.fullName)) {
            best = static_cast<int>(i);
        }
    }
    return best;
}

bool VcdWaveform::hasScope(const std::string& scopePath) const {
    if (scopePath.empty()) {
        return !signals_.empty();
    }
    for (const VcdSignal& sig : signals_) {
        if (scopePrefixEnd(sig.fullName, scopePath).has_value()) {
            return true;
        }
    }
    return false;
}

int VcdWaveform::findSignalIndexInScope(const std::string& nameOrSuffix,
                                        const std::string& scopePath) const {
    if (nameOrSuffix.empty()) {
        return -1;
    }
    if (scopePath.empty()) {
        return findSignalIndex(nameOrSuffix);
    }

    // 1. Prefer a direct `<scopePath>.<nameOrSuffix>` match so a signal at the
    //    exact drilled-in module level wins over deeper child signals.
    const int direct = findSignalIndex(scopePath + "." + nameOrSuffix);
    if (direct >= 0) {
        return direct;
    }

    // 2. Otherwise search for a boundary-aligned suffix anywhere inside
    //    `scopePath` (e.g., inside a generate block or sub-interface).
    int best = -1;
    bool scopePresent = false;
    for (std::size_t i = 0; i < signals_.size(); ++i) {
        const VcdSignal& candidate = signals_[i];
        const auto relPos = scopePrefixEnd(candidate.fullName, scopePath);
        if (!relPos.has_value()) {
            continue;
        }
        scopePresent = true;
        const std::string_view relName = std::string_view(candidate.fullName).substr(*relPos);
        if (!isBoundarySuffix(relName, nameOrSuffix)) {
            continue;
        }
        if (best < 0) {
            best = static_cast<int>(i);
            continue;
        }
        const VcdSignal& current = signals_[static_cast<std::size_t>(best)];
        const std::size_t candidateDepth = depthOf(candidate.fullName);
        const std::size_t currentDepth = depthOf(current.fullName);
        if (candidateDepth < currentDepth ||
            (candidateDepth == currentDepth && candidate.fullName < current.fullName)) {
            best = static_cast<int>(i);
        }
    }
    if (best >= 0) {
        return best;
    }

    // 3. If the VCD contains `scopePath`, return -1 rather than leaking a
    //    sibling instance's signal. If the VCD has no such scope at all (e.g.,
    //    a unit-level VCD for the child module), fall back to unscoped lookup.
    return scopePresent ? -1 : findSignalIndex(nameOrSuffix);
}

std::optional<VcdResolvedSignal> VcdWaveform::resolveSignalInScope(
    const std::string& nameOrSuffix,
    const std::string& scopePath) const {
    if (nameOrSuffix.empty()) {
        return std::nullopt;
    }

    // 1. Exact/whole-signal match first so unpacked array $vars like "regs[0]"
    //    always bind to the literal signal rather than slicing bit 0 of "regs".
    const int directIdx = findSignalIndexInScope(nameOrSuffix, scopePath);
    if (directIdx >= 0) {
        const VcdSignal& sig = signals_[static_cast<std::size_t>(directIdx)];
        return VcdResolvedSignal{directIdx, sig.msb, sig.lsb, sig.width, false};
    }

    // 2. Otherwise parse a trailing packed bit-slice "[hi:lo]" or "[idx]" and
    //    validate it against the base signal's declared [msb:lsb] range.
    const std::size_t open = nameOrSuffix.rfind('[');
    if (open == std::string::npos || open == 0 || nameOrSuffix.back() != ']') {
        return std::nullopt;
    }
    int sliceLeft = 0;
    int sliceRight = 0;
    if (!parseBracketRange(std::string_view(nameOrSuffix).substr(open),
                           sliceLeft, sliceRight, /*allowSingle=*/true)) {
        return std::nullopt;
    }

    const std::string baseName = nameOrSuffix.substr(0, open);
    const int baseIdx = findSignalIndexInScope(baseName, scopePath);
    if (baseIdx < 0) {
        return std::nullopt;
    }
    const VcdSignal& sig = signals_[static_cast<std::size_t>(baseIdx)];
    const int sigWidth = std::max(sig.width, 1);

    // Bounds are signed indices. Even a rejected range can span more than INT_MAX.
    int64_t startBit = 0;
    int64_t sliceWidth = 0;
    if (sig.msb >= sig.lsb) {
        if (sliceLeft < sliceRight || sliceLeft > sig.msb || sliceRight < sig.lsb) {
            return std::nullopt;
        }
        startBit = int64_t{sig.msb} - sliceLeft;
        sliceWidth = int64_t{sliceLeft} - sliceRight + 1;
    } else {
        if (sliceLeft > sliceRight || sliceLeft < sig.msb || sliceRight > sig.lsb) {
            return std::nullopt;
        }
        startBit = int64_t{sliceLeft} - sig.msb;
        sliceWidth = int64_t{sliceRight} - sliceLeft + 1;
    }
    if (startBit < 0 || sliceWidth <= 0 || startBit + sliceWidth > sigWidth) {
        return std::nullopt;
    }
    return VcdResolvedSignal{baseIdx, sliceLeft, sliceRight, static_cast<int>(sliceWidth), true};
}

std::optional<std::string> VcdWaveform::valueAtTime(int signalIndex, uint64_t time) const {
    if (signalIndex < 0 || static_cast<std::size_t>(signalIndex) >= signalHistoryIndex_.size()) {
        return std::nullopt;
    }
    const auto hIdx = static_cast<std::size_t>(signalHistoryIndex_[static_cast<std::size_t>(signalIndex)]);
    const std::vector<VcdSample>& history = histories_[hIdx];

    // upper_bound finds the first change strictly AFTER `time`; the change just
    // before it is the one in effect at `time` (a change at exactly `time`
    // counts). If nothing precedes it, the signal had no value yet.
    auto after = std::upper_bound(history.begin(), history.end(), time,
                                  [](uint64_t t, const VcdSample& s) { return t < s.time; });
    if (after == history.begin()) {
        return std::nullopt;
    }
    const std::string& bits = std::prev(after)->bits;
    const int width = signals_[static_cast<std::size_t>(signalIndex)].width;
    if (static_cast<int>(bits.size()) != std::max(width, 1)) {
        return normalizeBits(bits, width);
    }
    return bits;
}

std::optional<std::string> VcdWaveform::valueAtTime(const VcdResolvedSignal& resolved,
                                                    uint64_t time) const {
    const auto bits = valueAtTime(resolved.signalIndex, time);
    if (!bits) {
        return std::nullopt;
    }
    if (!resolved.isSlice) {
        return bits;
    }
    const VcdSignal& sig = signals_[static_cast<std::size_t>(resolved.signalIndex)];
    const int64_t startBit = (sig.msb >= sig.lsb) ? (int64_t{sig.msb} - resolved.msb)
                                                  : (int64_t{resolved.msb} - sig.msb);
    if (startBit < 0 || resolved.width <= 0 ||
        static_cast<std::size_t>(startBit + resolved.width) > bits->size()) {
        return std::nullopt;
    }
    return bits->substr(static_cast<std::size_t>(startBit),
                        static_cast<std::size_t>(resolved.width));
}

std::optional<std::string> VcdWaveform::valueAtTime(const std::string& nameOrSuffix,
                                                    uint64_t time) const {
    const auto resolved = resolveSignalInScope(nameOrSuffix);
    if (!resolved) {
        return std::nullopt;
    }
    return valueAtTime(*resolved, time);
}

std::vector<uint64_t> VcdWaveform::extractClockCycles(const std::string& clockName,
                                                      bool risingEdge) const {
    std::vector<uint64_t> edges;
    // findSignalIndex already prefers the shallowest match, so "clk" picks the
    // testbench clock over a submodule's port of the same name.
    const int index = findSignalIndex(clockName.empty() ? "clk" : clockName);
    if (index < 0) {
        return edges;
    }

    // An edge is a strict 0 -> 1 (or 1 -> 0) step of the LSB; transitions
    // through x or z are not counted as clock edges.
    const char from = risingEdge ? '0' : '1';
    const char to = risingEdge ? '1' : '0';
    char previous = '\0';
    const auto hIdx = static_cast<std::size_t>(signalHistoryIndex_[static_cast<std::size_t>(index)]);
    for (const VcdSample& sample : histories_[hIdx]) {
        const char bit = sample.bits.empty() ? 'x' : sample.bits.back();
        if (previous == from && bit == to) {
            edges.push_back(sample.time);
        }
        previous = bit;
    }
    return edges;
}

} // namespace circus
