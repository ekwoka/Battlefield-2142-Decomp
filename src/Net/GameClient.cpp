#include "GameClient.h"

#include "ContentCheck.h"

#include "GameEvents.h"
#include "PlayerAuth.h"

#include <algorithm>
#include <cstdio>
#include <random>

namespace dice::hfe::net {

GameClient::GameClient()
{
	m_connection.onAcknowledge = [this](uint32_t acknowledged, uint32_t mask) { m_events.acknowledge(acknowledged, mask); };
}

bool GameClient::connect(const std::string& host, uint16_t port, const GameClientOptions& options)
{
	m_options = options;
	m_world.clear();
	m_events.clear();
	m_nameSent = false;
	m_playerInfoSent = false;
	m_moves.clear();
	m_moveIndex = 0;
	m_look[0] = m_look[1] = 0;
	m_kitSent = -1000;
	m_levelsAnswered = 0;
	m_levelsLoaded = 0;
	m_replay = false;
	resetJoin();
	ConnectRequest request;
	request.password = options.password;
	if (!m_connection.start(host, port, request)) {
		m_state = State::Failed;
		return false;
	}
	m_state = State::Connecting;
	reach(JoinStage::ConnectSent, host + ":" + std::to_string(port));
	return true;
}

const char* GameClient::joinStageName(JoinStage stage)
{
	switch (stage) {
	case JoinStage::ConnectSent: return "connect sent";
	case JoinStage::Accepted: return "accepted";
	case JoinStage::FirstData: return "the server's first data";
	case JoinStage::Challenge: return "CD-key challenge received";
	case JoinStage::ChallengeAnswered: return "challenge response queued";
	case JoinStage::Settings: return "server settings (data block 0)";
	case JoinStage::PlayerInfoSent: return "player info queued (data block 1)";
	case JoinStage::Level: return "level (data block 2)";
	case JoinStage::OurPlayer: return "our player made (CreatePlayer)";
	}
	return "?";
}

std::string GameClient::waitingFor() const
{
	// CreatePlayer comes before the level block, so past our player info
	// the level is still what a stalled join waits for until it comes.
	if (m_joinStage >= JoinStage::PlayerInfoSent && m_state == State::Connected && !m_world.hasLevel()) {
		return m_joinStage == JoinStage::OurPlayer ? "the level (data block 2), after our player" : "the level (data block 2)";
	}
	switch (m_joinStage) {
	case JoinStage::ConnectSent: return "the server's accept (type 2)";
	case JoinStage::Accepted: return "the server's first data packet: its CD-key challenge (event 1)";
	case JoinStage::FirstData: return "the CD-key challenge (event 1)";
	case JoinStage::Challenge: return "our challenge response to go out";
	case JoinStage::ChallengeAnswered: return "the server's settings (data block 0), after its CD-key check";
	case JoinStage::Settings: return "our player info to go out (data block 1)";
	case JoinStage::PlayerInfoSent: return "the level (data block 2)";
	case JoinStage::Level: return "our player (CreatePlayer)";
	case JoinStage::OurPlayer: return "nothing: joined";
	}
	return "?";
}

std::string GameClient::joinFailure(bool silent) const
{
	if (m_state != State::Connected || m_world.hasLevel()) {
		return {};
	}
	char text[384];
	std::snprintf(text, sizeof text, "%s from the server after the accept in %.1f s%s; stopped at \"%s\", waiting for %s",
		m_packetsReceived == 0 ? "no data" : "no level", joinElapsed() / 1000.0,
		silent ? " (nothing at all for 10 s: the connection timed out)" : "", joinStageName(m_joinStage),
		waitingFor().c_str());
	return text;
}

uint32_t GameClient::joinElapsed() const
{
	return static_cast<uint32_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_joinStart).count());
}

void GameClient::resetJoin()
{
	m_joinStage = JoinStage::ConnectSent;
	m_stagesReached = 0;
	m_joinStart = std::chrono::steady_clock::now();
	m_lastData = m_joinStart;
	m_lastDataSequence = 0;
}

