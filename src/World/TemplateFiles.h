// Loading the object templates of the mod ("Loading Templates..").
#pragma once

#include <cstdint>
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

class ObjectManager;
class ObjectTemplate;

// ObjectTemplate.physicsType (template +0xf4; 0x006bf540 / 0x006bf5d0
// take None 0, Point 1, RotationalPoint 2, Mesh 3, MechLegs 4 or a digit;
// 0 by default, 0x005f7d90). hasPointPhysics, hasRotationalPointPhysics and
// hasResponsePhysics set it too (0x005f6e20: 1, 2, 3).
int physicsTypeOf(const ObjectTemplate& t);

// Whether an object of the template gets a physics node that moves (object
// +0x50, template slot 29 0x005f6ba0; the node's slot 0x164): collision and
// mobile physics (Engine's constructor 0x006291d0 sets the latter,
// DynamicBundle's 0x0060fea0 both) and a physicsType of Point,
// RotationalPoint or Mesh.
bool hasMovingPhysicsNode(const ObjectTemplate& t);

// 0x004d2250, which the level load (0x004d3450) runs after the level's
// StaticObjects.con and before its GamePlayObjects.con, on every machine:
// each root object made so far whose template is a DestroyableObject
// (0xc4d0) or DestroyableWindowsBundle (0xc4dc), or which has a moving
// physics node, gets an ObjectSpawner (0x94a1) "<template>_dynamic_objectSpawner"
// (the suffix at 0x0092a228), one per template in the order the objects
// were made. The spawners take network-shared ids: Fall_of_Berlin's and
// Cerbere_Landing's barrel_big_dest_c and crate01_dest_c put their
// control points two ids up (T1, T4); Suez_Canal places neither. Returns
// the number of spawner templates made.
size_t createDynamicObjectSpawners(ObjectTemplateManager& templates, const ObjectManager& objects);

// The objects 0x004d2250 takes out of the level on every machine (each
// one's slot 0x30 with 1, after its spawner's template is made): the same
// roots createDynamicObjectSpawners makes spawners for, every one of them
// (not one a template). A server's spawners make them again, its ghosts
// (T4: 17 barrel_big_dest_c, 19 crate01_dest_c); a client keeps none of
// its own beside them.
std::vector<uint32_t> dynamicLevelObjects(const ObjectManager& objects);

} // namespace dice::hfe::world
