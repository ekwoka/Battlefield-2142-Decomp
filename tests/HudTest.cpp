// The HUD: fonts, and the game's HUD scripts building the node tree that
// variables then show, fill and label (the scripts need $BF2142_GAME_DIR).
#include "Console/Console.h"
#include "Console/ConsoleBinding.h"
#include "Hud/Hud.h"
#include "Hud/Widescreen.h"
#include "IO/File/FileManager.h"
#include "IO/Localization/Localization.h"
#include "Main/DeploymentLifecycle.h"
#include "Main/HudMenusVehicles.h"
#include "Main/MapOrderMarker.h"
#include "Main/MapPlayerMarker.h"
#include "TestMain.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace dice::hfe;

TEST(DeploymentDone_InitialAndDeathRespawnLifecycle)
{
	using dice::main::DeploymentDoneAction;
	using dice::main::deploymentDoneAction;
	CHECK(deploymentDoneAction(false, true, false, true, 0) == DeploymentDoneAction::None);
	CHECK(deploymentDoneAction(true, false, false, true, 0) == DeploymentDoneAction::None);
	CHECK(deploymentDoneAction(true, true, false, true, 0) == DeploymentDoneAction::InitialSpawn);
	CHECK(deploymentDoneAction(true, true, true, false, 0) == DeploymentDoneAction::None);
	CHECK(deploymentDoneAction(true, true, false, false, 4.1f) == DeploymentDoneAction::Respawn);
	CHECK(deploymentDoneAction(true, true, false, false, 0.1f) == DeploymentDoneAction::Respawn);
	CHECK(deploymentDoneAction(true, true, false, false, 0) == DeploymentDoneAction::Respawn);
	// After the initial spawn, each later death waits for its own timer.
	CHECK(deploymentDoneAction(true, true, false, false, 15) == DeploymentDoneAction::Respawn);
	CHECK(deploymentDoneAction(true, true, false, false, 0) == DeploymentDoneAction::Respawn);
}

// --menu over a level with no soldier of ours draws no HUD; a game joined
// from the menu (playTeam 0, its soldier the server's) has its HUD and spawn
// screen (live R4: a menu join of a retail server showed neither).
TEST(DeploymentScreen_MenuJoinedGameHasItsHud)
{
	using dice::main::levelHudShown;
	CHECK(!levelHudShown(true, 0, false));
	CHECK(levelHudShown(true, 0, true));
	CHECK(levelHudShown(true, 2, false) && levelHudShown(false, 0, false) && levelHudShown(false, 0, true));
}

TEST(DeploymentScreen_EnterClosesAndConfirmsWhileTimerRuns)
{
	using dice::main::deploymentScreenShown;
	CHECK(deploymentScreenShown(false, false, false)); // dead: shown
	CHECK(!deploymentScreenShown(false, false, true)); // dead, Enter pressed: hidden
	CHECK(deploymentScreenShown(true, true, false) && !deploymentScreenShown(true, false, true));
	// Enter on the open screen is DONE; opening it is not confirmation.
	CHECK(dice::main::deploymentDoneAction(false, true, false, false, 3) == dice::main::DeploymentDoneAction::None);
	CHECK(dice::main::deploymentConfirmPressed(false, true, true));
	CHECK(!dice::main::deploymentConfirmPressed(false, true, false));
	CHECK(dice::main::deploymentConfirmPressed(true, false, true));
	CHECK(!dice::main::deploymentConfirmPressed(false, false, true));
	CHECK(!dice::main::deploymentConfirmPressed(false, true, true, true)); // SQUAD -> KIT
	CHECK(dice::main::deploymentConfirmPressed(true, false, true, true)); // DONE closes either tab
}

TEST(DeploymentScreen_UnmatchedJoinedPickStaysOpen)
{
	using dice::main::joinedSpawnPickCanSubmit;
	CHECK(joinedSpawnPickCanSubmit(false, -1, false)); // no explicit marker: no network submission
	CHECK(joinedSpawnPickCanSubmit(true, 192, true));
	CHECK(!joinedSpawnPickCanSubmit(true, 192, false)); // removed received ID: do not submit or close
	CHECK(!joinedSpawnPickCanSubmit(true, -1, false)); // invalid explicit pick: do not submit or close
}

TEST(DeploymentScreen_KilledLinesShowOutsideTheSpawnScreen)
{
	using dice::main::killedInfoShown;
	CHECK(killedInfoShown(true, 12, false, true));  // man down, screen closed: critically wounded + timer
	CHECK(!killedInfoShown(true, 12, false, false));  // man down, screen opened
	CHECK(!killedInfoShown(false, 12, false, false)); // dead: the spawn screen is up
	CHECK(killedInfoShown(false, 12, false, true));   // dead, Enter pressed: killed + timer
	CHECK(!killedInfoShown(false, 0, false, true));   // never died (initial deployment)
	// A retail server's joining player waits its spawn time too (T5: 14 s): no killed lines all the same.
	CHECK(!killedInfoShown(false, 14, false, true, true));
	CHECK(!killedInfoShown(false, 14, false, false, true));
}

TEST(Hud_ParsesFonts)
{
	const auto font = hud::parseHudFont("header\r\n2\r\ntest\r\n128\r\n64\r\n13.000000\r\nglyphs\r\n2\r\n"
										"65\t0.125000\t4.250000\t0.025000\t2\t44\t16\t49\t25\r\n"
										"86\t0.000000\t4.000000\t0.000000\t2\t50\t16\t55\t25\r\n"
										"kerning\r\n65\t86\t-0.375000\r\n");
	CHECK(font.has_value());
	if (!font) {
		return;
	}
	CHECK(font->textureWidth == 128 && font->textureHeight == 64 && font->lineHeight == 13);
	CHECK(font->glyph('A') && font->glyph('A')->top == 2 && font->glyph('A')->x1 == 49);
	CHECK(std::abs(font->width("AV") - (4.4f + 4.0f - 0.375f)) < 1e-4f);
}

TEST(Hud_ShowLogicAndBars)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global GlobalHud",
			 "hudBuilder.setNodeShowVariable ShowIngameHud",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createBarNode GlobalHud Health 3 100 500 200 10",
			 "hudBuilder.setBarNodeTexture 0 Ingame/empty.tga",
			 "hudBuilder.setBarNodeTexture 1 Ingame/full.tga",
			 "hudBuilder.setBarNodeValueVariable PlayerHealth",
			 "hudBuilder.setNodeLogicShowVariable NOT IsSpectator 1",
		 }) {
		console.execute(line, out);
	}
	CHECK(manager.frame(0).empty()); // ShowIngameHud is 0
	manager.set("ShowIngameHud", 1);
	manager.set("PlayerHealth", 0.25f);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		CHECK(quads[1].texture == "Menu/HUD/Texture/Ingame/full.tga");
		CHECK(quads[1].x0 == 100 && quads[1].x1 == 150 && quads[1].u1 == 0.25f);
	}
	manager.set("IsSpectator", 1);
	CHECK(manager.frame(0).empty());
}

// setBarNodeSnap is pixels (0x007eb2c0): the empty length rounds to whole
// snap cells, ceiled from the left, floored from the right, swapped by
// snapDir. The HUD's 105-pixel snap-4 bars move in 4-pixel steps.
TEST(Hud_BarSnapIsPixels)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Bars",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createBarNode Bars Left 3 100 0 105 12",
			 "hudBuilder.setBarNodeTexture 1 Ingame/left.tga",
			 "hudBuilder.setBarNodeValueVariable Value",
			 "hudBuilder.setBarNodeSnap 4",
			 "hudBuilder.createBarNode Bars Right 2 100 20 105 12",
			 "hudBuilder.setBarNodeTexture 1 Ingame/right.tga",
			 "hudBuilder.setBarNodeValueVariable Value",
			 "hudBuilder.setBarNodeSnap 4",
			 "hudBuilder.createBarNode Bars LeftDir 3 100 40 105 12",
			 "hudBuilder.setBarNodeTexture 1 Ingame/leftdir.tga",
			 "hudBuilder.setBarNodeValueVariable Value",
			 "hudBuilder.setBarNodeSnap 4",
			 "hudBuilder.setBarNodeSnapDir 1",
			 "hudBuilder.createBarNode Bars Default 3 100 60 200 10",
			 "hudBuilder.setBarNodeTexture 1 Ingame/default.tga",
			 "hudBuilder.setBarNodeValueVariable Value",
		 }) {
		CHECK(console.execute(line, out) != ConsoleResult::Error);
	}
	manager.set("Value", 0.6f); // 42 empty pixels: 10.5 cells
	int seen = 0;
	for (const auto& q : manager.frame(0)) {
		if (q.texture.find("left.tga") != std::string::npos && q.texture.find("leftdir") == std::string::npos) {
			++seen;
			CHECK(q.x0 == 100 && q.x1 == 161); // 11 cells empty
			CHECK(std::abs(q.u1 - 61 / 105.0f) < 1e-5f);
		} else if (q.texture.find("right.tga") != std::string::npos) {
			++seen;
			CHECK(q.x0 == 140 && q.x1 == 205); // 10 cells empty
		} else if (q.texture.find("leftdir.tga") != std::string::npos) {
			++seen;
			CHECK(q.x1 == 165); // floored by snapDir
		} else if (q.texture.find("default.tga") != std::string::npos) {
			++seen;
			CHECK(q.x1 == 220); // default snap 1: 80 whole pixels empty
		}
	}
	CHECK(seen == 4);
}

TEST(Hud_SameNamedListKeepsItsPictureParent)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createPictureNode Global Members 181 10 213 157",
			 "hudBuilder.setPictureNodeTexture Ingame/test.tga",
			 "hudBuilder.setNodeShowVariable ShowSquadMemberList",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createListNode Members MEMBERS 4 66 205 87 16 0",
			 "hudBuilder.setListNodeBackgroundColor 1 0 0 1",
		 }) {
		CHECK(console.execute(line, out) != ConsoleResult::Error);
	}
	CHECK(manager.active() != manager.find("Members"));
	CHECK(manager.frame(0).empty());
	manager.set("ShowSquadMemberList", 1);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		CHECK(quads[0].texture == "Menu/HUD/Texture/Ingame/test.tga");
		CHECK(quads[0].x0 == 181 && quads[0].y0 == 10);
		CHECK(quads[1].texture == "Menu/Console/white.dds");
		CHECK(quads[1].x0 == 185 && quads[1].y0 == 76);
	}
}

TEST(Hud_RejectsCyclesWhenReusingNodeNames)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Group",
			 "hudBuilder.createSplitNode Group Group",
			 "hudBuilder.createSplitNode Group Child",
			 "hudBuilder.createSplitNode Global Alternate",
			 "hudBuilder.createSplitNode Alternate Child",
			 "hudBuilder.createSplitNode Child GROUP",
			 "hudBuilder.createPictureNode Group Icon 0 0 10 10",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.setPictureNodeTexture Ingame/test.tga",
		 }) {
		CHECK(console.execute(line, out) != ConsoleResult::Error);
	}
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 1 && quads.front().texture == "Menu/HUD/Texture/Ingame/test.tga");
}

// setBarNodeRound (Bf2BarNode slot 0x120 0x007e9380; render 0x007eb2c0 calls
// 0x007eafc0 when it is set): the quads are wedges of 2 pi * value clockwise
// from up about the node's middle; drawn in the texture's own colours, whatever the node colour.
TEST(Hud_RoundBarWedge)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Items",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createBarNode Items Ring 2 -16 -16 64 64",
			 "hudBuilder.setBarNodeTexture 1 Ingame/Bars/repair_tool_gradient.dds",
			 "hudBuilder.setBarNodeTexture 0 Ingame/GeneralIcons/empty.tga",
			 "hudBuilder.setBarNodeValueVariable AbilityBar",
			 "hudBuilder.setNodeColor 0 0 0 1",
			 "hudBuilder.setBarNodeRound 1 64 64",
		 }) {
		console.execute(line, out);
	}
	manager.set("AbilityBar", 0.5f);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		for (const auto& q : quads) {
			CHECK(q.sweepAbout && std::fabs(q.sweep - 3.14159265f) < 1e-5f);
			CHECK(q.sweepCentre[0] == quads[0].x0 + 32 && q.sweepCentre[1] == quads[0].y0 + 32); // the node's middle
			CHECK(q.color[0] == 1 && q.color[1] == 1 && q.color[2] == 1 && q.color[3] == 1); // the texture's own colours (orange), not the authored 0 0 0
		}
		CHECK(quads[1].x1 - quads[1].x0 == 32); // the linear clip stays under the wedge
	}
	// Half a turn clockwise from up keeps the right half, the side the type-2 fill keeps.
	const auto pieces = hud::sweepPieces({{0, 0, 0, 0}, {64, 0, 1, 0}, {64, 64, 1, 1}, {0, 64, 0, 1}}, 32, 32, 3.14159265f);
	CHECK(!pieces.empty());
	for (const auto& piece : pieces) {
		for (const auto& p : piece) {
			CHECK(p[0] >= 32 - 1e-3f);
		}
	}
}