void GameClient::reach(JoinStage stage, const std::string& detail)
{
	const uint32_t bit = 1u << static_cast<unsigned>(stage);
	if (m_stagesReached & bit) {
		return;
	}
	m_stagesReached |= bit;
	if (stage > m_joinStage) {
		m_joinStage = stage;
	}
	if (onJoinStage) {
		onJoinStage(stage, joinElapsed(), detail);
	}
}

GameClient::~GameClient()
{
	disconnect();
}

void GameClient::disconnect()
{
	if (m_state == State::Connected || m_state == State::Connecting) {
		// 0x004b3890: the game client leaving sends reason 0xd (three times,
		// 0x0068e520). Not 0: a retail server hands a disconnect's reason
		// to its game as the connection's event code (0x00689a50 ->
		// 0x006896c0), and code 0 is "data arrived", with no data behind it
		// (0x006a9d80 then leaves the packet's pointer and length unset).
		m_connection.disconnect(kLeaveReason);
		m_state = State::Disconnected;
	}
}

void GameClient::playCapture(std::vector<CaptureRecord> records, bool paced, const GameClientOptions& options)
{
	m_options = options;
	m_world.clear();
	m_events.clear();
	m_nameSent = false;
	m_playerInfoSent = false;
	m_moves.clear();
	m_moveIndex = 0;
	m_look[0] = m_look[1] = 0;
	m_kitSent = -1000;
	m_replayMoveNext = 0;
	m_replayHeldSince.reset();
	m_levelsAnswered = 0;
	m_levelsLoaded = 0;
	m_replayRecords = std::move(records);
	m_replayNext = 0;
	m_replayPaced = paced;
	m_replay = true;
	m_replayStart = std::chrono::steady_clock::now();
	m_connection.beginReplay();
	m_state = State::Connecting;
	resetJoin();
	reach(JoinStage::ConnectSent, "replay");
}

void GameClient::setDiagnostics(NetDiagnostics* diagnostics)
{
	m_diagnostics = diagnostics;
	if (!diagnostics) {
		m_connection.onDatagram = nullptr;
		m_world.onProblem = nullptr;
		return;
	}
	m_connection.onDatagram = [diagnostics](bool outgoing, const std::vector<uint8_t>& datagram) {
		diagnostics->datagram(outgoing, datagram);
	};
	m_world.onProblem = [diagnostics](const std::string& category, const std::string& text) {
		diagnostics->problem(category, text);
	};
}

void GameClient::playDemo(std::function<int(std::vector<uint8_t>& payload)> next)
{
	m_demo = std::move(next);
	m_state = m_demo ? State::Connected : State::Idle;
}

