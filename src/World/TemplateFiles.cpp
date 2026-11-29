#include "TemplateFiles.h"

#include "Console/Console.h"
#include "IO/File/FileManager.h"
#include "Object.h"
#include "ObjectTemplateManager.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>

namespace dice::hfe::world {

namespace {

void replaceAll(std::string& text, const std::string& from, const std::string& to)
{
	for (size_t pos = text.find(from); pos != std::string::npos; pos = text.find(from, pos + to.size())) {
		text.replace(pos, from.size(), to);
	}
}

} // namespace

std::vector<std::string> templateScripts(const io::FileManager& files, const std::string& directory, bool withAi)
{
	// The original keeps the paths in a std::set (0x004d5440) keyed by the
	// lower-cased path with "\common\" renamed to "\aaaaaaaaaaaaaaa\".
	std::map<std::string, std::string> ordered; // sort key -> path
	for (const std::string& path : files.listFilesRecursive(directory)) {
		if (path.find(".con") == std::string::npos && !(withAi && path.find(".ai") != std::string::npos)) {
			continue;
		}
		// The key is lower-cased first (0x0065b340 -> 0x0065b190: tolower,
		// and the Swedish capitals to their small letters; our file manager's
		// listing is lower-case already).
		std::string key = path;
		for (char& c : key) {
			const unsigned char u = static_cast<unsigned char>(c);
			c = u == 0xc5 ? static_cast<char>(0xe5) : u == 0xc4 ? static_cast<char>(0xe4) : u == 0xd6 ? static_cast<char>(0xf6)
				: u == 0xdc ? static_cast<char>(0xfc) : u == 0xc9 ? static_cast<char>(0xe9)
				: u < 0x80 ? static_cast<char>(std::tolower(u)) : c;
		}
		// The rename finds "\common\" only in a path the listing gives with
		// backslashes on both sides; an archive's paths keep the zip's
		// slashes (inferred from the captures, not traced in the file
		// manager's listing, slot 0x34), so Objects/vehicles/common sorts as
		// "common", between bp1 and eu_apc: a retail server's as_heavy_mech
		// is 4452 (T1, ghost 925 at the Streets mech spawner), 42 (the 42
		// templates of vehicles/common) under the id it took with the rename.
		replaceAll(key, "\\common\\", "\\aaaaaaaaaaaaaaa\\");
		ordered.emplace(key, path);
	}
	std::vector<std::string> scripts;
	scripts.reserve(ordered.size());
	std::string prefix = directory;
	if (!prefix.empty() && prefix.back() != '/') {
		prefix.push_back('/');
	}
	for (const auto& [key, path] : ordered) {
		scripts.push_back(prefix + path);
	}
	return scripts;
}

size_t loadObjectTemplates(Console& console, const io::FileManager& files, const std::string& directory, bool withAi)
{
	const std::vector<std::string> scripts = templateScripts(files, directory, withAi);
	std::string output;
	for (const std::string& script : scripts) {
		console.run(script, {}, output);
	}
	return scripts.size();
}

void createSunlight(ObjectTemplateManager& templates) { templates.create("LightSource", "sunlight"); }

namespace {

std::string settingOf(const ObjectTemplate& t, const char* key)
{
	const auto it = t.settings().find(key);
	return it == t.settings().end() ? std::string() : it->second;
}

std::string lowered(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

} // namespace

int physicsTypeOf(const ObjectTemplate& t)
{
	const std::string type = lowered(settingOf(t, "physicsType"));
	if (!type.empty()) {
		static const char* const kNames[] = {"none", "point", "rotationalpoint", "mesh", "mechlegs"};
		for (int i = 0; i < 5; ++i) {
			if (type == kNames[i]) {
				return i;
			}
		}
		return std::atoi(type.c_str());
	}
	if (std::atoi(settingOf(t, "hasResponsePhysics").c_str()) != 0) {
		return 3;
	}
	if (std::atoi(settingOf(t, "hasRotationalPointPhysics").c_str()) != 0) {
		return 2;
	}
	if (std::atoi(settingOf(t, "hasPointPhysics").c_str()) != 0) {
		return 1;
	}
	return 0;
}

bool hasMovingPhysicsNode(const ObjectTemplate& t)
{
	const std::string typeName = lowered(t.typeName());
	const auto flag = [&t](const char* key, bool fallback) {
		const std::string v = settingOf(t, key);
		return v.empty() ? fallback : std::atoi(v.c_str()) != 0;
	};
	const bool mobilePhysics = flag("hasMobilePhysics", typeName == "engine" || typeName == "dynamicbundle"); // +0xf1 bit 2
	const bool collisionPhysics = flag("hasCollisionPhysics", typeName == "dynamicbundle"); // +0xf1 bit 4
	const int physicsType = physicsTypeOf(t);
	return collisionPhysics && mobilePhysics && physicsType >= 1 && physicsType <= 3;
}

namespace {

constexpr uint32_t kDestroyableObject = 0xc4d0;
constexpr uint32_t kDestroyableWindowsBundle = 0xc4dc;

// 0x004d2250's test: a DestroyableObject, a DestroyableWindowsBundle, or a
// moving physics node.
bool dynamicTemplate(const ObjectTemplate& t)
{
	return t.classId() == kDestroyableObject || t.classId() == kDestroyableWindowsBundle || hasMovingPhysicsNode(t);
}

} // namespace

std::vector<uint32_t> dynamicLevelObjects(const ObjectManager& objects)
{
	std::vector<uint32_t> ids;
	for (const auto& object : objects.objects()) {
		if (object->objectTemplate() && dynamicTemplate(*object->objectTemplate())) {
			ids.push_back(object->id());
		}
	}
	return ids;
}

size_t createDynamicObjectSpawners(ObjectTemplateManager& templates, const ObjectManager& objects)
{
	constexpr uint32_t kObjectSpawner = 0x94a1;
	ObjectTemplate* const active = templates.active();
	std::set<uint32_t> done; // by template id (the map 0x004d0bd0 fills)
	size_t made = 0;
	// The object manager's objects (slot 0xb4) in id order; those being
	// removed (slot 0x38, +0x155) are not in ours. Only roots (+0x17 bit 0):
	// the level's objects are.
	for (const auto& object : objects.objects()) {
		const ObjectTemplate* t = object->objectTemplate();
		if (!t || done.count(t->id())) {
			continue;
		}
		if (!dynamicTemplate(*t)) {
			continue;
		}
		done.insert(t->id());
		// Class manager slot 0x60 (0x94a1, name + "_dynamic_objectSpawner"),
		// then the spawner's settings (its interface at +0x23c): the
		// template, distance 10 (slot 0x48), min / max spawn delay 0 (0x28,
		// 0x30), maxNrOfObjectSpawned 1 (0x70), nrOfObjectToSpawn 1 (0x60).
		// A DestroyableObject's respawnDelay (+0x29c, 0 in every shipped
		// template) is the delay (slot 0x20) and its +0x2a0 (1, no script
		// property) the number to spawn.
		// A later level load finds the one it made (as "sunlight").
		const std::string name = t->name() + "_dynamic_objectSpawner";
		if (templates.find(name)) {
			continue;
		}
		ObjectTemplate* spawner = templates.create(kObjectSpawner, name);
		if (!spawner) {
			continue;
		}
		++made;
		auto& s = spawner->settings();
		s["objectTemplate.team0"] = t->name();
		s["distance"] = "10";
		s["minSpawnDelay"] = "0";
		s["maxSpawnDelay"] = "0";
		s["maxNrOfObjectSpawned"] = "1";
		s["nrOfObjectToSpawn"] = "1";
		if (t->classId() == kDestroyableObject) {
			if (const std::string delay = settingOf(*t, "respawnDelay"); !delay.empty()) {
				s["minSpawnDelay"] = delay;
				s["maxSpawnDelay"] = delay;
			}
		}
	}
	templates.setActive(active);
	return made;
}

} // namespace dice::hfe::world
