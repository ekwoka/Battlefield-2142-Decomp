#include "RemoteWorld.h"

#include "PlayerAuth.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace dice::hfe::net {

namespace {

// Drops the entries whose end tick has passed, so a long round's reports
// don't pile up in the maps that time them.
template <typename Map> void dropExpired(Map& until, uint32_t tick)
{
	for (auto it = until.begin(); it != until.end();) {
		it = it->second <= tick ? until.erase(it) : std::next(it);
	}
}

} // namespace

RemotePlayer& RemoteWorld::playerSlot(int id)
{
	const auto [it, made] = m_players.try_emplace(id);
	RemotePlayer& p = it->second;
	p.id = id;
	if (made) {
		p.created = m_playersMade++;
	}
	return p;
}

void RemoteWorld::clear()
{
	m_objects.clear();
	m_hidden.clear();
	m_destroyedSinceBlock.clear();
	m_stuck.clear();
	m_players.clear();
	m_objectHints.clear();
	m_playerGhosts.clear();
	m_localPlayer = -1;
	m_hasControl = false;
	m_controlInLastBlock = m_controlStateValid = m_recordStateValid = false;
	m_ghostParts.clear();
	m_gameState = 0;
	m_fieldUnlockCredits = 0;
	m_squadOrderPoints = m_squadOrderMax = 0;
	m_squadOrderBar = false;
	m_ownedUnlockMasks = m_fieldUnlockMasks = m_previousUnlockMasks = {};
	m_roundStarted = false;
	m_round = {};
	m_roundEnded = false;
	m_endOfRound = {};
	m_levels = 0;
	m_level = {};
	m_levelChanges.clear();
	m_dataBlocks.clear();
	m_inData = m_inString = false;
	m_teamState = {};
	m_spawnGroups.clear();
	m_spawnGroupCreatedAfterTick.clear();
	m_spawnGroupLatestStateTick.clear();
	m_spawnGroupRetiredAtTick.clear();
	m_requests.clear();
	m_orders.clear();
	m_orderStates.clear();
	m_radar.clear();
	m_radarVehicles.clear();
	m_squadReports.clear();
}

void RemoteWorld::setTerrainBounds(float originX, float originZ, float sizeX, float sizeZ)
{
	m_terrainOriginX = originX;
	m_terrainOriginZ = originZ;
	m_terrainSizeX = sizeX;
	m_terrainSizeZ = sizeZ;
	for (auto& [id, group] : m_spawnGroups) {
		(void)id;
		group.position.x = m_terrainOriginX + static_cast<float>(group.mapX & 0xff) / 255.0f * m_terrainSizeX;
		group.position.y = 0;
		group.position.z = m_terrainOriginZ + static_cast<float>(group.mapZ & 0xff) / 255.0f * m_terrainSizeZ;
	}
}

std::vector<RemoteWorld::SquadRequest> RemoteWorld::squadRequests(int team) const
{
	std::vector<SquadRequest> out;
	for (const auto& [key, kinds] : m_requests) {
		for (const auto& request : kinds) {
			if (request && (team == 0 || key.first == team)) {
				out.push_back(*request);
			}
		}
	}
	return out;
}

std::vector<RemoteWorld::SquadOrder> RemoteWorld::squadOrders(int team) const
{
	std::vector<SquadOrder> out;
	for (const auto& [key, order] : m_orders) {
		if (team == 0 || std::get<0>(key) == team) {
			out.push_back(order);
		}
	}
	return out;
}

const RemoteWorld::SquadOrder* RemoteWorld::squadOrder(int team, int squad, int store) const
{
	const auto it = m_orders.find({team, squad, store});
	return it == m_orders.end() ? nullptr : &it->second;
}

void RemoteWorld::applyDataBlock(const DataBlockChunk& chunk)
{
	// 0x0050a330 hands both parts to the client's transfer (0x00643510).
	if (chunk.start) {
		m_inData = true;
		m_dataType = chunk.type;
		m_dataSize = chunk.size;
		m_dataBuffer.clear();
		if (m_dataSize == 0) {
			m_dataBlocks[m_dataType].clear();
			m_inData = false;
			if (m_dataType == 2) {
				onLevel({});
			}
		}
		return;
	}
	if (!m_inData) {
		return;
	}
	m_dataBuffer += chunk.bytes;
	if (m_dataBuffer.size() >= m_dataSize) {
		m_dataBuffer.resize(m_dataSize);
		m_dataBlocks[m_dataType] = m_dataBuffer;
		m_inData = false;
		if (m_dataType == 2) {
			onLevel(m_dataBuffer);
		}
		if (m_dataType == kRconFeedbackBlock) {
			m_consoleLines.push_back(m_dataBuffer + "\n");
		}
		if (m_dataType == 9) {
			m_newDemoNotice = true;
		}
	}
}

void RemoteWorld::applyStringBlock(const DataBlockChunk& chunk)
{
	// 0x00643060 starts a block of `size` bytes, 0x006430c0 fills it.
	if (chunk.start) {
		m_inString = true;
		m_stringSize = chunk.size;
		m_stringBuffer.clear();
		return;
	}
	if (!m_inString) {
		return;
	}
	m_stringBuffer += chunk.bytes;
	if (m_stringBuffer.size() >= m_stringSize) {
		m_stringBuffer.resize(m_stringSize);
		m_inString = false;
		ChatMessage message;
		if (decodeChat(m_stringBuffer, message)) {
			m_chat.push_back({message.player, message.channel, message.source, message.text});
		}
	}
}

void RemoteWorld::applyPythonCommand(const PythonCommandInfo& info)
{
	// 0x00511ba0: type 100 messages are kills, arguments (kind, victim,
	// attacker, ...); kind 2 is told to the victim, 0 and 1 to the attacker
	// (HUD message 0x46). The kill line comes from KilledBy (0x0050d520).
	if (info.type != 100 || info.args.size() < 3) {
		return;
	}
	KillReport report;
	report.victim = info.args[1];
	report.attacker = info.args[2];
	if (auto it = m_players.find(report.victim); it != m_players.end()) {
		++it->second.deaths;
		it->second.alive = false;
	}
	if (report.attacker != report.victim) {
		if (auto it = m_players.find(report.attacker); it != m_players.end()) {
			++it->second.kills;
		}
	}
}