// enhanced.hudWidescreen: shiftNode turns a split into a full-screen
// transform, so its children move with it, as Remaster's hudfix does.
TEST(Hud_ShiftNodeMovesASplitsChildren)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode BottomLeftStatic Side",
			 "hudBuilder.createPictureNode Side Box 0 0 10 10",
			 "hudBuilder.setPictureNodeTexture Ingame/a.tga",
		 }) {
		console.execute(line, out);
	}
	const auto at = [&](float x, float y) {
		const auto quads = manager.frame(0);
		return std::any_of(quads.begin(), quads.end(), [&](const hud::HudQuad& q) { return q.x0 == x && q.y0 == y; });
	};
	CHECK(at(-1, 563)); // a split passes BottomLeftStatic's origin on
	CHECK(manager.shiftNode("Side", -120));
	CHECK(!manager.shiftNode("NoSuchNode", 120));
	CHECK(at(-121, 563)); // now a full-screen transform at -120, 0 under it
	CHECK(!at(-1, 563));
}

// enhanced.hudWidescreen's layout for the window's aspect. At 16:9 it is
// Remaster's hudfix: PortedMenuShader.fx's fAspectComp = 12.0/16.0,
// HudRotation.con's 120 moves of the sides, Menu_server_hudfix.zip's frames
// at -134 0 1367 1024. At 4:3 (or narrower) it is the authored HUD.
TEST(Hud_WidescreenLayoutForTheWindowsAspect)
{
	const auto same = [](const hud::WidescreenLayout& l, float scale, int shift, int x, int w) {
		return std::fabs(l.xScale - scale) < 1e-6f && l.sideShift == shift && l.frameX == x && l.frameWidth == w;
	};
	CHECK(same(hud::widescreenLayout(1024, 768), 1.0f, 0, 0, 1024)); // 4:3
	CHECK(same(hud::widescreenLayout(1600, 1200), 1.0f, 0, 0, 1024));
	CHECK(same(hud::widescreenLayout(1280, 1024), 1.0f, 0, 0, 1024)); // 5:4 keeps the authored HUD
	CHECK(same(hud::widescreenLayout(1920, 1080), 0.75f, 120, -134, 1367)); // 16:9: the hudfix's numbers
	CHECK(same(hud::widescreenLayout(2560, 1440), 0.75f, 120, -134, 1367));
	CHECK(same(hud::widescreenLayout(3440, 1440), 1440.0f * 4 / (3 * 3440), 285, -317, 1836)); // 21:9 (UWQHD)
	CHECK(same(hud::widescreenLayout(5120, 1440), 0.375f, 600, -667, 2732)); // 32:9
	// Whatever the aspect, the squeezed HUD keeps 4:3's shape and the frames
	// still cover the whole window (their authored 0..1024 on screen).
	for (const auto& size : {std::pair {1920, 1080}, std::pair {2560, 1080}, std::pair {3440, 1440}, std::pair {3840, 1080},
			 std::pair {5120, 1440}, std::pair {1366, 768}}) {
		const auto l = hud::widescreenLayout(size.first, size.second);
		CHECK(std::fabs(l.xScale * size.first / size.second - 4.0f / 3.0f) < 1e-5f);
		CHECK(400 + (l.frameX - 400) * l.xScale <= 0);
		CHECK(400 + (l.frameX + l.frameWidth - 400) * l.xScale >= 1024);
		// The sides stay inside the window: 9/10 of the room the squeeze opens.
		CHECK(l.sideShift > 0 && l.sideShift < 400 / l.xScale - 400);
	}
}

// A resized window re-lays the HUD from the layout it had: the sides move by
// the difference, the frames take the new span, and 4:3 puts them back.
TEST(Hud_WidescreenLayoutFollowsAResize)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode BottomRightStatic BottomRightStaticHud",
			 "hudBuilder.createPictureNode BottomRightStaticHud Gauge 0 0 10 10",
			 "hudBuilder.setPictureNodeTexture Ingame/a.tga",
			 "hudBuilder.createPictureNode BottomLeftStatic GunEuFrame 0 0 1024 1024",
			 "hudBuilder.setPictureNodeTexture Ingame/b.tga",
		 }) {
		console.execute(line, out);
	}
	const auto quadAt = [&](float x, float y, float w) {
		const auto quads = manager.frame(0);
		return std::any_of(quads.begin(), quads.end(),
			[&](const hud::HudQuad& q) { return q.x0 == x && q.y0 == y && (w == 0 || std::fabs(q.x1 - q.x0 - w) < 1e-3f); });
	};
	CHECK(quadAt(401, 563, 0)); // the authored gauge
	CHECK(quadAt(-1, 563, 1024)); // the authored frame
	hud::WidescreenLayout applied;
	hud::applyWidescreenLayout(manager, applied, hud::widescreenLayout(1920, 1080));
	CHECK(quadAt(521, 563, 0)); // 16:9: the gauge 120 out
	CHECK(quadAt(-135, 563, 1367));
	hud::applyWidescreenLayout(manager, applied, hud::widescreenLayout(3440, 1440));
	CHECK(quadAt(686, 563, 0)); // 21:9: 285 out
	CHECK(quadAt(-318, 563, 1836));
	hud::applyWidescreenLayout(manager, applied, hud::widescreenLayout(1024, 768));
	CHECK(quadAt(401, 563, 0)); // back to 4:3
	CHECK(quadAt(-1, 563, 1024));
}

// The corner roots (the "Ingame" MemeFile's transforms): a picture at 0, 0
// under BottomLeftStatic and BottomRightStatic draws at -1, 563 and 401, 563.
TEST(Hud_CornerRootsFromTheMemeFile)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createPictureNode BottomLeftStatic Left 0 0 10 10",
			 "hudBuilder.setPictureNodeTexture Ingame/a.tga",
			 "hudBuilder.createPictureNode BottomRightStatic Right 0 0 10 10",
			 "hudBuilder.setPictureNodeTexture Ingame/b.tga",
		 }) {
		console.execute(line, out);
	}
	// (Drawn in both passes.)
	const auto quads = manager.frame(0);
	const auto at = [&](const char* texture, float x, float y) {
		return std::any_of(quads.begin(), quads.end(), [&](const hud::HudQuad& q) {
			return q.texture == std::string("Menu/HUD/Texture/Ingame/") + texture && q.x0 == x && q.y0 == y;
		});
	};
	CHECK(at("a.tga", -1, 563));
	CHECK(at("b.tga", 401, 563));
}

TEST(Hud_PassesAndOrTerms)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 // Drawn in the second pass only, for either weapon.
			 "hudBuilder.createSplitNode Global WeaponHuds",
			 "hudBuilder.setNodeShowVariable CrosshairIconShow",
			 "hudBuilder.setNodeLogicShowVariable AND AffectedByEMPShow 1",
			 "hudBuilder.createPictureNode WeaponHuds Cross 0 298 19 5",
			 "hudBuilder.setPictureNodeTexture cross.tga",
			 "hudBuilder.setNodeLogicShowVariable EQUAL GuiIndex 83",
			 "hudBuilder.setNodeLogicShowVariable OR GuiIndex 84",
			 "hudBuilder.setNodePosVariable 0 CrossLeftPos",
			 // In the first pass only, and only with the map open.
			 "hudBuilder.createPictureNode Global Spawn 10 10 16 16",
			 "hudBuilder.setPictureNodeTexture spawn.tga",
			 "hudBuilder.setNodeShowVariable MapShow",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.setNodeLogicShowVariable OR UpdateAllEnabled 1",
			 "hudBuilder.setNodeLogicShowVariable NOT IsSpectator 1",
		 }) {
		console.execute(line, out);
	}
	manager.set("CrosshairIconShow", 1);
	manager.set("GuiIndex", 84);
	manager.set("CrossLeftPos", 375);
	auto quads = manager.frame(0);
	CHECK(quads.size() == 1);
	if (quads.size() == 1) {
		CHECK(quads[0].texture == "Menu/HUD/Texture/cross.tga" && quads[0].x0 == 375 && quads[0].y0 == 298);
	}
	manager.set("GuiIndex", 12);
	CHECK(manager.frame(0).empty());
	manager.set("MapShow", 1);
	quads = manager.frame(0);
	CHECK(quads.size() == 1 && quads[0].texture == "Menu/HUD/Texture/spawn.tga");
	CHECK(manager.number("AffectedByEMPShow") == 0);

	// The profile's colour, as GeneralOptions.con writes it.
	console.execute("game.setCrossHairColor 256.000000 128.000000 0.000000", out);
	CHECK(manager.number("CrossHairColorRed") == 1 && std::abs(manager.number("CrossHairColorGreen") - 128 / 255.0f) < 1e-6f);
	CHECK(manager.number("CrossHairColorBlue") == 0 && manager.number("CrossHairColorAlpha") == 1);
}

TEST(Hud_GameHudScripts)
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
	console.run("ClientArchives.con", {}, out);
	hud::HudManager manager([&files](const std::string& path, std::string& text) {
		std::vector<uint8_t> data;
		if (!files.readFile(path, data)) {
			return false;
		}
		text.assign(data.begin(), data.end());
		return true;
	});
	hud::registerHudConsoleMethods(console, manager);
	console.setScriptOutput(false, false);
	console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out);
	std::fprintf(stderr, "  %zu HUD nodes\n", manager.nodeCount());
	CHECK(manager.nodeCount() > 2000);
	for (const char* name : {"ShowIngameHud", "ShowSoldierHud", "PlayerHealthShow", "PrimaryAmmoShow", "UsingChildHud",
			 "MenuBackgroundAlpha"}) {
		manager.set(name, 1);
	}
	manager.set("PlayerHealth", 0.8f);
	manager.setString("PlayerHealthString", "80");
	const auto quads = manager.frame(1 / 30.0f);
	const bool healthBar = std::any_of(quads.begin(), quads.end(),
		[](const hud::HudQuad& q) { return q.texture.find("healthBaseGradient") != std::string::npos; });
	const bool text = std::any_of(quads.begin(), quads.end(),
		[](const hud::HudQuad& q) { return q.texture.find("Fonts/") == 0; });
	std::fprintf(stderr, "  %zu quads (health bar %d, text %d)\n", quads.size(), healthBar, text);
	CHECK(healthBar);
	CHECK(text);
}

// The shipped commander screen (HudElementsCommander.con): the collapsed
// minimap tab's header reopens it (the hidden mini-map no longer takes the
// click), and Resign, a transparent button (colour alpha 0) over its
// picture, still takes the click.
TEST(Hud_CommanderScreenTabAndResignClicks)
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
	console.run("ClientArchives.con", {}, out);
	hud::HudManager manager([&files](const std::string& path, std::string& text) {
		std::vector<uint8_t> data;
		if (!files.readFile(path, data)) {
			return false;
		}
		text.assign(data.begin(), data.end());
		return true;
	});
	hud::registerHudConsoleMethods(console, manager);
	console.setScriptOutput(false, false);
	console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out);
	std::vector<std::string> ran;
	manager.setCommandRunner([&ran](const std::string& command) { ran.push_back(command); });
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	for (const char* name : {"ShowIngameHud", "ShowSoldierHud", "CommanderShow", "CommanderSquadTabShowFull",
			 "CommanderMapTabShowFull", "CommanderToolsTabShowFull"}) {
		manager.set(name, 1);
	}
	std::vector<hud::HudQuad> quads;
	const auto run = [&] {
		for (int i = 0; i < 90; ++i) {
			quads = manager.frame(1 / 30.0f);
		}
	};
	run();
	float x = 0, z = 0;
	CHECK(manager.miniMapWorldAt(729, 8, x, z)); // the open tab's map
	manager.set("CommanderMapTabShowFull", 0);
	run();
	CHECK(!manager.miniMapWorldAt(729, 8, x, z));
	const auto clicked = [&](float px, float py, const std::string& command) {
		ran.clear();
		manager.click(px, py);
		return std::find(ran.begin(), ran.end(), command) != ran.end();
	};
	// The collapsed tab sits at 651, -166: its header button at 684, 2 (145 x 17).
	CHECK(clicked(729, 8, "CommanderMenu.toggleMapTab"));
	const auto resign = std::find_if(quads.begin(), quads.end(),
		[](const hud::HudQuad& q) { return q.texture.find("resign_buttonBg") != std::string::npos; });
	CHECK(resign != quads.end());
	if (resign != quads.end()) {
		CHECK(clicked((resign->x0 + resign->x1) / 2, (resign->y0 + resign->y1) / 2, "Commander.commanderResign"));
	}
}

