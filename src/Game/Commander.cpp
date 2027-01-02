// The commander: one per team, its tools and its orders to squads
// (docs/engine.md, "Commander"). GameWorld's members kept apart from
// GameWorld.cpp.
//
// In BF2142.exe the team's commander lives in the SquadManager
// (dice.bf.SquadManager, vtable 0x00929d40: slot 0x74 sets it, 0x78 reads
// it, 0x64 pops the next applicant), the tools' assets are gathered per
// team and type by 0x005a1440 and fired by 0x005a1270 / 0x005a0e50, the UAV
// and the satellite scan run on the gameLogic's timers (0x005a23b0,
// 0x005a2450), and the supply drop is 0x0043d6d0.
#include "GameWorld.h"

#include "Physics/MaterialManager.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace dice::hfe::game {

namespace {

bool isStrikeTool(GameWorld::CommanderAbility ability)
{
	return ability == GameWorld::CommanderAbility::OrbitalStrike || ability == GameWorld::CommanderAbility::Artillery;
}

} // namespace

namespace {

float number(const world::ObjectTemplate& t, const char* name, float fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : static_cast<float>(std::atof(it->second.c_str()));
}

int integer(const world::ObjectTemplate& t, const char* name, int fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : std::atoi(it->second.c_str());
}

bool sameName(const std::string& a, const std::string& b)
{
	const world::CaseInsensitiveLess less;
	return !less(a, b) && !less(b, a);
}

// rcType (0x004daf74's names; the property also takes the number):
// RCArtillery 1, RCSatellite 2, RCUav 3, RCOrbitalStrike 4. The others
// (turning, titans, consoles) are no commander's tools.
bool abilityOfRcType(const std::string& type, GameWorld::CommanderAbility& ability)
{
	using A = GameWorld::CommanderAbility;
	if (sameName(type, "RCArtillery") || type == "1") {
		ability = A::Artillery;
	} else if (sameName(type, "RCSatellite") || type == "2") {
		ability = A::Satellite;
	} else if (sameName(type, "RCUav") || type == "3") {
		ability = A::Uav;
	} else if (sameName(type, "RCOrbitalStrike") || type == "4") {
		ability = A::OrbitalStrike;
	} else {
		return false;
	}
	return true;
}

} // namespace

// sh_setEnableCommander posts event 0x47 (0x00568640); the game modes
// enable it, squad deathmatch (gpm_sl) doesn't. Disabled, the teams lose
// their commanders.
void GameWorld::setCommanderEnabled(bool enabled)
{
	if (!enabled) {
		for (int team = 1; team <= 2; ++team) {
			setCommander(team, -1);
			m_commanders[team].applicants.clear();
		}
	}
	m_commanderEnabled = enabled;
}

int GameWorld::commander(int team) const
{
	return team == 1 || team == 2 ? m_commanders[team].commander : -1;
}

// 0x004c8120: the old commander's flag goes (player slot 0x124), the new
// one leaves its squad (0x004c7bb0) and takes it, the clients hear of it
// (event 0x13 kind 3), the applicants are dropped, and the scripts get
// ChangedCommander (event 10: team, old, new).
bool GameWorld::setCommander(int team, int player)
{
	if (team != 1 && team != 2) {
		return false;
	}
	if (player != -1) {
		const Player* p = findPlayer(player);
		if (!m_commanderEnabled || !p || p->team != team) {
			return false;
		}
	}
	CommanderTeam& side = m_commanders[team];
	const int old = side.commander;
	if (old == player) {
		return true;
	}
	side.commander = player;
	if (player != -1) {
		joinSquad(player, 0);
		// 0x004c8120: assignment is broadcast (2/0x21); remaining
		// applicants hear 2/0x22 before their list is cleared.
		for (const int applicant : side.applicants) {
			const Player* p = findPlayer(applicant);
			if (p && !p->ai && applicant != player) {
				m_squadMessages[applicant].push_back({0x22, 0});
			}
		}
		for (const auto& p : m_players) {
			if (!p->ai && p->team == team) m_squadMessages[p->id].push_back({0x21, player});
		}
		side.applicants.clear();
		side.candidate = -1;
		side.pickAt = -1;
	}
	raise("ChangedCommander", {ScriptValue::integer(team), ScriptValue::player(old), ScriptValue::player(player)});
	return true;
}

// The SquadManager's election timings (its constructor 0x004c96c0):
// applications wait 15 s (+0x14) before the best applicant is offered
// command; after a resignation the next is offered it 10 s later (+0x18).
namespace {
constexpr double kApplyPeriod = 15;
constexpr double kAfterResign = 10;
} // namespace

void GameWorld::setPlayerRank(int player, int rank)
{
	if (Player* p = findPlayer(player)) {
		p->rank = rank;
	}
}

// Commander.commanderApply (HudManager slot 0x31c, 0x007d7050; the
// server's Commander event kind 4, SquadManager slot 0x60 → 0x004c7160):
// the player joins the team's applicants. The first application while
// nobody is being offered command starts the apply period (event 7 after
// SquadManager +0x14, 15 s; HUD_COMMANDERAPPLY_TIMETOSTART counts down to
// the round's start meanwhile). The client refuses to send it for 5
// minutes after a mutiny against its player (menu::VoteMessages::
// mayApplyForCommander, 0x007d7050 over player slots 0x140 / 0x148).
// Bots don't apply: AIDLL never calls it (its commander is the team's
// AI, BotManager::command).
void GameWorld::applyForCommander(int player)
{
	const Player* p = findPlayer(player);
	if (!m_commanderEnabled || !p || (p->team != 1 && p->team != 2)) {
		return;
	}
	CommanderTeam& side = m_commanders[p->team];
	if (side.commander == player || side.candidate == player
		|| std::find(side.applicants.begin(), side.applicants.end(), player) != side.applicants.end()) {
		return;
	}
	if (side.candidate == -1 && side.applicants.empty()) {
		side.pickAt = m_time + kApplyPeriod;
	}
	side.applicants.push_back(player);
}

// Event 7 (0x004c5070 through SquadManager slot 0x6c): the best applicant
// (0x004c4fb0: the highest rank, the first of equals) leaves the list and
// is offered command (PostRemote 2/0x23; the HUD queues the question,
// 0x0079e440). One no longer on the team stays the candidate unasked, as
// in the original. The rewrite offers only while the team has no
// commander.
void GameWorld::offerCommand(int team)
{
	CommanderTeam& side = m_commanders[team];
	side.pickAt = -1;
	if (side.commander != -1) {
		return;
	}
	side.candidate = -1;
	auto best = side.applicants.end();
	int bestRank = -2;
	for (auto it = side.applicants.begin(); it != side.applicants.end(); ++it) {
		const Player* p = findPlayer(*it);
		if (p && p->rank > bestRank) {
			bestRank = p->rank;
			best = it;
		}
	}
	if (best == side.applicants.end()) {
		return;
	}
	side.candidate = *best;
	side.applicants.erase(best);
}

// The candidate's answer: kind 0 (SquadManager slot 0x68, 0x004c8c20)
// makes it the commander when it is the one offered; kind 1 (slot 0x6c,
// 0x004c5070) passes the offer to the next applicant at once.
void GameWorld::answerCommanderOffer(int player, bool accept)
{
	for (int team = 1; team <= 2; ++team) {
		CommanderTeam& side = m_commanders[team];
		if (side.candidate != player) {
			continue;
		}
		if (accept) {
			setCommander(team, player);
		} else {
			side.candidate = -1;
			offerCommand(team);
		}
	}
}