bool RemoteWorld::apply(const GameEvent& event)
{
	switch (event.type) {
	case kEvCreatePlayer: {
		CreatePlayerInfo info;
		if (!parseCreatePlayer(event, info)) {
			return false;
		}
		RemotePlayer& p = playerSlot(info.id);
		p.name = info.name;
		p.team = info.team;
		p.local = !info.remote;
		p.ai = info.remote && info.ai;
		p.profileId = info.profileId;
		p.spectator = info.flag2;
		if (info.object != 0) {
			p.networkableGhost = info.object; // 0x0050a8c0 registers the player's networkable under it
			m_playerGhosts[info.object] = info.id;
		}
		if (p.local) {
			m_localPlayer = info.id;
		}
		return true;
	}
	case kEvJoinAsSpectator: { // 0x00514260: the player's slot 0x3b8 with the flag
		JoinAsSpectatorInfo info;
		if (!parseJoinAsSpectator(event, info)) {
			return false;
		}
		if (auto it = m_players.find(info.player); it != m_players.end()) {
			it->second.spectator = info.spectator;
		}
		return true;
	}
	case kEvDestroyPlayer:
		if (auto it = m_players.find(event.i(0)); it != m_players.end()) {
			m_playerGhosts.erase(it->second.networkableGhost);
		}
		m_players.erase(event.i(0));
		if (event.i(0) == m_localPlayer) {
			m_localPlayer = -1;
		}
		return true;
	case kEvChangePlayerName:
		if (auto it = m_players.find(event.i(0)); it != m_players.end()) {
			const std::string& name = event.text(0);
			it->second.name = name.substr(0, name.find('\0'));
		}
		return true;
	case kEvCreateObject: {
		CreateObjectInfo info;
		if (!parseCreateObject(event, info)) {
			return false;
		}
		// 0x0050b450: an object of one ghost per PlayerControlObject of its
		// tree (0x0067c690), numbered from `ghost`. The server's CreateObject
		// always says one (0x0050b0f0 sets +0x30 to 1, from 0x004ab8a0 and
		// the late-join replay alike) with the root's place and rotation:
		// the client makes the tree there and registers every ghost of it
		// from that id (0x004b3f70 -> 0x0067d3d0). A count over 1 makes
		// each ghost at the origin (never sent by the exe's server).
		const std::vector<GhostPartLayout>* layout = ghostLayout(info.templateId);
		const auto shared = layout ? m_layouts[info.templateId] : nullptr;
		const uint32_t count = info.count == 1 && layout && !layout->empty()
			? static_cast<uint32_t>(layout->size())
			: info.count;
		std::vector<uint16_t> seats;
		for (uint32_t n = 0; n < count; ++n) {
			const uint16_t ghost = static_cast<uint16_t>(info.ghost + n);
			RemoteObject& o = m_objects[ghost];
			o = {};
			o.ghost = ghost;
			o.rootGhost = info.ghost;
			o.part = static_cast<int>(n);
			o.templateId = info.templateId;
			o.team = info.team;
			o.hasPosition = info.hasPosition;
			o.position = info.position;
			o.rotation = info.rotation;
			m_objectHints.erase(ghost);
			m_ghostParts.erase(ghost);
			if (layout && n < layout->size()) {
				const GhostPartLayout& part = (*layout)[n];
				o.templateId = part.templateId;
				o.kind = part.groups.empty() ? NetworkableKind::Unknown : part.groups.front().hints.kind;
				for (const GhostNodeLayout& node : part.nodes) {
					RemotePart p;
					p.name = node.name;
					p.templateId = node.templateId;
					p.parent = node.parent;
					p.kind = node.kind;
					p.group = node.group;
					o.parts.push_back(std::move(p));
				}
				m_ghostParts[ghost] = {shared, n};
			} else if (m_hints && !layout) {
				NetworkableHints hints = m_hints(info.templateId);
				o.kind = hints.kind;
				m_objectHints[ghost] = hints;
			}
			o.templateName = m_resolver ? m_resolver(o.templateId) : std::string();
			if (n > 0) {
				seats.push_back(ghost);
			}
		}
		if (onProblem && (m_resolver || m_ghostTemplates) && !layout
			&& (!m_resolver || m_resolver(info.templateId).empty())) {
			onProblem("unknown template", "CreateObject of template id " + std::to_string(info.templateId) + " (ghost "
				+ std::to_string(info.ghost) + ", " + std::to_string(info.count) + " ghosts)");
		} else if (onProblem && layout && info.count > 1 && layout->size() != info.count) {
			onProblem("ghost count", "CreateObject of " + std::string(m_resolver ? m_resolver(info.templateId) : "")
				+ " (template id " + std::to_string(info.templateId) + ") says " + std::to_string(info.count)
				+ " ghosts, its layout has " + std::to_string(layout->size()));
		}
		if (count > 0) {
			m_objects[info.ghost].seats = seats;
		}
		return true;
	}
	case kEvArtillery: { // kind 2 from the server (0x0050eeb0); kind 1 is a client's use
		StrikeFireInfo info;
		if (!parseStrikeFire(event, info)) {
			return false;
		}
		m_strikeFires.push_back(info);
		if (m_strikeFires.size() > 16) {
			m_strikeFires.erase(m_strikeFires.begin());
		}
		return true;
	}
	case kEvStickyProjectile: {
		StickyProjectileInfo info;
		if (!parseStickyProjectile(event, info) || !info.projectile) {
			return false;
		}
		m_stuck[info.projectile] = info;
		return true;
	}
	case kEvCreateKit: {
		CreateKitInfo info;
		if (!parseCreateKit(event, info)) {
			return false;
		}
		RemoteObject& o = m_objects[info.ghost];
		o = {};
		o.ghost = info.ghost;
		o.templateId = info.templateId;
		o.templateName = m_resolver ? m_resolver(info.templateId) : std::string();
		o.kit = true;
		o.hasPosition = true;
		o.position = info.position;
		o.kind = NetworkableKind::Kit;
		NetworkableHints kit;
		kit.kind = NetworkableKind::Kit;
		m_objectHints[o.ghost] = kit;
		return true;
	}
	case kEvDestroyObject: {
		// The root's ghost takes its seats' with it.
		const uint16_t ghost = static_cast<uint16_t>(event.u(0));
		std::vector<uint16_t> gone {ghost};
		if (auto it = m_objects.find(ghost); it != m_objects.end() && it->second.rootGhost == ghost) {
			gone.insert(gone.end(), it->second.seats.begin(), it->second.seats.end());
		}
		for (uint16_t g : gone) {
			if (m_objects.count(g) || m_hidden.count(g)) {
				m_destroyedSinceBlock.insert(g);
			}
			m_objects.erase(g);
			m_hidden.erase(g);
			m_stuck.erase(g);
			m_objectHints.erase(g);
			m_ghostParts.erase(g);
		}
		return true;
	}
	case kEvEnterVehicle: { // 0x0050b850: the player, the ghost of the control object taken, a bit
		// A retail server sends one at every spawn for the soldier itself
		// (the soldier is the player's control object on foot; T4: 48 with
		// the bit 1, each the ghost HandlePickup then names the soldier, the
		// seats' 10 with 0). That is no seat: the player is on foot.
		const uint16_t ghost = static_cast<uint16_t>(event.u(1));
		const auto entered = m_objects.find(ghost);
		const bool onFoot = (entered != m_objects.end() && entered->second.kind == NetworkableKind::Soldier)
			|| event.u(2) == 1;
		if (auto it = m_players.find(event.i(0)); it != m_players.end()) {
			if (auto old = m_objects.find(it->second.vehicleGhost); old != m_objects.end() && old->second.occupant == event.i(0)) {
				old->second.occupant = -1;
				old->second.hasOccupantState = false;
			}
			it->second.vehicleGhost = onFoot ? 0 : ghost;
		}
		if (!onFoot && entered != m_objects.end()) {
			entered->second.occupant = event.i(0);
		}
		return true;
	}
	case kEvExitVehicle:
		if (auto it = m_players.find(event.i(0)); it != m_players.end()) {
			if (auto seat = m_objects.find(it->second.vehicleGhost); seat != m_objects.end() && seat->second.occupant == event.i(0)) {
				seat->second.occupant = -1;
				seat->second.hasOccupantState = false;
			}
			it->second.vehicleGhost = 0;
		}
		return true;
	case kEvHandlePickup: // 0x0050bfd0: the game logic's slot 60 (the kit, the player, the soldier)
	case kEvHandleDrop:   // 0x0050c1c0: slot 61, then the kit moves to the position
		// (player 8, kit 16, soldier 16): the soldier is the one asked for
		// interface 0xc49d (0x004bb350; the soldier's QueryInterface
		// 0x00585af0 answers it at +0x188), the kit's template is checked
		// for Kit (0x9496).
		if (auto it = m_players.find(event.i(0)); it != m_players.end()) {
			it->second.soldierGhost = static_cast<uint16_t>(event.u(2));
			it->second.kitGhost = event.type == kEvHandlePickup ? static_cast<uint16_t>(event.u(1)) : 0;
			if (event.type == kEvHandlePickup) {
				it->second.alive = true;
			}
		}
		if (event.type == kEvHandleDrop) {
			if (auto it = m_objects.find(static_cast<uint16_t>(event.u(1))); it != m_objects.end()) {
				it->second.position = event.vec(3);
				it->second.hasPosition = true;
			}
		}
		return true;
	case kEvDataBlock: {
		DataBlockChunk chunk;
		if (parseDataBlock(event, chunk)) {
			applyDataBlock(chunk);
		}
		return true;
	}
	case kEvStringBlock: {
		DataBlockChunk chunk;
		if (parseStringBlock(event, chunk)) {
			applyStringBlock(chunk);
		}
		return true;
	}
	case kEvPostRemote: {
		PostRemoteInfo info;
		if (!parsePostRemote(event, info)) {
			return false;
		}
		bool progress = false;
		double points = 0;
		if (parseSquadOrderPoints(info, progress, points)) {
			// 0x007a2100 case 0x56: points (flag 1) are kept; a maximum of
			// -1 or less hides the bar, any other shows it and is kept.
			if (progress) {
				m_squadOrderPoints = points;
			} else if (points <= -1) {
				m_squadOrderBar = false;
			} else {
				m_squadOrderBar = true;
				m_squadOrderMax = points;
			}
		}
		if (info.category == 2 && info.id == 0x19 && info.payload.size() >= 12) {
			m_orderStates[info.payloadInt(0)] = info.payloadInt(2);
		}
		if (info.category == kMsgGameCategory && info.id == 1) {
			m_gameState = static_cast<uint32_t>(info.payloadInt());
		}
		// PlayerSpawned / PlayerDead name their player (0x004b6630 cases 9
		// and 10: the payload's first int is the id the player manager's
		// slot 0x20 looks up; 9 sets that player's slot 0x70(1)): a server
		// tells every client of every spawn, the bots' included.
		if (info.category == kMsgNetworkCategory && (info.id == kNePlayerSpawned || info.id == kNePlayerDead)
			&& info.payload.size() >= 4) {
			if (auto it = m_players.find(info.payloadInt()); it != m_players.end()) {
				it->second.alive = info.id == kNePlayerSpawned;
			}
		}
		// A radio spot (the minimap node's case 0x2e, 0x00791faa): the
		// spotted object, when not our team's, is listed for 12 s (the map's
		// +0xac8): an enemy's soldier as that player, else as a vehicle.
		SpottedInfo spot;
		if (info.category == 2 && info.id == 0x2e && parseSpottedPayload(info.payload, info.id, spot) && spot.spotted) {
			const auto local = m_players.find(m_localPlayer);
			const int ourTeam = local != m_players.end() ? local->second.team : 0;
			const uint32_t until = m_tick + 12 * 30;
			dropExpired(m_radar, m_tick);
			dropExpired(m_radarVehicles, m_tick);
			bool soldier = false;
			for (const auto& [id, p] : m_players) {
				if (p.soldierGhost == spot.spotted) {
					soldier = true;
					if (p.team != ourTeam) {
						m_radar[id] = std::max(m_radar[id], until);
					}
				}
			}
			if (!soldier && static_cast<int>(spot.team) == ourTeam) {
				uint32_t& vehicleUntil = m_radarVehicles[static_cast<uint16_t>(spot.spotted)];
				vehicleUntil = std::max(vehicleUntil, until);
			}
		}
		m_messages.push_back(info);
		return true;
	}
	case kEvKilledBy: {
		KilledByInfo info;
		if (!parseKilledBy(event, info)) {
			return false;
		}
		KillReport report;
		report.victim = info.victim;
		report.attacker = info.hasAttacker ? info.attacker : -1;
		report.weapon = info.armorValue;
		report.from = info.position;
		report.vehicleTemplate = info.value2;
		report.weaponTemplate = info.value1;
		m_kills.push_back(report);
		return true;
	}
	case kEvPythonCommand: {
		PythonCommandInfo info;
		if (parsePythonCommand(event, info)) {
			applyPythonCommand(info);
		}
		return true;
	}
	case kEvUnlock:
		if (event.i(1) == m_localPlayer && event.values.size() == m_ownedUnlockMasks.size() + 2) {
			m_previousUnlockMasks = m_ownedUnlockMasks;
			for (size_t i = 0; i < m_ownedUnlockMasks.size(); ++i) {
				m_ownedUnlockMasks[i] = static_cast<uint8_t>(event.u(i + 2));
				m_fieldUnlockMasks[i] &= m_ownedUnlockMasks[i];
			}
		}
		return true;
	case kEvFieldUnlock:
		if (event.i(1) == m_localPlayer && event.values.size() >= 3) {
			m_fieldUnlockCredits = event.i(2);
			if (event.u(0) == 1 && event.values.size() == 5 && event.u(3) < 7 && event.u(4) < 4) {
				// The server's owned-mask snapshot precedes the spend acknowledgment.
				for (size_t i = 0; i < m_fieldUnlockMasks.size(); ++i) {
					m_fieldUnlockMasks[i] |= m_ownedUnlockMasks[i] & ~m_previousUnlockMasks[i];
				}
				m_previousUnlockMasks = m_ownedUnlockMasks;
			}
		}
		return true;
	case kEvRank: // 0x0050ce10: kind 1 sets the player's rank (vtable 0x1a8)
		if (auto it = m_players.find(event.i(3)); event.u(0) == 1 && it != m_players.end()) {
			it->second.rank = event.i(1) - 1;
		}
		return true;
	case kEvBeginRound:
		if (m_roundEnded) {
			m_fieldUnlockCredits = 0;
			m_squadOrderPoints = m_squadOrderMax = 0;
			m_squadOrderBar = false;
			for (size_t i = 0; i < m_ownedUnlockMasks.size(); ++i) {
				m_ownedUnlockMasks[i] &= ~m_fieldUnlockMasks[i];
			}
			m_fieldUnlockMasks = {};
			m_previousUnlockMasks = m_ownedUnlockMasks;
		}
		m_round.state = event.u(0);
		m_round.endTick = event.u(1);
		if (event.i(2) >= 0) {
			m_round.playersNeeded = event.i(2);
		}
		m_roundStarted = true;
		m_roundEnded = false;
		return true;
	case kEvEndOfRound:
		m_endOfRound.roundsLeft = event.u(0);
		m_endOfRound.winner = event.u(1);
		m_endOfRound.victoryType = event.u(2);
		m_roundStarted = false;
		m_roundEnded = true;
		return true;
	case kEvKickBan: // 0x0050cec0; the client's handler (0x0050cfd0) posts 2/0x4d for the HUD
		m_kicks.push_back({static_cast<int>(event.u(0)), event.u(1) != 0, event.u(2)});
		return true;
	case kEvCreateSpawnGroup:   // 0x005127f0 → the spawn manager's slot 0x44
	case kEvRemoveSpawnGroup: { // 0x00512970 → slot 0x48
		SpawnGroupInfo info;
		if (!parseSpawnGroup(event, info)) {
			return false;
		}
		if (event.type == kEvCreateSpawnGroup) {
			if (const auto retired = m_spawnGroupRetiredAtTick.find(info.netId); retired != m_spawnGroupRetiredAtTick.end()) {
				m_spawnGroupCreatedAfterTick[info.netId] = retired->second;
				m_spawnGroupRetiredAtTick.erase(retired);
			} else {
				m_spawnGroupCreatedAfterTick.erase(info.netId);
			}
			info.position.x = m_terrainOriginX + static_cast<float>(info.mapX & 0xff) / 255.0f * m_terrainSizeX;
			info.position.y = 0;
			info.position.z = m_terrainOriginZ + static_cast<float>(info.mapZ & 0xff) / 255.0f * m_terrainSizeZ;
			m_spawnGroups[info.id] = info;
		} else {
			const auto found = m_spawnGroups.find(info.id);
			if (found != m_spawnGroups.end() && found->second.netId == info.netId) {
				m_spawnGroups.erase(found);
				m_spawnGroupRetiredAtTick[info.netId] = m_tick;
				m_spawnGroupCreatedAfterTick.erase(info.netId);
			}
		}
		return true;
	}
	case kEvIssueSquadOrder: { // the client's handler 0x0050e4d0: stored, not sent on
		SquadOrderInfo info;
		if (!parseSquadOrder(event, info)) {
			return false;
		}
		if (info.store == 0 || info.store == 1) {
			// The squad's order (slot 0x48) or the commander's to it (0x4c),
			// unanswered until the leader says (the commander's).
			SquadOrder& order = m_orders[{info.team, info.squad, info.store}];
			order = SquadOrder {info.team, info.squad, info.store, info.kind, info.object, info.point(), info.store == 0, ++m_orderSerial};
			return true;
		}
		if (info.store != kSquadOrderStoreRequest) {
			m_unhandled.push_back(event);
			return false;
		}
		// The squad's record keeps one request a kind (0x004c3f20).
		if (info.kind >= 0 && info.kind < 4) {
			auto& slot = m_requests[{info.team, info.squad}][static_cast<size_t>(info.kind)];
			slot = SquadRequest {info.team, info.squad, info.kind, info.object, info.point()};
		}
		return true;
	}
	case kEvSquadRadar: { // 0x00508800; the client's handler 0x00508590
		// The kind, the reporter, the count, the seconds, the players: each
		// enemy on the minimap for the seconds (the minimap DAT_00a20a00's
		// slot 0x20 with the seconds and the enemy flag).
		if (event.values.size() < 4) {
			return false;
		}
		// Each player goes to the minimap with the enemy flag when the
		// report is of kind 0 and he isn't on our team (a friend is passed
		// with the flag 0: nothing more of him is drawn). One alive in a
		// vehicle, for a report over 5 s, has his vehicle spotted: a local
		// message 2/0x2e (the spotter 0, the vehicle's ghost, our team, x
		// and z 0, value 0x1b) that the minimap's node (0x007918d0 case
		// 0x2e) keeps as a marker (0x00790d60).
		const uint32_t kind = event.values[0];
		const uint32_t count = event.values[2];
		const uint32_t seconds = event.values[3];
		const uint32_t ticks = seconds * 30;
		const auto local = m_players.find(m_localPlayer);
		const int ourTeam = local != m_players.end() ? local->second.team : 0;
		dropExpired(m_squadReports, m_tick);
		dropExpired(m_radar, m_tick);
		dropExpired(m_radarVehicles, m_tick);
		for (size_t i = 0; i < count && 4 + i < event.values.size(); ++i) {
			const int id = static_cast<int>(event.values[4 + i]);
			const auto p = m_players.find(id);
			const bool enemy = kind == 0 && (p == m_players.end() || p->second.team != ourTeam);
			// Every listed player's name tag is revealed (slot 0x20 ->
			// 0x100f2080, any kind); kind 1 sets now + the seconds.
			uint32_t& reported = m_squadReports[id];
			reported = kind == 0 ? std::max(reported, m_tick + ticks) : m_tick + ticks;
			if (!enemy) {
				continue;
			}
			uint32_t& until = m_radar[id];
			until = std::max(until, m_tick + ticks);
			if (p != m_players.end() && p->second.alive && p->second.vehicleGhost && seconds > 5) {
				SpottedInfo spot;
				spot.spotted = p->second.vehicleGhost;
				spot.team = ourTeam;
				spot.value = 0x1b;
				spot.message = 0x2e;
				PostRemoteInfo message;
				message.category = 2;
				message.id = 0x2e;
				message.payload = spottedPayload(spot);
				m_messages.push_back(message);
				uint32_t& vehicleUntil = m_radarVehicles[p->second.vehicleGhost];
				vehicleUntil = std::max(vehicleUntil, m_tick + ticks);
			}
		}
		++m_radarReports;
		return true;
	}
	case kEvSetAcceptOrder: { // 0x0050df20 → the squad manager's slot 0x24 (0x004c3300 with 1)
		AcceptOrderInfo info;
		if (!parseAcceptOrder(event, info)) {
			return false;
		}
		if (info.store == kSquadOrderStoreRequest && info.kind >= 0 && info.kind < 4) {
			if (auto it = m_requests.find({info.team, info.squad}); it != m_requests.end()) {
				it->second[static_cast<size_t>(info.kind)].reset();
			}
		} else if (info.store == 0 || info.store == 1) {
			// The leader's answer: accepted it stays, else it goes.
			if (auto it = m_orders.find({info.team, info.squad, info.store}); it != m_orders.end()) {
				if (info.flag) {
					it->second.accepted = true;
				} else {
					m_orders.erase(it);
				}
			}
		} else {
			m_unhandled.push_back(event);
			return false;
		}
		return true;
	}
	default:
		m_unhandled.push_back(event);
		return false;
	}
}

