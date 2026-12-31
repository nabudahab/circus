// =============================================================================
// SlangFrontend.cpp - Turns `slang --ast-json` output into an RtlDesign
// =============================================================================
// Pipeline:
//   1. runSlang()     - launches the `slang` binary (no shell, so file names with
//                       spaces or quotes are safe) and captures its output.
//   2. AstConverter   - walks the JSON syntax tree slang wrote and fills an
//                       RtlDesign (modules, ports, instances, interfaces, enums).
//
// Quirks of slang 12.2's AST JSON that shape the converter below:
//   * Only the FIRST instance of a module definition carries a full `body`
//     object. Later instances of the same definition carry the string
//     "<addr> <defName>", so we index every `InstanceBody` by its `addr` first.
//   * Cross references are strings of the form "<addr> <name>"; the numeric
//     address is noise for us, so stripAddress() removes it.
//   * Interface instances look like module instances. They are recognised by
//     their definition kind (or by having `Modport` members).
//   * `EnumType` nodes live both inside packages and inside module bodies.
// =============================================================================

#include "core/SlangFrontend.hpp"

#include "core/Json.hpp"
#include "core/ValueFormatter.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace circus {

namespace {

// -----------------------------------------------------------------------------
// Small string helpers
// -----------------------------------------------------------------------------

// Returns `text` without leading/trailing whitespace.
std::string trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(begin, end - begin);
}

// slang writes cross references as "<numeric address> <name>". Returns the
// numeric address token, or "" when `text` has no such prefix.
std::string addressToken(const std::string& text) {
    size_t i = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    if (i > 0 && i < text.size() && text[i] == ' ') {
        return text.substr(0, i);
    }
    return "";
}

// Removes the "<numeric address> " prefix described above (if present).
std::string stripAddress(const std::string& text) {
    const std::string token = addressToken(text);
    if (token.empty()) return text;
    return trim(text.substr(token.size() + 1));
}

// Reads a JSON node that holds an address as a decimal string. Addresses are
// numbers on the node itself ("addr": 123) but strings inside references.
std::string addressOf(const JsonValue& node) {
    const JsonValue& addr = node.atKey("addr");
    if (addr.isInt()) return std::to_string(addr.asInt());
    if (addr.isDouble()) return std::to_string(static_cast<int64_t>(addr.asDouble()));
    if (addr.isString()) return addr.asString();
    return "";
}

// Lower-cases ASCII text.
std::string toLower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Slang emits signed decimal indices for elaborated packed ranges.
bool parseDecimalInt(const std::string& text, int& value) {
    const std::string t = trim(text);
    const auto [end, error] = std::from_chars(t.data(), t.data() + t.size(), value);
    return error == std::errc{} && end == t.data() + t.size();
}

constexpr long long kMaxSignalWidth = 1 << 24;

// -----------------------------------------------------------------------------
// JSON node helpers
// -----------------------------------------------------------------------------

// Builds a SourceLocation from slang's `source_file` / `source_line` keys
// (present because we pass --ast-json-source-info). The file is made absolute
// so the UI can open it no matter which directory it runs from.
SourceLocation locationOf(const JsonValue& node) {
    SourceLocation loc;
    const std::string file = node.atKey("source_file").asString();
    if (file.empty()) return loc;
    std::error_code ec;
    std::filesystem::path path = std::filesystem::absolute(file, ec);
    loc.file = ec ? file : path.lexically_normal().string();
    loc.line = static_cast<int>(node.atKey("source_line").asInt());
    return loc;
}

// Converts slang's direction strings ("In", "Out", "InOut", "Ref") to PortDir.
PortDir parseDirection(const std::string& text) {
    if (text == "Out") return PortDir::Output;
    if (text == "InOut" || text == "Ref") return PortDir::Inout;
    return PortDir::Input;
}

// Returns the `members` array of a scope node (empty array if none).
const JsonValue::Array& membersOf(const JsonValue& node) {
    return node.atKey("members").asArray();
}

// Resolves a slang symbol reference ("<addr> <name>") to its scoped name using
// `symbolAddrToName` when available (e.g. "aluif.zero" or "rfif.write_data"),
// falling back to the stripped leaf name.
std::string resolveSymbolName(
    const std::string& symbolRef,
    const std::unordered_map<std::string, std::string>& symbolAddrToName) {
    const std::string addr = addressToken(symbolRef);
    if (!addr.empty()) {
        const auto it = symbolAddrToName.find(addr);
        if (it != symbolAddrToName.end()) return it->second;
    }
    return stripAddress(symbolRef);
}

// Collects, in order, every signal name an expression reads or writes.
//
// slang expressions are trees. A port connected to `a` is a bare `NamedValue`,
// an interface member like `aluif.zero` is a `HierarchicalValue`, and slicing,
// indexing, or ternary muxes wrap them in parent nodes. We walk the whole tree
// and resolve every symbol through `symbolAddrToName` so interface members keep
// their `"<ifaceInst>.<member>"` prefix.
void collectNetNames(const JsonValue& node,
                     const std::unordered_map<std::string, std::string>& symbolAddrToName,
                     std::vector<std::string>& names) {
    if (node.isArray()) {
        for (const JsonValue& child : node.asArray()) {
            collectNetNames(child, symbolAddrToName, names);
        }
        return;
    }
    if (!node.isObject()) return;

    const std::string kind = node.atKey("kind").asString();
    if (kind == "NamedValue" || kind == "HierarchicalValue") {
        const std::string name = resolveSymbolName(node.atKey("symbol").asString(), symbolAddrToName);
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
        }
        return;
    }
    for (const auto& [key, child] : node.asObject()) {
        // Source-range keys are plain numbers/strings; only containers matter.
        if (child.isObject() || child.isArray()) {
            collectNetNames(child, symbolAddrToName, names);
        }
    }
}