bool GameClient::update()
{
	if (m_demo) {
		// A demo (0x004b52e0 with no socket: 0x00517290 -> 0x00516c80): the
		// recorded payloads as they come due, nothing sent back.
		std::vector<uint8_t> payload;
		for (int got; (got = m_demo(payload)) != 0;) {
			if (got < 0) {
				m_state = State::Disconnected;
				m_demo = {};
				return false;
			}
			handlePayload(payload, kDemoGhostStateLengthBits); // a kind-2 connection's (0x004b4a80)
			payload.clear();
		}
		return true;
	}
	m_connection.endKeepAlive(); // the game is back: the connection is ours again
	const auto onData = [this](const ConnectedPacket& packet) { onPacket(packet); };
	if (m_replay) {
		// The captured datagrams the server sent, as they come due.
		const uint32_t first = m_replayRecords.empty() ? 0 : m_replayRecords.front().milliseconds;
		const auto elapsed = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - m_replayStart).count());
		bool handed = false;
		// The recorded client's LoadComplete waits for ours: the server's
		// data after it answered that client's loaded level, and a slower
		// load here would otherwise get it all at once. The clock stops
		// meanwhile.
		const auto now = std::chrono::steady_clock::now();
		const bool loading = answerLoadAfterLevel && m_levelsLoaded < m_world.levelsReceived();
		if (m_replayHeldSince && !loading) {
			m_replayStart += now - *m_replayHeldSince;
			m_replayHeldSince.reset();
		}
		while (m_replayNext < m_replayRecords.size() && !m_replayHeldSince) {
			const CaptureRecord& r = m_replayRecords[m_replayNext];
			if (!r.outgoing && (m_replayPaced ? r.milliseconds - first > elapsed : handed)) {
				break;
			}
			if (r.outgoing && loading && carriesLoadComplete(r.datagram)) {
				m_replayHeldSince = now;
				break;
			}
			++m_replayNext;
			if (!r.outgoing) {
				handed = true;
				m_connection.inject(r.datagram, onData);
			} else {
				replayMoves(r.datagram);
			}
		}
		// Paced, the session lasts as long as it was recorded (a server gone
		// silent stays silent until the recording's end).
		if (m_replayNext >= m_replayRecords.size() && !holdCaptureEnd
			&& (!m_replayPaced || m_replayRecords.empty() || elapsed >= m_replayRecords.back().milliseconds - first)) {
			m_replay = false;
			// A recording that ends with the server's refusal ends refused.
			m_state = m_state == State::Connecting && m_connection.result().outcome == ConnectResult::Outcome::Refused
				? State::Refused
				: State::Disconnected;
			return false;
		}
	}
	if (m_state == State::Connecting) {
		if (!m_connection.poll(onData)) {
			m_state = m_connection.result().outcome == ConnectResult::Outcome::Refused ? State::Refused : State::Failed;
			return false;
		}
		if (!m_connection.connected()) {
			return true;
		}
		m_state = State::Connected;
		m_lastTick = m_lastPing = std::chrono::steady_clock::now();
		reach(JoinStage::Accepted, "connection " + std::to_string(m_connection.result().connection) + ", server clock "
			+ std::to_string(m_connection.result().serverClock) + ", connect request " + std::to_string(m_connection.attempts())
			+ " of 3");
		// 0x004b4d10 runs 0x004b48a0 as soon as the connection is made: the
		// connection type goes first, before the challenge comes.
		m_events.queue(makeConnectionType(m_options.connectionType));
	}
	if (m_state != State::Connected) {
		return false;
	}
	if (!m_connection.poll(onData)) {
		m_state = State::Disconnected;
		return false;
	}
	const auto now = std::chrono::steady_clock::now();
	const auto tick = std::chrono::microseconds(1000000 / clientSendRate(m_options.connectionType));
	// 0x004b3df0: a packet when the 1 / rate timer runs out, and after each
	// simulated tick. Driven by the game's ticks (simulatedTick), the
	// timer's packets carry no new move (the last three again), so a move is
	// exactly one tick of the client's, as the server steps it; and they go
	// only every 200 ms without ticks (loading, a menu): the exe's extra
	// packets between ticks carry nothing new, and our host steps moves
	// more evenly without them.
	if (now - m_lastTick >= (sendOnTicks ? std::chrono::microseconds(200000) : tick)) {
		m_lastTick = now;
		sendTick(!sendOnTicks);
	}
	// 0x0068f280: once connected a ping (type 7, 0x0068dc40 -> 0x006a9bb0)
	// every 200 ms (+0xc) until 32 pongs have come back within a second
	// (0x0068ef80 sets +0x11), then every 3000 ms; the pongs give the round
	// trip.
	const auto pingEvery = std::chrono::milliseconds(m_connection.fastPongs() < 32 ? 200 : 3000);
	if (now - m_lastPing >= pingEvery) {
		m_lastPing = now;
		m_connection.ping();
	}
	return true;
}

void GameClient::simulatedTick()
{
	// 0x004b3df0: a client sends after each simulated tick (connection
	// types other than 0), so each move is one of its ticks.
	if (m_state != State::Connected || !sendOnTicks || m_demo) {
		return;
	}
	m_lastTick = std::chrono::steady_clock::now();
	sendTick(true);
}

void GameClient::onPacket(const ConnectedPacket& packet)
{
	++m_packetsReceived;
	m_lastData = std::chrono::steady_clock::now();
	m_lastDataSequence = packet.sequence;
	reach(JoinStage::FirstData, "sequence " + std::to_string(packet.sequence));
	if (packet.payload.size() < 2) {
		return;
	}
	// The payload follows its 16-bit length (0x006a9cd0 queues it).
	const size_t length = static_cast<size_t>(packet.payload[0]) | static_cast<size_t>(packet.payload[1]) << 8;
	std::vector<uint8_t> payload(packet.payload.begin() + 2, packet.payload.end());
	if (length < payload.size()) {
		payload.resize(length);
	}
	handlePayload(payload);
}

