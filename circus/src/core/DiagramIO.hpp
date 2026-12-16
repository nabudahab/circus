#pragma once

// =============================================================================
// DiagramIO.hpp - Save/load `.circus.json` diagrams & auto-layout helper
// =============================================================================

#include "core/Types.hpp"
#include <string>

namespace circus {

// Saves a Diagram to disk as clean, human-readable JSON.
// Returns true on success; populates `errorOut` on failure.
bool saveDiagramToFile(const Diagram& diagram,
                       const std::string& filePath,
                       std::string* errorOut = nullptr);

// Loads a Diagram from a `.circus.json` file on disk.
// Returns true on success; populates `errorOut` on failure.
bool loadDiagramFromFile(const std::string& filePath,
                         Diagram& diagramOut,
                         std::string* errorOut = nullptr);

// Assigns clean left-to-right coordinates to every block in `diagram`
// (InputPins on the left, Modules layered by dataflow in the middle,
// OutputPins on the right). Used when importing a diagram from existing RTL.
void autoLayoutDiagram(Diagram& diagram);

// Resolves an existing subdiagram `.circus.json` file for a submodule `block`.
// `parentDiagramPath` may be either the parent `.circus.json` file path or the
// directory containing it. Resolution order:
//   1. Explicit `block.childDiagram` (resolved relative to the parent folder).
//   2. Sibling `<block.moduleName>.circus.json` in the parent folder.
//   3. Sibling `<block.instanceName>.circus.json` in the parent folder.
// Never resolves to `parentDiagramPath` itself. Returns an empty string if no
// existing file is found or if `block` is not a submodule.
std::string resolveChildDiagramPath(const DiagramBlock& block,
                                    const std::string& parentDiagramPath);

} // namespace circus