// Commander.commanderResign (slot 0x320; the server's kind 2, SquadManager
// slot 0x70 → 0x004c8a60): the commander steps down (PostRemote 0x25) and,
// with applicants waiting, the next is offered command 10 s later
// (SquadManager +0x18). An applicant resigning just leaves the list.
void GameWorld::resignCommander(int player)
{
	for (int team = 1; team <= 2; ++team) {
		CommanderTeam& side = m_commanders[team];
		side.applicants.erase(std::remove(side.applicants.begin(), side.applicants.end(), player), side.applicants.end());
		if (side.commander != player) {
			continue;
		}
		setCommander(team, -1);
		const Player* p = findPlayer(player);
		if (p && !p->ai) m_squadMessages[player].push_back({0x25, player});
		// The resignation HUD handler (0x00757099) uses game slot 0x5c:
		// a server-team voice, not a private confirmation. Send from the
		// authority here so local and joined teammates hear it once.
		radioMessage(-1, 13, "commander_resign", team);
		if (!side.applicants.empty()) {
			side.pickAt = m_time + kAfterResign;
		}
	}
}

// The objects holding a RemoteControlledObject, with their tool, their
// minTimeBetweenActivation and the GenericFireArm beside it (the strikes').
void GameWorld::scanCommanderAssets()
{
	m_assets.clear();
	for (const auto& owned : m_objects.objects()) {
		const world::ObjectTemplate* t = owned->objectTemplate();
		if (!t) {
			continue;
		}
		auto known = m_assetTemplates.find(t);
		if (known == m_assetTemplates.end()) {
			std::vector<CommanderAsset> found;
			std::string fireArm;
			for (const world::ChildTemplate& child : t->children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (c && c->typeName() == "GenericFireArm" && fireArm.empty()) {
					fireArm = c->name();
				}
			}
			for (const world::ChildTemplate& child : t->children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				CommanderAbility ability;
				if (!c || c->typeName() != "RemoteControlledObject") {
					continue;
				}
				const auto type = c->settings().find("rcType");
				if (type != c->settings().end() && abilityOfRcType(type->second, ability)) {
					found.push_back({0, ability, number(*c, "minTimeBetweenActivation", 0), fireArm});
				}
			}
			known = m_assetTemplates.emplace(t, std::move(found)).first;
		}
		for (CommanderAsset asset : known->second) {
			asset.object = owned->id();
			m_assets.push_back(asset);
		}
	}
}

bool GameWorld::isCommanderAsset(uint32_t object) const
{
	return std::any_of(m_assets.begin(), m_assets.end(), [object](const CommanderAsset& a) { return a.object == object; });
}

// An asset of the team for the tool that still stands. 0x005a1440 leaves
// out wrecks (the armour's slot 0x58); the assets can't be destroyed
// (armor.canBeDestroyed 0) but are wrecks with their hit points gone,
// until repaired.
const GameWorld::CommanderAsset* GameWorld::intactAsset(int team, CommanderAbility ability) const
{
	for (const CommanderAsset& asset : m_assets) {
		const world::Object* object = m_objects.find(asset.object);
		const float left = hitPoints(asset.object); // -1 without armour
		if (asset.ability == ability && object && object->team() == team && !object->destroyed() && (left > 0 || left == -1)) {
			return &asset;
		}
	}
	return nullptr;
}

// Recharges:
// - orbital strike and artillery: the largest minTimeBetweenActivation of
//   the team's standing assets (0x005a1440, in ticks); a use is refused
//   while less than that has passed since the last (0x005a1270);
// - UAV: it stays uavTime, then uavReloadTime (0x005a23b0);
// - satellite scan: satelliteScanTime, then satelliteScanReloadTime
//   (0x005a2450);
// - supply drop: "SupplyDrop-Reload-Time" (60 s), less 0.1 (0x0043d6d0).
float GameWorld::commanderRecharge(int team, CommanderAbility ability) const
{
	switch (ability) {
	case CommanderAbility::Uav:
		return commanderSettings.uavTime + commanderSettings.uavReloadTime;
	case CommanderAbility::Satellite:
		return commanderSettings.satelliteScanTime + commanderSettings.satelliteScanReloadTime;
	case CommanderAbility::Supplies:
		return commanderSettings.supplyDropReloadTime - 0.1f;
	default:
		break;
	}
	float recharge = 0;
	for (const CommanderAsset& asset : m_assets) {
		const world::Object* object = m_objects.find(asset.object);
		const float left = hitPoints(asset.object);
		if (asset.ability == ability && object && object->team() == team && !object->destroyed() && (left > 0 || left == -1)) {
			recharge = std::max(recharge, asset.minTimeBetweenActivation);
		}
	}
	return recharge;
}

GameWorld::CommanderAbilityState GameWorld::abilityState(int team, CommanderAbility ability) const
{
	CommanderAbilityState state;
	if (team != 1 && team != 2) {
		return state;
	}
	const CommanderTeam& side = m_commanders[team];
	const int index = static_cast<int>(ability);
	float recharge = commanderRecharge(team, ability);
	double last = side.lastUse[index];
	// A use counts against the recharge it had then.
	if (last > -1e8) {
		recharge = side.minTime[index];
	} else if (isStrikeTool(ability)) {
		// Before the first use: the strike controller (0x005a15c0) starts
		// with its last fire at tick 0 and its launch time 60 ticks, and
		// the tick restarts with the round (gameLogic::reset 0x004ce910).
		// 0x005a1270 refuses while tick < interval - 60 ticks.
		last = m_commanderRoundStart - 2.0;
	} else if (ability == CommanderAbility::Supplies) {
		// The supply manager's last drops start at 0.0 on the game clock
		// (0x0043d4c0); 0x0043d6d0 refuses while less than 59.9 s since.
		last = m_commanderRoundStart;
	}
	if (ability == CommanderAbility::Supplies) {
		state.available = true;
		state.armor = 1;
	} else if (const CommanderAsset* asset = intactAsset(team, ability)) {
		state.available = true;
		state.asset = asset->object;
		const world::Object* object = m_objects.find(asset->object);
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		const float most = t ? number(*t, "armor.maxHitPoints", 0) : 0;
		state.armor = most > 0 ? std::clamp(hitPoints(asset->object) / most, 0.0f, 1.0f) : 1.0f;
	}
	const float since = static_cast<float>(m_time - last);
	state.timeUntilReady = std::max(0.0f, recharge - since);
	state.reloaded = recharge > 0 ? std::clamp(since / recharge, 0.0f, 1.0f) : 1.0f;
	state.ready = state.available && state.timeUntilReady <= 0;
	switch (ability) {
	case CommanderAbility::Uav:
		state.active = since < commanderSettings.uavTime;
		break;
	case CommanderAbility::Satellite:
		state.active = since < commanderSettings.satelliteScanTime;
		if (state.active) {
			state.satelliteSweep = since / commanderSettings.satelliteScanTime;
		}
		break;
	default:
		state.active = std::any_of(m_strikes.begin(), m_strikes.end(),
			[&](const Strike& s) { return s.team == team && s.ability == ability; });
		break;
	}
	return state;
}