void GameClient::handlePayload(const std::vector<uint8_t>& payload, unsigned lengthBits)
{
	GamePayload decoded;
	readGamePayload(payload, decoded, lengthBits);
	if (onPayload) {
		onPayload(decoded);
	}
	if (!decoded.complete) {
		++m_undecoded;
		m_lastUndecoded = payload;
	}
	if (decoded.hasEvents) {
		handleEvents(decoded.events);
	}
	if (decoded.complete) {
		m_world.apply(decoded.ghosts);
	}
}

void GameClient::handleEvents(const ReliableEventBlock& block)
{
	m_events.receive(block, [this](const GameEvent& event) { deliver(event); });
}

void GameClient::deliver(const GameEvent& event)
{
	++m_eventsReceived;
	if (onEvent) {
		onEvent(event);
	}
	if (event.type == kEvChallenge) {
		// 0x004b2790: GameSpy's CD-key answer, the build and the profile
		// (the connection type went when the connection was made).
		static std::mt19937 random {std::random_device {}()};
		const std::string challenge = event.text(0).substr(0, event.text(0).find('\0'));
		reach(JoinStage::Challenge, "\"" + challenge + "\"");
		const std::string response = cdKeyResponse(m_options.cdKey, challenge, static_cast<uint32_t>(random()));
		m_events.queue(makeChallengeResponse(response, static_cast<uint32_t>(random()), kBuild, m_options.profileId));
		reach(JoinStage::ChallengeAnswered,
			"profile " + (m_options.profileId == 0xffffffff ? std::string("-1 (no login)") : std::to_string(m_options.profileId)));
		return;
	}
	m_world.apply(event);
	if (m_world.dataBlocks().count(0)) {
		reach(JoinStage::Settings);
	}
	if (m_world.levelsReceived() > 0) {
		reach(JoinStage::Level, m_world.level().path() + " " + m_world.level().gameMode);
	}
	if (m_world.localPlayer() >= 0) {
		reach(JoinStage::OurPlayer, "player " + std::to_string(m_world.localPlayer()));
	}
	sendPlayerInfo();
	if (!m_nameSent && !m_options.playerName.empty() && m_world.localPlayer() >= 0) {
		m_nameSent = true;
		GameEvent name;
		name.type = kEvChangePlayerName;
		name.values = {static_cast<uint32_t>(m_world.localPlayer()) & 0xff};
		name.bytes = {m_options.playerName.substr(0, 31)};
		m_events.queue(name);
	}
	if (autoAnswer) {
		answer(event);
	}
}

void GameClient::sendPlayerInfo()
{
	// 0x004b5eb0 case 0: the first settings block (written with argument
	// 1, settings +0x30) is answered with the player info, data block 1
	// (0x00585290 / 0x00585270 give its bytes to the data channel).
	if (m_playerInfoSent || m_demo || !m_world.dataBlocks().count(0)) {
		return;
	}
	const RemoteWorld::ServerSettings settings = m_world.settings();
	if (!settings.initial) {
		return;
	}
	m_playerInfoSent = true;
	PlayerInfoBlock info;
	info.name = m_options.playerName.empty() ? "Player" : m_options.playerName; // GSPlayerNameNoClanTag, "player" by default
	info.nameChecksum = m_options.nameChecksum;
	info.profileId = static_cast<int32_t>(m_options.profileId == 0xffffffff ? 0 : m_options.profileId);
	info.clanTag = m_options.clanTag;
	info.auth = urlSafeTicket(m_options.auth);
	info.voice = settings.voipEnabled; // settings +0x31
	const std::string data = encodePlayerInfo(info);
	m_events.queue(makeDataBlockStart(kPlayerInfoBlock, static_cast<uint32_t>(data.size())));
	for (size_t at = 0; at < data.size(); at += 63) {
		m_events.queue(makeDataBlockChunk(data.substr(at, 63)));
	}
	reach(JoinStage::PlayerInfoSent, "\"" + info.name + "\"" + (info.auth.empty() ? ", no login ticket" : ", with a login ticket"));
}

