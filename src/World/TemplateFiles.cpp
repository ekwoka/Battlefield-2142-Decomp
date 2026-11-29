#include "TemplateFiles.h"

#include "Console/Console.h"
#include "IO/File/FileManager.h"
#include "ObjectTemplateManager.h"

#include <algorithm>
#include <cctype>
#include <map>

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

} // namespace dice::hfe::world