namespace {

std::string describeBits(size_t decoded, size_t length)
{
	return "decoded " + std::to_string(decoded) + " bits of " + std::to_string(length);
}

} // namespace

SpawnGroupInfo* RemoteWorld::spawnGroupByGhost(uint16_t ghost)
{
	// A ghost the server made an object of is that object's (our own host
	// names a group by the ghost of the object it is at).
	if (ghost == 0 || m_objects.count(ghost) || m_hidden.count(ghost)) {
		return nullptr;
	}
	for (auto& [id, group] : m_spawnGroups) {
		if (group.ghost == ghost) {
			return &group;
		}
	}
	return nullptr;
}

// 0x0057fce0's kind 3: the object is hidden (0x0057bb10) only when it has
// no parent (+0x34) and, with an owning player (its networkable's +0x18),
// that player is alive (slot 0x60); without one, unless it is the root of
// the local player's control object (slot 0x4c, 0x006f1d70). Either way
// the ghost goes (0x0067a010). A retail server takes our control object out
// of the updates as we enter it (T6: the walker's ghost 1058, kind 3 in the
// block of the first record naming it), which hid the walker we drove.
bool RemoteWorld::hiddenOutOfScope(const RemoteObject& o) const
{
	if (o.part > 0) {
		return false; // a seat: the vehicle is its parent
	}
	if (o.kind == NetworkableKind::Soldier) {
		for (const auto& [id, p] : m_players) {
			if (p.soldierGhost == o.ghost) {
				// Seated, the soldier's parent is the seat (0x0058a6d0).
				return p.alive && p.vehicleGhost == 0;
			}
		}
	}
	if (m_hasControl && m_localPlayer >= 0) {
		const auto control = m_objects.find(m_control.ghost);
		const uint16_t root = control == m_objects.end() ? m_control.ghost
			: control->second.rootGhost                  ? control->second.rootGhost
														 : m_control.ghost;
		if (root == o.ghost) {
			return false;
		}
	}
	return true;
}

