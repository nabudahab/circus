// =============================================================================
// TestbenchFinder.cpp - Deterministic testbench discovery for RTL modules.
// =============================================================================

#include "core/TestbenchFinder.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace circus {

namespace {

bool isSkippedDirName(const std::string& name)
{
    if (name.empty() || name[0] == '.') {
        return true;
    }
    return name == "build" || name == "obj_dir" || name == "out" ||
           name == "node_modules" || name == "target" || name == "__pycache__";
}

std::string toLowerAscii(std::string s)
{
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool isIdentChar(char ch)
{
    const unsigned char u = static_cast<unsigned char>(ch);
    return std::isalnum(u) != 0 || ch == '_' || ch == '$';
}

bool isHdlExtension(const std::string& extLower)
{
    return extLower == ".sv" || extLower == ".v";
}

bool isTestbenchFileExtension(const std::string& extLower)
{
    return extLower == ".sv" || extLower == ".v" || extLower == ".cpp" ||
           extLower == ".cc" || extLower == ".py";
}

// Ordered from highest priority to lowest priority.
std::vector<std::string> candidateNamesFor(const std::string& moduleName)
{
    return {
        "tb_" + moduleName,
        moduleName + "_tb",
        "testbench_" + moduleName,
        moduleName + "_testbench",
        "test_" + moduleName,
        moduleName + "_test",
        "sim_" + moduleName,
    };
}

// Checks whether a line declares `module [static|automatic] <targetName>`.
// Returns true on match. Ignores leading whitespace and `//` line comments.
bool lineDeclaresModule(const std::string& line, const std::string& targetName)
{
    size_t i = 0;
    const size_t n = line.size();
    while (i < n && std::isspace(static_cast<unsigned char>(line[i])) != 0) {
        ++i;
    }
    if (i + 2 <= n && line[i] == '/' && line[i + 1] == '/') {
        return false;
    }
    auto matchWord = [&](const char* word) -> bool {
        const size_t len = std::char_traits<char>::length(word);
        if (i + len > n || line.compare(i, len, word) != 0) {
            return false;
        }
        if (i + len < n && isIdentChar(line[i + len])) {
            return false;
        }
        i += len;
        while (i < n && std::isspace(static_cast<unsigned char>(line[i])) != 0) {
            ++i;
        }
        return true;
    };

    if (!matchWord("module")) {
        return false;
    }
    // Optional lifetime qualifier (`module automatic tb_foo;`).
    matchWord("automatic") || matchWord("static");

    if (i + targetName.size() > n || line.compare(i, targetName.size(), targetName) != 0) {
        return false;
    }
    const size_t after = i + targetName.size();
    return after == n || !isIdentChar(line[after]);
}

// Scans a single HDL file for any of `candidates` (first matching candidate
// wins by priority, or earliest line if the same candidate).
struct DeclHit {
    int         priority = -1;
    std::string name;
    int         line = 0;
};

DeclHit findModuleDeclInFile(const std::string& filePath,
                             const std::vector<std::string>& candidates)
{
    std::ifstream in(filePath);
    if (!in.is_open()) {
        return {};
    }
    DeclHit best;
    std::string line;
    int lineNum = 0;
    while (std::getline(in, line)) {
        ++lineNum;
        for (size_t idx = 0; idx < candidates.size(); ++idx) {
            if (best.priority >= 0 && static_cast<int>(idx) >= best.priority) {
                break;
            }
            if (lineDeclaresModule(line, candidates[idx])) {
                best.priority = static_cast<int>(idx);
                best.name = candidates[idx];
                best.line = lineNum;
                if (idx == 0) {
                    return best;
                }
                break;
            }
        }
    }
    return best;
}

std::string normalizePath(const fs::path& p)
{
    std::error_code ec;
    const fs::path abs = fs::weakly_canonical(p, ec);
    return (ec ? p.lexically_normal() : abs).string();
}

// Collects candidate testbench files under `dirs`, deterministically sorted,
// bounded to `maxDepth` subdirectories to stay fast on large workspaces.
std::vector<std::string> collectFilesInDirs(const std::vector<std::string>& dirs,
                                            int maxDepth = 3)
{
    std::set<std::string> uniqueFiles;
    std::set<std::string> visitedDirs;

    for (const std::string& rawDir : dirs) {
        if (rawDir.empty()) {
            continue;
        }
        std::error_code ec;
        const fs::path root(rawDir);
        if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
            continue;
        }
        const std::string normRoot = normalizePath(root);
        if (!visitedDirs.insert(normRoot).second) {
            continue;
        }

        fs::recursive_directory_iterator it(
            root, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            const fs::path entryPath = it->path();
            if (it->is_directory(ec)) {
                const std::string dirName = entryPath.filename().string();
                if (isSkippedDirName(dirName) || it.depth() >= maxDepth) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const std::string ext = toLowerAscii(entryPath.extension().string());
            if (isTestbenchFileExtension(ext)) {
                uniqueFiles.insert(normalizePath(entryPath));
            }
        }
    }

    return std::vector<std::string>(uniqueFiles.begin(), uniqueFiles.end());
}

int extensionRank(const std::string& extLower)
{
    if (extLower == ".sv")  return 0;
    if (extLower == ".v")   return 1;
    if (extLower == ".cpp") return 2;
    if (extLower == ".cc")  return 3;
    if (extLower == ".py")  return 4;
    return 99;
}

bool isSyntheticProcessBlock(const std::string& moduleName)
{
    return moduleName.empty() || moduleName == "always_comb" ||
           moduleName == "always_ff" || moduleName == "always_latch" ||
           moduleName == "always";
}

} // namespace

std::vector<std::string> deriveSearchDirsFromSource(const std::string& sourceFilePath)
{
    std::vector<std::string> dirs;
    if (sourceFilePath.empty()) {
        return dirs;
    }
    std::error_code ec;
    const fs::path dir = fs::absolute(sourceFilePath, ec).parent_path();
    if (ec || !fs::is_directory(dir, ec)) {
        return dirs;
    }
    dirs.push_back(normalizePath(dir));

    // Walk up past common RTL source folders (e.g. `.../units/`, `.../rtl/`)
    // so sibling `tb/`, `test/`, `sim/`, or `verif/` directories are discovered.
    auto isRtlSubdir = [](const std::string& name) {
        const std::string lower = toLowerAscii(name);
        return lower == "rtl" || lower == "src" || lower == "hdl" ||
               lower == "units" || lower == "submodules" || lower == "blocks";
    };

    fs::path cur = dir;
    for (int up = 0; up < 2; ++up) {
        const std::string folderName = cur.filename().string();
        if (!isRtlSubdir(folderName)) {
            break;
        }
        const fs::path parent = cur.parent_path();
        if (parent.empty() || parent == cur) {
            break;
        }
        dirs.push_back(normalizePath(parent));
        cur = parent;
    }
    return dirs;
}

TestbenchMatch findTestbenchForModule(const std::string& moduleName,
                                      const std::vector<std::string>& rtlFiles,
                                      const std::vector<std::string>& extraSearchDirs)
{
    if (isSyntheticProcessBlock(moduleName)) {
        return {};
    }

    const std::vector<std::string> candidates = candidateNamesFor(moduleName);
    std::vector<std::string> candidatesLower;
    candidatesLower.reserve(candidates.size());
    for (const std::string& c : candidates) {
        candidatesLower.push_back(toLowerAscii(c));
    }

    // Build deduplicated, sorted lists: `rtlFiles` first (tier 0), then
    // files discovered under `extraSearchDirs` (tier 1).
    std::set<std::string> seen;
    std::vector<std::string> tier0;
    for (const std::string& file : rtlFiles) {
        if (file.empty()) {
            continue;
        }
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) {
            continue;
        }
        const std::string norm = normalizePath(file);
        if (seen.insert(norm).second) {
            tier0.push_back(norm);
        }
    }
    std::sort(tier0.begin(), tier0.end());

