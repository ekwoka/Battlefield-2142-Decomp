// The HUD's message lists and text boxes (BF2142.exe's HUD manager,
// 0x009a6b50, and its message list class 0x007b6d80 / vtable 0x009b63d8):
//
// - ChatList (list data 3, HudElementsChat.con): chat lines, kill messages
//   and game information. A line is "§1" + text + "§0" (0x009b5ad4,
//   0x009b6358); chat reads "<channel prefix><name>: <text>" (0x007b4cd0,
//   "%s: " at 0x009b63d0; the prefixes HUD_TEXT_CHAT_TEAM / _SQUAD /
//   _COMMANDER and HUD_CHAT_DEADPREFIX), coloured by who said it (the
//   table at +0x178 picked by 0x007b4100): the commander (0.969, 0.827,
//   0.255), the own squad (0.4, 1, 0), the own team (0.012, 0.722, 0.949),
//   the enemy (1, 0.392, 0.392), nobody's (0.765, 0.729, 0.663). Lines
//   belong to nine categories (chat, kills and game info, ...) that each
//   keep 5 s from their latest line (+0x154..+0x174): when that runs out
//   the category's oldest line goes (0x007b4a40 → 0x007b4800).
// - Kill messages (0x00759bf0 → ChatList slot 0x28): HUD_HUD_KILLEDBY_KILLS
//   / _KILLED / _TEAMKILLS / _MYSELF with #PLAYERNAME1#, #WEAPON# (the
//   weapon's weaponHud.hudName, or the vehicle's vehicleHud.hudName) and
//   #PLAYERNAME2#, category 1; the victim's own "you were killed by" is
//   HUD_CHAT_YOUWEREKILLEDBY as a personal line (0x0075a268).
// - PersonalList (list data 13): personal notices (the chat spam block,
//   HUD_HUD_MENU_CHAT_SPAM_MESSAGE), 5 s each.
// - The say boxes (HudManager.enableSay{All,Team,Squad}ChatBox
//   0x007d93e0..0x007d95b0, opened by c_GISayAll / c_GISayTeam /
//   c_GISaySquad, 0x00755020): SayAllShow / SayTeamShow / SaySquadShow and
//   the edit box of data 1 (at most 150 characters); the same key again
//   closes it (0x007da200). Keys go through 0x007da320: printable
//   characters are added, Backspace takes one off, Enter sends
//   (0x007d9640..0x007d9e20) and closes. The squad's needs a squad.
// - The squad name box (SquadMenu.setSquadNameSelect, 0x007a5300 →
//   0x007d6420): edit data 2, at most 8 characters, sent with createSquad.
// - VoipSquadList (list data 11, 0x007be060): the team's commander, then
//   the squad's members (the squad leaders for the commander), those
//   talking: an icon (kit_Commander.tga in (0.4, 0.6, 1), or
//   mini_Squad_<n>_small.tga in the squad colour) at x 15 and the name at
//   x 30 (0x007bdd20); VoiceOverTalkIconShow while we send.
// - MapList (list data 12, LevelsList 0x00796ae0): a row per map of the
//   server's list (0x00796690): the vote button (kickbutton_up.tga, or
//   _down.tga while a vote runs), vote_square.tga on the map voted for,
//   the name with '_' as spaces. A click on the first two columns votes
//   for the row's map (0x00796a60 → 0x00573df0: a map vote, kind 1).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dice::hfe::hud {
class HudManager;
}
namespace dice::hfe::world {
class ObjectTemplate;
}

namespace dice::hfe::menu {

class HudChat {
public:
	explicit HudChat(hud::HudManager& hud);
	void setLocalizer(std::function<std::string(const std::string&)> localize) { m_localize = std::move(localize); }

	// Who said a line, for its colour.
	enum class Speaker { Commander, Squad, Team, Enemy, Neutral };
	static std::array<float, 4> colorOf(Speaker speaker);
	// The chat channels as the say boxes send them (net::ChatChannel).
	// kPlayer: the whisper box (HudManager.enableSayPlayerChatBox, slot
	// 0xd8 → 0x007d95b0: SayPlayerShow, flag +0x3b), sent by 0x007d9e20 as
	// HUD_TEXT_CHAT_WHIPSER + the text to the HUD manager's player +0x48.
	enum Box { kNone = 0, kAll = 1, kTeam = 2, kSquad = 3, kPlayer = 4 };