void RemoteWorld::apply(const GhostBlock& ghosts)
{
	if (!ghosts.present) {
		return;
	}
	m_tick = ghosts.tick;
	m_controlInLastBlock = ghosts.control.has_value();
	if (!ghosts.control) {
		m_controlStateValid = false;
	}
	if (ghosts.control) {
		m_control = *ghosts.control;
		m_controlTick = ghosts.tick;
		// In a vehicle the record's ghost is the seat's (0x00580830 writes
		// the control object's ghost): its object's root is the vehicle.
		// The soldier's own ghost (or one we have no object for) is on foot.
		m_control.vehicle = 0;
		if (auto seat = m_objects.find(m_control.ghost);
			seat != m_objects.end() && seat->second.kind != NetworkableKind::Soldier && seat->second.kind != NetworkableKind::Unknown
			&& seat->second.kind != NetworkableKind::FreeCamera && seat->second.kind != NetworkableKind::OverheadCamera) {
			m_control.vehicle = seat->second.rootGhost ? seat->second.rootGhost : m_control.ghost;
		}
		++m_controlRecords;
		decodeControl(); // first: its state tells a soldier's record (controlPlace)
		if (auto it = m_objects.find(m_control.ghost); it != m_objects.end()) {
			it->second.position = controlPlace();
			it->second.hasPosition = true;
		}
		// The record is for whatever the player controls: a soldier or a
		// seat makes him alive, but a dead (or never spawned) player's is a
		// camera, or a ghost we have no object for (live: a retail co-op
		// server's ghost 257, never created, at a fixed place while we
		// waited to spawn), and he stays dead: his spawn screen shows.
		const auto body = m_objects.find(m_control.ghost);
		const bool controlsBody = body != m_objects.end() && body->second.kind != NetworkableKind::FreeCamera
			&& body->second.kind != NetworkableKind::OverheadCamera;
		// Only such a record is a control object of ours: a retail server keeps
		// sending one for the waiting player's camera (T2: ghost 258, never
		// created, at 63/23/-42 the whole run), and while it does the spawn
		// screen has the pointer and its clicks choose the spawn point.
		m_hasControl = controlsBody;
		if (m_localPlayer >= 0 && controlsBody) {
			RemotePlayer& p = m_players[m_localPlayer];
			if (p.soldierGhost == 0) {
				p.soldierGhost = m_control.ghost;
			}
			p.alive = true;
		}
	}
	// Delta-coded positions are relative to the control-object record's
	// position in this block (0x006874f0), else to the origin (0x00687140).
	const Vec3f reference = ghosts.control ? ghosts.control->position : Vec3f {};
	for (const GhostUpdate& u : ghosts.updates) {
		if (u.kind == 3) {
			// Out of the client's scope: hidden, kept for its return.
			if (auto it = m_objects.find(u.ghost); it != m_objects.end()) {
				if (!hiddenOutOfScope(it->second)) {
					// Only the ghost goes (0x0067a010); the object stays.
					++m_keptOutOfScope;
					continue;
				}
				m_hidden[u.ghost] = std::move(it->second);
				m_objects.erase(it);
			}
			continue;
		}
		if (u.kind != 1) {
			continue;
		}
		if (auto it = m_hidden.find(u.ghost); it != m_hidden.end()) {
			m_objects[u.ghost] = std::move(it->second);
			m_hidden.erase(it);
		}
		if (SpawnGroupInfo* group = spawnGroupByGhost(u.ghost)) {
			// A spawn group's own networkable (0x00633270): the ghost its
			// CreateSpawnGroup named, never a CreateObject's.
			BitReader in(u.state.data(), (u.stateBits + 7) / 8);
			in.limit(u.stateBits);
			SpawnGroupState state;
			const bool decoded = readSpawnGroupState(in, state);
			if (onProblem && (!decoded || in.position() != u.stateBits)) {
				onProblem("ghost length", "spawn group " + std::to_string(group->id) + " (ghost " + std::to_string(u.ghost)
					+ "): " + describeBits(in.position(), u.stateBits) + (decoded ? "" : ", not decoded"));
			}
			if (decoded) {
				applySpawnGroupState(state, *group);
			}
			continue;
		}
		if (u.ghost == kTeamStateGhost) {
			// The teams' networkable (0x00560ff0), registered by 0x0042b8b0
			// as the client connects: only the bits sent change.
			BitReader in(u.state.data(), (u.stateBits + 7) / 8);
			in.limit(u.stateBits);
			TeamNetState state;
			const bool decoded = decodeTeamState(in, state);
			if (onProblem && (!decoded || in.position() != u.stateBits)) {
				onProblem("ghost length", "the teams' state (ghost 0x201): " + describeBits(in.position(), u.stateBits)
					+ (decoded ? "" : ", not decoded"));
			}
			if (decoded) {
				for (int bit = 0; bit < 32; ++bit) {
					if (state.mask & (1u << bit)) {
						m_teamState.values[static_cast<size_t>(bit)] = state.values[static_cast<size_t>(bit)];
					}
				}
				m_teamState.mask |= state.mask;
				m_teamState.complete = true;
			}
			continue;
		}
		if (auto pg = m_playerGhosts.find(u.ghost); pg != m_playerGhosts.end()) {
			BitReader in(u.state.data(), u.state.size());
			in.limit(u.stateBits);
			NetworkableState state;
			NetworkableHints hints;
			hints.kind = NetworkableKind::Player;
			const bool decoded = decodeNetworkable(in, hints, reference, state) && state.complete;
			if (onProblem && (!decoded || in.position() != u.stateBits)) {
				onProblem("ghost length", "player " + std::to_string(pg->second) + "'s state (ghost "
					+ std::to_string(u.ghost) + "): " + describeBits(in.position(), u.stateBits)
					+ (decoded ? "" : ", not decoded"));
			}
			if (decoded) {
				RemotePlayer& p = m_players[pg->second];
				const PlayerNetState& n = state.player;
				if (n.hasStats) {
					p.score = n.score;
					p.kills = n.kills;
					p.deaths = n.deaths;
					p.teamwork = n.teamwork;
					p.teamKills = n.teamKills;
				}
				if (n.ping >= 0) {
					p.ping = n.ping;
				}
				if (n.team >= 0) {
					p.team = n.team;
				}
				if (n.hasAlive) {
					p.alive = n.alive;
				}
				if (n.squad >= 0) {
					p.squad = n.squad;
				}
				p.squadLeader = n.squadLeader;
				if (n.hasCommander) {
					p.commander = n.commander;
				}
				if (n.kit >= 0) {
					p.kit = n.kit;
				}
				if (n.rank >= 0) {
					p.rank = n.rank;
				}
				if (n.hasSpawnTick) {
					p.spawnTick = n.spawnTick;
					p.manDown = n.manDown;
				}
				if (n.value294 >= 0) {
					p.outsideSeconds = n.value294;
				}
				const uint32_t slots[3] = {0x40, 0x80, 0x20000};
				for (size_t g = 0; g < 3; ++g) {
					if (n.fireMask & slots[g]) {
						p.fire[g] = n.fire[g];
						if (n.fire[g].rounds >= 0) {
							const RemoteObject* soldier = p.soldierGhost ? object(p.soldierGhost) : nullptr;
							p.knownRounds[g] = n.fire[g].rounds;
							p.knownRoundsWeapon[g] = soldier ? soldier->weapon : -1;
						}
					}
				}
				if (n.firePresses >= 0) {
					p.firePresses = n.firePresses;
					++p.fireUpdates;
				}
				// Mask 0x10000 (every group's fields): the reader sets the
				// networkable's +0x280 (player +0x28c, 0x005981a0), which the
				// client's 0x00590e10 hands the soldier as the reload message.
				if (state.mask & 0x10000) {
					++p.reloads;
				}
			}
			continue;
		}
		const auto spawnGroup = std::find_if(m_spawnGroups.begin(), m_spawnGroups.end(), [&u](const auto& entry) {
			return entry.second.netId == u.ghost;
		});
		if (spawnGroup != m_spawnGroups.end()) {
			SpawnGroupInfo& group = spawnGroup->second;
			if (const auto created = m_spawnGroupCreatedAfterTick.find(u.ghost);
				created != m_spawnGroupCreatedAfterTick.end() && ghosts.tick <= created->second) {
				continue; // Ignore a late state from the previous group using this mobile netId.
			}
			if (const auto latest = m_spawnGroupLatestStateTick.find(u.ghost);
				latest != m_spawnGroupLatestStateTick.end() && ghosts.tick < latest->second) {
				continue; // State blocks can arrive late; never roll a reused netId back.
			}
			BitReader in(u.state.data(), (u.stateBits + 7) / 8);
			in.limit(u.stateBits);
			SpawnGroupInfo decodedGroup = group;
			const bool decoded = decodeSpawnGroupState(in, decodedGroup) && in.position() == u.stateBits;
			if (decoded) {
				group = decodedGroup;
				group.position.x = m_terrainOriginX + static_cast<float>(group.mapX & 0xff) / 255.0f * m_terrainSizeX;
				group.position.y = 0;
				group.position.z = m_terrainOriginZ + static_cast<float>(group.mapZ & 0xff) / 255.0f * m_terrainSizeZ;
				m_spawnGroupLatestStateTick[u.ghost] = ghosts.tick;
			}
			if (onProblem && (!decoded || in.position() != u.stateBits)) {
				onProblem("spawn group state", "group " + std::to_string(group.id) + " netId " + std::to_string(u.ghost)
					+ ": " + describeBits(in.position(), u.stateBits) + (decoded ? "" : ", not decoded"));
			}
			if (decoded) m_spawnGroupCreatedAfterTick.erase(u.ghost);
			continue;
		}
		if (!m_objects.count(u.ghost) && m_destroyedSinceBlock.count(u.ghost)) {
			++m_staleUpdates; // destroyed by this packet's events: no ghost to take it
			continue;
		}
		if (u.ghost >= 0x202 && u.ghost <= 0x281) {
			if (onProblem) onProblem("unknown spawn group", "state for unregistered netId " + std::to_string(u.ghost));
			continue;
		}
		if (onProblem && !m_objects.count(u.ghost)) {
			onProblem("unknown ghost", "an update of ghost " + std::to_string(u.ghost) + " (" + std::to_string(u.stateBits)
				+ " bits), never created");
		}
		RemoteObject& o = m_objects[u.ghost];
		o.ghost = u.ghost;
		++o.updates;
		o.lastTick = ghosts.tick;
		o.state = u.state;
		o.stateBits = u.stateBits;
		if (const auto part = m_ghostParts.find(u.ghost); part != m_ghostParts.end() && part->second.first) {
			const GhostPartLayout& layout = (*part->second.first)[part->second.second];
			BitReader in(u.state.data(), (u.stateBits + 7) / 8);
			in.limit(u.stateBits);
			std::vector<NetworkableState> states;
			o.decodedAll = decodeGhostState(in, layout, reference, states);
			if (onProblem && (!o.decodedAll || in.position() != u.stateBits)) {
				onProblem(o.decodedAll ? "ghost length" : "ghost undecoded",
					"ghost " + std::to_string(u.ghost) + " (" + o.templateName + ", part " + std::to_string(o.part) + ", "
						+ std::to_string(layout.groups.size()) + " groups, " + std::to_string(states.size())
						+ " decoded): " + describeBits(in.position(), u.stateBits));
			}
			o.decoded = !states.empty() || layout.groups.empty();
			if (!states.empty()) {
				applyState(o, states.front());
				o.decoded = states.front().complete;
				if (states.front().hasPosition) {
					o.positionTick = ghosts.tick;
				}
			}
			applyParts(o, layout, states);
			continue;
		}
		const auto hint = m_objectHints.find(u.ghost);
		if (hint == m_objectHints.end() || hint->second.kind == NetworkableKind::Unknown) {
			continue;
		}
		BitReader in(u.state.data(), (u.stateBits + 7) / 8);
		in.limit(u.stateBits);
		NetworkableState state;
		const bool decoded = decodeNetworkable(in, hint->second, reference, state);
		if (onProblem && (!decoded || in.position() != u.stateBits)) {
			onProblem(decoded ? "ghost length" : "ghost undecoded", "ghost " + std::to_string(u.ghost) + " ("
				+ o.templateName + ", " + networkableKindName(hint->second.kind) + "): " + describeBits(in.position(), u.stateBits));
		}
		if (decoded) {
			applyState(o, state);
			if (state.hasPosition) {
				o.positionTick = ghosts.tick;
			}
		}
	}
	m_destroyedSinceBlock.clear();
}