namespace {

// The human commander's HUD keeps its own reload timers: EMP 120 s,
// artillery 90 s, supply drop 60 s (0x008f5d30, 0x008f5d10, 0x008f5d50,
// read into the HUD by 0x007ad150). The server and AI keep the asset
// intervals independently. -1: a tool the HUD doesn't time (UAV, scan).
constexpr std::array<float, 3> kInterfaceReload {120, 90, 60};

int interfaceTimer(GameWorld::CommanderAbility ability)
{
	switch (ability) {
	case GameWorld::CommanderAbility::OrbitalStrike: return 0;
	case GameWorld::CommanderAbility::Artillery: return 1;
	case GameWorld::CommanderAbility::Supplies: return 2;
	default: return -1;
	}
}

} // namespace

GameWorld::CommanderAbilityState GameWorld::commanderInterfaceState(int team, CommanderAbility ability) const
{
	CommanderAbilityState state = abilityState(team, ability);
	const int timer = interfaceTimer(ability);
	if ((team == 1 || team == 2) && timer >= 0) {
		const double left = m_commanders[team].interfaceReadyAt[timer] - m_time;
		state.timeUntilReady = static_cast<float>(std::max(0.0, left));
		state.reloaded = std::clamp(1.0f - state.timeUntilReady / kInterfaceReload[timer], 0.0f, 1.0f);
		state.ready = state.available && left <= 0;
	}
	return state;
}

bool GameWorld::useCommanderAbility(int team, CommanderAbility ability, float x, float z)
{
	if (interfaceTimer(ability) >= 0 && commanderInterfaceState(team, ability).timeUntilReady > 0) {
		return false;
	}
	if (!commanderAction(team, ability, x, z)) {
		return false;
	}
	noteCommanderStrikeAccepted(team, ability);
	return true;
}

// The server's success reply (PostRemote HUD 2/0x2b artillery, 2/0x2c EMP,
// 2/0x53 supply drop; 0x00751e6f) starts that tool's timer.
void GameWorld::noteCommanderStrikeAccepted(int team, CommanderAbility ability)
{
	const int timer = interfaceTimer(ability);
	if ((team == 1 || team == 2) && timer >= 0) {
		m_commanders[team].interfaceReadyAt[timer] = m_time + kInterfaceReload[timer];
	}
}

std::string GameWorld::strikeStatusVoice(CommanderAbility ability, bool commander, bool bot, float distance)
{
	if (ability == CommanderAbility::Uav) {
		return bot ? "" : "uav_online"; // 0x007585ee: every human of the team
	}
	if (ability == CommanderAbility::Supplies) { // 0x0075834b: the bot test first, the crate within HUD +0x2ec
		return bot ? "" : commander ? "supplies_dropinitiated" : distance <= 100.0f ? "supplies_incoming" : "";
	}
	const bool artillery = ability == CommanderAbility::Artillery;
	if (commander) {
		return artillery ? "artillery_fire" : "orbbomblaunch";
	}
	if (bot || !(distance <= 100.0f)) { // 0x42c80000
		return {};
	}
	return artillery ? "COMMSL_COMRADIO_artilleryheadsup" : "COMMSL_FSTRIKE_orbbombcondred";
}

// The round plays (gameLogic::reset's restart of the tick, 0x004ce910;
// the HUD's game status 0/1 = 1, 0x0075b7ee -> 0x00753500, starts the
// EMP, artillery and supply timers on every player's commander HUD).
void GameWorld::startCommanderRound()
{
	m_commanderRoundStart = m_time;
	for (int team = 1; team <= 2; ++team) {
		noteCommanderAssigned(team);
	}
}

// Made commander (HUD 2/0x21 for our player, 0x00756e07 -> 0x00756eb7..
// 0x00756ed1): the HUD starts the artillery, supply and EMP timers at once,
// so a new commander begins with all three reloading.
void GameWorld::noteCommanderAssigned(int team)
{
	if (team == 1 || team == 2) {
		for (size_t i = 0; i < kInterfaceReload.size(); ++i) {
			m_commanders[team].interfaceReadyAt[i] = m_time + kInterfaceReload[i];
		}
	}
}

// The server's side of the commander's tool event (vtable 0x0091e42c,
// handler 0x0050ee10): only the team's commander may use them, or the
// game itself (a sender that is no player: AIDLL's IBFCommander, byAi).
// - Orbital strike and artillery: 0x005a11c0 puts the target marker on
//   the ground (the higher of the terrain and the water) and 0x005a0bf0
//   moves the asset's firearm orbitalBombardmentHeight over it; the delay
//   is the firearm's launch delay in whole seconds (0x005c2220: the fire
//   component's slot 300, 0x005f16f0, reads fire.fireLaunchDelay at
//   template +0x1c; rounded as the x87 does, times 30 ticks); then
//   0x005a0e50 fires it straight down (0, -1, 0) for its burst (fire mode
//   7).
// - UAV: the point is kept (0x005a23b0) and the UAV stays uavTime.
// - Satellite scan: it runs satelliteScanTime.
// - Supply drop (0x0043d6d0, 0x0043d510): a supply_crate starts
//   supplyDropHeight above the highest surface in the drop column.
//   It expires supplyDropNumSecsToLive after landing (0x0043d880 from
//   the time 0x0043d9c0 keeps); its parachute goes on contact.
bool GameWorld::commanderAction(int team, CommanderAbility ability, float x, float z, bool byAi)
{
	if ((team != 1 && team != 2) || (m_commanders[team].commander == -1 && !byAi)) {
		return false;
	}
	if (m_assetScan <= 0) {
		scanCommanderAssets();
		m_assetScan = 1;
	}
	const CommanderAbilityState state = abilityState(team, ability);
	if (!state.ready) {
		return false;
	}
	float ground = m_ground.height ? m_ground.height(x, z) : 0.0f;
	if (m_hasWater) {
		ground = std::max(ground, m_waterLevel);
	}
	const physics::Vec3 target {x, ground, z};
	CommanderTeam& side = m_commanders[team];
	const int index = static_cast<int>(ability);
	const CommanderAsset* asset = intactAsset(team, ability);
	// The status to the team (HUD 2/0x2b, 0x2c, 0x29, 0x53); the local player's HUD answers at once.
	const auto notifyTeam = [&](const physics::Vec3& at) {
		m_strikeNotices.push_back({team, ability, at});
		if (m_strikeNotices.size() > 16) {
			m_strikeNotices.erase(m_strikeNotices.begin());
		}
		if (PlayerInfo me; playerInfo(localPlayer(), me) && me.team == team) {
			const world::Object* held = m_objects.find(me.heldVehicle);
			const world::Vec3 from = held ? held->position() : world::Vec3 {};
			const float distance = held ? std::sqrt(physics::lengthSquared(physics::Vec3 {from.x, from.y, from.z} - at)) : INFINITY;
			hearRadio(me.id, 2, strikeStatusVoice(ability, me.commander, me.ai, distance));
		}
	};
	switch (ability) {
	case CommanderAbility::OrbitalStrike:
	case CommanderAbility::Artillery: {
		const world::ObjectTemplate* fireArm = asset ? m_templates.find(asset->fireArm) : nullptr;
		if (!fireArm) {
			return false;
		}
		const float delay = std::nearbyint(number(*fireArm, "fire.fireLaunchDelay", 0));
		const int burst = std::max(1, integer(*fireArm, "fire.burstSize", 1));
		// 0x005a0e50 presses fire (action 7) with no player, input 0x40.
		// That matches the fire component's alt-fire input too: its
		// default is 0x40 (0x005f2b2a). So 0x005c50e0 makes two fire
		// attempts (0x005c5655, 0x005c56a1).
		// - With a launch delay: the first starts the wait (0x005d4e37),
		//   and the second launches at once (0x005d4ebd). The waiting
		//   launch goes too, launchDelay ticks + 1 later (slot 0x14,
		//   0x005d3ab0). The EMP fires twice, 46 ticks apart.
		// - Without one: both launch on the same tick. The orbital
		//   strike gets one extra salvo, then its burst.
		const int launchTicks = static_cast<int>(number(*fireArm, "fire.fireLaunchDelay", 0) * 30);
		const float launchGap = launchTicks > 0 ? (launchTicks + 0.5f) / 30.0f : 0.0f; // fires on tick launchTicks + 1
		m_strikes.push_back({ability, team, target, delay, burst + 1, launchGap});
		m_strikeFire.push_back({fireArm->name(), side.commander, 0, 0, DeviationBuildUp::fromTemplate(*fireArm), asset->object});
		notifyTeam(target); // 0x005a0980
		break;
	}
	case CommanderAbility::Uav:
		side.uavAt = target;
		launchUavDrone(team, target);
		notifyTeam(target); // 0x005a2570
		break;
	case CommanderAbility::Satellite:
		break;
	case CommanderAbility::Supplies: {
		world::ObjectTemplate* crate = m_templates.find("supply_crate");
		if (!crate) {
			return false;
		}
		// It falls from the drop height when it has a body (physics on);
		// without, it comes down by itself (stepCrates).
		// 0x0043d510 traces from y=500 to y=0, then takes the highest
		// of the hit, terrain and water before adding the configured height.
		constexpr float rayHeight = 500.0f;
		float fraction = 1;
		uint32_t hit = 0;
		if (objectRayHit({x, rayHeight, z}, {x, 0, z}, 0, fraction, hit)) {
			ground = std::max(ground, rayHeight * (1 - fraction));
		}
		world::Object* placed = m_objects.create(crate, {x, ground + commanderSettings.supplyDropHeight, z});
		if (!placed) {
			return false;
		}
		placed->setTeam(team);
		const float storage = number(*crate, "sharedStorageSize", 0) + number(*crate, "healStorageSize", 0)
			+ number(*crate, "ammoStorageSize", 0);
		Crate dropped;
		dropped.object = placed->id();
		dropped.team = team;
		dropped.storage = storage;
		dropped.timeLeft = commanderSettings.supplyDropNumSecsToLive;
		dropped.commanderDrop = true;
		m_crates.push_back(std::move(dropped));
		notifyTeam({x, ground + commanderSettings.supplyDropHeight, z}); // 0x0043cf80: the crate's starting point
		break;
	}
	}
	// The recharge it has now counts from now (0x005a1270 keeps the firing
	// tick and refuses until minTimeBetweenActivation has passed).
	side.minTime[index] = commanderRecharge(team, ability);
	side.lastUse[index] = m_time;
	return true;
}