	void addChat(const std::string& name, const std::string& text, int channel, Speaker speaker, bool dead = false);
	// A kill: HUD_HUD_KILLEDBY_* by who killed whom with what (the weapon's
	// text id or name), coloured as the killer.
	void addKill(const std::string& killer, const std::string& victim, const std::string& weapon, bool teamKill,
		Speaker color);
	// Unresolved-killer kEvKilledBy (0x0075a6ba..0x0075a8d3): only raw killer
	// ids 0xfd (kills) and 0xfe (teamkills) emit a line (" " +
	// HUD_TEXT_COMMANDER_ARTILLERY); all other values (including 0) emit none.
	bool addUnresolvedKill(uint8_t rawAttacker, const std::string& victim);
	// The kill line's weapon from the KilledBy templates (0x0075a2b8..0x0075a3c6):
	// a soldier, ladder or parachute "vehicle" names the weapon's
	// weaponHud.hudName; another vehicle its vehicleHud.hudName, even empty
	// (a Titan's gun hubs), and the weapon only without a VehicleHud.
	// `namedGuns` (enhanced.killWeaponNames) names the weapon for an empty one.
	static std::string killWeapon(const world::ObjectTemplate* vehicle, const world::ObjectTemplate* weapon, bool namedGuns);
	void addInfo(const std::string& text, int category = 1);
	void addPersonal(const std::string& text);
	// A question's line (HUD slot 0x174: category 8, 0x007b6170) and their
	// removal (slot 0x180 with 8, 0x007c75b0) when it is answered.
	void addQuestion(const std::string& text);
	void clearQuestions();
	// The local player's death: "You were killed by" as a personal line (empty: nothing).
	void setKilledBy(const std::string& killer);
	// The local player's kill of an enemy: HUD_CHAT_YOUGOTAKILLSCORE (0x0075a07a)
	// to the PersonalList (slot 0x170), the centred message area.
	void addKillScore(const std::string& victim);

	// The say boxes.
	void open(Box box);
	void close();
	Box typing() const { return m_box; }
	void type(const std::string& text); // typed text (UTF-8; printable ASCII is kept)
	void key(int code);                 // 8 Backspace, 13 Enter, 27 Esc
	// A line to send: the box (kAll, kTeam, kSquad) and the text.
	std::function<void(Box box, const std::string& text)> onSay;

	// Each frame: the lists' timeouts and the variables.
	void update(float seconds);
	const std::vector<std::string>& chatRows() const { return m_rows; }
	const std::vector<std::string>& personalRows() const { return m_personalRows; } // the PersonalList's (13)

private:
	struct Line {
		std::string text;
		std::array<float, 4> color;
		int category;
		bool personal;
	};
	std::string text(const std::string& key) const { return m_localize ? m_localize(key) : key; }
	void push(Line line);