void RemoteWorld::decodeControl()
{
	// 0x00580cd0: only with the record's ghost (0x00678d70) is the rest
	// read; without it the 12-bit length skips it.
	m_controlStateValid = m_recordStateValid = false;
	const auto part = m_ghostParts.find(m_control.ghost);
	if (part == m_ghostParts.end() || !part->second.first || m_control.restBits == 0) {
		return;
	}
	const GhostPartLayout& layout = (*part->second.first)[part->second.second];
	const GhostPartLayout* second = nullptr;
	if (m_control.second) {
		const auto other = m_ghostParts.find(m_control.second);
		if (other == m_ghostParts.end() || !other->second.first) {
			return;
		}
		second = &(*other->second.first)[other->second.second];
	}
	BitReader in(m_control.rest.data(), m_control.rest.size());
	in.limit(m_control.restBits);
	ControlState state;
	PlayerOwnStateHints hints;
	if (m_ownStateHeat) {
		// Read after the record's groups (decodeControlState fills them first).
		hints.weaponHeatOf = [this, &state](int group, int index) {
			return m_ownStateHeat(m_control.ghost, state.groups, group, index);
		};
	}
	const bool decoded = decodeControlState(in, layout, second, m_control.position, hints, state, &m_historySlots);
	if (onProblem && (!decoded || in.position() != m_control.restBits)) {
		onProblem(decoded ? "control length" : "control undecoded",
			"the control-object record of ghost " + std::to_string(m_control.ghost) + ": "
				+ describeBits(in.position(), m_control.restBits) + " after its header"
				+ (state.ownBits ? ", own state " + std::to_string(state.ownBits) + " bits" : std::string()));
	}
	if (onProblem && decoded && state.ownDecodedBits != state.ownBits) {
		onProblem("own state length", "the player's own state: decoded " + std::to_string(state.ownDecodedBits)
			+ " bits of " + std::to_string(state.ownBits));
	}
	if (!decoded || in.position() > m_control.restBits) {
		return;
	}
	// A fresh state goes into its history slot (0x00580800 -> 0x0057f750),
	// for the relative records written against it.
	if (!state.recorded) {
		m_historySlots[static_cast<size_t>(state.slot) & 7] = motionHistoryOf(state);
	}
	if (state.recorded) {
		++m_relativeStates;
	}
	m_controlState = std::move(state);
	m_controlStateValid = m_recordStateValid = true;
	++m_controlStates;
	// The state also brings the ghost's object up to date (as the mode-3
	// reader applies it, 0x0057f720 with 1). A soldier's mode-3 pitch and
	// roll are its control's twist, not angles: left out here.
	const auto applyTo = [this](uint16_t ghost, const GhostPartLayout& l, std::vector<NetworkableState> states) {
		const auto it = m_objects.find(ghost);
		if (it == m_objects.end() || states.empty()) {
			return;
		}
		if (states.front().kind == NetworkableKind::Soldier) {
			states.front().mask &= ~0xcu;
		}
		applyState(it->second, states.front());
		applyParts(it->second, l, states);
	};
	applyTo(m_control.ghost, layout, m_controlState.groups);
	if (second) {
		applyTo(m_control.second, *second, m_controlState.second);
	}
}