// Extracts the single target signal name on the left-hand side of an assignment
// (peeling ElementSelect / RangeSelect / MemberAccess wrappers around the base
// NamedValue or HierarchicalValue).
std::string extractLhsSignal(
    const JsonValue& node,
    const std::unordered_map<std::string, std::string>& symbolAddrToName) {
    if (!node.isObject()) return "";
    const std::string kind = node.atKey("kind").asString();
    if (kind == "NamedValue" || kind == "HierarchicalValue") {
        return resolveSymbolName(node.atKey("symbol").asString(), symbolAddrToName);
    }
    if (node.hasKey("value")) return extractLhsSignal(node.atKey("value"), symbolAddrToName);
    if (node.hasKey("operand")) return extractLhsSignal(node.atKey("operand"), symbolAddrToName);
    return "";
}

// -----------------------------------------------------------------------------
// Running slang
// -----------------------------------------------------------------------------

// A temp file that is deleted when this object goes out of scope, so every
// exit path of elaborateRtlWithSlang() cleans up after itself.
class TempFile {
public:
    TempFile() {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
        if (ec) dir = "/tmp";
        std::string pattern = (dir / "circus-slang-XXXXXX").string();
        const int fd = ::mkstemp(pattern.data());
        if (fd >= 0) {
            ::close(fd);
            path_ = pattern;
        }
    }
    ~TempFile() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    const std::string& path() const { return path_; }

private:
    std::string path_;
};

// Reads a file into a single exact-sized string without double-buffering.
// Caps at `maxBytes` (default 512 MiB) so runaway AST dumps fail gracefully
// instead of exhausting system RAM.
std::string readFile(const std::string& path,
                     std::size_t maxBytes = 512ULL * 1024ULL * 1024ULL,
                     bool* tooLargeOut = nullptr) {
    if (tooLargeOut != nullptr) *tooLargeOut = false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return "";
    const std::streampos endPos = in.tellg();
    if (endPos <= 0) return "";
    const auto size = static_cast<std::size_t>(endPos);
    if (size > maxBytes) {
        if (tooLargeOut != nullptr) *tooLargeOut = true;
        return "";
    }
    std::string out(size, '\0');
    in.seekg(0, std::ios::beg);
    if (!in.read(out.data(), static_cast<std::streamsize>(size))) {
        return "";
    }
    return out;
}

struct ProcessOutcome {
    bool launched = false; // false if the program could not be started at all
    int  exitCode = -1;
};

// Runs `argv` without a shell, sending both stdout and stderr to `logPath`.
// fork/exec is used (instead of std::system) so arguments are never re-parsed
// by a shell: a path with spaces or `$` cannot break or hijack the command.
ProcessOutcome runProcess(const std::vector<std::string>& argv, const std::string& logPath) {
    ProcessOutcome outcome;

    std::vector<char*> rawArgs;
    rawArgs.reserve(argv.size() + 1);
    for (const std::string& arg : argv) rawArgs.push_back(const_cast<char*>(arg.c_str()));
    rawArgs.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) return outcome;

    if (pid == 0) {
        // Child: redirect output, then replace ourselves with slang.
        const int logFd = ::open(logPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (logFd >= 0) {
            ::dup2(logFd, STDOUT_FILENO);
            ::dup2(logFd, STDERR_FILENO);
            ::close(logFd);
        }
        ::execvp(rawArgs[0], rawArgs.data());
        // Only reached if exec failed (e.g. binary not found). 127 is the shell
        // convention for "command not found"; the parent recognises it.
        _exit(127);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return outcome;
    }
    outcome.launched = true;
    if (WIFEXITED(status)) {
        outcome.exitCode = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        outcome.exitCode = 128 + WTERMSIG(status);
    }
    return outcome;
}

// -----------------------------------------------------------------------------
// AST JSON -> RtlDesign
// -----------------------------------------------------------------------------

// Bit width and enum name derived from one slang `type` string.
struct TypeInfo {
    int         width = 1;
    std::string enumType; // canonical EnumDef name ("pkg::name"), or "" if not an enum
};

// What we remember about an instance of an interface while converting its
// parent module, so InterfacePort connections can name the interface type.
struct InterfaceInstanceInfo {
    std::string instanceName;
    std::string interfaceName;
};

// Walks slang's AST JSON and builds an RtlDesign. One converter handles one
// slang run; the JSON tree must outlive it (we keep pointers into it).
class AstConverter {
public:
    explicit AstConverter(const JsonValue& root) : root_(root) {}