// Verify the actual shipped node tree in both mods, through ready/cooldown
// transitions. Other tools keep their own authored ordering.
TEST(Hud_ShippedSupplyLabelOrder)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		io::FileManager files;
		files.setRootPath(gameDir);
		files.addSearchPath(mod);
		Console console(&files);
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		CHECK(console.run("ClientArchives.con", {}, out));
		hud::HudManager manager([&files](const std::string& path, std::string& text) {
			std::vector<uint8_t> data;
			if (!files.readFile(path, data)) return false;
			text.assign(data.begin(), data.end());
			return true;
		});
		hud::registerHudConsoleMethods(console, manager);
		console.setScriptOutput(false, false);
		CHECK(console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out));
		manager.setLocalizer([](const std::string& key) {
			return key == "HUD_TEXT_COMMANDER_SUPPLIES" ? "SUPPLIES" : key;
		});
		CHECK(manager.repairSupplyLabelOrder());
		CHECK(!manager.repairSupplyLabelOrder()); // already corrected
		for (const char* name : {"ShowIngameHud", "ShowSoldierHud", "CommanderShow", "CommanderToolsTabShowFull"})
			manager.set(name, 1);
		for (bool reloading : {false, true, false}) {
			manager.set("SupplyReloading", reloading ? 1 : 0);
			manager.set("SupplyShowFullStatus", reloading ? 0 : 1);
			manager.set("SupplyTimeUntilReloaded", 0.5f);
			std::vector<hud::HudQuad> quads;
			for (int i = 0; i < 90; ++i) quads = manager.frame(1 / 30.0f);
			// Supply starts at (11, 604) in the original layout. Derive the
			// region from its icon so Remaster's layout is covered as well.
			const auto icon = std::find_if(quads.begin(), quads.end(), [](const auto& q) {
				return q.texture.find("tools/supply_drop.tga") != std::string::npos;
			});
			CHECK(icon != quads.end());
			if (icon == quads.end()) continue;
			const float left = icon->x0 - 2, top = icon->y0 - 2;
			int status = -1, glyphs = 0;
			for (size_t i = 0; i < quads.size(); ++i) {
				const auto& q = quads[i];
				if (q.x0 < left || q.x0 >= left + 150 || q.y0 < top || q.y0 >= top + 25) continue;
				if (q.texture.find("assistance_buttonStatus.tga") != std::string::npos) status = static_cast<int>(i);
			}
			CHECK(status >= 0);
			for (size_t i = 0; i < quads.size(); ++i) {
				const auto& q = quads[i];
				if (q.x0 >= left + 23 && q.x0 < left + 109 && q.y0 >= top && q.y0 < top + 27
					&& q.texture.find(".dds") != std::string::npos) {
					CHECK(static_cast<int>(i) > status);
					++glyphs;
				}
			}
			CHECK(glyphs == 8);
		}
		// Sat Track uses the same cooldown fill as Supplies, but has a red
		// destroyed-asset background under its armor-gated gray one.
		manager.set("MinimapSatelliteReloading", 1);
		manager.set("MinimapSatelliteTimeUntilReloaded", 0.5f);
		for (const float armor : {1.0f, 0.25f, 0.0f}) {
			manager.set("SatelliteArmor", armor);
			const auto quads = manager.frame(1 / 30.0f);
			const auto icon = std::find_if(quads.begin(), quads.end(), [](const auto& q) {
				return q.texture.find("tools/route_scan.tga") != std::string::npos;
			});
			CHECK(icon != quads.end());
			if (icon == quads.end()) continue;
			const float left = icon->x0 - 2, top = icon->y0 - 2;
			std::vector<std::string> backgrounds;
			for (const auto& q : quads) {
				if (q.x0 == left && q.y0 == top && q.texture.find("assistance_buttonBg") != std::string::npos) {
					backgrounds.push_back(q.texture);
				}
			}
			CHECK(backgrounds.size() == (armor > 0 ? 2 : 1));
			CHECK(!backgrounds.empty() && backgrounds.front().find("assistance_buttonBg_destroyed.tga") != std::string::npos);
			if (armor > 0) {
				CHECK(!backgrounds.empty() && backgrounds.back().find("assistance_buttonBg.tga") != std::string::npos);
			}
		}
	}
}

// The shipped passengers' names panel (HudSetupPlayerNames.con, Remaster's
// hudfix copy too) draws its lines only under VehiclePassengersShow.
TEST(Hud_ShippedPassengerNamesPanel)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		io::FileManager files;
		files.setRootPath(gameDir);
		files.addSearchPath(mod);
		Console console(&files);
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		CHECK(console.run("ClientArchives.con", {}, out));
		hud::HudManager manager([&files](const std::string& path, std::string& text) {
			std::vector<uint8_t> data;
			if (!files.readFile(path, data)) return false;
			text.assign(data.begin(), data.end());
			return true;
		});
		hud::registerHudConsoleMethods(console, manager);
		console.setScriptOutput(false, false);
		CHECK(console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out));
		for (const char* name : {"ShowIngameHud", "ShowSoldierHud", "MenuBackgroundAlpha", "BottomLeftVehicleFadedAlpha", "OccupyingPlayerName1Show"})
			manager.set(name, 1);
		manager.setString("OccupyingPlayerName1String", "1. Driver");
		// Remaster's hudfix moves the panel to x -114; its HUD pass squeezes
		// x by 12/16 about the centre (LevelSources::hudXScale).
		const float squeeze = std::strstr(mod, "Remaster") ? 0.75f : 1.0f;
		const auto panel = [&](bool show) {
			manager.set("VehiclePassengersShow", show ? 1 : 0);
			std::vector<hud::HudQuad> quads;
			for (int i = 0; i < 60; ++i) quads = manager.frame(1 / 30.0f);
			return std::count_if(quads.begin(), quads.end(), [&](const auto& q) {
				const float x0 = 400 + (q.x0 - 400) * squeeze, x1 = 400 + (q.x1 - 400) * squeeze;
				return q.texture.find("playerNameBg") != std::string::npos && q.color[3] > 0.5f && x0 >= 0 && x1 <= 800
					&& q.y0 >= 0 && q.y1 <= 600;
			});
		};
		CHECK(panel(false) == 0);
		// Once per pass: the HUD is drawn twice (0x1002d5d9) and the panel
		// isn't gated on AffectedByEMPShow.
		CHECK(panel(true) == 2);
		CHECK(panel(false) == 0);
	}
}

TEST(Hud_LocalizationAndLists)
{
	// strings.csv: UTF-16LE with a byte-order mark, tab-separated, a column per language.
	const std::u16string text = u"StringID\tEnglish\tGerman\r\nHUD_TEXT_MENU_SCORE_PLAYERS\tPLAYERS\tSPIELER\r\n"
								u"QUOTED\t\"a \u00e9 b\"\tx\r\n"
								u"SPAWN\t\"PRESS \"\"DONE\"\" TO SPAWN\"\tx\r\n";
	std::vector<uint8_t> data {0xff, 0xfe};
	for (char16_t c : text) {
		data.push_back(static_cast<uint8_t>(c));
		data.push_back(static_cast<uint8_t>(c >> 8));
	}
	io::Localization english;
	CHECK(english.load(data, "English"));
	CHECK(english.size() == 3 && english.text("HUD_TEXT_MENU_SCORE_PLAYERS") == "PLAYERS");
	CHECK(english.text("QUOTED") == "a \xc3\xa9 b" && english.text("MISSING") == "MISSING");
	CHECK(english.text("SPAWN") == "PRESS \"DONE\" TO SPAWN");
	io::Localization german;
	CHECK(german.load(data, "German") && german.text("HUD_TEXT_MENU_SCORE_PLAYERS") == "SPIELER");
	CHECK(!io::Localization().load(data, "Klingon"));
	// Ids ignore case and the first of two keeps its text (0x0065b2c0,
	// 0x006956f0): the login page asks for BUTTON_CREATENEWACCOUNT.
	const std::u16string cased = u"StringID\tEnglish\r\nBUTTON_createnewaccount\tCREATE NEW ACCOUNT\r\n"
								 u"BUTTON_CREATENEWACCOUNT\tSECOND\r\n";
	std::vector<uint8_t> casedData;
	for (char16_t c : cased) {
		casedData.push_back(static_cast<uint8_t>(c));
		casedData.push_back(static_cast<uint8_t>(c >> 8));
	}
	io::Localization folded;
	CHECK(folded.load(casedData, "English") && folded.size() == 1);
	CHECK(folded.text("BUTTON_CREATENEWACCOUNT") == "CREATE NEW ACCOUNT");
	CHECK(folded.text("button_CreateNewAccount") == "CREATE NEW ACCOUNT");
	CHECK(english.text("hud_text_menu_score_players") == "PLAYERS" && english.text("Missing_Id") == "Missing_Id");

	// A list node draws its background (header band first, beneath earlier
	// siblings) and its data source's rows at the columns.
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Board",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createPictureNode Board Header 10 10 50 10",
			 "hudBuilder.setPictureNodeTexture header.tga",
			 "hudBuilder.createListNode Board Scores 10 10 200 100 19 1",
			 "hudBuilder.setListNodeData 2",
			 "hudBuilder.setListNodeBorder 20 22 3 8",
			 "hudBuilder.setListNodeBackgroundColor 0.5 0.5 0.5 1",
		 }) {
		console.execute(line, out);
	}
	manager.setListColumns(2, {{8, 100, 0}, {150, 30, 2}});
	manager.setList(2, {{"", ""}, {"", ""}});
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 3);
	if (quads.size() == 3) {
		CHECK(quads[0].texture == "Menu/Console/white.dds" && quads[0].y0 == 10 && quads[0].y1 == 30);
		CHECK(quads[1].texture == "Menu/HUD/Texture/header.tga");
		CHECK(quads[2].texture == "Menu/Console/white.dds" && quads[2].y0 == 30 && quads[2].y1 == 110);
	}
}

TEST(Hud_CompassScrolls)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createCompassNode Global Compass 3 100 10 90 10 1 0",
			 "hudBuilder.setCompassNodeTexture 1 compass.tga",
			 "hudBuilder.setCompassNodeTextureSize 360 10",
			 "hudBuilder.setCompassNodeValueVariable VehicleAngle",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	// 0x007e9560: the strip slides back by floor(value / 360 * 360): facing
	// east its pixels 90..180 show.
	manager.set("VehicleAngle", 90);
	auto quads = manager.frame(0);
	CHECK(quads.size() == 1);
	if (quads.size() == 1) {
		CHECK(quads[0].x0 == 100 && quads[0].x1 == 190);
		CHECK(std::abs(quads[0].u0 - 0.25f) < 1e-5f && std::abs(quads[0].u1 - 0.5f) < 1e-5f);
	}
	// 300 degrees is -60: the strip starts 60 pixels in and a copy a period
	// to the left fills the gap.
	manager.set("VehicleAngle", 300);
	quads = manager.frame(0);
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		CHECK(quads[0].x0 == 160 && quads[0].x1 == 190 && quads[0].u0 == 0);
		CHECK(std::abs(quads[0].u1 - 30 / 360.0f) < 1e-5f);
		CHECK(quads[1].x0 == 100 && quads[1].x1 == 160 && std::abs(quads[1].u0 - 300 / 360.0f) < 1e-5f && quads[1].u1 == 1);
	}
}

