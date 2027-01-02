// The HUD's squad menu (SquadMenu, 0x007a4000-0x007a8800) and the
// commander screen's tabs, on a world of players without a level, and the
// HUD's list clicks they read.
#include "Console/Console.h"
#include "Game/CombatAreas.h"
#include "Game/GameWorld.h"
#include "Hud/Hud.h"
#include "Main/DemoCamera.h"
#include "Main/HudAlerts.h"
#include "Main/HudCombatArea.h"
#include "Main/HudMenus.h"
#include "Main/HudMenusChat.h"
#include "Main/HudMenusComm.h"
#include "Main/HudMenusVehicles.h"
#include "Main/MapCommanderMarkers.h"
#include "Main/SpawnGroupMarkers.h"
#include "Main/HudWorld.h"
#include "Render/TextureSuffix.h"
#include "Console/ConsoleBinding.h"
#include "IO/File/FileManager.h"
#include "TestMain.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/WorldConsole.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace dice::hfe;

namespace {

struct Squads {
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld world {templates, objects};
	hud::HudManager hud {nullptr};
	menu::SquadMenu squads {world, hud};
	std::vector<std::string> messages;

	Squads()
	{
		squads.onMessage = [this](const std::string& id) { messages.push_back(id); };
	}

	// The squad list's row for a squad or a member (cells 13 and 14).
	int row(int id, int kind) const
	{
		for (int r = 0; r < 64; ++r) {
			if (hud.listCell(5, r, 13) == std::to_string(id) && hud.listCell(5, r, 14) == std::to_string(kind)) {
				return r;
			}
		}
		return -1;
	}
	int squadOf(int player) const
	{
		game::GameWorld::PlayerInfo info;
		return world.playerInfo(player, info) ? info.squad : -1;
	}
};

} // namespace