const std::vector<GhostPartLayout>* RemoteWorld::ghostLayout(uint32_t templateId)
{
	if (!m_ghostTemplates) {
		return nullptr;
	}
	auto it = m_layouts.find(templateId);
	if (it == m_layouts.end()) {
		const GhostTemplateNode root = m_ghostTemplates(templateId);
		std::shared_ptr<const std::vector<GhostPartLayout>> layout;
		if (root.templateId != 0 || !root.name.empty()) {
			layout = std::make_shared<const std::vector<GhostPartLayout>>(buildGhostLayout(root));
		}
		it = m_layouts.emplace(templateId, layout).first;
	}
	return it->second.get();
}

uint32_t mechLegsMessages(int state, bool holds)
{
	if (!holds) {
		return 0;
	}
	switch (state) {
	case 1: return 0x80;
	case 2: return 0x100;
	case 3: return 0x400;
	case 4: return 0x200;
	case 5: return 0x10;
	default: return 0;
	}
}

const RemotePart* RemoteObject::findPart(const std::string& name) const
{
	for (const RemotePart& p : parts) {
		if (p.name.size() == name.size() && std::equal(p.name.begin(), p.name.end(), name.begin(), [](char a, char b) {
				return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
			})) {
			return &p;
		}
	}
	return nullptr;
}

namespace {

// An update carries what changed (its mask); the rest stays as it was.
void mergePart(RemotePart& p, const NetworkableState& s)
{
	p.last = s;
	switch (s.kind) {
	case NetworkableKind::RotationalBundle:
		for (int i = 0; i < 3; ++i) {
			if (s.mask & (1u << i)) {
				p.rotation[i] = s.rotation[i];
				p.hasRotation = true;
			}
			if (s.mask & (8u << i)) {
				p.rotationSpeed[i] = s.rotationSpeed[i];
			}
		}
		break;
	case NetworkableKind::Spring:
		if (s.springPresent) {
			p.hasSpring = true;
			p.springOffset = s.springOffset;
			p.springVelocity = s.springVelocity;
		}
		break;
	case NetworkableKind::MechLegs:
		if (s.mask & 1) {
			p.legState = s.legState;
		}
		if (s.mask & 2) {
			p.legHolds = s.legFlag1;
		}
		break;
	case NetworkableKind::Engine:
		if (s.mask & 2) {
			p.gear = s.gear;
		}
		if (s.mask & 4) {
			p.engineRotation[1] = s.engineRotation[1];
		}
		if (s.mask & 8) {
			p.engineRotation[0] = s.engineRotation[0];
		}
		for (int i = 0; i < 3; ++i) {
			if (s.mask & (0x20u << i)) {
				p.engineInputs[i] = s.engineInputs[i];
			}
		}
		if (s.mask & 0x400) {
			p.rpm = s.rpm;
		}
		break;
	default:
		break;
	}
	if (s.hasPosition) {
		p.hasPosition = true;
		p.position = s.position;
	}
	if (s.hasOrientation) {
		p.hasOrientation = true;
		p.orientation = s.orientation;
	}
	if (s.hasHealth) {
		p.health = s.health;
	}
}

} // namespace

void RemoteWorld::applyParts(RemoteObject& o, const GhostPartLayout& layout, const std::vector<NetworkableState>& states)
{
	if (o.parts.size() != layout.nodes.size()) {
		return;
	}
	for (size_t i = 0; i < layout.nodes.size(); ++i) {
		const int g = layout.nodes[i].group;
		if (g >= 0 && static_cast<size_t>(g) < states.size()) {
			mergePart(o.parts[i], states[static_cast<size_t>(g)]);
		}
	}
	// The ghost root's own networkable: a seat's weapons or occupant.
	if (states.empty()) {
		return;
	}
	const NetworkableState& root = states.front();
	// A vehicle root's ducking (SimpleObject 0x100000: PCO +0x18c), its
	// driver's seat's as a seat ghost's bit 8 is its own (0x005ffec0 hands
	// it to the object's setDucking, PCO slot 0x12c).
	if ((root.mask & 0x100000) && root.kind == NetworkableKind::SimpleObject) {
		o.seatDucking = root.ducking;
	}
	if ((root.mask & 0x800000) && root.kind == NetworkableKind::SimpleObject && !layout.groups.empty()) {
		// The armored children (0x800000); the repair cells among them in
		// order, a cell standing while its hit points do (its armour state
		// 0, which 0x007a1e50 reads on a client from the synced armour).
		o.childDamage = root.childDamage;
		const std::vector<bool>& cells = layout.groups.front().hints.armoredRepairCells;
		o.repairCells.clear();
		o.repairCellEighths.clear();
		for (size_t i = 0; i < cells.size() && i < root.childDamage.size(); ++i) {
			if (cells[i]) {
				o.repairCells.push_back(root.childDamage[i] > 0);
				o.repairCellEighths.push_back(root.childDamage[i]);
			}
		}
	}
	if (root.kind == NetworkableKind::PlayerControlObject) {
		if (root.occupantBits == 0 && !root.occupant) {
			for (int g = 0; g < 3; ++g) {
				if (root.mask & (1u << g)) {
					o.seatWeapon[g] = root.seatWeapon[g];
				}
			}
			if (root.mask & 8) {
				o.seatDucking = root.seatDucking;
			}
		}
		if (root.occupant) {
			o.hasOccupantState = true;
			o.occupantState = *root.occupant;
		}
	}
	if (root.kind == NetworkableKind::SimpleObject) {
		const uint32_t slots[3] = {0x2000, 0x4000, 0x80000};
		for (int g = 0; g < 3; ++g) {
			if (root.mask & slots[g]) {
				o.seatWeapon[g] = root.seatWeapon[g];
			}
		}
	}
}

bool RemoteWorld::overheadCamera(int team, Vec3f& position) const
{
	for (const auto& [ghost, o] : m_objects) {
		if (o.kind == NetworkableKind::OverheadCamera && o.team == team && o.hasPosition) {
			position = o.position;
			return true;
		}
	}
	return false;
}

