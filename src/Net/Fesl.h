// EA's account service ("FESL", feslsdk 2.8.0.0 in BF2142.exe): the game
// logs in here before it browses or joins, to get the player's soldier
// (a "sub-account", a GameSpy profile) whose profile id it shows game
// servers. The game connects to bf2142-pc.fesl.ea.com:18300 (0x004a0000's
// call of 0x00800c60); the OpenSpy patch (RendDX9.dll 0x1004aab0) sends it
// to fesl.openspy.net:18301 over TLS instead. OpenSpy's server is
// openspy-core/code/FESL.
//
// Every message: a 12-byte big-endian header (a four-letter service,
// "fsys" for the connection or "acct" for accounts; an id word; the whole
// length) and "key=value\n" lines ending with a NUL. TXN names the
// transaction; TID numbers it and the reply repeats it. Values may be
// quoted and URL-encoded ("curTime=\"Oct-21-2026%2012%3a00%3a00%20UTC\"").
// Lists are "name.[]=count" then "name.0=...".
//
// The conversation (0x008154f0 Hello, 0x00801ef0 Login):
//   fsys Hello (clientString, sku, locale, clientPlatform, clientVersion,
//     SDKVersion, protocolVersion 2.0, fragmentSize 2048)
//   <- fsys Hello (theater and messenger hosts, curTime), fsys MemCheck
//   fsys MemCheck (result: the salt mixed with memory checks, none asked)
//   acct Login (name, password, machineId, macAddr) <- lkey, userId, profileId
//   acct GetSubAccounts <- subAccounts.N (soldier names)
//   acct LoginSubAccount (name) <- profileId of that soldier
//   acct GameSpyPreAuth <- ticket and challenge (0x00802580; the reply
//     0x0049f700 copies both into EAOnlineManager +0xa0 and +0xbc for
//     GameSpy Presence's pre-authenticated login, GameSpyPresence.h)
// The server sends fsys Ping now and then (OpenSpy: every 120 s, and it
// drops a connection silent for 240 s); the client answers it.
// The 1.51 client speaks this "acct" set (the TXN table 0x008017e0: Login,
// GetSubAccounts, LoginSubAccount, GameSpyPreAuth, AddSubAccount,
// SendAccountName, SendPassword, ...),
// not the later Nu* one (NuLogin, NuGetPersonas, NuLoginPersona) nor
// GetTelemetryToken, which OpenSpy keeps for other games.
//
// The menu's account pages (EAOnlineManager's request queue, run by
// 0x004a2770 through the request writers of vtable 0x009c0718):
//   prepareCreateMasterAccount (0x004a3ff0): connect and Hello, GetTos
//     (0x008021c0, no fields; "tos" back) unless it has one, GetCountryList
//     (0x00802190; countryList.N.description / ISOCode /
//     parentalControlAgeLimit (18 without) / registrationAgeLimit (13
//     without), read until a description is missing, 0x00801c40) unless
//     it has one;
//   createMasterAccount (0x004a3870): AddAccount (0x00801fa0: name,
//     password, email, DOBDay, DOBMonth, DOBYear, zipCode, countryCode,
//     parentalEmail only when given, eaMailFlag, thirdPartyMailFlag), Login
//     (returnEncryptedInfo=1), RegisterGame (0x00802350: code (the CD key),
//     game=GAME-BF2142, platform=pc, name, password), then entitlement
//     checks on other services the rewrite leaves out;
//   createSubAccount (0x004a3c00): AddSubAccount (0x00802090: name),
//     LoginSubAccount, GetSubAccounts, GetAccount (0x00802490), GameSpyPreAuth;
//   disableSubAccount (0x004a3620): DisableSubAccount (0x008020d0: name),
//     GetSubAccounts.
// A failed request carries errorCode, and for invalid fields (21)
// errorContainer.N.fieldName / fieldError (0x00801ac0). OpenSpy answers a
// successful AddSubAccount with errorCode=182, which the client takes as
// no error (0x004a1730), and GetTos as an fsys message.
//
// Values are written as 0x008097d0 does: in quotes when they hold a space
// or a comma, and control characters, '"', '%', '=' and DEL as %xx
// (lower-case hex digits, the table 0x009c17a0).
//
// OpenSpy's FESL reads one message per socket read (FESLPeer.cpp
// on_stream_read parses a single header), so the client never writes two
// messages back to back: an answer to a ping or memory check is followed
// by a short pause before the next request.
#pragma once