    // Fills `designOut`. Returns false (with `errorOut` set) if the JSON has no
    // top-level module to convert.
    bool convert(const std::string& requestedTop, RtlDesign& designOut, std::string& errorOut) {
        // Pre-passes so later steps can resolve references in any order.
        indexBodies(root_);
        indexInterfaceDefinitions();
        collectEnums(root_, "");

        // Every top-level `Instance` is a root of the design hierarchy.
        std::vector<std::string> topNames;
        for (const JsonValue& member : membersOf(root_.atKey("design"))) {
            if (member.atKey("kind").asString() != "Instance") continue;
            const JsonValue* body = resolveBody(member);
            if (body == nullptr) continue;
            topNames.push_back(body->atKey("name").asString());
            convertBody(*body);
        }

        if (topNames.empty()) {
            errorOut = "slang produced no top-level module (is --top spelled correctly?)";
            return false;
        }
        const bool requestedFound =
            !requestedTop.empty() &&
            std::find(topNames.begin(), topNames.end(), requestedTop) != topNames.end();
        design_.topModule = requestedFound ? requestedTop : topNames.front();

        designOut = std::move(design_);
        return true;
    }

private:
    const JsonValue&                                root_;
    RtlDesign                                       design_;
    std::unordered_map<std::string, const JsonValue*> bodiesByAddr_;
    std::set<std::string>                           interfaceDefNames_;
    std::set<std::string>                           convertedDefinitions_;
    std::set<std::string>                           seenEnums_;
    // Maps typedef names (both unqualified "word_t" and "pkg::word_t") to their
    // underlying slang type string (e.g. "logic[31:0]") so widths resolve cleanly.
    std::unordered_map<std::string, std::string>    typeAliases_;

    // ---- pre-passes ---------------------------------------------------------

    // Records every `InstanceBody` object by address. Repeat instances only
    // hold "<addr> <defName>", so this is how they find their real body.
    void indexBodies(const JsonValue& node) {
        if (node.isArray()) {
            for (const JsonValue& child : node.asArray()) indexBodies(child);
            return;
        }
        if (!node.isObject()) return;
        if (node.atKey("kind").asString() == "InstanceBody") {
            const std::string addr = addressOf(node);
            if (!addr.empty()) bodiesByAddr_.emplace(addr, &node);
        }
        for (const auto& [key, child] : node.asObject()) {
            if (child.isObject() || child.isArray()) indexBodies(child);
        }
    }

    // slang lists every definition at the root with its kind; this is the most
    // reliable way to tell an `interface` from a `module`.
    void indexInterfaceDefinitions() {
        for (const JsonValue& def : root_.atKey("definitions").asArray()) {
            if (def.atKey("definitionKind").asString() == "Interface") {
                interfaceDefNames_.insert(def.atKey("name").asString());
            }
        }
    }

    // Finds every `EnumType` anywhere in the tree. `package` is the name of the
    // enclosing package (empty for enums declared inside a module).
    void collectEnums(const JsonValue& node, const std::string& package) {
        if (node.isArray()) {
            for (const JsonValue& child : node.asArray()) collectEnums(child, package);
            return;
        }
        if (!node.isObject()) return;

        const std::string kind = node.atKey("kind").asString();
        std::string childPackage = package;
        if (kind == "Package") childPackage = node.atKey("name").asString();
        if (kind == "InstanceBody") childPackage.clear();
        if (kind == "EnumType") addEnum(node, package);
        if (kind == "TypeAlias") {
            const std::string aliasName = node.atKey("name").asString();
            const std::string target = stripAddress(node.atKey("target").asString());
            if (!aliasName.empty() && !target.empty()) {
                typeAliases_[aliasName] = target;
                if (!package.empty()) {
                    typeAliases_[package + "::" + aliasName] = target;
                }
            }
        }

        for (const auto& [key, child] : node.asObject()) {
            if (child.isObject() || child.isArray()) collectEnums(child, childPackage);
        }
    }

    // Converts one `EnumType` node into an EnumDef (skipping duplicates).
    void addEnum(const JsonValue& node, const std::string& package) {
        EnumDef def;
        def.name = node.atKey("name").asString();
        if (def.name.empty()) return; // Anonymous enums cannot be referenced by name.
        def.packageName = package;
        if (!seenEnums_.insert(package + "::" + def.name).second) return;
        def.location = locationOf(node);

        def.width = analyzeType(node.atKey("baseType").asString()).width;
        for (const JsonValue& member : membersOf(node)) {
            if (member.atKey("kind").asString() != "EnumValue") continue;
            const std::string literal = member.atKey("value").asString();

            // Values look like "4'b10": the number before the apostrophe is the
            // enum's underlying bit width.
            const size_t tick = literal.find('\'');
            if (tick != std::string::npos) {
                int w = 0;
                if (parseDecimalInt(literal.substr(0, tick), w) && w > 0) {
                    def.width = w;
                }
            }
            if (const auto value = parseSvLiteral(literal)) {
                def.values[*value] = member.atKey("name").asString();
            } else if (literal.starts_with('-') && def.width <= 64) {
                // Unsized signed enum values are printed as decimal (e.g. -2 for int).
                // Store the same unsigned bit pattern the waveform reader returns.
                if (const auto magnitude = parseSvLiteral(literal.substr(1))) {
                    uint64_t bits = uint64_t{0} - *magnitude;
                    if (def.width < 64) bits &= (uint64_t{1} << def.width) - 1;
                    def.values[bits] = member.atKey("name").asString();
                }
            }
        }
        design_.enums.push_back(std::move(def));
    }

    // ---- types --------------------------------------------------------------