void GameWorld::noteCommanderUse(int team, CommanderAbility ability, float x, float z)
{
	if (team != 1 && team != 2) {
		return;
	}
	if (m_assetScan <= 0) {
		scanCommanderAssets();
		m_assetScan = 1;
	}
	CommanderTeam& side = m_commanders[team];
	const int index = static_cast<int>(ability);
	side.minTime[index] = commanderRecharge(team, ability);
	side.lastUse[index] = m_time;
	if (ability == CommanderAbility::Uav) {
		side.uavAt = {x, terrainHeight(x, z), z};
	}
}

// The UAV's drone (the UAV manager, ctor 0x005a1a00, vtable 0x00967f68).
// The RC object's activation (0x0050eb90) raises ECGameLogicGLUAV; the
// manager (0x005a20a0 -> 0x005a1e40) looks up the template named
// "UAVControlObject" (whatever the asset) and creates its
// uavVehicleTemplate (eu_drone) for the team, unturned, then places it
// (0x005a1a40): R = uavVehicleRadius (40; 0.1 at most 0), N =
// uavVehicleSampleResolution (60), v = uavVehicleSpeed (14). Its turn
// rate is asin(v / (30 R)) x 57.29578 x -0.5263158 (0x00967f6c), in
// radians a second (-0.3518 for 14 m/s on 40 m), so it circles at
// v / |rate| = 39.8 m. The height is the highest of the ground (or the
// water) at the point and along four lines out from it (x +-sqrt((R + 5)^2
// + i), z +-(i / N)(R + 5), i < N: "+ i" as the exe has it), plus
// uavVehicleFlightHeight (70) and gameLogic's extraUAVVehicleFlightHeight.
// It starts at x + R. ECGameLogicGLUAVVehicleCreated follows.
void GameWorld::launchUavDrone(int team, const physics::Vec3& at)
{
	removeUavDrone(team);
	const world::ObjectTemplate* control = m_templates.find("UAVControlObject");
	if (!control) {
		return;
	}
	const auto vehicle = control->settings().find("uavVehicleTemplate");
	world::ObjectTemplate* drone = vehicle == control->settings().end() ? nullptr : m_templates.find(vehicle->second);
	if (!drone) {
		return;
	}
	float radius = number(*control, "uavVehicleRadius", 0);
	if (radius <= 0) {
		radius = 0.1f;
	}
	float samples = number(*control, "uavVehicleSampleResolution", 0);
	if (samples <= 0) {
		samples = 1;
	}
	const float speed = number(*control, "uavVehicleSpeed", 0);
	const float rate = std::asin(std::clamp(speed / (radius * 30), -1.0f, 1.0f)) * 57.29578f * -0.5263158f;
	const auto ground = [this](float x, float z) {
		float h = m_ground.height ? m_ground.height(x, z) : 0.0f;
		return m_hasWater ? std::max(h, m_waterLevel) : h;
	};
	float height = ground(at.x, at.z);
	const float out = radius + 5; // 0x00967a48
	for (const float sx : {1.0f, -1.0f}) {
		for (const float sz : {1.0f, -1.0f}) {
			for (int i = 0; i < static_cast<int>(samples); ++i) {
				const float x = at.x + sx * std::sqrt(out * out + static_cast<float>(i));
				const float z = at.z + sz * (static_cast<float>(i) / samples) * out;
				height = std::max(height, ground(x, z));
			}
		}
	}
	height += number(*control, "uavVehicleFlightHeight", 0) + commanderSettings.extraUAVVehicleFlightHeight;
	world::Object* placed = m_objects.create(drone, {at.x + radius, height, at.z}, {0, 0, 0});
	if (!placed) {
		return;
	}
	placed->setTeam(team);
	if (drone->settings().count("armor.maxHitPoints")) {
		m_hitPoints[placed->id()] = number(*drone, "armor.maxHitPoints", 1000);
	}
	CommanderTeam& side = m_commanders[team];
	side.uavDrone = placed->id();
	side.uavTurnRate = std::fabs(rate);
	side.uavCircle = side.uavTurnRate > 0 ? speed / side.uavTurnRate : 0;
	side.uavCentre = {at.x + radius - side.uavCircle, height, at.z};
	side.uavAngle = 0;
}