TEST(Hud_GunshipMissileIndicatorMovesRight)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
		"hudBuilder.createCompassNode Global Fuel 3 315 440 320 15 0 1",
		"hudBuilder.setCompassNodeTexture 1 fuel.tga",
		"hudBuilder.setCompassNodeTextureSize 170 15",
		"hudBuilder.setCompassNodeBorder 0 0 5 5",
		"hudBuilder.setCompassNodeValueVariable BombFuelAngle",
		"hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
	}) console.execute(line, out);
	float previous = -1;
	for (float life : {1.0f, 0.98f, 0.5f, 0.0f}) {
		manager.set("BombFuelAngle", menu::missileFuelAngle(life));
		const auto quads = manager.frame(0);
		CHECK(quads.size() == 1);
		if (!quads.empty()) {
			CHECK(quads[0].x1 > previous);
			previous = quads[0].x1;
		}
	}
	CHECK(previous >= 634 && previous <= 635);
}

TEST(Hud_CompassSnaps)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createCompassNode Global Arrow 0 316 246 8 107 0 1",
			 "hudBuilder.setCompassNodeTexture 1 arrow.tga",
			 "hudBuilder.setCompassNodeTextureSize 8 107",
			 "hudBuilder.setCompassNodeSnapTexture 1 high.tga",
			 "hudBuilder.setCompassNodeValueVariable PlayerForwardMovement",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	// Snapping past the high end (the node's height less the snap offset,
	// 107 - 60): c stops at 47 and the snap texture shows.
	console.execute("hudBuilder.setCompassNodeSnapOffset 0 60 0 0", out);
	manager.set("PlayerForwardMovement", 200);
	auto quads = manager.frame(0);
	CHECK(quads.size() == 1 && quads[0].texture == "Menu/HUD/Texture/high.tga");
	if (!quads.empty()) {
		CHECK(quads[0].y0 == 246 && quads[0].y1 == 246 - 47 + 107 && std::abs(quads[0].v0 - 47 / 107.0f) < 1e-5f);
	}
	// Within: slid up by floor(10 / 360 * 107) = 2 pixels.
	manager.set("PlayerForwardMovement", 10);
	quads = manager.frame(0);
	CHECK(quads.size() == 1 && quads[0].texture == "Menu/HUD/Texture/arrow.tga" && quads[0].y0 == 246 && quads[0].y1 == 351);
	if (!quads.empty()) {
		CHECK(std::abs(quads[0].v0 - 2 / 107.0f) < 1e-5f);
	}
}

TEST(Hud_MapAndMarkers)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	// A 1024 m level centred on the origin; a clickable spawn point at its
	// north-east quarter.
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	hud::HudManager::MapMarker spawn {"spawn.dds", 256, 256, hud::HudManager::kSpawnMarkerSize};
	spawn.id = 7;
	manager.setMapMarkers({spawn});
	manager.set("MapFullSize", 1);
	auto quads = manager.frame(0);
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		CHECK(quads[0].x0 == 278 && quads[0].y0 == 29 && quads[0].x1 == 790 && quads[0].u1 == 1);
		// 3/4 across, 1/4 down the big map, 16 HUD units.
		CHECK(quads[1].x0 == 278 + 384 - 8 && quads[1].x1 == 278 + 384 + 8);
		CHECK(quads[1].y0 == 29 + 128 - 8 && quads[1].y1 == 29 + 128 + 8);
	}
	CHECK(manager.mapMarkerAt(278 + 384, 29 + 128) == 7 && manager.mapMarkerAt(300, 400) == -1);
	// The minimap eases to its zoom (level 1.5 on foot: 2.3^1.5) round the
	// focus, kept covering the node: in the level's south-west corner the
	// map's corner sits at the node's.
	manager.set("MapFullSize", 0);
	manager.setMapFocus(-500, -500);
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	CHECK(!quads.empty() && quads[0].x0 == 645 && quads[0].y0 == 9 && quads[0].x1 == 791 && quads[0].y1 == 155);
	if (!quads.empty()) {
		const float span = 1 / std::pow(2.3f, 1.5f);
		CHECK(std::abs(quads[0].u0) < 1e-5f && std::abs(quads[0].v1 - 1) < 1e-5f && std::abs(quads[0].u1 - span) < 1e-4f);
	}
	CHECK(quads.size() == 1); // the spawn point is outside the window
	// While playing, the minimap's texture eases to MenuMapAlpha, the
	// profile's minimap transparency (0x0049bad0; 170 / 255 by default,
	// 0x0049bdf0), and its icons take MenuMapIconAlpha (0x00780940).
	CHECK(!quads.empty() && std::abs(quads[0].color[3] - 170.0f / 255.0f) < 1e-3f);
	manager.set("MenuMapAlpha", 0.25f);
	manager.set("MenuMapIconAlpha", 0.5f);
	manager.setMapFocus(256, 256);
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	CHECK(quads.size() == 2 && std::abs(quads[0].color[3] - 0.25f) < 1e-3f && std::abs(quads[1].color[3] - 0.5f) < 1e-3f);
	manager.set("MapFullSize", 1);
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	CHECK(quads.size() == 2 && quads[0].color[3] == 1 && quads[1].color[3] == 1); // the big map: full
	manager.set("MapFullSize", 0);
	manager.set("MenuMapAlpha", 170.0f / 255.0f);
	manager.set("MenuMapIconAlpha", 1);
	manager.setMapFocus(-500, -500);
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	// A combat area of the level's middle half: the big map shows it
	// (widened by 20 of 512 pixels a side) filling the node.
	manager.setMapArea(-256, -256, 256, 256);
	manager.set("MapFullSize", 1);
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	CHECK(!quads.empty());
	if (!quads.empty()) {
		const float u0 = (128 - 20) / 512.0f, u1 = (384 + 20) / 512.0f;
		CHECK(std::abs(quads[0].u0 - u0) < 1e-4f && std::abs(quads[0].u1 - u1) < 1e-4f);
		CHECK(std::abs(quads[0].v0 - u0) < 1e-4f && std::abs(quads[0].v1 - u1) < 1e-4f);
	}
}

TEST(Hud_MapOrderMarkerSizeAndAnchor)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	auto leader = main::mapOrderMarker(5, false, 0, 0);
	auto commander = main::mapOrderMarker(5, true, 0, 0);
	CHECK(leader.has_value() && commander.has_value());
	CHECK(!main::mapOrderMarker(10, false, 0, 0)); // cancel clears the active marker
	if (!leader || !commander) {
		return;
	}
	CHECK(leader->texture == "Ingame/Minimap/Icons/orderAttack.tga");
	CHECK(commander->texture == "Ingame/Minimap/Icons/orderAttackCommander.tga");
	CHECK(leader->size == 15 && leader->height == 31);
	CHECK(commander->size == 15 && commander->height == 47);
	CHECK(leader->offsetX == 0 && leader->offsetY == 0 && commander->offsetX == 0 && commander->offsetY == 0);
	CHECK(leader->upright && commander->upright); // screen-up on a turned map, as 0x0077c610 draws them
	const auto destroy = main::mapOrderMarker(8, false, 0, 0);
	const auto mine = main::mapOrderMarker(9, true, 0, 0);
	CHECK(destroy && destroy->texture == "Ingame/Minimap/Icons/orderDestroy.tga");
	CHECK(mine && mine->texture == "Ingame/Minimap/Icons/orderMineCommander.tga");
	manager.setMapMarkers({*leader, *commander});
	manager.set("MapFullSize", 1);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 3);
	if (quads.size() == 3) {
		const auto& leaderQuad = quads[1];
		const auto& commanderQuad = quads[2];
		CHECK(leaderQuad.x1 - leaderQuad.x0 == 15 && leaderQuad.y1 - leaderQuad.y0 == 31);
		CHECK(commanderQuad.x1 - commanderQuad.x0 == 15 && commanderQuad.y1 - commanderQuad.y0 == 47);
		// Retail centers both rectangles on the map point (screen 534,285).
		CHECK(leaderQuad.x0 == 526 && leaderQuad.y0 == 269);
		CHECK(commanderQuad.x0 == 526 && commanderQuad.y0 == 261);
		CHECK(!leaderQuad.pivotSet && !commanderQuad.pivotSet);
	}
}


// The order line (0x00791090 -> 0x0077bfd0, coloured by 0x0078b110): from the soldier to the order's point.
TEST(Hud_MapOrderLine)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	const auto accepted = main::mapOrderLine(5, true, 0, 0, 0, 100); // the leader's answered attack order, north
	const auto waiting = main::mapOrderLine(4, false, 0, 0, 100, 0);  // an unanswered move order, east
	CHECK(accepted && waiting && !main::mapOrderLine(10, true, 0, 0, 1, 1));
	if (!accepted || !waiting) {
		return;
	}
	CHECK(accepted->texture == "Ingame/Minimap/map_Line.tga" && accepted->size == 8);
	CHECK(accepted->color[0] == 0.792f && accepted->color[1] == 0.2f && accepted->color[2] == 0.949f && accepted->color[3] == 1 && accepted->iconAlpha);
	CHECK(waiting->color[0] == 0.7f && waiting->color[3] == 0.8f && !waiting->iconAlpha);
	manager.setMapMarkers({*accepted, *waiting});
	manager.set("MapFullSize", 1);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 3);
	if (quads.size() == 3) {
		// 0.5 px a metre about the map point (534, 285): 50 px long, 8 wide, centred on the midpoint of its ends.
		const auto& north = quads[1];
		const auto& east = quads[2];
		CHECK(north.x1 - north.x0 == 8 && north.y1 - north.y0 == 50 && north.x0 == 530 && north.y0 == 235);
		CHECK(std::abs(north.rotation) < 0.01f);
		CHECK(east.x1 - east.x0 == 8 && east.y1 - east.y0 == 50 && east.x0 == 555 && east.y0 == 260);
		CHECK(std::abs(east.rotation - 90) < 0.01f); // its top towards the point
	}
}

TEST(Hud_ListBordersSelectionScrollbar)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createListNode Global Scores 10 10 200 100 19 1",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.setListNodeData 2",
			 "hudBuilder.setListNodeBorder 20 22 3 8",
			 "hudBuilder.setListNodeBorderColor 0 0 1 1",
			 "hudBuilder.setListNodeSelectColor 1 0 0 1",
			 "hudBuilder.setListNodeScrollbar 10 3",
			 "hudBuilder.setListNodeScrollbarColor 0 1 0 1",
			 "hudBuilder.setListNodeScrollbarBackgroundColor 0 1 1 1",
		 }) {
		console.execute(line, out);
	}
	manager.setListColumns(2, {{8, 100, 0}});
	// Rows from y 30, 19 apart, while one fits above 110 - 22: rows at 30,
	// 49 and 68 (87 + 19 > 88), of five: a scroll bar.
	manager.setList(2, {{""}, {""}, {""}, {""}, {""}});
	manager.setListSelection(2, 1);
	const auto quads = manager.frame(0);
	// The top band, then the right, bottom and left bands (0x007de7d0),
	// the selection, the bar's track and thumb.
	CHECK(quads.size() == 7);
	if (quads.size() == 7) {
		CHECK(quads[0].y0 == 10 && quads[0].y1 == 30 && quads[0].x1 == 210);
		CHECK(quads[1].x0 == 202 && quads[1].y0 == 30 && quads[1].y1 == 110);
		CHECK(quads[2].y0 == 88 && quads[2].x1 == 202);
		CHECK(quads[3].x1 == 13 && quads[3].y0 == 30);
		CHECK(quads[4].color[0] == 1 && quads[4].x0 == 13 && quads[4].x1 == 202 && quads[4].y0 == 49 && quads[4].y1 == 68);
		CHECK(quads[5].x0 == 197 && quads[5].x1 == 207 && quads[5].y0 == 30 && quads[5].y1 == 88);
		// The thumb: 3 of 5 of the track less two rows, (58 - 38) * 0.6.
		CHECK(quads[6].y0 == 30 && std::abs(quads[6].y1 - 42) < 1e-4f);
	}
}