#include "Socket.h"
#include "TlsSocket.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dice::hfe::net {

constexpr const char* kFeslHost = "fesl.openspy.net";
constexpr uint16_t kFeslPort = 18301;      // OpenSpy's TLS port
constexpr uint16_t kFeslGamePort = 18300;  // what the unpatched game uses
constexpr uint32_t kFeslSystem = 0x66737973;  // "fsys"
constexpr uint32_t kFeslAccount = 0x61636374; // "acct"

struct FeslMessage {
	uint32_t type = 0;
	uint32_t id = 0;
	std::vector<std::pair<std::string, std::string>> fields;

	// The raw value (empty when missing).
	const std::string* find(const std::string& key) const;
	std::string get(const std::string& key) const;
	// The value unquoted and URL-decoded.
	std::string text(const std::string& key) const;
	long number(const std::string& key, long otherwise = 0) const;
	std::string txn() const { return get("TXN"); }
	long errorCode() const { return number("errorCode"); }
	// errorCode set to something other than 0 or 182 (OpenSpy's "no error",
	// which 0x004a1730 maps to none).
	bool isError() const
	{
		const long code = errorCode();
		return find("errorCode") != nullptr && code != 0 && code != 182;
	}
	// A list's values: name.0, name.1, ... (count from name.[]).
	std::vector<std::string> list(const std::string& name) const;
	// errorContainer.N.fieldName and its fieldError (a number, 0 when it
	// isn't one, as 0x00807c60 reads it).
	std::vector<std::pair<std::string, long>> fieldErrors() const;
};

std::vector<uint8_t> encodeFesl(const FeslMessage& message);
// Takes the complete messages off the front of `buffer`. Sets `bad` when
// a header cannot be right (the stream cannot be followed after it). A
// quoted value that runs over several lines (OpenSpy's GetTos sends its
// text unencoded) is kept whole.
std::vector<FeslMessage> takeFeslMessages(std::vector<uint8_t>& buffer, bool* bad = nullptr);
std::string feslUnquote(const std::string& value);
// A value as the client writes it (0x008097d0).
std::string feslEscape(const std::string& value);
// A number as 0x00807c60 reads one: optional '-' or '+', '$' for hex,
// digits until the first that isn't one (0 for none).
long feslNumber(const std::string& value);
// errorCode values (OpenSpy's FESL_ERROR).
const char* feslErrorName(long code);

// A country of GetCountryList (0x00801c40).
struct FeslCountry {
	std::string description, isoCode;
	int parentalControlAgeLimit = 18;
	int registrationAgeLimit = 13;
};
std::vector<FeslCountry> feslCountries(const FeslMessage& reply);
// GetTos's text as the menu shows it (0x004a0360): what follows <body...>,
// without line breaks, <br> made one, a link's text followed by
// " ( <its http:// address> ) ", the other tags dropped.
std::string feslTermsText(const std::string& tos);

// AddAccount's fields (0x00801fa0).
struct FeslNewAccount {
	std::string name, password, email;
	int dobDay = 0, dobMonth = 0, dobYear = 0;
	std::string zipCode, countryCode, parentalEmail;
	bool eaMailFlag = false, thirdPartyMailFlag = false;
};

struct FeslAccount {
	std::string displayName;
	std::string lkey; // the session key
	long userId = 0;
	long profileId = 0;   // the account's own profile
	std::vector<std::string> soldiers;
};