TEST(HudMenus_CommanderApplicationRow)
{
	Squads s;
	const int me = s.world.addPlayer("Me", 2, false);
	s.world.setCommanderEnabled(true);
	int actions = 0, mutinies = 0;
	bool resigned = false;
	s.squads.onCommanderAction = [&](bool resign) { ++actions; resigned = resign; };
	s.squads.onMutiny = [&] { ++mutinies; };
	s.squads.update(me);
	// 0x007a4800: the heading, APPLY without a commander and no arrow.
	CHECK(s.hud.listCell(5, 0, 5) == "HUD_HUD_MENU_COMMANDER_HEADING" && s.hud.listCell(5, 0, 14) == "0");
	CHECK(s.hud.listCell(5, 0, 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_APPLY" && s.hud.listCell(5, 0, 12).empty());
	s.squads.clickSquadList(me, 0, 10);
	CHECK(actions == 1 && !resigned);
	CHECK(s.world.setCommander(2, me));
	s.squads.update(me);
	CHECK(s.hud.listCell(5, 0, 10) == "HUD_TEXT_COMMANDER_RESIGN");
	s.squads.clickSquadList(me, 0, 10);
	CHECK(actions == 2 && resigned);
	const int other = s.world.addPlayer("Other", 2, false);
	CHECK(s.world.setCommander(2, other));
	s.squads.update(me);
	// Another's command: MUTINY; the arrow lists him under the row.
	CHECK(s.hud.listCell(5, 0, 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_MUTINITY");
	s.squads.clickSquadList(me, 0, 10);
	CHECK(actions == 2 && mutinies == 1);
	CHECK(s.hud.listCell(5, 0, 12) == "Ingame/Respawn/button_down.tga" && s.row(other, 4) == -1);
	s.squads.clickSquadList(me, 0, 12);
	s.squads.update(me);
	CHECK(s.squads.commanderExpanded() && s.row(other, 4) == 1 && s.hud.listCell(5, 0, 12) == "Ingame/Respawn/button_up.tga");
}

TEST(HudMenus_SquadListJoinLeaveCreate)
{
	Squads s;
	const int me = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	const int b = s.world.addPlayer("B", 2, true);
	s.world.addPlayer("Enemy", 1, true);
	s.world.joinSquad(a, 1);
	s.world.joinSquad(b, 1);
	s.squads.update(me);
	// Squad 1 (Alpha) with its two, shut at first (0x007a7620 clears every
	// squad's bit); one unassigned. The name is upper-cased (0x0065b2c0),
	// both in the list's font 1.
	CHECK(s.hud.number("NrOfSquads") == 1 && s.hud.number("NrOfUnassigned") == 1);
	const int alpha = s.row(1, 2);
	CHECK(alpha == 0 && s.hud.listCell(5, alpha, 5) == "\xa7" "1ALPHA\xa7" "0"
		&& s.hud.listCell(5, alpha, 6) == "\xa7" "12/6\xa7" "0" && s.hud.listCell(5, alpha, 1) == "1");
	CHECK(s.row(a, 4) == -1 && s.row(b, 4) == -1);
	// Its arrow (column 12) lists them, the leader first.
	s.squads.clickSquadList(me, alpha, 12);
	s.squads.update(me);
	CHECK(s.row(a, 4) == 1 && s.row(b, 4) == 2 && s.hud.listCell(5, 1, 4) == "\xa7" "1A");
	s.squads.clickSquadList(me, alpha, 12);
	s.squads.update(me);
	CHECK(s.row(a, 4) == -1);
	// JOIN on the squad's row (column 10) joins it; LEAVE leaves.
	CHECK(s.hud.listCell(5, alpha, 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_JOIN");
	s.squads.clickSquadList(me, alpha, 10);
	CHECK(s.squadOf(me) == 1);
	s.squads.update(me);
	CHECK(s.hud.listCell(5, s.row(1, 2), 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_LEAVE" && s.hud.number("IsInSquad") == 1);
	// In a squad, creating one is refused until it's left.
	CHECK(!s.squads.setCreateSelect(me, true) && s.messages.back() == "HUD_HUD_SQUAD_MUST_LEAVE_TO_CREATE");
	s.squads.clickSquadList(me, s.row(1, 2), 10);
	CHECK(s.squadOf(me) == 0);
	// Creating: the first free id (2, Bravo), locked as the box says.
	CHECK(s.squads.setCreateSelect(me, true) && s.squads.createShown());
	s.squads.update(me);
	CHECK(s.hud.string("SquadCreateTagString") == "2" && s.hud.number("SquadCreateShow") == 1);
	s.squads.toggleCreateLock();
	CHECK(s.squads.createSquad(me) && !s.squads.createShown());
	game::GameWorld::PlayerInfo info;
	CHECK(s.world.playerInfo(me, info) && info.squad == 2 && info.squadLeader && s.squads.locked(2, 2));
	s.squads.update(me);
	CHECK(s.hud.listCell(5, s.row(2, 2), 5) == "\xa7" "1BRAVO\xa7" "0" && s.hud.number("IsSquadLeader") == 1);
	// A locked squad can't be joined from the list; its leader unlocks it
	// (column 8).
	s.world.joinSquad(a, 0);
	s.squads.clickSquadList(a, s.row(2, 2), 10);
	CHECK(s.squadOf(a) == 0);
	s.squads.clickSquadList(me, s.row(2, 2), 8);
	CHECK(!s.squads.locked(2, 2));
	s.squads.clickSquadList(a, s.row(2, 2), 10);
	CHECK(s.squadOf(a) == 2);
}

// The squad list's rows as 0x007a5f10 / 0x007a65a0 build them and the
// columns 0x007a3e72 lays out (x 0, 5, 22, 22, 45, 45, 85, 116, 116, 133,
// 133, 216, 216): the lock in its frame, the JOIN button and the arrow are
// pictures; a click on a shared edge takes the later column (0x007a81b0's
// lock 8, JOIN 10, arrow 12). The player's squad opens when he joins or
// leads it and shuts when he leaves (0x00756b60 events 2/0x16, 2/0x18,
// 2/0x15).
TEST(HudMenus_SquadListRowsAndArrows)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	manager.setCommandRunner([&](const std::string& line) {
		std::string ignored;
		console.execute(line, ignored, ConsoleAccess::Anyone);
	});
	for (const char* line : {"hudBuilder.createSplitNode Global Root", "hudBuilder.createListNode Root Squads 12 74 246 463 19 1",
			 "hudBuilder.setListNodeData 5", "hudBuilder.setListNodeConCmd 1 SquadMenu.singleClickNew"}) {
		console.execute(line, out, ConsoleAccess::Anyone);
	}
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld round(templates, objects);
	menu::SquadMenu squads(round, manager);
	const int me = round.joinPlayer(2); // the local player: the console's clicks are his
	squads.bind(console);
	const int lead = round.addPlayer("Lead", 2, true);
	round.joinSquad(lead, 1);
	round.joinSquad(round.addPlayer("Other", 2, true), 3);
	const auto refresh = [&] {
		squads.update(me);
		manager.frame(0.1f);
	};
	refresh();
	// Row 0: Alpha. Its pictures and their settings.
	CHECK(manager.listCell(5, 0, 0) == "Ingame/Respawn/iconframe.tga" && manager.listCellStyle(5, 0, 0).offset == 5
		&& manager.listCellStyle(5, 0, 0).iconWidth == 15);
	CHECK(manager.listCell(5, 0, 8) == "Ingame/Respawn/icon_lock.tga" && manager.listCellStyle(5, 0, 8).color[0] == 0.5f);
	CHECK(manager.listCell(5, 0, 9) == "Ingame/Respawn/button_longlight7.tga" && manager.listCellStyle(5, 0, 9).iconWidth == 80
		&& manager.listCellStyle(5, 0, 9).iconHeight == 17);
	CHECK(manager.listCell(5, 0, 12) == "Ingame/Respawn/button_down.tga" && manager.listCellStyle(5, 0, 12).iconWidth == 17);
	CHECK(manager.listCellStyle(5, 0, 10).color[0] == 0 && manager.listCellStyle(5, 0, 10).alignment == 2);
	const auto clickAt = [&](float x, int row) {
		CHECK(manager.click(12 + x, 74 + 19 * static_cast<float>(row) + 5));
		return manager.lastListClick().column;
	};
	// Lock (8), JOIN (10), arrow (12) and the name (5); the lock's click
	// isn't the leader's (no squad): nothing changes.
	CHECK(clickAt(120, 0) == 8 && clickAt(220, 0) == 12 && clickAt(60, 0) == 5);
	// The arrow, through the list's click: Alpha opens with its member.
	refresh();
	CHECK(squads.expanded(1) && manager.listCell(5, 1, 13) == std::to_string(lead) && manager.listCell(5, 1, 14) == "4");
	// Joining Charlie (JOIN, row 2 now) opens it and turns it green; Alpha's
	// JOIN then greys out, and Charlie's reads LEAVE.
	CHECK(manager.listCell(5, 2, 13) == "3" && clickAt(150, 2) == 10);
	refresh();
	game::GameWorld::PlayerInfo info;
	CHECK(round.playerInfo(me, info) && info.squad == 3 && squads.expanded(3));
	CHECK(manager.listCell(5, 2, 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_LEAVE" && manager.listCellStyle(5, 2, 1).color[1] > 0.5f);
	CHECK(manager.listCell(5, 0, 10) == "HUD_TEXT_MENU_SPAWN_SQUAD_JOIN" && manager.listCellStyle(5, 0, 10).color[0] > 0.6f);
	// Leaving shuts it; Alpha stays open.
	clickAt(150, 2);
	refresh();
	CHECK(round.playerInfo(me, info) && info.squad == 0 && !squads.expanded(3) && squads.expanded(1));
	// A locked squad's lock is black.
	round.joinSquad(me, 4);
	refresh();
	CHECK(squads.expanded(4));
	int delta = -1;
	for (int r = 0; r < 16; ++r) {
		delta = manager.listCell(5, r, 13) == "4" && manager.listCell(5, r, 14) == "2" ? r : delta;
	}
	squads.clickSquadList(me, delta, 8);
	squads.update(me);
	CHECK(squads.locked(2, 4) && manager.listCellStyle(5, delta, 8).color[0] == 0);
}

// A member's row (0x007a65a0): his kit icon (HUD slot 0x64) and the
// vehicle icon's place (slot 0x60, empty on foot) in boxes, his name, both
// in his state colour (dead black, his squad green, others blue), a
// leader's green mini_Squad_<n>_small, the voice box while he has voice
// (talking yellow, muted the mute icon), and the local player's grey fill.
TEST(HudMenus_SquadMemberRowIcons)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "SpawnPoint");
	templates.registerType(3, "Soldier");
	templates.registerType(4, "Kit");
	for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
		templates.create("Soldier", name)->settings()["armor.maxHitPoints"] = "100";
	}
	templates.create("Kit", "EU_Assault")->settings()["vehicleHud.vehicleIcon"] = "Ingame\\Kits\\Icons\\kit_assault.tga";
	world::ObjectTemplate* point = templates.create("ControlPoint", "cp_eu");
	point->settings()["controlPointId"] = "2";
	point->settings()["team"] = "2";
	point->settings()["unableToChangeTeam"] = "1";
	objects.create(point, {0, 0, 0});
	objects.create(templates.create("SpawnPoint", "sp"), {0, 0, 0})->setControlPointId(2);
	game::GameWorld round(templates, objects);
	round.startRound();
	hud::HudManager hud(nullptr);
	menu::SquadMenu squads(round, hud);
	const int me = round.joinPlayer(2);
	const int mate = round.addPlayer("Mate", 2, true);
	const int other = round.addPlayer("Other", 2, true);
	const int dead = round.addPlayer("Dead", 2, true);
	for (const int id : {me, mate, other}) {
		CHECK(round.spawnSoldier(id));
	}
	round.joinSquad(me, 1);
	round.joinSquad(mate, 1);
	round.joinSquad(other, 3);
	round.joinSquad(dead, 3);
	int talking = mate, muted = -1;
	squads.voiceState = [&](int id) { return id == talking ? 1 : id == muted ? 2 : id == me ? 0 : -1; };
	squads.update(me); // the player's own squad opens
	const auto rowOf = [&](int id) {
		for (int r = 0; r < 32; ++r) {
			if (hud.listCell(5, r, 13) == std::to_string(id) && hud.listCell(5, r, 14) == "4") {
				return r;
			}
		}
		return -1;
	};
	const int mateRow = rowOf(mate), meRow = rowOf(me);
	CHECK(mateRow > 0 && meRow > 0 && rowOf(other) == -1);
	CHECK(hud.listCell(5, mateRow, 0) == "Ingame/Respawn/iconframe_box.tga" && hud.listCell(5, mateRow, 1).empty()
		&& hud.listCell(5, mateRow, 2) == "Ingame/Respawn/iconframe_box.tga");
	CHECK(hud.listCell(5, mateRow, 3) == "Ingame/Kits/Icons/kit_assault.tga");
	const auto green = hud.listCellStyle(5, mateRow, 3).color;
	CHECK(std::fabs(green[1] - 0.466666669f) < 1e-6f && hud.listCellStyle(5, mateRow, 4).color == green);
	CHECK(hud.listCell(5, mateRow, 12) == "Ingame/Respawn/icon_speaker.tga" && hud.listCellStyle(5, mateRow, 12).color[1] == 1
		&& hud.listCellStyle(5, mateRow, 12).color[2] == 0);
	// The first to join leads: his squad icon.
	game::GameWorld::PlayerInfo info;
	CHECK(round.playerInfo(me, info) && info.squadLeader);
	CHECK(hud.listCell(5, meRow, 9) == "Ingame/Player/Icons/Minimap/mini_Squad_1_small.tga"
		&& hud.listCellStyle(5, meRow, 9).iconWidth == 16 && hud.listCellStyle(5, meRow, 9).color[0] == 0.400000006f);
	CHECK(hud.listCell(5, mateRow, 9).empty() && hud.listCell(5, meRow, 12) == "Ingame/Respawn/icon_speaker.tga");
	// Charlie opened: the other blue, the dead one black with the death icon,
	// a muted voice's icon.
	muted = other;
	squads.clickSquadList(me, [&] {
		for (int r = 0; r < 32; ++r) {
			if (hud.listCell(5, r, 13) == "3" && hud.listCell(5, r, 14) == "2") {
				return r;
			}
		}
		return -1;
	}(), 12);
	squads.update(me);
	const int otherRow = rowOf(other), deadRow = rowOf(dead);
	CHECK(otherRow > 0 && deadRow > 0);
	CHECK(hud.listCellStyle(5, otherRow, 4).color[2] == 1 && hud.listCellStyle(5, otherRow, 4).color[0] == 0);
	CHECK(hud.listCell(5, otherRow, 12) == "Ingame/Respawn/icon_speakerMute.tga");
	CHECK(hud.listCell(5, deadRow, 3) == "Ingame/Scoreboard/Icons/icon_Death.tga" && hud.listCellStyle(5, deadRow, 4).color[1] == 0
		&& hud.listCellStyle(5, deadRow, 4).color[3] == 1 && hud.listCell(5, deadRow, 12).empty());
}

TEST(HudMenus_InviteList)
{
	Squads s;
	const int me = s.world.addPlayer("Me", 2, false);
	const int mate = s.world.addPlayer("Mate", 2, true);
	const int loner = s.world.addPlayer("Loner", 2, true);
	const int other = s.world.addPlayer("Other", 2, true);
	s.world.joinSquad(me, 1);
	s.world.joinSquad(mate, 1);
	s.world.joinSquad(other, 3);
	// Only a leader opens it; the members start selected.
	s.squads.setShowInviteList(mate, true);
	CHECK(!s.squads.inviteListShown());
	s.squads.setShowInviteList(me, true);
	s.squads.update(me);
	CHECK(s.hud.number("InviteListShow") == 1);
	const auto rowOf = [&](int id) {
		for (int r = 0; r < 16; ++r) {
			if (s.hud.listCell(8, r, 2) == std::to_string(id)) {
				return r;
			}
		}
		return -1;
	};
	CHECK(s.hud.listCell(8, rowOf(mate), 0) == "|cMate" && s.hud.listCell(8, rowOf(loner), 0) == "Loner");
	// The squad's header and members, then the team's header and players
	// (0x007a7ff0); a header's click does nothing.
	CHECK(s.hud.listCell(8, 0, 2) == "-1" && rowOf(mate) == 1 && s.hud.listCell(8, 2, 2) == "-1" && rowOf(loner) > 2);
	s.squads.clickInviteList(me, 0);
	// Select the loner and the one in another squad, unselect the mate.
	s.squads.clickInviteList(me, rowOf(loner));
	s.squads.clickInviteList(me, rowOf(other));
	s.squads.clickInviteList(me, rowOf(mate));
	s.squads.update(me);
	CHECK(s.hud.listCell(8, rowOf(loner), 0) == "|cLoner" && s.hud.listCell(8, rowOf(mate), 0) == "Mate");
	s.squads.applyInviteList(me);
	// The mate is out; the loner (a bot in no squad) doesn't answer the
	// invite (nothing in BF2142.exe or AIDLL reads a bot's invite mask but a
	// private squad's join, 0x004c7290); the other stays in his squad.
	CHECK(s.squadOf(mate) == 0 && s.squadOf(loner) == 0 && s.squadOf(other) == 3 && !s.squads.inviteListShown());
	// The invite's mask bit is set all the same (0x004c3190).
	CHECK((s.world.squadInvites(loner) & (1u << 1)) != 0);
}

// enhanced.botSquadInvites (not retail): offline the invited bots come over
// to the leader's squad, a bot leader's squad passing to its next member;
// a full squad takes no more; a human is only invited.
TEST(HudMenus_InviteListBotsJoin)
{
	Squads s;
	bool on = true;
	s.squads.botsTakeInvites = [&on] { return on; };
	const int me = s.world.addPlayer("Me", 2, false);
	const int lead = s.world.addPlayer("Lead", 2, true);
	const int follower = s.world.addPlayer("Follower", 2, true);
	const int human = s.world.addPlayer("Human", 2, false);
	s.world.joinSquad(lead, 2);
	s.world.joinSquad(follower, 2);
	s.world.joinSquad(me, 1);
	const auto rowOf = [&](int id) {
		for (int r = 0; r < 16; ++r) {
			if (s.hud.listCell(8, r, 2) == std::to_string(id)) {
				return r;
			}
		}
		return -1;
	};
	const auto invite = [&](std::initializer_list<int> ids) {
		s.squads.setShowInviteList(me, true);
		s.squads.update(me);
		for (int id : ids) {
			s.squads.clickInviteList(me, rowOf(id));
		}
		s.squads.applyInviteList(me);
	};
	invite({lead, human});
	game::GameWorld::PlayerInfo info;
	s.world.playerInfo(follower, info);
	CHECK(s.squadOf(lead) == 1 && s.squadOf(human) == 0 && info.squad == 2 && info.squadLeader);
	s.world.playerInfo(me, info);
	CHECK(info.squadLeader);
	// Off: retail's silence.
	on = false;
	invite({follower});
	CHECK(s.squadOf(follower) == 2);
	// Four more fill it to six; a full squad takes no more.
	on = true;
	std::vector<int> more;
	for (int i = 0; i < 5; ++i) {
		more.push_back(s.world.addPlayer("Bot" + std::to_string(i), 2, true));
	}
	invite({more[0], more[1], more[2], more[3]});
	CHECK(s.squadOf(more[0]) == 1 && s.squadOf(more[3]) == 1);
	invite({more[4]});
	CHECK(s.squadOf(more[4]) == 0);
}

TEST(HudMenus_ListClicks)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::vector<std::string> ran;
	manager.setCommandRunner([&ran](const std::string& line) { ran.push_back(line); });
	std::string out;
	for (const char* line : {"hudBuilder.createSplitNode Global Root", "hudBuilder.createListNode Root Squads 12 74 246 463 19 1",
			 "hudBuilder.setListNodeData 5", "hudBuilder.setListNodeConCmd 1 SquadMenu.singleClickNew",
			 "hudBuilder.setListNodeConCmd 2 SquadMenu.doubleClickNew"}) {
		console.execute(line, out, ConsoleAccess::Anyone);
	}
	manager.setListColumns(5, {{6, 14, 2}, {-1, 0, 0}, {24, 122, 0}, {194, 46, 2}});
	manager.setList(5, {{"1", "", "Alpha", "JOIN"}, {"", "", "  Bot", ""}});
	manager.frame(0.1f);
	// The second row, under the JOIN column (x 12 + 194 and on).
	CHECK(manager.click(12 + 200, 74 + 19 + 5));
	CHECK(ran.size() == 1 && ran[0] == "SquadMenu.singleClickNew");
	CHECK(manager.lastListClick().data == 5 && manager.lastListClick().row == 1 && manager.lastListClick().column == 3);
	CHECK(manager.listSelection(5) == 1 && manager.listCell(5, 1, 2) == "  Bot");
	// Again at once: a double click.
	manager.click(12 + 30, 74 + 19 + 5);
	CHECK(ran.size() == 3 && ran[2] == "SquadMenu.doubleClickNew" && manager.lastListClick().column == 2);
}

TEST(HudMenus_CommanderSquadList)
{
	Squads s;
	menu::CommanderMenu commander(s.world, s.hud);
	const int me = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	const int b = s.world.addPlayer("B", 2, true);
	const int c = s.world.addPlayer("C", 2, true);
	s.world.joinSquad(a, 1);
	s.world.joinSquad(b, 1);
	s.world.joinSquad(c, 4);
	s.world.setCommanderEnabled(true);
	CHECK(s.world.setCommander(2, me));
	commander.update(me);
	// A row per squad with members: Alpha, Delta.
	CHECK(s.hud.listCell(15, 0, 1) == "Alpha" && s.hud.listCell(15, 0, 4) == "2/6" && s.hud.listCell(15, 1, 13) == "4");
	// Column 4: that squad alone selected, its members shown.
	commander.click(me, 1, 4);
	commander.update(me);
	CHECK(commander.selected() == std::set<int> {4} && s.hud.number("ShowSquadMemberList") == 1);
	CHECK(s.hud.string("CurrentSquadName") == "Delta" && s.hud.string("CurrentSquadLeaderName") == "C");
	commander.click(me, 0, 1);
	commander.update(me);
	CHECK(commander.selected() == std::set<int> {1} && s.hud.listCell(15, 0, 1) == "|cAlpha");
	// 0x007ab380's modifiers: Ctrl toggles one among the others, Shift
	// takes the range from the anchor, a plain click on the only one
	// selected clears it.
	bool ctrl = false, shift = false;
	commander.ctrlHeld = [&ctrl] { return ctrl; };
	commander.shiftHeld = [&shift] { return shift; };
	ctrl = true;
	commander.click(me, 1, 1);
	CHECK((commander.selected() == std::set<int> {1, 4}));
	commander.click(me, 1, 1);
	CHECK(commander.selected() == std::set<int> {1});
	ctrl = false;
	shift = true;
	commander.click(me, 1, 1); // no anchor (4 went out): nothing
	CHECK(commander.selected() == std::set<int> {1});
	shift = false;
	commander.click(me, 0, 1); // the only one: cleared
	CHECK(commander.selected().empty());
	commander.click(me, 0, 1); // the anchor 1
	shift = true;
	commander.click(me, 1, 1); // 1 .. 4
	CHECK((commander.selected() == std::set<int> {1, 2, 3, 4}));
	shift = false;
	commander.click(me, 0, 1);
	// The tabs: closing the squad tab hides the members.
	commander.tabs.toggleSquad();
	commander.update(me);
	CHECK(s.hud.number("CommanderSquadTabShowFull") == 0 && s.hud.number("ShowSquadMemberList") == 0
		&& s.hud.number("CommanderMapTabShowFull") == 1);
	// Not the commander: clicks do nothing.
	commander.click(a, 1, 4);
	CHECK(commander.selected() == std::set<int> {1});
}

// A shown rose keeps the HUD pointer in the shipped box (0x00753e70 /
// 0x0074ce80): CommPos 150 150 + CommSize 490 300, spotted 356 234 + 83 130.
TEST(CommRose_PointerClampedToBox)
{
	hud::HudManager hud([](const std::string&, std::string&) { return false; });
	menu::CommRoses roses(hud);
	hud.setSetting("HudManager.setCommPos", {150, 150, 0, 0});
	hud.setSetting("HudManager.setCommSize", {490, 300, 0, 0});
	hud.setSetting("HudManager.setSpottedMenuPos", {356, 234, 0, 0});
	hud.setSetting("HudManager.setSpottedMenuSize", {83, 130, 0, 0});
	float x = 790, y = 10;
	CHECK(!roses.clampPointer(x, y) && x == 790 && y == 10); // no rose: free pointer
	roses.openTactical(false, false, true);
	CHECK(roses.clampPointer(x, y) && x == 640 && y == 150);
	x = 20, y = 590;
	CHECK(roses.clampPointer(x, y) && x == 150 && y == 450);
	x = 400, y = 300;
	CHECK(!roses.clampPointer(x, y) && x == 400 && y == 300);
	roses.openSpotted();
	x = 800, y = 0;
	CHECK(roses.clampPointer(x, y) && x == 439 && y == 234);
	// Counts x 0.03 x setCommMouseSensitivity 22 = 0.66 HUD units a count.
	hud.setSetting("HudManager.setCommMouseSensitivity", {22, 0, 0, 0});
	roses.openTactical(false, false, true);
	x = 400, y = 300;
	roses.movePointer(x, y, 100, -50);
	CHECK(std::fabs(x - 466) < 1e-3f && std::fabs(y - 267) < 1e-3f);
	roses.movePointer(x, y, 1000, 0);
	CHECK(x == 640);
}

// The comm roses (0x007b8310, 0x007b7130, 0x007b73d0): the string map's
// texts on the HUD, a level below an entry, the command an entry runs.
TEST(CommRose_LevelsAndCommands)
{
	hud::HudManager hud([](const std::string&, std::string&) { return false; });
	menu::CommRoses roses(hud);
	Console console(nullptr);
	std::vector<std::string> ran;
	roses.bind(console, [&ran](const std::string& line) { ran.push_back(line); });
	std::string out;
	console.execute("RadioInterface.setStringMap Interface_1:1 HUD_COMROSE_GRUNT_spotted \"Radio.sendSpottedMessage 1 VTNoVehicleType\"", out);
	console.execute("RadioInterface.setStringMap Interface_1:8 HUD_COMROSE_GRUNT_rogerthat \"game.radioMessage TCTeamAndLocalEnemies roger_that\"", out);
	console.execute("RadioInterface.setStringMap Interface_1:2 Sub \"\"", out);
	console.execute("RadioInterface.setStringMap Interface_1:2:1 Deeper \"game.radioMessage TCTeam negative\"", out);
	roses.openRadio(false);
	CHECK(roses.shown() == "Radio" && hud.number("RadioInterfaceShow") == 1 && hud.number("RadioVehicleInterfaceShow") == 0);
	CHECK(hud.string("Radio1String") == "HUD_COMROSE_GRUNT_spotted" && hud.string("Radio8String") == "HUD_COMROSE_GRUNT_rogerthat"
		&& hud.string("Radio3String").empty());
	console.execute("RadioInterface.mouseOver 8", out);
	CHECK(hud.number("Radio8MouseOver") == 1 && hud.number("Radio1MouseOver") == 0);
	console.execute("RadioInterface.selectOrder 8", out);
	CHECK(ran.size() == 1 && ran[0] == "game.radioMessage TCTeamAndLocalEnemies roger_that" && roses.shown().empty()
		&& hud.number("RadioInterfaceShow") == 0);
	// A level down, then its entry.
	roses.openRadio(false);
	console.execute("RadioInterface.selectOrder 2", out);
	menu::CommRose* radio = roses.find("Radio");
	CHECK(radio && radio->path() == "1:2" && hud.string("Radio1String") == "Deeper" && hud.string("Radio8String").empty()
		&& roses.shown() == "Radio");
	console.execute("RadioInterface.selectOrder 1", out);
	CHECK(ran.size() == 2 && ran[1] == "game.radioMessage TCTeam negative");
	// The tactical rose by role; the vehicle's radio aboard.
	roses.openTactical(false, true, true);
	CHECK(roses.shown() == "SquadLeader" && hud.number("SquadLeaderInterfaceShow") == 1);
	roses.openTactical(false, false, true);
	CHECK(roses.shown() == "Squad" && hud.number("SquadLeaderInterfaceShow") == 0);
	roses.openTactical(false, false, false);
	CHECK(roses.shown() == "Lonewolf" && hud.number("SquadInterfaceShow") == 0);
	roses.openTactical(true, true, true);
	CHECK(roses.shown() == "Commander" && hud.number("LonewolfInterfaceShow") == 0);
	roses.openRadio(true);
	CHECK(roses.shown() == "RadioVehicle" && hud.number("SquadLeaderInterfaceShow") == 0);
	roses.close();
	CHECK(roses.shown().empty());
}

// The shipped radio rose (Menu/HUD/HudSetup/Communication/Radio.con): 11
// entries, each a text and a command.
TEST(CommRose_ShippedRadio)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console(&files);
	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
	std::string out;
	console.run("ServerArchives.con", {}, out);
	hud::HudManager hud([](const std::string&, std::string&) { return false; });
	menu::CommRoses roses(hud);
	std::vector<std::string> ran;
	roses.bind(console, [&ran](const std::string& line) { ran.push_back(line); });
	CHECK(console.run("Menu/HUD/HudSetup/Communication/Radio.con", {}, out));
	CHECK(console.run("Menu/HUD/HudSetup/Communication/SquadLeader.con", {}, out));
	const menu::CommRose* radio = roses.find("Radio");
	CHECK(radio && radio->entries() == 11);
	for (int i = 1; radio && i <= 11; ++i) {
		CHECK(!radio->text(i).empty() && !radio->command(i).empty());
	}
	CHECK(radio && radio->command(7) == "Radio.callForMedic" && radio->command(3) == "game.radioMessage TCLocalGroundVehicle req_pickup");
	roses.openTactical(false, true, true);
	console.execute("SquadLeaderInterface.selectOrder 9", out);
	CHECK(ran.size() == 1 && ran[0] == "SquadLeader.sendRequest 0 0");
}

// The scoreboard's Server tab (scoreboard.setToggleShow 3, 0x007ba1a0)
// lists no players under the server's information (0x007bb540).
TEST(HudScoreboard_ServerTabListsNoPlayers)
{
	CHECK(menu::scoreboardListsPlayers(0) && menu::scoreboardListsPlayers(1) && menu::scoreboardListsPlayers(2));
	CHECK(!menu::scoreboardListsPlayers(3));
	// The tab's map (ActiveLevel, 0x00448300).
	CHECK(menu::activeLevelText("Cerbere_Landing") == "CERBERE LANDING");
	CHECK(menu::activeLevelText("bridge_at_remagen") == "BRIDGE AT REMAGEN");
}

// The scoreboard's order (0x004b94a0): score, then skillScore, then the
// fewer deaths, then the later connection (+0x1c8); a full tie keeps the
// player manager's order, which is the order the players were made, not
// their ids.
TEST(HudScoreboard_Order)
{
	using Key = menu::ScoreboardKey;
	const auto order = [](const std::vector<Key>& keys) { return menu::scoreboardOrder(keys); };
	CHECK((order({{5}, {9}, {7}}) == std::vector<size_t> {1, 2, 0}));
	CHECK((order({{5, 1}, {5, 3}, {5, 2}}) == std::vector<size_t> {1, 2, 0}));          // skillScore
	CHECK((order({{5, 1, 4}, {5, 1, 2}, {5, 1, 3}}) == std::vector<size_t> {1, 2, 0})); // fewer deaths
	CHECK((order({{0, 0, 0, 10}, {0, 0, 0, 30}, {0, 0, 0, -1}, {0, 0, 0, 20}}) == std::vector<size_t> {1, 3, 0, 2}));
	CHECK((order({{3}, {3}, {3}}) == std::vector<size_t> {0, 1, 2})); // a full tie: the list's order
	// The higher keys first: a better score wins over every later key.
	CHECK((order({{1, 9, 0, 99}, {2, 0, 9, -1}}) == std::vector<size_t> {1, 0}));
	// The host's players: made 0, 1, 2; a left player's id is taken again
	// by a later one, who comes last in the manager's list. Humans are
	// connected as they are made (0x004a8460) and again once loaded
	// (0x004a7c80); bots never.
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld world {templates, objects};
	const int a = world.addPlayer("A", 2, false);
	const int b = world.addPlayer("B", 2, true);
	const int c = world.addPlayer("C", 2, false);
	world.tick(2.0f);
	world.setPlayerConnected(c);
	game::GameWorld::PlayerInfo pa, pb, pc;
	CHECK(world.playerInfo(a, pa) && world.playerInfo(b, pb) && world.playerInfo(c, pc));
	CHECK(pa.created < pb.created && pb.created < pc.created);
	CHECK(pa.connectedAt == 0 && pb.connectedAt == -1 && pc.connectedAt == 2.0);
	CHECK(world.removePlayer(a));
	const int d = world.addPlayer("D", 2, false);
	game::GameWorld::PlayerInfo pd;
	CHECK(d == a && world.playerInfo(d, pd) && pd.created > pc.created && pd.connectedAt == 2.0);
	// All on 0 points: C (loaded later) before D (made at the same time,
	// later in the list), then the bot.
	std::vector<game::GameWorld::PlayerInfo> list {pb, pc, pd};
	std::vector<Key> keys;
	for (const auto& p : list) {
		keys.push_back({0, 0, 0, p.connectedAt});
	}
	const std::vector<size_t> rows = menu::scoreboardOrder(keys);
	CHECK(list[rows[0]].name == "C" && list[rows[1]].name == "D" && list[rows[2]].name == "B");
}

// The scoreboard's rows (0x007bb540): black when dead, green for the
// squad and the commanding player, blue friends and red enemies; the
// local row's and every odd row's backgrounds.
TEST(HudScoreboard_RowColours)
{
	menu::ScoreboardRow row;
	CHECK(menu::scoreboardStyle(row, 0).text[0] == 0 && menu::scoreboardStyle(row, 0).text[2] == 0); // dead: black
	row.alive = true;
	CHECK(menu::scoreboardStyle(row, 0).text[0] > 0.9f); // an enemy: red
	row.friendlyList = true;
	CHECK(menu::scoreboardStyle(row, 0).text[2] == 1 && menu::scoreboardStyle(row, 0).text[0] == 0); // blue
	row.sameSquad = true;
	CHECK(menu::scoreboardStyle(row, 0).text[1] > 0.4f && menu::scoreboardStyle(row, 0).text[2] < 0.1f); // green
	row.sameSquad = false;
	row.local = row.localCommands = true;
	const auto local = menu::scoreboardStyle(row, 3);
	CHECK(local.text[1] > 0.4f && local.background[3] == 0.35f);
	row.local = false;
	CHECK(menu::scoreboardStyle(row, 1).background[3] == 0.8f);
	CHECK(menu::scoreboardStyle(row, 2).background[3] == 0);
	// The HUD fills the rows' backgrounds between the side borders.
	hud::HudManager hud(nullptr);
	Console console;
	hud::registerHudConsoleMethods(console, hud);
	std::string out;
	console.execute("hudBuilder.createListNode Global Board 0 0 200 100 10 1", out);
	console.execute("hudBuilder.setListNodeData 2", out);
	console.execute("hudBuilder.setListNodeBorder 10 0 3 5", out);
	hud.setListColumns(2, {{0, 50, 0}});
	hud.setList(2, {{"a"}, {"b"}});
	hud.setListRowBackgrounds(2, {{0, 0, 0, 0}, {0.5f, 0.5f, 0.5f, 0.8f}});
	bool found = false;
	for (const auto& q : hud.frame(0)) {
		found = found || (q.color[3] == 0.8f && q.x0 == 3 && q.x1 == 195 && q.y1 - q.y0 == 10);
	}
	CHECK(found);
}

// The weapon HUD (0x007c1f10): the bar, the clips, the eternal and single
// magazines, the colours, the fire rate's icon and the overheat sound once.
TEST(HudWeapon_AmmoClipsAndHeat)
{
	Console console;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "GenericFireArm");
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates,
		{"weaponHud.clipIcon", "weaponHud.ammoIcon", "weaponHud.overheatSound", "weaponHud.hasFireRate", "weaponHud.selectIcon"});
	std::string out;
	for (const char* line : {"ObjectTemplate.create GenericFireArm rifle", "ObjectTemplate.weaponHud.clipIcon Ingame\\clip.tga",
			 "ObjectTemplate.weaponHud.ammoIcon Ingame\\ammo.tga", "ObjectTemplate.weaponHud.overheatSound S_Overheat"}) {
		console.execute(line, out);
	}
	const world::ObjectTemplate* rifle = templates.find("rifle");
	CHECK(rifle);
	hud::HudManager hud(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.weapon = rifle;
	in.rounds = 6;
	in.magSize = 30;
	in.mags = 4;
	in.nrOfMags = 5;
	in.fireRate = 2;
	CHECK(weaponHud.update(hud, in).empty());
	CHECK(hud.number("PrimaryAmmoShow") == 1 && hud.number("PrimaryAmmoBarShow") == 1 && hud.number("PrimaryClipsShow") == 1);
	CHECK(hud.string("PrimaryAmmoString") == "6" && hud.string("TotPrimaryAmmoString") == "/ 96");
	CHECK(hud.string("PrimaryClipString") == "(3)" && hud.number("PrimaryClip3Show") == 1);
	// Magazines without end (nrOfMags -1): the loaded one's rounds in all.
	menu::WeaponHudInput endless = in;
	endless.mags = endless.nrOfMags = -1;
	weaponHud.update(hud, endless);
	CHECK(hud.string("TotPrimaryAmmoString") == "/ 6" && hud.number("PrimaryEternalMagsShow") == 1);
	CHECK(hud.number("PrimaryClips") == -1 && hud.number("PrimaryClipStringShow") == 0);
	weaponHud.update(hud, in);
	CHECK(hud.string("PrimaryClipPathString") == "Ingame/clip.tga" && hud.number("PrimaryAmmoIconShow") == 0);
	CHECK(hud.number("PrimaryAmmoColorGreen") < 0.2f); // 6 / 30 is under 0.3: the low colour
	CHECK(hud.string("FireRateIconPathString") == "Ingame/Weapons/Icons/Hud/firerate_2.tga" && hud.number("FireRateIconShow") == 1);
	in.rounds = 20;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoColorGreen") == 1);
	// No magazine: the eternal icon and no text.
	in.magSize = -1;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryEternalShow") == 1 && hud.string("PrimaryAmmoString").empty());
	CHECK(hud.number("PrimaryAmmoIconShow") == 1 && hud.string("PrimaryAmmoIconPathString") == "Ingame/ammo.tga");
	// One round a magazine: single fire.
	in.magSize = 1;
	in.rounds = 1;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimarySingleFireShow") == 1);
	// The overheat's sound once each time.
	in.overheated = true;
	CHECK(weaponHud.update(hud, in) == "S_Overheat");
	CHECK(weaponHud.update(hud, in).empty());
	in.overheated = false;
	weaponHud.update(hud, in);
	in.overheated = true;
	CHECK(weaponHud.update(hud, in) == "S_Overheat");
}

// The item selection (0x0079c290, 0x0079be20, 0x0079c050): packed from slot
// 0 upwards in descending item-index order by default, the item
// in hand selected, closed when the timer runs out.
TEST(HudItemSelection_SlotsAndTimer)
{
	hud::HudManager hud(nullptr);
	Console console;
	menu::ItemSelection items;
	items.bind(console);
	items.open({{1, "knife.tga"}, {3, "rifle.tga"}, {8, "", false}}, 3);
	items.update(hud, 0.1f);
	CHECK(hud.number("ShowItemSelect") == 1 && hud.number("ItemSelectActive") == 1);
	CHECK(hud.string("Item0Index") == "8" && hud.string("Item1Icon") == "rifle.tga" && hud.number("ItemSlot0Alpha") == 0.4f);
	CHECK(hud.string("Item2Index") == "1" && hud.number("ItemSlot3Active") == 0);
	items.update(hud, 2.0f);
	CHECK(hud.number("ShowItemSelect") == 0);
	std::string out;
	console.execute("ItemSelection.setReverseItems 0", out);
	items.open({{1, "knife.tga"}, {3, "rifle.tga"}}, 1);
	items.update(hud, 0);
	CHECK(hud.string("Item0Index") == "1" && hud.number("ItemSelectActive") == 0);
}

// The vehicle HUD's seat dots (0x007a28e0, BfOccupiedVehicleNode
// 0x007e1520), its texts, and the map's vehicle markers (0x00781680,
// 0x00793b60, 0x0077dd70).
// The position keys' outcomes (0x004bda00): a refusal is what shows the
// passengers' names (event 0/5).
TEST(HudVehicle_PositionKeyOutcomes)
{
	using game::GameWorld;
	const auto outcome = [](auto edit) {
		GameWorld::SeatKeyInput in;
		in.current = 0;
		in.wanted = 1;
		in.seats = 3;
		edit(in);
		return GameWorld::seatKey(in);
	};
	CHECK(outcome([](auto&) {}) == GameWorld::SeatKey::Move);
	CHECK(outcome([](auto& in) { in.wanted = 0; }) == GameWorld::SeatKey::Refused);   // own seat
	CHECK(outcome([](auto& in) { in.firing = true; }) == GameWorld::SeatKey::Refused); // mid-shot
	CHECK(outcome([](auto& in) { in.occupant = 7; }) == GameWorld::SeatKey::Refused);  // a human there
	CHECK(outcome([](auto& in) {
		in.occupant = 7;
		in.occupantAi = true;
	}) == GameWorld::SeatKey::Swap);
	CHECK(outcome([](auto& in) {
		in.occupant = 7;
		in.occupantAi = in.requesterAi = true;
	}) == GameWorld::SeatKey::Ignored);
	CHECK(outcome([](auto& in) { in.wanted = 5; }) == GameWorld::SeatKey::Ignored); // no such seat
	CHECK(outcome([](auto& in) { in.wantedToggles = false; }) == GameWorld::SeatKey::Refused); // a pod array
	CHECK(outcome([](auto& in) {
		in.wantedToggles = false;
		in.occupant = 7;
		in.occupantAi = true;
	}) == GameWorld::SeatKey::Swap);
	CHECK(outcome([](auto& in) {
		in.currentToggles = false;
		in.wanted = 0;
	}) == GameWorld::SeatKey::Ignored); // sitting in one: the key does nothing
}

TEST(HudVehicle_SeatsAndMarkers)
{
	CHECK(menu::seatDotState(false, false, 0, 0, true) == 4);
	CHECK(menu::seatDotState(true, true, 2, 2, true) == 1);
	CHECK(menu::seatDotState(true, true, 0, 0, true) == 2);
	CHECK(menu::seatDotState(true, false, 2, 2, true) == 7);
	CHECK(menu::seatDotState(true, false, 0, 2, true) == 5);
	CHECK(menu::seatDotState(true, false, 0, 2, false) == 6);
	hud::HudManager hud(nullptr);
	Console console;
	hud::registerHudConsoleMethods(console, hud);
	std::string out;
	console.execute("hudBuilder.createOccupiedNode Global Dot1 0 6 -32 8 8", out);
	console.execute("hudBuilder.setOccupiedNodePosVariable 0 OccupyingPlayerPos1X", out);
	console.execute("hudBuilder.setOccupiedNodePosVariable 1 OccupyingPlayerPos1Y", out);
	console.execute("hudBuilder.setOccupiedNodeData 1", out);
	console.execute("hudBuilder.setNodeSize 16 19", out);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.armor = 0.25f;
	in.speed = 12.4f;
	in.altitude = 30.2f;
	in.seats = {{2, 72, 12}};
	vehicleHud.update(hud, in);
	CHECK(hud.string("VehicleArmorString") == "25" && hud.string("SpeedString") == "120" && hud.string("AltitudeString") == "31");
	CHECK(hud.number("VehicleArmorColorGreen") < 0.2f);
	bool dot = false;
	for (const auto& q : hud.frame(0)) {
		dot = dot || (q.texture.find("vehiclePositionPlayerBlue") != std::string::npos && q.x0 == 78 && q.y0 == -20 && q.x1 - q.x0 == 8 && q.y1 - q.y0 == 8);
	}
	CHECK(dot);
	using R = menu::MapRelation;
	CHECK(menu::vehicleRelation(false, true, 0, 1, 1) == R::Own);
	CHECK(menu::vehicleRelation(true, false, 2, 1, 1) == R::Enemy);
	CHECK(menu::vehicleRelation(false, false, 0, 0, 1) == R::Neutral);
	CHECK(menu::vehicleRelation(false, false, 0, 1, 1) == R::Friendly);
	const auto blue = menu::mapRelationColor(R::Friendly);
	const auto green = menu::mapRelationColor(R::Friendly, true);
	const auto red = menu::mapRelationColor(R::Enemy);
	const auto neutral = menu::mapRelationColor(R::Neutral);
	CHECK(blue[2] > blue[1] && blue[1] > blue[0]);
	CHECK(green[1] > green[0] && green[1] > green[2]);
	CHECK(red[0] > red[1] && red[0] > red[2]);
	CHECK(neutral[0] == 1 && neutral[1] == 1 && neutral[2] == 1);
	// A vehicle's colour comes from its rider (0x00781900): the local player's own (a Titan's
	// gun seat) is the team's blue, or his squad's green, not the neutral white.
	menu::MateInput self;
	self.sharesVehicle = true;
	CHECK(menu::vehicleMapColor(R::Own, &self) == blue);
	self.localSquad = self.squad = 2;
	CHECK(menu::vehicleMapColor(R::Own, &self) == green);
	menu::MateInput mate;
	mate.localSquad = 2;
	mate.squad = 3;
	CHECK(menu::vehicleMapColor(R::Friendly, &mate) == blue);
	mate.squad = 2;
	CHECK(menu::vehicleMapColor(R::Friendly, &mate) == green);
	CHECK(menu::vehicleMapColor(R::Enemy, &mate) == red);
	CHECK(menu::vehicleMapColor(R::Friendly, nullptr) == blue);
	CHECK(menu::vehicleMapColor(R::Neutral, nullptr) == neutral);
	// The radio line's flash: yellow the first half of each second, for its 12 s.
	CHECK(menu::radioFlashOn(12, 3.25f) && !menu::radioFlashOn(12, 3.75f) && !menu::radioFlashOn(0, 3.25f));
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates,
		{"vehicleHud.miniMapIcon", "vehicleHud.miniMapIconSize", "vehicleHud.showOnEnemyMinimap", "vehicleHud.usePlayerIcon"});
	console.execute("ObjectTemplate.create PlayerControlObject tank", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIcon Ingame\\mini_tank.tga", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIconSize 20/35", out);
	const world::ObjectTemplate* tank = templates.find("tank");
	CHECK(tank);
	menu::VehicleMarker marker;
	CHECK(menu::vehicleMarker(*tank, R::Friendly, false, false, marker));
	CHECK(marker.texture == "Ingame/mini_tank.tga" && marker.width == 20 && marker.height == 35);
	CHECK(!menu::vehicleMarker(*tank, R::Enemy, false, false, marker));
	CHECK(menu::vehicleMarker(*tank, R::Enemy, false, true, marker)); // spotted
	console.execute("ObjectTemplate.vehicleHud.showOnEnemyMinimap 1", out);
	CHECK(menu::vehicleMarker(*tank, R::Enemy, false, false, marker));
	// usePlayerIcon without an icon of its own (the drop pods, the parachute): its rider's stands for it
	// (0x00794e53, before the own icon's 0x00794e8c); an enemy's stays hidden and no one's has nothing to draw.
	console.execute("ObjectTemplate.create PlayerControlObject pod", out);
	console.execute("ObjectTemplate.vehicleHud.usePlayerIcon 1", out);
	const world::ObjectTemplate* pod = templates.find("pod");
	CHECK(pod);
	for (const R relation : {R::Own, R::Friendly}) {
		marker = {};
		CHECK(menu::vehicleMarker(*pod, relation, false, false, marker) && marker.asPlayer);
	}
	CHECK(!menu::vehicleMarker(*pod, R::Enemy, false, false, marker));
	CHECK(!menu::vehicleMarker(*pod, R::Neutral, false, false, marker));
	console.execute("ObjectTemplate.vehicleHud.miniMapIcon Ingame\\mini_aa.tga", out);
	CHECK(menu::vehicleMarker(*pod, R::Friendly, false, false, marker) && marker.asPlayer);
	CHECK(menu::vehicleMarker(*pod, R::Neutral, false, false, marker) && !marker.asPlayer && marker.texture == "Ingame/mini_aa.tga");
	CHECK(!menu::vehicleMarker(*pod, R::Enemy, false, false, marker));
}

// The passengers' names (0x007a34f0) and the scoreboard's squads
// (0x007baed0 / 0x007ba570).
TEST(HudVehicle_PassengersAndScoreboardSquads)
{
	std::vector<menu::SeatDot> seats(4);
	seats[0].occupant = "Driver";
	seats[0].relation = 3;
	seats[2].occupant = "Gunner";
	seats[2].relation = 2;
	const auto lines = menu::passengerLines(seats);
	CHECK(lines[1].text == "1. Driver" && lines[1].colour[1] == 1);
	CHECK(lines[0].text == "3. Gunner" && std::fabs(lines[0].colour[1] - 0.6f) < 1e-6f);
	CHECK(lines[2].text.empty());
	hud::HudManager hudManager(nullptr);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.seats = seats;
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("OccupyingPlayerName2Show") == 1 && hudManager.string("OccupyingPlayerName2String") == "1. Driver");
	CHECK(hudManager.number("OccupyingPlayerName3Show") == 0);
	// Their panel (VehiclePassengersShow, 0x007a3064) shows only while the
	// 5 s timer (0x0079fdd0) runs: started by entering a seat or a refused
	// position key, restarted by another, stopped by leaving the vehicle.
	CHECK(hudManager.number("VehiclePassengersShow") == 0);
	in.seconds = 0.1f;
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 0);
	vehicleHud.showPassengers();
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 1);
	in.seconds = 4.8f;
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 1);
	vehicleHud.showPassengers();
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 1);
	in.seconds = 0.3f;
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 0);
	vehicleHud.showPassengers();
	vehicleHud.update(hudManager, in);
	vehicleHud.clear(hudManager);
	CHECK(hudManager.number("VehiclePassengersShow") == 0);
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("VehiclePassengersShow") == 0);
	in.seconds = 0;
	// The heavy IFV's repair cells (0x007a1e50): cell n at +0x336 + n,
	// RepairCell(n+1)Active (RepairCell0Active, +0x335, is never set).
	hudManager.set("RepairCell0Active", 7);
	in.repairCells = {true, false, true};
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("RepairCell1Active") == 1 && hudManager.number("RepairCell2Active") == 0
		&& hudManager.number("RepairCell3Active") == 1 && hudManager.number("RepairCell0Active") == 7);
	in.repairCells = {false};
	vehicleHud.update(hudManager, in);
	CHECK(hudManager.number("RepairCell1Active") == 0 && hudManager.number("RepairCell3Active") == 1); // the others kept
	// The walkers' step (0x007a0940): sin(2 pi x time / length) + 1, 0 for
	// a cycle under 0.3 s or none; kept without an animation system.
	CHECK(menu::mechFootValue(-1, -1) == 0 && menu::mechFootValue(0.29f, 0.1f) == 0);
	CHECK(std::fabs(menu::mechFootValue(2, 0.5f) - 2) < 1e-5f && std::fabs(menu::mechFootValue(2, 1.5f)) < 1e-5f);
	CHECK(std::fabs(menu::mechFootValue(2, 3) - 1) < 1e-5f); // past the length: 1
	in.walking = true;
	in.walkLength = 1.6f;
	in.walkTime = 0.4f;
	vehicleHud.update(hudManager, in);
	CHECK(std::fabs(hudManager.number("MechFootAnimationValue") - 2 * 57.29578f) < 1e-3f); // degrees
	in.walking = false;
	in.walkTime = 1.2f;
	vehicleHud.update(hudManager, in);
	CHECK(std::fabs(hudManager.number("MechFootAnimationValue") - 2 * 57.29578f) < 1e-3f); // degrees

	std::vector<menu::ScoreboardMember> members {
		{0, 2, false, 30, 0, 3, 1, 50}, {1, 0, false, 20, 0, 2, 2, 0}, {2, 1, true, 10, 0, 1, 0, 0}, {3, 2, false, 5, 0, 0, 4, 30}};
	const auto rows = menu::scoreboardBySquad(members);
	CHECK(rows.size() == 7);
	CHECK(rows[0].member == -1 && rows[0].squad == -1 && !rows[0].totals && rows[1].member == 2);
	CHECK(rows[2].member == -1 && rows[2].squad == 2 && rows[2].score == 35 && rows[2].deaths == 5 && rows[2].ping == 40);
	CHECK(rows[3].member == 0 && rows[4].member == 3);
	CHECK(rows[5].squad == 0 && rows[5].totals && rows[6].member == 1);
}