// The strings' "|C1001" toggles the highlight and draws none of its
// digits (0x007dff79 skips 6); native's bare "|c" row mark still works.
TEST(Hud_ListColourCodes)
{
	const std::string font = "header\r\n2\r\ntest\r\n128\r\n64\r\n13.000000\r\nglyphs\r\n2\r\n"
							 "65\t0\t4\t0\t2\t44\t16\t49\t25\r\n"
							 "49\t0\t4\t0\t2\t50\t16\t55\t25\r\n";
	Console console;
	hud::HudManager manager([&font](const std::string& path, std::string& text) {
		text = font;
		return path.find("t.dif") != std::string::npos;
	});
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createListNode Global Lines 10 10 200 100 19 1",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.setListNodeData 2",
			 "hudBuilder.setListNodeFont Fonts/t.dif 0",
		 }) {
		console.execute(line, out);
	}
	manager.setListColumns(2, {{0, 0, 0}});
	manager.setListTextColor(2, 1, 1, 1, 1);
	const auto glyphs = [&](const std::string& text, int& highlighted) {
		manager.setList(2, {{text}});
		int n = 0;
		highlighted = 0;
		for (const hud::HudQuad& q : manager.frame(0)) {
			if (q.texture.find("t.dds") != std::string::npos) {
				++n;
				highlighted += q.color[1] < 0.7f;
			}
		}
		return n;
	};
	int highlighted = 0;
	CHECK(glyphs("|C1001A|C10011", highlighted) == 2 && highlighted == 1);
	CHECK(glyphs("|cAA", highlighted) == 2 && highlighted == 2);
	CHECK(glyphs("|c1A", highlighted) == 2 && highlighted == 2);
}

// The commander screen's map (setCommanderPos/Size) and its overhead view:
// the map's texture fades out (MenuMapAlpha, +0x7b0 eased) and the map is
// The commander tools' rings pulse (0x007791a0 / 0x0078eb20): side times
// 1 - 0.09 + 0.18 sin(4 t); plain markers keep their size.
TEST(Hud_CommanderRingPulses)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Minimap", "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512", "hudBuilder.setCommanderPos -300/-300", "hudBuilder.setCommanderSize 600/600"}) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	hud::HudManager::MapMarker ring {"ring.dds", 0, 0, 58};
	ring.pulse = true;
	manager.setMapMarkers({ring, {"icon.dds", 0, 0, 15}});
	manager.set("MapFullSize", 1);
	manager.set("CommanderShow", 1);
	const auto sides = [&] {
		const auto quads = manager.frame(0);
		return quads.size() >= 2 ? std::pair<float, float> {quads[quads.size() - 2].x1 - quads[quads.size() - 2].x0,
										quads.back().x1 - quads.back().x0}
								  : std::pair<float, float> {};
	};
	CHECK(sides() == std::make_pair(52.0f, 15.0f)); // floor(58 x 0.91)
	manager.tickMapTurn(3.14159265f / 8, true); // sin(pi / 2)
	CHECK(sides() == std::make_pair(63.0f, 15.0f)); // floor(58 x 1.09)
}

// zoomed so the node's height spans the camera's ground width about it
// (0x0077c4b0), the marks staying on what it sees.
TEST(Hud_CommanderMapOverhead)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setCommanderPos -300/-300",
			 "hudBuilder.setCommanderSize 600/600",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	manager.setMapMarkers({{"mark.dds", 10, 0, 16}});
	manager.set("MapFullSize", 1);
	manager.set("CommanderShow", 1);
	auto quads = manager.frame(0);
	CHECK(!quads.empty() && quads[0].x0 == 100 && quads[0].y0 == 0 && quads[0].x1 == 700 && quads[0].y1 == 600);
	// The intermediate step is a 2.3x textured map centred on the
	// selected point, before the second step enables the live camera.
	CHECK(manager.commanderMapZoom() == 0);
	float x = 0, z = 0;
	CHECK(manager.mapWorldAt(550, 300, x, z));
	CHECK(std::abs(x - 256) < 1);
	manager.setMapFocus(100, 0);
	manager.cycleMapZoom();
	quads = manager.frame(2);
	CHECK(manager.commanderMapZoom() == 1 && !manager.overhead());
	CHECK(quads.size() == 2 && quads[0].color[3] == 1);
	CHECK(manager.mapWorldAt(400, 300, x, z));
	CHECK(std::abs(x - 100) < 1 && std::abs(z) < 1);
	CHECK(manager.mapWorldAt(550, 300, x, z));
	CHECK(std::abs(x - (100 + 256 / 2.3f)) < 1);
	manager.cycleMapZoom();
	CHECK(manager.commanderMapZoom() == 2 && manager.mapZoom() == 1);
	// 60 m across the node's 600 pixels, over the origin: the mark 10 m
	// east is 100 pixels right of the middle; the map fades to nothing.
	manager.setOverhead(true, 0, 0, 60);
	for (int i = 0; i < 200; ++i) {
		quads = manager.frame(1.0f / 60);
	}
	CHECK(quads.size() == 1);
	if (quads.size() == 1) {
		CHECK(std::abs((quads[0].x0 + quads[0].x1) / 2 - 500) < 1 && std::abs((quads[0].y0 + quads[0].y1) / 2 - 300) < 1);
	}
	float rect[4];
	CHECK(manager.overheadRect(rect) && rect[0] == 100 && rect[3] == 600);
	// Off again: the map comes back.
	manager.setOverhead(false, 0, 0, 60);
	CHECK(!manager.overheadRect(rect));
	for (int i = 0; i < 200; ++i) {
		quads = manager.frame(1.0f / 60);
	}
	CHECK(quads.size() == 2 && quads[0].color[3] == 1);
}

TEST(Hud_CommanderMapSatelliteSweep)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -300/-300",
			 "hudBuilder.setMaxiSize 600/600",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setCommanderPos -300/-300",
			 "hudBuilder.setCommanderSize 600/600",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("map.dds", -300, -300, 600, 600);
	manager.setMapMarkers({{"mark.dds", 0, 0, 16}});
	manager.set("MapFullSize", 1);
	manager.set("CommanderShow", 1);
	const auto sweep = [&]() -> std::optional<hud::HudQuad> {
		for (const auto& q : manager.frame(0)) {
			if (q.texture == "Menu/HUD/Texture/Ingame/Minimap/map_SatelliteScanLine.dds") {
				return q;
			}
		}
		return std::nullopt;
	};
	CHECK(!sweep());
	manager.setSatelliteSweep(0.1f);
	const auto early = sweep();
	CHECK(early && early->x0 == 100 && early->x1 == 175 && early->u0 == 0.5f);
	manager.setSatelliteSweep(0.5f);
	const auto middle = sweep();
	CHECK(middle && middle->x0 == 325 && middle->x1 == 475
		&& middle->y0 == 0 && middle->y1 == 600 && middle->color[3] == 0.8f);
	manager.setSatelliteSweep(0.9f);
	const auto late = sweep();
	CHECK(late && late->x0 == 625 && late->x1 == 700 && late->u1 == 0.5f);
	manager.setOverhead(true, 0, 0, 300);
	manager.setSatelliteSweep(0.5f);
	const auto overhead = sweep();
	CHECK(overhead && overhead->x0 == 250 && overhead->x1 == 550);
	manager.set("CommanderShow", 0);
	CHECK(!sweep());
	manager.set("CommanderShow", 1);
	manager.setSatelliteSweep(std::nullopt);
	CHECK(!sweep());
}

TEST(Hud_CommanderSatelliteContactsCrossFadeAndStayPrivate)
{
	hud::HudManager manager(nullptr);
	manager.setMap("map.dds", -300, -300, 600, 600);
	std::vector<hud::HudManager::SatelliteTarget> targets {{1, -130, 20}, {2, 230, -100}};
	std::vector<hud::HudManager::MapMarker> marks;
	const auto sample = [&](int team, double now, std::optional<float> progress) {
		manager.setSatelliteSweep(progress);
		marks.clear();
		return manager.appendSatelliteContacts(marks, team, now, targets);
	};
	CHECK(!sample(2, 0, 0.0f) && marks.empty());
	CHECK(!sample(2, 1, 0.2f) && marks.empty()); // line at -150
	CHECK(sample(2, 2, 0.3f) && marks.size() == 1);
	if (marks.size() == 1) {
		CHECK(marks[0].texture == "Ingame/Player/Icons/Minimap/mini_SatelliteObject.dds");
		CHECK(marks[0].x == -130 && marks[0].z == 20 && marks[0].size == 16 && marks[0].id == -1);
		CHECK(marks[0].color[0] == 1 && marks[0].color[1] == 0 && marks[0].color[2] == 0 && marks[0].color[3] == 1);
	}
	targets[0].z = 40;
	CHECK(!sample(2, 2.1, 0.3f) && marks.size() == 1 && marks[0].z == 40);
	CHECK(sample(2, 8, 0.8f) && marks.size() == 2); // skipped frames still cross
	CHECK(!sample(2, 10, 0.9f) && marks.size() == 2 && marks[0].color[3] == 0.5f);
	CHECK(!sample(2, 11, std::nullopt) && marks.size() == 1 && marks[0].x == 230);
	CHECK(!sample(0, 11.2, std::nullopt) && marks.empty()); // command lost
	CHECK(!sample(2, 11.3, std::nullopt) && marks.empty()); // no stale contacts
}

// A picture without a texture is a fill in its colour (the commander
// screen's black borders); setPictureNodeCenterPoint's point (about the
// screen's centre) is the rotation's pivot.
TEST(Hud_PictureFillAndPivot)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Items",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 "hudBuilder.createPictureNode Items Border 0 0 100 600",
			 "hudBuilder.setNodeColor 0 0 0 1",
			 "hudBuilder.createPictureNode Items Bar 304 394 193 13",
			 "hudBuilder.setPictureNodeTexture Ingame/bar.tga",
			 "hudBuilder.setPictureNodeRotateVariable Banking",
			 "hudBuilder.setPictureNodeCenterPoint 0 0",
			 "hudBuilder.createPictureNode Items Plain 10 10 20 20",
			 "hudBuilder.setPictureNodeTexture Ingame/plain.tga",
			 "hudBuilder.addNodeBlendEffect 7 2",
		 }) {
		console.execute(line, out);
	}
	manager.set("Banking", 30);
	const auto quads = manager.frame(0);
	CHECK(quads.size() == 3);
	if (quads.size() == 3) {
		CHECK(quads[0].texture == "Menu/Console/white.dds" && quads[0].x1 == 100 && quads[0].color[0] == 0 &&
			quads[0].color[3] == 1);
		CHECK(quads[1].rotation == 30 && quads[1].pivotSet && quads[1].pivot[0] == 400 && quads[1].pivot[1] == 300);
		CHECK(!quads[2].pivotSet && quads[2].blend[0] == 7 && quads[2].blend[1] == 2);
	}
}

// The text node styles (setTextNodeStyle → 0x007af920): 0 centred lines
// (0x007dab10), 1 right-aligned (0x007ebf00), 2 left-aligned with word
// wrap inside the node (0x007ec480).
TEST(Hud_TextNodeStyles)
{
	// A font of one glyph 'A' (10 wide) and the space (5 wide), 12 high.
	const std::string font = "header\r\n2\r\ntest\r\n64\r\n64\r\n12.000000\r\nglyphs\r\n2\r\n"
							 "65\t0.000000\t10.000000\t0.000000\t0\t0\t0\t10\t10\r\n"
							 "32\t0.000000\t5.000000\t0.000000\t0\t0\t0\t0\t0\r\n";
	Console console;
	hud::HudManager manager([&font](const std::string& path, std::string& out) {
		if (path.find("t.dif") == std::string::npos) {
			return false;
		}
		out = font;
		return true;
	});
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {"hudBuilder.createSplitNode Global G", "hudBuilder.createTextNode G Centre 100 0 50 12",
			 "hudBuilder.setTextNodeStyle Fonts/t.dif 0", "hudBuilder.setTextNodeString AA",
			 "hudBuilder.createTextNode G Right 100 20 50 12", "hudBuilder.setTextNodeStyle Fonts/t.dif 1",
			 "hudBuilder.setTextNodeString AA", "hudBuilder.createTextNode G Wrap 100 40 30 30",
			 "hudBuilder.setTextNodeStyle Fonts/t.dif 2", "hudBuilder.setTextNodeString \"AA AA A\""}) {
		console.execute(line, out);
	}
	const auto quads = manager.frame(0);
	std::vector<std::pair<float, float>> at;
	for (const auto& q : quads) {
		at.push_back({q.x0, q.y0});
	}
	// Both passes draw these (no AffectedByEMPShow logic): 9 glyphs each.
	CHECK(at.size() == 18);
	if (at.size() == 18) {
		CHECK(at[0].first == 115 && at[1].first == 125); // centred: (50 - 20) / 2
		CHECK(at[2].first == 130 && at[3].first == 140); // right: 150 - 20
		// "AA AA" is 45 > 30: one word a line; the third starts at 64,
		// above the node's bottom (70): still drawn.
		CHECK(at[4] == std::make_pair(100.0f, 40.0f) && at[5] == std::make_pair(110.0f, 40.0f));
		CHECK(at[6] == std::make_pair(100.0f, 52.0f) && at[8] == std::make_pair(100.0f, 64.0f));
	}
}