	hud::HudManager& m_hud;
	std::function<std::string(const std::string&)> m_localize;
	std::deque<Line> m_lines;
	std::array<float, 9> m_left {}; // each category's time left
	std::vector<std::string> m_rows, m_personalRows;
	Box m_box = kNone;
	std::string m_typed;
};

// The squad name box (edit data 2).
class SquadNameBox {
public:
	explicit SquadNameBox(hud::HudManager& hud) : m_hud(hud) {}
	void select();          // SquadMenu.setSquadNameSelect
	bool typing() const { return m_typing; }
	void type(const std::string& text);
	void key(int code);
	std::string take();     // the name typed (createSquad), the box emptied
private:
	hud::HudManager& m_hud;
	bool m_typing = false;
	std::string m_name;
};

// The scoreboard's map vote list (LevelsList).
class MapVoteList {
public:
	explicit MapVoteList(hud::HudManager& hud);
	void setMaps(std::vector<std::string> maps) { m_maps = std::move(maps); }
	void setShow(bool show);              // levelsList.setVoteMapShow
	void click(int row, int column);      // levelsList.singleClick
	std::function<void(int map)> onVote;  // the map list index voted for
	int voted() const { return m_voted; }
	void update();

private:
	hud::HudManager& m_hud;
	std::vector<std::string> m_maps;
	bool m_shown = false;
	int m_voted = -1;
};

// The client's view of the server's votes and its HUD lines (BF2142.exe's
// client vote object: the Vote event's handler 0x005740e0, its tick
// 0x00573ae0, the lines 0x005725e0, the start checks 0x00573cb0 /
// 0x00573df0 / 0x00573f20). The event's phase (game::Votes::Phase) picks
// the line (0x005725e0's case):
//   - 0 start: the vote's kind (+4), target (+8, a player's name +0xc), the
//     starter (+0x28, name +0x2c), its time (+0x54), the yes votes it needs
//     (+0x50); the starter waits 300 s before another (+0x58); line 7;
//   - 1 failed: 10 (PLAYER_STAYS / COMMANDER_STAYS / MAP_STAYS);
//   - 2 cancelled: 0xd for a mutiny (COMMANDER_NOT_IN_GAME), else 0xc
//     (PLAYER_NOT_IN_GAME);
//   - 3 passed: 9 (PLAYER_KICKED / COMMANDER_KICKED / MAP_CHANGE);
//   - 4 a vote cast: the voter's state (player slot 0x30c: 2 yes, 3 no);
//     the local player's own is 0xb (VOTE_YES / VOTE_NO);
//   - 5 a target not in the game: 3 (PLAYER_NOT_IN), 6 another vote
//     running: 1 (IN_PROGRESS), 7 too few players: 6
//     (UNABLE_TO_START_VOTE), to the starter only.
// While a vote runs, the start line comes again every 5 s until the local
// player has voted (+1, +0x4c) and the count (line 8, *_STAT) every 30 s
// (+0x48). Before sending a start the client refuses a vote against itself
// (2, CANNOT_KICK_SELF), the host (4, CANNOT_KICK_HOST) and a start inside
// its 300 s wait (0, UNABLE_TO_ISSUE with #MINUTES#). The start lines go
// to the HUD's slot 0x174, the others to 0x170 (both the PersonalList,
// +0xf0, 0x007c7490 / 0x007c7520). #MINUTES# is ceil (0x00448120) of the
// minutes left; #YESVOTES# counts the players whose vote state is 1 (the
// starter) or 2 (yes) (0x005724b0); #NEEDED# is the start's +0x50; a
// map's name has '_' as ' '.
class VoteMessages {
public:
	struct Event {
		int kind = 0, phase = 0, target = 0, voter = -1, choice = 0;
		int needed = 0;
		float seconds = 0;
	};
	std::function<std::string(const std::string&)> localize;
	std::function<std::string(int player)> playerName; // "" for none
	std::function<std::string(int map)> mapName;       // the map list's name
	std::function<void(const std::string& line)> onLine;
	// A start seen by a voter (0x005725e0 line 7, neither the starter nor
	// a kick's or mutiny's target): instead of the line, the HUD's
	// question of kind 6 (0x0079e440 with the vote's kind, shown: its text
	// the *_START_REMOTE line, 0x0079c720 case 6) and the vote counted as
	// not yet cast (+1); the starter's and the target's start takes any
	// such question away (0x0079e290) and shows the *_START_LOCAL line.
	std::function<void(int kind, const std::string& line)> onVoteQuestion;
	std::function<void()> onVoteQuestionGone;
	int localPlayer = -1;