class FeslClient {
public:
	// TLS to OpenSpy; plain TCP (`tls` false) to the local emulator.
	// Refuses hosts hostAllowed() refuses.
	bool connect(const std::string& host = kFeslHost, uint16_t port = kFeslPort, int timeoutSeconds = 10,
		std::string* error = nullptr, bool tls = true);
	// The configured service (OnlineConfig.h).
	bool connectConfigured(int timeoutSeconds = 10, std::string* error = nullptr);
	// Each sends one request and waits for its reply (answering pings and
	// memory checks meanwhile); empty on a timeout or a closed connection.
	std::optional<FeslMessage> hello(int timeoutMilliseconds = 10000);
	// `returnEncryptedInfo`: the login page's (0); account creation's (1).
	std::optional<FeslMessage> login(const std::string& name, const std::string& password, int timeoutMilliseconds = 10000,
		bool returnEncryptedInfo = false);
	std::optional<FeslMessage> subAccounts(int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> loginSubAccount(const std::string& soldier, int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> gameSpyPreAuth(int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> termsOfService(int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> countryList(int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> addAccount(const FeslNewAccount& account, int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> registerGame(const std::string& cdKey, const std::string& name, const std::string& password,
		int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> addSubAccount(const std::string& soldier, int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> disableSubAccount(const std::string& soldier, int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> getAccount(int timeoutMilliseconds = 10000);
	// The login page's RETRIEVE DETAILS: the account name mailed to an
	// address (0x00802110: SendAccountName, email) and an account's
	// password mailed to its address (0x00802150: SendPassword, name).
	std::optional<FeslMessage> sendAccountName(const std::string& email, int timeoutMilliseconds = 10000);
	std::optional<FeslMessage> sendPassword(const std::string& name, int timeoutMilliseconds = 10000);
	void goodbye();
	// Answers what the server sent meanwhile (pings); false once closed.
	bool pump(int timeoutMilliseconds = 0);

	// Sends a request (its values escaped as the client does) and waits
	// for the reply with its TXN and TID (of either type when the TID
	// matches: OpenSpy answers GetTos as fsys).
	std::optional<FeslMessage> request(uint32_t type, std::vector<std::pair<std::string, std::string>> fields,
		int timeoutMilliseconds);
	bool connected() const { return m_connected; }
	// A line per request sent and per outcome ("fesl: acct AddAccount
	// (TID 3) -> ok"): the TXN, the TID and the answer's error and field
	// errors. When a request fails, a second line lists the fields sent
	// ("fesl: acct AddAccount (TID 3) sent: name=newbie, password=***,
	// email=n***@example.invalid, ..."), each value as feslLogValue shows
	// it: never a password, CD key or session key.
	std::function<void(const std::string&)> onLog;
	// Whether the last request() got no reply in its time while the
	// connection stayed open (the SDK's transaction timeout, -0x66).
	bool lastTimedOut() const { return m_lastTimedOut; }

private:
	bool send(const FeslMessage& message);
	void answer(const FeslMessage& message);
	int receive(int timeoutMilliseconds);

	TlsSocket m_socket;
	TcpSocket m_plain;
	bool m_tls = true;
	std::vector<FeslMessage> m_pending; // taken off the stream, not asked for yet
	std::vector<uint8_t> m_received;
	uint32_t m_nextTid = 1;
	bool m_connected = false;
	bool m_lastTimedOut = false;
};

// A field's value as a failed request's log line shows it: "***" for
// secrets (password, encryptedInfo, code: the CD key, lkey, ticket and
// other session keys), an address with its local part hidden but for the
// first character ("u***@example.com") for email and parentalEmail, the
// value itself otherwise.
std::string feslLogValue(const std::string& key, const std::string& value);

// Logs in and picks a soldier (the first when `soldier` is empty): the
// whole sequence the game's login screen runs. `error` says what failed.
struct FeslSession {
	FeslAccount account;
	std::string soldier;
	long soldierProfileId = 0;
	// The checksum of the soldier's name (0x00579410), kept at 0x00a6801c
	// on LoginSubAccount's reply (0x004a1d70 case 0xb).
	uint32_t soldierNameChecksum = 0;
	std::string ticket;    // GameSpyPreAuth's
	std::string challenge; // GameSpyPreAuth's: GP's partner challenge
};
std::optional<FeslSession> feslLogin(FeslClient& client, const std::string& name, const std::string& password,
	const std::string& soldier, std::string* error = nullptr);

} // namespace dice::hfe::net