// The weapon HUD's range finder (0x007c1470) and the second gun's prefix.
TEST(HudWeapon_RangeFinderAndSecondary)
{
	world::ObjectTemplate rifle(1, "GenericFireArm", "rifle", 1);
	rifle.settings()["weaponHud.hasRangeFinder"] = "1";
	hud::HudManager hudManager(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.weapon = &rifle;
	in.magSize = 30;
	in.rounds = 10;
	in.mags = 2;
	weaponHud.update(hudManager, in);
	CHECK(hudManager.string("TargetDistanceString") == "999" && hudManager.string("TargetCoordXString") == "999");
	in.rangeHit = true;
	in.targetDistance = 123.4f;
	in.target = {10.4f, 20.6f, 30.2f};
	weaponHud.update(hudManager, in);
	CHECK(hudManager.string("TargetDistanceString") == "123");
	CHECK(hudManager.string("TargetCoordXString") == "10" && hudManager.string("TargetCoordYString") == "-30"
		&& hudManager.string("TargetCoordZString") == "21");
	menu::WeaponHud second;
	second.update(hudManager, in, true);
	CHECK(hudManager.string("SecondaryAmmoString") == "10" && hudManager.string("TotSecondaryAmmoString") == "/ 40");
}

TEST(HudWeapon_RangeFinderDefaultsOn)
{
	world::ObjectTemplate rifle(1, "GenericFireArm", "rifle", 1);
	hud::HudManager hudManager(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.weapon = &rifle;
	in.rangeHit = true;
	in.targetDistance = 14;
	CHECK(!menu::weaponHasRangeFinder(nullptr));
	CHECK(menu::weaponHasRangeFinder(&rifle));
	hudManager.setString("TargetDistanceString", "196");
	weaponHud.update(hudManager, in);
	CHECK(hudManager.string("TargetDistanceString") == "14");

	world::ObjectTemplate launcher(1, "GenericFireArm", "launcher", 2);
	launcher.settings()["weaponHud.hasDistanceCounter"] = "1";
	in.weapon = &launcher;
	in.burstDistance = 37;
	weaponHud.update(hudManager, in);
	CHECK(hudManager.string("TargetDistanceString") == "37");

	world::ObjectTemplate disabled(1, "GenericFireArm", "disabled", 3);
	disabled.settings()["weaponHud.hasRangeFinder"] = "0";
	CHECK(!menu::weaponHasRangeFinder(&disabled));
	in.weapon = &disabled;
	weaponHud.update(hudManager, in);
	CHECK(hudManager.string("TargetDistanceString") == "37");
}

// The Titan silos' map icons (miniMapInfo "all", 0x00636220; the layers of
// 0x0077dee0 / 0x0077df60; the reload wipe of 0x0078a990) and the wedge's
// pieces.
TEST(HudVehicle_SiloReloadIcons)
{
	Console console;
	std::string out;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates,
		{"vehicleHud.miniMapIcon", "vehicleHud.miniMapIconSize", "vehicleHud.miniMapInfo", "vehicleHud.miniMapReloadIcon",
			"vehicleHud.miniMapBackgroundIcon", "vehicleHud.spottedIcon"});
	console.execute("ObjectTemplate.create PlayerControlObject missile_silo", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIcon Ingame\\Vehicles\\Icons\\Minimap\\mini_reloadComposite", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapReloadIcon Ingame\\Vehicles\\Icons\\Minimap\\mini_reload", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapBackgroundIcon Ingame\\Vehicles\\Icons\\Minimap\\mini_titanSilo", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIconSize 32", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapInfo All", out);
	const world::ObjectTemplate* silo = templates.find("missile_silo");
	CHECK(silo);
	const menu::MapIcons& icons = menu::mapIcons(*silo);
	CHECK(icons.info == 2 && icons.size[0] == 32 && icons.size[1] == 32 && icons.spottedSize == 16);
	CHECK(menu::iconFrame(icons.background, 3) == "Ingame/Vehicles/Icons/Minimap/mini_titanSilo_03.dds");
	CHECK(menu::iconFrame("Ingame/x/kit.tga", 3) == "Ingame/x/kit.tga");
	CHECK(&menu::mapIcons(*silo) == &icons); // read once
	using R = menu::MapRelation;
	CHECK(std::fabs(menu::reloadSweep(30, 120, R::Friendly) - 6.2831855f / 4) < 1e-5f);
	CHECK(menu::reloadSweep(0, 120, R::Enemy) == 0 && menu::reloadSweep(60, 120, R::Neutral) == 0);
	// A quarter turn of a 2 x 2 square about its centre: its top right
	// quarter; three quarters: three of the four.
	const std::vector<std::array<float, 4>> square {{0, 0, 0, 0}, {2, 0, 1, 0}, {2, 2, 1, 1}, {0, 2, 0, 1}};
	const auto area = [](const std::vector<std::vector<std::array<float, 4>>>& pieces) {
		float sum = 0;
		for (const auto& p : pieces) {
			for (size_t i = 0; i < p.size(); ++i) {
				const auto& a = p[i];
				const auto& b = p[(i + 1) % p.size()];
				sum += (a[0] * b[1] - b[0] * a[1]) * 0.5f;
			}
		}
		return std::fabs(sum);
	};
	const auto quarter = hud::sweepPieces(square, 1, 1, 6.2831853f / 4);
	CHECK(quarter.size() == 1 && std::fabs(area(quarter) - 1) < 1e-4f);
	for (const auto& corner : quarter[0]) {
		CHECK(corner[0] >= 1 - 1e-4f && corner[1] <= 1 + 1e-4f); // right of centre, above it
	}
	CHECK(std::fabs(area(hud::sweepPieces(square, 1, 1, 6.2831853f * 0.75f)) - 3) < 1e-4f);
	CHECK(std::fabs(area(hud::sweepPieces(square, 1, 1, 6.2831853f / 8)) - 0.5f) < 1e-4f);
	CHECK(hud::sweepPieces(square, 1, 1, 7).size() == 1 && hud::sweepPieces(square, 1, 1, 0).empty());
}

// The votes' HUD lines (the client's vote view 0x005740e0, its tick
// 0x00573ae0, the lines 0x005725e0).
TEST(HudVotes_Lines)
{
	menu::VoteMessages votes;
	std::vector<std::string> lines;
	votes.localize = [](const std::string& id) {
		if (id == "HUD_HUD_KICKVOTE_PLAYER_START_REMOTE") return std::string("#PLAYERNAME1# vs #PLAYERNAME2#");
		if (id == "HUD_HUD_KICKVOTE_PLAYER_STAT") return std::string("#YESVOTES#/#NEEDED# #PLAYERNAME#");
		if (id == "HUD_HUD_KICKVOTE_MAP_START_LOCAL") return std::string("#PLAYERNAME# #MAPNAME# #MINUTES#");
		if (id == "HUD_HUD_KICKVOTE_UNABLE_TO_ISSUE") return std::string("wait #MINUTES#");
		return id;
	};
	votes.playerName = [](int id) { return id == 1 ? std::string("Me") : id == 2 ? std::string("Bob") : std::string("Eve"); };
	votes.mapName = [](int) { return std::string("Sidi_Power_Plant"); };
	votes.onLine = [&](const std::string& s) { lines.push_back(s); };
	votes.localPlayer = 1;
	// Eve starts a kick of Bob: the remote start line, again every 5 s
	// until we vote; the count every 30 s.
	votes.handle({2, 0, 2, 3, 0, 4, 90});
	CHECK(lines.size() == 1 && lines[0] == "Eve vs Bob");
	for (int i = 0; i < 30 * 5 + 1; ++i) {
		votes.tick(1.0f / 30);
	}
	CHECK(lines.size() == 2);
	votes.handle({2, 4, 2, 1, 0, 0, 0}); // we say yes
	CHECK(lines.back() == "HUD_HUD_KICKVOTE_VOTE_YES");
	for (int i = 0; i < 30 * 26; ++i) {
		votes.tick(1.0f / 30);
	}
	CHECK(lines.size() == 4 && lines.back() == "2/4 Bob"); // the starter and us
	votes.handle({2, 3, 2, 3, 0, 0, 0});
	CHECK(lines.back() == "HUD_HUD_KICKVOTE_PLAYER_KICKED" && !votes.running());
	// Our own map vote: the local start line; then 300 s before the next.
	votes.handle({1, 0, 5, 1, 0, 3, 120});
	CHECK(lines.back() == "Me Sidi Power Plant 2");
	votes.handle({1, 1, 5, 1, 0, 0, 0});
	CHECK(lines.back() == "HUD_HUD_KICKVOTE_MAP_STAYS");
	CHECK(!votes.mayStart(1, 2, false) && lines.back() == "wait 5");
	CHECK(!votes.mayStart(2, 1, false) && lines.back() == "HUD_HUD_KICKVOTE_CANNOT_KICK_SELF");
	CHECK(!votes.mayStart(2, 3, true) && lines.back() == "HUD_HUD_KICKVOTE_CANNOT_KICK_HOST");
	// A refusal goes to the starter only.
	const size_t before = lines.size();
	votes.handle({2, 6, 2, 3, 0, 0, 0});
	CHECK(lines.size() == before);
	votes.handle({2, 7, 2, 1, 0, 0, 0});
	CHECK(lines.back() == "HUD_HUD_KICKVOTE_UNABLE_TO_START_VOTE");
}

// A voter's start line is the HUD's question of kind 6 (0x005725e0 line 7
// → 0x0079e440, shown without the accept/reject prompt, 0x0079c720 case
// 6); c_GIYes / c_GINo answer it and cast the vote (0x0079d6e0 case 6 →
// 0x00572390: 0 yes, 1 no, once; not by a kick's target). The starter and
// the target get the local line and no question (0x0079e290).
TEST(HudVotes_VoterAnswersTheQuestion)
{
	menu::VoteMessages votes;
	menu::HudQuestions questions;
	std::vector<std::string> lines;
	std::vector<menu::VoteMessages::Cast> sent;
	votes.localize = [](const std::string& id) {
		return id == "HUD_HUD_KICKVOTE_PLAYER_START_REMOTE" ? std::string("#PLAYERNAME1# vs #PLAYERNAME2#") : id;
	};
	votes.playerName = [](int id) { return id == 1 ? std::string("Me") : id == 2 ? std::string("Bob") : std::string("Eve"); };
	votes.onLine = [&](const std::string& s) { lines.push_back(s); };
	votes.onVoteQuestion = [&](int kind, const std::string& line) { questions.ask(menu::HudQuestions::Vote, kind, line); };
	votes.onVoteQuestionGone = [&] { questions.forget(menu::HudQuestions::Vote); };
	questions.onLine = [&](const std::string& s) { lines.push_back(s); };
	questions.onAnswer = [&](const menu::HudQuestions::Question& q, bool yes, bool) {
		menu::VoteMessages::Cast cast;
		if (q.kind == menu::HudQuestions::Vote && votes.castVote(q.value, yes, cast)) {
			sent.push_back(cast);
		}
	};
	votes.localPlayer = 1;
	votes.handle({2, 0, 2, 3, 0, 4, 90}); // Eve starts a kick of Bob
	CHECK(lines.size() == 1 && lines[0] == "Eve vs Bob");
	CHECK(questions.front() && questions.front()->kind == menu::HudQuestions::Vote && questions.front()->value == 2);
	questions.answer(false);
	CHECK(sent.size() == 1 && sent[0].kind == 2 && sent[0].target == 2 && sent[0].choice == 1);
	CHECK(!questions.front());
	// Counted as cast: the start line stops coming back.
	for (int i = 0; i < 30 * 6; ++i) {
		votes.tick(1.0f / 30);
	}
	CHECK(lines.size() == 1);
	votes.handle({2, 1, 2, 3, 0, 0, 0}); // it fails
	// Bob's view of a kick against him: the local line, no question.
	menu::VoteMessages bob;
	menu::HudQuestions bobQuestions;
	bob.playerName = votes.playerName;
	bob.localPlayer = 2;
	bool asked = false;
	bob.onVoteQuestion = [&](int, const std::string&) { asked = true; };
	bob.onVoteQuestionGone = [&] { bobQuestions.forget(menu::HudQuestions::Vote); };
	bobQuestions.ask(menu::HudQuestions::Vote, 2, "an old one");
	bob.handle({2, 0, 2, 3, 0, 4, 90});
	menu::VoteMessages::Cast cast;
	CHECK(!asked && !bobQuestions.front() && !bob.castVote(2, true, cast));
}

// The commander's order to a squad is the leader's question (2/0x1a,
// 0x00756b60 case 0x1a -> 0x0079e440 with kind 2). A local round asks when
// the order is issued while we lead the squad, an identical one again
// included; a joined game on the message once the order is there (state and
// message arrive in either order); a member hears nothing. The answer
// takes the order asked about only.
TEST(HudCommanderOrder_QuestionAndStaleAnswers)
{
	menu::CommanderOrderPrompt local;
	// Leading, an order appears: asked. The same serial next frame: not again.
	CHECK(!local.poll(false, true, 2, 1, 0));
	CHECK(local.poll(false, true, 2, 1, 1));
	CHECK(local.current(2, 1, 1));
	CHECK(!local.poll(false, true, 2, 1, 1));
	// An identical order issued again carries a new serial: a new question.
	CHECK(local.poll(false, true, 2, 1, 2));
	CHECK(!local.current(2, 1, 1) && local.current(2, 1, 2));
	// Cancelled, then a new one: asked again; the old question is stale.
	CHECK(!local.poll(false, true, 2, 1, 0));
	CHECK(local.poll(false, true, 2, 1, 3));
	CHECK(!local.current(2, 1, 2));
	// Another squad's old order is not asked when we take the lead there,
	// and the old question is no answer for it.
	CHECK(!local.poll(false, false, 2, 1, 3));
	CHECK(!local.poll(false, true, 2, 4, 9));
	CHECK(!local.current(2, 4, 9));
	CHECK(local.poll(false, true, 2, 4, 10) && local.current(2, 4, 10));

	// A joined game: the message first, the order after.
	menu::CommanderOrderPrompt joined;
	joined.notice();
	CHECK(!joined.poll(true, true, 1, 3, 0));
	CHECK(joined.poll(true, true, 1, 3, 5) && joined.current(1, 3, 5));
	CHECK(!joined.poll(true, true, 1, 3, 5)); // asked once
	// The order first, the message after.
	CHECK(!joined.poll(true, true, 1, 3, 6));
	joined.notice();
	CHECK(joined.poll(true, true, 1, 3, 6) && joined.current(1, 3, 6) && !joined.current(1, 3, 5));
	// A member's HUD ignores the message (it does not wait for a promotion).
	joined.notice();
	CHECK(!joined.poll(true, false, 1, 3, 7));
	CHECK(!joined.poll(true, true, 1, 3, 7));

	// The question itself: kind 2, answered by c_GIYes, timed out unanswered.
	menu::HudQuestions questions;
	std::vector<std::pair<bool, bool>> answers;
	questions.onAnswer = [&](const menu::HudQuestions::Question& q, bool yes, bool quiet) {
		CHECK(q.kind == menu::HudQuestions::CommanderOrder);
		answers.push_back({yes, quiet});
	};
	questions.ask(menu::HudQuestions::CommanderOrder, 1, "order");
	questions.answer(true);
	CHECK(answers.size() == 1 && answers[0] == std::make_pair(true, false) && !questions.front());
	questions.ask(menu::HudQuestions::CommanderOrder, 1, "order");
	questions.tick(31);
	CHECK(answers.size() == 2 && answers[1] == std::make_pair(false, true));
}

// The commander's request icon (0x0079fe10): off with nothing asking, then it flips every second.
TEST(HudCommander_RequestIconBlinks)
{
	menu::RequestIconBlink blink;
	CHECK(!blink.update(false, 0.1f));
	CHECK(blink.update(true, 0.1f)); // the first frame flips it on
	CHECK(blink.update(true, 0.4f) && blink.update(true, 0.4f)); // 0.2 s left
	CHECK(!blink.update(true, 0.4f)); // flipped off
	CHECK(!blink.update(false, 0.1f));
	CHECK(!blink.update(true, 0.1f)); // the held timer runs on from 1 s
}

// The scoreboard's kick box (0x007bc590 types 10 / 11 -> 0x00573f20):
// silent while a vote runs, else the start's checks (self, the host, the
// wait after one's own start).
TEST(HudVotes_ScoreboardKickStart)
{
	menu::VoteMessages votes;
	std::vector<std::string> lines;
	votes.onLine = [&](const std::string& s) { lines.push_back(s); };
	votes.playerName = [](int) { return std::string("P"); };
	votes.localPlayer = 1;
	CHECK(votes.mayStartKick(2, false));
	CHECK(!votes.mayStartKick(1, false) && lines.back() == "HUD_HUD_KICKVOTE_CANNOT_KICK_SELF");
	CHECK(!votes.mayStartKick(2, true) && lines.back() == "HUD_HUD_KICKVOTE_CANNOT_KICK_HOST");
	votes.handle({2, 0, 3, 4, 0, 2, 90}); // another's kick runs
	const size_t before = lines.size();
	CHECK(!votes.mayStartKick(2, false) && lines.size() == before);
	votes.handle({2, 1, 3, 4, 0, 0, 0}); // it fails
	CHECK(!votes.running() && votes.mayStartKick(2, false));
}

// After a mutiny against him (0x005740e0 cases 2 / 3: the target's slot
// 0x144(5.0)) the commander who lost command (0x00591950 stamps +0x128)
// can't apply again for 5 minutes (0x007d7050), told the minutes left.
TEST(HudVotes_MutinyBarsTheCommander)
{
	menu::VoteMessages votes;
	std::vector<std::string> lines;
	votes.onLine = [&](const std::string& s) { lines.push_back(s); };
	votes.playerName = [](int) { return std::string("P"); };
	votes.localPlayer = 1;
	votes.setCommanding(true);
	votes.handle({3, 0, 1, 2, 0, 2, 90}); // a mutiny against us
	votes.setCommanding(false);
	votes.handle({3, 3, 1, 2, 0, 0, 0}); // passed
	CHECK(!votes.mayApplyForCommander() && lines.back() == "HUD_HUD_COMMANDER_CANNOT_APPLY_FOR_MINUTES");
	for (int i = 0; i < 30 * 250; ++i) {
		votes.tick(1 / 30.0f);
	}
	CHECK(!votes.mayApplyForCommander() && lines.back() == "HUD_HUD_COMMANDER_CANNOT_APPLY_FOR_MINUTE");
	for (int i = 0; i < 30 * 51; ++i) {
		votes.tick(1 / 30.0f);
	}
	CHECK(votes.mayApplyForCommander());
	// A failed mutiny bars no one; another's mutiny doesn't bar us.
	menu::VoteMessages other;
	other.localPlayer = 1;
	other.handle({3, 0, 1, 2, 0, 2, 90});
	other.handle({3, 1, 1, 2, 0, 0, 0});
	CHECK(other.mayApplyForCommander());
	other.handle({3, 0, 4, 2, 0, 2, 90});
	other.handle({3, 3, 4, 2, 0, 0, 0});
	CHECK(other.mayApplyForCommander());
}

// The commander screen's squad panel (0x007ab790): a squad's order picture
// in its row and the panel, orderNew while it has a request; the squad info
// bar (0x007a0f80).
TEST(HudMenus_CommanderSquadPanelAndInfo)
{
	Squads s;
	menu::CommanderMenu commander(s.world, s.hud);
	const int me = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	s.world.joinSquad(a, 4);
	s.world.setCommanderEnabled(true);
	CHECK(s.world.setCommander(2, me));
	CHECK(s.world.issueOrder(2, 4, game::GameWorld::OrderType::MapMove, 10, 10, me));
	commander.update(me);
	commander.click(me, 0, 4);
	commander.update(me);
	// The panel shows the squad's own (the leader's) order, not the commander's (0x007ab790, slot 0x10).
	CHECK(s.hud.listCell(15, 0, 2).empty());
	CHECK(s.world.issueSquadLeaderOrder(a, game::GameWorld::OrderType::MapMove, 10, 10));
	commander.update(me);
	CHECK(s.hud.listCell(15, 0, 2) == "Ingame/Commander/Orders/orderMove.tga");
	CHECK(s.hud.string("SquadOrderPicturePathString") == "Ingame/Commander/Orders/orderMove.tga"
		&& s.hud.number("ShowSquadOrderPicture") == 1);
	CHECK(s.hud.string("SquadLeaderKitPicturePathString") == "Ingame/Commander/kits/icon_kit_dead.tga");
	CHECK(s.world.storeSquadRequest(2, 4, 1, {0, 0, 0}));
	commander.update(me);
	CHECK(s.hud.listCell(15, 0, 2) == "Ingame/Commander/Orders/orderNew.tga");
	// The info bar: the commander's, and a squad member's.
	menu::updateSquadInfo(s.hud, s.world, me, false, {});
	CHECK(s.hud.number("ShowCommanderIcon") == 1 && s.hud.string("SquadInfoText") == "HUD_HUD_SQUADINFO_COMMANDER");
	menu::updateSquadInfo(s.hud, s.world, me, true, {});
	CHECK(s.hud.number("SquadInfoBarShow") == 0);
	menu::updateSquadInfo(s.hud, s.world, a, false, {});
	CHECK(s.hud.number("ShowSquadIcon") == 1 && s.hud.string("SquadInfoIconPath") == "Ingame/SquadInfo/icon_squad4.tga"
		&& s.hud.string("SquadInfoText") == "HUD_HUD_SQUADINFO_SQUADLEADER");
}

// The HUD's questions (0x0079e440 / 0x0079d1b0 / 0x0079e320 / 0x0079e170):
// one per kind, the front the one with the least time left, its lines,
// the answer, the timeout's quiet no and line.
TEST(HudQuestions_AskAnswerAndTimeout)
{
	menu::HudQuestions q;
	std::vector<std::string> lines;
	std::vector<std::tuple<int, int, bool, bool>> answers; // kind, value, yes, quiet
	q.localize = [](const std::string& id) { return id; };
	std::string events; // c a clear, q a question line, l a personal line, a an answer
	q.onLine = [&](const std::string& line) { lines.push_back(line); events += 'l'; };
	q.onQuestion = [&](const std::string& line) { lines.push_back(line); events += 'q'; };
	q.onClear = [&events] { events += 'c'; };
	q.onAnswer = [&](const menu::HudQuestions::Question& asked, bool yes, bool quiet) {
		answers.push_back({asked.kind, asked.value, yes, quiet});
		events += 'a';
	};
	q.ask(menu::HudQuestions::Invite, 3, "invited to Charlie");
	CHECK(lines.size() == 2 && lines[0] == "invited to Charlie" && lines[1] == "HUD_HUD_SQUAD_RECIEVED_ACCEPT_REJECT");
	CHECK(events == "clq"); // the question text a personal line (0x0079c720), the prompt the question line
	q.tick(5);
	q.ask(menu::HudQuestions::CommanderOffer, 1, "commander of the PAC");
	// The invite has 15 s left, the offer 20: the invite stays in front.
	CHECK(q.front() && q.front()->kind == menu::HudQuestions::Invite);
	events.clear();
	q.answer(true);
	// The answered question's lines go first (0x0079d6e0), then the next's.
	CHECK(events == "caclq");
	CHECK(answers.size() == 1 && std::get<0>(answers[0]) == menu::HudQuestions::Invite && std::get<1>(answers[0]) == 3
		&& std::get<2>(answers[0]) && !std::get<3>(answers[0]));
	CHECK(q.front() && q.front()->kind == menu::HudQuestions::CommanderOffer && lines.back() == "HUD_HUD_SQUAD_RECIEVED_ACCEPT_REJECT");
	// Unanswered for its 20 s: a quiet no and the timed-out line.
	q.tick(19.9f);
	CHECK(answers.size() == 1);
	events.clear();
	q.tick(0.2f);
	CHECK(events == "cal");
	CHECK(answers.size() == 2 && std::get<0>(answers[1]) == menu::HudQuestions::CommanderOffer && !std::get<2>(answers[1])
		&& std::get<3>(answers[1]));
	CHECK(lines.back() == "HUD_TEXT_MENU_COMMANDER_APPLICATION_TIMED_OUT" && !q.front());
	q.answer(true); // nothing asked
	CHECK(answers.size() == 2);
}

// The radio's spam check (player slot 0x340, 0x00591d40; the reset in the
// player's tick 0x0059bd80).
TEST(RadioSpam_CountBlockAndReset)
{
	menu::RadioSpam spam; // 6 messages, 6 s, 30 s blocked
	double now = 100;
	for (int i = 0; i < 6; ++i) {
		spam.tick(false, now);
		CHECK(!spam.check(true, false, now));
		now += 0.5;
	}
	spam.tick(false, now);
	CHECK(spam.check(true, false, now)); // the seventh within the interval: refused
	CHECK(spam.secondsLeft(now) == 31);  // the block's clock starts at the refusal
	// Blocked for radioBlockedDurationTime from then.
	now += 29;
	spam.tick(false, now);
	CHECK(spam.check(true, false, now));
	now += 1.5;
	spam.tick(false, now);
	CHECK(!spam.check(true, false, now));
	// Under the limit the count goes after radioSpamInterval; a commander may
	// say twice as many.
	now += 7;
	spam.tick(true, now);
	CHECK(spam.count == 0);
	for (int i = 0; i < 12; ++i) {
		CHECK(!spam.check(true, true, now));
	}
	CHECK(spam.check(true, true, now));
	// Not counted (a spot by the local player): never refused under the limit.
	menu::RadioSpam spots;
	for (int i = 0; i < 20; ++i) {
		CHECK(!spots.check(false, false, now));
	}
}

// The local player's gate on the game's timer (0x00666070): six messages
// 4 s of game time apart are all said however fast the ticks run, and a
// spot refused at the limit is silent (0x0042d110), so a spot whose voice
// is refused too tells the block once (0x004b2b60).
TEST(RadioSpam_GameTimerAndSilentSpot)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld round(templates, objects);
	menu::RadioSpamGate gate(round);
	int told = 0, lastSeconds = 0;
	const auto tell = [&](int seconds) {
		++told;
		lastSeconds = seconds;
	};
	const auto run = [&](double seconds) {
		for (int i = 0; i < static_cast<int>(std::lround(seconds * 30)); ++i) {
			round.tick(1.0f / 30.0f);
		}
	};
	run(1);
	for (int i = 0; i < 12; ++i) {
		CHECK(!gate.message(false, tell)); // each 4 s on: the count went at 6 s
		run(4);
	}
	CHECK(told == 0);
	// Six within the interval, then the spot (not counted) and its voice.
	for (int i = 0; i < 6; ++i) {
		CHECK(!gate.message(false, tell));
	}
	CHECK(gate.spot(false));
	CHECK(told == 0);
	CHECK(gate.message(false, tell));
	CHECK(told == 1 && lastSeconds == 31);
	// The block lasts 30 s of game time.
	run(29);
	CHECK(gate.message(false, tell));
	CHECK(told == 2 && lastSeconds == 2);
	run(1.5);
	CHECK(!gate.message(false, tell));
}

// The crosshair's parts (0x007be770): the raw spread by deviationFactor;
// min/maxVisualDeviation clamp only the unread Crosshair*Pos.
TEST(HudWeapon_CrosshairVisualDeviation)
{
	auto parts = menu::crosshairParts(1.5f, 10);
	CHECK(parts.offset == 15 && parts.right == 415 && parts.left == 364 && parts.up == 265 && parts.down == 316);
	parts = menu::crosshairParts(4.0f, 10);
	CHECK(parts.offset == 40 && parts.right == 440 && parts.left == 339 && parts.up == 240 && parts.down == 341);
	// The template's deviationFactor; the visual limits move nothing.
	world::ObjectTemplate rifle(1, "GenericFireArm", "rifle", 1);
	CHECK(menu::crosshairParts(0.21f, &rifle).offset == 3);
	rifle.settings()["weaponHud.deviationFactor"] = "20";
	rifle.settings()["weaponHud.minVisualDeviation"] = "15";
	rifle.settings()["weaponHud.maxVisualDeviation"] = "23";
	CHECK(menu::crosshairParts(0.5f, &rifle).offset == 10);
	CHECK(menu::crosshairParts(9.0f, &rifle).offset == 180);
	// The machine guns' circle parts take the raw spread, past the clamp.
	parts = menu::crosshairParts(1.5f, 10);
	CHECK(parts.circleUp == 266 && parts.circleRight == 423 && parts.circleDown == 317 && parts.circleLeft == 371);
	// Set on the HUD with the weapon's deviation: an LMG's tightens as it fires.
	hud::HudManager hudManager(nullptr);
	world::ObjectTemplate mg(2, "GenericFireArm", "eu_mg", 1);
	menu::updateSoldierWeaponHud(hudManager, &mg, 2.0f, false, false, true);
	CHECK(hudManager.number("CrossCircleLeftPos") == 366 && hudManager.number("CrossCircleRightPos") == 428);
	menu::updateSoldierWeaponHud(hudManager, &mg, 0.5f, false, false, true);
	CHECK(hudManager.number("CrossCircleLeftPos") == 381 && hudManager.number("CrossCircleRightPos") == 413
		&& hudManager.number("CrossCircleDownPos") == 307 && hudManager.number("CrossCircleUpPos") == 276);
}

// The Titans' consoles and shields on the HUD (0x0044b680 case 0x32,
// 0x00448850): all shown from the round's start, cleared at the destroyed
// part's guiIndex when it has sendDestroyedHudEvent.
TEST(HudTitan_StrategicObjects)
{
	world::ObjectTemplate console2(1, "PlayerControlObject", "as_titan_console_01", 1);
	console2.settings()["vehicleHud.sendDestroyedHudEvent"] = "1";
	console2.settings()["vehicleHud.guiIndex"] = "2";
	world::ObjectTemplate shield(2, "PlayerControlObject", "as_titan_forcefield", 1);
	shield.settings()["vehicleHud.sendDestroyedHudEvent"] = "1"; // no guiIndex: 0
	world::ObjectTemplate gun(3, "PlayerControlObject", "as_titan_aa", 1);
	gun.settings()["vehicleHud.guiIndex"] = "3"; // no sendDestroyedHudEvent
	menu::StrategicObjects objects;
	hud::HudManager hudManager(nullptr);
	objects.update(hudManager, 1);
	CHECK(hudManager.number("FriendlyStrategicObject0Show") == 1 && hudManager.number("EnemyStrategicObject2Show") == 1);
	objects.destroyed(2, &console2);
	objects.destroyed(2, &gun);
	objects.destroyed(0, &shield);
	objects.update(hudManager, 1);
	CHECK(hudManager.number("EnemyStrategicObject2Show") == 0 && hudManager.number("EnemyStrategicObject3Show") == 1);
	CHECK(hudManager.number("FriendlyStrategicObject2Show") == 1 && hudManager.number("EnemyStrategicObject0Show") == 1);
	objects.destroyed(2, &shield);
	objects.update(hudManager, 2);
	CHECK(hudManager.number("FriendlyStrategicObject0Show") == 0 && hudManager.number("EnemyStrategicObject0Show") == 1);
	objects.reset();
	CHECK(objects.shown(2, 0) && objects.shown(2, 2));
}

// The demo's playback and camera (DemoCamera.h: 0x004b32d0, 0x004b3b90,
// 0x005f9e30, 0x005fa130, 0x005f8f40, 0x00434610).
TEST(HudMenus_DemoPlaybackAndCamera)
{
	dice::hfe::host::DemoPlayback demo;
	double carry = 0;
	CHECK(demo.advance(30, carry) == 30);
	demo.speed = 50;
	CHECK(demo.advance(3, carry) == 1 && demo.advance(1, carry) == 1); // 1.5, then 0.5 + 0.5
	CHECK(demo.togglePause() && demo.speed == 0 && demo.advance(30, carry) == 0);
	demo.ended = true;
	CHECK(!demo.togglePause() && demo.speed == 0); // refused at the end
	demo.restart();
	CHECK(demo.togglePause() && demo.speed == 100);
	CHECK(std::abs(demo.fovY() - 1.1780972f) < 1e-4f); // 90 degrees x 300 / 400
	dice::hfe::host::DemoCamera& camera = demo.camera;
	CHECK(camera.mode == dice::hfe::host::DemoCamera::Mode::Free);
	const auto eligible = [](int id) { return id == 3 || id == 7; };
	camera.toggle(eligible); // from free: the current (none: 0) on
	CHECK(camera.mode == dice::hfe::host::DemoCamera::Mode::Follow && camera.followed == 3);
	camera.step(1, eligible);
	CHECK(camera.followed == 7);
	camera.step(1, eligible); // wraps through 255
	CHECK(camera.followed == 3);
	camera.step(-1, eligible);
	CHECK(camera.followed == 7);
	camera.toggle(eligible);
	CHECK(camera.mode == dice::hfe::host::DemoCamera::Mode::Free);
	CHECK(!camera.step(1, [](int) { return false; }) && camera.mode == dice::hfe::host::DemoCamera::Mode::Free);
	// Following: 2 m behind along the camera's yaw, looking at the target.
	const float at[3] = {10, 5, 20};
	const auto look = camera.follow(at, 0);
	CHECK(std::abs(look.eye[0] - 10) < 1e-4f && std::abs(look.eye[2] - 18) < 1e-4f && std::abs(look.yaw) < 1e-4f);
}

// Camera files recorded and played (DemoCamera.h: 0x005f9630, 0x005f9cd0,
// 0x005fa210; the quaternions 0x006ac740 / 0x006ac870 / 0x006ac980).
TEST(HudMenus_DemoCameraFiles)
{
	namespace dc = dice::hfe::host::demo_camera;
	using dice::hfe::net::CameraKeyframe;
	float rows[9], back[9], q[4];
	dc::rowsFromYawPitch(0.7f, -0.3f, rows);
	dc::quaternionFromRows(rows, q);
	dc::rowsFromQuaternion(q, back);
	for (int i = 0; i < 9; ++i) {
		CHECK(std::abs(rows[i] - back[i]) < 1e-5f);
	}
	float yaw = 0, pitch = 0;
	dc::yawPitchOfRows(back, yaw, pitch);
	CHECK(std::abs(yaw - 0.7f) < 1e-5f && std::abs(pitch + 0.3f) < 1e-5f);
	dc::rowsFromYawPitch(3.0f, 0.1f, rows); // a near half turn: the trace branch's other side
	dc::quaternionFromRows(rows, q);
	dc::rowsFromQuaternion(q, back);
	CHECK(std::abs(rows[6] - back[6]) < 1e-5f && std::abs(rows[8] - back[8]) < 1e-5f);
	const float a[4] = {0, 0, 0, 1}, b[4] = {0, 1, 0, 0};
	dc::slerp(a, b, 0.5f, q); // a half turn about y, blended halfway
	CHECK(std::abs(q[1] - 0.70710677f) < 1e-5f && std::abs(q[3] - 0.70710677f) < 1e-5f);

	// The recorder: the ring of four starts at the origin, so the first
	// frames are pulled to it; one frame each tick gone by.
	dice::hfe::host::DemoCameraRecorder recorder;
	CameraKeyframe now;
	now.position[0] = 8;
	recorder.record(2, 100, now);
	CHECK(recorder.frames().size() == 2 && recorder.frames()[0].tick == 100 && recorder.frames()[1].tick == 101);
	CHECK(recorder.frames()[0].position[0] == 2); // (0 + 0 + 0 + 8) / 4
	for (int i = 0; i < 3; ++i) {
		recorder.record(1, 102 + i, now);
	}
	CHECK(recorder.frames().back().position[0] == 8 && recorder.frames().back().tick == 104);

	// The track: a free frame each tick from 10, x the tick; a follow frame
	// at 20, then an attached one keeping its follow values.
	std::vector<CameraKeyframe> file;
	for (uint32_t t = 10; t < 20; ++t) {
		CameraKeyframe f;
		f.tick = t;
		f.position[0] = static_cast<float>(t);
		file.push_back(f);
	}
	CameraKeyframe follow;
	follow.tick = 20;
	follow.mode = 1;
	follow.followed = 5;
	follow.follow[2] = 4; // distance
	file.push_back(follow);
	CameraKeyframe attached = follow;
	attached.tick = 21;
	attached.attached = true;
	attached.followed = 0; // not in the file: the slot's last
	attached.follow[2] = 0;
	file.push_back(attached);
	for (uint32_t t = 22; t < 26; ++t) {
		CameraKeyframe f;
		f.tick = t;
		file.push_back(f);
	}
	dice::hfe::host::DemoCameraTrack track(file);
	dice::hfe::host::DemoCamera camera;
	dice::hfe::host::DemoCameraTrack::Pose pose;
	CHECK(track.update(12, 0.5f, camera, pose) && !pose.follow && std::abs(pose.position[0] - 12.5f) < 1e-5f);
	for (uint32_t t = 13; t < 20; ++t) {
		CHECK(track.update(t, 0, camera, pose)); // a frame a tick: the slot read into holds the last one read
	}
	CHECK(track.update(20, 0.25f, camera, pose) && pose.follow && !pose.attached && camera.followed == 5);
	CHECK(std::abs(camera.distance - 4) < 1e-5f); // 4 blended with the attached frame's kept 4
	CHECK(track.update(21, 0, camera, pose) && pose.follow && pose.attached && camera.followed == 5);
	CHECK(track.update(22, 0, camera, pose) && !pose.follow);
	CHECK(!track.update(23, 0, camera, pose) && track.ended()); // the file read out: the demo ends
	// Without the sync the first frame plays when the camera starts.
	dice::hfe::host::DemoCameraTrack late(file, false);
	CHECK(late.update(1000, 0, camera, pose) && std::abs(pose.position[0] - 10) < 1e-5f);

	CHECK(dice::hfe::host::demoCameraPath("match1") == "Demos/match1-def.bf2142cam");
	CHECK(dice::hfe::host::demoCameraPath("c:\\x\\a.bf2142demo") == "c:/x/a.bf2142demo-def.bf2142cam");
}

// The commander rose's and squad leader rose's rows (main.cpp's
// Commander.zoomCommander 0x007d7be0, detailedView 0x007d8db0,
// spottedMouseOver 0x00751f80, CommanderMenu.sendRadioMessage 0x007a9f60,
// SquadLeader.sendRequestForOrder 0x007c7cd0, issueSquadRequest 0x007d6820).
TEST(HudMenus_CommanderWheelZoom)
{
	CHECK(menu::commanderWheelZoom(0, 1) == 1);
	CHECK(menu::commanderWheelZoom(1, 1) == 2);
	CHECK(menu::commanderWheelZoom(2, 1) == 2);
	CHECK(menu::commanderWheelZoom(2, -1) == 1);
	CHECK(menu::commanderWheelZoom(1, -1) == 0);
	CHECK(menu::commanderWheelZoom(0, -1) == 0);
	CHECK(menu::commanderWheelZoom(0, 20) == 2);
	CHECK(menu::commanderWheelZoom(2, -20) == 0);
}

TEST(HudMenus_CommanderRoseRows)
{
	CHECK(menu::commanderZoomStep(0) == 1 && menu::commanderZoomStep(1) == 2 && menu::commanderZoomStep(2) == 0);
	game::GameWorld::PlayerInfo me;
	me.position = {5, 0, 7};
	const std::pair<float, float> view {100, 200};
	CHECK(menu::detailedViewPoint(&view, &me) == view);
	CHECK((menu::detailedViewPoint(nullptr, &me) == std::pair<float, float> {5, 7}));
	Squads s;
	menu::spottedMouseOver(s.hud, 3);
	CHECK(s.hud.number("Spotted3MouseOver") == 1 && s.hud.number("Spotted1MouseOver") == 0 && s.hud.number("Spotted11MouseOver") == 0);
	menu::spottedMouseOver(s.hud, 11);
	CHECK(s.hud.number("Spotted3MouseOver") == 0 && s.hud.number("Spotted11MouseOver") == 1);
	// sendRadioMessage: each selected squad, the spam check on the first.
	menu::CommanderMenu commander(s.world, s.hud);
	const int cmd = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	const int b = s.world.addPlayer("B", 2, true);
	s.world.joinSquad(a, 1);
	s.world.joinSquad(b, 4);
	s.world.setCommanderEnabled(true);
	CHECK(s.world.setCommander(2, cmd));
	commander.update(cmd);
	bool ctrl = true;
	commander.ctrlHeld = [&ctrl] { return ctrl; };
	commander.click(cmd, 0, 1);
	commander.click(cmd, 1, 4); // squad 4's members shown
	commander.click(cmd, 0, 1);
	CHECK(commander.tabs.squadMembers);
	std::vector<std::pair<int, bool>> said;
	commander.sendRadioMessage([&said](int squad, bool first) { said.push_back({squad, first}); });
	CHECK((said == std::vector<std::pair<int, bool>> {{1, true}, {4, false}}));
	CHECK(!commander.tabs.squadMembers);
	// sendRequestForOrder: req_new_order to the commander, then kind 1.
	std::vector<std::string> voices;
	int kind = -1;
	menu::sendRequestForOrder([&voices](int channel, const std::string& voice) { voices.push_back(std::to_string(channel) + voice); },
		[&kind](int k) { kind = k; });
	CHECK(voices == std::vector<std::string> {"2req_new_order"} && kind == 1);
	// issueSquadRequest places the order the T press prepared (0x00753b40): a move at the view's point, or at an object
	// tag under the crosshair an attack, a defend of the player's team, a move for no team.
	int placedKind = -1;
	float placedX = -1, placedZ = -1;
	uint32_t placedObject = 0;
	const auto place = [&](int k, float x, float z, uint32_t o) { placedKind = k, placedX = x, placedZ = z, placedObject = o; };
	CHECK(!menu::issueSquadRequest(menu::prepareRoseOrder(false, 0, 0, false, 0, 0, 0, 1), place) && placedKind < 0);
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(true, 30, 40, false, 0, 0, 0, 1), place) && placedKind == 4
		&& placedX == 30 && placedZ == 40);
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(true, 30, 40, true, 2, 70, 80, 1), place) && placedKind == 5
		&& placedX == 70 && placedZ == 80);
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(true, 30, 40, true, 1, 70, 80, 1, 55), place) && placedKind == 6
		&& placedObject == 55);
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(true, 30, 40, false, 0, 0, 0, 1, 55), place) && placedObject == 0);
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(true, 30, 40, true, 0, 70, 80, 1), place) && placedKind == 5); // neutral
	CHECK(menu::issueSquadRequest(menu::prepareRoseOrder(false, 0, 0, true, -1, 70, 80, 1), place) && placedKind == 4);
	CHECK(std::string(menu::leaderOrderVoice(5, false)) == "attack_position" && std::string(menu::leaderOrderVoice(5, true)) == "attack_object"
		&& std::string(menu::leaderOrderVoice(6, false)) == "defend" && std::string(menu::leaderOrderVoice(4, false)) == "move");
}