	void handle(const Event& event);
	void tick(float seconds);
	// The client's checks before it sends a start (true: send it).
	bool mayStart(int kind, int target, bool targetIsHost);
	// The scoreboard's kick box (0x007bc590 types 10 / 11 -> 0x00573f20):
	// nothing while a vote runs (+4), else mayStart's checks for a kick.
	bool mayStartKick(int target, bool targetIsHost) { return !running() && mayStart(2, target, targetIsHost); }
	bool running() const { return m_kind != 0; }
	// The question's answer (0x0079d6e0 case 6): with the question's vote
	// kind and no vote of the local player's yet (player slot 0x310), the
	// cast (0x00572390): not by a kick's or mutiny's target, the choice 0
	// for yes and 1 for no, the vote's kind and target to send (a client's
	// Vote event, phase 4; a host's to its own votes); the vote then
	// counts as cast (+1). False: nothing to send.
	struct Cast {
		int kind = 0, target = 0, choice = 0;
	};
	bool castVote(int questionKind, bool yes, Cast& out);
	// The bar on applying for command after a mutiny (player +0x128 /
	// +0x130, slots 0x13c..0x148). A mutiny vote's end, passed (phase 3)
	// or cancelled (2), sets its target's minutes to 5 (0x005740e0); the
	// local player's commander flag going off stamps the time
	// (setCommander false, 0x00591950), going on clears the minutes.
	// Commander.commanderApply (0x007d7050) refuses while 5 less the
	// minutes since is above 0, saying
	// HUD_HUD_COMMANDER_CANNOT_APPLY_FOR_MINUTE(S) with ceil of it.
	void setCommanding(bool commanding);
	bool mayApplyForCommander();

private:
	enum Line { kUnable = 0, kInProgress = 1, kSelf = 2, kNotIn = 3, kHost = 4, kTooFew = 6, kStart = 7, kStat = 8,
		kPassed = 9, kFailed = 10, kVoted = 11, kLeft = 12, kResigned = 13 };
	void line(int which, int choice = 0);
	std::string text(const std::string& key) const { return localize ? localize(key) : key; }
	std::string targetLabel() const;
	void clear();
	int yesVotes() const;

	int m_kind = 0, m_target = 0, m_starter = -1, m_needed = 0;
	std::string m_targetName, m_starterName;
	float m_left = 0, m_wait = 0, m_statTimer = 0, m_startTimer = 0;
	bool m_voted = false;
	std::map<int, int> m_states; // player -> 1 starter, 2 yes, 3 no
	double m_clock = 0;          // the game's seconds (DAT_00a7d060 slot 0x14), from tick
	double m_lostCommandAt = 0;  // the local player's +0x128
	double m_barredMinutes = 0;  // and +0x130
	bool m_commanding = false;
};

// The VOIP list and icon (VoipSquadList, VoiceOverTalkIconShow).
struct VoipSpeaker {
	std::string name;
	bool commander = false;
	int squad = 0;
};
void updateVoipList(hud::HudManager& hud, const std::vector<VoipSpeaker>& talking, bool sending, bool commander);

// The HUD's questions (the HUD manager's +0x90, constructor ending at
// 0x0079d0..: seven kinds, one question each, its seconds at +0x70 + 8 x
// kind: 20, 20, 30, 20, 20, 15 and none): 0 a player asks to join the
// leader's squad (HUD_HUD_SQUAD_HAS_ASKED_TO_JOIN), 1 an invite to a squad
// (message 2/0x10 with the squad: HUD_HUD_SQUAD_INVITED_TO, #SQUADNAME#),
// 2 the commander's order to the leader, 3 the offer of command (message
// 2/0x23: HUD_HUD_COMMANDER_ACCEPTED, #TEAMNAME#), 4 the offer of a
// bot-led squad's leadership (2/0x24 to a player who joined it,
// HUD_HUD_SQUADLEADER_ACCEPTED; only a yes acts, 0x0079d6e0), 5 a team kill's forgive or punish, 6 a vote.
// - ask (0x0079e440): the kind's question replaced by the new one, its
//   time started; the front shown.
// - The front (0x0079d1b0): the question with the least time left. Shown
//   (0x0079c720) as personal lines (HUD slot 0x174): its text, then
//   HUD_HUD_SQUAD_RECIEVED_ACCEPT_REJECT ("Press '#GIYes#' to Accept or
//   '#GINo#' to Reject"; HUD_HUD_YESNO for a team kill).
// - answer (0x0079e320: Radio.answer <bool>, 0x00775d90 / 0x00775e63, and
//   the HUD's input 0x00754290 with c_GIYes / c_GINo): the front answered
//   (0x0079d6e0), the next shown.
// - tick (0x0079e170): a question whose time runs out is answered no (a
//   team kill forgiven), quietly, with its timed-out line (0x0079e050:
//   HUD_TEXT_MENU_INVITE_REQUEST_TIMED_OUT, _INVITE_PROPOSAL_, _COMMANDER_ORDER_,
//   _COMMANDER_APPLICATION_TIMED_OUT).
class HudQuestions {
public:
	enum Kind { JoinRequest = 0, Invite = 1, CommanderOrder = 2, CommanderOffer = 3, SquadLeader = 4, TeamKill = 5, Vote = 6 };
	struct Question {
		Kind kind = Invite;
		int value = 0; // the squad, the player...
		std::string text; // its line (localised, filled)
		float left = 0;   // seconds (-1 none)
	};
	std::function<std::string(const std::string&)> localize;
	std::function<void(const std::string&)> onLine; // a personal line (a timed-out one)
	// The front's lines (HUD slot 0x174) and their removal (slot 0x180 with
	// 8), first in each answer (0x0079d6e0) and each showing (0x0079c720).
	std::function<void(const std::string&)> onQuestion;
	std::function<void()> onClear;
	// The answer (0x0079d6e0's per kind), `quiet` for a timed-out one.
	std::function<void(const Question&, bool yes, bool quiet)> onAnswer;