// Each game-logic tick (0x004c0da0 -> 0x005a20c0 -> 0x005a1f70) a drone
// is set a yaw rate and its forward x v as its velocity, round the circle
// from +x towards +z. It goes at once, where it flies (0x005a1d90:
// ECGameLogicGLUAVVehicleDestroyed, the object deleted) when the UAV's
// time is up (uavTime) or the team's RCUav assets are wrecked (their hit
// points over their maxima, 0x005a2850; 1 without any), and when it is
// shot down (its armour's wreck message 0x18, slot 64 0x005a2130; see
// destroyVehicle; the team's HUD hears ECHudHEUAVVehicleDestroyed,
// 0x005a1c90). The reveal is round the point either way (0x005a27c0).
void GameWorld::flyUavDrones(float seconds)
{
	for (int team = 1; team <= 2; ++team) {
		CommanderTeam& side = m_commanders[team];
		if (!side.uavDrone) {
			continue;
		}
		world::Object* drone = m_objects.find(side.uavDrone);
		float hp = 0, maxHp = 0;
		bool anyAsset = false;
		for (const CommanderAsset& asset : m_assets) {
			const world::Object* object = m_objects.find(asset.object);
			if (asset.ability != CommanderAbility::Uav || !object || object->team() != team) {
				continue;
			}
			anyAsset = true;
			hp += std::max(0.0f, hitPoints(asset.object));
			maxHp += number(*object->objectTemplate(), "armor.maxHitPoints", 0);
		}
		const bool assetsStand = !anyAsset || maxHp <= 0 || hp > 0;
		if (!drone || !abilityState(team, CommanderAbility::Uav).active || !assetsStand) {
			removeUavDrone(team);
			continue;
		}
		Body* body = findBody(side.uavDrone);
		if (!body && m_files && number(*drone->objectTemplate(), "hasMobilePhysics", 0) != 0) {
			continue; // its node comes at the next addBodies
		}
		// Commander UAVs are excluded from generic physics movement. Advance
		// the world object and its collision body on the same orbit.
		if (drone->destroyed()) {
			removeUavDrone(team);
			continue;
		}
		side.uavAngle += side.uavTurnRate * seconds;
		const float c = std::cos(side.uavAngle), s = std::sin(side.uavAngle);
		const physics::Vec3 at {side.uavCentre.x + side.uavCircle * c, side.uavCentre.y,
			side.uavCentre.z + side.uavCircle * s};
		const float yaw = std::atan2(-s, c) * 57.29578f;
		// The commander supplies the flight motion before the soldier and
		// projectile collision passes. Their meshes use the same pose.
		if (body) {
			const float speed = side.uavCircle * side.uavTurnRate;
			body->lastPosition = body->body.position;
			body->body.position = at;
			body->body.rotation = physics::Mat3::fromYawPitchRoll({yaw, 0, 0});
			body->body.velocity = body->body.averageVelocity = {-s * speed, 0, c * speed};
			body->body.angularVelocity = {0, -side.uavTurnRate, 0};
			body->partsPosed = 0xffffffffu;
		}
		drone->setPosition({at.x, at.y, at.z});
		drone->setRotation({yaw, 0, 0});
	}
}

void GameWorld::removeUavDrone(int team)
{
	CommanderTeam& side = m_commanders[team];
	if (side.uavDrone) {
		m_hitPoints.erase(side.uavDrone);
		m_objects.remove(side.uavDrone);
		side.uavDrone = 0;
	}
}

bool GameWorld::uavArea(int team, physics::Vec3& at, float& radius) const
{
	if (!abilityState(team, CommanderAbility::Uav).active) {
		return false;
	}
	at = m_commanders[team].uavAt;
	radius = commanderSettings.uavRadius;
	return true;
}

bool GameWorld::satelliteScanActive(int team) const { return abilityState(team, CommanderAbility::Satellite).active; }

std::vector<uint32_t> GameWorld::supplyCrates() const
{
	std::vector<uint32_t> objects;
	for (const Crate& crate : m_crates) {
		if (crate.commanderDrop) {
			objects.push_back(crate.object);
		}
	}
	return objects;
}

float GameWorld::supplyCrateAge(uint32_t object) const
{
	for (const Crate& crate : m_crates) {
		if (crate.commanderDrop && crate.object == object) {
			return crate.age;
		}
	}
	return -1;
}

bool GameWorld::supplyStorage(uint32_t object, float& share, int& kind) const
{
	for (const Crate& crate : m_crates) {
		if (crate.object != object) {
			continue;
		}
		const world::Object* placed = m_objects.find(object);
		const world::ObjectTemplate* t = crate.settings ? crate.settings : placed ? placed->objectTemplate() : nullptr;
		if (!t) {
			return false;
		}
		const float most = number(*t, "sharedStorageSize", 0);
		share = most > 0 ? std::clamp(crate.storage / most, 0.0f, 1.0f) : 0.0f;
		kind = number(*t, "healSpeed", 0) > 0 ? 2 : number(*t, "refillAmmoSpeed", 0) > 0 ? 4 : 3;
		return true;
	}
	return false;
}

// One round of a strike's burst: fire.batchSize projectiles (the
// asset's projectileTemplate at its velocity) from orbitalBombardmentHeight
// over the target, straight down (0x005a0e50 hands the firearm the
// direction (0, -1, 0)). The batch spreads by the firearm's
// SimpleDeviationComp (deviation.subProjectileDev, template +0x18 of
// 0x94e2; see below). The ballistic solution 0x005a0750 only turns an artillery
// asset's barrels (mode +0x44 == 1, 0x005a0bf0); it doesn't change the
// shots' direction, so it is left out.
void GameWorld::fireStrike(Strike& strike, StrikeFire& fire)
{
	const world::ObjectTemplate* t = m_templates.find(fire.fireArm);
	if (!t) {
		return;
	}
	const FireArmSettings settings = FireArmSettings::fromTemplate(*t);
	const ProjectileSettings* aimed = projectileFor(settings.projectileTemplate);
	if (!aimed) {
		return;
	}
	// Their seek.targetType TTUnique comes with a FixedTargetComp and a
	// PreDestinedFollowComp: they hold for the fixed point below, not the
	// shooter's aim as the AV missile does; falling straight they reach it.
	std::unique_ptr<ProjectileSettings>& fixed = m_projectileSettings["strike:" + settings.projectileTemplate];
	if (!fixed) {
		fixed = std::make_unique<ProjectileSettings>(*aimed);
		fixed->seek = ProjectileSettings::Seek::None;
	}
	const ProjectileSettings* projectile = fixed.get();
	const int batch = std::max(1, integer(*t, "fire.batchSize", 1));
	const physics::Vec3 from = strike.target + physics::Vec3 {0, commanderSettings.orbitalBombardmentHeight, 0};
	// The firearm's fire (FireComp 0x005f31d0) sends event 0 to its
	// children where 0x005a0bf0 put it: the EMP strike's GroundEffectBundle
	// (GEB_emp_strike, material 28, maxTriggerDistance 2000) looks down from
	// there and starts the ground's effect under the target
	// (e_geb_emp_strike_dirt's rings, dust and shimmer pillar), as the
	// round leaves (ObjectEffects::weaponFiredAt). Once per round of the
	// burst, not per projectile of the batch.
	m_strikeFires.push_back({fire.asset, fire.fireArm, from, strike.salvosLeft == std::max(1, integer(*t, "fire.burstSize", 1)) + 1});
	if (m_strikeFires.size() > 16) {
		m_strikeFires.erase(m_strikeFires.begin());
	}
	// The firing is a GenericFireArm event too (DefaultSoundComp's 3P
	// Fire handler, 0x005dbdc0). StrikeFired is consumed by main.cpp for
	// muzzle/GroundEffectBundles and network replication, so keep the sound
	// event in GameAudio's ordinary weapon queue instead of trying to infer it
	// from that separate effects path.
	// A commander strike is fired by the world, not by the local commander’s
	// first-person weapon component. Keep the asset firearm and world position,
	// but leave player/object unset so GameAudio selects its 3P sound.
	WeaponSoundEvent fireSound {WeaponSoundEvent::Fire, -1, 0, fire.fireArm, from};
	fireSound.fireMode = 0; // SingleFireComp; one Fire3P one-shot per shell.
	fireSound.gun = static_cast<int>(fire.asset); // both sides' strikes at once sound apart
	m_weaponSounds.push_back(std::move(fireSound));
	if (m_weaponSounds.size() > 256) {
		m_weaponSounds.erase(m_weaponSounds.begin(), m_weaponSounds.end() - 256);
	}
	// The batch (0x005c3cb0): round 0 the main one, the rest sub-projectiles
	// (batchSize - 1 of them). Each strays by the deviation component
	// (0x005f5540): normal numbers times subProjectileDev for a sub (kept),
	// minDev with the firing's build-up (DeviationBuildUp: setFireDev, none
	// on the shipped strike firearms) plus the last sub's offset for the
	// main one, x 0.01 x the velocity along the round's up (here +z: it
	// points down) and right; every round adds to the build-up.
	const float subDev = number(*t, "deviation.subProjectileDev", 0);
	const float mainDev = fire.deviation.deviation();
	for (int i = 0; i < batch; ++i) {
		const bool sub = i >= 1;
		float up = 0, right = 0;
		const float deviation = sub ? subDev : mainDev;
		fire.deviation.fired();
		if (deviation > 0.01f) {
			up = m_gaussian.next(m_random);
			right = m_gaussian.next(m_random);
		}
		float scaledUp = up * deviation, scaledRight = right * deviation;
		if (sub) {
			fire.subUp = scaledUp;
			fire.subRight = scaledRight;
		} else {
			scaledUp += fire.subUp;
			scaledRight += fire.subRight;
		}
		Projectile p;
		p.origin = from;
		p.position = from;
		p.velocity = deviateVelocity({0, -settings.velocity, 0}, {1, 0, 0}, {0, 0, 1}, settings.velocity, 1, scaledUp, scaledRight);
		p.settings = projectile;
		p.timeLeft = projectile->timeToLive.sample(m_random);
		p.player = fire.player;
		p.team = strike.team;
		m_projectiles.push_back(p);
	}
}