// The squad panel's voice icons (0x007aaf10) and the tactical rose's
// all-squads row (0x007ac8f0 with +0x1e4).
TEST(HudMenus_CommanderVoiceAndAllSquads)
{
	Squads s;
	menu::CommanderMenu commander(s.world, s.hud);
	const int cmd = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	const int b = s.world.addPlayer("B", 2, true);
	const int c = s.world.addPlayer("C", 2, true);
	s.world.joinSquad(a, 1);
	s.world.joinSquad(b, 2);
	s.world.joinSquad(c, 3);
	s.world.setCommanderEnabled(true);
	CHECK(s.world.setCommander(2, cmd));
	std::vector<int> tutorials;
	commander.voice = [&](int player) { return player == a ? 1 : player == b ? 2 : 0; };
	commander.onTutorial = [&tutorials](int index) { tutorials.push_back(index); };
	commander.update(cmd);
	CHECK(s.hud.listCell(15, 0, 3) == "Ingame/Commander/voip/voip_icon_blocked.tga");
	CHECK(s.hud.listCell(15, 1, 3) == "Ingame/Commander/voip/voip_icon_transmitting.tga");
	CHECK(s.hud.listCell(15, 2, 3).empty());
	CHECK(tutorials == std::vector<int> {0x26});
	commander.voice = [&](int player) { return player == c ? 3 : player == b ? 2 : 0; };
	commander.update(cmd);
	CHECK(s.hud.listCell(15, 2, 3) == "Ingame/Commander/voip/voip_icon_distorted.tga");
	CHECK((tutorials == std::vector<int> {0x26, 0x26, 0x27}));
	// The all-squads row: last, selected, not a squad to click.
	commander.localize = [](const std::string& id) { return id == "SELECTED_ALL_SQUADS" ? "All squads" : id; };
	commander.allSquads = true;
	commander.update(cmd);
	CHECK(s.hud.listCell(15, 3, 1) == "|c All squads");
	commander.click(cmd, 3, 1);
	CHECK(commander.selected().empty());
	commander.allSquads = false;
	commander.update(cmd);
	CHECK(s.hud.listCell(15, 3, 1).empty());
}

namespace {

// A world for the HUD with the players given (a joined game's, as
// NametagsTest's).
struct RadarWorld : host::HudWorld {
	std::vector<PlayerInfo> players;
	std::vector<uint32_t> vehicles;
	bool joined() const override { return true; }
	int localPlayer() const override { return 0; }
	bool playerInfo(int player, PlayerInfo& out) const override
	{
		for (const PlayerInfo& p : players) {
			if (p.id == player) {
				out = p;
				return true;
			}
		}
		return false;
	}
	std::vector<PlayerInfo> playerList() const override { return players; }
	Scores scores(int) const override { return {}; }
	float tickets(int) const override { return 0; }
	int commander(int) const override { return -1; }
	std::vector<ControlPointInfo> controlPointList() const override { return {}; }
	std::vector<int> spawnablePoints(int) const override { return {}; }
	int spawnChoice(int) const override { return -1; }
	std::vector<VehicleInfo> vehicleList() const override { return {}; }
	std::vector<int> vehicleOccupants(uint32_t) const override { return {}; }
	float hitPoints(uint32_t) const override { return 100; }
	float objectHealth(uint32_t) const override { return 1; }
	bool squadOrder(int, int, bool, SquadOrder&) const override { return false; }
	int squadOrderState(int, int) const override { return 0; }
	std::vector<SquadRequest> squadRequests(int) const override { return {}; }
	const world::Object* soldier() const override { return nullptr; }
	const world::Object* vehicle() const override { return nullptr; }
	float health() const override { return 1; }
	Weapon heldWeapon() const override { return {}; }
	Weapon seatGroupWeapon(int) const override { return {}; }
	std::vector<uint32_t> spottedVehicles() const override { return vehicles; }
};

} // namespace

// The squad radar's markers (menu::radarMarkers): an enemy on foot's own
// decoy (the round he threw carrying a TargetObject of TTDecoy) within 60 m
// shows instead of him (0x00508590, 0x0075bd30 matching its player); one in
// a vehicle stays where he is, as does one near another's decoy; the
// reports' vehicles by their miniMapIcon (0x00790d60).
TEST(HudRadar_DecoyAndVehicleMarkers)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld round(templates, objects);
	templates.registerType(1, "TargetObject");
	templates.registerType(2, "PlayerControlObject");
	templates.registerType(3, "GenericProjectile");
	world::ObjectTemplate* decoyTemplate = templates.create("TargetObject", "DecoyObject");
	decoyTemplate->settings()["targetType"] = "TTDecoy";
	templates.create("GenericProjectile", "Bp1_Decoy_Projectile")->children().push_back({"DecoyObject", {}, {}});
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	tank->settings()["vehicleHud.miniMapIcon"] = "Ingame/mini_tank.tga";
	const uint32_t car = objects.create(tank, {100, 0, 100})->id();
	objects.find(car)->setRotation({135, 0, 0});
	const int thrower = round.addPlayer("Thrower", 2, false);
	const int far = round.addPlayer("Far", 2, false);
	const int other = round.addPlayer("Other", 2, false);
	CHECK(round.launchProjectile("Bp1_Decoy_Projectile", {40, 0, 10}, {0, 0, 0}, thrower));
	CHECK(round.launchProjectile("Bp1_Decoy_Projectile", {40, 0, 10}, {0, 0, 0}, far));
	RadarWorld world;
	game::GameWorld::PlayerInfo onFoot;
	onFoot.id = thrower;
	onFoot.alive = true;
	onFoot.position = {10, 0, 10};
	onFoot.yaw = 90;
	game::GameWorld::PlayerInfo riding = onFoot;
	riding.id = 60;
	riding.vehicle = car;
	riding.position = {20, 0, 10};
	game::GameWorld::PlayerInfo farAway = onFoot;
	farAway.id = far;
	farAway.position = {-200, 0, 10};
	farAway.yaw = -45;
	game::GameWorld::PlayerInfo near = onFoot;
	near.id = other;
	near.position = {30, 0, 10};
	world.players = {onFoot, riding, farAway, near};
	auto markers = menu::radarMarkers(world, round, {thrower, 60, far, other});
	CHECK(markers.size() == 4);
	if (markers.size() == 4) {
		CHECK(markers[0].x == 40 && markers[0].z == 10); // at his decoy
		CHECK(markers[1].x == 100 && markers[1].z == 100 && markers[1].texture == "Ingame/mini_tank.tga");
		CHECK(markers[2].x == -200);                     // too far from his
		CHECK(markers[3].x == 30);                       // the decoys aren't his
		CHECK(markers[0].texture == "Ingame/Player/Icons/Minimap/mini_Soldier.dds" && markers[0].size == 16);
		CHECK(markers[0].yaw == 90 && markers[2].yaw == -45);
	}
	// The reports' vehicle.
	world.vehicles = {car};
	auto gunner = riding;
	gunner.id = 61;
	world.players.push_back(gunner);
	markers = menu::radarMarkers(world, round, {riding.id, gunner.id});
	CHECK(markers.size() == 1 && markers[0].texture == "Ingame/mini_tank.tga" && markers[0].x == 100 && markers[0].size == 16);
	CHECK(markers.size() == 1 && markers[0].yaw == 135);
}