    // Finds an enum by a type name as slang prints it ("alu_op_t" or
    // "alu_ops_pkg::alu_op_t"). Returns nullptr if the type is not an enum.
    const EnumDef* findEnumByTypeName(const std::string& typeName) const {
        if (const EnumDef* exact = design_.findEnum(typeName)) return exact;
        // Fall back to the last name component so a module-local enum that slang
        // prints with a scope prefix still resolves.
        const size_t sep = typeName.rfind("::");
        if (sep == std::string::npos) return nullptr;
        return design_.findEnum(typeName.substr(sep + 2));
    }

    // Width of a built-in SystemVerilog type name (without dimensions).
    static int builtinTypeWidth(const std::string& baseName) {
        // Drop "signed"/"unsigned" words: they do not change the bit count.
        std::istringstream words(toLower(baseName));
        std::string word;
        std::string core;
        while (words >> word) {
            if (word == "signed" || word == "unsigned") continue;
            core += word;
        }
        if (core == "byte") return 8;
        if (core == "shortint") return 16;
        if (core == "int" || core == "integer") return 32;
        if (core == "longint" || core == "time") return 64;
        return 1; // logic, bit, reg, wire, and anything we cannot size.
    }

    // Multiplies out the packed dimensions that directly follow a base type,
    // e.g. "[1:0][3:0]" -> 2 * 4 = 8. Parsing stops at anything that is not a
    // bracket group, so unpacked dimensions after a space are ignored.
    static long long packedDimensionsWidth(const std::string& dims) {
        long long total = 1;
        size_t pos = 0;
        while (pos < dims.size() && dims[pos] == '[') {
            const size_t close = dims.find(']', pos);
            if (close == std::string::npos) break;
            const std::string range = dims.substr(pos + 1, close - pos - 1);
            const size_t colon = range.find(':');
            if (colon == std::string::npos) break; // "[N]" or "[$]" - not a packed range
            int left = 0;
            int right = 0;
            if (!parseDecimalInt(range.substr(0, colon), left) ||
                !parseDecimalInt(range.substr(colon + 1), right)) {
                break;
            }
            const long long width = std::llabs(static_cast<long long>(left) - right) + 1;
            total = std::min(kMaxSignalWidth, total * width);
            pos = close + 1;
        }
        return total;
    }

    // Derives width and enum-ness from a slang `type` string such as "logic",
    // "logic[7:0]", "3944153564416 alu_ops_pkg::alu_op_t" (type alias with its
    // address prefix) or "bit[15:0]".
    TypeInfo analyzeType(const std::string& rawType, int depth = 0) const {
        const std::string text = trim(stripAddress(rawType));
        const size_t bracket = text.find('[');
        const std::string base = trim(text.substr(0, bracket));
        const std::string dims = bracket == std::string::npos ? "" : text.substr(bracket);

        TypeInfo info;
        long long baseWidth = 1;
        if (const EnumDef* def = findEnumByTypeName(base)) {
            // An enum port inherits the enum's own bit width.
            baseWidth = def->width;
            info.enumType = def->packageName.empty() ? def->name
                                                     : def->packageName + "::" + def->name;
        } else if (depth < 6) {
            // Follow SystemVerilog typedef aliases such as `typedef logic [31:0] word_t;`.
            auto it = typeAliases_.find(base);
            if (it == typeAliases_.end()) {
                const size_t sep = base.rfind("::");
                if (sep != std::string::npos) it = typeAliases_.find(base.substr(sep + 2));
            }
            if (it != typeAliases_.end() && it->second != base) {
                TypeInfo resolved = analyzeType(it->second, depth + 1);
                baseWidth = resolved.width;
                info.enumType = resolved.enumType;
            } else {
                baseWidth = builtinTypeWidth(base);
            }
        } else {
            baseWidth = builtinTypeWidth(base);
        }
        const long long total = baseWidth * packedDimensionsWidth(dims);
        info.width = static_cast<int>(std::clamp(total, 1LL, kMaxSignalWidth));
        return info;
    }

    // ---- bodies and instances ----------------------------------------------

    // Finds the full `InstanceBody` of an Instance node: inline object for the
    // first occurrence, or a lookup by address for "<addr> <defName>" strings.
    const JsonValue* resolveBody(const JsonValue& instance) const {
        const JsonValue& body = instance.atKey("body");
        if (body.isObject()) return &body;
        if (body.isString()) {
            const auto it = bodiesByAddr_.find(addressToken(body.asString()));
            if (it != bodiesByAddr_.end()) return it->second;
        }
        return nullptr;
    }

    // True if `body` is an interface definition rather than a module.
    bool isInterfaceBody(const JsonValue& body) const {
        if (interfaceDefNames_.count(body.atKey("name").asString()) > 0) return true;
        for (const JsonValue& member : membersOf(body)) {
            if (member.atKey("kind").asString() == "Modport") return true;
        }
        return false;
    }

    // Gathers Instance nodes in a scope, looking through generate blocks and
    // instance arrays so conditionally created instances are not lost.
    static void collectInstances(const JsonValue& members,
                                 std::vector<const JsonValue*>& out) {
        for (const JsonValue& member : members.asArray()) {
            const std::string kind = member.atKey("kind").asString();
            if (kind == "Instance") {
                out.push_back(&member);
            } else if (kind == "GenerateBlock" || kind == "GenerateBlockArray" ||
                       kind == "InstanceArray") {
                collectInstances(member.atKey("members"), out);
            }
        }
    }