// Per tick: the assets are looked through once a second; an election
// due offers command; strikes count down and fire their bursts at the
// firearm's rate; crates fall and resupply. The UAV and the satellite
// scan reveal through the server's choice of what each client hears of
// (0x0057dc90's per-client scoping, 0x0057cfb0): while the team's UAV is
// up every player of the team gets the enemies (their control objects:
// the soldier, or the vehicle it rides) within uavRadius of the UAV's
// point, measured in 3-D (0x005a27c0 gives the point, gameLogic slot
// 0x28c the radius); while the scan runs (0x005a2370) the team's
// commander, and only the commander, gets every enemy (radius -1).
void GameWorld::stepCommander(float seconds)
{
	m_assetScan -= seconds;
	if (m_assetScan <= 0) {
		scanCommanderAssets();
		m_assetScan = 1;
	}
	for (int team = 1; team <= 2; ++team) {
		if (m_commanders[team].pickAt >= 0 && m_time >= m_commanders[team].pickAt) {
			offerCommand(team);
		}
	}
	for (size_t i = 0; i < m_strikes.size();) {
		Strike& strike = m_strikes[i];
		m_strikeFire[i].deviation.update(false); // no one holds its trigger
		strike.fireIn -= seconds;
		while (strike.fireIn <= 0 && strike.salvosLeft > 0) {
			fireStrike(strike, m_strikeFire[i]);
			--strike.salvosLeft;
			const world::ObjectTemplate* t = m_templates.find(m_strikeFire[i].fireArm);
			const float rate = t ? number(*t, "fire.roundsPerMinute", 600) : 600;
			if (strike.launchGap >= 0) {
				strike.fireIn = std::exchange(strike.launchGap, -1.0f); // counted from the extra round's tick
			} else {
				strike.fireIn += rate > 0 ? 60.0f / rate : 0.1f;
			}
		}
		if (strike.salvosLeft <= 0) {
			m_strikes.erase(m_strikes.begin() + static_cast<long>(i));
			m_strikeFire.erase(m_strikeFire.begin() + static_cast<long>(i));
		} else {
			++i;
		}
	}
	flyUavDrones(seconds);
	stepCrates(seconds);
}

// A supply crate (SupplyObject supply_crate; the object's update
// 0x005d1710 runs every 0.2 s on timer event 0x1d, 0x005d1900). The
// template (0x005d1940; saved by 0x005d10e0): radius +0x298,
// workOnVehicles +0x2a0, workOnSoldiers +0x2a1 (default 1), healSpeed
// +0x2a8, refillAmmoSpeed +0x2ac, healStorageSize +0x2b4 and
// ammoStorageSize +0x2b8 (-1: none), sharedStorageSize +0x2bc,
// destroyWhenEmptyStorage +0x2cc. Each update, for its team (or every
// team when it has none):
// - every soldier, and with workOnVehicles every vehicle, within the
//   crate's radius plus the target's own radius (0x005d0e80: the 3-D
//   distance between the objects' positions against object slot 0x90 +
//   radius; a soldier's radius is taken as 0 here, a vehicle's as its
//   farthest collision point) is
// - healed or repaired by healSpeed x 0.2 per cent of its maximum hit
//   points (0x005d0970: gameLogic slot 0x108, 0x004bc410/0x004cc380 ->
//   armour slot 0x48 0x00655a00, scaled by the material table's cell for
//   materials 73 and 24, the same for every target), taking that much
//   from the storage when it took any, while the heal storage isn't spent
//   (0x005d0650: healSpeed x 0.2 left in it or the shared storage);
// - and each of its weapons gets refillAmmoSpeed x 0.2 per cent of its
//   whole load (0x005d0b20 → the ammo component's slot 0xa8, 0x005f5110:
//   nrOfMags magazines, or magSize rounds with nrOfMags 1 or -1; the
//   fraction kept on the weapon, FireArm::resupply), the amount taken
//   from the storage while the weapon isn't full.
// With destroyWhenEmptyStorage it goes once both storages are spent.
// Deployed hubs (unl_hub_*_stationary) carry such a SupplyObject child
// (Unl_Hub_Medic_Supply: radius 5, healSpeed 4, sharedStorage 300;
// Unl_Hub_Ammo_Supply: radius 6, refillAmmoSpeed 8, workOnVehicles,
// sharedStorage 500; both destroyWhenEmptyStorage) and work the same way.
// With physics its body comes down under its parachute (supply_parachute's
// Wing lift and supply_ParachuteForceDown's constantForce 5, straight down:
// Body::canopy, Parachutes.cpp), about 7 m/s; without a body it comes down
// at 5 m/s.
// The commander's handling of a mobile SupplyObject's contact (0x0043d9c0,
// from its collision event 0x005d0790 on every contact, server):
// - Met a PlayerControlObject (its template's class 0xc4c2) whose
//   interface 0xc4c5 (0x0042b2f0: it or a parent) says it spawned under
//   3 s ago (slot 0xbc, the time 0x005aeb80 stamps through slot 0xb8;
//   *0x00920bc0 = 3), 0x0043ce80: the crate is removed (0x0043d7c0: out of
//   the drops' list, ObjectManager slot 0xa4). A vehicle spawning onto it
//   clears its spot.
// - Otherwise the supply_parachute among its children (0x006f2f70, by
//   template name) is disabled (its slot 0x54, updateFlags(1, 0),
//   0x006f68f0): it and the canopies under it leave the scene. The first
//   such contact is kept as the landing (0x0043d820 adds (id, now) once),
//   from which 0x0043d880 counts supplyDropNumSecsToLive.
// Nothing else changes: the crate stays a mobile body (no flag of its own
// is set; +0x198, the landed byte, is only sent to the clients,
// 0x005fdf60 / 0x005fe980 -> 0x005ffec0 -> 0x005d0830, which disable the
// parachute the same way). It sleeps at rest and others push it as any
// mobile mesh.
void GameWorld::supplyObjectContact(uint32_t self, uint32_t other)
{
	const auto crate = std::find_if(m_crates.begin(), m_crates.end(), [&](const Crate& c) { return c.object == self; });
	const world::Object* hit = other ? m_objects.find(other) : nullptr;
	const auto spawned = m_abandonment.find(other);
	if (hit && hit->objectTemplate() && sameName(hit->objectTemplate()->typeName(), "PlayerControlObject")
		&& spawned != m_abandonment.end() && m_time - spawned->second.spawnedAt < 3.0) {
		if (crate != m_crates.end()) {
			crate->timeLeft = 0; // stepCrates removes it
		}
		return;
	}
	world::Object* object = m_objects.find(self);
	if (object && !object->childDisabled("supply_parachute")) {
		object->disableChild("supply_parachute");
		if (Body* body = findBody(self)) {
			body->canopy.reset();
		}
	}
	if (crate != m_crates.end()) {
		crate->landed = true;
	}
}