    // Helper: search a list of files for a `module <tb>` declaration.
    auto searchDeclarations = [&](const std::vector<std::string>& files) -> TestbenchMatch {
        TestbenchMatch best;
        int bestPriority = -1;
        for (const std::string& file : files) {
            const std::string ext = toLowerAscii(fs::path(file).extension().string());
            if (!isHdlExtension(ext)) {
                continue;
            }
            const DeclHit hit = findModuleDeclInFile(file, candidates);
            if (hit.priority >= 0 && (bestPriority < 0 || hit.priority < bestPriority)) {
                bestPriority = hit.priority;
                best.moduleName = moduleName;
                best.testbenchName = hit.name;
                best.location = {file, hit.line};
                if (bestPriority == 0) {
                    return best;
                }
            }
        }
        return best;
    };

    // 1. Prefer `module <tb>` declarations in known RTL sources, then in extra dirs.
    if (TestbenchMatch match = searchDeclarations(tier0); match.isValid()) {
        return match;
    }
    // Walk the project only when the known sources have no declaration.
    std::vector<std::string> tier1;
    for (const std::string& file : collectFilesInDirs(extraSearchDirs)) {
        if (seen.insert(file).second) {
            tier1.push_back(file);
        }
    }
    if (TestbenchMatch match = searchDeclarations(tier1); match.isValid()) {
        return match;
    }