void RemoteWorld::applyState(RemoteObject& o, const NetworkableState& s)
{
	o.decoded = s.complete;
	if (s.kind == NetworkableKind::SimpleObject && (s.mask & 0x20000)) {
		o.supplyLanded = s.supplyFlag;
	}
	if ((s.mask & 0x10000) && s.kind == NetworkableKind::Soldier && !s.ragdollParticles.empty()) {
		o.ragdoll = true;
		o.ragdollParticles = s.ragdollParticles;
		++o.ragdollUpdates;
	} else if (s.kind == NetworkableKind::Soldier && s.hasHealth && s.health > 0) {
		o.ragdoll = false; // alive again (revived): the body is gone
		o.ragdollParticles.clear();
	}
	if (s.hasPosition) {
		o.hasPosition = true;
		o.position = s.position;
	}
	if (s.hasOrientation) {
		o.hasOrientation = true;
		o.orientation = s.orientation;
	}
	if (s.hasVelocity) {
		o.hasVelocity = true;
		o.velocity = s.velocity;
	}
	if (s.hasAngles) {
		o.hasAngles = true;
		if (s.mask & 2) {
			o.yaw = s.yaw;
		}
		if (s.mask & 4) {
			o.pitch = s.pitch;
		}
		if (s.mask & 0x10) {
			o.aimPitch = s.aimPitch;
		}
	}
	if (s.weaponZoom >= 0) {
		o.weaponZoom = s.weaponZoom;
	}
	if (s.kind == NetworkableKind::Soldier) {
		if (s.mask & 0x20) {
			o.pose = s.soldierValues[0];
			o.requestedPose = s.soldierValues[1];
		}
		if (s.mask & 0x20000) {
			o.ladder = s.ladder;
			o.ladderPosition = s.ladder != 0 ? s.ladderPosition : 0;
		}
		if (!(s.mask & 0x10000)) {
			o.swimming = (s.soldierBits & 4) != 0;
			o.weaponAway = (s.soldierBits & 8) != 0;
		}
	}
	if (s.kind == NetworkableKind::Soldier && (s.mask & 0x2000)) {
		o.weapon = s.weapon;
	}
	if (s.hasHealth) {
		o.health = s.health;
	}
	if (s.kind == NetworkableKind::ControlPoint) {
		if (s.mask & 1) {
			o.team = s.team;
		}
		if (s.mask & 4) {
			o.captureProgress = s.cpValues[0];
			o.captureRate = s.cpValues[1];
		}
		if (s.mask & 0x20) {
			o.raisedFlag = s.cpValue;
		}
		// allowCaptureByTeam (masks 8, 0x10): the reader 0x006084b0 calls the
		// point's setter (CP slot 0x34, 0x005bcd00) on every one, changed or
		// not, which tells its Radio (the takeable radio).
		// The server's per-client dirty masks send them when they change
		// (and with a new ghost's first state, or again after a loss), so
		// only a changed one (or the first) is handed on.
		if ((s.mask & 8) && (!o.hasAllow[0] || o.allow[0] != s.cpAllowTeam1)) {
			o.hasAllow[0] = true;
			o.allow[0] = s.cpAllowTeam1;
			m_takeable.push_back({o.ghost, 1, s.cpAllowTeam1});
		}
		if ((s.mask & 0x10) && (!o.hasAllow[1] || o.allow[1] != s.cpAllowTeam2)) {
			o.hasAllow[1] = true;
			o.allow[1] = s.cpAllowTeam2;
			m_takeable.push_back({o.ghost, 2, s.cpAllowTeam2});
		}
	}
}

std::vector<RemoteObject> RemoteWorld::objectList() const
{
	std::vector<RemoteObject> list;
	list.reserve(m_objects.size());
	for (const auto& [ghost, o] : m_objects) {
		list.push_back(o);
	}
	return list;
}

const StickyProjectileInfo* RemoteWorld::stuckProjectile(uint16_t ghost) const
{
	const auto it = m_stuck.find(ghost);
	return it != m_stuck.end() ? &it->second : nullptr;
}

Vec3f RemoteWorld::controlPlace() const
{
	bool soldier = false;
	if (m_controlStateValid && !m_controlState.groups.empty()) {
		soldier = m_controlState.groups.front().kind == NetworkableKind::Soldier;
	} else if (const auto it = m_objects.find(m_control.ghost); it != m_objects.end()) {
		soldier = it->second.kind == NetworkableKind::Soldier;
	}
	Vec3f at = m_control.position;
	if (soldier) {
		at.y -= kSoldierOriginHeight;
	}
	return at;
}

const RemoteObject* RemoteWorld::object(uint16_t ghost) const
{
	const auto it = m_objects.find(ghost);
	return it == m_objects.end() ? nullptr : &it->second;
}

bool RemoteWorld::partPose(uint16_t rootGhost, const std::string& part, Vec3f& offset, Vec3f& rotation) const
{
	const RemoteObject* root = object(rootGhost);
	if (!root) {
		return false;
	}
	std::vector<const RemoteObject*> ghosts {root};
	for (const uint16_t seat : root->seats) {
		if (const RemoteObject* o = object(seat)) {
			ghosts.push_back(o);
		}
	}
	const auto same = [](const std::string& a, const std::string& b) {
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
	};
	for (const RemoteObject* o : ghosts) {
		for (size_t i = 1; i < o->parts.size(); ++i) {
			const RemotePart& p = o->parts[i];
			if (!same(p.name, part)) {
				continue;
			}
			if (p.hasRotation) {
				offset = {};
				rotation = {p.rotation[0], p.rotation[1], p.rotation[2]};
				return true;
			}
			if (p.hasSpring) {
				offset = p.springOffset;
				rotation = {};
				return true;
			}
		}
	}
	return false;
}

std::vector<RemotePlayer> RemoteWorld::playerList() const
{
	std::vector<RemotePlayer> list;
	for (const auto& [id, p] : m_players) {
		list.push_back(p);
	}
	return list;
}

const RemotePlayer* RemoteWorld::player(int id) const
{
	const auto it = m_players.find(id);
	return it == m_players.end() ? nullptr : &it->second;
}

std::vector<std::string> RemoteWorld::dataBlockStrings(uint32_t type) const
{
	std::vector<std::string> strings;
	const auto it = m_dataBlocks.find(type);
	if (it == m_dataBlocks.end()) {
		return strings;
	}
	std::string current;
	for (char c : it->second) {
		if (c >= 0x20 && c < 0x7f) {
			current.push_back(c);
			continue;
		}
		if (current.size() >= 3) {
			strings.push_back(current);
		}
		current.clear();
	}
	if (current.size() >= 3) {
		strings.push_back(current);
	}
	return strings;
}