// The supply objects stepCrates would mend `vehicle` at (its team's or no one's, workOnVehicles, healing, its
// vehicleCategory listed): each one's place and its reach for this vehicle (the radius and the body's own).
std::vector<GameWorld::VehicleSupply> GameWorld::vehicleSupplies(uint32_t vehicle) const
{
	std::vector<VehicleSupply> out;
	const Body* body = findBody(vehicle);
	const world::Object* v = m_objects.find(vehicle);
	const world::ObjectTemplate* vt = v ? v->objectTemplate() : nullptr;
	if (!body || !body->vehicle || !vt) {
		return out;
	}
	float own = 0;
	for (const physics::Vec3& point : body->points) {
		own = std::max(own, std::sqrt(physics::lengthSquared(point)));
	}
	const std::string category = std::to_string(vehicleCategory(*vt));
	for (const Crate& crate : m_crates) {
		const world::Object* object = m_objects.find(crate.object);
		const world::ObjectTemplate* t = crate.settings ? crate.settings : object ? object->objectTemplate() : nullptr;
		if (!object || !t || (crate.team != 0 && crate.team != v->team()) || integer(*t, "workOnVehicles", 0) == 0
			|| number(*t, "healSpeed", 0) <= 0) {
			continue;
		}
		if (const auto types = t->settings().find("addVehicleType.list"); types != t->settings().end()) {
			std::istringstream list(types->second);
			bool listed = false;
			for (std::string type; list >> type;) {
				listed = listed || type == category;
			}
			if (!listed) {
				continue;
			}
		}
		const world::Vec3 p = object->position();
		out.push_back({{p.x, p.y, p.z}, number(*t, "radius", 2) + own});
	}
	return out;
}

void GameWorld::stepCrates(float seconds)
{
	constexpr float kTick = 0.2f;
	const float factor = m_materials ? m_materials->damageMod(73, 24) : 1.0f;
	for (auto it = m_crates.begin(); it != m_crates.end();) {
		Crate& crate = *it;
		world::Object* object = m_objects.find(crate.object);
		crate.age += seconds;
		if (crate.landed || !crate.commanderDrop) {
			crate.timeLeft -= seconds; // a drop's from its landing (0x0043d880)
		}
		if (!object || object->destroyed() || crate.timeLeft <= 0) {
			if (object) {
				m_objects.remove(crate.object);
			}
			it = m_crates.erase(it);
			continue;
		}
		const world::ObjectTemplate* t = crate.settings ? crate.settings : object->objectTemplate();
		world::Vec3 p = object->position();
		if (!findBody(crate.object) && !crate.carried) {
			const float ground = m_ground.height ? m_ground.height(p.x, p.z) : 0.0f;
			if (p.y > ground) {
				p.y = std::max(ground, p.y - 5.0f * seconds);
				object->setPosition(p);
				if (p.y <= ground) {
					supplyObjectContact(crate.object, 0); // down: as a body's ground contact (collisionEvent)
				}
			}
		}
		crate.tick -= seconds;
		if (crate.tick > 0) {
			++it;
			continue;
		}
		crate.tick += kTick;
		const physics::Vec3 at {p.x, p.y, p.z};
		if (crate.teamFromClosestCP) {
			// 0x005d1710 -> 0x005d0f20: the nearest control point's team.
			float best = 9999;
			int team = 0;
			for (const ControlPoint& point : m_controlPoints) {
				const world::Vec3 q = point.object ? point.object->position() : world::Vec3 {};
				const float d = std::sqrt(physics::lengthSquared(physics::Vec3 {q.x, q.y, q.z} - at));
				if (point.object && d < best) {
					best = d;
					team = point.team;
				}
			}
			crate.team = team;
			object->setTeam(team);
		}
		const float radius = t ? number(*t, "radius", 2) : 2;
		const float heal = (t ? number(*t, "healSpeed", 0) : 0) * kTick;
		const float ammo = (t ? number(*t, "refillAmmoSpeed", 0) : 0) * kTick;
		// The heal storage is spent once less than a heal is left in it
		// and in the shared storage (the crate's own two are 0).
		const auto healSpent = [&] { return crate.storage < heal; };
		int giver = -1;
		for (const Supply& supply : m_supplies) {
			if (supply.object == crate.object && supply.crate) {
				giver = supply.owner;
			}
		}
		const auto mend = [&](uint32_t target, const world::ObjectTemplate* tt) {
			const float left = hitPoints(target);
			const float most = tt ? number(*tt, "armor.maxHitPoints", left) : left;
			if (heal <= 0 || healSpent() || left < 0 || left >= most || !repairable(target)) {
				return;
			}
			// gameLogic slot 0x108 (0x004bc410) -> the armour's slot 0x48
			// (0x00655a00): per cent of the maximum. Out of a wreck it
			// raises the object's onRepairEvent (healHitPoints) with the
			// repairer 0x005d0880 gives: a hub's thrower (its parent of
			// class 0x9539), none for the commander's crate (scoringCommon's
			// handlers check for one).
			healHitPoints(target, left + heal * factor * 0.01f * most, most, giver);
			crate.storage -= heal;
		};
		// 0x005d0b20 -> the ammo's slot 0xa8 (FireArm::resupply). A weapon
		// that took ammo stamps its user's ammo tick with the flag clear
		// (player slot 0x260(now, 0), 0x005f5256): no ability-bar icon, but
		// the receiver's kit plays its ammoSound (0x007a1c30); retail's
		// haptics key item_resupply (bf2142haptics.dll) is the other cue.
		const auto refill = [&](FireArm* weapon, Player* user) {
			if (!weapon || ammo <= 0 || crate.storage <= 0 || !weapon->resupply(ammo, m_ticks)) {
				return;
			}
			crate.storage -= ammo;
			if (user) {
				user->gaveAmmo = false;
				user->gaveAmmoTick = static_cast<int64_t>(m_ticks);
			}
		};
		const bool soldiers = !t || integer(*t, "workOnSoldiers", 1) != 0;
		for (const auto& owned : m_players) {
			Player& target = *owned;
			if (!soldiers || !target.alive || target.vehicle || (crate.team != 0 && target.team != crate.team)) {
				continue;
			}
			const world::Object* soldier = m_objects.find(target.object);
			if (!soldier) {
				continue;
			}
			const world::Vec3 sp = soldier->position();
			if (physics::lengthSquared(physics::Vec3 {sp.x, sp.y, sp.z} - at) > radius * radius) {
				continue;
			}
			mend(target.object, soldier->objectTemplate());
			refill(target.weapon.get(), &target);
			for (Player::Carried& carried : target.carried) {
				refill(carried.weapon.get(), &target);
			}
		}
		if (t && integer(*t, "workOnVehicles", 0) != 0) {
			for (Body& body : m_bodies) {
				const world::Object* vehicle = m_objects.find(body.object);
				const world::ObjectTemplate* vt = vehicle ? vehicle->objectTemplate() : nullptr;
				if (!body.vehicle || body.wreckTime >= 0 || !vt || (crate.team != 0 && vehicle->team() != crate.team)) {
					continue;
				}
				// addVehicleType (0x005d1710 reads each vehicle's type through its
				// template's interface 0xc4c4, slot 0x24: 0x0059d880, the
				// template's +0x3d0, which ObjectTemplate.vehicleCategory sets
				// through slot 0x20, 0x00504086 / 0x0059d870): its
				// vehicleCategory (the Titans' 3, VCHelicopter, for heliRepairRearm).
				if (const auto types = t->settings().find("addVehicleType.list"); types != t->settings().end()) {
					const std::string category = std::to_string(vehicleCategory(*vt));
					std::istringstream list(types->second);
					bool listed = false;
					for (std::string type; list >> type;) {
						listed = listed || type == category;
					}
					if (!listed) {
						continue;
					}
				}
				float own = 0; // the body's radius: its farthest collision point
				for (const physics::Vec3& point : body.points) {
					own = std::max(own, std::sqrt(physics::lengthSquared(point)));
				}
				const float reach = radius + own;
				if (physics::lengthSquared(body.body.position - at) > reach * reach) {
					continue;
				}
				mend(body.object, vt);
				for (size_t g = 0; g < body.guns.size(); ++g) {
					// guns[g] is seat g's
					Player* user = g < body.occupants.size() ? findPlayer(body.occupants[g]) : nullptr;
					refill(body.guns[g].weapon.get(), user);
					for (Body::Arm& arm : body.guns[g].arms) {
						refill(arm.weapon.get(), user);
					}
				}
			}
		}
		if (crate.storage <= 0 && t && integer(*t, "destroyWhenEmptyStorage", 0) != 0) {
			m_objects.remove(crate.object);
			it = m_crates.erase(it);
			continue;
		}
		++it;
	}
}