// A vehicle's miniMapIconOffset (0x0077dd70 → 0x0077c610): the icon drawn
// that many pixels from its point, turned about the point.
// The minimap turns with the player (0x0078f680): the heading (0x00778ea0)
// eased into the map's turn (+0x80c), the texture and the icons turned
// about the node's centre (0x0077cba0, 0x0077c610) so the view's way is
// up; a static map (MapStatic) or a dead player at the minimap back to
// north; the compass's delayed angle (+0x800) follows.
TEST(Hud_MinimapTurnsWithThePlayer)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setCommanderPos -300/-300",
			 "hudBuilder.setCommanderSize 600/600",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	manager.setMapFocus(0, 0);
	// A mark 100 m east of the player, pointing north.
	manager.setMapMarkers({{"mark.dds", 100, 0, 16, 0}});
	manager.set("MapFullSize", 0);
	const float east = 3.1415927f / 2;
	for (int i = 0; i < 120; ++i) {
		manager.setMapHeading(east);
		manager.tickMapTurn(1.0f / 60, true);
	}
	CHECK(std::abs(manager.mapTurn() - east) < 1e-4f);
	CHECK(std::abs(manager.mapDelayedAngle() - east) < 0.01f);
	std::vector<hud::HudQuad> quads;
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	const float cx = 645 + 73, cy = 9 + 73;
	CHECK(quads.size() == 2);
	if (quads.size() == 2) {
		// The map turned a quarter counter-clockwise about the node's centre.
		CHECK(std::abs(quads[0].rotation + 90) < 0.01f && quads[0].pivotSet && quads[0].pivot[0] == cx && quads[0].pivot[1] == cy);
		CHECK(quads[0].clipped);
		// East is up: the mark straight above the centre, pointing left
		// (north on the turned map).
		const float mx = (quads[1].x0 + quads[1].x1) / 2, my = (quads[1].y0 + quads[1].y1) / 2;
		CHECK(std::abs(mx - cx) <= 1 && my < cy - 40);
		CHECK(std::abs(quads[1].rotation + 90) < 0.01f);
	}
	// An upright mark (a silo's number) keeps screen-up on the turned map.
	{
		hud::HudManager::MapMarker silo {"silo.dds", 100, 0, 16, 0};
		silo.upright = true;
		manager.setMapMarkers({silo});
		quads = manager.frame(1);
		CHECK(quads.size() == 2 && quads[1].rotation == 0);
	}
	// The retail 1.51 entry probe started at 1.5 rad with a settled
	// minimap. At 60 Hz, expansion starts on update 14 while alive, or
	// update 1 when opening deployment on death.
	constexpr float dt = 1.0f / 60;
	constexpr float initialTurn = 1.5f;
	struct MapEntry {
		bool spawning;
		bool commander;
		bool alive;
	};
	for (const MapEntry entry : {MapEntry{false, false, true}, MapEntry{true, false, true},
			 MapEntry{false, true, true}, MapEntry{true, false, false}}) {
		manager.set("MapFullSize", 0);
		manager.set("SpawnShow", 0);
		manager.set("CommanderShow", 0);
		manager.setMapLayer({});
		manager.setMapMarkers({});
		for (int i = 0; i < 120; ++i) {
			manager.setMapHeading(initialTurn);
			manager.tickMapTurn(dt, true);
			manager.frame(dt);
		}
		CHECK(std::abs(manager.mapTurn() - initialTurn) < 1e-4f);

		manager.setMapLayer("combatArea.dds");
		manager.set("MapFullSize", 1);
		manager.set("SpawnShow", entry.spawning);
		manager.set("CommanderShow", entry.commander);
		const int expandOn = entry.alive ? 14 : 1;
		for (int update = 1; update <= expandOn; ++update) {
			manager.setMapHeading(initialTurn);
			manager.tickMapTurn(dt, entry.alive);
			quads = manager.frame(dt);
			CHECK(quads.size() == 2);
			if (quads.size() != 2) {
				continue;
			}
			const auto& map = quads[0];
			if (update < expandOn) {
				CHECK(manager.mapTurn() > 0 && manager.mapTurn() < initialTurn);
				CHECK(map.rotation < 0 && quads[1].rotation == map.rotation);
				CHECK(map.clipped && std::abs(map.clip[2] - map.clip[0] - 146) < 0.01f);
			} else {
				CHECK(manager.mapTurn() == 0 && map.rotation == 0 && quads[1].rotation == 0);
				const float targetWidth = entry.commander ? 600 : 512;
				const float expectedWidth = 146 + (targetWidth - 146) * (1 - std::exp(-6 * dt));
				CHECK(std::abs(map.x1 - map.x0 - expectedWidth) < 0.01f);
			}
		}
		manager.setMapMarkers({{"mark.dds", 100, 0, 16, 30}});
		for (int i = 0; i < 4; ++i) {
			quads = manager.frame(1);
		}
		CHECK(quads.size() == 3);
		if (quads.size() == 3) {
			CHECK(quads[0].rotation == 0 && quads[1].rotation == 0);
			CHECK(quads[2].rotation == 30);
			const float mx = (quads[2].x0 + quads[2].x1) * 0.5f;
			const float my = (quads[2].y0 + quads[2].y1) * 0.5f;
			float wx = 0, wz = 0, northX = 0, northZ = 0;
			CHECK(manager.mapWorldAt(mx, my, wx, wz));
			CHECK(std::abs(wx - 100) < 3 && std::abs(wz) < 3);
			CHECK(manager.mapWorldAt(mx, my - 20, northX, northZ));
			CHECK(std::abs(northX - wx) < 0.01f && northZ > wz);
		}
	}
	manager.set("SpawnShow", 0);
	manager.set("CommanderShow", 0);
	manager.setMapLayer({});
	manager.setMapMarkers({{"mark.dds", 100, 0, 16, 0}});
	manager.set("MapFullSize", 0);
	for (int i = 0; i < 120; ++i) {
		manager.setMapHeading(east);
		manager.tickMapTurn(dt, true);
		manager.frame(dt);
	}
	// A static map: north up again.
	manager.set("MapStatic", 1);
	manager.setMapHeading(east);
	manager.tickMapTurn(1.0f / 60, true);
	CHECK(manager.mapTurn() == 0 && manager.mapDelayedAngle() == 0);
	quads = manager.frame(1);
	CHECK(quads.size() == 2 && quads[0].rotation == 0);
	if (quads.size() == 2) {
		CHECK(std::abs((quads[1].x0 + quads[1].x1) / 2 - cx) > 40);
	}
	// Turning again, then dead at the minimap: back to 0.
	manager.set("MapStatic", 0);
	for (int i = 0; i < 120; ++i) {
		manager.setMapHeading(east);
		manager.tickMapTurn(1.0f / 60, true);
	}
	CHECK(std::abs(manager.mapTurn() - east) < 1e-4f);
	manager.setMapHeading(0);
	manager.tickMapTurn(1.0f / 60, false);
	CHECK(manager.mapTurn() == 0);
}

TEST(Hud_MapMarkerOffset)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -300/-300",
			 "hudBuilder.setMaxiSize 600/600",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	hud::HudManager::MapMarker plain {"mark.dds", 0, 0, 16, 90};
	hud::HudManager::MapMarker moved = plain;
	moved.offsetX = 0;
	moved.offsetY = 8;
	manager.setMapMarkers({plain, moved});
	manager.set("MapFullSize", 1);
	std::vector<hud::HudQuad> marks;
	for (const hud::HudQuad& q : manager.frame(0)) {
		if (q.texture.find("mark.dds") != std::string::npos) {
			marks.push_back(q);
		}
	}
	CHECK(marks.size() == 2);
	if (marks.size() == 2) {
		const hud::HudQuad& a = marks[0];
		const hud::HudQuad& b = marks[1];
		CHECK(!a.pivotSet && b.pivotSet);
		CHECK(b.x0 == a.x0 && b.y0 == a.y0 + 8);
		// The pivot is the point (the plain icon's centre).
		CHECK(b.pivot[0] == (a.x0 + a.x1) / 2 && b.pivot[1] == (a.y0 + a.y1) / 2);
		CHECK(b.rotation == 90);
	}
}

TEST(Hud_MapScaledVehicleFootprint)
{
	for (const bool full : {false, true}) {
		Console console;
		hud::HudManager manager(nullptr);
		hud::registerHudConsoleMethods(console, manager);
		std::string out;
		for (const char* line : {
				 "hudBuilder.createMapNode Global Minimap",
				 "hudBuilder.setMaxiPos -256/-256",
				 "hudBuilder.setMaxiSize 512/512",
				 "hudBuilder.setMiniPos -100/-100",
				 "hudBuilder.setMiniSize 200/200",
				 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
			 }) {
			CHECK(console.execute(line, out) == ConsoleResult::Ok);
		}
		manager.setMap("map.dds", -1024, -1024, 2048, 2048);
		manager.setMapFocus(0, 0);
		manager.setMapZoom(2);
		manager.setMapInVehicle(true);
		manager.set("MapFullSize", full ? 1 : 0);
		hud::HudManager::MapMarker titan {"titan.dds", 0, 0, 20, 90};
		titan.height = 35;
		titan.offsetX = 0.94f;
		titan.offsetY = 8;
		titan.zoomWithMap = true;
		manager.setMapMarkers({titan, {"gunship.dds", 0, 0, 16}});
		const auto quads = manager.frame(0);
		CHECK(quads.size() == 3);
		if (quads.size() != 3) continue;
		const auto& ship = quads[1];
		const auto& aircraft = quads[2];
		const float scale = 0.7f * (full ? 512 : 200 * std::pow(2.3f, 2)) / 512;
		CHECK(ship.x1 - ship.x0 == std::floor(20 * scale));
		CHECK(ship.y1 - ship.y0 == std::floor(35 * scale));
		CHECK(ship.pivotSet && ship.rotation == 90);
		CHECK(std::abs(ship.pivot[0] - ((ship.x0 + ship.x1) / 2 - 0.94f * scale)) < 0.001f);
		CHECK(std::abs(ship.pivot[1] - ((ship.y0 + ship.y1) / 2 - 8 * scale)) < 0.001f);
		CHECK(aircraft.x1 - aircraft.x0 == 16 && aircraft.y1 - aircraft.y0 == 16);
	}
}

TEST(Hud_PlayerMapHeading)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Minimap", "hudBuilder.setMaxiPos -300/-300",
			 "hudBuilder.setMaxiSize 600/600", "hudBuilder.setMiniPos 245/-291", "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1"}) {
		console.execute(line, out);
	}
	manager.setMap("map.dds", -512, -512, 1024, 1024);
	game::GameWorld::PlayerInfo player;
	player.yaw = 90;
	auto east = menu::playerMapMarker(player);
	player.yaw = -90;
	auto west = menu::playerMapMarker(player);
	manager.setMapMarkers({east, west});
	manager.set("MapFullSize", 1);
	std::vector<float> rotations;
	for (const auto& quad : manager.frame(0)) {
		if (quad.texture.find("mini_Soldier.dds") != std::string::npos) rotations.push_back(quad.rotation);
	}
	CHECK(rotations.size() == 2);
	if (rotations.size() == 2) CHECK(rotations[0] == 90 && rotations[1] == -90);
}