TEST(HudRadar_CommanderUavShowsOneWalkerWhenThePulseCrosses)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld round(templates, objects);
	templates.registerType(1, "PlayerControlObject");
	auto* mech = templates.create("PlayerControlObject", "as_heavy_mech");
	const std::string icon = "Ingame/Vehicles/Icons/Minimap/mini_mech.tga";
	mech->settings()["vehicleHud.miniMapIcon"] = icon;
	const uint32_t walker = objects.create(mech, {250, 120, 100}, {135, 0, 0})->id();
	const uint32_t outside = objects.create(mech, {305, 0, 100})->id();
	RadarWorld world;
	game::GameWorld::PlayerInfo driver;
	driver.id = 1;
	driver.alive = true;
	driver.team = 1;
	driver.vehicle = walker;
	driver.position = {240, 120, 100};
	auto gunner = driver;
	gunner.id = 2;
	gunner.position = {260, 120, 100};
	auto other = driver;
	other.id = 3;
	other.vehicle = outside;
	world.players = {driver, gunner, other};
	round.noteCommanderUse(2, game::GameWorld::CommanderAbility::Uav, 200, 100);

	Console console;
	hud::HudManager hud(nullptr);
	hud::registerHudConsoleMethods(console, hud);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Minimap", "hudBuilder.setMaxiPos -300/-300",
			 "hudBuilder.setMaxiSize 600/600", "hudBuilder.setMiniPos 245/-291", "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1"}) {
		console.execute(line, out);
	}
	hud.setMap("map.dds", -512, -512, 1024, 1024);
	hud.set("MapFullSize", 1);
	const auto sample = [&](float dt, bool expectBeep, int team) {
		round.tick(dt);
		hud.tickMapTurn(dt, false);
		hud.setMapMarkers({});
		CHECK(main::appendCommanderUavContacts(hud, world, round, team) == expectBeep);
		std::vector<hud::HudQuad> contacts;
		for (const auto& quad : hud.frame(0)) {
			CHECK(quad.texture.find("mini_Soldier") == std::string::npos);
			if (quad.texture == "Menu/HUD/Texture/" + icon) {
				contacts.push_back(quad);
			}
		}
		return contacts;
	};
	CHECK(sample(0.2f, false, 2).empty());
	const auto hit = sample(0.5854f, true, 2);
	CHECK(hit.size() == 1);
	if (hit.size() == 1) {
		CHECK(hit[0].rotation == 135 && hit[0].color[0] == 1 && hit[0].color[1] == 0 && hit[0].color[2] == 0);
	}
	const auto fade = sample(0.55f, false, 2);
	CHECK(fade.size() == 1 && std::fabs(fade[0].color[3] - 0.5f) < 0.01f);
	CHECK(sample(0.26f, false, 2).empty());
	CHECK(sample(0.75f, true, 2).size() == 1);
	CHECK(sample(0, false, 1).empty());
}

// The gunships' horizon (0x007a2b50) and climb arrow: a banked, pitched
// vehicle moves the bar; the climb is degrees for the compass strip.
TEST(HudVehicle_HorizonAndClimb)
{
	hud::HudManager hud(nullptr);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	vehicleHud.update(hud, in);
	CHECK(hud.number("VehicleBanking") == 0 && hud.number("AngleOfAttack") == 296);
	in.rightY = -0.5f; // rolled right 30 degrees
	in.forwardY = 0.2f; // nose up
	in.climb = 5;
	vehicleHud.update(hud, in);
	CHECK(std::fabs(hud.number("VehicleBanking") + 30.0f) < 1e-3f); // counter-rolls (clockwise-positive quads)
	CHECK(hud.number("AngleOfAttack") == std::ceil(0.2f * 100.0f + 296.0f));
	// 4 pi / maxClimbSpeed(10) x 5 x 0.1 rad = 0.628 rad = 36 degrees
	CHECK(std::fabs(hud.number("VehicleElevationSpeedAngle") - 36.0f) < 1e-2f);
	vehicleHud.update(hud, in); // retail's "easing" assigns both terms: no accumulation
	CHECK(std::fabs(hud.number("VehicleElevationSpeedAngle") - 36.0f) < 1e-2f);
}

// The revive calls of a soldier that is down (0x00587b90, 0x00585df0): 0x37
// as he goes down with no call made, 0x36 for each fresh fire press while
// down, while fewer than 3 calls are made (the automatic one counts); none
// where this game doesn't say his calls; a revive (event 0x19) or a new
// soldier counts again.
TEST(Radio_ReviveCalls)
{
	// Down, PlayerInfo::soldier reads 0 (the player isn't alive): the
	// soldier seen before is the one calling.
	menu::ReviveCalls calls;
	CHECK(calls.step(1, 10, false, false, true) == 0);
	CHECK(calls.step(1, 0, true, true, true) == 0x37); // goes down holding fire: the automatic call
	CHECK(calls.step(1, 0, true, true, true) == 0);    // still held: no fresh press
	CHECK(calls.step(1, 0, true, false, true) == 0);
	int manual = 0;
	for (int i = 0; i < 5; ++i) {
		manual += calls.step(1, 0, true, true, true) == 0x36;
		calls.step(1, 0, true, false, true);
	}
	CHECK(manual == 2); // +0x330 < 3 with the automatic call counted
	calls.step(1, 10, false, false, true); // revived: +0x330 cleared
	CHECK(calls.step(1, 0, true, false, true) == 0x37); // down again: the automatic call again
	manual = 0;
	for (int i = 0; i < 5; ++i) {
		manual += calls.step(1, 0, true, true, true) == 0x36;
		calls.step(1, 0, true, false, true);
	}
	CHECK(manual == 2);
	calls.step(1, 0, false, false, true); // dead
	CHECK(calls.step(1, 11, false, false, true) == 0); // a new soldier
	CHECK(calls.step(1, 0, true, false, true) == 0x37);
	CHECK(calls.step(2, 20, false, false, false) == 0); // another game's player
	CHECK(calls.step(2, 20, true, true, false) == 0);
	CHECK(calls.step(3, 0, true, false, true) == 0); // no soldier
}

// The map's radio call markers (menu::MapCalls; 0x007918d0 case
// 0x33..0x37, 0x00790d60, 0x007840c0, the flags +0x7c..+0x7e): a
// teammate's call the local kit answers marks him 12 s in the call's icon;
// an enemy's, one the kit can't answer and the local player's own don't;
// his own call marks the teammates who can answer it for the next draw.
TEST(HudMap_RadioCallMarkers)
{
	menu::MapCalls calls;
	menu::MapCalls::Kit medic;
	medic.heal = true;
	menu::MapCalls::Kit engineer;
	engineer.repair = true;
	menu::MapCalls::Kit support;
	support.ammo = true;
	// Local player 1 (team 2, a medic).
	calls.call(5, 2, 0x33, 1, 2, medic);
	CHECK(calls.icon(5) == "Ingame/Player/Icons/Minimap/mini_Medic.tga");
	calls.call(6, 1, 0x33, 1, 2, medic); // an enemy's
	CHECK(calls.icon(6).empty());
	calls.call(7, 2, 0x35, 1, 2, medic); // repair: not his kit's
	CHECK(calls.icon(7).empty());
	calls.call(7, 2, 0x37, 1, 2, medic); // a revive
	CHECK(calls.icon(7) == "Ingame/Player/Icons/Minimap/mini_Revive.tga");
	// A new call replaces the caller's marker.
	calls.call(5, 2, 0x36, 1, 2, medic);
	CHECK(calls.icon(5) == "Ingame/Player/Icons/Minimap/mini_Revive.tga");
	calls.tick(11.5f);
	CHECK(!calls.icon(5).empty());
	calls.tick(1.0f);
	CHECK(calls.icon(5).empty() && calls.icon(7).empty());
	CHECK(menu::MapCalls::iconOf(0x34) == "Ingame/Player/Icons/Minimap/mini_Ammo.tga");
	// The local player's own call for ammunition: the support teammates
	// drawn next take its icon for 12 s (as the delay); the flags last one
	// draw.
	calls.call(1, 2, 0x34, 1, 2, engineer);
	CHECK(calls.icon(1).empty());
	calls.place({{8, support}, {9, engineer}});
	CHECK(calls.icon(8) == "Ingame/Player/Icons/Minimap/mini_Ammo.tga");
	CHECK(calls.icon(9).empty());
	calls.place({{10, support}});
	CHECK(calls.icon(10).empty());
	calls.tick(6);
	CHECK(!calls.icon(8).empty());
	calls.tick(6.5f);
	CHECK(calls.icon(8).empty());
	// A helper marker isn't added over one the player has.
	calls.call(5, 2, 0x33, 1, 2, medic);
	calls.call(1, 2, 0x33, 1, 2, medic);
	calls.place({{5, medic}});
	CHECK(calls.icon(5) == "Ingame/Player/Icons/Minimap/mini_Medic.tga");
	calls.tick(12.5f);
	CHECK(calls.icon(5).empty());
}

// The teammates on the map (menu::mateMarker; 0x00792980, 0x0077d9f0,
// 0x00781900, 0x007841e0): a soldier's teardrop turned by his heading in
// the team's blue, the squad's green; a squad leader's numbered icon and a
// commander's (white on foot) unturned under a black heading arrow; a
// call's icon white at full alpha, unturned, with the medic arrow's pin
// for the medic, repair and ammunition calls; the need disc under a half.
TEST(HudMap_TeammateMarkers)
{
	menu::MateInput in;
	in.yaw = 30;
	menu::MateMarker m = menu::mateMarker(in);
	CHECK(m.texture == "Ingame/Player/Icons/Minimap/mini_Soldier.tga" && m.size == 16 && m.yaw == 30 && !m.arrow);
	CHECK(std::fabs(m.color[0] - 0.254f) < 1e-6f && std::fabs(m.color[1] - 0.552f) < 1e-6f && std::fabs(m.color[2] - 0.89f) < 1e-6f);
	CHECK(m.iconAlpha && !m.disc);
	CHECK(m.drawn);
	// Seated (a vehicle's control object): not drawn, unless his call shows.
	menu::MateInput seated;
	seated.onFoot = false;
	CHECK(!menu::mateMarker(seated).drawn);
	seated.call = "Ingame/Player/Icons/Minimap/mini_Medic.tga";
	CHECK(menu::mateMarker(seated).drawn);
	in.squad = 3;
	in.localSquad = 3;
	m = menu::mateMarker(in);
	CHECK(m.color[0] == 0.4f && m.color[1] == 1 && m.color[2] == 0);
	in.localSquad = 2; // another squad
	CHECK(menu::mateMarker(in).color[0] == 0.254f);
	in.sharesVehicle = true; // in the local player's vehicle, and he has a squad
	CHECK(menu::mateMarker(in).color[0] == 0.4f);
	in.sharesVehicle = false;
	in.squadLeader = true;
	m = menu::mateMarker(in);
	CHECK(m.texture == "Ingame/Player/Icons/Minimap/SquadLeaders/mini_Squad_3_small.tga" && m.size == 16 && m.yaw == 0);
	CHECK(m.arrow && m.arrowTexture == "Ingame/Player/Icons/Minimap/mini_headingArrow.tga" && m.arrowSize == 32 && m.arrowYaw == 30);
	menu::MateInput boss;
	boss.commander = true;
	boss.yaw = -45;
	m = menu::mateMarker(boss);
	CHECK(m.texture == "Ingame/Player/Icons/Minimap/mini_commander2.tga" && m.size == 32 && m.arrow && m.arrowYaw == -45);
	CHECK(m.color[0] == 1 && m.color[1] == 1 && m.color[2] == 1);
	boss.onFoot = false; // seated: the team's
	CHECK(menu::mateMarker(boss).color[0] == 0.254f);
	// A call's marker: a plain soldier gets the medic arrow, unturned.
	menu::MateInput caller;
	caller.yaw = 90;
	caller.squad = caller.localSquad = 1;
	caller.call = "Ingame/Player/Icons/Minimap/mini_Medic.tga";
	m = menu::mateMarker(caller);
	CHECK(m.texture == caller.call && m.size == 16 && m.yaw == 0 && !m.iconAlpha);
	CHECK(m.color[0] == 1 && m.color[1] == 1 && m.color[2] == 1 && m.color[3] == 1);
	CHECK(m.arrow && m.arrowTexture == "Ingame/Player/Icons/Minimap/mini_medicArrow.tga" && m.arrowSize == 16 && m.arrowYaw == 0);
	caller.call = "Ingame/Player/Icons/Minimap/mini_Revive.tga";
	CHECK(!menu::mateMarker(caller).arrow);
	caller.squadLeader = true; // keeps his heading arrow, unturned
	m = menu::mateMarker(caller);
	CHECK(m.arrow && m.arrowTexture == "Ingame/Player/Icons/Minimap/mini_headingArrow.tga" && m.arrowYaw == 0);
	// The need disc: a healer's teammate at 30 % within 150 m; ammunition
	// (magazines with the gun's, less 1, over nrOfMags) for a giver.
	CHECK(!menu::mateNeed(false, false, 10, 0.3f, 3, 4, 30));
	CHECK(!menu::mateNeed(true, false, 151, 0.3f, 3, 4, 30));
	CHECK(menu::mateNeed(true, true, 150, 0.3f, 1, 4, 30) == 0.3f);
	CHECK(menu::mateNeed(false, true, 20, 0.3f, 3, 4, 30) == 0.5f);
	CHECK(menu::mateNeed(true, true, 20, -1, 2, 4, 30) == 0.25f); // no armour: the ammunition
	CHECK(!menu::mateNeed(false, true, 20, 1, 3, -1, 30) && !menu::mateNeed(false, true, 20, 1, 3, 4, -1));
	in = {};
	in.need = 0.3f;
	m = menu::mateMarker(in);
	CHECK(m.disc && m.discColor[0] == 1 && m.discColor[1] == 0.3f && m.discColor[2] == 0);
	in.need = 0.5f;
	CHECK(!menu::mateMarker(in).disc);
	in.need = -1.0f;
	m = menu::mateMarker(in);
	CHECK(m.disc && m.discColor[1] == 0);
	// Every icon named loads from the shipped menu archive, by its name or
	// as the texture load's fallback (render::textureFallbackPaths: the
	// minimap's ".tga" names ship as .dds).
	if (const char* gameDir = std::getenv("BF2142_GAME_DIR")) {
		io::FileManager files;
		files.setRootPath(gameDir);
		files.addSearchPath("mods/bf2142");
		CHECK(files.mountArchive("Menu_client.zip", "Menu"));
		const auto loads = [&files](const std::string& name) {
			std::vector<uint8_t> data;
			const std::string path = "Menu/HUD/Texture/" + name;
			if (files.readFile(path, data)) {
				return true;
			}
			for (const std::string& other : render::textureFallbackPaths(path)) {
				if (files.readFile(other, data)) {
					return true;
				}
			}
			return false;
		};
		for (const char* name : {"Ingame/Player/Icons/Minimap/mini_Soldier.tga", "Ingame/Player/Icons/Minimap/mini_commander2.tga",
				 "Ingame/Player/Icons/Minimap/SquadLeaders/mini_Squad_9_small.tga",
				 "Ingame/Player/Icons/Minimap/mini_headingArrow.tga", "Ingame/Player/Icons/Minimap/mini_medicArrow.tga",
				 "Ingame/Player/Icons/Minimap/mini_Health.tga"}) {
			CHECK(loads(name));
		}
		for (int code = 0x33; code <= 0x37; ++code) {
			CHECK(loads(menu::MapCalls::iconOf(code)));
		}
	}
}

// The vehicle HUD's torque arrows and sprint (0x007a2e60): the torque eased
// a hundredth a frame (its source +0x2f4 has no writer: 0), the stamina
// bar while sprinting or below 1 and its text for 3 s after it fell.
TEST(HudVehicle_TorqueAndStamina)
{
	hud::HudManager hud(nullptr);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.seconds = 0.5f;
	vehicleHud.update(hud, in);
	CHECK(hud.number("TorqueAngle") == 0 && hud.string("TorqueString") == "0");
	CHECK(std::fabs(hud.number("SecondTorqueAngle") - 360.0f) < 1e-2f); // radians x 57.29578: degrees
	CHECK(hud.number("VehicleStaminaShow") == 0 && hud.number("VehicleStamina") == 1);
	in.torque = 1;
	vehicleHud.update(hud, in);
	CHECK(std::fabs(hud.number("Torque") - 0.01f) < 1e-5f && hud.string("TorqueString") == "1");
	in.sprinting = true;
	in.stamina = 0.8f;
	vehicleHud.update(hud, in);
	CHECK(hud.number("VehicleStaminaShow") == 1 && hud.number("VehicleStaminaTextStringShow") == 1);
	in.sprinting = false;
	for (int i = 0; i < 6; ++i) {
		vehicleHud.update(hud, in);
	}
	CHECK(hud.number("VehicleStaminaShow") == 1 && hud.number("VehicleStaminaTextStringShow") == 0);
	in.stamina = 1;
	vehicleHud.update(hud, in);
	CHECK(hud.number("VehicleStaminaShow") == 0);
}

TEST(HudVehicle_AircraftThrustIndicators)
{
	for (int gui : {7, 15, 64, 66}) {
		CHECK(menu::aircraftHudThrust(gui, 0.75f) == 0.75f);
		CHECK(menu::aircraftHudThrust(gui, -2.0f) == -1.0f);
	}
	CHECK(menu::aircraftHudThrust(20, 1.0f) == 0.0f);
	hud::HudManager hud(nullptr);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.torque = menu::aircraftHudThrust(15, 1.0f);
	vehicleHud.update(hud, in);
	CHECK(hud.number("TorqueAngle") > 0);
	in.torque = menu::aircraftHudThrust(15, -1.0f);
	vehicleHud.update(hud, in);
	CHECK(hud.number("SecondTorqueAngle") < 360);
}

// The item list in a seat (0x0079c470): the PIFire group by item index
// (dimmed when not selectable); with useSelectionIcons a longer PIAltFire
// group instead; without a PIFire group the soldier's own.
TEST(HudItemSelection_SeatLists)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	templates.registerType(2, "PlayerControlObject");
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "gun");
	gun->settings()["weaponHud.selectIcon"] = "gun.tga";
	world::ObjectTemplate* seatTemplate = templates.create("PlayerControlObject", "seat");
	const auto find = [&templates](const std::string& name) -> const world::ObjectTemplate* { return templates.find(name); };
	game::GameWorld::SeatLayout seat;
	game::GameWorld::SeatWeapon w;
	w.weapon = "gun";
	w.group = 0;
	w.itemIndex = 1;
	seat.weapons.push_back(w);
	w.group = 1;
	w.itemIndex = 2;
	seat.weapons.push_back(w);
	w.itemIndex = 3;
	w.selectable = false;
	seat.weapons.push_back(w);
	auto items = menu::seatSelectItems(seat, seatTemplate, find, {});
	CHECK(items.size() == 1 && items[0].index == 1 && items[0].icon == "gun.tga" && items[0].usable);
	seatTemplate->settings()["vehicleHud.useSelectionIcons"] = "1";
	items = menu::seatSelectItems(seat, seatTemplate, find, {});
	CHECK(items.size() == 2 && items[0].index == 2 && items[1].index == 3 && !items[1].usable);
	seat.weapons.erase(seat.weapons.begin());
	seat.weapons[0].group = seat.weapons[1].group = 2;
	items = menu::seatSelectItems(seat, seatTemplate, find, {{3, "gun"}, {1, "knife"}, {9, "ParachuteLauncher"}});
	CHECK(items.size() == 2 && items[0].index == 3 && items[0].icon == "gun.tga" && items[1].index == 1);
}

// The mouse wheel's item list (0x00755d50, inputs 0x30 / 0x31): a step
// opens it for 2 s on the item in hand and moves (0x0079c1e0: the next if
// usable, else the first; 0x0079c230: the previous if usable, else the
// last, else the first), "weaponOver" each move; fire with it open is the
// pick (the selected item's PIWeaponSelect key, fire cleared) and fire
// stays cleared 0.3 s; not where the list may not open (a zoomed weapon).
TEST(HudItemSelection_MouseWheel)
{
	menu::ItemSelection list;
	menu::ItemListInput pass;
	pass.allowed = true;
	pass.items = {{1, "knife", true}, {2, "pistol", true}, {3, "rifle", true}, {4, "grenade", false}, {5, "medkit", true}};
	pass.inHand = 3;
	bool fire = false;
	int item = 0;
	// Display slots run bottom to top, from item 5 down to item 1.
	CHECK(pass.apply(list, fire, item, 1, 10.0) == "weaponOver");
	CHECK(list.shown() && list.selectedItem() == 2);
	CHECK(list.next() && list.selectedItem() == 1);
	CHECK(list.next() && list.selectedItem() == 5);     // wraps to the first slot
	CHECK(list.next() && list.selectedItem() == 5);     // item 4 is unusable
	CHECK(list.previous() && list.selectedItem() == 1); // wraps to the last slot
	CHECK(list.previous() && list.selectedItem() == 2);
	// The pick: fire takes the selected item's key and is cleared.
	fire = true;
	item = 0;
	CHECK(pass.apply(list, fire, item, 0, 10.5).empty());
	CHECK(!fire && item == list.selectedItem());
	// Closed again: fire stays cleared until 0.3 s after the pick.
	hud::HudManager hud(nullptr);
	list.update(hud, 5.0f);
	CHECK(!list.shown());
	fire = true;
	item = 0;
	pass.apply(list, fire, item, 0, 10.7);
	CHECK(!fire && item == 0);
	fire = true;
	pass.apply(list, fire, item, 0, 10.9);
	CHECK(fire);
	// Not allowed (zoomed): the wheel leaves the list shut.
	pass.allowed = false;
	fire = false;
	CHECK(pass.apply(list, fire, item, -1, 11.0).empty());
	CHECK(!list.shown());
	// A step down from the item in hand: the previous usable one.
	pass.allowed = true;
	pass.inHand = 2;
	CHECK(pass.apply(list, fire, item, -1, 12.0) == "weaponOver");
	CHECK(list.shown() && list.selectedItem() == 3);
}

// minimumSquadSizeForSelection (0x005c3080, the firearm's slot 0x188): too
// few in the squad refuses the weapon (one fewer for a bot), never without
// a squad; the key's refusal goes to the HUD (message 0x52) once.
TEST(HudItemSelection_SquadSizeRefusal)
{
	Squads s;
	world::ObjectTemplate beacon(1, "GenericFireArm", "beacon", 1);
	beacon.settings()["minimumSquadSizeForSelection"] = "2";
	const int me = s.world.addPlayer("Me", 1, false);
	const int bot = s.world.addPlayer("Bot", 1, true);
	CHECK(!s.world.squadTooSmall(me, beacon)); // no squad
	s.world.joinSquad(me, 1);
	CHECK(s.world.squadTooSmall(me, beacon));
	s.world.joinSquad(bot, 2);
	CHECK(!s.world.squadTooSmall(bot, beacon)); // a bot needs one fewer
	s.world.joinSquad(bot, 1);
	CHECK(!s.world.squadTooSmall(me, beacon));
	CHECK(s.world.takeSquadSizeRefused(me) == 0);
}

// The item list's dimmed kit slots (0x0079c290: ItemSlot%iAlpha 0.4) and
// enhanced.squadItemHints' text: ours for a squad leader's item when the
// player leads no squad (retail has none), retail's help text 0x52 with the
// count for a squad too small.
TEST(HudItemSelection_SquadItemDimmedAndHint)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	templates.create("GenericFireArm", "rifle")->settings()["weaponHud.selectIcon"] = "rifle.tga";
	templates.create("GenericFireArm", "beacon")->settings()["weaponHud.selectIcon"] = "beacon.tga";
	const auto find = [&templates](const std::string& name) -> const world::ObjectTemplate* { return templates.find(name); };
	auto items = menu::kitSelectItems({{3, "rifle"}, {8, "beacon"}}, find, {8});
	CHECK(items.size() == 2 && items[0].usable && !items[1].usable && items[1].icon == "beacon.tga");
	menu::ItemSelection list;
	hud::HudManager hud(nullptr);
	list.open(items, 3);
	list.update(hud, 0);
	CHECK(hud.number("ItemSlot0Alpha") + hud.number("ItemSlot1Alpha") > 1.39f
		&& hud.number("ItemSlot0Alpha") + hud.number("ItemSlot1Alpha") < 1.41f);

	const auto localize = [](const std::string& id) {
		return id == "HUD_HELP_WORLD_PLAYER_Squadleader_inventory_selectunlock" ? std::string("Squad too small.") : id;
	};
	CHECK(menu::squadItemRefusal(false, true, 1, 2, localize) == "Squad too small. (1/2)");
	CHECK(menu::squadItemRefusal(false, true, 2, 4, {}).rfind("Your squad is not large enough", 0) == 0);
	CHECK(menu::squadItemRefusal(true, true, 3, 2, localize).find("only your squad leader") != std::string::npos);
	CHECK(menu::squadItemRefusal(true, false, 0, 2, localize).find("create a squad") != std::string::npos);
}