    // 2. Fallback: filename stem matches (e.g. tb_alu.cpp, test_alu.py, or SV
    //    files whose module name differs slightly from the filename).
    auto searchFilenames = [&](const std::vector<std::string>& files) -> TestbenchMatch {
        TestbenchMatch best;
        int bestCandRank = -1;
        int bestExtRank = 999;
        for (const std::string& file : files) {
            const fs::path p(file);
            const std::string ext = toLowerAscii(p.extension().string());
            if (!isTestbenchFileExtension(ext)) {
                continue;
            }
            const std::string stemLower = toLowerAscii(p.stem().string());
            for (size_t idx = 0; idx < candidatesLower.size(); ++idx) {
                if (stemLower == candidatesLower[idx]) {
                    const int candRank = static_cast<int>(idx);
                    const int extRank = extensionRank(ext);
                    if (bestCandRank < 0 || candRank < bestCandRank ||
                        (candRank == bestCandRank && extRank < bestExtRank)) {
                        bestCandRank = candRank;
                        bestExtRank = extRank;
                        best.moduleName = moduleName;
                        best.testbenchName = p.filename().string();
                        best.location = {file, 1};
                    }
                    break;
                }
            }
        }
        return best;
    };

    if (TestbenchMatch match = searchFilenames(tier0); match.isValid()) {
        return match;
    }
    return searchFilenames(tier1);
}

std::vector<TestbenchMatch> findTestbenchesForDiagram(
    const Diagram& diagram,
    const std::vector<std::string>& rtlFiles,
    const std::vector<std::string>& extraSearchDirs)
{
    std::vector<TestbenchMatch> matches;

    // Collect shared search dirs (caller-supplied + dirs derived from any
    // linked block source, so e.g. a diagram saved elsewhere still finds the
    // top-level testbench next to the RTL).
    std::set<std::string> sharedDirSet;
    std::vector<std::string> sharedDirs;
    auto addDir = [&](const std::string& d) {
        if (!d.empty() && sharedDirSet.insert(d).second) {
            sharedDirs.push_back(d);
        }
    };
    for (const std::string& d : extraSearchDirs) {
        addDir(d);
    }
    for (const DiagramBlock& block : diagram.blocks) {
        if (block.source.isValid()) {
            for (const std::string& d : deriveSearchDirsFromSource(block.source.file)) {
                addDir(d);
            }
        }
    }

    // 1. Top-level module testbench first.
    if (!diagram.topModule.empty()) {
        TestbenchMatch topMatch =
            findTestbenchForModule(diagram.topModule, rtlFiles, sharedDirs);
        if (topMatch.isValid()) {
            topMatch.isTopLevel = true;
            matches.push_back(std::move(topMatch));
        }
    }

    // 2. Internal module blocks, deduplicated and sorted by moduleName for
    //    deterministic ordering.
    std::map<std::string, std::vector<std::string>> moduleDirs;
    for (const DiagramBlock& block : diagram.blocks) {
        if (block.kind != BlockKind::Module || isSyntheticProcessBlock(block.moduleName) ||
            block.moduleName == diagram.topModule) {
            continue;
        }
        auto& dirs = moduleDirs[block.moduleName];
        if (block.source.isValid()) {
            for (const std::string& d : deriveSearchDirsFromSource(block.source.file)) {
                dirs.push_back(d);
            }
        }
    }

    for (const auto& [modName, modSpecificDirs] : moduleDirs) {
        std::vector<std::string> searchDirs = modSpecificDirs;
        for (const std::string& d : sharedDirs) {
            searchDirs.push_back(d);
        }
        TestbenchMatch match = findTestbenchForModule(modName, rtlFiles, searchDirs);
        if (match.isValid()) {
            match.isTopLevel = false;
            matches.push_back(std::move(match));
        }
    }

    return matches;
}

} // namespace circus