// Retail's local view texture has a different aspect and tint from the
// teammate heading arrow. Exercise the marker through the actual HUD path.
TEST(Hud_LocalViewIndicatorRetailShapeAndHeading)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Minimap", "hudBuilder.setMaxiPos -300/-300",
			 "hudBuilder.setMaxiSize 600/600", "hudBuilder.setMiniPos 245/-291", "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1"}) {
		console.execute(line, out);
	}
	manager.setMap("map.dds", -512, -512, 1024, 1024);
	game::GameWorld::PlayerInfo player;
	player.yaw = -90; // the vehicle body can face away from its camera
	manager.setMapMarkers({menu::localViewMapMarker(player, 45)});
	manager.set("MapFullSize", 1);
	int indicators = 0;
	for (const auto& quad : manager.frame(0)) {
		if (quad.texture.find("mini_LocalArrow2.tga") == std::string::npos) continue;
		++indicators;
		CHECK(quad.x1 - quad.x0 == 50);
		CHECK(quad.y1 - quad.y0 == 70);
		CHECK(quad.rotation == 45);
		CHECK(quad.color[0] == 1 && std::fabs(quad.color[1] - 247.0f / 255.0f) < 1e-6f && quad.color[2] == 0);
	}
	CHECK(indicators == 1);
	// On a rotating minimap it follows the camera relative to map turn.
	manager.set("MapFullSize", 0);
	for (int i = 0; i < 120; ++i) {
		manager.setMapHeading(3.1415927f / 4);
		manager.tickMapTurn(1.0f / 60, true);
		manager.frame(1.0f / 60);
	}
	indicators = 0;
	for (const auto& quad : manager.frame(1)) {
		if (quad.texture.find("mini_LocalArrow2.tga") == std::string::npos) continue;
		++indicators;
		CHECK(std::fabs(quad.rotation) < 0.01f);
		CHECK(quad.x1 - quad.x0 == 50 && quad.y1 - quad.y0 == 70);
	}
	CHECK(indicators == 1);
}

// The commander's mini-map tab (Bf2MiniMenuMapNode, 0x007e8a90): the
// level's map at zoom 0 and half alpha filling the node, the players as
// 2-pixel dots (4 for the squad's), the zoom square at the map's focus
// shrunk by the commander map's zoom (120 / clamp(zoom / 2, 1, 100)), and
// a click's world point (0x007e7d00).
TEST(Hud_CommanderMiniMapTab)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.createPictureNode Global CommanderMapTabSelected 651 0 146 188",
			 "hudBuilder.createMiniMapNode CommanderMapTabSelected CommanderMiniMap 6 0 133 163",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	manager.set("MapFullSize", 1);
	hud::HudManager::MiniMapDot mate, squad;
	mate.x = 0;
	mate.z = 0;
	squad.x = 256;
	squad.z = 256;
	squad.squad = true;
	manager.setMiniMapDots({mate, squad}, true);
	manager.setMapFocus(-256, -256);
	std::vector<hud::HudQuad> quads;
	for (int i = 0; i < 3; ++i) {
		quads = manager.frame(1);
	}
	// The node at 657, 0, 133 x 163: the map over it at half alpha.
	const auto mini = std::find_if(quads.begin(), quads.end(), [](const hud::HudQuad& q) {
		return q.texture.find("ingameMap") != std::string::npos && q.x0 == 657;
	});
	CHECK(mini != quads.end());
	if (mini != quads.end()) {
		CHECK(mini->y0 == 0 && mini->x1 == 657 + 133 && mini->y1 == 163 && std::abs(mini->color[3] - 0.5f) < 1e-5f);
	}
	std::vector<hud::HudQuad> dots;
	for (const hud::HudQuad& q : quads) {
		if (q.texture == "Menu/Console/white.dds" && q.x1 - q.x0 <= 4) { // not the tab's own fill
			dots.push_back(q);
		}
	}
	// (The test's nodes have no AffectedByEMPShow logic: both passes draw them.)
	CHECK(dots.size() == 4);
	dots.resize(std::min<size_t>(dots.size(), 2));
	if (dots.size() == 2) {
		CHECK(dots[0].x1 - dots[0].x0 == 2 && dots[1].x1 - dots[1].x0 == 4);
		// The middle of the node; three quarters across, a quarter down.
		CHECK(std::abs(dots[0].x0 + 1 - (657 + 66.5f)) <= 1 && std::abs(dots[0].y0 + 1 - 81.5f) <= 1);
		CHECK(std::abs(dots[1].x0 + 2 - (657 + 133 * 0.75f)) <= 1 && std::abs(dots[1].y0 + 2 - 163 * 0.25f) <= 1);
	}
	// The big map at zoom level 0 (zoom 1): a 120-pixel square.
	const auto square = std::find_if(quads.begin(), quads.end(),
		[](const hud::HudQuad& q) { return q.texture.find("micromap_zoomSquare") != std::string::npos; });
	CHECK(square != quads.end());
	if (square != quads.end()) {
		CHECK(square->x1 - square->x0 <= 120 && square->x1 > square->x0);
	}
	// A click a quarter across and down: the level's north-west quarter's middle.
	float x = 0, z = 0;
	CHECK(manager.miniMapWorldAt(657 + 133 * 0.25f, 163 * 0.25f, x, z));
	CHECK(std::abs(x + 256) < 1 && std::abs(z - 256) < 1);
	CHECK(!manager.miniMapWorldAt(100, 300, x, z));
}

TEST(Hud_SpawnLabelOfAnUntranslatedCpNameIsReadable)
{
	// Remagen's Titan mode names its points CPNAME_RE_Ti_<Name>; the shipped string
	// tables only have the 16/32/64 keys, so the key itself reached the map.
	CHECK(hud::spawnLabelText("CPNAME_RE_Ti_InsertionPoint") == "Insertion Point");
	CHECK(hud::spawnLabelText("CPNAME_RE_Ti_Hotel") == "Hotel");
	CHECK(hud::spawnLabelText("CPNAME_RE_64_MonorailStation") == "Monorail Station");
	CHECK(hud::spawnLabelText("CP_Some_Name") == "Some Name");
	CHECK(hud::spawnLabelText("ID_Alley") == "Alley");
	CHECK(hud::spawnLabelText("Insertion Point") == "Insertion Point");
	CHECK(hud::spawnLabelText("CPNAME_") == "CPNAME ");
}

TEST(Hud_TitanSpawnIsToldFromItsBasePoint)
{
	// Minsk's base is CPNAME_Mi_Ti_EU_Titan, which reads "EU Titan" without its string.
	CHECK(hud::titanSpawnLabel("EU Titan", "CPNAME_Mi_Ti_EU_Titan") == "EU Titan (inside)");
	CHECK(hud::titanSpawnLabel("EU Titan", "EU Headquarters") == "EU Titan");
	CHECK(hud::titanSpawnLabel("EU Titan", "CP_BS_USBASE") == "EU Titan");
}

// The control points' names (BF2142.exe 0x0078bd00, map layer 0x29): every
// named flag's name in setCPFont / setCPFontColor, a 100 x 10 box at the
// point plus (-50, +5), text centred; a close second name steps 10 down; no
// names on the playing minimap at zoom index 0; no name tooltip on spawns.
TEST(Hud_ControlPointNamesFollowRetailLayer)
{
	const std::string font = "header\r\n2\r\ntest\r\n128\r\n64\r\n13.000000\r\nglyphs\r\n1\r\n"
		"65\t0.125000\t4.250000\t0.025000\t2\t44\t16\t49\t25\r\nkerning\r\n0\r\n";
	hud::HudManager manager([&font](const std::string& path, std::string& text) {
		if (path.find("cpfont.dif") == std::string::npos) {
			return false;
		}
		text = font;
		return true;
	});
	Console console;
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {"hudBuilder.createMapNode Global Map", "hudBuilder.setMaxiPos -256/-256",
			 "hudBuilder.setMaxiSize 512/512", "hudBuilder.setMiniPos -73/-73", "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setCPFont \"Fonts/cpfont.dif\"", "hudBuilder.setCPFontColor 23 232 0 1"}) {
		console.execute(line, out);
	}
	manager.setMap("map.dds", 0, 0, 512, 512);
	manager.set("MapFullSize", 1);
	hud::HudManager::MapMarker a {"flag.dds", 256, 256, 32};
	a.label = "A";
	hud::HudManager::MapMarker b = a; // 4 m off: inside the 80 x 10 overlap
	b.x = 260;
	b.z = 252;
	hud::HudManager::MapMarker spawn {"spawn.dds", 100, 100, 16};
	spawn.id = 3;
	manager.setMapMarkers({a, b, spawn});
	const auto names = [&] {
		std::vector<hud::HudQuad> glyphs;
		for (const auto& q : manager.frame(0)) {
			const bool seen = std::any_of(glyphs.begin(), glyphs.end(), [&q](const hud::HudQuad& g) { return g.x0 == q.x0 && g.y0 == q.y0; });
			if (q.texture.find("cpfont.dds") != std::string::npos && !seen) glyphs.push_back(q); // the test's map node draws twice
		}
		return glyphs;
	};
	auto glyphs = names();
	CHECK(glyphs.size() == 2);
	if (glyphs.size() == 2) {
		// Point (400, 300); glyph 14 wide centred in [350, 450]; top at y + 5 + the glyph's top.
		CHECK(std::abs((glyphs[0].x0 + glyphs[0].x1) * 0.5f - 400) <= 1);
		CHECK(std::abs(glyphs[1].y0 - glyphs[0].y0 - 10) < 0.01f); // 4 px lower, so onto the first + 10
		CHECK(std::abs(glyphs[0].color[0] - 23 / 255.0f) < 0.001f && std::abs(glyphs[0].color[1] - 232 / 255.0f) < 0.001f);
	}
	manager.setPointer(400 - 256 + 100, 300 + 256 - 100); // on the spawn icon: no tooltip text
	CHECK(names().size() == 2);
	// The playing minimap: names at zoom index 1, none at 0.
	manager.set("MapFullSize", 0);
	manager.setMapFocus(256, 256);
	manager.setMapZoom(1);
	hud::HudManager::MapMarker far = a; // well off the 146 px minimap
	far.x = 480;
	far.z = 480;
	manager.setMapMarkers({a, b, far});
	for (int i = 0; i < 20; ++i) manager.frame(0.5f); // the rect eases to the minimap
	glyphs = names();
	CHECK(glyphs.size() == 2); // the far name is cut away with the node
	for (const auto& q : glyphs) {
		CHECK(q.x0 >= 327 && q.x1 <= 473 && q.y0 >= 227 && q.y1 <= 373);
	}
	manager.setMapZoom(0);
	CHECK(names().empty());
}

// Non-English text (coverage-7 P8; BF2142.exe 0x00405360): the strings in
// the game's language and its own fonts (Fonts/<language>/), whose glyphs
// are by Unicode code point; HUD text is read as UTF-8 (hud::nextCode), so
// every character of the German, Russian and Chinese strings is a glyph of
// the language's hudFontLocalBold_9.
TEST(Hud_NonEnglishTextHasGlyphs)
{
	std::string s = "a\xc3\xa9\xe4\xb8\xad\xa7" "1";
	size_t at = 0;
	std::vector<uint32_t> codes;
	while (at < s.size()) {
		codes.push_back(hud::nextCode(s, at));
	}
	CHECK((codes == std::vector<uint32_t> {'a', 0xe9, 0x4e2d, 0xa7, '1'}));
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
	console.run("ClientArchives.con", {}, out);
	std::vector<uint8_t> csv;
	CHECK(files.readFile("Localization/strings.csv", csv));
	for (const char* language : {"German", "Russian", "Chinese_Simplified", "Polish"}) {
		io::Localization strings;
		CHECK(strings.load(csv, language));
		hud::setLanguage(language);
		size_t checked = 0, missing = 0;
		for (const char* id : {"HUD_TEXT_MENU_SCORE_PLAYERNAME", "HUD_TEXT_COMMANDER_MINIMAP", "HUD_HUD_KICKVOTE_IN_PROGRESS",
				 "HUD_TEXT_MENU_SQUAD_MANAGE_KICKVOTE", "HUD_TEXT_MENU_SCORE_ROUNDSWON"}) {
			hud::HudManager manager([&files](const std::string& path, std::string& text) {
				std::vector<uint8_t> data;
				if (!files.readFile(path, data)) {
					return false;
				}
				text.assign(data.begin(), data.end());
				return true;
			});
			manager.setLocalizer([&strings](const std::string& key) { return strings.text(key); });
			Console builder;
			hud::registerHudConsoleMethods(builder, manager);
			builder.execute("hudBuilder.createTextNode Global T 0 0 800 20", out);
			builder.execute("hudBuilder.setTextNodeStyle Fonts/hudFontLocalBold_9.dif 0", out);
			builder.execute(std::string("hudBuilder.setTextNodeString ") + id, out);
			const std::string text = strings.text(id);
			const auto quads = manager.frame(0);
			size_t visible = 0;
			for (size_t at2 = 0; at2 < text.size();) {
				const uint32_t c = hud::nextCode(text, at2);
				visible += c != ' ' ? 1 : 0;
				++checked;
			}
			// Both passes draw the test's node (no AffectedByEMPShow logic).
			const size_t drawn = quads.size() / 2;
			missing += visible > drawn ? visible - drawn : 0;
		}
		std::fprintf(stderr, "  %s: %zu characters, %zu without a glyph\n", language, checked, missing);
		CHECK(checked > 20 && missing == 0);
	}
	hud::setLanguage("English");
}