// The other seats' turrets (0x007a2b50 → 0x007a07c0): one other seat's
// bundle gives GunnerAngle -r; a second makes the first r - 1.5708 and the
// second SecondaryGunnerAngle -(r + 1.5708); showOneSecondaryGunnerAngle
// stops at the first other seat; leaving forgets the bundles.
TEST(HudVehicle_GunnerAngles)
{
	hud::HudManager hud(nullptr);
	Console console;
	std::string out;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates, {"vehicleHud.showOneSecondaryGunnerAngle"});
	console.execute("ObjectTemplate.create PlayerControlObject apc", out);
	console.execute("ObjectTemplate.vehicleHud.showOneSecondaryGunnerAngle 1", out);
	console.execute("ObjectTemplate.create PlayerControlObject tank", out);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.seat = templates.find("tank");
	in.others = {{true, 1, 30}};
	vehicleHud.update(hud, in);
	CHECK(hud.number("GunnerAngle") == -30 && hud.number("SecondaryGunnerAngle") == 0);
	in.others = {{true, 1, 30}, {false, 2, 0}, {true, 3, 200}};
	vehicleHud.update(hud, in);
	// The first seat was met before the second this frame: still -r.
	CHECK(hud.number("GunnerAngle") == -30);
	CHECK(hud.number("SecondaryGunnerAngle") == -180); // clamped
	in.others = {{true, 1, 10}, {true, 3, -20}};
	vehicleHud.update(hud, in);
	CHECK(std::fabs(hud.number("GunnerAngle") - (10 - 1.5707964f)) < 1e-4f);
	CHECK(std::fabs(hud.number("SecondaryGunnerAngle") - (20 - 1.5707964f)) < 1e-4f);
	// The APC driver's: only the first other seat, even without a bundle.
	vehicleHud.clear(hud);
	in.seat = templates.find("apc");
	in.others = {{false, 1, 0}, {true, 2, 45}};
	vehicleHud.update(hud, in);
	CHECK(std::fabs(hud.number("GunnerAngle") - (10 - 1.5707964f)) < 1e-4f); // kept
	in.others = {{true, 1, 45}, {true, 2, 90}};
	vehicleHud.update(hud, in);
	CHECK(hud.number("GunnerAngle") == -45);
}

// The blinks (0x00778040 / 0x00778080): below 0.3 the flag toggles once
// the timer passes (0.55 / 0.3) x value + 0.15 s; at 0 it stays off; above
// it a lit flag goes out after the period.
TEST(HudBlink_StaminaAndArmour)
{
	menu::HudBlink blink;
	CHECK(!blink.tick(0.5f, 1.0f));
	// 0.1: a period of 0.3333 s; the timer already ran past it above.
	CHECK(blink.tick(0.1f, 0.0f));
	CHECK(blink.tick(0.1f, 0.2f));
	CHECK(!blink.tick(0.1f, 0.2f));
	CHECK(!blink.tick(0.1f, 0.2f));
	CHECK(blink.tick(0.1f, 0.2f));
	// Empty: held off.
	CHECK(!blink.tick(0.0f, 1.0f));
	// Lit, then back above: off once the period (1.8 s at 0.9) passes.
	CHECK(blink.tick(0.1f, 1.0f));
	CHECK(blink.tick(0.9f, 1.0f));
	CHECK(!blink.tick(0.9f, 1.0f));
	// The vehicle HUD's armour and stamina blinks.
	hud::HudManager hud(nullptr);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.armor = 0.1f;
	in.stamina = 0.2f;
	in.seconds = 1.0f;
	vehicleHud.update(hud, in);
	CHECK(hud.number("VehicleArmorBlink") == 1 && hud.number("VehicleStaminaBlink") == 1);
	vehicleHud.clear(hud);
	CHECK(hud.number("VehicleArmorBlink") == 0 && hud.number("VehicleStaminaBlink") == 0);
}

// The weapon HUD's blinks (0x007bee10's eight, ticked by 0x007c40c0 after
// the update): the ammunition below 0.3 of a magazine, the spare
// magazines below 1.5 (0.7 for the Secondary block), the heat above 0.7
// (0x007782f0 / 0x00778330: off again at 1), TVBlink every 0.7 s.
TEST(HudBlink_WeaponHud)
{
	// The heat's twin: above 0.7 it toggles; at 1 it is held off.
	menu::HudBlink heat(0.7f, 1, 0.3f, 0.15f, true, menu::HudBlink::Watch::above);
	CHECK(!heat.tick(0.5f, 1.0f));
	CHECK(heat.tick(0.8f, 0.0f)); // the timer already past (0.15 / 0.7 x 0.8 + 0.15)
	CHECK(!heat.tick(0.8f, 0.4f));
	CHECK(heat.tick(0.8f, 0.4f));
	CHECK(!heat.tick(1.0f, 1.0f));
	// No watched value: every `slow` seconds.
	menu::HudBlink tv(0, 0, 0.7f, 0.7f, false);
	CHECK(!tv.tickFree(0.5f));
	CHECK(tv.tickFree(0.3f));
	CHECK(tv.tickFree(0.5f));
	CHECK(!tv.tickFree(0.3f));

	hud::HudManager hud(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.rounds = 3;
	in.magSize = 30;
	in.mags = 2; // one spare
	in.nrOfMags = 5;
	in.heat = 0.8f;
	in.seconds = 1.0f;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoBlink") == 1 && hud.number("PrimaryClipBlink") == 1);
	CHECK(hud.number("PrimaryHeatBlink") == 1 && hud.number("TVBlink") == 1);
	// A reload keeps the share the blink watches (+0xb4 isn't written).
	in.reload = 0.5f;
	in.rounds = 30;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoBlink") == 0);
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoBlink") == 1);
	// No magazine: the blink cleared and the share 1.
	in.reload = 0;
	in.magSize = -1;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoBlink") == 0 && hud.number("PrimaryClipBlink") == 0);
	// Hidden: the ammunition's and clips' flags off.
	in.magSize = 30;
	in.rounds = 3;
	weaponHud.update(hud, in);
	CHECK(hud.number("PrimaryAmmoBlink") == 1);
	weaponHud.hide(hud);
	CHECK(hud.number("PrimaryAmmoBlink") == 0 && hud.number("PrimaryAmmo") == 0);
	// The Secondary block: one spare magazine is above its 0.7.
	menu::WeaponHud second;
	in.mags = 2;
	second.update(hud, in, true);
	CHECK(hud.number("SecondaryClipBlink") == 0 && hud.number("SecondaryAmmoBlink") == 1);
}

// displaySelectionOnEnter's gate (0x007a3920 on the vehicle HUD's +0xb4,
// written by the seat dots 0x007a28e0): the last occupied seat's
// controlled object a Parachute that isn't a pod holds the list back.
TEST(HudVehicle_SelectionOnEnterGate)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "Parachute");
	world::ObjectTemplate* gun = templates.create("PlayerControlObject", "us_ag");
	gun->settings()["vehicleHud.displaySelectionOnEnter"] = "1";
	world::ObjectTemplate* chute = templates.create("Parachute", "parachute");
	chute->settings()["vehicleHud.displaySelectionOnEnter"] = "1";
	world::ObjectTemplate* pod = templates.create("Parachute", "pod");
	pod->settings()["vehicleHud.displaySelectionOnEnter"] = "1";
	pod->settings()["isPod"] = "1";
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	CHECK(menu::displaySelectionOnEnter(gun, gun));
	CHECK(menu::displaySelectionOnEnter(gun, nullptr));
	CHECK(!menu::displaySelectionOnEnter(chute, chute));
	CHECK(menu::displaySelectionOnEnter(pod, pod));
	CHECK(!menu::displaySelectionOnEnter(tank, tank));
}

TEST(HudVehicle_PersonalParachuteActionIcon)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "Parachute");
	auto* chute = templates.create("Parachute", "parachute");
	chute->settings()["vehicleHud.showInfo"] = "0";
	auto* pod = templates.create("Parachute", "pod");
	pod->settings()["isPod"] = "1";
	hud::HudManager hud(nullptr);
	hud.set("MenuBackgroundAlpha", 1);
	menu::VehicleHud vehicleHud;
	menu::VehicleHudInput in;
	in.vehicle = pod;
	vehicleHud.update(hud, in);
	CHECK(hud.number("UsingParachute") == 0);
	CHECK(hud.number("VehicleIconShow") == 1);
	in.vehicle = chute;
	vehicleHud.update(hud, in);
	CHECK(hud.number("UsingParachute") == 1);
	CHECK(hud.number("VehicleIconShow") == 0);
	CHECK(hud.number("BottomLeftVehicleFadedAlpha") == 0);
	vehicleHud.clear(hud);
	CHECK(hud.number("UsingParachute") == 0);
	CHECK(hud.number("VehicleIconShow") == 0);
}

TEST(HudActionIcon_AmmoReceipt)
{
	hud::HudManager hud(nullptr);
	game::GameWorld::AbilityBarInfo info;
	info.alive = true;
	menu::updateReceivedSupplyHud(hud, &info, false, false); // joined state has no receipt tick
	CHECK(hud.number("CloseToAmmo") == 0);
	info.sinceAmmo = 14;
	CHECK(menu::updateReceivedSupplyHud(hud, &info, false, false) == 4);
	CHECK(hud.number("CloseToAmmo") == 1);
	menu::updateReceivedSupplyHud(hud, &info, true, true);
	CHECK(hud.number("CloseToAmmo") == 0);
	info.ammoFlag = true;
	menu::updateReceivedSupplyHud(hud, &info, true, false);
	CHECK(hud.number("CloseToAmmo") == 0);
	info.ammoFlag = false;
	menu::updateReceivedSupplyHud(hud, &info, true, false);
	CHECK(hud.number("CloseToAmmo") == 1);
	info.sinceAmmo = 15;
	menu::updateReceivedSupplyHud(hud, &info, true, false);
	CHECK(hud.number("CloseToAmmo") == 0);
}

// zoomOnMinimap, miniMapIconOffset(Inside), standardHelpEnabled and
// useVehicleCommRose as the shipped templates give them.
TEST(HudVehicle_MapOffsetZoomAndFlags)
{
	Console console;
	std::string out;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates,
		{"vehicleHud.miniMapIcon", "vehicleHud.miniMapIconInside", "vehicleHud.miniMapIconOffset",
			"vehicleHud.miniMapIconOffsetInside", "vehicleHud.zoomOnMinimap", "vehicleHud.standardHelpEnabled",
			"vehicleHud.useVehicleCommRose"});
	console.execute("ObjectTemplate.create PlayerControlObject as_titan_wake", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIcon Ingame\\mini_titan.dds", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIconInside Ingame\\mini_titanInside.dds", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIconOffset 0/8", out);
	console.execute("ObjectTemplate.vehicleHud.miniMapIconOffsetInside 0.94/11.2", out);
	console.execute("ObjectTemplate.vehicleHud.zoomOnMinimap 1", out);
	console.execute("ObjectTemplate.create PlayerControlObject static_aa", out);
	console.execute("ObjectTemplate.vehicleHud.standardHelpEnabled 0", out);
	console.execute("ObjectTemplate.vehicleHud.useVehicleCommRose 1", out);
	console.execute("ObjectTemplate.create PlayerControlObject parachute", out);
	console.execute("ObjectTemplate.vehicleHud.useVehicleCommRose 0", out);
	const world::ObjectTemplate* titan = templates.find("as_titan_wake");
	CHECK(titan);
	menu::VehicleMarker marker;
	CHECK(menu::vehicleMarker(*titan, menu::MapRelation::Friendly, false, false, marker));
	CHECK(marker.offsetX == 0 && marker.offsetY == 8);
	CHECK(menu::vehicleMarker(*titan, menu::MapRelation::Own, true, false, marker));
	CHECK(std::fabs(marker.offsetX - 0.94f) < 1e-5f && std::fabs(marker.offsetY - 11.2f) < 1e-5f);
	const menu::MapIcons& icons = menu::mapIcons(*titan);
	CHECK(menu::hiddenOnZoomedMap(icons, 2, true));
	CHECK(!menu::hiddenOnZoomedMap(icons, 1, true) && !menu::hiddenOnZoomedMap(icons, 2, false));
	CHECK(!menu::hiddenOnZoomedMap(menu::mapIcons(*templates.find("static_aa")), 2, true));
	CHECK(!menu::standardHelpEnabled(templates.find("static_aa")));
	CHECK(menu::standardHelpEnabled(titan) && menu::standardHelpEnabled(nullptr));
	CHECK(menu::usesVehicleCommRose(templates.find("static_aa")) && menu::usesVehicleCommRose(titan));
	CHECK(!menu::usesVehicleCommRose(templates.find("parachute")));
}

// The minimap's combat-area layer (0x0078b490, 0x10187e70's texture
// operations, 0x0077d200): the shipped texture's alpha (255 - coverage) x
// its own / 256, 0xff in the areas binding soldiers, 0x80 in the applying
// vehicle-only ones; rebuilt only when the applying areas change, framed
// on them, and drawn over the map under the markers.
TEST(HudCombatArea_MinimapLayer)
{
	using namespace dice::hfe;
	game::CombatAreas areas;
	areas.use = true;
	game::CombatArea land; // everyone's: the west half of a 1024 m level
	land.name = "land";
	land.polygon = true;
	land.points = {{-512, -512}, {0, -512}, {0, 512}, {-512, 512}};
	areas.areas.push_back(land);
	game::CombatArea air; // team 1's aircraft (VCAir 2): the north-east quarter
	air.name = "air";
	air.minX = 0, air.minZ = 0, air.maxX = 512, air.maxZ = 512;
	air.team = 1;
	air.vehicles = 2;
	areas.areas.push_back(air);
	CHECK(menu::combatAreaMask(areas, 1, 0) == 1u && menu::combatAreaMask(areas, 1, 2) == 3u && menu::combatAreaMask(areas, 2, 2) == 1u);
	float minX = 0, minZ = 0, maxX = 0, maxZ = 0;
	CHECK(menu::combatAreaBounds(areas, 2, 0, minX, minZ, maxX, maxZ) && minX == -512 && maxX == 0 && maxZ == 512);
	CHECK(menu::combatAreaBounds(areas, 1, 2, minX, minZ, maxX, maxZ) && minX == 0 && minZ == 0 && maxX == 512);
	// 4 x 4 over the level: row 0 the north edge.
	const std::vector<uint8_t> cover = menu::combatAreaCoverage(areas, 1, 2, -512, -512, 1024, 1024, 4);
	CHECK(cover.size() == 16 && cover[0] == 0xff && cover[1] == 0xff && cover[2] == 0x80 && cover[3] == 0x80);
	CHECK(cover[12] == 0xff && cover[14] == 0 && cover[15] == 0);
	CHECK(menu::combatAreaCoverage(areas, 2, 2, -512, -512, 1024, 1024, 4)[2] == 0);
	// A 4 x 4 A8R8G8B8 DDS at alpha 0xc0, as the shipped one.
	std::vector<uint8_t> dds(128 + 64, 0);
	std::memcpy(dds.data(), "DDS ", 4);
	const auto put = [&dds](size_t at, uint32_t v) { std::memcpy(dds.data() + at, &v, 4); };
	put(4, 124), put(12, 4), put(16, 4), put(76, 32), put(80, 0x41), put(88, 32);
	for (size_t i = 0; i < 16; ++i) {
		dds[128 + i * 4 + 2] = 0xff, dds[128 + i * 4 + 3] = 0xc0;
	}
	const std::vector<uint8_t> layer = menu::combatAreaTexture(dds, cover, 4);
	CHECK(layer.size() == dds.size());
	if (layer.size() == dds.size()) {
		CHECK(layer[128 + 3] == 0 && layer[128 + 2 * 4 + 3] == 0x7f * 0xc0 / 256 && layer[128 + 15 * 4 + 3] == 0xff * 0xc0 / 256);
		CHECK(layer[128 + 15 * 4 + 2] == 0xff);
	}
	CHECK(menu::combatAreaTexture({1, 2, 3}, cover, 4).empty());
	// The layer: built from the shipped texture through the file manager.
	io::FileManager files;
	files.addMemoryFile("Menu/HUD/Texture/Ingame/Minimap/map_CombatArea32.dds", dds);
	hud::HudManager hud(nullptr);
	menu::CombatAreaLayer area;
	area.setLevel("test", -512, -512, 1024, 1024);
	area.update(files, areas, 1, 0, hud);
	const std::string first = hud.mapLayer();
	std::vector<uint8_t> bytes;
	CHECK(!first.empty() && files.readFile(first, bytes) && bytes.size() == dds.size());
	area.update(files, areas, 1, 0, hud);
	CHECK(hud.mapLayer() == first);
	area.update(files, areas, 1, 2, hud); // in an aircraft: the air area applies too
	CHECK(!hud.mapLayer().empty() && hud.mapLayer() != first);
	areas.use = false;
	area.update(files, areas, 1, 2, hud);
	CHECK(hud.mapLayer().empty());
	// Drawn with the map, before its markers.
	Console console;
	hud::registerHudConsoleMethods(console, hud);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Minimap", "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512", "hudBuilder.setMiniPos 245/-291", "hudBuilder.setMiniSize 146/146"}) {
		console.execute(line, out);
	}
	hud.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	hud.setMapLayer(first);
	hud.setMapMarkers({{"spawn.dds", 256, 256, 32}});
	hud.set("MapFullSize", 1);
	const auto quads = hud.frame(0);
	size_t map = quads.size();
	for (size_t i = 0; i < quads.size(); ++i) {
		if (quads[i].texture == "Levels/x/Hud/Minimap/ingameMap.dds") {
			map = i;
		}
	}
	CHECK(map + 2 < quads.size());
	if (map + 2 < quads.size()) {
		CHECK(quads[map + 1].texture == first && quads[map + 1].x0 == quads[map].x0 && quads[map + 1].y1 == quads[map].y1);
		CHECK(quads[map + 2].texture == "Menu/HUD/Texture/spawn.dds");
	}
	// A marker sized in metres (the radar rings): 256 m of the 1024 m map
	// drawn 512 pixels across is 128 pixels.
	hud::HudManager::MapMarker ring {"Ingame/Minimap/icon_uav_circle.tga", 0, 0, 1};
	ring.worldSize = 256;
	hud.setMapMarkers({ring});
	const auto ringed = hud.frame(0);
	CHECK(!ringed.empty() && ringed.back().x1 - ringed.back().x0 == 128 && ringed.back().y1 - ringed.back().y0 == 128);
}

// The local round's overhead camera (0x005f8170 / 0x005f8510): kept 80 m
// inside the terrain; the keys speed it up by 250 m/s^2 to the template's
// 50 m/s and it slows back to rest at the same rate.
TEST(HudCommander_OverheadCameraPan)
{
	dice::hfe::menu::OverheadCamera camera;
	camera.originX = camera.originZ = -512;
	camera.width = camera.depth = 1024;
	camera.moveTo(600, -600);
	CHECK(camera.x == 512 - 80 && camera.z == -512 + 80);
	camera.moveTo(0, 0);
	camera.pan(1, 0, 0.1f);
	CHECK(std::abs(camera.speedX - 25) < 1e-4f && std::abs(camera.x - 2.5f) < 1e-4f && camera.z == 0);
	for (int i = 0; i < 10; ++i) {
		camera.pan(1, -1, 0.1f);
	}
	CHECK(camera.speedX == 50 && camera.speedZ == -50 && camera.z < 0);
	for (int i = 0; i < 3; ++i) {
		camera.pan(0, 0, 0.1f);
	}
	CHECK(camera.speedX == 0 && camera.speedZ == 0);
}

// The weapon HUD's gui index (0x00657a70): altGuiIndex while the firearm
// is zoomed (eu_tank's barrel: 12, zoomed 13), guiIndex otherwise or
// without one (AS_AT's barrel: 65 either way); the zoomed seats'
// post-processing names the index shown (enablePostProcessingOnGuiIndex).
TEST(HudVehicle_SeatZoomGuiIndex)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* tank = templates.create("GenericFireArm", "EU_TANK_Barrel");
	tank->settings()["weaponHud.guiIndex"] = "12";
	tank->settings()["weaponHud.altGuiIndex"] = "13";
	tank->settings()["weaponHud.enablePostProcessingOnGuiIndex"] = "13";
	world::ObjectTemplate* at = templates.create("GenericFireArm", "AS_AT_L_Gun_Barrel");
	at->settings()["weaponHud.guiIndex"] = "65";
	at->settings()["weaponHud.enablePostProcessingOnGuiIndex"] = "65";
	CHECK(menu::weaponGuiIndex(tank, false) == 12 && menu::weaponGuiIndex(tank, true) == 13);
	CHECK(menu::weaponGuiIndex(at, false) == 65 && menu::weaponGuiIndex(at, true) == 65);
	CHECK(menu::weaponGuiIndex(nullptr, true) == 0);
	const auto post = [](const world::ObjectTemplate* seat, const world::ObjectTemplate* gun, bool zoomed) {
		return menu::seatPostProcessing(seat, gun, nullptr, menu::weaponGuiIndex(gun, zoomed));
	};
	CHECK(!post(nullptr, tank, false) && post(nullptr, tank, true));
	CHECK(post(nullptr, at, false) && post(nullptr, at, true));
	// A seat's own flag (0x006573a0): only when its guiIndex and the flag
	// both name the index shown. The shipped seats' 1 with guiIndex 0
	// (the APC pod cannons) never turns it on.
	world::ObjectTemplate* pod = templates.create("PlayerControlObject", "eu_apc_PodCannon");
	pod->settings()["vehicleHud.enablePostProcessingOnGuiIndex"] = "1";
	CHECK(!menu::seatPostProcessing(pod, nullptr, nullptr, 0) && !menu::seatPostProcessing(pod, nullptr, nullptr, 1));
	pod->settings()["vehicleHud.guiIndex"] = "1";
	CHECK(menu::seatPostProcessing(pod, nullptr, nullptr, 1) && !menu::seatPostProcessing(pod, nullptr, nullptr, 0));
	// The second weapon's flag too.
	CHECK(menu::seatPostProcessing(nullptr, nullptr, at, 65) && !menu::seatPostProcessing(nullptr, tank, at, 12));
	tank->settings()["weaponHud.altGuiIndex"] = "-1";
	CHECK(menu::weaponGuiIndex(tank, true) == 12);
}

// disableOnSprint, the first test of the gui index getters (0x00657660 for
// the vehicle HUD, 0x00657a70 for the weapon's) with 0x007a01e0's
// argument: on while the control object sprints (the HUD's +0x2a8) or the
// soldier's weapon isn't ready (+0x334).
TEST(HudVehicle_GuiIndexDisableOnSprint)
{
	CHECK(menu::guiSprintTest(true) && !menu::guiSprintTest(false));
	CHECK(menu::guiSprintTest(false, false) && menu::guiSprintTest(true, false));
	world::ObjectTemplateManager templates;
	// The weapon flag (0x00586580): ready unless a jump hold runs, then only
	// with a thrown, explosives or camouflage weapon in hand.
	world::ObjectTemplate* grenade = templates.create("GenericFireArm", "pac_grenade");
	grenade->components().push_back("thrownFireComp");
	world::ObjectTemplate* cloak = templates.create("GenericFireArm", "activecamo");
	cloak->components().push_back("CamouflageAmmoComp");
	world::ObjectTemplate* c4 = templates.create("GenericFireArm", "c4");
	c4->components().push_back("ExplosivesFireComp");
	world::ObjectTemplate* rifle = templates.create("GenericFireArm", "unl_shotgun_02");
	rifle->components().push_back("DefaultFireComp");
	CHECK(menu::soldierWeaponFlag(false, rifle) && menu::soldierWeaponFlag(false, nullptr));
	CHECK(!menu::soldierWeaponFlag(true, rifle) && !menu::soldierWeaponFlag(true, nullptr));
	CHECK(menu::soldierWeaponFlag(true, grenade) && menu::soldierWeaponFlag(true, cloak) && menu::soldierWeaponFlag(true, c4));
	rifle->settings()["weaponHud.guiIndex"] = "3";
	rifle->settings()["weaponHud.disableOnSprint"] = "1";
	world::ObjectTemplate* knife = templates.create("GenericFireArm", "knife");
	knife->settings()["weaponHud.guiIndex"] = "5";
	knife->settings()["weaponHud.disableOnSprint"] = "0";
	CHECK(menu::weaponGuiIndex(rifle, false) == 3 && menu::weaponGuiIndex(rifle, false, false) == 3);
	CHECK(menu::weaponGuiIndex(rifle, false, true) == 0);
	CHECK(menu::weaponGuiIndex(knife, false, true) == 5);
	// A seat: the vehicle HUD's own flag first, then the weapon's.
	world::ObjectTemplate* seat = templates.create("PlayerControlObject", "buggy");
	seat->components().push_back("VehicleHud");
	seat->settings()["vehicleHud.guiIndex"] = "4";
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "buggy_gun");
	gun->settings()["weaponHud.guiIndex"] = "12";
	menu::VehicleGuiInput in;
	in.controlled = seat;
	in.weapon = gun;
	in.sprintTest = true;
	CHECK(menu::vehicleGuiIndex(in) == 12);
	gun->settings()["weaponHud.disableOnSprint"] = "1";
	CHECK(menu::vehicleGuiIndex(in) == 0);
	gun->settings()["weaponHud.disableOnSprint"] = "0";
	seat->settings()["vehicleHud.disableOnSprint"] = "1";
	CHECK(menu::vehicleGuiIndex(in) == 0);
	in.sprintTest = false;
	CHECK(menu::vehicleGuiIndex(in) == 12);
	// Without a VehicleHud the weapon's test alone.
	in.controlled = rifle;
	in.weapon = rifle;
	in.sprintTest = true;
	CHECK(menu::vehicleGuiIndex(in) == 0);
}