namespace {

// 0x005155b0: a u16 length and the bytes.
bool readString(BitReader& in, std::string& out)
{
	const uint32_t length = in.read(16);
	if (in.bad() || in.remaining() < static_cast<size_t>(length) * 8) {
		return false;
	}
	out.clear();
	for (uint32_t i = 0; i < length; ++i) {
		out.push_back(static_cast<char>(in.read(8)));
	}
	return true;
}

void writeString(BitWriter& out, const std::string& text)
{
	out.write(static_cast<uint32_t>(text.size()), 16);
	for (char c : text) {
		out.write(static_cast<uint8_t>(c), 8);
	}
}

std::string bytesOf(const BitWriter& out)
{
	const std::vector<uint8_t>& data = out.data();
	return std::string(data.begin(), data.end());
}

BitReader readerOf(const std::string& data)
{
	return BitReader(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

} // namespace

bool RemoteWorld::decodeEndOfRoundData(const std::string& block, EndOfRoundData& out)
{
	// 0x0059c740.
	out = {};
	BitReader in = readerOf(block);
	const uint32_t size = in.read(32);
	const uint32_t compressedSize = in.read(32);
	if (in.bad() || compressedSize > 0x8000 || in.remaining() < static_cast<size_t>(compressedSize) * 8) {
		return false;
	}
	std::vector<uint8_t> compressed(compressedSize);
	for (uint8_t& b : compressed) {
		b = static_cast<uint8_t>(in.read(8));
	}
	out.text.resize(size);
	uLongf length = size;
	if (size > 0
		&& (uncompress(reinterpret_cast<Bytef*>(out.text.data()), &length, compressed.data(), compressedSize) != Z_OK
			|| length != size)) {
		return false;
	}
	out.endOfRoundDelay = in.readSigned(32);
	const uint32_t count = in.read(8);
	for (uint32_t i = 0; i < count && !in.bad(); ++i) {
		EndOfRoundData::Player p;
		p.id = static_cast<int>(in.read(8));
		p.kills = in.readSigned(16);
		p.skillScore = in.readSigned(16);
		p.deaths = in.readSigned(16);
		p.score = in.readSigned(16);
		p.teamworkScore = in.readSigned(16);
		p.commanderScore = in.readSigned(16);
		out.players.push_back(p);
	}
	return !in.bad();
}

std::string RemoteWorld::encodeEndOfRoundData(const EndOfRoundData& data)
{
	// 0x0059cbc0.
	uLongf compressedSize = compressBound(static_cast<uLong>(data.text.size()));
	std::vector<uint8_t> compressed(compressedSize);
	compress2(compressed.data(), &compressedSize, reinterpret_cast<const Bytef*>(data.text.data()),
		static_cast<uLong>(data.text.size()), Z_DEFAULT_COMPRESSION);
	BitWriter out;
	out.write(static_cast<uint32_t>(data.text.size()), 32);
	out.write(static_cast<uint32_t>(compressedSize), 32);
	out.writeBytes(compressed.data(), compressedSize);
	out.writeSigned(data.endOfRoundDelay, 32);
	out.write(static_cast<uint32_t>(data.players.size()), 8);
	for (const EndOfRoundData::Player& p : data.players) {
		out.write(static_cast<uint32_t>(p.id), 8);
		for (int v : {p.kills, p.skillScore, p.deaths, p.score, p.teamworkScore, p.commanderScore}) {
			out.writeSigned(v, 16);
		}
	}
	return bytesOf(out);
}

std::string RemoteWorld::encodeDemoNotice(const DemoNotice& notice)
{
	BitWriter out;
	for (const std::string* text : {&notice.url, &notice.map}) {
		const size_t length = std::min<size_t>(text->size(), 255);
		out.write(static_cast<uint32_t>(length), 8);
		for (size_t i = 0; i < length; ++i) {
			out.write(static_cast<uint8_t>((*text)[i]), 8);
		}
	}
	return bytesOf(out);
}

bool RemoteWorld::decodeDemoNotice(const std::string& block, DemoNotice& out)
{
	BitReader in(reinterpret_cast<const uint8_t*>(block.data()), block.size());
	out = {};
	for (std::string* text : {&out.url, &out.map}) {
		const uint32_t length = in.read(8);
		for (uint32_t i = 0; i < length; ++i) {
			text->push_back(static_cast<char>(in.read(8)));
		}
	}
	return !in.bad();
}

bool RemoteWorld::demoNotice(DemoNotice& out) const
{
	const auto it = m_dataBlocks.find(9);
	return it != m_dataBlocks.end() && decodeDemoNotice(it->second, out);
}

bool RemoteWorld::takeDemoNotice(DemoNotice& out)
{
	return std::exchange(m_newDemoNotice, false) && demoNotice(out);
}

bool RemoteWorld::endOfRoundData(EndOfRoundData& out) const
{
	const auto it = m_dataBlocks.find(8);
	return it != m_dataBlocks.end() && decodeEndOfRoundData(it->second, out);
}

std::vector<RemoteWorld::MapEntry> RemoteWorld::mapList() const
{
	std::vector<MapEntry> maps;
	const auto it = m_dataBlocks.find(5);
	if (it == m_dataBlocks.end()) {
		return maps;
	}
	BitReader in = readerOf(it->second);
	const uint32_t count = in.read(16);
	in.read(16); // the current map
	for (uint32_t i = 0; i < count && !in.bad(); ++i) {
		MapEntry entry;
		if (!readString(in, entry.name) || !readString(in, entry.gameMode)) {
			break;
		}
		entry.size = in.read(16);
		if (in.bad()) {
			break;
		}
		maps.push_back(entry);
	}
	return maps;
}

int RemoteWorld::currentMapIndex() const
{
	const auto it = m_dataBlocks.find(5);
	if (it == m_dataBlocks.end() || it->second.size() < 4) {
		return -1;
	}
	BitReader in = readerOf(it->second);
	in.read(16);
	return static_cast<int>(in.read(16));
}

std::string RemoteWorld::encodeMapList(const std::vector<MapEntry>& maps, int current)
{
	BitWriter out;
	out.write(static_cast<uint32_t>(maps.size()), 16);
	out.write(static_cast<uint32_t>(std::max(0, current)), 16);
	for (const MapEntry& m : maps) {
		writeString(out, m.name);
		writeString(out, m.gameMode);
		out.write(m.size, 16);
	}
	return bytesOf(out);
}

bool RemoteWorld::decodeSettings(const std::string& data, ServerSettings& s)
{
	s = {};
	BitReader in = readerOf(data);
	if (!readString(in, s.name)) {
		return false;
	}
	const uint32_t pieces = in.read(16);
	for (uint32_t i = 0; i < pieces && i < 16; ++i) {
		std::string piece;
		if (!readString(in, piece)) {
			return false;
		}
		s.welcome.push_back(piece);
	}
	bool* flags[7] = {&s.initial, &s.voipEnabled, &s.allowNoseCam, &s.hitIndicator, &s.tkPunishByDefault, &s.allowFreeCam,
		&s.allowExternalViews};
	for (bool* f : flags) {
		*f = in.read(1) == 1;
	}
	s.voipServerAddress = in.read(32);
	s.voipServerPort = in.read(16);
	s.voipClientPort = in.read(16);
	s.voipQuality = in.readSigned(32);
	s.gameSpyPort = in.read(16);
	s.gamePort = in.read(16);
	s.radioSpamInterval = in.readSigned(32);
	s.radioMaxSpamFlagCount = in.readSigned(32);
	s.radioBlockedDurationTime = in.readSigned(32);
	s.contentCheck = in.read(1) == 1;
	s.votingEnabled = in.read(1) == 1;
	s.playersNeededToStart = in.read(16);
	s.friendlyFireWithMines = in.read(1) == 1;
	s.allowTitanMovement = in.read(1) == 1;
	s.complete = !in.bad();
	return true;
}

std::string RemoteWorld::encodeSettings(const ServerSettings& s)
{
	BitWriter out;
	writeString(out, s.name);
	out.write(static_cast<uint32_t>(s.welcome.size()), 16);
	for (const std::string& piece : s.welcome) {
		writeString(out, piece);
	}
	for (bool f : {s.initial, s.voipEnabled, s.allowNoseCam, s.hitIndicator, s.tkPunishByDefault, s.allowFreeCam,
			 s.allowExternalViews}) {
		out.write(f ? 1 : 0, 1);
	}
	out.write(s.voipServerAddress, 32);
	out.write(s.voipServerPort, 16);
	out.write(s.voipClientPort, 16);
	out.writeSigned(s.voipQuality, 32);
	out.write(s.gameSpyPort, 16);
	out.write(s.gamePort, 16);
	out.writeSigned(s.radioSpamInterval, 32);
	out.writeSigned(s.radioMaxSpamFlagCount, 32);
	out.writeSigned(s.radioBlockedDurationTime, 32);
	out.write(s.contentCheck ? 1 : 0, 1);
	out.write(s.votingEnabled ? 1 : 0, 1);
	out.write(s.playersNeededToStart, 16);
	out.write(s.friendlyFireWithMines ? 1 : 0, 1);
	out.write(s.allowTitanMovement ? 1 : 0, 1);
	return bytesOf(out);
}

RemoteWorld::ServerSettings RemoteWorld::settings() const
{
	ServerSettings s;
	if (const auto it = m_dataBlocks.find(0); it != m_dataBlocks.end()) {
		decodeSettings(it->second, s);
	}
	return s;
}

std::string RemoteWorld::serverName() const
{
	const auto it = m_dataBlocks.find(0);
	if (it == m_dataBlocks.end()) {
		return {};
	}
	BitReader in = readerOf(it->second);
	std::string name;
	return readString(in, name) ? name : std::string();
}

namespace {

std::string trimSlashes(std::string text)
{
	while (!text.empty() && (text.back() == '/' || text.back() == '\\')) {
		text.pop_back();
	}
	return text;
}

std::string lastComponent(const std::string& path)
{
	const std::string trimmed = trimSlashes(path);
	const size_t slash = trimmed.find_last_of("/\\");
	return slash == std::string::npos ? trimmed : trimmed.substr(slash + 1);
}

bool sameNoCase(const std::string& a, const std::string& b)
{
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	});
}

} // namespace

std::string RemoteWorld::LevelInfo::path() const
{
	if (mapName.empty() || sameNoCase(lastComponent(levelDirectory), mapName)) {
		return trimSlashes(levelDirectory) + "/";
	}
	const std::string directory = trimSlashes(levelDirectory);
	return (directory.empty() ? std::string() : directory + "/") + mapName + "/";
}

std::string RemoteWorld::LevelInfo::name() const { return lastComponent(path()); }

bool RemoteWorld::decodeLevel(const std::string& data, LevelInfo& level)
{
	level = {};
	BitReader in = readerOf(data);
	if (!readString(in, level.gameMode) || !readString(in, level.levelDirectory) || !readString(in, level.mapName)) {
		return false;
	}
	level.maxPlayers = in.readSigned(32);
	level.commander = in.read(1) == 1;
	level.seed = in.readSigned(32);
	return !in.bad();
}

std::string RemoteWorld::encodeLevel(const LevelInfo& level)
{
	BitWriter out;
	writeString(out, level.gameMode);
	writeString(out, level.levelDirectory);
	writeString(out, level.mapName);
	out.writeSigned(level.maxPlayers, 32);
	out.write(level.commander ? 1 : 0, 1);
	out.writeSigned(level.seed, 32);
	return bytesOf(out);
}

void RemoteWorld::onLevel(const std::string& data)
{
	LevelInfo level;
	decodeLevel(data, level);
	if (m_levels > 0) {
		// A map change: the old level's objects go (the server makes the
		// new level's), and their templates with it.
		m_objects.clear();
		m_hidden.clear();
		m_stuck.clear();
		m_objectHints.clear();
		m_ghostParts.clear();
		m_layouts.clear();
		m_hasControl = false;
		m_roundStarted = false;
		m_roundEnded = false;
		m_fieldUnlockCredits = 0;
		m_squadOrderPoints = m_squadOrderMax = 0;
		m_squadOrderBar = false;
		m_ownedUnlockMasks = m_fieldUnlockMasks = m_previousUnlockMasks = {};
		// The old level's reports and spots, timed by its server ticks.
		m_radar.clear();
		m_radarVehicles.clear();
		m_squadReports.clear();
		for (auto& [id, p] : m_players) {
			p.alive = false;
			p.soldierGhost = p.vehicleGhost = p.kitGhost = 0;
		}
		m_controlInLastBlock = m_controlStateValid = m_recordStateValid = false;
	}
	++m_levels;
	m_level = level;
	m_levelChanges.push_back(level);
}

} // namespace dice::hfe::net