    // Converts one module or interface definition body (once per definition
    // name) and, for modules, everything instantiated beneath it.
    //
    // Parameterised modules share a definition name; the first body seen wins,
    // which is enough for a diagram (instances still record their own names).
    void convertBody(const JsonValue& body) {
        const std::string name = body.atKey("name").asString();
        if (name.empty() || !convertedDefinitions_.insert(name).second) return;

        if (isInterfaceBody(body)) {
            design_.interfaces.push_back(buildInterfaceDef(body));
            return;
        }

        // Reserve this module's slot now so parents precede children in the
        // output (the vector may grow while we recurse).
        const size_t slot = design_.modules.size();
        design_.modules.emplace_back();

        RtlModule module;
        module.name = name;
        module.location = locationOf(body);
        for (const JsonValue& member : membersOf(body)) {
            if (const auto port = buildPort(member)) module.ports.push_back(*port);
        }

        std::vector<const JsonValue*> instanceNodes;
        collectInstances(body.atKey("members"), instanceNodes);

        // Build a lookup from slang symbol address -> scoped signal name for
        // this module: local variables/nets map to their name ("writeback"),
        // and members of local interface instances map to "<iface>.<member>"
        // (e.g. "aluif.op", "rfif.write_data", "full_ctif.control").
        std::unordered_map<std::string, std::string> symbolAddrToName;
        indexModuleSymbols(body.atKey("members"), "", symbolAddrToName, module.signalTypes);

        // First pass: remember which instances are interfaces, by address, so
        // InterfacePort connections (which refer to them by address) can name
        // the interface type, and index each interface instance's signals.
        std::map<std::string, InterfaceInstanceInfo> interfaceInstances;
        for (const JsonValue* inst : instanceNodes) {
            const JsonValue* instBody = resolveBody(*inst);
            if (instBody == nullptr || !isInterfaceBody(*instBody)) continue;
            const std::string instName = inst->atKey("name").asString();
            interfaceInstances[addressOf(*inst)] = {instName,
                                                    instBody->atKey("name").asString()};
            indexModuleSymbols(instBody->atKey("members"), instName + ".", symbolAddrToName,
                               module.signalTypes);
        }

        // Second pass: build the instances (using symbolAddrToName so port
        // expressions like `aluif.zero` keep their interface prefix) and
        // extract continuous `assign` glue plus `always_comb`/`always_ff` blocks.
        for (const JsonValue* inst : instanceNodes) {
            module.instances.push_back(buildInstance(*inst, interfaceInstances, symbolAddrToName));
        }
        // Signal-dependent processes claim their saved IDs first, even when
        // a constant-only process drives another bit in the same vector.
        std::vector<RtlProcessBlock> constantProcesses;
        collectModuleDataflow(body.atKey("members"), symbolAddrToName,
                              module.assignments, module.processes, constantProcesses);
        std::move(constantProcesses.begin(), constantProcesses.end(), std::back_inserter(module.processes));
        design_.modules[slot] = std::move(module);

        for (const JsonValue* inst : instanceNodes) {
            if (const JsonValue* childBody = resolveBody(*inst)) convertBody(*childBody);
        }
    }

    // Converts a `Port` or `InterfacePort` member of a module body. Returns
    // nullopt for members that are not ports (nets, variables, instances...).
    std::optional<RtlPort> buildPort(const JsonValue& member) const {
        const std::string kind = member.atKey("kind").asString();
        if (kind != "Port" && kind != "InterfacePort") return std::nullopt;

        RtlPort port;
        port.name = member.atKey("name").asString();
        port.location = locationOf(member);

        if (kind == "InterfacePort") {
            // e.g. `stream.initiator out`: the type is an interface, not a vector.
            port.isInterface = true;
            port.interfaceName = stripAddress(member.atKey("interfaceDef").asString());
            port.modportName = stripAddress(member.atKey("modport").asString());
            port.typeText = port.interfaceName;
            return port;
        }

        port.dir = parseDirection(member.atKey("direction").asString());
        port.typeText = stripAddress(member.atKey("type").asString());
        const TypeInfo info = analyzeType(member.atKey("type").asString());
        port.width = info.width;
        port.enumType = info.enumType;
        return port;
    }

    // Converts one `Instance` node, including its port connections.
    RtlInstance buildInstance(
        const JsonValue& inst,
        const std::map<std::string, InterfaceInstanceInfo>& interfaceInstances,
        const std::unordered_map<std::string, std::string>& symbolAddrToName) const {
        RtlInstance result;
        result.instanceName = inst.atKey("name").asString();
        result.instLocation = locationOf(inst);

        const JsonValue* body = resolveBody(inst);
        if (body != nullptr) {
            result.moduleName = body->atKey("name").asString();
            result.defLocation = locationOf(*body);
            result.isInterface = isInterfaceBody(*body);
        } else if (inst.atKey("body").isString()) {
            // Unresolvable repeat reference: still recover the module name.
            result.moduleName = stripAddress(inst.atKey("body").asString());
        }

        for (const JsonValue& connection : inst.atKey("connections").asArray()) {
            addConnections(connection, body, interfaceInstances, symbolAddrToName, result);
        }
        return result;
    }