// The camera-mode lists (WorldConsole: showOnCamMode clears, addShowOnCamMode
// appends to the {1} the templates start with) and the seat's gui index by
// the camera's mode (0x00657660).
TEST(HudVehicle_GuiIndexByCameraMode)
{
	Console console;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::registerWorldConsoleMethods(console, templates, objects);
	std::string out;
	CHECK(console.execute("ObjectTemplate.create GenericFireArm as_ag_PilotWeapon", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.weaponHud.addShowOnCamMode 2", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.create GenericFireArm tank_gun", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.create GenericFireArm Car_horn", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.create PlayerControlObject fav", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.createComponent VehicleHud", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.create PlayerControlObject eu_at", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.vehicleHud.showOnCamMode 3", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.vehicleHud.addShowOnCamMode 2", out) == ConsoleResult::Ok);
	world::ObjectTemplate* pilot = templates.find("as_ag_PilotWeapon");
	world::ObjectTemplate* tank = templates.find("tank_gun");
	world::ObjectTemplate* horn = templates.find("Car_horn");
	world::ObjectTemplate* fav = templates.find("fav");
	world::ObjectTemplate* at = templates.find("eu_at");
	// The plain values as the generic properties keep them.
	pilot->settings()["weaponHud.guiIndex"] = "64";
	tank->settings()["weaponHud.guiIndex"] = "12";
	horn->settings()["weaponHud.guiIndex"] = "-1";
	fav->settings()["vehicleHud.guiIndex"] = "4";
	at->settings()["vehicleHud.guiIndex"] = "9";
	CHECK((menu::showOnCamModes(pilot, "weaponHud") == std::vector<int> {1, 2}));
	CHECK((menu::showOnCamModes(tank, "weaponHud") == std::vector<int> {1}));
	CHECK((menu::showOnCamModes(at, "vehicleHud") == std::vector<int> {3, 2}));

	menu::VehicleGuiInput in;
	in.controlled = fav;
	in.weapon = tank;
	CHECK(menu::vehicleGuiIndex(in) == 12); // Inside
	in.cameraMode = 3;                      // Chase: the overlay goes
	CHECK(menu::vehicleGuiIndex(in) == 0);
	in.projectileCamera = true; // riding a guided round, any mode
	CHECK(menu::vehicleGuiIndex(in) == 12);
	in.projectileCamera = false;
	in.weapon = pilot;
	in.cameraMode = 2; // Nose: listed
	CHECK(menu::vehicleGuiIndex(in) == 64);
	in.cameraMode = 3;
	CHECK(menu::vehicleGuiIndex(in) == 0);
	// The horn's -1: the second weapon, else the vehicle's own index.
	in.weapon = horn;
	in.cameraMode = 1;
	CHECK(menu::vehicleGuiIndex(in) == 4);
	in.second = tank;
	CHECK(menu::vehicleGuiIndex(in) == 12);
	in.cameraMode = 3;
	CHECK(menu::vehicleGuiIndex(in) == 0);
	in.second = nullptr;
	in.weapon = nullptr;
	in.controlled = at;
	CHECK(menu::vehicleGuiIndex(in) == 9);
	in.cameraMode = 1;
	CHECK(menu::vehicleGuiIndex(in) == 0);
	// No VehicleHud: the weapon's own, whatever the camera.
	world::ObjectTemplate* bare = templates.create("PlayerControlObject", "bare_seat");
	in.controlled = bare;
	in.weapon = tank;
	in.cameraMode = 3;
	CHECK(menu::vehicleGuiIndex(in) == 12);
	// useChildHud: the occupant's weapon, only in its modes.
	world::ObjectTemplate* child = templates.create("PlayerControlObject", "child_seat");
	child->settings()["vehicleHud.useChildHud"] = "1";
	in.controlled = child;
	in.weapon = nullptr;
	in.child = tank;
	in.cameraMode = 1;
	CHECK(menu::vehicleGuiIndex(in) == 12);
	in.cameraMode = 2;
	CHECK(menu::vehicleGuiIndex(in) == 0);
}

// weaponHud.showInfo 0 (the horns): no weapon block (0x007c1f10, block +0xd0).
TEST(HudWeapon_ShowInfoOff)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* horn = templates.create("GenericFireArm", "Car_horn");
	horn->settings()["weaponHud.guiIndex"] = "-1";
	horn->settings()["weaponHud.hudName"] = "HORN";
	horn->settings()["weaponHud.showInfo"] = "0";
	hud::HudManager hud(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.weapon = horn;
	in.magSize = 1;
	in.rounds = 1;
	hud.set("PrimaryAmmoShow", 1);
	weaponHud.update(hud, in);
	CHECK(!weaponHud.fields().showInfo);
	CHECK(hud.number("PrimaryAmmoShow") == 0);
	CHECK(hud.string("PrimaryWeaponNameString") != "HORN");
	CHECK(hud.string("PrimaryAmmoString") != "1");
	menu::WeaponHud second;
	hud.set("SecondaryAmmoShow", 1);
	second.update(hud, in, true);
	CHECK(hud.number("SecondaryAmmoShow") == 0);
}

// vehicleHud.useVehicleCameraRotation: the yaw bundle above the first
// Camera child (0x005c6430 with class 0x9472).
TEST(HudMap_CameraRotationBundle)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* sentry = templates.create("PlayerControlObject", "eu_sentrygun");
	world::ObjectTemplate* base = templates.create("Bundle", "base");
	world::ObjectTemplate* turn = templates.create("RotationalBundle", "rotation");
	world::ObjectTemplate* gun = templates.create("RotationalBundle", "gun");
	templates.create("Camera", "cam");
	sentry->children().push_back({"base", {}, {}});
	base->children().push_back({"rotation", {}, {}});
	turn->children().push_back({"gun", {}, {}});
	gun->children().push_back({"cam", {}, {}});
	CHECK(menu::cameraRotationBundle(*sentry, templates).empty()); // the flag off
	sentry->settings()["vehicleHud.useVehicleCameraRotation"] = "1";
	CHECK(menu::cameraRotationBundle(*sentry, templates) == "gun");
	world::ObjectTemplate* pod = templates.create("PlayerControlObject", "pod");
	pod->settings()["vehicleHud.useVehicleCameraRotation"] = "1";
	pod->children().push_back({"cam", {}, {}});
	CHECK(menu::cameraRotationBundle(*pod, templates).empty()); // no bundle: its own yaw
}

// weaponHud.altCrosshairIcon (0x00657bb0): the crosshair shown while the
// firearm's fire state is above 0 (0x005c1b60), when the template has one
// (as_ag's TV-guided missile); the crosshairIcon otherwise and for a
// weapon without one.
TEST(HudWeapon_AltCrosshairWhileFiring)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* missile = templates.create("GenericFireArm", "as_ag_tv");
	missile->settings()["weaponHud.crosshairIcon"] = "Ingame/Vehicles/Icons/Hud/Air/crosshair.tga";
	missile->settings()["weaponHud.altCrosshairIcon"] = "Ingame/Vehicles/Icons/Hud/Air/Attack/Su34/TVGuided/tvGuided_Crosshair.tga";
	world::ObjectTemplate* rifle = templates.create("GenericFireArm", "rifle");
	rifle->settings()["weaponHud.crosshairIcon"] = "Ingame\\Weapons\\Icons\\Hud\\Crosshair\\rifle.tga";
	hud::HudManager hud(nullptr);
	menu::WeaponHud weaponHud;
	menu::WeaponHudInput in;
	in.weapon = missile;
	in.magSize = 1;
	weaponHud.update(hud, in);
	CHECK(hud.string("CrosshairIconPathString") == "Ingame/Vehicles/Icons/Hud/Air/crosshair.tga");
	in.firing = true;
	weaponHud.update(hud, in);
	CHECK(hud.string("CrosshairIconPathString")
		== "Ingame/Vehicles/Icons/Hud/Air/Attack/Su34/TVGuided/tvGuided_Crosshair.tga");
	in.firing = false;
	weaponHud.update(hud, in);
	CHECK(hud.string("CrosshairIconPathString") == "Ingame/Vehicles/Icons/Hud/Air/crosshair.tga");
	in.weapon = rifle;
	in.firing = true;
	weaponHud.update(hud, in);
	CHECK(hud.string("CrosshairIconPathString") == "Ingame/Weapons/Icons/Hud/Crosshair/rifle.tga");
}

// The scoreboard's kit icon column (0x0074e940 through the row filler
// 0x007bb540): a spectator's icon_Spectator, the dead's icon_Death, a
// living enemy's icon_Faded, a living teammate's kit icon (its
// vehicleHud.vehicleIcon, as the kit buttons show it).
TEST(HudScoreboard_KitIconColumn)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "Kit");
	world::ObjectTemplate* assault = templates.create("Kit", "eu_assault");
	assault->settings()["vehicleHud.vehicleIcon"] = "Ingame\\Kits\\Icons\\Hud\\kit_assault.tga";
	game::GameWorld::PlayerInfo p;
	p.team = 2;
	p.alive = true;
	CHECK(menu::scoreboardIcon(p, 2, assault) == "Ingame/Kits/Icons/Hud/kit_assault.tga");
	CHECK(menu::scoreboardIcon(p, 2, nullptr).empty());
	CHECK(menu::scoreboardIcon(p, 1, assault) == "Ingame/Scoreboard/Icons/icon_Faded.tga");
	CHECK(menu::scoreboardIcon(p, 0, assault) == "Ingame/Kits/Icons/Hud/kit_assault.tga"); // no local player
	p.alive = false;
	CHECK(menu::scoreboardIcon(p, 1, assault) == "Ingame/Scoreboard/Icons/icon_Death.tga");
	p.spectator = true;
	CHECK(menu::scoreboardIcon(p, 2, assault) == "Ingame/Scoreboard/Icons/icon_Spectator.tga");
}

TEST(AbilityBar_GiftsInAVehicleAndToolsOnFoot)
{
	// 0x007c3af0. In a vehicle: what the player gave in the last 15 ticks,
	// the bar full; the AbilityHud sound by the (lasting) flags.
	hud::HudManager hud(nullptr);
	menu::AbilityBar bar;
	game::GameWorld::AbilityBarInfo info;
	info.alive = true;
	info.kitAbility = true;
	info.healFlag = true;
	info.sinceHeal = 3;
	bar.update(info, true);
	bar.apply(hud);
	CHECK(hud.number("AbilityBarShow") == 1 && hud.number("AbilityBar") == 1);
	CHECK(hud.string("AbilityIconPath") == "Ingame/Player/Bars/abilitybar_smallMedicIcon.tga");
	CHECK(bar.out().sound == 0 && hud.number("WrenchRepairingShow") == 0);
	info.repairFlag = true;
	CHECK(bar.update(info, true).icon == "Ingame/Player/Bars/abilitybar_smallRepairIcon.tga" && bar.out().sound == 1);
	// Past 15 ticks the heal is old: the ammo given shows, its sound only
	// without the heal flag.
	info.sinceHeal = 15;
	info.ammoFlag = true;
	info.sinceAmmo = 14;
	CHECK(bar.update(info, true).show && bar.out().icon == "Ingame/Player/Bars/abilitybar_smallAmmoIcon.tga");
	CHECK(bar.out().sound == 1); // the flags: healed and repaired
	info.healFlag = info.repairFlag = false;
	CHECK(bar.update(info, true).sound == 2);
	info.sinceAmmo = 15;
	CHECK(!bar.update(info, true).show && bar.out().sound == -1);

	// A completed vehicle in the held scan contributes no progress.
	info = {};
	info.alive = true;
	info.kitAbility = info.kitRepairing = true;
	info.replenishingType = 0;
	info.battery = 0.6f;
	info.active = true;
	info.targets = {0.5f, 1.0f};
	bar.update(info, false);
	bar.apply(hud);
	CHECK(hud.number("AbilityBarShow") == 1 && std::abs(hud.number("AbilityBar") - 0.5f) < 1e-5f);
	CHECK(hud.number("WrenchRepairingShow") == 1 && bar.out().sound == 1);
	CHECK(hud.string("AbilityIconPath") == "Ingame/Player/Bars/abilitybar_smallRepairIcon.tga");
	// The tool's battery is AbilityValue and the ammunition bar.
	CHECK(hud.number("AbilityValueShow") == 1 && std::abs(hud.number("PrimaryAmmo") - 0.6f) < 1e-5f);
	// An unavailable target contributes no progress.
	info.targets = {std::nanf(""), 0.4f};
	CHECK(std::abs(bar.update(info, false).bar - 0.4f) < 1e-5f);
	// A wreck being mended (a Titan gun at its station): below 0 hit points
	// the bar and the wrench show, the ring empty (0x007c3af0 hands the
	// share on as it is; the bar node clamps it).
	info.targets = {-0.6f};
	CHECK(bar.update(info, false).show && bar.out().wrench && bar.out().bar < 0 && bar.out().sound == 1);
	// The support's: the soldiers' ammunition, no wrench, the ammo sound.
	info.kitRepairing = false;
	info.kitAmmo = true;
	info.targets = {10.0f / 15, 1.0f};
	CHECK(bar.update(info, false).show && !bar.out().wrench && bar.out().sound == 2);
	CHECK(std::abs(bar.out().bar - 10.0f / 15) < 1e-5f);
	info.targets = {1.0f};
	CHECK(!bar.update(info, false).show && !bar.out().wrench && bar.out().sound == -1);
	CHECK(bar.out().valueShow); // battery remains visible
	// A kit with no ability (the recon's defuser): the repair icon over
	// 1 - the value, no sound.
	info.kitAmmo = false;
	info.targets = {0.25f};
	CHECK(std::abs(bar.update(info, false).bar - 0.75f) < 1e-5f && bar.out().sound == -1);
	CHECK(bar.out().icon == "Ingame/Player/Bars/abilitybar_smallRepairIcon.tga");
	// Not treating: shown, silent. No targets: hidden.
	info.kitHealing = true;
	info.active = false;
	CHECK(bar.update(info, false).show && bar.out().icon == "Ingame/Player/Bars/abilitybar_smallMedicIcon.tga" && bar.out().sound == -1);
	info.targets.clear();
	CHECK(!bar.update(info, false).show);
	// A rifle (no ReplenishingAmmoComp) leaves PrimaryAmmo alone; man down
	// hides the bar.
	info.replenishingType = 3;
	info.targets = {0.5f};
	CHECK(!bar.update(info, false).valueShow);
	info.alive = false;
	CHECK(!bar.update(info, false).show);
	CHECK(!bar.hide().show && bar.out().sound == -1);
}

// The original HUD manager's uplink state machine (BF2142.exe 0x0044a470): progress while the capture bar is up.
TEST(HudMenus_TitanUplinkState)
{
	menu::UplinkHud u;
	u.update(0.1f, false, 0);
	CHECK(!u.show && !u.showLost && u.complete == 0 && !u.captureComplete);
	u.update(1.0f, true, 0.5f); // a second inside the capture radius: halfway
	CHECK(u.show && !u.showLost && std::fabs(u.complete - 0.5f) < 1e-6f && !u.captureComplete);
	u.update(0.5f, false, 0);   // left before it finished: nothing was armed, the progress resets
	CHECK(!u.show && !u.showLost && u.complete == 0);
	u.update(1.5f, true, 0.2f);
	u.update(1.0f, true, 1.0f); // past a full two seconds: held at 1, the lost timer armed, the flag is up
	CHECK(!u.show && u.complete == 1.0f && u.captureComplete);
	u.update(1.0f, false, 0.0f); // leaving after completing: "uplink lost" shows while the timer falls
	CHECK(u.showLost && !u.show && u.complete == 0);
	u.update(1.0f, false, 0.0f);
	u.update(1.0f, false, 0.0f);
	CHECK(!u.showLost); // 1 - 3 x 0.5 is below 0
}

TEST(HudMenus_HitDirectionArrow)
{
	menu::HitDirectionHud h;
	h.update(0.033f, 4, 0, 0); // the first look takes the count as it is
	CHECK(!h.show);
	h.update(0.033f, 5, 1.5707964f, 0); // hit from +x (east) while facing north: the right
	CHECK(h.show && std::fabs(h.angle - 90) < 0.01f);
	h.update(0.05f, 5, 1.5707964f, 90); // turned to face it: up, recomputed while shown
	CHECK(h.show && std::fabs(h.angle) < 0.01f);
	h.update(0.05f, 5, 1.5707964f, 90);
	h.update(0.05f, 5, 1.5707964f, 90); // 0.1 s spent: the flag drops, the fade is the node's
	CHECK(!h.show);
	h.update(0.05f, 5, 1.5707964f, 180); // held after
	CHECK(!h.show && std::fabs(h.angle) < 0.01f);
	h.update(0.05f, 6, -3.1415927f, 0); // from behind
	CHECK(h.show && std::fabs(std::fabs(h.angle) - 180) < 0.01f);
}

TEST(HudMenus_MiddleTicketsShownForTitanArmourNotConquestTickets)
{
	CHECK(menu::middleTicketsShown(100, 100));  // Titan mode: both Titans at full armour
	CHECK(menu::middleTicketsShown(37, 100));
	CHECK(!menu::middleTicketsShown(600, 600)); // Conquest
	CHECK(menu::middleTicketsShown(600, 12));   // either side counts
}

// SquadMenu.createSquad without the create box (0x007a5ad0 → 0x007d6910):
// the squad is made all the same, with the first free id; a member of
// another squad leaves it first; one alone in his keeps it.
TEST(HudMenus_CreateSquadWithoutTheBox)
{
	Squads s;
	const int me = s.world.addPlayer("Me", 2, false);
	const int a = s.world.addPlayer("A", 2, true);
	const int b = s.world.addPlayer("B", 2, true);
	s.world.joinSquad(a, 1);
	CHECK(!s.squads.createShown());
	CHECK(s.squads.createSquad(me) && s.squadOf(me) == 2);
	// In squad 1 with A: a new squad (3) and squad 1 left.
	s.world.joinSquad(b, 1);
	CHECK(s.squads.createSquad(b) && s.squadOf(b) == 3 && s.squadOf(a) == 1);
	// Alone in his squad: kept.
	CHECK(s.squads.createSquad(me) && s.squadOf(me) == 2);
}

// The squad leader's offer (0x004c6c80's last step, 2/0x24, the HUD's
// question kind 4, 0x00756b60): a player joining a squad of two or more
// that a bot leads, in the co-op modes, is asked; a squad of one, a bot or
// the other modes ask nothing. A leader leaving hands the lead on at once to
// the lowest id left (0x004c7bb0), asking nobody.
TEST(HudMenus_SquadLeaderOffer)
{
	Squads s;
	s.world.setAiRunning(true);
	s.world.setGameMode("gpm_coop");
	const int botA = s.world.addPlayer("BotA", 2, true);
	const int botB = s.world.addPlayer("BotB", 2, true);
	s.world.spawnPlayer(2);
	const int me = s.world.localPlayer();
	// The messages of one kind a player has heard since the last call.
	const auto heard = [&](int player, int id) {
		std::vector<game::GameWorld::SquadMessage> kind;
		for (const auto& m : s.world.takeSquadMessages(player)) {
			if (m.id == id) {
				kind.push_back(m);
			}
		}
		return kind;
	};
	CHECK(s.world.joinSquad(botB, 1) && s.world.joinSquad(botA, 1));
	CHECK(s.world.squadLeader(2, 1) == botB); // the first to join leads
	CHECK(heard(me, 0x24).empty());
	int offers = 0;
	s.squads.onLeaderOffer = [&] { ++offers; };
	CHECK(s.world.joinSquad(me, 1));
	auto offer = heard(me, 0x24);
	CHECK(offer.size() == 1 && offer[0].value == me);
	s.squads.squadMessage(0x24, me + 1); // another player's: not ours
	CHECK(offers == 0);
	s.squads.squadMessage(offer[0].id, offer[0].value);
	CHECK(offers == 1);
	// Slot 0x3c: the leader before no longer leads.
	CHECK(s.world.setSquadLeader(2, 1, me) && s.world.squadLeader(2, 1) == me);
	// The leader (we) leaves: the lowest id left leads, with no question.
	CHECK(s.world.joinSquad(me, 0) && s.world.squadLeader(2, 1) == std::min(botA, botB));
	CHECK(heard(me, 0x24).empty() && s.world.takeSquadMessages(botA).empty());
	CHECK(s.world.joinSquad(std::min(botA, botB), 0) && s.world.squadLeader(2, 1) == std::max(botA, botB));
	// A new squad's first member leads it and is asked nothing.
	CHECK(s.world.joinSquad(me, 2) && s.world.squadLeader(2, 2) == me && heard(me, 0x24).empty());
	// Outside the co-op modes the AI's +6 is true: no offer.
	CHECK(s.world.joinSquad(me, 0));
	s.world.setGameMode("gpm_cq");
	CHECK(s.world.joinSquad(me, 1) && heard(me, 0x24).empty());
}

// The squad's notices (0x00756b60): 2/0x18 from slot 0x3c (0x004c7510, to the
// squad's member set), 2/0x16 from the join (0x004c6c80, the joiner too) and
// 2/0x15 or 2/0x14 (a kick) from the removal (0x004c7bb0, the leaver too).
// The new leader hears himself named and says new_squadleader to the squad
// when it has company, the others read his name; a new squad's first member
// gets no 0x18, a bot nothing; the others read who joined, left or was kicked
// while in a squad of their team; the player leaving hears 2/0x15, which drops
// the commander orders, invites and join requests (0x00757f01); a kicked one
// hears 2/0x14 (HUD_HUD_SQUAD_IS_KICKED and the menu sound "kicked").
TEST(HudMenus_SquadLeaderNotice)
{
	Squads s;
	s.world.spawnPlayer(2);
	const int me = s.world.localPlayer();
	const int other = s.world.addPlayer("Other", 2, false);
	const int bot = s.world.addPlayer("Bot", 2, true);
	const int enemy = s.world.addPlayer("Enemy", 1, false);
	s.squads.setLocalizer([](const std::string& key) -> std::string {
		if (key == "HUD_HUD_SQUAD_NEW_SQUADLEADER") return "#PLAYERNAME# is the new Squad Leader";
		if (key == "HUD_HUD_SQUAD_HAS_JOINED") return "#PLAYERNAME# has joined";
		if (key == "HUD_HUD_SQUAD_HAS_LEFT") return "#PLAYERNAME# has left";
		if (key == "HUD_SQUAD_PLAYERKICKEDFROMSQUAD") return "#PLAYERNAME# was kicked";
		return key;
	});
	std::vector<std::string> lines, sounds;
	int radios = 0, left = 0;
	s.squads.onLine = [&](const std::string& line) { lines.push_back(line); };
	s.squads.onSound = [&](const std::string& name) { sounds.push_back(name); };
	s.squads.onNewLeaderRadio = [&] { ++radios; };
	s.squads.onLeftSquad = [&] { ++left; };
	const auto take = [&](int player, int id) {
		std::vector<game::GameWorld::SquadMessage> kind;
		for (const auto& m : s.world.takeSquadMessages(player)) {
			if (m.id == id) {
				kind.push_back(m);
			}
		}
		return kind;
	};
	const auto hear = [&](int player, int id) {
		const auto messages = take(player, id);
		CHECK(messages.size() == 1);
		for (const auto& m : messages) {
			s.squads.squadMessage(m.id, m.value);
		}
	};
	// A join: the set's players, the joiner too (2/0x16); the first leads, no 0x18.
	CHECK(s.world.joinSquad(other, 1));
	CHECK(take(other, 0x16).size() == 1);
	CHECK(s.world.joinSquad(bot, 1) && s.world.joinSquad(me, 1));
	CHECK(take(me, 0x16).size() == 1); // our own
	CHECK(take(other, 0x16).size() == 2 && s.world.takeSquadMessages(bot).empty());
	s.world.takeSquadMessages(other);
	// Lines: the others' joins while we are in a squad, not our own.
	s.squads.squadMessage(0x16, other);
	s.squads.squadMessage(0x16, me);
	CHECK(lines.size() == 1 && lines[0] == "Other has joined");
	s.squads.squadMessage(0x16, enemy); // another team's
	CHECK(lines.size() == 1);
	lines.clear();
	// Slot 0x3c: every human member hears it, the bot nothing.
	CHECK(s.world.setSquadLeader(2, 1, me));
	auto toMe = take(me, 0x18);
	auto toOther = take(other, 0x18);
	CHECK(toMe.size() == 1 && toMe[0].value == me && toOther.size() == 1 && toOther[0].value == me);
	CHECK(s.world.takeSquadMessages(bot).empty());
	s.squads.squadMessage(toMe[0].id, toMe[0].value);
	CHECK(radios == 1 && lines.size() == 1 && lines[0] == "HUD_HUD_SQUAD_SQUADLEADER");
	// Another's lead: his name, no voice of ours.
	CHECK(s.world.setSquadLeader(2, 1, other));
	hear(me, 0x18);
	CHECK(radios == 1 && lines.size() == 2 && lines[1] == "Other is the new Squad Leader");
	// A leader leaving: he hears 2/0x15, those left 2/0x15 and the new leader 2/0x18.
	s.world.takeSquadMessages(me);
	s.world.takeSquadMessages(other);
	CHECK(s.world.joinSquad(other, 0));
	CHECK(take(other, 0x15).size() == 1);
	toMe = s.world.takeSquadMessages(me);
	CHECK(toMe.size() == 2 && toMe[0].id == 0x15 && toMe[0].value == other && toMe[1].id == 0x18 && toMe[1].value == me);
	lines.clear();
	s.squads.squadMessage(0x15, other);
	CHECK(lines.size() == 1 && lines[0] == "Other has left");
	// Our leaving drops the queued questions' kinds; the others' does not.
	CHECK(left == 0);
	s.squads.squadMessage(0x15, me);
	CHECK(left == 1);
	s.squads.squadMessage(0x15, other); // we are in a squad: the line again
	CHECK(lines.size() == 2);
	// A kick: the kicked hears 2/0x14, not 0x15; the others read his name, he reads his own line.
	CHECK(s.world.joinSquad(other, 1));
	s.world.takeSquadMessages(me);
	s.world.takeSquadMessages(other);
	CHECK(s.world.joinSquad(other, 0, true));
	CHECK(take(other, 0x15).empty());
	lines.clear();
	CHECK(s.world.joinSquad(other, 1));
	s.world.takeSquadMessages(other);
	s.world.takeSquadMessages(me);
	CHECK(s.world.joinSquad(me, 0, true) == true);
	const auto kicked = take(me, 0x14);
	CHECK(kicked.size() == 1 && kicked[0].value == me && take(other, 0x14).size() == 1);
	s.squads.squadMessage(0x14, me);
	CHECK(lines.size() == 1 && lines[0] == "HUD_HUD_SQUAD_IS_KICKED" && sounds == std::vector<std::string> {"kicked"});
	s.squads.squadMessage(0x14, other);
	CHECK(lines.size() == 2 && lines[1] == "Other was kicked");
	// Alone: a new squad's first member leads it, with no 0x18.
	CHECK(s.world.joinSquad(me, 2));
	CHECK(take(me, 0x18).empty() && s.world.squadLeader(2, 2) == me);
}