	void ask(Kind kind, int value, const std::string& text);
	// 0x0079e290 with -1: the kind's questions taken away, unanswered.
	void forget(Kind kind);
	// 0x0079e390: the kind's questions answered (0x0079d6e0) and taken
	// away, the next one shown after with `showNext` (0x0079d4e0's flag).
	void answerAll(Kind kind, bool yes, bool quiet, bool showNext);
	// The local player made commander (2/0x21, 0x00756e07): the commander
	// orders, squad join requests and squad invites answered no, quietly,
	// then the squad leader questions (shown next); an offer of command
	// (kind 3) stays.
	void becameCommander();
	// The local player left his squad (2/0x15 for him, 0x00757f01..27): the
	// commander orders, squad invites and then join requests answered no,
	// quietly, the next question shown after the last. Leadership offers
	// (kind 4) stay.
	void leftSquad();
	void answer(bool yes);
	void tick(float seconds);
	const Question* front() const;
	// 0x0079d170: whether the kind has a question.
	bool has(Kind kind) const { return m_questions[static_cast<size_t>(kind)].has_value(); }
	static float seconds(Kind kind);

private:
	void show() const;
	std::array<std::optional<Question>, 7> m_questions {};
};

// The squad leader's question for the commander's order (kind 2), asked
// on 2/0x1a (0x00756b60: only for a squad leader; 0x0079e440 with kind 2,
// value 1, shown). 0x004c5530 sends it with every order it writes, an
// identical re-issue included, and a new one replaces the question. The
// answer is checked against the order it was asked for: a cancelled or
// replaced order, or another squad, takes none.
class CommanderOrderPrompt {
public:
	// A 2/0x1a received (a joined game; a local round has no messages).
	void notice() { m_notice = true; }
	// Each frame with the local player's squad store-1 order (`serial` 0:
	// none). True: ask now. A joined game asks on a notice once the order
	// is there (state and notice arrive separately); a local round asks
	// when the order is issued again while we lead the squad.
	bool poll(bool joined, bool leader, int team, int squad, uint32_t serial);
	bool current(int team, int squad, uint32_t serial) const
	{
		return m_asked && m_askedTeam == team && m_askedSquad == squad && m_askedSerial == serial;
	}
	void clear() { m_asked = false; }
	// +0x261 of the HUD: the c_GIAutoAccept latch (0x00754290), set while a
	// question is up; the next orders are taken without one.
	bool autoAccept = false;

private:
	bool m_notice = false, m_leader = false, m_asked = false;
	int m_team = 0, m_squad = 0, m_askedTeam = 0, m_askedSquad = 0;
	uint32_t m_serial = 0, m_askedSerial = 0;
};

// Commander HUD notifications: the immediate application acknowledgement
// (0x007d7050), position filled (2/0x22), assignment (2/0x21) and
// resignation (2/0x25). Shared by local and joined games.
class CommanderMessages {
public:
	std::function<std::string(const std::string&)> localize;
	std::function<std::string(int)> teamName;
	std::function<void(const std::string&)> onLine;
	std::function<void(const std::string&)> onVoice;
	std::function<void()> onAssigned, onLost, onPositionFilled;
	void applied(int team) const;
	// Assignment/resignation payloads name a player; the caller resolves
	// whether that player is local and belongs to the local team.
	void handle(int id, int team, bool local, bool sameTeam) const;
private:
	void line(const char* key, int team) const;
};

} // namespace dice::hfe::menu