    // Indexes Variable and Net declarations inside a scope into `symbolAddrToName`
    // and records each signal's width and optional enum type in `signalTypes`.
    void indexModuleSymbols(
        const JsonValue& members,
        const std::string& prefix,
        std::unordered_map<std::string, std::string>& symbolAddrToName,
        std::map<std::string, RtlSignalInfo>& signalTypes) const {
        for (const JsonValue& member : members.asArray()) {
            const std::string kind = member.atKey("kind").asString();
            if (kind == "Variable" || kind == "Net") {
                const std::string addr = addressOf(member);
                const std::string name = member.atKey("name").asString();
                if (!addr.empty() && !name.empty()) {
                    const std::string scoped = prefix + name;
                    symbolAddrToName[addr] = scoped;
                    const TypeInfo info = analyzeType(member.atKey("type").asString());
                    signalTypes[scoped] = {info.width, info.enumType};
                }
            } else if (kind == "GenerateBlock" || kind == "GenerateBlockArray") {
                indexModuleSymbols(member.atKey("members"), prefix, symbolAddrToName, signalTypes);
            }
        }
    }

    // Recursively walks a procedural statement subtree (if/case/block/etc.) to
    // record every assignment `lhs = rhs`, including enclosing condition signals
    // (so mux select signals like `ctif.control.reg_src` inside `case(...)` are
    // captured as drivers of `writeback`).
    void collectStatementAssignments(
        const JsonValue& node,
        const std::unordered_map<std::string, std::string>& symbolAddrToName,
        const std::vector<std::string>& condSignals,
        std::vector<RtlAssignment>& out) const {
        if (node.isArray()) {
            for (const JsonValue& child : node.asArray()) {
                collectStatementAssignments(child, symbolAddrToName, condSignals, out);
            }
            return;
        }
        if (!node.isObject()) return;

        const std::string kind = node.atKey("kind").asString();
        if (kind == "Assignment") {
            const std::string lhs = extractLhsSignal(node.atKey("left"), symbolAddrToName);
            if (!lhs.empty()) {
                RtlAssignment assign;
                assign.lhs = lhs;
                assign.rhs = condSignals;
                collectNetNames(node.atKey("right"), symbolAddrToName, assign.rhs);
                const TypeInfo info = analyzeType(node.atKey("type").asString());
                assign.width = info.width;
                assign.enumType = info.enumType;
                out.push_back(std::move(assign));
            }
            return;
        }

        // Propagate if / case condition expressions down to nested assignments.
        if (kind == "Conditional" || kind == "Case") {
            std::vector<std::string> nextCond = condSignals;
            if (node.hasKey("conditions")) {
                collectNetNames(node.atKey("conditions"), symbolAddrToName, nextCond);
            }
            if (node.hasKey("expr")) {
                collectNetNames(node.atKey("expr"), symbolAddrToName, nextCond);
            }
            for (const auto& [key, child] : node.asObject()) {
                if (key == "conditions" || key == "expr") continue;
                if (child.isObject() || child.isArray()) {
                    collectStatementAssignments(child, symbolAddrToName, nextCond, out);
                }
            }
            return;
        }

        for (const auto& [key, child] : node.asObject()) {
            if (child.isObject() || child.isArray()) {
                collectStatementAssignments(child, symbolAddrToName, condSignals, out);
            }
        }
    }

    // Extracts the SystemVerilog block label (e.g. `begin : writeback_mux`)
    // from a ProceduralBlock body, returning "" if the block is unnamed.
    static std::string extractProcessLabel(const JsonValue& body) {
        if (!body.isObject()) return "";
        const std::string direct = stripAddress(body.atKey("block").asString());
        if (!direct.empty()) return direct;
        if (body.hasKey("stmt")) {
            return extractProcessLabel(body.atKey("stmt"));
        }
        return "";
    }

    // Collects continuous `assign` glue into `assignments` and `always_comb` /
    // `always_ff` procedural blocks into `processes` (skipping Initial/Final).
    void collectModuleDataflow(
        const JsonValue& members,
        const std::unordered_map<std::string, std::string>& symbolAddrToName,
        std::vector<RtlAssignment>& assignments,
        std::vector<RtlProcessBlock>& processes,
        std::vector<RtlProcessBlock>& constantProcesses) const {
        for (const JsonValue& member : members.asArray()) {
            const std::string kind = member.atKey("kind").asString();
            if (kind == "ContinuousAssign") {
                collectStatementAssignments(member.atKey("assignment"), symbolAddrToName, {},
                                            assignments);
            } else if (kind == "ProceduralBlock") {
                const std::string procKind = member.atKey("procedureKind").asString();
                if (procKind == "Initial" || procKind == "Final") continue;

                std::vector<RtlAssignment> procAssigns;
                collectStatementAssignments(member.atKey("body"), symbolAddrToName, {}, procAssigns);
                if (procAssigns.empty()) continue;

                RtlProcessBlock proc;
                proc.kind = (procKind == "AlwaysFF") ? "always_ff" : "always_comb";
                proc.location = locationOf(member);
                proc.name = extractProcessLabel(member.atKey("body"));

                std::set<std::string> seenOut;
                std::set<std::string> seenIn;
                for (const RtlAssignment& a : procAssigns) {
                    if (seenOut.insert(a.lhs).second) proc.outputs.push_back(a.lhs);
                    for (const std::string& src : a.rhs) {
                        if (seenIn.insert(src).second) proc.inputs.push_back(src);
                    }
                }
                // Self-reads do not need a wire, but they still count as signal
                // dependencies when naming processes such as a toggling register.
                proc.inputs.erase(
                    std::remove_if(proc.inputs.begin(), proc.inputs.end(),
                                   [&seenOut](const std::string& s) { return seenOut.count(s) > 0; }),
                    proc.inputs.end());

                if (proc.name.empty() && !proc.outputs.empty()) {
                    // A leading constant default is a driver, but saved diagrams
                    // name an unlabelled process after its first signal-dependent assignment.
                    const auto driven = std::find_if(procAssigns.begin(), procAssigns.end(),
                        [](const RtlAssignment& a) { return !a.rhs.empty(); });
                    const auto& name = driven == procAssigns.end() ? proc.outputs.front() : driven->lhs;
                    proc.name = (proc.kind == "always_ff" ? "reg_" : "comb_") + name;
                }
                if (!proc.name.empty()) {
                    auto& destination = seenIn.empty() ? constantProcesses : processes;
                    destination.push_back(std::move(proc));
                }
            } else if (kind == "GenerateBlock" || kind == "GenerateBlockArray") {
                collectModuleDataflow(member.atKey("members"), symbolAddrToName, assignments,
                                      processes, constantProcesses);
            }
        }
    }