// The commander's order (Commander.sendOrder; SquadManager slot 0x4c,
// 0x004c5530 → the squad's commander order, 0x004c3e40): the commander
// hears HUD_HUD_SQUAD_ORDER_SENT_SQUAD (PostRemote 0x1b), the squad's
// leader HUD_HUD_SQUAD_RECIEVED_NEW_ORDER_COMMANDER (0x1a) and answers it.
bool GameWorld::issueOrder(int team, int squad, OrderType type, float x, float z, int from, uint32_t object)
{
	if ((team != 1 && team != 2) || squadMembers(team, squad).empty()) {
		return false;
	}
	if (from != -1 && from != commander(team)) {
		return false;
	}
	const auto key = std::make_pair(team, squad);
	if (type == OrderType::None) {
		m_orders.erase(key);
		return true;
	}
	SquadOrder order;
	order.type = type;
	order.position = {x, m_ground.height ? m_ground.height(x, z) : 0.0f, z};
	if (const world::Object* target = object ? m_objects.find(object) : nullptr) {
		order.object = object;
		order.position = {target->position().x, target->position().y, target->position().z};
	}
	order.fromCommander = true;
	order.serial = ++m_orderSerial;
	m_orders[key] = order;
	return true;
}

// Commander.commRoseAccept: the squad leader takes the order, or turns it
// down: 0x004c2f60 sets the order's accepted flag and its valid flag to
// the answer, so a refused order goes.
void GameWorld::acceptOrder(int player, bool accept)
{
	const Player* p = findPlayer(player);
	if (!p || !p->squadLeader) {
		return;
	}
	const auto it = m_orders.find({p->team, p->squad});
	if (it == m_orders.end()) {
		return;
	}
	if (accept) {
		it->second.accepted = true;
	} else {
		m_orders.erase(it);
	}
}

void GameWorld::answerOrder(int player, bool yes)
{
	const Player* p = findPlayer(player);
	if (!p || !p->squadLeader) {
		return;
	}
	const auto it = m_orders.find({p->team, p->squad});
	if (it == m_orders.end()) {
		return;
	}
	if (yes) {
		issueSquadLeaderOrder(player, it->second.type, it->second.position.x, it->second.position.z, it->second.object);
	}
	m_orders.erase(it);
}

const GameWorld::SquadOrder* GameWorld::squadOrder(int team, int squad) const
{
	const auto it = m_orders.find({team, squad});
	return it != m_orders.end() && !squadMembers(team, squad).empty() ? &it->second : nullptr;
}

// SquadLeader.sendOrder (SquadManager slot 0x48, 0x004c5360 → the
// squad's leader order, 0x004c3d90): the leader orders his own squad; the
// HUD sends it accepted (its +0x2b0 set before the send, 0x007d6ab0); the
// members hear HUD_HUD_SQUAD_RECIEVED_NEW_ORDER_SQUADLEADER (0x17), the
// leader HUD_HUD_SQUAD_ORDER_SENT_MEMBERS (0x1c). None drops it.
bool GameWorld::issueSquadLeaderOrder(int player, OrderType type, float x, float z, uint32_t object)
{
	const Player* p = findPlayer(player);
	if (!p || !p->squadLeader || p->squad == 0 || (p->team != 1 && p->team != 2)) {
		return false;
	}
	const auto key = std::make_pair(p->team, p->squad);
	if (type == OrderType::None) {
		m_leaderOrders.erase(key);
		return true;
	}
	SquadOrder order;
	order.type = type;
	order.position = {x, m_ground.height ? m_ground.height(x, z) : 0.0f, z};
	if (const world::Object* target = object ? m_objects.find(object) : nullptr) {
		order.object = object;
		order.position = {target->position().x, target->position().y, target->position().z};
	}
	order.fromCommander = false;
	order.accepted = true;
	m_leaderOrders[key] = order;
	return true;
}

const GameWorld::SquadOrder* GameWorld::squadLeaderOrder(int team, int squad) const
{
	const auto it = m_leaderOrders.find({team, squad});
	return it != m_leaderOrders.end() && !squadMembers(team, squad).empty() ? &it->second : nullptr;
}

} // namespace dice::hfe::game