void GameClient::levelLoaded()
{
	m_connection.endKeepAlive();
	m_levelsLoaded = m_world.levelsReceived();
	if (autoAnswer) {
		answerLevels();
	}
}

void GameClient::answer(const GameEvent& event)
{
	answerLevels();
	answerMessage(event);
}

void GameClient::answerLevels()
{
	// 0x004b5eb0 case 2: the level loads (vtable 0x1c, 0x004b3990), and only
	// once it has does LoadComplete go, then the content check; a load that
	// fails sends nothing. With answerLoadAfterLevel the game says when
	// (levelLoaded); else each level block is answered at once.
	const uint32_t ready = answerLoadAfterLevel ? std::min(m_levelsLoaded, m_world.levelsReceived()) : m_world.levelsReceived();
	while (m_levelsAnswered < ready) {
		++m_levelsAnswered;
		m_events.queue(makePostRemote(kMsgNetworkCategory, kNeLoadComplete));
		// A pure server (the settings' contentCheck, DAT_00a3fcc0 +0x54):
		// our fingerprint for the level's ordinal (0x0068ba40(0), sent as
		// 0x005123f0's event).
		if (!m_options.contentRoot.empty() && m_world.settings().contentCheck) {
			const RemoteWorld::LevelInfo& level = m_world.level();
			m_events.queue(makeContentCheck(computeContentDigests(m_options.contentRoot, m_options.modDirectory,
				level.path(), level.seed))); // the loaded level: the directory + the map name
		}
	}
}

void GameClient::answerMessage(const GameEvent& event)
{
	PostRemoteInfo info;
	if (event.type != kEvPostRemote || !parsePostRemote(event, info) || info.category != kMsgNetworkCategory) {
		return;
	}
	switch (info.id) {
	case kNeStartSimulation: // 0x004b6630 case 3: the connection type (0x004b48a0)
		m_events.queue(makeConnectionType(m_options.connectionType));
		break;
	case kNeDatabaseComplete: // case 4: echoed
	case kNeReset:            // case 5: echoed when the checksum matches (0x00678cf0)
		m_events.queue(makePostRemote(kMsgNetworkCategory, info.id));
		break;
	default:
		break;
	}
}

namespace {

// A data packet's payload (after its 16-bit length), empty when the
// datagram isn't one.
std::vector<uint8_t> dataPayload(const std::vector<uint8_t>& datagram)
{
	ConnectedPacket packet;
	BitReader type(datagram.data(), datagram.size());
	if (datagram.empty() || type.read(4) != 15 || !readConnectedPacket(datagram, packet) || packet.payload.size() < 2) {
		return {};
	}
	return std::vector<uint8_t>(packet.payload.begin() + 2, packet.payload.end());
}

} // namespace

bool GameClient::carriesLoadComplete(const std::vector<uint8_t>& datagram)
{
	const std::vector<uint8_t> payload = dataPayload(datagram);
	GamePayload decoded;
	if (payload.empty()) {
		return false;
	}
	readGamePayload(payload, decoded);
	for (const GameEvent& e : decoded.events.events) {
		PostRemoteInfo info;
		if (parsePostRemote(e, info) && info.category == kMsgNetworkCategory && info.id == kNeLoadComplete) {
			return true;
		}
	}
	return false;
}

void GameClient::setInput(const PlayerInput& input)
{
	m_world.setInput(input);
	if (m_replay) {
		return; // the recording's moves turn the soldier, not ours
	}
	m_look[0] += input.get(kPIMouseLookX);
	m_look[1] += input.get(kPIMouseLookY);
}

void GameClient::endAltSprint()
{
	PlayerInput input = m_world.input();
	input.set(kPIAltSprint, 0);
	m_world.setInput(input);
}

void GameClient::replayMoves(const std::vector<uint8_t>& datagram)
{
	const std::vector<uint8_t> payload = dataPayload(datagram);
	if (payload.empty()) {
		return;
	}
	BitReader in(payload.data(), payload.size());
	InputBlock block;
	if (!readInputBlock(in, block) || !block.present) {
		return;
	}
	for (const PlayerMove& move : block.moves) {
		if (move.index < m_replayMoveNext) {
			continue;
		}
		m_replayMoveNext = move.index + 1;
		m_moveIndex = m_replayMoveNext;
		if (onMoveSent) {
			onMoveSent(move);
		}
	}
}

