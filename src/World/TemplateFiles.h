// Loading the object templates of the mod ("Loading Templates..").
#pragma once

#include <string>
#include <vector>

namespace dice::hfe {
class Console;
namespace io {
class FileManager;
}
} // namespace dice::hfe

namespace dice::hfe::world {

// The script files that define templates below `directory` ("Objects/"),
// in the order the game runs them: every file whose name contains ".con"
// (and ".ai" when AI is on), sorted by lower-case path (the archives'
// slashes kept: the original's "\common\"-first rename needs backslashes,
// which only a loose directory's listing gives).
std::vector<std::string> templateScripts(const io::FileManager& files, const std::string& directory, bool withAi);

// Runs them all (FUN_004d5440). Returns the number of scripts run.
size_t loadObjectTemplates(Console& console, const io::FileManager& files, const std::string& directory, bool withAi);

class ObjectTemplateManager;

// The LightSource "sunlight" each level load makes before its Objects/
// pass (0x004d3450 -> game slot 0x2f8, 0x004cbd30; found when it is there
// already). With GameLogicInit.con's two FreeCamera templates (run at
// start-up, 0x004cbea0) it takes the network-shared ids 0-2, so the
// Objects/ templates start at 3, as a retail server numbers them.
void createSunlight(ObjectTemplateManager& templates);

} // namespace dice::hfe::world
