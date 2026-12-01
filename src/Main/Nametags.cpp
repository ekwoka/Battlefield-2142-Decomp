#include "Nametags.h"

#include "HudWorld.h"

#include "Console/Console.h"
#include "Console/ConsoleBinding.h"
#include "Game/Bots.h"
#include "Game/GameWorld.h"
#include "Geometry/MeshFile.h"
#include "IO/File/FileManager.h"
#include "Render/Culling.h"
#include "Render/DistanceFade.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>

namespace dice::hfe::nametags {

float meshRenderRadius(const geom::MeshFile& mesh)
{
	const size_t shown = mesh.geometries.size() > 1 ? 1 : 0;
	if (shown >= mesh.geometries.size() || mesh.geometries[shown].lods.empty()) {
		return 0;
	}
	const geom::Bounds& box = mesh.geometries[shown].lods[0].bounds;
	float d2 = 0;
	for (size_t i = 0; i < 3; ++i) {
		d2 += (box.max[i] - box.min[i]) * (box.max[i] - box.min[i]);
	}
	return 0.5f * std::sqrt(d2);
}

MeshLods meshLods(const geom::MeshFile& mesh, const std::vector<std::vector<float>>& setDistances, float scale)
{
	MeshLods lods;
	lods.scale = scale;
	const size_t shown = mesh.geometries.size() > 1 ? 1 : 0;
	if (shown >= mesh.geometries.size()) {
		return lods;
	}
	for (const auto& lod : mesh.geometries[shown].lods) {
		float d2 = 0;
		for (size_t i = 0; i < 3; ++i) {
			d2 += (lod.bounds.max[i] - lod.bounds.min[i]) * (lod.bounds.max[i] - lod.bounds.min[i]);
		}
		lods.radii.push_back(0.5f * std::sqrt(d2));
	}
	const std::vector<float> set = shown < setDistances.size() ? setDistances[shown] : std::vector<float> {};
	lods.switchDistances = render::lodSwitchDistances(set, static_cast<int>(lods.radii.size()));
	return lods;
}

float lodRenderRadius(const MeshLods& lods, float cameraDistance, float zoom)
{
	if (lods.radii.empty()) {
		return 0;
	}
	const int count = static_cast<int>(lods.radii.size());
	const float distance = render::lodDistance(cameraDistance, zoom, lods.radii[0]);
	const int lod = std::clamp(render::lodForDistance(distance, lods.switchDistances, count, lods.scale), 0, count - 1);
	return lods.radii[static_cast<size_t>(lod)];
}

namespace {

// The bar (0x1016c1e0, ICArmorBar: bar_base under bar_filler, the fill
// from texel 1 to 45 of 64, HealthBarTrans 6 px right of and 8 up from the
// tag's point).
void barQuads(float x, float y, float fraction, float alpha, std::vector<hud::HudQuad>& out)
{
	hud::HudQuad base;
	base.texture = "Menu/Nametag/bar_base.dds";
	base.x0 = std::round(x + 6 - 32);
	base.y0 = std::round(y - 8 - 9);
	base.x1 = base.x0 + 64;
	base.y1 = base.y0 + 8;
	base.u0 = base.v0 = 0;
	base.u1 = base.v1 = 1;
	base.color[0] = base.color[1] = base.color[2] = 1;
	base.color[3] = alpha;
	hud::HudQuad fill = base;
	fill.texture = "Menu/Nametag/bar_filler.dds";
	const float end = (1 + (45 - 1) * fraction) / 64;
	fill.x1 = fill.x0 + 64 * end;
	fill.u1 = end;
	out.push_back(base);
	out.push_back(fill);
}

float clamp01(float v)
{
	return std::clamp(v, 0.0f, 1.0f);
}

const std::string* setting(const world::ObjectTemplate* t, const char* name)
{
	if (!t) {
		return nullptr;
	}
	const auto it = t->settings().find(name);
	return it == t->settings().end() ? nullptr : &it->second;
}

float number(const world::ObjectTemplate* t, const char* name, float fallback)
{
	const std::string* value = setting(t, name);
	return value ? static_cast<float>(std::atof(value->c_str())) : fallback;
}

// An object's armour as a share of its maxHitPoints (LocalHudWorld's
// objectHealth), -1 without armour.
float objectShare(const game::GameWorld& world, const world::Object& owned)
{
	const float hp = world.hitPoints(owned.id());
	const world::ObjectTemplate* t = owned.objectTemplate();
	const float most = number(t, "armor.maxHitPoints", number(t, "armor.hitPoints", 0));
	return hp >= 0 && most > 0 ? hp / most : -1;
}

// ColorArray (Shaders/Nametag) for the player and object tags: the
// NametagManager's constructor (0x100f24c0) fills the table at 0x102112f8
// that tag types 0 and 3 point at: white, red, blue, green, yellow.
const float kColours[5][4] = {
	{1, 1, 1, 1},
	{0.87f, 0.094f, 0.094f, 1},
	{0.254f, 0.552f, 0.89f, 1},
	{74 / 255.0f, 227 / 255.0f, 37 / 255.0f, 1},
	{1, 1, 0, 1},
};

struct Vec {
	float x = 0, y = 0, z = 0;
};
Vec operator-(const Vec& a, const Vec& b)
{
	return {a.x - b.x, a.y - b.y, a.z - b.z};
}
float dot(const Vec& a, const Vec& b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec forwardOf(const Nametags::View& view)
{
	return {std::sin(view.yaw) * std::cos(view.pitch), std::sin(view.pitch), std::cos(view.yaw) * std::cos(view.pitch)};
}

} // namespace

void Fade::in(float seconds, float delay, float time)
{
	if (alpha <= 0.01f && timer < delay) {
		timer += seconds;
		return;
	}
	alpha = std::min(1.0f, alpha + (time > 0 ? seconds / time : 1.0f));
}

void Fade::out(float seconds, float time)
{
	alpha = std::max(0.0f, alpha - (time > 0 ? seconds / time : 1.0f));
	timer = 0;
}

// 0x100f0e60 (the local player alive; the spectator's branch is left out).
float playerTagAlpha(const Settings& s, const PlayerTagInput& in, Fade& fade, float seconds)
{
	if (in.sameVehicle || (!in.friendly && in.manDown)) {
		fade.out(seconds, s.deathFadeOutTime);
		return 0;
	}
	if (!in.alive) {
		fade.out(seconds, s.deathFadeOutTime);
		return fade.alpha;
	}
	if (in.manDown) {
		fade.out(seconds, in.localMedic ? s.manDownFadeOutTime : s.deathFadeOutTime);
		return fade.alpha;
	}
	const float d = in.distance;
	if (in.friendly) {
		if (in.aimedAt) {
			const float most = s.aimedFriendlyDistance;
			fade.in(seconds, 0, 0.7f);
			return fade.alpha * clamp01(1 - (d - most * 2 / 3) / (most / 3));
		}
		fade.out(seconds, 1.5f);
		if (d < s.maxFriendlyDistance) {
			// Full to 80 m, gone at 120 (maxFriendlyDistance - 40 .. it).
			fade.alpha = std::max(fade.alpha, clamp01(1 - (d - (s.maxFriendlyDistance - 40)) / 40));
		}
		return fade.alpha;
	}
	// An enemy: only while aimed at, faded in over its distance's share of
	// the cull range.
	const float most = s.playerCullFar;
	if (d < most && in.aimedAt) {
		fade.in(seconds, d / most, d / most);
	} else {
		fade.out(seconds, 1.0f);
	}
	// The distance over 0.95, the cull range's last third and the fog
	// (0x100f09b0) cap the alpha.
	const float far = d * 1.0526316f;
	return std::min(fade.alpha, tagFog(s.fog, far) * clamp01(1 - (far - most * 2 / 3) / (most / 3)));
}

int networkMarker(const Settings& s, const NetworkMarkerInput& in, float& alpha)
{
	alpha = 0;
	if (!in.alive || in.selected || !in.onScreen || in.clamped || !(in.revealed || in.aimedAt || in.sameSquad)
		|| (!in.revealed && in.tagAlpha <= 0.01f)) {
		return -1;
	}
	const float near = in.fadeRange > 0 ? in.fadeRange * 0.33f : s.playerCullNear; // 0x10169e88
	const float span = (in.fadeRange > 0 ? in.fadeRange : s.playerCullFar) - near;
	alpha = 1 - clamp01(span > 0 ? (in.distance - near) / span : 0);
	if (alpha <= 0) {
		return -1;
	}
	return in.friendly ? 0xa0 : 0xa3; // 0x10169cdf: localTeam != tagTeam ? 0xa3 : 0xa0
}

Colour markerSecondColour(Colour own, int callIcon, bool flash)
{
	if (callIcon >= 0) {
		return Neutral;
	}
	if (flash) {
		return own == Highlight ? Neutral : Highlight; // 0x100f1abe
	}
	return own;
}

int networkSquadIcon(bool showKit, bool showVehicle, bool aboard, int kitType, int vehicleIcon)
{
	if (!aboard) {
		return showKit && kitType >= 0 ? 0x50 + kitType : -1; // ICObject + KitType (0x101694f2)
	}
	return showVehicle ? vehicleIcon : -1;
}

float tagFog(const std::array<float, 4>& f, float distance)
{
	const float start = f[0], end = f[1];
	if (end <= start) {
		return 1;
	}
	const float r0 = 1 / (end - start), r1 = -f[2] * r0, r2 = -start * r0, r3 = end * r0;
	const float far = distance * r0 + r2;
	return clamp01(std::max(r3, distance * r1 + r3) - far * far * far);
}

Colour playerTagColour(const PlayerTagInput& in)
{
	if (!in.friendly) {
		return Enemy;
	}
	return in.sameSquad ? Squad : Team;
}

int shownDistance(int shown, float distance)
{
	// Truncated (0x100f0be0 / 0x100ef120 set the FPU to chop before fistp).
	const int whole = static_cast<int>(distance);
	const int step = whole < 25 ? 0 : whole < 250 ? 2 : whole < 400 ? 5 : 9;
	if (shown < 0 || std::abs(whole - shown) > step) {
		return whole;
	}
	return shown;
}

// RendDX9's .font reader (0x10180dd0) takes the same header lines (Texture,
// TextureWidth, TextureHeight, BetweenWidth, SpaceWidth, Height, AlphaTest,
// AlphaBlend) and then a cell a line ("%c %f %f %f").
bool TagFont::parse(const std::string& text)
{
	std::istringstream in(text);
	std::string line;
	bool glyphs = false;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (!glyphs) {
			const size_t eq = line.find('=');
			if (line.rfind("---", 0) == 0) {
				glyphs = true;
				continue;
			}
			if (eq == std::string::npos) {
				continue;
			}
			std::string key = line.substr(0, eq);
			key.erase(key.find_last_not_of(' ') + 1);
			std::string value = line.substr(eq + 1);
			value.erase(0, value.find_first_not_of(' '));
			if (key == "Texture") {
				texture = value + ".dds";
			} else if (key == "TextureWidth") {
				textureWidth = std::atoi(value.c_str());
			} else if (key == "TextureHeight") {
				textureHeight = std::atoi(value.c_str());
			} else if (key == "Height") {
				height = std::atoi(value.c_str());
			} else if (key == "BetweenWidth") {
				between = std::atoi(value.c_str());
			}
			continue;
		}
		if (line.size() < 3) {
			continue;
		}
		const unsigned char c = static_cast<unsigned char>(line[0]);
		Cell cell;
		if (std::sscanf(line.c_str() + 2, "%d %d %d", &cell.x0, &cell.y, &cell.x1) == 3) {
			cells[c] = cell;
			present[c] = true;
		}
	}
	return glyphs && !texture.empty();
}

float TagFont::width(const std::string& text) const
{
	float w = 0;
	for (unsigned char c : text) {
		if (present[c]) {
			w += static_cast<float>(cells[c].x1 - cells[c].x0 + 1 + between);
		}
	}
	return w;
}

void TagFont::write(const std::string& text, float x, float y, const float colour[4], std::vector<hud::HudQuad>& out) const
{
	for (unsigned char c : text) {
		if (!present[c]) {
			continue;
		}
		const Cell& cell = cells[c];
		const float w = static_cast<float>(cell.x1 - cell.x0 + 1);
		if (c == ' ') {
			x += w + static_cast<float>(between); // its cell is only room
			continue;
		}
		hud::HudQuad q;
		q.texture = texture;
		q.x0 = x;
		q.y0 = y;
		q.x1 = x + w;
		q.y1 = y + static_cast<float>(height);
		q.u0 = static_cast<float>(cell.x0) / static_cast<float>(textureWidth);
		q.u1 = static_cast<float>(cell.x1 + 1) / static_cast<float>(textureWidth);
		q.v0 = static_cast<float>(cell.y) / static_cast<float>(textureHeight);
		q.v1 = static_cast<float>(cell.y + height) / static_cast<float>(textureHeight);
		std::copy(colour, colour + 4, q.color);
		// The font texture is opaque DXT1 (white strokes on black, no alpha), so plain source-alpha blending
		// draws every cell as a black box; source alpha with ONE lets the black add nothing (Meme 7/2, as the vehicle HUDs).
		q.blend[0] = 7;
		q.blend[1] = 2;
		out.push_back(q);
		x += w + static_cast<float>(between);
	}
}

int orderIconId(bool fromCommander, int kind)
{
	// 0x100f4620: 0x39 + the kind for the squad leader's, 0x3f + it for
	// the commander's; the kinds are the map's (4..7: frames 0..3 of the
	// six). A comm-rose order (0..3) is taken as its map kind.
	const int mapKind = kind < 4 ? kind + 4 : kind;
	return (fromCommander ? 0x3f : 0x39) + mapKind;
}

int requestIconId(int kind, bool selected)
{
	// 0x100f44d0: +0x60 the icon, +0x58 the selected one.
	switch (kind) {
	case 1: return selected ? 0x7d : 0x79;
	case 2: return selected ? 0x7f : 0x7b;
	case 3: return selected ? 0x80 : 0x7c;
	default: return selected ? 0x7e : 0x7a;
	}
}

int vehicleIconId(int type, int category, bool usePlayerIcon)
{
	switch (type) {
	case 0: case 1: return 0x5f;
	case 4: case 0x10: case 0x12: case 0x13: return 0x5d;
	case 5: return 0x5c;
	case 6: case 7: case 8: case 0x11: return 0x61;
	case 9: return 0x64;
	case 10: return 0x65;
	case 0xb: case 0xc: case 0xd: case 0xe: case 0x16: return 0x60;
	case 0xf: case 0x19: case 0x1a: return 0x5a;
	case 0x14: return 0x66;
	case 0x15: return 0x5e;
	case 0x17: return 0x62;
	case 0x18: return 0x63;
	default: break;
	}
	if (usePlayerIcon) {
		return 0x5a;
	}
	switch (category) {
	case 0: return 0x5b;
	case 1: return 0x60;
	case 2: return 0x61;
	case 3: return 0x62;
	default: return 0x5a;
	}
}

// The VehicleType argument's reader (0x004dc66d): "VTHeavyTank" or
// "HeavyTank" (case aside), or the number.
int vehicleTypeOf(const std::string& name)
{
	static const char* const kNames[] = {"VTHeavyTank", "VTLightTank", "VTArtillery", "VTOrbitalStrike", "VTApc",
		"VTScoutCar", "VTFighter", "VTDiveBomber", "VTBomber", "VTAAGun", "VTStationaryMG", "VTDestroyer",
		"VTBattleship", "VTCarrier", "VTSubmarine", "VTLcvp", "VTNoVehicleType", "VTLevelBomber", "VTArmoredCar",
		"VTTankHunter", "VTATGun", "VTAA", "VTBoat", "VTHelicopterAttack", "VTHelicopterTransport", "VTSniper",
		"VTInfantry"};
	for (int i = 0; i < 0x1b; ++i) {
		if (name == kNames[i]) {
			return i;
		}
	}
	return name.empty() ? 0x1b : std::atoi(name.c_str());
}

int playerIconId(bool squadLeader, int squad, bool commander)
{
	// 0x100f0310: slot 0x150 (leads a squad) ICObject 0x69 + the squad
	// (slot 0x120), slot 0x128 (commands) 0x69, else 0x5a.
	if (squadLeader) {
		return 0x69 + squad;
	}
	return commander ? 0x69 : 0x5a;
}

Abilities kitAbilities(const std::string& kitType)
{
	Abilities a;
	a.heal = kitType == "Assault";
	a.repair = kitType == "Engineer";
	a.ammo = kitType == "Support";
	return a;
}

void CallTimers::tick(float seconds)
{
	// 0x100f3490: each counts down to 0.
	medic = std::max(0.0f, medic - seconds);
	ammo = std::max(0.0f, ammo - seconds);
	repair = std::max(0.0f, repair - seconds);
}

int helperIcon(const CallTimers& t, const Abilities& helper)
{
	if (t.medic > 0 && helper.heal) {
		return 0x2d; // ICMedic
	}
	if (t.repair > 0 && helper.repair) {
		return 0x2e; // ICRepair
	}
	if (t.ammo > 0 && helper.ammo) {
		return 0x2f; // ICAmmo
	}
	return -1;
}

int callIcon(int code, const Abilities& local, float& seconds)
{
	seconds = 12; // DAT_101f6740
	switch (code) {
	case CallMedic: return local.heal ? 0x2d : -1;
	case CallAmmo: return local.ammo ? 0x2f : -1;
	case CallRepair: return local.repair ? 0x2e : -1;
	case CallRevive:
	case CallRevive + 1:
		seconds = 30; // 0x41f00000
		return local.heal ? 0x2c : -1; // ICRevive
	default: return -1;
	}
}

NameRow nameRow(int rank, bool veteran)
{
	NameRow row;
	row.rankIcon = rank >= 0 && rank < 44 ? rank : -1; // ICRank + rank (44 frames)
	row.veteranIcon = veteran ? 0x4f : -1;
	return row;
}

// --- The icon registry (nametags.con) ---

int IconRegistry::idOf(const std::string& name)
{
	// NametagItemIDs (0x10070e1a's names), as the console's parser reads
	// them (0x1007168d: a name, or a number that is one of the ids).
	const bool numeric = !name.empty()
		&& std::all_of(name.begin(), name.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
	const int number = numeric ? std::atoi(name.c_str()) : -1;
	static const std::pair<const char*, int> kIds[] = {{"ICRank", 0}, {"ICRevive", 0x2c}, {"ICMedic", 0x2d},
		{"ICRepair", 0x2e}, {"ICAmmo", 0x2f}, {"ICVehicleArmor", 0x30}, {"ICVehicleMedic", 0x31},
		{"ICVehicleRepair", 0x32}, {"ICVehicleAmmo", 0x33}, {"ICHealthBar", 0x34}, {"ICArmorBar", 0x35},
		{"ICAmmoBar", 0x36}, {"ICSquadOrder", 0x3d}, {"ICCommanderOrder", 0x43}, {"ICTarget", 0x4e}, {"ICVeteran", 0x4f},
		{"ICObject", 0x50}, {"ICObjectOrbitalStrikeRequestOrder", 0x79}, {"ICObjectOrbitalBombardmentRequestOrder", 0x7a},
		{"ICObjectUAVRequestOrder", 0x7b}, {"ICObjectSupplyRequestOrder", 0x7c},
		{"ICObjectOrbitalStrikeRequestOrderSelected", 0x7d}, {"ICObjectOrbitalBombardmentRequestOrderSelected", 0x7e},
		{"ICObjectUAVRequestOrderSelected", 0x7f}, {"ICObjectSupplyRequestOrderSelected", 0x80},
		{"ICObjectTeam1Titan", 0x81}, {"ICObjectTeam2Titan", 0x82}, {"ICObjectTeam1TitanBackground", 0x83},
		{"ICObjectTeam2TitanBackground", 0x84}, {"ICObjectTeam1TitanBoardable", 0x85}, {"ICObjectTeam2TitanBoardable", 0x86},
		{"ICObjectTeam1TitanBoardableBackground", 0x87}, {"ICObjectTeam2TitanBoardableBackground", 0x88},
		{"ICObjectCannon01", 0x8c}, {"ICObjectCannon02", 0x8d}, {"ICObjectCannon03", 0x8e}, {"ICObjectCannon04", 0x8f},
		{"ICObjectCannon05", 0x90}, {"ICObjectCannonBackground", 0x91}, {"ICObjectCoreBackground", 0x92},
		{"ICObjectFlagBackground", 0x93}, {"ICObjectConsoleBackground", 0x94}, {"ICObjectCore", 0x96},
		{"ICObjectConsole01", 0x97}, {"ICObjectConsole02", 0x98}, {"ICObjectConsole03", 0x99}, {"ICObjectConsole04", 0x9a},
		{"ICNetworkFriendlySmallCircle", 0xa0}, {"ICNetworkFriendlyBar", 0xa1}, {"ICNetworkFriendlyBarBg", 0xa2},
		{"ICNetworkEnemySmallCircle", 0xa3}, {"ICNetworkEnemyBar", 0xa4}, {"ICNetworkEnemyBarBg", 0xa5}};
	for (const auto& [n, id] : kIds) {
		if (id == number) {
			return id;
		}
		if (name.size() == std::char_traits<char>::length(n)
			&& std::equal(name.begin(), name.end(), n, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
			return id;
		}
	}
	return -1;
}

void IconRegistry::setTexture(int rawFrames, const std::string& rawTexture, int x, int y, int w, int h)
{
	int frames = rawFrames;
	if (current < 0 || w <= 0 || h <= 0) {
		return;
	}
	std::string texture = rawTexture;
	std::replace(texture.begin(), texture.end(), '\\', '/');
	if (texture.find('.', texture.rfind('/') + 1) == std::string::npos) {
		texture += ".dds";
	}
	int tw = 0, th = 0;
	if (!textureSize || !textureSize(texture, tw, th) || tw <= 0 || th <= 0) {
		tw = x + w * std::max(frames, 1);
		th = y + h;
	}
	// 0x100ee9a0: a bar's (mode +0x4cc 1) first number picks its texture,
	// 0 the fill and 1 the base (kept as id and id | 0x100); an icon's is
	// its frame count (0x1016b790: frame k at x + k w).
	if (bar) {
		frames = 1;
	}
	const int base = bar && rawFrames == 1 ? current | 0x100 : current;
	for (int k = 0; k < std::max(frames, 1); ++k) {
		Icon icon;
		icon.texture = texture;
		icon.u0 = static_cast<float>(x + k * w) / static_cast<float>(tw);
		icon.u1 = static_cast<float>(x + (k + 1) * w) / static_cast<float>(tw);
		icon.v0 = static_cast<float>(y) / static_cast<float>(th);
		icon.v1 = static_cast<float>(y + h) / static_cast<float>(th);
		icon.width = static_cast<float>(w);
		icon.height = static_cast<float>(h);
		icons[base + k] = icon;
	}
}

void IconRegistry::bind(Console& console)
{
	const uint32_t access = ConsoleAccess::Anyone;
	bindMethod(console, "nametags.createIcon", access, [this](std::string name) { // 0x10079075, 0x10079097
		current = idOf(name);
		bar = false;
	});
	// createBar <id> <from> <to>: the fill's texels (ICArmorBar 1..45).
	bindMethod(console, "nametags.createBar", access, [this](std::string name, int from, int to) { // 0x10078e68, 0x10078f15, 0x10078f45
		current = idOf(name);
		bar = true;
		barSpan[current] = {from, to};
	});
	bindMethod(console, "nametags.setTexture", access, [this](int frames, std::string texture, int x, int y, int w, int h) { // 0x100791e7, 0x10079254
		setTexture(frames, texture, x, y, w, h);
	});
}

Nametags::Nametags(const io::FileManager& files)
{
	std::vector<uint8_t> data;
	if (files.readFile("Fonts/BF1942.font", data)) {
		m_fontLoaded = m_font.parse(std::string(data.begin(), data.end()));
	}
}

// 0x100ef210: the view and projection; with glueToEdge a point behind the
// camera or outside the circle goes onto the circle.
bool Nametags::project(const View& view, const std::array<float, 3>& point, float& x, float& y, bool glue,
	float circleRadius, bool* clamped)
{
	const Vec f = forwardOf(view);
	const Vec r {std::cos(view.yaw), 0, -std::sin(view.yaw)};
	const Vec u {f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x};
	const Vec d = Vec {point[0], point[1], point[2]} - Vec {view.position[0], view.position[1], view.position[2]};
	const float depth = dot(d, f);
	const float t = std::tan(view.fovY / 2);
	float nx, ny;
	if (depth > 0.1f) {
		nx = dot(d, r) / (depth * t * view.aspect);
		ny = dot(d, u) / (depth * t);
	} else {
		if (!glue) {
			return false;
		}
		// Behind: towards its side, pushed onto the circle below.
		nx = dot(d, r);
		ny = dot(d, u);
		if (nx == 0 && ny == 0) {
			ny = -1;
		}
		const float scale = 1e3f / std::max(std::sqrt(nx * nx + ny * ny), 1e-6f);
		nx *= scale;
		ny *= scale;
	}
	if (clamped) {
		*clamped = false;
	}
	const float length = std::sqrt(nx * nx + ny * ny);
	if (glue && length > circleRadius) {
		nx *= circleRadius / length;
		ny *= circleRadius / length;
		if (clamped) {
			*clamped = true;
		}
	} else if (std::fabs(nx) > 1.05f || std::fabs(ny) > 1.05f) {
		return false;
	}
	x = 400 + nx * 400 / view.hudXScale; // undo the HUD pass's squeeze: retail's Nametag shader has none
	y = 300 - ny * 300;
	return true;
}

const Nametags::TagTemplate& Nametags::tagTemplate(const world::ObjectTemplate* t)
{
	const auto known = m_templates.find(t);
	if (known != m_templates.end()) {
		return known->second;
	}
	TagTemplate tt;
	if (t) {
		const auto flag = [t](const char* name, bool otherwise) { return number(t, name, otherwise ? 1.0f : 0.0f) != 0; };
		tt.controlPoint = t->typeName() == "ControlPoint";
		tt.showItem = flag("Nametag.showItem", false);
		tt.show3dIcon = flag("Nametag.show3dIcon", false);
		tt.showDistance = flag("Nametag.showDistance", false);
		tt.glue = flag("Nametag.glueToEdge", false);
		tt.teamSpecific = flag("Nametag.teamSpecific", false);
		tt.inverse = flag("Nametag.inverseTeamSpecific", false);
		tt.tracker = flag("Nametag.showIconOnTracker", false);
		tt.showInside = flag("Nametag.showInside", false);
		tt.showOutside = flag("Nametag.showOutside", true);
		tt.selectable = flag("Nametag.selectable", false);
		tt.useTeamColor = flag("Nametag.useTeamColor", false);
		tt.useAliveArmor = flag("Nametag.useAliveArmor", false);
		tt.showArmor = flag("Nametag.showArmor", false);
		tt.showSupply = flag("Nametag.showSupply", false);
		tt.icon = static_cast<int>(number(t, "Nametag.3dMapIcon", -1));
		tt.selectedIcon = static_cast<int>(number(t, "Nametag.selected3dMapIcon", -1));
		tt.secondaryIcon = static_cast<int>(number(t, "Nametag.secondary3dMapIcon", -1));
		tt.healthActivationLevel = number(t, "Nametag.healthActivationLevel", 100);
		tt.useBoundingRadius = flag("Nametag.useBoundingRadius", true);
		tt.maxDistance = number(t, "Nametag.maxDistance", 1200);
		tt.maxEnemyDistance = number(t, "Nametag.maxEnemyDistance", 1200);
		if (const std::string* offset = setting(t, "Nametag.3dMapIconOffset")) {
			std::sscanf(offset->c_str(), "%f/%f/%f", &tt.offset[0], &tt.offset[1], &tt.offset[2]);
		}
		const std::string* type = setting(t, "setVehicleType");
		tt.vehicleIcon = vehicleIconId(vehicleTypeOf(type ? *type : std::string()), game::GameWorld::vehicleCategory(*t),
			flag("vehicleHud.usePlayerIcon", false));
	}
	return m_templates.emplace(t, tt).first->second;
}

int objectTagIcon(int icon, int secondaryIcon, float healthActivationLevel, float percent)
{
	// 0x100f40d0: below 100 the first armour's percent at or below the
	// level sets flag 0x1000000, whose top byte picks slot 0x44's icon.
	return healthActivationLevel < 100 && percent <= healthActivationLevel ? secondaryIcon : icon;
}

float objectTagBar(const ObjectBarInput& in)
{
	if (!in.friendly || !(in.showArmor || in.showSupply)) {
		return -1;
	}
	// 0x1016c674..0x1016c68f: the repairer's and showArmor's armour branch
	// (state 0 here: nothing drawn at 0x1016c7a5).
	if (in.localRepairs || in.showArmor) {
		return -1;
	}
	// 0x1016c6dd: the SupplyObject child, else no tag bar (0x1016c9dc).
	return in.hasSupply ? std::clamp(in.supply, 0.0f, 1.0f) : -1.0f;
}

std::array<float, 3> objectTagPoint(const std::array<float, 3>& position, const std::array<float, 3>& offset,
	bool useBoundingRadius, float radius)
{
	// 0x100f40d0: tag +0x2c..+0x34 the offset, +0x30 raised by the
	// object's slot 0x8c with the block's +0x18.
	return {position[0] + offset[0], position[1] + offset[1] + (useBoundingRadius ? radius : 0.0f), position[2] + offset[2]};
}

void Nametags::radioCall(int caller, int code, bool local)
{
	m_pendingCalls.push_back({caller, code, local});
}

void Nametags::radioFlash(int sender)
{
	m_pendingFlashes.push_back(sender);
}

std::vector<hud::HudQuad> Nametags::frame(game::GameWorld& world, const world::ObjectManager& objects,
	const View& view, float seconds)
{
	std::vector<hud::HudQuad> out;
	// Where an object is drawn this frame less where its tick left it.
	const auto drawnOffset = [this, &objects](uint32_t id) -> std::array<float, 3> {
		if (!m_drawn || id == 0) {
			return {0, 0, 0};
		}
		const auto it = m_drawn->find(id);
		const world::Object* o = it != m_drawn->end() ? objects.find(id) : nullptr;
		if (!o) {
			return {0, 0, 0};
		}
		return {it->second[0] - o->position().x, it->second[1] - o->position().y, it->second[2] - o->position().z};
	};
	if (!m_fontLoaded) {
		m_selectedObject = 0;
		m_selectedRequest = -1;
		m_selectedTarget = {};
		return out;
	}
	// The players, control points and requests: a joined game's (the
	// server's, setWorld), else the round's.
	const host::HudWorld* hud = m_world;
	game::GameWorld::PlayerInfo me;
	if (!(hud ? hud->playerInfo(hud->localPlayer(), me) : world.playerInfo(world.localPlayer(), me))) {
		return out;
	}
	// The manager's clock and the calls' timers (0x100f3490): the blink
	// 0.5 - 0.5 cos(2 pi t) (DAT_10211288, the rate DAT_10212250 =
	// 12 / 12 x 2 pi).
	m_clock = std::fmod(m_clock + seconds, 1.0f);
	const float blink = 0.5f - 0.5f * std::cos(m_clock * 6.2831855f);
	m_calls.tick(seconds);
	const Vec eye {view.position[0], view.position[1], view.position[2]};
	const Vec forward = forwardOf(view);
	const physics::Vec3 eyeP {eye.x, eye.y, eye.z};
	// The view's zoom for the meshes' LODs (RenderView +0x1c, 0x10066b30:
	// tan(first fov / 2) / tan(fov / 2), the first fov any view was given).
	const float zoom = render::firstFov().zoom(view.fovY);
	const auto kitTypeOf = [&](uint32_t kit) -> std::string {
		const world::Object* o = kit ? objects.find(kit) : nullptr;
		const std::string* type = setting(o ? o->objectTemplate() : nullptr, "kitType");
		return type ? *type : std::string();
	};
	const std::string myKitType = kitTypeOf(me.kit);
	const Abilities mine = kitAbilities(myKitType);
	const bool localMedic = myKitType == "Assault";
	const bool localEngineer = myKitType == "Engineer";
	const std::vector<game::GameWorld::PlayerInfo> players = hud ? hud->playerList() : world.playerList();

	// The calls heard (0x100f19c0): on the caller's tag within
	// maxCallDistance when the local kit can answer; the local player's
	// own start his timers.
	for (const PendingCall& call : m_pendingCalls) {
		if (call.local || call.caller == me.id) {
			float& timer = call.code == CallAmmo ? m_calls.ammo : call.code == CallRepair ? m_calls.repair : m_calls.medic;
			timer = 12;
			continue;
		}
		const auto it = m_players.find(call.caller);
		float time = 0;
		const int icon = callIcon(call.code, mine, time);
		if (icon < 0 || it == m_players.end() || it->second.distance < 0
			|| static_cast<float>(it->second.distance) >= m_settings.maxCallDistance) {
			continue;
		}
		Tag& tag = it->second;
		if (call.code >= CallRevive || tag.callTime <= 0) {
			tag.callTime = time;
		}
		tag.callIcon = icon;
	}
	m_pendingCalls.clear();
	// The radio lines' flashes (0x100f1abe: the timer started at 12 s when
	// not running).
	for (const int sender : m_pendingFlashes) {
		if (const auto it = m_players.find(sender); it != m_players.end()) {
			if (it->second.callTime <= 0) {
				it->second.callTime = 12;
			}
			it->second.flash = true;
		}
	}
	m_pendingFlashes.clear();

	// The tagged object's points (0x100efb90): the text's at a soldier's
	// head along its up (standing: 0.6 m over its origin, more with
	// distance), a vehicle's top (0.35 x its height + 0.45); the icon's
	// 0.6 m under the soldier's origin (the offset times 30 / d past
	// 30 m), a vehicle's origin.
	const auto headOf = [&](const game::GameWorld::PlayerInfo& p, float distance, std::array<float, 3>& at, std::array<float, 3>& icon) {
		if (p.vehicle) {
			const world::Object* v = objects.find(p.vehicle);
			if (!v) {
				return false;
			}
			// The root's render object's radius (0x100c26a0's root, +0x44
			// slot 0x44: RendDX9 0x100c7000, the shown geometry's box radius
			// about its centre at the LOD the camera's distance picks).
			const MeshLods* lods = m_meshLods && v->objectTemplate() ? m_meshLods(*v->objectTemplate()) : nullptr;
			const float height = lods ? lodRenderRadius(*lods, distance, zoom) : 4.0f;
			const std::array<float, 3> d = drawnOffset(p.vehicle);
			at = {v->position().x + d[0], v->position().y + d[1]
					+ m_settings.vehicleNametagOffsetFactor * height + m_settings.vehicleNametagOffset,
				v->position().z + d[2]};
			icon = {v->position().x + d[0], v->position().y + d[1], v->position().z + d[2]};
			return true;
		}
		// The soldier's origin taken 1 m over its feet (the original's
		// soldier is placed by its body). By the soldier's pose (its slot
		// 0x3c: 1 standing, 2 lying, 3 crouched, as the animation's
		// 0x008b9840 has 2 for prone) the text sits 0.6 / 0.3 / 0.7 m over
		// it, plus min(d x that x 0.05, 3); the icon 0.6 / 1.2 / 1.2 m under
		// it, times 30 / d past 30 m. Other poses (swimming): 1 m and none.
		float name = 0.6f, under = -0.6f;
		if (p.pose == game::SoldierPose::Prone) {
			name = 0.3f;
			under = -1.2f;
		} else if (p.pose == game::SoldierPose::Crouch) {
			name = 0.7f;
			under = -1.2f;
		} else if (p.pose == game::SoldierPose::Swim) {
			name = 1.0f;
			under = 0;
		}
		const float k = name + std::min(distance * name * 0.05f, 3.0f);
		const std::array<float, 3> d = drawnOffset(p.soldier);
		at = {p.position.x + d[0], p.position.y + 1.0f + k + d[1], p.position.z + d[2]};
		const float below = under * (distance > 30 ? 30 / distance : 1.0f);
		icon = {p.position.x + d[0], p.position.y + 1.0f + below + d[1], p.position.z + d[2]};
		return true;
	};

	// The crosshair target (0x100ef5b0 every 0.5 s): what a ray 300 m along
	// the view meets; every occupant of a vehicle it meets is aimed at
	// (0x100f2ec0). Soldiers are taken as 0.6 m spheres about their
	// middle, vehicles as 2.5 m ones about their origin.
	m_crosshairCheck -= seconds;
	if (m_crosshairCheck <= 0) {
		m_crosshairCheck = 0.5f;
		m_crosshairTarget = 0;
		// The object it meets (0x100ef5b0's scene ray from the camera,
		// passing the player's own object; 0x100c26a0 its root): the
		// object tags' aimed-at test (0x100f0d30).
		const physics::Vec3 end = eyeP + physics::Vec3 {forward.x, forward.y, forward.z} * m_settings.playerCullFar;
		const uint32_t own = me.vehicle ? me.vehicle : me.soldier;
		// A joined client's server rounds are tagged as their ghost objects.
		const game::Projectile* round = world.firstRoundHit(eyeP, end, own);
		m_crosshairObject = !round ? world.firstObjectHit(eyeP, end, own)
			: round->ghostObject ? round->ghostObject : kRoundTagKey | round->serial;
		float best = m_settings.playerCullFar;
		for (const auto& p : players) {
			if (p.id == me.id || !p.alive) {
				continue;
			}
			const uint32_t object = p.vehicle ? p.vehicle : p.soldier;
			const world::Object* o = objects.find(object);
			if (!o || (me.vehicle && object == me.vehicle)) {
				continue;
			}
			const Vec centre {o->position().x, p.vehicle ? o->position().y : p.position.y + 1.0f, o->position().z};
			const Vec d = centre - eye;
			const float along = dot(d, forward);
			if (along <= 0 || along >= best) {
				continue;
			}
			const float off2 = dot(d, d) - along * along;
			const float radius = p.vehicle ? 2.5f : 0.6f;
			if (off2 > radius * radius) {
				continue;
			}
			if (world.lineOfSight(eyeP, {centre.x, centre.y, centre.z}, p.vehicle ? p.vehicle : me.vehicle)) {
				best = along;
				m_crosshairTarget = object;
			}
		}
	}

	struct Drawn {
		float distance;
		std::vector<hud::HudQuad> quads;
	};
	std::vector<Drawn> drawn;
	// The selection (0x100f16c0): the selectable tag nearest the screen's
	// centre within 0.08 (normalised device units); an object's shows its
	// selected3dMapIcon (0x50 +, ICObjectFlagBackground 0x93 without one,
	// 0x100f3ed0) under the icon in ColorArray's yellow (ColorIndex3 4).
	struct Candidate {
		float centre;
		size_t drawn;
		int background; // -1: none (players, +0x58)
		uint32_t object;
		bool objectTag;           // a type 3 tag (the objects'; players are 0, requests 2)
		int team;                 // the tag's +0x74
		std::array<float, 3> at;  // its position (slot 0)
	};
	Candidate selection {0.08f, 0, -1, 0, false, 0, {}};
	const auto consider = [&](float x, float y, int background, uint32_t object, bool objectTag = false, int team = 0,
							  const std::array<float, 3>& at = {}) {
		const float nx = x / 400 - 1, ny = 1 - y / 300;
		const float c = std::sqrt(nx * nx + ny * ny);
		if (c > 0 && c < selection.centre) {
			selection = {c, drawn.size(), background, object, objectTag, team, at};
		}
	};
	const auto iconQuad = [](const IconRegistry::Icon& icon, float x, float y, const float colour[4]) {
		hud::HudQuad q;
		q.texture = icon.texture;
		q.x0 = std::round(x - icon.width / 2);
		q.y0 = std::round(y - icon.height / 2);
		q.x1 = q.x0 + icon.width;
		q.y1 = q.y0 + icon.height;
		q.u0 = icon.u0;
		q.v0 = icon.v0;
		q.u1 = icon.u1;
		q.v1 = icon.v1;
		std::copy(colour, colour + 4, q.color);
		return q;
	};

	// An object tag's distance (+0x38, 0x100ef120, only with showDistance;
	// else it stays 0): the truncated distance on the plane from the local
	// player's own object (soldier or vehicle) to the tag, in shownDistance's
	// steps. Kept per tag (`key`) from frame to frame.
	const world::Object* controlled = objects.find(me.vehicle ? me.vehicle : me.soldier);
	std::map<uint64_t, int> tagDistances;
	const auto tagDistance = [&](uint64_t key, const TagTemplate& tt, const std::array<float, 3>& at) {
		const auto had = m_tagDistances.find(key);
		int shown = had != m_tagDistances.end() ? had->second : 0;
		if (tt.showDistance && controlled) {
			const float dx = controlled->position().x - at[0], dz = controlled->position().z - at[2];
			shown = shownDistance(shown, std::sqrt(dx * dx + dz * dz));
		}
		tagDistances[key] = shown;
		return shown;
	};
	// Its alpha (0x100f1330): 1 - that distance / its range (maxDistance,
	// an enemy's min(maxEnemyDistance, maxDistance) unless
	// inverseTeamSpecific), the range 9999 below 0 or while its object is
	// the crosshair's (0x100f0d30).
	const auto objectTagAlpha = [&](const TagTemplate& tt, bool enemy, int shown, bool aimed) {
		float range = enemy ? std::min(tt.maxEnemyDistance, tt.inverse ? 1e9f : tt.maxDistance) : tt.maxDistance;
		if (range < 0 || aimed) {
			range = kAimedTagRange;
		}
		return range == 0 ? 0.0f : clamp01(1 - shown / range);
	};
	// "[n m]" under an object tag's icon (0x100f2b60, type 3 with showDistance).
	const auto distanceText = [&](int shown, float x, float y, float below, const float colour[4],
								  std::vector<hud::HudQuad>& quads) {
		char text[32];
		std::snprintf(text, sizeof(text), "[%i m]", shown);
		m_font.write(text, std::round(x - m_font.width(text) / 2), std::round(y + below), colour, quads);
	};
	const auto projectObjectTag = [&](const TagTemplate& tt, int team, const std::array<float, 3>& position,
									  float radius, uint64_t key, uint64_t object, float& x, float& y, float& distance,
									  int& shown, bool& clamped, float (&colour)[4]) {
		if ((m_insideTitan ? !tt.showInside : !tt.showOutside)
			|| (tt.teamSpecific && team != me.team) || (tt.inverse && team == me.team)) {
			return false;
		}
		const bool enemy = team != 0 && team != me.team;
		const auto at = objectTagPoint(position, tt.offset, tt.useBoundingRadius, radius);
		distance = std::sqrt(physics::lengthSquared(physics::Vec3 {at[0], at[1], at[2]} - eyeP));
		shown = tagDistance(key, tt, at);
		// The tag's alpha times the object pass's shader fade over the
		// camera's distance (FadeOut from 0x101f67c0: 1 at 0 m, 0 at 1200 m).
		const bool aimed = object != 0 && object == m_crosshairObject;
		const float alpha = objectTagAlpha(tt, enemy, shown, aimed) * clamp01(1 - distance / kObjectFadeFar);
		if (alpha <= 0.01f || !project(view, at, x, y, tt.glue, m_settings.circleRadius, &clamped)
			|| (clamped && !tt.tracker && !project(view, at, x, y, false, 0))) {
			return false;
		}
		const int tint = !tt.useTeamColor || team == 0 ? Neutral : enemy ? Enemy : Team;
		std::copy(kColours[tint], kColours[tint] + 4, colour);
		colour[3] = alpha;
		return true;
	};

	// The objects with tags, looked for again once a second (the
	// templates' Nametag fields are read once per template).
	m_taggedCheck -= seconds;
	if (m_taggedCheck <= 0) {
		m_taggedCheck = 1;
		m_tagged.clear();
		std::map<uint32_t, ObjectTag> kept;
		for (const auto& owned : objects.objects()) {
			if (owned && tagTemplate(owned->objectTemplate()).tagged()) {
				m_tagged.push_back(owned->id());
				const auto had = m_objectTags.find(owned->id());
				ObjectTag& tag = kept[owned->id()] = had != m_objectTags.end() ? had->second : ObjectTag {};
				tag.radius = tagTemplate(owned->objectTemplate()).useBoundingRadius ? world.objectRadius(owned->id()) : 0;
			}
		}
		m_objectTags = std::move(kept);
	}
	const std::vector<game::GameWorld::ControlPointInfo> points = hud ? hud->controlPointList() : world.controlPointList();
	for (const uint32_t id : m_tagged) {
		const world::Object* owned = objects.find(id);
		if (!owned || owned->hidden()) {
			continue;
		}
		const TagTemplate& tt = tagTemplate(owned->objectTemplate());
		if (tt.controlPoint) {
			// The control points' icons (object tags, 0x100f1330 / 0x100ef960).
			int team = 0;
			bool capturable = true;
			float nearest = 1e9f;
			for (const auto& point : points) {
				const float dx = point.position.x - owned->position().x, dz = point.position.z - owned->position().z;
				if (dx * dx + dz * dz < nearest) {
					nearest = dx * dx + dz * dz;
					team = point.team;
					capturable = point.capturable;
				}
			}
			if ((tt.teamSpecific && team != me.team) || (tt.inverse && team == me.team)) {
				continue;
			}
			const bool enemy = team != 0 && team != me.team;
			const std::array<float, 3> moved = drawnOffset(owned->id());
			const std::array<float, 3> at {owned->position().x + tt.offset[0] + moved[0],
				owned->position().y + tt.offset[1] + moved[1], owned->position().z + tt.offset[2] + moved[2]};
			// An object tag as any (0x100f1330 and the object pass's fade).
			const float distance = std::sqrt(physics::lengthSquared(physics::Vec3 {at[0], at[1], at[2]} - eyeP));
			const int shown = tagDistance(id, tt, at);
			const float alpha = objectTagAlpha(tt, enemy, shown, id == m_crosshairObject)
				* clamp01(1 - distance / kObjectFadeFar);
			float x = 0, y = 0;
			bool clamped = false;
			if (alpha <= 0.01f || !project(view, at, x, y, tt.glue, m_settings.circleRadius, &clamped)) {
				continue;
			}
			// Off screen only glued with showIconOnTracker (0x100f3490's
			// skip of the tags out of the frustum).
			if (clamped && !tt.tracker && !project(view, at, x, y, false, 0)) {
				continue;
			}
			const int colour = tt.useTeamColor ? (team == 0 ? Neutral : enemy ? Enemy : Team) : Neutral;
			Drawn d {distance, {}};
			hud::HudQuad icon;
			icon.texture = std::string("Menu/Nametag/") + (team == 1 ? "Pac" : team == 2 ? "EU" : "Neutral") +
				(capturable || team == 0 ? "/miniMap_CP.dds" : "/miniMap_CPBase.dds"); // RendDX9 0x100efa0e
			icon.x0 = std::round(x) - 16;
			icon.y0 = std::round(y) - 16;
			icon.x1 = icon.x0 + 32;
			icon.y1 = icon.y0 + 32;
			icon.u0 = icon.v0 = 0;
			icon.u1 = icon.v1 = 1;
			icon.color[0] = icon.color[1] = icon.color[2] = 1;
			icon.color[3] = alpha;
			d.quads.push_back(icon);
			if (tt.showDistance) {
				char text[32];
				std::snprintf(text, sizeof(text), "[%i m]", shown);
				float c[4];
				std::copy(kColours[colour], kColours[colour] + 4, c);
				c[3] = alpha;
				m_font.write(text, std::round(x - m_font.width(text) / 2), std::round(y + 16), c, d.quads);
			}
			if (tt.selectable) {
				consider(x, y, tt.selectedIcon < 0 ? 0x93 : 0x50 + tt.selectedIcon, id, true, team,
					{owned->position().x, owned->position().y, owned->position().z});
			}
			drawn.push_back(std::move(d));
			continue;
		}
		// The objects' 3D icons (Nametag.show3dIcon: the Titans' consoles and
		// core, the silos, the Titans themselves): the icon ICObject +
		// 3dMapIcon (0x50 + n, from nametags.con's frames) at the object and
		// its 3dMapIconOffset, faded out to maxDistance (maxEnemyDistance for
		// the enemy's); inside a Titan only those with showInside, outside
		// those with showOutside (default on); teamSpecific / inverse as the
		// control points'; with useAliveArmor none once the object's armour
		// is gone (the selectable pass, 0x1016a950: its armour's slot 0x60).
		// The secondary icon (0x100f40d0, objectTagIcon) chosen at each
		// refresh: the first and each drop of the armour (the pushes of
		// addNametagOnDestroy).
		ObjectTag& state = m_objectTags[id];
		if (tt.healthActivationLevel < 100 && tt.secondaryIcon >= 0) {
			const float share = hud ? hud->objectHealth(id) : objectShare(world, *owned);
			if (share >= 0 && share < state.share) {
				state.secondary = objectTagIcon(tt.icon, tt.secondaryIcon, tt.healthActivationLevel, share * 100) == tt.secondaryIcon;
				state.share = share;
			} else if (share > state.share) {
				state.share = share; // a repair: no push, the icon stays
			}
		}
		int iconIndex = state.secondary ? tt.secondaryIcon : tt.icon;
		if (iconIndex >= 0 && !state.secondary && !hud) {
			// A silo's own offset to its 3dMapIcon (0x004d1770 -> slot 0x40, read by 0x006585a0): ICObjectCannon0N.
			for (const auto& silo : world.missileSilos()) {
				iconIndex += silo.object == id ? silo.number - 1 : 0;
			}
		}
		const IconRegistry::Icon* icon = m_icons && iconIndex >= 0 ? m_icons->find(0x50 + iconIndex) : nullptr;
		if (!icon || (tt.useAliveArmor && (owned->destroyed() ||
				(hud ? hud->objectHealth(id) == 0 : world.hitPoints(id) == 0)))) {
			continue;
		}
		const std::array<float, 3> moved = drawnOffset(owned->id());
		const world::Vec3 pos {owned->position().x + moved[0], owned->position().y + moved[1], owned->position().z + moved[2]};
		float x = 0, y = 0, distance = 0;
		int shown = 0;
		bool clamped = false;
		float c[4];
		if (!projectObjectTag(tt, owned->team(), {pos.x, pos.y, pos.z}, state.radius, id, id, x, y, distance, shown,
				clamped, c)) {
			continue;
		}
		if (tt.selectable) {
			consider(x, y, tt.selectedIcon < 0 ? 0x93 : 0x50 + tt.selectedIcon, id, true, owned->team(), {pos.x, pos.y, pos.z});
		}
		Drawn tagDrawn {distance, {iconQuad(*icon, x, y, c)}};
		// The supply bar (objectTagBar): the hubs' and the MiniMed's storage.
		if ((tt.showArmor || tt.showSupply) && !clamped) {
			ObjectBarInput bar;
			bar.friendly = owned->team() == 0 || owned->team() == me.team;
			bar.showArmor = tt.showArmor;
			bar.showSupply = tt.showSupply;
			bar.localRepairs = localEngineer;
			int kind = 0;
			bar.hasSupply = !hud && world.supplyStorage(id, bar.supply, kind);
			const float fill = objectTagBar(bar);
			if (fill >= 0) {
				barQuads(x, y, fill, c[3], tagDrawn.quads);
			}
		}
		if (tt.showDistance) {
			distanceText(shown, x, y, icon->height / 2.0f, c, tagDrawn.quads);
		}
		drawn.push_back(std::move(tagDrawn));
	}

	// The rounds' 3D icons: the mines' Nametag (3dMapIcon 9, showDistance,
	// teamSpecific, maxDistance 40). In the original a round is an object
	// and goes through the pass above; the local round keeps its rounds
	// apart from the objects (a joined game's are ghost objects, above).
	if (!hud && m_icons) {
		for (const game::Projectile& p : world.projectiles()) {
			if (!p.alive || !p.settings) {
				continue;
			}
			const TagTemplate& tt = tagTemplate(world.templates().find(p.settings->name));
			const IconRegistry::Icon* icon = tt.show3dIcon && tt.icon >= 0 ? m_icons->find(0x50 + tt.icon) : nullptr;
			float x = 0, y = 0, distance = 0;
			int shown = 0;
			bool clamped = false;
			float colour[4];
			if (!icon || !projectObjectTag(tt, p.team, {p.position.x, p.position.y, p.position.z}, 0,
					kRoundTagKey | p.serial, kRoundTagKey | p.serial, x, y, distance, shown, clamped, colour)) {
				continue;
			}
			Drawn tag {distance, {iconQuad(*icon, x, y, colour)}};
			if (tt.showDistance) {
				distanceText(shown, x, y, icon->height / 2.0f, colour, tag.quads);
			}
			drawn.push_back(std::move(tag));
		}
	}

	// The consoles and core are armoured children of the Titan. Their
	// transforms and life cycle come from the Titan's parts.
	if (const world::Object* titan = me.alive && m_insideTitan ? objects.find(m_insideTitan) : nullptr;
		titan && !titan->destroyed() && !titan->hidden() && m_icons) {
		using Part = game::GameWorld::TitanPartInfo;
		for (const auto& part : world.titanParts(titan->team(), titan->id())) {
			if (part.wreck || (part.kind != Part::Console && part.kind != Part::Core)) {
				continue;
			}
			const TagTemplate& tt = tagTemplate(world.templates().find(part.name));
			if (!tt.show3dIcon || tt.icon < 0 || (part.kind == Part::Core && part.percent > tt.healthActivationLevel)) {
				continue;
			}
			const auto* icon = m_icons->find(0x50 + tt.icon);
			float x = 0, y = 0, distance = 0;
			int shown = 0;
			bool clamped = false;
			float colour[4];
			// The crosshair's object is a root (0x100c26a0): a Titan part, a child, never matches.
			if (!icon || !projectObjectTag(tt, titan->team(), {part.position.x, part.position.y, part.position.z}, 0,
					part.id, 0, x, y, distance, shown, clamped, colour)) {
				continue;
			}
			Drawn tag {distance, {iconQuad(*icon, x, y, colour)}};
			if (tt.showDistance) {
				distanceText(shown, x, y, icon->height / 2.0f, colour, tag.quads);
			}
			drawn.push_back(std::move(tag));
		}
	}
	m_tagDistances = std::move(tagDistances);

	// The squad's orders (TTOrder: the exe's order object 0x005b8b20 hands
	// the manager its point, slot 0x2c → 0x100f4620): ICSquadOrder 0x3d for
	// the squad leader's, ICCommanderOrder 0x43 for the commander's, its
	// frame the order's kind (0x39 / 0x3f + the map kind 4..7), at the
	// point 1.5 m up, white (+0x5c 0), with "[d m]" (flags 0x4079:
	// showDistance, glued to the edge with the tracker), faded out to 1200 m
	// (DAT_101f67b4) as the objects' icons. Only the local player's squad
	// has them.
	if (me.squad != 0 && m_icons) {
		const game::GameWorld::SquadOrder* orders[] = {world.squadLeaderOrder(me.team, me.squad), world.squadOrder(me.team, me.squad)};
		// A joined game's: the server's orders (IssueSquadOrder stores 0, 1).
		game::GameWorld::SquadOrder remote[2];
		if (hud) {
			for (int i = 0; i < 2; ++i) {
				orders[i] = hud->squadOrder(me.team, me.squad, i == 1, remote[i]) ? &remote[i] : nullptr;
			}
		}
		for (size_t which = 0; which < 2; ++which) {
			const game::GameWorld::SquadOrder* order = orders[which];
			if (!order || order->type == game::GameWorld::OrderType::None) {
				continue;
			}
			const int id = orderIconId(order->fromCommander, static_cast<int>(order->type));
			const IconRegistry::Icon* icon = m_icons->find(id);
			if (!icon) {
				continue;
			}
			std::array<float, 3> at {order->position.x, order->position.y + 1.5f, order->position.z};
			const OrderTag& placed = m_orderTags[which];
			if (const world::Object* target = order->object ? objects.find(order->object) : nullptr) {
				// An order on an object (0x005b8b20 -> slot 0x28, 0x100f4730): its tag is the object's, with the object.
				const TagTemplate& tt = tagTemplate(target->objectTemplate());
				const auto state = m_objectTags.find(target->id());
				at = objectTagPoint({target->position().x, target->position().y, target->position().z}, tt.offset,
					tt.useBoundingRadius, state != m_objectTags.end() ? state->second.radius : 0.0f);
			} else if (placed.set && placed.order == std::array<float, 3> {order->position.x, order->position.y, order->position.z}) {
				at = placed.tag; // by its marker (0x005b8b20)
			}
			const float dx = at[0] - eye.x, dy = at[1] - eye.y, dz = at[2] - eye.z;
			const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
			const float alpha = clamp01(1 - distance / kOrderDistance);
			float x = 0, y = 0;
			if (alpha <= 0.01f || !project(view, at, x, y, true, m_settings.circleRadius)) {
				continue;
			}
			float c[4];
			std::copy(kColours[Neutral], kColours[Neutral] + 4, c);
			c[3] = alpha;
			Drawn d {distance, {iconQuad(*icon, x, y, c)}};
			char text[32];
			std::snprintf(text, sizeof(text), "[%i m]", static_cast<int>(std::lround(distance)));
			m_font.write(text, std::round(x - m_font.width(text) / 2), std::round(y + icon->height / 2), c, d.quads);
			drawn.push_back(std::move(d));
		}
	}
	// The commander's view of the squad leaders' requests (TTRequest:
	// 0x004c5720 → slot 0x24, 0x100f44d0, only for the local commander, its
	// id squad x 4 + kind): ICObjectOrbitalBombardmentRequestOrder 0x7a for
	// kind 0, the orbital strike's 0x79 for 1, the UAV's 0x7b for 2, the
	// supply drop's 0x7c for 3, at the request's point 1.5 m up, white,
	// with "[d m]" (flags 0x104079: as the orders, and selectable 0x100000:
	// the selected one shows its Selected icon 0x7e / 0x7d / 0x7f / 0x80,
	// +0x58), faded out to 1200 m (DAT_101f67bc).
	struct RequestTag {
		size_t drawn;
		int kind;
	};
	std::vector<std::pair<int, RequestTag>> requestTags; // (squad x 4 + kind, ...)
	if (me.commander && m_icons) {
		for (const game::GameWorld::SquadRequest& request : hud ? hud->squadRequests(me.team) : world.squadRequests(me.team)) {
			const IconRegistry::Icon* icon = m_icons->find(requestIconId(request.kind, false));
			if (!icon) {
				continue;
			}
			const std::array<float, 3> at {request.position.x, request.position.y + 1.5f, request.position.z};
			const float dx = at[0] - eye.x, dy = at[1] - eye.y, dz = at[2] - eye.z;
			const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
			const float alpha = clamp01(1 - distance / kOrderDistance);
			float x = 0, y = 0;
			if (alpha <= 0.01f || !project(view, at, x, y, true, m_settings.circleRadius)) {
				continue;
			}
			float c[4];
			std::copy(kColours[Neutral], kColours[Neutral] + 4, c);
			c[3] = alpha;
			const int id = request.squad * 4 + request.kind;
			requestTags.push_back({id, {drawn.size(), request.kind}});
			consider(x, y, -1, kRequestObject | static_cast<uint32_t>(id));
			Drawn d {distance, {iconQuad(*icon, x, y, c)}};
			char text[32];
			std::snprintf(text, sizeof(text), "[%i m]", static_cast<int>(std::lround(distance)));
			m_font.write(text, std::round(x - m_font.width(text) / 2), std::round(y + icon->height / 2), c, d.quads);
			drawn.push_back(std::move(d));
		}
	}

	// The players' tags.
	const size_t playerDrawnStart = drawn.size();
	std::map<int, Tag> seen;
	// The squad reports' reveals (0x100f2080's flag 0x800000) and the network
	// markers, a pass of their own after every other tag quad (0x1016d179).
	const std::vector<int> reported = hud ? hud->squadReportedPlayers() : world.squadReportedPlayers(me.id);
	// A reported soldier whose decoy is within kDecoyCover across has the
	// decoy marked in his place (0x00508590: slot 0x1c, then no slot 0x20).
	const auto isReported = [&](int id) {
		if (std::find(reported.begin(), reported.end(), id) == reported.end()) {
			return false;
		}
		physics::Vec3 decoy;
		const auto p = std::find_if(players.begin(), players.end(), [id](const auto& q) { return q.id == id; });
		if (p == players.end() || !world.decoyOf(id, decoy)) {
			return true;
		}
		const float dx = decoy.x - p->position.x, dz = decoy.z - p->position.z;
		return dx * dx + dz * dz > kDecoyCover * kDecoyCover;
	};
	// The vehicles with a reported occupant, for the network markers below.
	std::set<uint32_t> reportedVehicles;
	if (m_icons) {
		for (const auto& p : players) {
			if (p.vehicle && isReported(p.id)) {
				reportedVehicles.insert(p.vehicle);
			}
		}
	}
	std::vector<hud::HudQuad> markers, squadIcons;
	// The local squad's networkable HUD unlocks (0x101691c0's walk over the
	// squad, the local player alone without one: ability +0x10 / +0x11).
	bool showKit = false, showVehicle = false;
	world.squadNetworkHud(me.id, showKit, showVehicle);
	for (const auto& p : players) {
		if (p.id == me.id) {
			continue;
		}
		Tag tag = m_players.count(p.id) ? m_players[p.id] : Tag {};
		const world::Object* body = objects.find(p.vehicle ? p.vehicle : p.soldier);
		if (!body) {
			continue;
		}
		const float dx = p.position.x - eye.x, dz = p.position.z - eye.z;
		float distance = std::sqrt(dx * dx + dz * dz);
		if (p.vehicle) {
			const float vx = body->position().x - eye.x, vz = body->position().z - eye.z;
			distance = std::sqrt(vx * vx + vz * vz);
		}
		tag.distance = shownDistance(tag.distance, distance);
		// A call's icon and its timer (+0x64, +0x6c: back to the tag's own
		// flags at 0).
		if (tag.callTime > 0) {
			tag.callTime -= seconds;
			if (tag.callTime <= 0) {
				tag.callTime = 0;
				tag.callIcon = -1;
				tag.flash = false; // 0x100f36d0: +0x64 and +0x68 back to -1
			}
		}
		std::array<float, 3> head {}, iconAt {};
		if (!headOf(p, distance, head, iconAt)) {
			seen[p.id] = tag;
			continue;
		}
		// Aimed at (0x100f0d30): the crosshair's target, or (looked at
		// again every 0.25 s) its point within the 0.99999 cone and in
		// sight.
		tag.aimCheck -= seconds;
		const uint32_t object = p.vehicle ? p.vehicle : p.soldier;
		if (object == m_crosshairTarget) {
			tag.aimed = true;
		} else if (tag.aimCheck <= 0) {
			tag.aimCheck = 0.25f;
			const Vec d = Vec {head[0], head[1], head[2]} - eye;
			const float length = std::sqrt(dot(d, d));
			tag.aimed = length > 0 && dot(d, forward) / length > m_settings.aimCone
				&& world.lineOfSight(eyeP, {head[0], head[1], head[2]}, p.vehicle);
		}
		PlayerTagInput in;
		in.friendly = p.team == me.team;
		in.sameSquad = in.friendly && p.squad != 0 && p.squad == me.squad;
		in.commander = p.commander;
		in.alive = p.alive;
		in.manDown = p.manDown;
		in.sameVehicle = me.vehicle != 0 && p.vehicle == me.vehicle;
		in.aimedAt = tag.aimed;
		in.localMedic = localMedic;
		in.distance = distance;
		const bool calling = tag.callIcon >= 0 && in.friendly;
		const int helper = in.friendly ? helperIcon(m_calls, kitAbilities(kitTypeOf(p.kit))) : -1;
		const bool specialIcon = calling || helper >= 0;
		// shortcut: a cloaked player's name and bars stay hidden; retail's bar pass tests the
		// cloak (0x1016c47e) but its name pass doesn't, and what hides that name isn't traced.
		const float alpha = p.cloaked ? 0.0f : playerTagAlpha(m_settings, in, tag.fade, seconds);
		seen[p.id] = tag;
		// The first occupant only speaks for a vehicle (0x100f33c0, bit
		// 0x10000).
		if (p.vehicle) {
			bool first = true;
			for (const auto& other : players) {
				if (other.alive && other.vehicle == p.vehicle && other.id != p.id && other.seat >= 0 && other.seat < p.seat) {
					first = false;
				}
			}
			if (!first) {
				continue;
			}
		}
		// Squad members' and callers' tags stay on screen (flags 0x4020 /
		// 0x26808: glueToEdge, showIconOnTracker).
		// When ordinary tags are hidden, the retail response flags also glue
		// compatible helper icons to the screen edge for tracker display.
		const bool glue = in.sameSquad || calling || (!m_shown && helper >= 0);
		if (m_icons) {
			NetworkMarkerInput marker;
			marker.friendly = in.friendly;
			marker.sameSquad = in.sameSquad;
			marker.alive = p.alive;
			// shortcut: a vehicle's tag (its first occupant's) counts as revealed when any
			// occupant is; retail reveals each occupant's player tag, of which only the
			// first occupant's is drawn (0x100f33c0).
			marker.revealed = isReported(p.id) || (p.vehicle && reportedVehicles.count(p.vehicle) != 0);
			marker.aimedAt = tag.aimed;
			marker.selected = object == m_selectedObject;
			float hx = 0, hy = 0;
			marker.onScreen = project(view, head, hx, hy, false, 0) && hx >= 0 && hx <= 800 && hy >= 0 && hy <= 600;
			if (glue) {
				project(view, head, hx, hy, true, m_settings.circleRadius, &marker.clamped);
			}
			marker.tagAlpha = alpha;
			marker.distance = distance;
			float markerAlpha = 0, mx = 0, my = 0;
			const int id = networkMarker(m_settings, marker, markerAlpha);
			const IconRegistry::Icon* icon = id >= 0 ? m_icons->find(id) : nullptr;
			// Its colour blinks towards the second (CrossFadeValue, 0x10169fb4).
			const Colour own = playerTagColour(in);
			const Colour second = markerSecondColour(own, tag.callIcon, tag.flash);
			const float cross = (1 - clamp01(distance / m_settings.maxCallDistance) * 0.5f) * blink;
			float c[4];
			for (int k = 0; k < 3; ++k) {
				c[k] = kColours[own][k] + (kColours[second][k] - kColours[own][k]) * cross;
			}
			c[3] = markerAlpha;
			// The diamond skips a cloaked player (0x10169c13, vt+0x114).
			if (icon && !p.cloaked && project(view, iconAt, mx, my, false, 0)) {
				markers.push_back(iconQuad(*icon, mx, my, c));
			}
			// The squad's kit or vehicle icon (0x101691c0): the same gates, one
			// icon height over the text point, but no cloak test, so a revealed
			// cloaked enemy shows his kit.
			int kitType = -1, vehicleIcon = -1;
			if (const world::Object* v = p.vehicle ? objects.find(p.vehicle) : nullptr) {
				vehicleIcon = tagTemplate(v->objectTemplate()).vehicleIcon;
			} else {
				kitType = game::kitTypeIndex(kitTypeOf(p.kit));
			}
			const int squadIconId = id >= 0 ? networkSquadIcon(showKit, showVehicle, p.vehicle != 0, kitType, vehicleIcon) : -1;
			if (const IconRegistry::Icon* squadIcon = squadIconId >= 0 ? m_icons->find(squadIconId) : nullptr) {
				squadIcons.push_back(iconQuad(*squadIcon, hx, std::round(hy - squadIcon->height), c));
			}
		}
		float x = 0, y = 0, ix = 0, iy = 0;
		bool clamped = false;
		if (alpha <= 0.01f || !project(view, head, x, y, glue, m_settings.circleRadius, &clamped)) {
			continue;
		}
		Drawn d {distance, {}};
		float colour[4];
		const Colour index = playerTagColour(in);
		std::copy(kColours[index], kColours[index] + 4, colour);
		colour[3] = alpha;
		// A call blinks the text towards the highlight (ColorIndex2 = +0x68
		// 4, the crossfade (1 - min(d / 150, 1) / 2) x the blink).
		float textColour[4];
		std::copy(colour, colour + 4, textColour);
		const float fade = (1 - clamp01(distance / m_settings.maxCallDistance) * 0.5f) * blink;
		// A radio flash (+0x68 alone, radioFlash) blinks it the same way,
		// towards white when its own colour is the highlight.
		if (calling || tag.flash) {
			const Colour towards = calling || index != Highlight ? Highlight : Neutral;
			for (int k = 0; k < 3; ++k) {
				textColour[k] = colour[k] + (kColours[towards][k] - colour[k]) * fade;
			}
		}
		// The text (0x100f2b60): glued to the edge none (unless the call's
		// showDistance), "[d m]  name" with showDistance under 300 m, else
		// the name with "  [n/m]" for a vehicle's occupants.
		std::string text;
		if (!clamped || calling) {
			std::string suffix;
			if (p.vehicle) {
				int aboard = 0;
				for (const auto& other : players) {
					aboard += other.alive && other.vehicle == p.vehicle ? 1 : 0;
				}
				const size_t seats = world.vehicleSeats(p.vehicle).size();
				if (aboard > 1) {
					char buffer[32];
					std::snprintf(buffer, sizeof(buffer), "  [%d/%zu]", aboard, seats);
					suffix = buffer;
				}
			}
			if (clamped) {
				char buffer[32];
				std::snprintf(buffer, sizeof(buffer), "[%d m]", tag.distance);
				text = buffer;
			} else if (calling && static_cast<float>(tag.distance) < m_settings.playerCullFar) {
				char buffer[32];
				std::snprintf(buffer, sizeof(buffer), "[%d m]  ", tag.distance);
				text = buffer + p.name + suffix;
			} else {
				text = p.name + suffix;
			}
		}
		// The name's row (0x1016b100): the rank and veteran icons, 2
		// pixels, the text; centred, 16 pixels high; the icons white (the
		// squad's colour for a squad member).
		const NameRow row = clamped ? NameRow {} : nameRow(p.rank, false);
		std::vector<const IconRegistry::Icon*> rowIcons;
		float rowWidth = 0;
		for (const int id : {row.rankIcon, row.veteranIcon}) {
			const IconRegistry::Icon* i = id >= 0 && m_icons ? m_icons->find(id) : nullptr;
			if (i) {
				rowIcons.push_back(i);
				rowWidth += i->width;
			}
		}
		if (!text.empty() || !rowIcons.empty()) {
			const float iconsEnd = rowIcons.empty() ? 0 : rowWidth + 2;
			const float total = iconsEnd + m_font.width(text);
			float rx = std::round(x - total / 2);
			float iconColour[4] = {1, 1, 1, alpha};
			if (index == Squad) {
				std::copy(kColours[Squad], kColours[Squad] + 3, iconColour);
			}
			for (const IconRegistry::Icon* i : rowIcons) {
				d.quads.push_back(iconQuad(*i, rx + i->width / 2, std::round(y), iconColour));
				rx += i->width;
			}
			m_font.write(text, rx + (rowIcons.empty() ? 0 : 2), std::round(y - 8), textColour, d.quads);
		}
		// The player's icon (the selectable pass, 0x1016a950, flags
		// 0x500201 + 0x10 for the same team): +0x60, or crossfaded to the
		// call's icon +0x64 (the local player's own call shows who can
		// answer it), at the icon's point; glued to the edge with the
		// location arrow (Menu/Nametag/loactionArrow.dds, 0x10168d90:
		// outwards at 1.05 the edge, alpha 0.5).
		if (in.friendly && m_icons && (m_shown || specialIcon)) {
			int own = playerIconId(p.squadLeader, p.squad, p.commander);
			if (own == 0x5a && p.vehicle) {
				// Aboard, the vehicle's own icon (0x100ee590 by its root's type).
				if (const world::Object* v = objects.find(p.vehicle)) {
					own = tagTemplate(v->objectTemplate()).vehicleIcon;
				}
			}
			int overlay = calling ? tag.callIcon : helper;
			const IconRegistry::Icon* base = m_icons->find(own);
			const IconRegistry::Icon* flash = overlay >= 0 ? m_icons->find(overlay) : nullptr;
			const bool shown = clamped ? true : project(view, iconAt, ix, iy, false, 0);
			if (clamped) {
				ix = x;
				iy = y;
			}
			const IconRegistry::Icon* normal = m_shown ? base : nullptr;
			const IconRegistry::Icon* highlighted = flash;
			if (normal && shown) {
				float c[4];
				std::copy(colour, colour + 4, c);
				const float cross = highlighted ? fade : 0;
				c[3] = alpha * (1 - cross);
				d.quads.push_back(iconQuad(*normal, ix, iy, c));
				if (highlighted) {
					c[3] = alpha * cross;
					d.quads.push_back(iconQuad(*highlighted, ix, iy, c));
				}
				if (!clamped) {
					consider(ix, iy, -1, object);
				}
			} else if (!m_shown && highlighted && shown) {
				float c[4];
				std::copy(colour, colour + 4, c);
				c[3] = alpha;
				d.quads.push_back(iconQuad(*highlighted, ix, iy, c));
			}
			if (clamped) {
				const float ax = x - 400, ay = y - 300;
				hud::HudQuad arrow;
				arrow.texture = "Menu/Nametag/loactionArrow.dds";
				const float cx = 400 + ax * 1.05f, cy = 300 + ay * 1.05f;
				arrow.x0 = std::round(cx - 8);
				arrow.y0 = std::round(cy - 8);
				arrow.x1 = arrow.x0 + 16;
				arrow.y1 = arrow.y0 + 16;
				arrow.u0 = arrow.v0 = 0;
				arrow.u1 = arrow.v1 = 1;
				std::copy(colour, colour + 3, arrow.color);
				arrow.color[3] = 0.5f;
				arrow.rotation = std::atan2(-ay, -ax) * 180 / 3.14159265f; // the texture points left
				d.quads.push_back(arrow);
			}
		}
		// The bar (0x1016c1e0, ICArmorBar: bar_base under bar_filler, the
		// fill from texel 1 to 45 of 64): a hurt friend's health for a
		// medic, a damaged vehicle's armour for an engineer, under half.
		if (m_shown && in.friendly && p.alive && !p.manDown && !clamped && (localMedic || (localEngineer && p.vehicle))) {
			const uint32_t armoured = localMedic && !p.vehicle ? p.soldier : p.vehicle;
			const world::Object* o = objects.find(armoured);
			const float hp = world.hitPoints(armoured);
			const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
			const float most = number(t, "armor.maxHitPoints", number(t, "armor.hitPoints", 100));
			float fraction = most > 0 && hp >= 0 ? hp / most : 1.0f;
			if (hud) {
				const float known = hud->objectHealth(armoured); // the ghost's networked armour
				fraction = known >= 0 ? known : 1.0f;
			}
			if (fraction > 0 && fraction < 0.5f) {
				barQuads(x, y, fraction, alpha, d.quads);
			}
		}
		drawn.push_back(std::move(d));
	}
	// The reported enemies' decoys (kind 3, flag 0x10000000: 0x10169b63),
	// at the DecoyObject's text point (offset; shortcut: its bounding radius
	// isn't added, a round has no mesh radius here).
	// Revealed by a report (slot 0x1c) or aimed at (+0xc3: the crosshair's
	// object, 0x100f0d30; here its point in the aim cone and in sight); the
	// latter only while its own tag shows (0x100f392b: showItem and the
	// object tag's alpha, 0x100f1330: 1 - d / its enemy range).
	if (m_icons) {
		for (const auto& p : players) {
			physics::Vec3 at;
			const world::ObjectTemplate* decoy = p.team != me.team && !p.cloaked ? world.decoyOf(p.id, at) : nullptr;
			if (!decoy) {
				continue;
			}
			const TagTemplate& tt = tagTemplate(decoy);
			const std::array<float, 3> point {at.x + tt.offset[0], at.y + tt.offset[1], at.z + tt.offset[2]};
			NetworkMarkerInput marker;
			marker.alive = p.alive;
			marker.revealed = std::find(reported.begin(), reported.end(), p.id) != reported.end();
			marker.fadeRange = tt.inverse ? tt.maxEnemyDistance : std::min(tt.maxEnemyDistance, tt.maxDistance);
			const float dx = point[0] - eye.x, dz = point[2] - eye.z;
			marker.distance = std::sqrt(dx * dx + dz * dz);
			const Vec toward = Vec {point[0], point[1], point[2]} - eye;
			const float length = std::sqrt(dot(toward, toward));
			marker.aimedAt = !marker.revealed && length > 0 && dot(toward, forward) / length > m_settings.aimCone
				&& world.lineOfSight(eyeP, {point[0], point[1], point[2]}, 0);
			marker.tagAlpha = tt.showItem && marker.fadeRange > 0 ? clamp01(1 - marker.distance / marker.fadeRange) : 0;
			float mx = 0, my = 0, alpha = 0;
			marker.onScreen = project(view, point, mx, my, false, 0) && mx >= 0 && mx <= 800 && my >= 0 && my <= 600;
			const IconRegistry::Icon* icon = m_icons->find(networkMarker(m_settings, marker, alpha));
			if (icon) {
				float c[4];
				std::copy(kColours[Enemy], kColours[Enemy] + 4, c);
				c[3] = alpha;
				markers.push_back(iconQuad(*icon, mx, my, c));
			}
		}
	}
	m_players = std::move(seen);
	if (!m_shown) {
		// Retail's selectable-icon pass keeps active radio/help icons alive
		// when the manager hides ordinary tags (flags 0x20000 and 0x4000, plus
		// the friendly tag colour). These are the only player icon quads
		// emitted in this state. Name rows are drawn independently above; world
		// markers and orders remain hidden.
		drawn.erase(drawn.begin(), drawn.begin() + static_cast<std::ptrdiff_t>(playerDrawnStart));
		std::stable_sort(drawn.begin(), drawn.end(), [](const Drawn& a, const Drawn& b) { return a.distance > b.distance; });
		for (Drawn& d : drawn) {
			out.insert(out.end(), d.quads.begin(), d.quads.end());
		}
		out.insert(out.end(), markers.begin(), markers.end()); // the marker pass reads no shown byte
		out.insert(out.end(), squadIcons.begin(), squadIcons.end());
		m_selectedObject = 0;
		m_selectedRequest = -1;
		m_selectedTarget = {};
		return out;
	}
	// The selected tag's background under its icon (its first quad).
	m_selectedObject = selection.centre < 0.08f ? selection.object : 0;
	m_selectedTarget = selection.centre < 0.08f && selection.objectTag
		? SelectedTarget {selection.object, selection.team, selection.at} : SelectedTarget {};
	// A selected request shows its Selected icon instead (+0x58).
	m_selectedRequest = -1;
	if ((m_selectedObject & kRequestObject) != 0) {
		m_selectedRequest = static_cast<int>(m_selectedObject & ~kRequestObject);
		m_selectedObject = 0;
		for (const auto& [id, tag] : requestTags) {
			const IconRegistry::Icon* icon = m_icons ? m_icons->find(requestIconId(tag.kind, true)) : nullptr;
			if (id == m_selectedRequest && icon && tag.drawn < drawn.size() && !drawn[tag.drawn].quads.empty()) {
				hud::HudQuad& q = drawn[tag.drawn].quads.front();
				const float cx = (q.x0 + q.x1) / 2, cy = (q.y0 + q.y1) / 2;
				float c[4];
				std::copy(q.color, q.color + 4, c);
				q = iconQuad(*icon, cx, cy, c);
			}
		}
	}
	if (m_selectedObject && selection.background >= 0 && m_icons && selection.drawn < drawn.size()
		&& !drawn[selection.drawn].quads.empty()) {
		if (const IconRegistry::Icon* back = m_icons->find(selection.background)) {
			const hud::HudQuad& front = drawn[selection.drawn].quads.front();
			float c[4];
			std::copy(kColours[Highlight], kColours[Highlight] + 4, c);
			c[3] = front.color[3];
			auto& quads = drawn[selection.drawn].quads;
			quads.insert(quads.begin(), iconQuad(*back, (front.x0 + front.x1) / 2, (front.y0 + front.y1) / 2, c));
		}
	}
	std::stable_sort(drawn.begin(), drawn.end(), [](const Drawn& a, const Drawn& b) { return a.distance > b.distance; });
	for (Drawn& d : drawn) {
		out.insert(out.end(), d.quads.begin(), d.quads.end());
	}
	out.insert(out.end(), markers.begin(), markers.end());
	out.insert(out.end(), squadIcons.begin(), squadIcons.end()); // 0x101691c0 follows 0x10169a70
	return out;
}

} // namespace dice::hfe::nametags
