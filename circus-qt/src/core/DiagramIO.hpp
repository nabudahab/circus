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

} // namespace circus