    // Looks up a port member of a child body by name (used when a connection
    // refers to its port with a string instead of an inline object).
    static const JsonValue* findPortMember(const JsonValue* body, const std::string& name) {
        if (body == nullptr) return nullptr;
        for (const JsonValue& member : membersOf(*body)) {
            const std::string kind = member.atKey("kind").asString();
            if ((kind == "Port" || kind == "InterfacePort") &&
                member.atKey("name").asString() == name) {
                return &member;
            }
        }
        return nullptr;
    }

    // Translates one entry of an Instance's `connections` array into zero or
    // more RtlConnections appended to `inst`.
    void addConnections(const JsonValue& connection,
                        const JsonValue* childBody,
                        const std::map<std::string, InterfaceInstanceInfo>& interfaceInstances,
                        const std::unordered_map<std::string, std::string>& symbolAddrToName,
                        RtlInstance& inst) const {
        // `port` is usually an object, but may be the string "<addr> <name>".
        const JsonValue& portField = connection.atKey("port");
        const JsonValue* portNode = nullptr;
        std::string portName;
        if (portField.isObject()) {
            portNode = &portField;
            portName = portField.atKey("name").asString();
        } else if (portField.isString()) {
            portName = stripAddress(portField.asString());
            portNode = findPortMember(childBody, portName);
        }
        const bool interfacePort =
            (portNode != nullptr && portNode->atKey("kind").asString() == "InterfacePort") ||
            connection.hasKey("ifaceInstance");

        if (interfacePort) {
            RtlConnection rc;
            rc.portName = portName;
            rc.isInterface = true;

            // `ifaceInstance` names the interface instance in the parent scope
            // ("<addr> u_filter_out_if"); its address finds the interface type.
            const std::string ifaceRef = connection.atKey("ifaceInstance").asString();
            rc.netName = stripAddress(ifaceRef);

            // Modport: prefer the connection's, else the child port's declaration.
            rc.modportName = stripAddress(connection.atKey("modport").asString());
            if (rc.modportName.empty() && portNode != nullptr) {
                rc.modportName = stripAddress(portNode->atKey("modport").asString());
            }

            // Interface type: prefer the child port's `interfaceDef`, else the
            // type of the interface instance the connection points at.
            if (portNode != nullptr) {
                rc.interfaceName = stripAddress(portNode->atKey("interfaceDef").asString());
            }
            if (rc.interfaceName.empty()) {
                const auto it = interfaceInstances.find(addressToken(ifaceRef));
                if (it != interfaceInstances.end()) rc.interfaceName = it->second.interfaceName;
            }
            inst.connections.push_back(std::move(rc));
            return;
        }

        // Regular data port.
        const JsonValue& expr = connection.atKey("expr");
        if (!expr.isObject()) return; // Unconnected port: nothing to wire.

        PortDir dir = PortDir::Input;
        TypeInfo type;
        if (portNode != nullptr) {
            dir = parseDirection(portNode->atKey("direction").asString());
            type = analyzeType(portNode->atKey("type").asString());
        }

        // Outputs are modelled by slang as an Assignment whose `left` is the
        // parent net being driven (`right` is an EmptyArgument placeholder).
        // Inputs hand us the driving expression directly.
        std::vector<std::string> nets;
        if (expr.atKey("kind").asString() == "Assignment") {
            collectNetNames(expr.atKey("left"), symbolAddrToName, nets);
        } else {
            collectNetNames(expr, symbolAddrToName, nets);
        }

        for (const std::string& net : nets) {
            RtlConnection rc;
            rc.portName = portName;
            rc.dir = dir;
            rc.netName = net;
            rc.width = type.width;
            rc.enumType = type.enumType;
            inst.connections.push_back(std::move(rc));
        }
    }

    // ---- interfaces ---------------------------------------------------------