void GameClient::sendTick(bool newMove)
{
	// The input: this frame's move and the two before (0x00590450). Only
	// once the server made our player: 0x00590740 writes a lone 0 bit while
	// the input manager has no player (+0x84), and the server's reader
	// hands moves to its player for the connection. Each simulated tick
	// makes its move whether a packet goes or not (0x00590c00 steps the
	// player, then 0x004b2750 adds the move to his list and to these
	// three), so a held packet's move goes in the next one.
	if (m_world.localPlayer() < 0) {
		m_look[0] = m_look[1] = 0; // no player to turn yet
	} else if (m_replay) {
		// A replay's moves are the recording's (replayMoves).
	} else if (newMove || m_moves.empty()) {
		// The look's movement since the last move (setInput), what the
		// quantisation leaves kept for the next.
		PlayerInput input = m_world.input();
		input.set(kPIMouseLookX, m_look[0]);
		input.set(kPIMouseLookY, m_look[1]);
		if (beforeMove) {
			beforeMove(input);
			m_look[0] = input.get(kPIMouseLookX);
			m_look[1] = input.get(kPIMouseLookY);
		}
		m_moves.push_back(input.toMove(m_moveIndex++));
		m_look[0] -= m_moves.back().axis(kPIMouseLookX);
		m_look[1] -= m_moves.back().axis(kPIMouseLookY);
		if (onMoveSent) {
			onMoveSent(m_moves.back());
		}
		while (m_moves.size() > 3) {
			m_moves.pop_front();
		}
	}
	// 0x006aa140 holds a packet more than 30 ahead of the server's last
	// acknowledgement; nothing is taken from the queues meanwhile.
	if (!m_connection.canSendData()) {
		return;
	}
	GamePayload payload;
	if (m_world.localPlayer() >= 0 && !m_moves.empty()) {
		payload.input.present = true;
		// 0x0057b040: the networkable manager's delay (+0x50, 100 ms) plus
		// 1000 x the client's interpolation time (0x006b4e70; 0 with the
		// defaults); the server's player keeps it at +0xf4 (lag compensation).
		payload.input.value9 = std::min<uint32_t>(m_options.lagCompensationMs, 511);
		payload.input.moves.assign(m_moves.begin(), m_moves.end());
	}

	// A lost block goes first, then new events (EventChannel).
	const std::optional<ReliableEventBlock> block = m_events.next();
	if (block) {
		payload.hasEvents = true;
		payload.events = *block;
	}
	if (m_connection.sendData(writeGamePayload(payload))) {
		++m_packetsSent;
		if (block) {
			m_events.sent(m_connection.lastSentSequence(), block->sequence);
		} else {
			m_events.sentWithout(m_connection.lastSentSequence());
		}
	}
}

void GameClient::selectTeam(int team)
{
	sendEvent(makePostRemote(kMsgNetworkCategory, kNeSelectTeam, int32Payload(team)));
}

void GameClient::selectSpawnGroup(int group)
{
	sendEvent(makePostRemote(kMsgNetworkCategory, kNeSelectSpawnGroup, int32Payload(group)));
}

void GameClient::selectKit(int kit, const std::array<int32_t, 4>& unlocks)
{
	if (kit == m_kitSent && unlocks == m_unlocksSent) {
		return;
	}
	m_kitSent = kit;
	m_unlocksSent = unlocks;
	sendEvent(makeSelectKit(kit, unlocks));
}

void GameClient::suicide()
{
	sendEvent(makePostRemote(kMsgNetworkCategory, kNeSuicide));
}

void GameClient::remoteCommand(const std::string& command)
{
	// The whole line as data block 6 (PlayerAuth.h kRconCommandBlock); an
	// empty block would wedge the server's transfers, so none is sent.
	if (command.empty()) {
		return;
	}
	m_events.queue(makeDataBlockStart(kRconCommandBlock, static_cast<uint32_t>(command.size())));
	for (size_t at = 0; at < command.size(); at += 63) {
		m_events.queue(makeDataBlockChunk(command.substr(at, 63)));
	}
}