// The capture bar and the capture voice (HudMenus.h captureBar, GameWorld.h captureVoice).
#include "Main/HudMenus.h"

TEST(CaptureBar_ShowsTheClosestPointsFlagWhileTheScriptsHoldThePlayerInside)
{
	using Info = dice::hfe::game::GameWorld::ControlPointInfo;
	Info neutral {1, 0, {0, 0, 0}, 10};
	neutral.flagHeight = 0.4f;
	neutral.flagRate = 0.05f;
	Info owned {2, 1, {100, 0, 0}, 10};
	owned.flagHeight = 0.7f;
	owned.flagRate = -0.05f;
	auto bar = dice::hfe::menu::captureBar({neutral, owned}, {3, 0, 0}, true);
	CHECK(bar.enabled && bar.takenShow && !bar.neutralShow);
	CHECK(std::fabs(bar.value - 0.4f) < 1e-5f);
	bar = dice::hfe::menu::captureBar({neutral, owned}, {101, 0, 0}, true);
	CHECK(bar.enabled && bar.neutralShow && !bar.takenShow);
	CHECK(std::fabs(bar.value - 0.7f) < 1e-5f);
	// Inside the radius horizontally but not set inside by the trigger: no bar
	// (a walker's root above a silo, 5.9 m out on the ground, 6.6 m in 3D).
	CHECK(!dice::hfe::menu::captureBar({neutral, owned}, {3, 0, 0}, false).enabled);
	// The closest point is by 3D distance: 4 m along beats 10 m straight up,
	// which would be closest on the ground.
	Info above {3, 0, {0, 10, 0}, 10};
	above.flagHeight = 0.9f;
	Info along {4, 0, {4, 0, 0}, 10};
	along.flagHeight = 0.2f;
	CHECK(std::fabs(dice::hfe::menu::captureBar({above, along}, {0, 0, 0}, true).value - 0.2f) < 1e-5f);
	owned.capturable = false;
	CHECK(!dice::hfe::menu::captureBar({owned}, {100, 0, 0}, true).enabled);
	CHECK(!dice::hfe::menu::captureBar({neutral}, {1001, 0, 0}, true).enabled);
}

TEST(HudTitan_HealthUsesArmourPercentAndRetailTicketRounding)
{
	game::GameWorld::TitanInfo titan;
	titan.hitPoints = 5'890'000;
	titan.maxHitPoints = 6'000'000;
	CHECK(dice::hfe::menu::titanHudHealth(titan) == 99); // gpm_ti's ceil(100 * hp / max)
	titan.hitPoints = 3'600'000;
	CHECK(dice::hfe::menu::titanHudHealth(titan) == 60); // shield/hull span boundary
	titan.hitPoints = -1;
	CHECK(dice::hfe::menu::titanHudHealth(titan) == 0);
	titan.maxHitPoints = 0;
	CHECK(dice::hfe::menu::titanHudHealth(titan) == 0);
}

TEST(CaptureVoice_IsTeamRelative)
{
	using dice::hfe::game::captureVoice;
	CHECK(captureVoice(0, 1, 1) == "AUTO_RULES_wecapturedacp");
	CHECK(captureVoice(1, 2, 1) == "AUTO_RULES_welostacp");
	CHECK(captureVoice(1, 0, 2).empty());
}

// setNodeLogicShowVariable's value is an int (0x0076e090 names "int",
// 0x0076e1ca reads it with operator>>(int&)): "1.5" is 1.
TEST(Hud_LogicValueIsAnInt)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createPictureNode BottomLeftStatic Left 0 0 10 10",
			 "hudBuilder.setPictureNodeTexture Ingame/a.tga",
			 "hudBuilder.setNodeLogicShowVariable NOT IsSpectator 1.5",
		 }) {
		console.execute(line, out);
	}
	CHECK(!manager.frame(0).empty());
	manager.set("IsSpectator", 1);
	CHECK(manager.frame(0).empty());
}

// setBarNodeBorder and setCompassNodeBorder share one executor
// (0x0076aebf -> 0x007b0780: the active node's slot 0x100), which bars and
// compasses both answer with 0x007e9270 (+0x74..+0x80): either command
// sets the same border on either node. A compass's strip period is its
// width less the right border; a bar fills inside the border.
TEST(Hud_BarAndCompassShareTheBorder)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createCompassNode Global Compass 3 100 10 90 10 1 0",
			 "hudBuilder.setCompassNodeTexture 1 compass.tga",
			 "hudBuilder.setCompassNodeTextureSize 360 10",
			 "hudBuilder.setCompassNodeValueVariable VehicleAngle",
			 "hudBuilder.setBarNodeBorder 0 0 0 60",
			 "hudBuilder.createBarNode Global Health 3 100 500 200 10",
			 "hudBuilder.setBarNodeTexture 1 Ingame/full.tga",
			 "hudBuilder.setBarNodeValueVariable PlayerHealth",
			 "hudBuilder.setCompassNodeBorder 0 0 20 80",
		 }) {
		console.execute(line, out);
	}
	manager.set("VehicleAngle", 90);
	manager.set("PlayerHealth", 1);
	const auto quads = manager.frame(0);
	bool compass = false, bar = false;
	for (const auto& q : quads) {
		if (q.texture.find("compass.tga") != std::string::npos && q.x0 == 100) {
			compass = true;
			CHECK(std::abs(q.u0 - 75 / 360.0f) < 1e-5f); // floor(90 / 360 x (360 - 60))
		}
		if (q.texture.find("full.tga") != std::string::npos) {
			bar = true;
			CHECK(q.x0 == 120 && q.x1 == 220); // 20 off the left, 80 off the right
		}
	}
	CHECK(compass && bar);
}

// A marker kept on the map (the record's +0x30, 0x0077efb0 -> 0x0077e100):
// a teammate past the map's west edge sits 0.02 / zoom of the map in from
// it; one not kept is cut away. A marker kept on the map but off the
// minimap's node is still cut.
TEST(Hud_MapMarkerClamp)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::string out;
	for (const char* line : {
			 "hudBuilder.createMapNode Global Minimap",
			 "hudBuilder.setMaxiPos -122/-271",
			 "hudBuilder.setMaxiSize 512/512",
			 "hudBuilder.setMiniPos 245/-291",
			 "hudBuilder.setMiniSize 146/146",
			 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
		 }) {
		console.execute(line, out);
	}
	manager.setMap("Levels/x/Hud/Minimap/ingameMap.dds", -512, -512, 1024, 1024);
	hud::HudManager::MapMarker kept {"kept.dds", -600, 0, 16};
	kept.clamp = true;
	hud::HudManager::MapMarker loose {"loose.dds", -600, 0, 16};
	hud::HudManager::MapMarker inside {"inside.dds", -510, 300, 16};
	inside.clamp = true;
	manager.setMapMarkers({kept, loose, inside});
	manager.set("MapFullSize", 1);
	std::vector<hud::HudQuad> marks;
	for (const hud::HudQuad& q : manager.frame(0)) {
		if (q.texture.find(".dds") != std::string::npos && q.texture.find("ingameMap") == std::string::npos) {
			marks.push_back(q);
		}
	}
	// The big map at (278, 29), 512 pixels, zoom 1: 0.02 x 512 = 10.24.
	CHECK(marks.size() == 2);
	if (marks.size() == 2) {
		CHECK(marks[0].texture.find("kept.dds") != std::string::npos);
		CHECK(marks[0].x0 == 280 && marks[0].x1 == 296 && marks[0].y0 == 29 + 256 - 8);
		// Inside the map but nearer its edge than the margin: pushed in.
		CHECK(marks[1].texture.find("inside.dds") != std::string::npos && marks[1].x0 == 280);
	}
	// The minimap round the map's centre: the kept marker is on the map's
	// edge, far off the node, and cut.
	manager.set("MapFullSize", 0);
	manager.setMapFocus(0, 0);
	std::vector<hud::HudQuad> quads;
	for (int i = 0; i < 20; ++i) {
		quads = manager.frame(1);
	}
	marks.clear();
	for (const hud::HudQuad& q : quads) {
		if (q.texture.find("kept.dds") != std::string::npos) {
			marks.push_back(q);
		}
	}
	CHECK(marks.empty());
}

// Bf2ButtonNode's mouse move (0x007e9ab0): the pointer entering a button
// runs its event-1 commands once, leaving runs event 2 once; going straight
// from one button to the next runs the leave before the enter.
TEST(Hud_ButtonHoverEnterAndLeave)
{
	Console console;
	hud::HudManager manager(nullptr);
	hud::registerHudConsoleMethods(console, manager);
	std::vector<std::string> ran;
	std::string out;
	for (const char* line : {
			 "hudBuilder.createSplitNode Global Items",
			 "hudBuilder.createButtonNode Items A 100 100 50 50",
			 "hudBuilder.setButtonNodeConCmd \"enter A\" 1",
			 "hudBuilder.setButtonNodeConCmd \"leave A\" 2",
			 "hudBuilder.createButtonNode Items B 150 100 50 50",
			 "hudBuilder.setButtonNodeConCmd \"enter B\" 1",
			 "hudBuilder.setButtonNodeConCmd \"leave B\" 2",
		 }) {
		console.execute(line, out);
	}
	manager.setCommandRunner([&ran](const std::string& command) { ran.push_back(command); });
	manager.setPointer(10, 10);
	manager.frame(0);
	CHECK(ran.empty()); // buttons start outside: no leave at first sight
	manager.setPointer(120, 120);
	manager.frame(0);
	manager.frame(0);
	CHECK(ran == std::vector<std::string> {"enter A"});
	manager.setPointer(170, 120);
	manager.frame(0);
	CHECK(ran == (std::vector<std::string> {"enter A", "leave A", "enter B"}));
	manager.setPointer(10, 10);
	manager.frame(0);
	CHECK(ran.back() == "leave B" && ran.size() == 4);
}

TEST(DeploymentPrompt_RetailSelectionAndConfirmationStates)
{
	using dice::main::deploymentSpawnInfo;
	CHECK(std::string(deploymentSpawnInfo(false, false, 0)) == "HUD_CENTERINFOBOX_selectspawnpoint");
	CHECK(std::string(deploymentSpawnInfo(true, false, 0)) == "HUD_CENTERINFOBOX_presstospawn");
	CHECK(std::string(deploymentSpawnInfo(true, false, 15)) == "HUD_CENTERINFOBOX_presstospawn");
	CHECK(std::string(deploymentSpawnInfo(true, true, 15)) == "HUD_CENTERINFOBOX_timetospawn");
	CHECK(std::string(deploymentSpawnInfo(true, true, 0)) == "HUD_CENTERINFOBOX_instantspawn");
	CHECK(std::string(deploymentSpawnInfo(true, true, 0, false)) == "HUD_CENTERINFOBOX_invalidspawnpoint");
}

// The DONE click is taken on the press; held on while the screen closes over a
// downed soldier it must not become his fresh fire press ("man down" call).
TEST(DeploymentScreen_DoneClickStaysTheMenus)
{
	using dice::main::pressHeldByMenu;
	bool owned = pressHeldByMenu(false, true, true); // pressed on DONE, screen shown
	CHECK(owned);
	owned = pressHeldByMenu(owned, true, false); // screen closed, button still down
	CHECK(owned);
	owned = pressHeldByMenu(owned, false, false); // released
	CHECK(!owned);
	CHECK(!pressHeldByMenu(owned, true, false)); // a fresh press on the closed screen is the soldier's
}