    // Builds an InterfaceDef from an interface body: its signals plus the
    // initiator/target modports. Signal directions are taken from the
    // initiator modport, matching InterfaceSignal's documented meaning.
    InterfaceDef buildInterfaceDef(const JsonValue& body) const {
        InterfaceDef def;
        def.name = body.atKey("name").asString();
        def.location = locationOf(body);

        // Header ports (typically clk and rst_n) are not data signals; the
        // first two name the interface's clock and reset.
        std::set<std::string> headerPorts;
        std::vector<std::string> headerPortOrder;
        std::vector<const JsonValue*> modports;
        for (const JsonValue& member : membersOf(body)) {
            const std::string kind = member.atKey("kind").asString();
            if (kind == "Port") {
                const std::string portName = member.atKey("name").asString();
                headerPorts.insert(portName);
                headerPortOrder.push_back(portName);
            } else if (kind == "Modport") {
                modports.push_back(&member);
            }
        }
        if (headerPortOrder.size() > 0) def.clock = headerPortOrder[0];
        if (headerPortOrder.size() > 1) def.reset = headerPortOrder[1];

        // Choose modports by conventional name first, otherwise by position.
        const JsonValue* initiator = nullptr;
        const JsonValue* target = nullptr;
        for (const JsonValue* modport : modports) {
            const std::string name = modport->atKey("name").asString();
            if (name == def.initiatorModport) initiator = modport;
            if (name == def.targetModport) target = modport;
        }
        if (initiator == nullptr && !modports.empty()) initiator = modports[0];
        if (target == nullptr && modports.size() > 1) target = modports[1];
        if (initiator != nullptr) def.initiatorModport = initiator->atKey("name").asString();
        if (target != nullptr) def.targetModport = target->atKey("name").asString();

        for (const JsonValue& member : membersOf(body)) {
            const std::string kind = member.atKey("kind").asString();
            if (kind != "Variable" && kind != "Net") continue;
            const std::string signalName = member.atKey("name").asString();
            if (headerPorts.count(signalName) > 0) continue; // Net backing a header port.

            InterfaceSignal signal;
            signal.name = signalName;
            const TypeInfo info = analyzeType(member.atKey("type").asString());
            signal.width = info.width;
            signal.enumType = info.enumType;

            // Direction as seen from the initiator: look the signal up in that modport.
            if (initiator != nullptr) {
                for (const JsonValue& mp : membersOf(*initiator)) {
                    if (mp.atKey("name").asString() == signalName) {
                        signal.dir = parseDirection(mp.atKey("direction").asString());
                        break;
                    }
                }
            }
            def.signals.push_back(std::move(signal));
        }
        return def;
    }
};

} // namespace

// Runs slang, parses its JSON, and converts it to an RtlDesign.
ElaborateResult elaborateRtlWithSlang(const ElaborateOptions& options) {
    ElaborateResult result;

    if (options.sourceFiles.empty()) {
        result.diagnostics = "no SystemVerilog source files were given";
        return result;
    }

    // Both temp files are removed automatically on every return path below.
    TempFile jsonFile;
    TempFile logFile;
    if (jsonFile.path().empty() || logFile.path().empty()) {
        result.diagnostics = "could not create temporary files for slang";
        return result;
    }

    // `--ast-json <file>` writes pure JSON to the file (unlike `-`, which mixes
    // in banner text), so stdout/stderr stay free for diagnostics.
    // `--single-unit` lets `.vh` include guards work across files (matching Verilator),
    // `--timescale 1ns/1ps` avoids mixed-timescale errors between RTL and testbenches,
    // and `-Wno-error=multiple-always-assigns` allows FPGA RAM `initial` + `always_ff`.
    std::vector<std::string> args = {options.slangBinary, "--quiet", "--single-unit",
                                     "--timescale", "1ns/1ps",
                                     "-Wno-error=multiple-always-assigns",
                                     "--ast-json", jsonFile.path(),
                                     "--ast-json-source-info"};
    if (!options.topModule.empty()) {
        args.push_back("--top");
        args.push_back(options.topModule);
    }
    for (const std::string& dir : options.includeDirs) {
        args.push_back("-I");
        args.push_back(dir);
    }
    for (const std::string& file : options.sourceFiles) args.push_back(file);

    const ProcessOutcome outcome = runProcess(args, logFile.path());
    const std::string log = readFile(logFile.path());

    if (!outcome.launched || outcome.exitCode == 127) {
        result.slangMissing = true;
        result.diagnostics = "could not run '" + options.slangBinary +
                             "'. Is slang installed and on PATH?" +
                             (log.empty() ? "" : "\n" + log);
        return result;
    }
    if (outcome.exitCode != 0) {
        result.diagnostics = log.empty() ? "slang failed with exit code " +
                                               std::to_string(outcome.exitCode)
                                         : log;
        return result;
    }

    bool jsonTooLarge = false;
    const std::string jsonText = readFile(jsonFile.path(), 512ULL * 1024ULL * 1024ULL, &jsonTooLarge);
    if (jsonTooLarge) {
        result.diagnostics = "slang AST JSON exceeded the 512 MiB safety limit; try selecting a narrower top module.";
        return result;
    }
    if (jsonText.empty()) {
        result.diagnostics = "slang finished but wrote no AST JSON" +
                             (log.empty() ? "" : "\n" + log);
        return result;
    }

    std::string parseError;
    const JsonValue root = JsonValue::parse(jsonText, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        result.diagnostics = "could not parse slang's AST JSON: " + parseError;
        return result;
    }

    AstConverter converter(root);
    std::string convertError;
    if (!converter.convert(options.topModule, result.design, convertError)) {
        result.diagnostics = convertError;
        return result;
    }

    // Warnings (exit code 0) are still worth showing in the UI.
    result.diagnostics = log;
    result.ok = true;
    return result;
}

} // namespace circus