void GameClient::say(const std::string& text, uint32_t channel)
{
	ChatMessage message;
	message.channel = channel;
	message.source = 2;
	message.player = m_world.localPlayer();
	message.text = text;
	for (const GameEvent& event : stringBlockEvents(encodeChat(message))) {
		sendEvent(event);
	}
}

void GameClient::whisper(const std::string& text, int target)
{
	ChatMessage message;
	message.channel = kChatPlayer;
	message.source = 2;
	message.player = m_world.localPlayer();
	message.b9 = static_cast<uint8_t>(target < 0 ? 0xff : target);
	message.text = text;
	for (const GameEvent& event : stringBlockEvents(encodeChat(message))) {
		sendEvent(event);
	}
}

namespace {

GameEvent eventOf(uint32_t type, std::vector<uint32_t> values, std::vector<std::string> bytes = {})
{
	GameEvent e;
	e.type = type;
	e.values = std::move(values);
	e.bytes = std::move(bytes);
	return e;
}

uint32_t u8(int v) { return static_cast<uint32_t>(v) & 0xff; }

} // namespace

int clientSendRate(uint32_t connectionType)
{
	if (connectionType == 0) {
		return kConnectionRates[0].clientPacketsPerSecond;
	}
	const ConnectionRates& rates = kConnectionRates[std::min<uint32_t>(connectionType, 5)];
	return std::max(rates.clientPacketsPerSecond, 30);
}

void GameClient::joinSquad(int squad)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvJoinSquad, {u8(me ? me->team : 0), u8(m_world.localPlayer()), u8(squad)}));
}

void GameClient::setSquadLeader(int squad)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvSetSquadLeader, {u8(me ? me->team : 0), u8(m_world.localPlayer()), u8(squad)}));
}

void GameClient::leaveSquad(int squad, int player, bool flag)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvLeaveSquad,
		{u8(me ? me->team : 0), u8(player < 0 ? m_world.localPlayer() : player), u8(squad), flag ? 1u : 0u}));
}

void GameClient::invite(int player, int squad, bool fromLeader)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvInvite, {u8(me ? me->team : 0), u8(player), u8(squad), fromLeader ? 1u : 0u}));
}

void GameClient::answerJoinRequest(int player, int squad, bool yes)
{
	// 0x0079d6e0 kind 0 on a client: 2/0x13 (yes) or 2/0x12 with {squad,
	// the player} to the server (connection -1), which hands it on.
	sendEvent(makePostRemote(2, yes ? 0x13 : 0x12, int32Payload(squad) + int32Payload(player)));
	if (yes) {
		invite(player, squad); // slot 0x30
	}
}

void GameClient::setSquadLeader(int player, int squad)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvSetSquadLeader, {u8(me ? me->team : 0), u8(player), u8(squad)}));
}

void GameClient::setSquadName(int squad, const std::string& name)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	// 0x0050d960: squad, team, the player (the server joins it to a new
	// squad), the name's length (at most 31) and the name.
	sendEvent(eventOf(kEvChangeSquadName, {u8(squad), u8(me ? me->team : 0), u8(m_world.localPlayer())}, {name.substr(0, 31)}));
}

void GameClient::setPrivateSquad(int squad, bool isPrivate)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvSetPrivateSquad, {u8(me ? me->team : 0), u8(squad), isPrivate ? 1u : 0u}));
}

void GameClient::squadRequest(int type)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvRequest, {u8(me ? me->squad : 0), u8(me ? me->team : 0), static_cast<uint32_t>(type) & 3}));
}

void GameClient::requestAsset(int kind, const Vec3f& point)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	SquadOrderInfo order;
	order.squad = me ? me->squad : 0;
	order.team = me ? me->team : 0;
	order.kind = kind;
	order.floats[0] = point.x;
	order.floats[1] = point.y;
	order.floats[2] = point.z;
	order.store = kSquadOrderStoreRequest;
	sendEvent(makeSquadOrder(order));
}