// A private squad (the squad manager's join 0x004c7290, the HUD's
// category-2 lines 0x00756b60 and question kind 0): the leader's lock
// (column 8, slot 0x20) is the round's; a player without the squad's bit
// in his invite mask is refused, its leader asked (2/0x11) and the player
// told (2/0xc); a bot hears nothing (no connection); the invite's bit lets
// him in and the join clears it; a leader's no keeps that player's later
// requests from asking (0x007a7d10 / 0x007a5e30); a full squad answers
// 2/0xb; an emptied squad loses its lock.
TEST(HudMenus_PrivateSquadAsksTheLeader)
{
	Squads s;
	s.world.spawnPlayer(2);
	const int me = s.world.localPlayer();
	const int asker = s.world.addPlayer("Asker", 2, false);
	const int bot = s.world.addPlayer("Bot", 2, true);
	CHECK(me >= 0 && s.world.joinSquad(me, 1));
	s.squads.setLocalizer([](const std::string& key) -> std::string {
		if (key == "HUD_HUD_SQUAD_HAS_ASKED_TO_JOIN") {
			return "#PLAYERNAME# has asked to join your squad";
		}
		if (key == "HUD_HUD_SQUAD_PRIVATE_REQUEST_JOIN") {
			return "#SQUADNAME# squad is private";
		}
		if (key == "HUD_HUD_SQUAD_FULL") {
			return "#TEAMNAME# #SQUADNAME# squad is full";
		}
		return key;
	});
	std::vector<std::string> lines;
	std::vector<std::pair<int, std::string>> asked;
	s.squads.onLine = [&](const std::string& line) { lines.push_back(line); };
	s.squads.onJoinRequest = [&](int player, const std::string& line) { asked.push_back({player, line}); };
	s.squads.teamName = [](int team) { return team == 2 ? std::string("EU") : std::string("PAC"); };
	s.squads.update(me);
	s.squads.clickSquadList(me, s.row(1, 2), 8);
	CHECK(s.world.squadPrivate(2, 1) && s.squads.locked(2, 1));
	using Join = game::GameWorld::SquadJoin;
	s.world.takeSquadMessages(me); // our own 2/0x16
	CHECK(s.world.requestJoinSquad(asker, 1) == Join::Private && s.squadOf(asker) == 0);
	auto toLeader = s.world.takeSquadMessages(me);
	auto toAsker = s.world.takeSquadMessages(asker);
	CHECK(toLeader.size() == 1 && toLeader[0].id == 0x11 && toLeader[0].value == asker);
	CHECK(toAsker.size() == 1 && toAsker[0].id == 0xc && toAsker[0].value == 1);
	s.squads.squadMessage(toLeader[0].id, toLeader[0].value);
	CHECK(asked.size() == 1 && asked[0].first == asker && asked[0].second == "Asker has asked to join your squad");
	// The local player's own refusal line (a squad he asked).
	s.squads.squadMessage(0xc, 1);
	CHECK(!lines.empty() && lines.back() == "Alpha squad is private");
	// A bot is refused too and hears nothing; its leader is asked.
	CHECK(s.world.requestJoinSquad(bot, 1) == Join::Private && s.world.takeSquadMessages(bot).empty());
	toLeader = s.world.takeSquadMessages(me);
	CHECK(toLeader.size() == 1 && toLeader[0].value == bot);
	// Turned down: that player's next request asks nothing.
	s.squads.denyJoinRequest(bot);
	s.squads.squadMessage(0x11, bot);
	CHECK(asked.size() == 1);
	// Invited (slot 0x30's bit): the join takes and clears it.
	s.world.setSquadInvite(asker, 1, true);
	CHECK(s.world.squadInvites(asker) == (1u << 1));
	CHECK(s.world.requestJoinSquad(asker, 1) == Join::Joined && s.squadOf(asker) == 1 && s.world.squadInvites(asker) == 0);
	const auto joined = s.world.takeSquadMessages(me); // the join's 2/0x16 alone
	CHECK(joined.size() == 1 && joined[0].id == 0x16 && joined[0].value == asker);
	// Six: full (2/0xb to the player, the squad).
	for (int i = 0; i < 4; ++i) {
		const int member = s.world.addPlayer("M" + std::to_string(i), 2, true);
		s.world.joinSquad(member, 1);
	}
	const int late = s.world.addPlayer("Late", 2, false);
	s.world.setSquadInvite(late, 1, true);
	CHECK(s.world.requestJoinSquad(late, 1) == Join::Full);
	const auto toLate = s.world.takeSquadMessages(late);
	CHECK(toLate.size() == 1 && toLate[0].id == 0xb && toLate[0].value == 1);
	s.squads.squadMessage(0xb, 1);
	CHECK(lines.back() == "EU Alpha squad is full");
	// Emptied, the squad goes with its lock.
	for (const auto& p : s.world.playerList()) {
		if (p.squad == 1) {
			s.world.joinSquad(p.id, 0);
		}
	}
	CHECK(!s.world.squadPrivate(2, 1));
}

// A joined game's left click (the HUD's input, 0x00754290): with a soldier
// it goes to the HUD's buttons (a rose's entry, the scoreboard), not to the
// spawn screen's choice of a point; without one, a spawn icon picks its
// point; elsewhere the HUD receives the click, including DONE.
TEST(HudMenus_JoinedClickReachesTheHud)
{
	CHECK(menu::joinedClick(true, -1) == menu::JoinedClick::Hud);
	CHECK(menu::joinedClick(true, 3) == menu::JoinedClick::Hud);
	CHECK(menu::joinedClick(false, 3) == menu::JoinedClick::SpawnAt);
	CHECK(menu::joinedClick(false, -1) == menu::JoinedClick::Hud);
}

// The scoreboard's menu state (10, 0x0079ab90) shows the map list with it
// (LevelsListShow: the Server tab's map vote), and leaving it hides both
// and the server tab's selection.
TEST(HudMenus_ScoreboardShowsTheMapList)
{
	hud::HudManager hud(nullptr);
	menu::showScoreboard(hud, true);
	CHECK(hud.number("ScoreboardShow") == 1 && hud.number("LevelsListShow") == 1);
	hud.set("ServerInfoSelected", 1);
	menu::showScoreboard(hud, false);
	CHECK(hud.number("ScoreboardShow") == 0 && hud.number("LevelsListShow") == 0 && hud.number("ServerInfoSelected") == 0);
}

// Joined, SquadMenu.createSquad without the box (a console line, as the
// key sweep's) asks the server for the first free squad (ChangeSquadName),
// leaving the one he is in first (LeaveSquad); the commander asks nothing.
TEST(HudMenus_CreateSquadJoinedWithoutTheBox)
{
	Squads s;
	RadarWorld remote;
	game::GameWorld::PlayerInfo me, mate;
	me.id = 0;
	me.team = 2;
	mate.id = 1;
	mate.team = 2;
	mate.squad = 1;
	remote.players = {me, mate};
	std::vector<std::pair<int, std::string>> created;
	std::vector<int> left;
	menu::SquadMenu::Remote r;
	r.world = &remote;
	r.create = [&](int squad, const std::string& name) { created.push_back({squad, name}); };
	r.leave = [&](int squad) { left.push_back(squad); };
	s.squads.setRemote(r);
	CHECK(s.squads.createSquad(0));
	CHECK(created.size() == 1 && created[0].first == 2 && created[0].second == "Bravo" && left.empty());
	remote.players[0].squad = 1;
	CHECK(s.squads.createSquad(0));
	CHECK(created.size() == 2 && created[1].first == 2 && left.size() == 1 && left[0] == 1);
	remote.players[0].squad = 0;
	remote.players[0].commander = true;
	CHECK(!s.squads.createSquad(0) && created.size() == 2);
}

// The orders' minimap icons by kind (0x0078b110 over the tables of
// 0x00786b7a..): the leader's plain, the commander's "Commander" ones;
// a repair order shows the repair icon, not the move one.
TEST(HudMenus_OrderMapIcons)
{
	CHECK(menu::orderMapIcon(4, true) == "Ingame/Minimap/Icons/orderMoveCommander.tga");
	CHECK(menu::orderMapIcon(5, true) == "Ingame/Minimap/Icons/orderAttackCommander.tga");
	CHECK(menu::orderMapIcon(6, false) == "Ingame/Minimap/Icons/orderDefend.tga");
	CHECK(menu::orderMapIcon(7, true) == "Ingame/Minimap/Icons/orderRepairCommander.tga");
	CHECK(menu::orderMapIcon(9, false) == "Ingame/Minimap/Icons/orderMine.tga");
	CHECK(menu::orderMapIcon(0, false) == "Ingame/Commander/tools/orbit_strike.tga");
	CHECK(menu::orderMapIcon(2, true) == "Ingame/Minimap/Icons/icon_UAV.tga");
	CHECK(menu::orderMapIcon(10, false) == "Ingame/Commander/tools/orbit_strike.tga");
	CHECK(menu::orderMapIcon(10, true).empty() && menu::orderMapIcon(-1, false).empty() && menu::orderMapIcon(11, false).empty());
}

TEST(HudMenus_SquadLeaderSpawnMarkerTextures)
{
	const menu::SquadSpawnMarkerStyle unselected = menu::squadSpawnMarkerStyle(false, true);
	CHECK(unselected.label == "HUD_TEXT_MENU_SPAWN_PLAYER_SL");
	CHECK(unselected.texture == "Ingame/Minimap/Icons/spawn_SquadUnSelected.dds");
	const menu::SquadSpawnMarkerStyle selected = menu::squadSpawnMarkerStyle(true, true);
	CHECK(selected.label == unselected.label && selected.texture == "Ingame/Minimap/Icons/spawn_SquadSelected.dds");
	const menu::SquadSpawnMarkerStyle unavailable = menu::squadSpawnMarkerStyle(false, false);
	CHECK(unavailable.label == unselected.label
		&& unavailable.texture == "Ingame/Minimap/Icons/spawn_SquadUnSelectedInactive.dds");
	const menu::SquadSpawnMarkerStyle selectedUnavailable = menu::squadSpawnMarkerStyle(true, false);
	CHECK(selectedUnavailable.label == unselected.label
		&& selectedUnavailable.texture == "Ingame/Minimap/Icons/spawn_SquadSelectedInactive.dds");
}

TEST(HudMenus_JoinedSpawnGroupMarkersUseNetworkedGroups)
{
	// The APC's carrying object can be out of scope; its received group remains
	// visible at the group's networked position and keeps the compact id.
	const std::vector<host::HudWorld::SpawnGroupInfo> groups {
		{1, 2, -1, -40.0f, 12.0f, true},       // control-point group
		{194, 2, 3, 25.0f, -8.0f, false},      // own squad, inactive, independent of seat
		{192, 2, -1, 912.0f, 940.0f, false},   // out-of-scope APC, over 850 m away
		{193, 1, -1, 0.0f, 0.0f, true},        // another team's group
	};
	const auto markers = main::joinedSpawnGroupMarkers(groups, 2, 3, 194);
	CHECK(markers.size() == 3);
	CHECK(markers[0].id == 1 && markers[0].x == -40.0f && markers[0].z == 12.0f);
	CHECK(markers[0].active && !markers[0].selected && !markers[0].ownSquad);
	CHECK(main::joinedSpawnGroupTexture(markers[0]) == "Ingame/Minimap/Icons/spawn_UnSelected.dds");
	CHECK(markers[1].id == 192 && markers[1].x == 912.0f && markers[1].z == 940.0f);
	CHECK(!markers[1].active && !markers[1].ownSquad);
	CHECK(main::joinedSpawnGroupTexture(markers[1]) == "Ingame/Minimap/Icons/spawn_UnSelectedInactive.dds");
	CHECK(markers[2].id == 194 && markers[2].selected && !markers[2].active && markers[2].ownSquad);
	CHECK(main::joinedSpawnGroupTexture(markers[2]) == "Ingame/Minimap/Icons/spawn_SquadSelectedInactive.dds");
	CHECK(main::joinedOwnSquadSpawnGroup(groups, 2, 3) == 194);
	CHECK(main::joinedOwnSquadSpawnGroup(groups, 2, 0) == -1);
	CHECK(main::joinedOwnSquadSpawnGroup(groups, 1, 3) == -1);

	const std::vector<host::HudWorld::SpawnGroupInfo> overlap {
		{194, 2, 3, 50.0f, 50.0f, false},
		{192, 2, -1, 50.0f, 50.0f, true},
	};
	const auto overlappingMarkers = main::joinedSpawnGroupMarkers(overlap, 2, 3, 194);
	CHECK(overlappingMarkers.size() == 2);
	CHECK(overlappingMarkers[0].id == 192 && !overlappingMarkers[0].ownSquad);
	CHECK(overlappingMarkers[1].id == 194 && overlappingMarkers[1].ownSquad);
	CHECK(overlappingMarkers[0].x == overlappingMarkers[1].x
		&& overlappingMarkers[0].z == overlappingMarkers[1].z);
}

// The flares / active defence meter (0x007be490): ready full with the
// countermeasure icon; the press drains it over one round's interval (the
// ads' 5 s shield) with the icon blinking; the reload fills it with the
// reload icon; then ready again. Off the seat (no PIFlareFire firearm) hidden.
TEST(HudFlare_ActiveDefenceMeter)
{
	hud::HudManager hud(nullptr);
	menu::FlareHud flare;
	menu::FlareHudInput in;
	in.present = true;
	in.otherGuns = true;
	in.interval = 5;
	in.seconds = 0.5f;
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTime") == 1 && hud.number("FlaresReloadTimeShow") == 1);
	CHECK(hud.number("FlareUseShow") == 1 && hud.number("FlareBlink") == 0);
	// The press: the stamp's frame keeps the value, the next drains it.
	in.pressed = true;
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTime") == 1);
	in.pressed = false;
	flare.update(hud, in);
	CHECK(std::fabs(hud.number("FlaresReloadTime") - 0.9f) < 1e-4f);
	CHECK(hud.number("FlareUseShow") == 1 && hud.number("FlareBlink") == 1);
	for (int i = 0; i < 7; ++i) {
		flare.update(hud, in);
	}
	CHECK(std::fabs(hud.number("FlaresReloadTime") - 0.2f) < 1e-4f && hud.number("FlareUseShow") == 1);
	// The reload (after the interval): its progress, the reload icon.
	in.reloading = true;
	in.reload = 0.25f;
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTime") == 0.25f && hud.number("FlaresReloadTimeShow") == 1);
	CHECK(hud.number("FlareUseShow") == 0);
	// Done: ready (the stamp went with the reload).
	in.reloading = false;
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTime") == 1 && hud.number("FlareUseShow") == 1);
	// A press held through the reload stamps again once ready.
	in.reloading = in.pressed = true;
	flare.update(hud, in);
	in.reloading = false;
	flare.update(hud, in);
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTime") < 1);
	// No PIFlareFire firearm: hidden.
	in.present = false;
	flare.update(hud, in);
	CHECK(hud.number("FlaresReloadTimeShow") == 0 && hud.number("FlareUseShow") == 0);
}

TEST(HudMap_UnidentifiedAndTypedSpotPoints)
{
	menu::MapPointSpots spots;
	spots.add(41, -73, 16); // VTNoVehicleType, the ordinary rose's spot
	CHECK(spots.markers().size() == 1);
	CHECK(spots.markers()[0].texture == "Ingame/Minimap/Icons/unitSpotted.tga");
	CHECK(spots.markers()[0].x == 41 && spots.markers()[0].z == -73);
	spots.tick(11);
	spots.add(41, -73, 0); // another point, not a refreshed object marker
	CHECK(spots.markers().size() == 2);
	CHECK(spots.markers()[1].texture == "Ingame/Vehicles/Icons/Minimap/mini_hovertank.tga");
	spots.tick(1);
	CHECK(spots.markers().size() == 1 && spots.markers()[0].left == 11);
	spots.tick(11);
	CHECK(spots.markers().empty());
	spots.add(-4000, -4000, 16); // sky/no ray hit
	CHECK(spots.markers().empty());
	for (const auto& [type, texture] : std::vector<std::pair<int, const char*>> {
		{1, "mini_fav.tga"}, {4, "mini_APC.tga"}, {6, "mini_Jet.tga"}, {21, "mini_mech.tga"},
		{22, "mini_rib.tga"}, {23, "mini_attack_Heli.tga"}, {24, "mini_Transport_Heli.tga"},
		{25, "kit_Sniper_outline.tga"}, {26, "mini_Soldier.dds"}, {27, "unitSpotted.tga"}}) {
		spots.add(1, 2, type);
		CHECK(spots.markers().back().texture.find(texture) != std::string::npos);
	}
	for (int i = 0; i < 100; ++i) spots.add(i, 2, 16);
	CHECK(spots.markers().size() == 64 && spots.markers().back().x == 99);
	spots.clear();
	CHECK(spots.markers().empty());
}

TEST(HudMap_SpotRayCapturedOnOpeningRadio)
{
	hud::HudManager hud([](const std::string&, std::string&) { return false; });
	menu::CommRoses roses(hud);
	int captures = 0;
	roses.onOpenRadio = [&] { ++captures; };
	roses.openRadio(false);
	CHECK(captures == 1);
	roses.openSpotted(); // selecting a specific type retains the same target
	CHECK(captures == 1);
	roses.close();
	CHECK(captures == 1);
	roses.openRadio(true);
	CHECK(captures == 2);
}

TEST(HudMenus_LocalRefusalsReachPersonalList)
{
	Squads s;
	const int me = s.world.addPlayer("Me", 2, false);
	menu::HudChat chat(s.hud);
	s.squads.setLocalizer([](const std::string& key) {
		return key == "HUD_HUD_SQUAD_MUST_LEAVE_TO_CREATE" ? std::string("Leave #SQUADNAME# first") : "localized:" + key;
	});
	s.squads.onLine = [&](const std::string& line) { chat.addPersonal(line); };
	s.world.joinSquad(me, 1);
	CHECK(!s.squads.setCreateSelect(me, true));
	chat.update(0);
	CHECK(chat.personalRows() == std::vector<std::string> {"Leave Alpha first"});
	s.world.setCommanderEnabled(true);
	CHECK(s.world.setCommander(2, me));
	CHECK(!s.squads.setCreateSelect(me, true));
	chat.update(0);
	CHECK(chat.personalRows().back() == "localized:HUD_HUD_SQUAD_COMMANDER_MUST_RESIGN");
}

TEST(HudQuestions_RemovalRefreshesVisiblePrompt)
{
	menu::HudQuestions questions;
	std::vector<std::string> shown;
	int clears = 0, answers = 0;
	questions.onClear = [&] { ++clears; shown.clear(); };
	questions.onLine = [&](const std::string& line) { shown.push_back(line); };
	questions.onQuestion = questions.onLine;
	questions.onAnswer = [&](const auto&, bool, bool) { ++answers; };
	questions.ask(menu::HudQuestions::CommanderOffer, 2, "offer");
	questions.ask(menu::HudQuestions::Vote, 1, "vote");
	CHECK(shown.front() == "offer");
	questions.forget(menu::HudQuestions::Vote); // hidden: don't disturb the offer
	CHECK(shown.front() == "offer");
	questions.ask(menu::HudQuestions::Vote, 1, "vote");
	questions.forget(menu::HudQuestions::CommanderOffer);
	CHECK(shown == std::vector<std::string> {"vote"});
	questions.forget(menu::HudQuestions::Vote);
	CHECK(shown.empty() && !questions.front() && answers == 0 && clears > 0);
}

// Made commander (2/0x21, 0x00756e07): 0x0079e390 answers the pending
// commander orders, join requests and invites no (answer 0, quiet 1: the
// refusals go out, their lines don't), then the squad leader questions,
// showing the next; the offer of command (kind 3) stays.
TEST(HudQuestions_NewCommanderRefusesPendingButKeepsTheOffer)
{
	using Q = menu::HudQuestions;
	Q questions;
	std::vector<std::string> shown;
	std::vector<std::tuple<Q::Kind, int, bool, bool>> answers;
	questions.onClear = [&] { shown.clear(); };
	questions.onLine = [&](const std::string& line) { shown.push_back(line); };
	questions.onAnswer = [&](const Q::Question& q, bool yes, bool quiet) { answers.emplace_back(q.kind, q.value, yes, quiet); };
	questions.ask(Q::JoinRequest, 7, "join");
	questions.ask(Q::Invite, 3, "invite");
	questions.ask(Q::SquadLeader, 4, "leader");
	questions.ask(Q::CommanderOffer, 2, "offer");
	questions.becameCommander();
	CHECK(answers.size() == 3);
	if (answers.size() == 3) {
		CHECK(answers[0] == std::make_tuple(Q::JoinRequest, 7, false, true));
		CHECK(answers[1] == std::make_tuple(Q::Invite, 3, false, true));
		CHECK(answers[2] == std::make_tuple(Q::SquadLeader, 4, false, true));
	}
	CHECK(questions.front() && questions.front()->kind == Q::CommanderOffer);
	CHECK(!shown.empty() && shown.front() == "offer");
}

// Our own leaving (2/0x15, 0x00757f01..27): the commander order, invite and
// join request questions are answered no, quietly, the leadership offer and
// the commander's offer stay.
TEST(HudQuestions_LeavingTheSquadRefusesPendingButKeepsTheOffers)
{
	using Q = menu::HudQuestions;
	Q questions;
	std::vector<std::tuple<Q::Kind, int, bool, bool>> answers;
	questions.onAnswer = [&](const Q::Question& q, bool yes, bool quiet) { answers.emplace_back(q.kind, q.value, yes, quiet); };
	questions.ask(Q::JoinRequest, 7, "join");
	questions.ask(Q::Invite, 3, "invite");
	questions.ask(Q::CommanderOrder, 1, "order");
	questions.ask(Q::SquadLeader, 1, "leader");
	questions.ask(Q::CommanderOffer, 2, "offer");
	questions.leftSquad();
	CHECK(answers.size() == 3);
	if (answers.size() == 3) {
		CHECK(answers[0] == std::make_tuple(Q::CommanderOrder, 1, false, true));
		CHECK(answers[1] == std::make_tuple(Q::Invite, 3, false, true));
		CHECK(answers[2] == std::make_tuple(Q::JoinRequest, 7, false, true));
	}
	CHECK(questions.front() != nullptr);
}

TEST(HudCommander_ApplicationAndResultFeedback)
{
	menu::CommanderMessages messages;
	std::vector<std::string> lines, voices;
	int assigned = 0, lost = 0, filled = 0;
	messages.localize = [](const std::string& key) { return key + " #TEAMNAME#"; };
	messages.teamName = [](int team) { return team == 1 ? "PAC" : "EU"; };
	messages.onLine = [&](const auto& line) { lines.push_back(line); };
	messages.onVoice = [&](const auto& voice) { voices.push_back(voice); };
	messages.onAssigned = [&] { ++assigned; };
	messages.onLost = [&] { ++lost; };
	messages.onPositionFilled = [&] { ++filled; };
	messages.applied(2);
	CHECK(lines.back() == "HUD_HUD_COMMANDER_APPLIED EU");
	messages.handle(0x21, 2, false, false); // enemy assignment: silent
	CHECK(voices.empty());
	messages.handle(0x21, 2, false, true);
	CHECK(voices.back() == "new_commander" && assigned == 0);
	messages.handle(0x21, 2, true, true);
	CHECK(voices.back() == "commander_assign" && assigned == 1);
	messages.handle(0x22, 2, false, false);
	CHECK(lines.back() == "HUD_COMMANDERAPPLY_POSFILLED EU" && filled == 1);
	messages.handle(0x25, 2, false, true);
	CHECK(lost == 0);
	messages.handle(0x25, 2, true, true);
	CHECK(lines.back() == "HUD_HUD_COMMANDER_NO_LONGER EU" && lost == 1);
}

// The kill line's weapon as 0x0075a2b8..0x0075a3c6 picks it: a soldier
// names its weapon; a vehicle with a VehicleHud its hudName even when empty
// (a Titan gun hub: retail's empty brackets) unless enhanced names the gun;
// a vehicle without a VehicleHud names the weapon.
TEST(HudMenus_KillWeaponName)
{
	world::ObjectTemplate soldier(0x9493, "Soldier", "pac_assault", 1);
	world::ObjectTemplate tank(0x9496, "PlayerControlObject", "eu_tank", 2);
	tank.components().push_back("VehicleHud");
	tank.settings()["vehicleHud.hudName"] = "\"EU TANK\"";
	world::ObjectTemplate hub(0x9496, "PlayerControlObject", "eu_aacannon_hub", 3);
	hub.components().push_back("VehicleHud");
	world::ObjectTemplate bare(0x9496, "PlayerControlObject", "bare", 4);
	world::ObjectTemplate gun(0x94d3, "GenericFireArm", "EU_AAcannon_Firearm_Barrel", 5);
	gun.settings()["weaponHud.hudName"] = "\"UNLOCALIZED TITAN AA CANNON\"";

	CHECK(menu::HudChat::killWeapon(&soldier, &gun, false) == "UNLOCALIZED TITAN AA CANNON");
	CHECK(menu::HudChat::killWeapon(&tank, &gun, false) == "EU TANK");
	CHECK(menu::HudChat::killWeapon(&hub, &gun, false).empty());
	CHECK(menu::HudChat::killWeapon(&hub, &gun, true) == "UNLOCALIZED TITAN AA CANNON");
	CHECK(menu::HudChat::killWeapon(&bare, &gun, false) == "UNLOCALIZED TITAN AA CANNON");
	CHECK(menu::HudChat::killWeapon(nullptr, &gun, true).empty());
}