void GameClient::answerRequest(int squad, int kind)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	AcceptOrderInfo answer;
	answer.squad = squad;
	answer.team = me ? me->team : 0;
	answer.store = kSquadOrderStoreRequest;
	answer.kind = kind;
	sendEvent(makeAcceptOrder(answer));
}

void GameClient::issueOrder(int store, int squad, int kind, const Vec3f& point, uint16_t ghost)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	SquadOrderInfo order;
	order.squad = squad;
	order.team = me ? me->team : 0;
	order.kind = kind;
	order.floats[0] = point.x;
	order.floats[1] = point.y;
	order.floats[2] = point.z;
	order.object = ghost;
	order.store = store;
	sendEvent(makeSquadOrder(order));
}

void GameClient::answerOrder(int squad, int kind, bool accept)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	AcceptOrderInfo answer;
	answer.squad = squad;
	answer.team = me ? me->team : 0;
	answer.flag = accept;
	answer.store = 1;
	answer.kind = kind;
	sendEvent(makeAcceptOrder(answer));
}

void GameClient::commander(int kind)
{
	// 0x0050cb00 takes it only with the sender's own player id.
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	sendEvent(eventOf(kEvCommander, {static_cast<uint32_t>(kind), u8(me ? me->team : 0),
		static_cast<uint32_t>(m_world.localPlayer())}));
}

void GameClient::startVote(int type, int target)
{
	// target, choice, +0x10, target, +0x11, +0x12, voter, phase, type, u32
	const uint32_t me = u8(m_world.localPlayer());
	sendEvent(eventOf(kEvVote, {u8(target), 0, 0, u8(target), 0, 0, me, 0, u8(type), 0}));
}

void GameClient::castVote(int type, int target, int choice)
{
	const uint32_t me = u8(m_world.localPlayer());
	sendEvent(eventOf(kEvVote, {u8(target), u8(choice), 0, u8(target), 0, 0, me, 4, u8(type), 0}));
}

void GameClient::radioMessage(int channel, int index, int value)
{
	// 0x004b2b60: the index, the player (slot 0x58) and its team (0xf8),
	// the value, the channel and 3.
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	RadioMessageInfo info;
	info.index = index;
	info.sender = m_world.localPlayer();
	info.team = me ? me->team : 0;
	info.value = value;
	info.channel = channel;
	info.source = 3;
	sendEvent(makeRadioMessage(info));
}

void GameClient::commanderTool(CommanderToolUse::Tool tool, float x, float z)
{
	const RemotePlayer* me = m_world.player(m_world.localPlayer());
	const int team = me ? me->team : 0;
	switch (tool) {
	case CommanderToolUse::Artillery:
		sendEvent(makeArtilleryUse(team, x, z, 1)); // 0x007d88d0: RCArtillery
		break;
	case CommanderToolUse::OrbitalStrike:
		sendEvent(makeArtilleryUse(team, x, z, 4)); // 0x007d7d80: RCOrbitalStrike
		break;
	case CommanderToolUse::Uav:
		sendEvent(makeUavUse(team, x, z, false)); // 0x007d8370
		break;
	case CommanderToolUse::Satellite:
		sendEvent(makeUavUse(team, x, z, true)); // 0x007d8660
		break;
	case CommanderToolUse::Supplies:
		sendEvent(makeSupplyDrop(team, x, z)); // 0x007d81d0 → 0x0043d6d0
		break;
	case CommanderToolUse::MoveTitan:
		sendEvent(makeTitanMove(team, x, z));
		break;
	}
}

void GameClient::toggleFreeCamera()
{
	GameEvent event;
	event.type = kEvToggleFreeCamera;
	sendEvent(event);
}

void GameClient::joinAsSpectator(bool spectator)
{
	JoinAsSpectatorInfo info;
	info.player = m_world.localPlayer();
	info.spectator = spectator;
	sendEvent(makeJoinAsSpectator(info)); // SwiffHost slot 0x3c0 (0x0046c780): to the server
}

void GameClient::spectatorCamera(int kind, int follow)
{
	JoinAsSpectatorInfo info;
	info.player = m_world.localPlayer();
	info.kind = kind;
	info.follow = follow;
	sendEvent(makeJoinAsSpectator(info));
}

} // namespace dice::hfe::net
