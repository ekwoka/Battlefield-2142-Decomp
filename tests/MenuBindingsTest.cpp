// The main menu's natives (Main/MenuBindings.h) with a fake account service
// and master server: the error mapping, the natives' states, and (with
// $BF2142_GAME_DIR) the shipped mainMenu.dfm driven from the login page to
// joining a server.
#include "Console/Console.h"
#include "IO/File/ZipArchive.h"
#include "IO/Localization/LocaleFormat.h"
#include "IO/Localization/Localization.h"
#include "Input/ControlMap.h"
#include "Main/EndOfRoundBindings.h"
#include "Main/DisplayModes.h"
#include "Main/MenuBindings.h"
#include "Main/MenuGameState.h"
#include "Main/MenuSignIn.h"
#include "Main/MenuSingleplayBots.h"
#include "Main/SettingsObjects.h"
#include "Net/Demo.h"
#include "Net/OnlineConfig.h"
#include "Net/OpenSpyEmulator.h"
#include "TestMain.h"
#include "UI/Player/Player.h"

#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace dice::hfe;
using namespace dice::hfe::ui;

namespace {

struct Fake {
	bool reachable = true;
	int logins = 0;
	int queries = 0;
	std::string joinedHost;
	uint16_t joinedPort = 0;

	menu::MenuServices services()
	{
		menu::MenuServices s;
		s.checkOnline = [this] { return reachable; };
		// CREATE NEW ACCOUNT's connection, terms and countries: there.
		s.prepareAccount = [] {
			menu::AccountReply reply;
			reply.termsOfService = "The terms.";
			return reply;
		};
		// RETRIEVE DETAILS: mailed for the tester, else not found.
		s.retrieveAccountName = [](const std::string& email) {
			menu::AccountReply reply;
			if (email != "tester@example.invalid") {
				reply.error = 21;
				reply.failedRequest = "SendAccountName";
			}
			return reply;
		};
		s.retrievePassword = [](const std::string& name) {
			menu::AccountReply reply;
			if (name != "tester") {
				reply.error = 21;
				reply.failedRequest = "SendPassword";
			}
			return reply;
		};
		s.loginAccount = [this](const std::string& name, const std::string& password) {
			++logins;
			menu::AccountReply r;
			if (name == "nobody") {
				r.error = 101;
			} else if (password != "secret") {
				r.error = 122;
			} else {
				r.soldiers = {"Ghost", "Viper"};
			}
			return r;
		};
		s.loginSoldier = [](const std::string&) {
			menu::AccountReply r;
			r.profileId = 42;
			return r;
		};
		s.logoutAccount = [] {};
		s.fetchServers = [this](std::string*) {
			++queries;
			net::ServerList list;
			for (int k = 0; k < 12; ++k) {
				net::ServerEntry e;
				e.ip = "10.0.0." + std::to_string(k + 1);
				e.port = 29900;
				e.fields = {{"hostname", "Fake server " + std::to_string(k + 1)}, {"mapname", "camp_gibraltar"},
					{"gametype", "gpm_cq"}, {"numplayers", std::to_string(k)}, {"maxplayers", "64"},
					{"hostport", std::to_string(17567 + k)}, {"gamevariant", "bf2142"}, {"gamever", "1.10.112.0"}};
				list.servers.push_back(e);
			}
			return std::optional<net::ServerList>(list);
		};
		return s;
	}
};

avm1::Value call(avm1::Interpreter& vm, NativeRegistry& natives, const char* object, const char* member,
	std::vector<avm1::Value> args = {})
{
	return natives.call(vm, object, member, args);
}

} // namespace

TEST(MenuBindings_ErrorCodes)
{
	CHECK(menu::profileErrorFromFesl(0) == menu::kProfileErrorNone);
	CHECK(menu::profileErrorFromFesl(122) == menu::kProfileErrorPasswordWrong);
	CHECK(menu::profileErrorFromFesl(101) == menu::kProfileErrorAccountNotFound);
	CHECK(menu::profileErrorFromFesl(103) == menu::kProfileErrorAccountBanned);
	CHECK(menu::profileErrorFromFesl(12345) == menu::kProfileErrorUnhandled);
	CHECK(std::string(menu::profileErrorKey(8)) == "LOCERROR_passwordwrong");
	CHECK(std::string(menu::profileErrorKey(15)) == "LOCERROR_accountnotfound");
	CHECK(std::string(menu::profileErrorKey(39)) == "LOCERROR_unhandled");
}

// A login made on the command line before the menu (--login with --menu):
// the menu starts logged in to the account as that soldier, its login (the
// profile, the name checksum and the ticket) the one a join shows the
// server. T3 (--online --login --menu) logged in and quit before the menu.
TEST(MenuBindings_CommandLineLoginCarriesIntoTheMenu)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	avm1::Interpreter vm;
	menu::AccountReply login;
	login.profileId = 4242;
	login.nameChecksum = 0x1234abcd;
	login.loginTicket = "ticket";
	bindings.adoptLogin("tester", {"Viper", "Cobra"}, "Cobra", login);
	CHECK(bindings.loggedIn() && bindings.accountName() == "tester" && bindings.soldierName() == "Cobra");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLoginStatus")) == 2);
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isConnected")));
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Profile", "getActivePlayer")) == "Cobra");
	CHECK(natives.listRows("soldiers").size() == 2);
	CHECK(bindings.soldierLogin().profileId == 4242 && bindings.soldierLogin().nameChecksum == 0x1234abcd
		&& bindings.soldierLogin().loginTicket == "ticket");
	CHECK(fake.logins == 0); // nothing logged in again
}

// The natives' states without a movie: the polling protocols the pages use.
TEST(MenuBindings_Natives)
{
	Fake fake;
	NativeRegistry natives;
	natives.setLocalizer([](const std::string& key) { return key == "LOCERROR_passwordwrong" ? "Wrong password." : key; });
	menu::MenuBindings bindings(natives, fake.services());
	avm1::Interpreter vm;

	// Version check: over at once, no patch.
	call(vm, natives, "dice.bf2.Logic", "checkVersion", {avm1::Value(true)});
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Logic", "checkVersion", {avm1::Value(false)})));
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Logic", "getVersionResult")) == 0);

	// Online check: started, then complete.
	call(vm, natives, "dice.bf2.Profile", "checkOnlineStatus", {avm1::Value(true)});
	bindings.finishJobs();
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "checkOnlineStatus", {avm1::Value(false)})));
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isOnline")));

	// A wrong password: the game's text for error 8.
	call(vm, natives, "dice.bf2.Profile", "connectToMasterAccount",
		{avm1::Value("tester"), avm1::Value("wrong"), avm1::Value(false)});
	bindings.finishJobs();
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isTransactionComplete")));
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLastError")) == 8);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Profile", "getLastErrorString")) == "Wrong password.");
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isConnected")));

	// The right one: connected, the soldiers listed, one picked.
	call(vm, natives, "dice.bf2.Profile", "connectToMasterAccount",
		{avm1::Value("tester"), avm1::Value("secret"), avm1::Value(true)});
	bindings.finishJobs();
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isTransactionComplete")));
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLastError")) == 0);
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isConnected")));
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLoginStatus")) == 2);
	CHECK(natives.listRows("soldiers").size() == 2);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Profile", "getLastOnlineUser")) == "tester");
	const std::string remembered = vm.toString(call(vm, natives, "dice.bf2.Profile", "getEncryptedLogin"));
	CHECK(!remembered.empty() && remembered.find("secret") == std::string::npos);
	call(vm, natives, "dice.bf2.Profile", "connectToSubAccount", {avm1::Value("Viper")});
	bindings.finishJobs();
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isTransactionComplete")));
	CHECK(bindings.soldierName() == "Viper");

	// The remembered login works without the password.
	call(vm, natives, "dice.bf2.Profile", "logout");
	CHECK(!bindings.loggedIn());
	call(vm, natives, "dice.bf2.Profile", "connectToMasterAccountEncrypted", {avm1::Value(remembered), avm1::Value(true)});
	bindings.finishJobs();
	call(vm, natives, "dice.bf2.Profile", "isTransactionComplete");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLastError")) == 0);
	CHECK(fake.logins == 3);

	// Offline: an account never seen gets a soldier of its name.
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Logic", "setOfflineMode", {avm1::Value("lonely")})));
	CHECK(bindings.offlineMode() && !bindings.online());
	CHECK(natives.listRows("soldiers").size() == 1 && natives.listRows("soldiers")[0][0] == "lonely");
	call(vm, natives, "dice.bf2.Profile", "connectToSubAccount", {avm1::Value("lonely")});
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isTransactionComplete")));
	CHECK(bindings.soldierName() == "lonely");

	// Messages: newest first.
	bindings.raiseMessage(3, "serverfull");
	call(vm, natives, "dice.MessageHandler", "raiseMessage", {avm1::Value("boom"), avm1::Value(1), avm1::Value(7)});
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getNumMessages")) == 2);
	CHECK(vm.toString(call(vm, natives, "dice.MessageHandler", "getLastText")) == "boom");
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getLastCode")) == 7);
	call(vm, natives, "dice.MessageHandler", "removeLast");
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getLastType")) == 3);

	// Joining: "ip gameport queryport".
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "joinServer", {avm1::Value("")})));
	bindings.onJoin = [&fake](const std::string& host, uint16_t port) {
		fake.joinedHost = host;
		fake.joinedPort = port;
	};
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "joinServer", {avm1::Value("10.0.0.2 17568 29900")})));
	CHECK(fake.joinedHost == "10.0.0.2" && fake.joinedPort == 17568);
}

// A server that does not answer the handshake: the menu hears of it.
TEST(MenuBindings_JoinFails)
{
	Fake fake;
	menu::MenuServices services = fake.services();
	services.connectServer = [](const std::string&, uint16_t) {
		net::ConnectResult r;
		r.outcome = net::ConnectResult::Outcome::Refused;
		r.reason = 0x1e;
		return r;
	};
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, services);
	avm1::Interpreter vm;
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "joinServer", {avm1::Value("10.0.0.9 17567 29900")})));
	bindings.finishJobs();
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getNumMessages")) == 1);
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getLastType")) == 3);
	// 0x1e -> 0x004b4d10's 3 -> activate reason 0xc, which mainMenu shows
	// as LOCERROR_invalidsrvpassword (the reserved slots' password).
	CHECK(vm.toString(call(vm, natives, "dice.MessageHandler", "getLastText")) == "invalidsrvpassword");
	CHECK(bindings.joinOutcome().rfind("refused: server full", 0) == 0);
}

// The original's messages for a failed join (0x004b4d10 -> 0x00404780's
// activate reason -> mainMenu's checkForMessages).
TEST(MenuBindings_JoinFailureKeys)
{
	const auto refused = [](uint32_t reason) {
		net::ConnectResult r;
		r.outcome = net::ConnectResult::Outcome::Refused;
		r.reason = reason;
		return std::string(menu::MenuBindings::joinFailureKey(r));
	};
	CHECK(refused(0x1f) == "srvpunkbuster");
	CHECK(refused(0x11) == "invalidsrvpassword");
	CHECK(refused(0x16) == "banned");
	CHECK(refused(2) == "serverfull");
	CHECK(refused(0x17) == "olderversion" && refused(0x18) == "newerversion");
	CHECK(refused(9) == "connectionfailed");
	CHECK(std::string(menu::MenuBindings::joinFailureKey(net::ConnectResult {})) == "connectionfailed");
	CHECK(std::string(net::refusalReason(0x1f)) == "PunkBuster required");
}

// With a game to make the connection (onJoin), the menu makes none of its
// own (the original connects once, 0x00404780); the game reports a
// failure with joinFailed.
TEST(MenuBindings_JoinMakesOneConnection)
{
	Fake fake;
	menu::MenuServices services = fake.services();
	int probes = 0;
	services.connectServer = [&probes](const std::string&, uint16_t) {
		++probes;
		return net::ConnectResult {};
	};
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, services);
	std::vector<std::string> lines;
	bindings.onLog = [&lines](const std::string& line) { lines.push_back(line); };
	int joins = 0;
	bindings.onJoin = [&joins](const std::string&, uint16_t) { ++joins; };
	avm1::Interpreter vm;
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "joinServer", {avm1::Value("10.0.0.9 17567 29900")})));
	bindings.finishJobs();
	CHECK(joins == 1 && probes == 0);
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getNumMessages")) == 0);
	bindings.joinFailed("connection", 0, "no data from the server after the accept");
	CHECK(vm.toNumber(call(vm, natives, "dice.MessageHandler", "getNumMessages")) == 1);
	CHECK(vm.toString(call(vm, natives, "dice.MessageHandler", "getLastText")) == "connection");
	CHECK(!lines.empty() && lines.back() == "10.0.0.9:17567: no data from the server after the accept");
}

namespace {

// The configured services pointed at a local emulator for a test's
// length (MenuServices::openSpy() reads them).
struct EmulatorServices {
	net::OpenSpyEmulator emulator;
	net::OnlineConfig saved = net::onlineConfig();
	bool started = false;
	explicit EmulatorServices(const std::vector<net::EmulatorAccount>& accounts = {})
	{
		net::OpenSpyEmulatorOptions options;
		options.accounts = accounts;
		std::string error;
		started = emulator.start(options, &error);
		net::OnlineConfig config = saved;
		config.online = false;
		config.endpoints = emulator.endpoints();
		net::setOnlineConfig(config);
	}
	~EmulatorServices() { net::setOnlineConfig(saved); }
};

double thisYear()
{
	const std::time_t now = std::time(nullptr);
	return std::localtime(&now)->tm_year + 1900;
}

} // namespace

// The account pages' natives (0x1004a020, 0x1004b5d0, 0x1004b970,
// 0x1004baa0) through MenuServices::openSpy() against the local
// emulator: the checks made before sending, the service's refusals as
// the game's errors, a new account logged in, soldiers made and removed.
TEST(MenuBindings_AccountPagesNatives)
{
	EmulatorServices online({net::OpenSpyEmulator::account("tester:secret@Tester")});
	CHECK(online.started);
	NativeRegistry natives;
	natives.setLocalizer([](const std::string& key) {
		return key == "LOCERROR_underage" ? std::string("At least #MIN_AGE#.") : key;
	});
	menu::MenuBindings bindings(natives, menu::MenuServices::openSpy());
	std::vector<std::string> log;
	bindings.onLog = [&log](const std::string& line) { log.push_back(line); };
	avm1::Interpreter vm;
	const auto profile = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Profile", member, std::move(args));
	};
	const auto complete = [&] {
		bindings.finishJobs();
		return avm1::toBoolean(profile("isTransactionComplete"));
	};
	const auto lastError = [&] { return vm.toNumber(profile("getLastError")); };

	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Logic", "useEreg2")));
	profile("prepareCreateMasterAccount");
	CHECK(complete() && lastError() == 0);
	CHECK(vm.toString(profile("getTermsOfService")).find("LOCAL OPENSPY EMULATOR") == 0);

	// (name, password, again, remember, email, year, month, day, zip,
	// country, parental email, EA mail, third-party mail)
	const auto create = [&](const std::string& name, const std::string& password, const std::string& again, double year, double month,
							double day, double country, const std::string& parental = "") {
		profile("createMasterAccount",
			{avm1::Value(name), avm1::Value(password), avm1::Value(again), avm1::Value(true), avm1::Value(name + "@example.invalid"),
				avm1::Value(year), avm1::Value(month), avm1::Value(day), avm1::Value("12345"), avm1::Value(country),
				avm1::Value(parental), avm1::Value(false), avm1::Value(true)});
		return complete() ? lastError() : -1;
	};
	const double adult = thisYear() - 30;
	CHECK(create("newbie", "password", "password", adult, 5, 6, 0) == 13);
	CHECK(create("newbie", "secret1", "secret2", adult, 5, 6, 0) == 9);
	CHECK(create("newbie", "secret1", "secret1", adult, 5, 6, -1) == 28);
	CHECK(create("newbie", "secret1", "secret1", adult, 2, 30, 0) == 27);
	CHECK(create("newbie", "secret1", "secret1", 1999, 2, 29, 0) == 27);
	CHECK(create("kid", "secret1", "secret1", thisYear() - 10, 1, 1, 0) == 5);
	CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_tooyoungtoregister");
	CHECK(create("teen", "secret1", "secret1", thisYear() - 15, 1, 1, 0) == 5);
	CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_parentalemailrequired");
	// The service's: a name in use.
	CHECK(create("tester", "secret1", "secret1", adult, 1, 1, 0) == 14);
	CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_accountnameexists");
	CHECK(!avm1::toBoolean(profile("isConnected")));

	// Accounts: one born on a leap day, then another on the same
	// connection (logged in as the last).
	CHECK(create("newbie", "secret1", "secret1", 2000, 2, 29, 0) == 0);
	CHECK(bindings.accountName() == "newbie");
	CHECK(create("rookie", "secret1", "secret1", adult, 1, 1, 2) == 0);
	CHECK(avm1::toBoolean(profile("isConnected")) && avm1::toBoolean(profile("isOnline")));
	CHECK(vm.toNumber(profile("getLoginStatus")) == 2 && bindings.accountName() == "rookie");
	CHECK(natives.listRows("soldiers").empty());
	CHECK(vm.toString(profile("getLastOnlineUser")) == "rookie");

	// Soldiers: one in use elsewhere, then four, then no more.
	profile("createSubAccount", {avm1::Value("Tester")});
	CHECK(complete() && lastError() == 34);
	CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_soldiernameexists");
	for (const char* soldier : {"Alpha", "Bravo", "Charlie", "Delta"}) {
		profile("createSubAccount", {avm1::Value(soldier)});
		CHECK(complete() && lastError() == 0);
		CHECK(bindings.soldierName() == soldier && vm.toString(profile("getActivePlayer")) == soldier);
	}
	CHECK(natives.listRows("soldiers").size() == 4 && bindings.soldierLogin().loginTicket.size() == 24);
	profile("createSubAccount", {avm1::Value("Echo")});
	CHECK(complete() && lastError() == 32);
	CHECK(vm.toString(profile("getLastErrorString")) == "TEXT_youcantcreateanymoresoldiers");

	// One removed: the list follows.
	profile("disableSubAccount", {avm1::Value("Bravo")});
	CHECK(complete() && lastError() == 0);
	const auto rows = natives.listRows("soldiers");
	CHECK(rows.size() == 3 && rows[0][0] == "Alpha" && rows[1][0] == "Charlie");
	profile("disableSubAccount", {avm1::Value("Nobody")});
	CHECK(complete() && lastError() == 15);
	CHECK(natives.listRows("soldiers").size() == 3);

	const auto accounts = online.emulator.accounts();
	CHECK(accounts.size() == 3 && accounts.back().name == "rookie" && accounts.back().countryCode == "GB"
		&& accounts.back().soldiers.size() == 3);
	for (const std::string& line : log) {
		std::fprintf(stderr, "  %s\n", line.c_str());
	}
	profile("logout");
	bindings.finishJobs();
}

// RETRIEVE DETAILS' natives (0x1004bec0, 0x1004bf40) through
// MenuServices::openSpy() against the local emulator: the account found
// (the mail recorded) or not, with 0x004a1d70's errors (23 for the
// address, 15 for the name), then the codes the cases 0x11 and 0x12 take
// apart and the timeout, from fakes.
TEST(MenuBindings_RetrieveDetailsNatives)
{
	{
		EmulatorServices online({net::OpenSpyEmulator::account("tester:secret@Tester")});
		CHECK(online.started);
		NativeRegistry natives;
		menu::MenuBindings bindings(natives, menu::MenuServices::openSpy());
		std::vector<std::string> log;
		bindings.onLog = [&log](const std::string& line) { log.push_back(line); };
		avm1::Interpreter vm;
		const auto profile = [&](const char* member, std::vector<avm1::Value> args = {}) {
			return call(vm, natives, "dice.bf2.Profile", member, std::move(args));
		};
		const auto retrieve = [&](const char* native, const std::string& value) {
			CHECK(profile(native, {avm1::Value(value)}).isUndefined());
			bindings.finishJobs();
			return avm1::toBoolean(profile("isTransactionComplete")) ? vm.toNumber(profile("getLastError")) : -1;
		};
		CHECK(retrieve("retrieveAccountName", "TESTER@example.invalid") == 0);
		CHECK(retrieve("retrieveAccountName", "nobody@example.invalid") == 23);
		CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_emailnotfound");
		CHECK(retrieve("retrievePassword", "tester") == 0);
		CHECK(retrieve("retrievePassword", "nobody") == 15);
		CHECK(vm.toString(profile("getLastErrorString")) == "LOCERROR_accountnotfound");
		const auto mails = online.emulator.mails();
		CHECK(mails.size() == 2 && mails[0].account == "tester" && !mails[0].password && mails[1].password);
		// Not logged in by it.
		CHECK(!bindings.loggedIn() && vm.toNumber(profile("getLoginStatus")) == 0);
		for (const std::string& line : log) {
			CHECK(line.find("nobody@") == std::string::npos);
			std::fprintf(stderr, "  %s\n", line.c_str());
		}
	}

	// The fakes: 142 is the address's too; another code goes through
	// 0x004a1730 (101 -> 15, 99 -> 38); no reply in time is 3.
	long code = 0;
	menu::MenuServices services;
	for (const bool password : {false, true}) {
		(password ? services.retrievePassword : services.retrieveAccountName) = [&code, password](const std::string&) {
			menu::AccountReply r;
			r.error = code;
			r.failedRequest = code ? (password ? "SendPassword" : "SendAccountName") : "";
			return r;
		};
	}
	NativeRegistry natives;
	natives.setLocalizer([](const std::string& key) { return key; });
	menu::MenuBindings bindings(natives, services);
	avm1::Interpreter vm;
	const auto retrieve = [&](const char* native, long answer) {
		code = answer;
		call(vm, natives, "dice.bf2.Profile", native, {avm1::Value("x")});
		bindings.finishJobs();
		CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isTransactionComplete")));
		return vm.toNumber(call(vm, natives, "dice.bf2.Profile", "getLastError"));
	};
	CHECK(retrieve("retrieveAccountName", 142) == 23 && retrieve("retrieveAccountName", 21) == 23);
	CHECK(retrieve("retrievePassword", 142) == 39 && retrieve("retrievePassword", 21) == 15);
	CHECK(retrieve("retrieveAccountName", 101) == 15 && retrieve("retrievePassword", 99) == 38);
	CHECK(retrieve("retrieveAccountName", -0x66) == 3);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Profile", "getLastErrorString")) == "LOCERROR_servertimeout");
	CHECK(retrieve("retrievePassword", 0) == 0);
}

// Without --online the sign-in's "unreachable" says why: a public host is
// refused (nothing is contacted), the local emulator isn't running.
TEST(MenuBindings_UnreachableSaysOnline)
{
	const net::OnlineConfig saved = net::onlineConfig();
	net::OnlineConfig config = saved;
	config.online = false;
	config.endpoints.fesl = {"fesl.openspy.net", 18301};
	net::setOnlineConfig(config);
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, menu::MenuServices::openSpy());
	std::vector<std::string> log;
	bindings.onLog = [&log](const std::string& line) { log.push_back(line); };
	avm1::Interpreter vm;
	call(vm, natives, "dice.bf2.Profile", "checkOnlineStatus", {avm1::Value(true)});
	bindings.finishJobs();
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "isOnline")));
	CHECK(log.size() == 1 && log[0].find("account service unreachable: fesl.openspy.net") == 0
		&& log[0].find("needs --online") != std::string::npos);
	net::setOnlineConfig(saved);
	for (const std::string& line : log) {
		std::fprintf(stderr, "  %s\n", line.c_str());
	}
}

namespace {

struct Menu {
	Player player;
	std::shared_ptr<io::ZipArchive> client;
	std::shared_ptr<io::ZipArchive> fonts;
	io::Localization strings;

	// `withFonts`: the engine's fonts too ("/Fonts/..." from Fonts_client.zip),
	// so text fields lay out and draw.
	bool load(const std::string& gameDir, bool withFonts = false)
	{
		const std::string mod = gameDir + "/mods/bf2142/";
		const auto server = io::ZipArchive::open(mod + "Menu_server.zip");
		client = io::ZipArchive::open(mod + "Menu_client.zip");
		std::vector<uint8_t> dfm, csv;
		if (!server || !client || !server->read("External/FlashMenu/mainMenu.dfm", dfm)) {
			return false;
		}
		for (const char* file : {"strings.csv", "strings_patch.csv"}) {
			std::FILE* f = std::fopen((mod + "Localization/" + file).c_str(), "rb");
			if (f) {
				csv.clear();
				uint8_t buffer[65536];
				for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) {
					csv.insert(csv.end(), buffer, buffer + n);
				}
				std::fclose(f);
				strings.load(csv);
			}
		}
		if (withFonts) {
			fonts = io::ZipArchive::open(mod + "Fonts_client.zip");
		}
		player.setFileReader([this](const std::string& path, std::vector<uint8_t>& out) {
			if (fonts && path.rfind("/Fonts/", 0) == 0) {
				return fonts->read(path.substr(7), out);
			}
			return client->read("External/FlashMenu/" + path, out);
		});
		player.natives().setLocalizer([this](const std::string& key) { return strings.text(key); });
		return player.loadDfm(dfm);
	}
	void run(double seconds)
	{
		for (int i = 0; i < static_cast<int>(seconds * 30); ++i) {
			player.tick();
		}
	}
	// Clicks the middle of a clickable object (by its target's end).
	bool click(const std::string& target)
	{
		for (const auto& c : player.clickables()) {
			if (c.target.size() >= target.size() && c.target.compare(c.target.size() - target.size(), target.size(), target) == 0) {
				player.mouseMove(c.x + c.width / 2, c.y + c.height / 2);
				player.tick();
				player.mouseDown();
				player.tick();
				player.mouseUp();
				return true;
			}
		}
		return false;
	}
	void type(const std::string& text)
	{
		for (char ch : text) {
			player.keyDown(std::toupper(static_cast<unsigned char>(ch)), static_cast<uint8_t>(ch));
			player.keyUp(std::toupper(static_cast<unsigned char>(ch)));
		}
	}
	std::string text(const std::string& path)
	{
		return player.interpreter()->toString(player.evaluate(path));
	}
};

} // namespace

// The shipped menu from the login page to a join, against the fakes.
TEST(MenuBindings_MainMenu)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	bindings.onJoin = [&fake](const std::string& host, uint16_t port) {
		fake.joinedHost = host;
		fake.joinedPort = port;
	};
	CHECK(menu.load(gameDir));
	menu.run(3);

	// A wrong password: the login error popup with the game's text.
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.mcPassword.mcInput.inputField"));
	menu.type("wrong");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(1);
	CHECK(menu.text("sErrorLocTextHeader") == "HEADER_loginerror");
	CHECK(menu.text("sErrorLocText") == menu.strings.text("LOCERROR_passwordwrong"));
	CHECK(!bindings.loggedIn());

	// Closed, the right password: the soldier page lists the account's soldiers.
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(1);
	CHECK(menu.click("login.mcPassword.mcInput.inputField"));
	for (int i = 0; i < 5; ++i) {
		menu.player.keyDown(8, 8);
		menu.player.keyUp(8);
	}
	menu.type("secret");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(3);
	CHECK(bindings.loggedIn() && bindings.accountName() == "tester");
	const std::string rows = "login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.";
	CHECK(menu.text(rows + "row0.cell0.text") == "Ghost");
	CHECK(menu.text(rows + "row1.cell0.text") == "Viper");

	// The soldier (the page's SELECT path: the row handlers need the player
	// to resolve their variables through `this`, so the root's loginSoldier
	// is called as SELECT would).
	avm1::Value result;
	menu.player.interpreter()->callMethod(menu.player.root(), "loginSoldier", {avm1::Value("Ghost"), avm1::Value("")}, &result);
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(5);
	CHECK(bindings.soldierName() == "Ghost");
	CHECK(avm1::toBoolean(menu.player.evaluate("start._visible")));

	// Multiplayer: the live servers under the list's header rows.
	CHECK(menu.click("FlashMenu.btnMultiplay"));
	menu.run(1);
	bindings.finishJobs();
	menu.run(4);
	CHECK(fake.queries == 1);
	const std::string servers = "multiplay.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.";
	CHECK(menu.text(servers + "row2.cell0.text") == menu.strings.text("SERVERBROWSER_liveservers"));
	CHECK(menu.text(servers + "row3.cell0.text") == "Fake server 1");
	CHECK(menu.text(servers + "row4.cell1.text") == "1/64 (0)");
	CHECK(menu.text(servers + "row4.cell3.text") == "camp gibraltar");
	CHECK(menu.text(servers + "row4.cell4.text") == menu.strings.text("TEXT_gpm_cq"));

	// A server picked and joined.
	CHECK(menu.click(servers + "row4.mcClick"));
	menu.run(0.5);
	CHECK(menu.click("multiplay.btnJoinServer"));
	menu.run(1);
	CHECK(fake.joinedHost == "10.0.0.2");
	CHECK(fake.joinedPort == 17568);
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// The login page's CREATE NEW ACCOUNT (the terms page) and RETRIEVE DETAILS,
// each left by its DECLINE/BACK button: the clip goes back to its "online"
// frame, where the login page's buttons come back where they were, with
// their labels, and work. (The terms page's ACCEPT and the retrieve page's
// two buttons are the login page's button symbol at the login page's
// depths; the backward goto has to place them anew, as SwiffPlayer does.)
TEST(MenuBindings_LoginPageSubpagesAndBack)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	CHECK(menu.load(gameDir));
	menu.run(3);

	using Layout = std::map<std::string, std::string>;
	const auto layout = [&menu] {
		Layout out;
		for (const auto& c : menu.player.clickables()) {
			if (c.target.find(".login.") != std::string::npos) {
				char where[64];
				std::snprintf(where, sizeof(where), "%.0f,%.0f %.0fx%.0f", c.x, c.y, c.width, c.height);
				out[c.target] = where;
			}
		}
		return out;
	};
	const auto labels = [&menu] {
		return menu.text("login.btnLogin.label") + "|" + menu.text("login.btnCreateAccount.label") + "|" +
			menu.text("login.BUTTON_retrievedetails.label");
	};
	const Layout loginPage = layout();
	const std::string loginLabels = labels();
	const std::string frame = menu.text("login._currentframe");
	CHECK(loginPage.count("_level0.login.btnCreateAccount") == 1);
	CHECK(loginPage.count("_level0.login.BUTTON_retrievedetails") == 1);

	// The terms page, declined.
	CHECK(menu.click("login.btnCreateAccount"));
	menu.run(0.5);
	bindings.finishJobs(); // prepareCreateMasterAccount's answer
	menu.run(3);
	CHECK(layout().count("_level0.login.btnAccept") == 1);
	CHECK(menu.click("login.btnCancel"));
	menu.run(3);
	CHECK(menu.text("login._currentframe") == frame);
	CHECK(layout() == loginPage);
	CHECK(labels() == loginLabels);
	CHECK(menu.player.evaluate("login.btnAccept").isUndefined());

	// The retrieve page, left by its BACK.
	CHECK(menu.click("login.BUTTON_retrievedetails"));
	menu.run(3);
	CHECK(layout().count("_level0.login.btnRetrieveAccountName") == 1);
	CHECK(menu.click("login.btnCancel"));
	menu.run(3);
	CHECK(menu.text("login._currentframe") == frame);
	CHECK(layout() == loginPage);
	CHECK(labels() == loginLabels);
	CHECK(menu.player.evaluate("login.btnRetrieveAccountName").isUndefined());
	CHECK(menu.player.evaluate("login.HEADER_retrieveaccount").isUndefined());

	// Both again, then the page still logs in: the soldier list.
	CHECK(menu.click("login.btnCreateAccount"));
	menu.run(0.5);
	bindings.finishJobs(); // prepareCreateMasterAccount's answer
	menu.run(3);
	CHECK(menu.click("login.btnCancel"));
	menu.run(3);
	CHECK(menu.click("login.BUTTON_retrievedetails"));
	menu.run(3);
	CHECK(menu.click("login.btnCancel"));
	menu.run(3);
	CHECK(layout() == loginPage);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.mcPassword.mcInput.inputField"));
	menu.type("secret");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(3);
	CHECK(bindings.loggedIn() && bindings.accountName() == "tester");
	CHECK(menu.text("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0.cell0.text") == "Ghost");
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// The shipped menu with a command-line login (--login with --menu): once it
// shows its login page, it goes on to the main page as that soldier, as
// after its own soldier login, the account connected.
TEST(MenuBindings_AdoptedLoginOpensTheMainPage)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	menu::AccountReply login;
	login.profileId = 4242;
	bindings.adoptLogin("tester", {"Ghost", "Viper"}, "Ghost", login);
	CHECK(menu.load(gameDir));
	bool left = false;
	for (int i = 0; i < 90 && !left; ++i) {
		menu.run(1 / 30.0);
		const bool onLogin = avm1::toBoolean(menu.player.evaluate("login._visible"));
		bindings.showAdoptedLogin(menu.player);
		left = onLogin;
	}
	CHECK(left);
	menu.run(3);
	bindings.showAdoptedLogin(menu.player); // once only
	CHECK(menu.text("start._visible") == "true" && menu.text("login._visible") != "true");
	CHECK(menu.text("bIsConnected") == "true" && bindings.soldierName() == "Ghost" && fake.logins == 0);
}

// The shipped menu's account pages against the local emulator (through
// MenuServices::openSpy()): CREATE NEW EA ACCOUNT on the login page, the
// terms, the form with a country from GetCountryList, then the soldier
// page with CREATE NEW SOLDIER enabled, a soldier made, and the main page
// as that soldier.
TEST(MenuBindings_CreateAccountPages)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	EmulatorServices online;
	CHECK(online.started);
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), menu::MenuServices::openSpy());
	std::vector<std::string> log;
	bindings.onLog = [&log](const std::string& line) { log.push_back(line); };
	CHECK(menu.load(gameDir));
	// The pages poll the workers from their update manager.
	const auto settle = [&](double seconds) {
		menu.run(0.3);
		bindings.finishJobs();
		menu.run(seconds);
	};
	const auto field = [&](const std::string& name, const std::string& text) {
		CHECK(menu.click("login." + name + ".mcInput.inputField"));
		for (const char ch : text) {
			// '.' by its own key (46, its code, is Delete).
			const int key = ch == '.' ? 0xbe : std::toupper(static_cast<unsigned char>(ch));
			menu.player.keyDown(key, static_cast<uint8_t>(ch));
			menu.player.keyUp(key);
		}
		menu.run(0.1);
	};
	settle(3);

	// The terms (GetTos's, made text) and ACCEPT.
	CHECK(menu.click("login.btnCreateAccount"));
	settle(2);
	const std::string terms = menu.text("login.mcTosScroll.m_mcContainer.contents.mcTerms.m_mcLabel.labelTextField.text");
	std::fprintf(stderr, "terms shown: %s\n", terms.c_str());
	CHECK(terms.find("LOCAL OPENSPY EMULATOR") != std::string::npos);
	CHECK(menu.click("login.btnAccept"));
	settle(2);

	// The form: the third country (GetCountryList's United Kingdom).
	CHECK(menu.click("login.mcCountry.mcSelectBox"));
	settle(1);
	const std::string countries = "login.mcCountry.m_mcContainer.contents.holder_list.holder_list.";
	CHECK(menu.text(countries + "row0.cell0.text") == "United States");
	CHECK(menu.click(countries + "row2"));
	settle(0.5);
	field("mcAccountName", "newbie");
	field("mcPassword", "secret1");
	field("mcPasswordRetype", "secret1");
	field("mcEmail", "newbie@example.invalid");
	field("mcBirthYear", "1990");
	field("mcBirthMonth", "5");
	field("mcBirthDay", "17");
	field("mcZip", "12345");
	CHECK(menu.click("login.btnCreate"));
	settle(3);

	// The soldier page of the new account: no soldiers, CREATE NEW
	// SOLDIER enabled (the page enables it when _root.bIsOnline, which the
	// form's success sets, and Profile.isOnline() hold).
	CHECK(bindings.loggedIn() && bindings.accountName() == "newbie");
	CHECK(menu.text("bIsOnline") == "true");
	CHECK(menu.text("login.btnCreateSoldier.isEnabled") == "true");
	CHECK(menu.player.natives().listRows("soldiers").empty());
	const auto accounts = online.emulator.accounts();
	CHECK(accounts.size() == 1);
	if (accounts.size() == 1) {
		CHECK(accounts[0].name == "newbie" && accounts[0].password == "secret1" && accounts[0].countryCode == "GB");
		CHECK(accounts[0].dobYear == 1990 && accounts[0].dobMonth == 5 && accounts[0].dobDay == 17);
		CHECK(accounts[0].email == "newbie@example.invalid" && accounts[0].zipCode == "12345");
	}

	// A soldier: made, logged in, and the main page.
	CHECK(menu.click("login.btnCreateSoldier"));
	settle(2);
	field("mcSoldier", "Rookie");
	CHECK(menu.click("login.btnCreateSoldier"));
	settle(5);
	CHECK(bindings.soldierName() == "Rookie" && bindings.soldierLogin().loginTicket.size() == 24);
	CHECK(menu.text("start._visible") == "true");
	CHECK(online.emulator.accounts().at(0).soldiers.size() == 1 && online.emulator.gpLogins() == 1);
	for (const std::string& line : log) {
		std::fprintf(stderr, "  %s\n", line.c_str());
	}
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// The shipped menu's RETRIEVE DETAILS against the local emulator: the
// login page's button, an address typed and RETRIEVE ACCOUNT NAME (the
// "contacting" popup, then ACCOUNT INFORMATION SENT), an unknown account
// name and RETRIEVE ACCOUNT PASSWORD (RETRIEVE ACCOUNT ERROR with
// LOCERROR_accountnotfound), each popup closed by OK, then BACK to a
// login page that logs in.
TEST(MenuBindings_RetrieveDetailsPages)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	EmulatorServices online({net::OpenSpyEmulator::account("tester:secret@Tester")});
	CHECK(online.started);
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), menu::MenuServices::openSpy());
	std::vector<std::string> log;
	bindings.onLog = [&log](const std::string& line) { log.push_back(line); };
	CHECK(menu.load(gameDir));
	const auto settle = [&](double seconds) {
		menu.run(0.3);
		bindings.finishJobs();
		menu.run(seconds);
	};
	const auto field = [&](const std::string& name, const std::string& text) {
		CHECK(menu.click("login." + name + ".mcInput.inputField"));
		for (const char ch : text) {
			const int key = ch == '.' ? 0xbe : std::toupper(static_cast<unsigned char>(ch));
			menu.player.keyDown(key, static_cast<uint8_t>(ch));
			menu.player.keyUp(key);
		}
		menu.run(0.1);
	};
	settle(3);
	const std::string frame = menu.text("login._currentframe");

	CHECK(menu.click("login.BUTTON_retrievedetails"));
	menu.run(3);
	CHECK(!menu.player.evaluate("login.btnRetrieveAccountName").isUndefined());
	CHECK(!menu.player.evaluate("login.btnRetrieveAccountPassword").isUndefined());

	// The address: sent, the popup says so.
	field("mcEmail", "tester@example.invalid");
	CHECK(menu.click("login.btnRetrieveAccountName"));
	settle(2);
	CHECK(menu.text("sErrorLocTextHeader") == "HEADER_accountretrieved");
	CHECK(menu.text("sErrorLocText") == "TEXT_accountretrieved");
	const auto mails = online.emulator.mails();
	CHECK(mails.size() == 1 && mails[0].to == "tester@example.invalid" && mails[0].account == "tester" && !mails[0].password);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(1);

	// An account nobody has: the error popup with the game's text.
	field("mcAccountName", "nobody");
	CHECK(menu.click("login.btnRetrieveAccountPassword"));
	settle(2);
	CHECK(menu.text("sErrorLocTextHeader") == "HEADER_retrieveaccounterror");
	CHECK(menu.text("sErrorLocText") == menu.strings.text("LOCERROR_accountnotfound"));
	CHECK(online.emulator.mails().size() == 1);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(1);

	// BACK: the login page, which still logs in.
	CHECK(menu.click("login.btnCancel"));
	menu.run(3);
	CHECK(menu.text("login._currentframe") == frame);
	CHECK(menu.player.evaluate("login.btnRetrieveAccountName").isUndefined());
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.mcPassword.mcInput.inputField"));
	menu.type("secret");
	CHECK(menu.click("login.btnLogin"));
	settle(3);
	CHECK(bindings.loggedIn() && bindings.accountName() == "tester");
	CHECK(menu.text("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0.cell0.text") == "Tester");
	for (const std::string& line : log) {
		std::fprintf(stderr, "  %s\n", line.c_str());
	}
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
	call(*menu.player.interpreter(), menu.player.natives(), "dice.bf2.Profile", "logout");
	bindings.finishJobs();
}

TEST(MenuBindings_StartGame)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	bindings.setMaps({{"Minsk", "gpm_cq", 32}, {"Belgrade", "gpm_sp", 16}, {"Camp_Gibraltar_Coop", "gpm_sp", 32}});
	avm1::Interpreter vm;

	// The singleplayer page's maps: "Name - size" for its mode only.
	call(vm, natives, "dice.bf2.Multiplay", "setFilterGameMode", {avm1::Value("gpm_sp")});
	const auto& available = natives.listRows("mapListAvailable");
	CHECK(available.size() == 2);
	CHECK(!available.empty() && available[0][0] == "Belgrade - 16");
	CHECK(available.size() == 2 && available[1][0] == "Camp Gibraltar Coop - 32");
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Multiplay", "getMapNameFromId", {avm1::Value("Camp_Gibraltar_Coop")}))
		== "Camp Gibraltar Coop");

	// Nothing chosen: nothing starts.
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "createServer")));
	CHECK(!started);

	// Settings kept by name, with the game's defaults before.
	// The host page starts as ServerSettings.con's (0x00499430): 64
	// players, 3 rounds a map, no autobalance, "Battlefield 2142".
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ServerSettings", "getMaxPlayers")) == 64);
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ServerSettings", "getRoundsPerMap")) == 3);
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.ServerSettings", "getAutoBalanceTeam")));
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ServerSettings", "getServerName")) == "Battlefield 2142");
	call(vm, natives, "dice.bf2.ServerSettings", "setTicketRatio", {avm1::Value(200)});
	call(vm, natives, "dice.bf2.GeneralSettings", "setMaxBots", {avm1::Value(8)});
	call(vm, natives, "dice.bf2.GeneralSettings", "setBotSkill", {avm1::Value(0.75)});
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ServerSettings", "getTicketRatio")) == 200);

	// The second map chosen, then the first, the first removed again.
	call(vm, natives, "dice.bf2.Multiplay", "addMapIndexToMapList", {avm1::Value(1)});
	call(vm, natives, "dice.bf2.Multiplay", "addMapIndexToMapList", {avm1::Value(0)});
	CHECK(natives.listRows("mapListChosen").size() == 2);
	call(vm, natives, "dice.bf2.Multiplay", "removeMapfromMapList", {avm1::Value(1)});
	CHECK(natives.listRows("mapListChosen").size() == 1);
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "createServer")));
	CHECK(started && started->maps.size() == 1);
	if (started && !started->maps.empty()) {
		CHECK(started->maps[0].level == "Camp_Gibraltar_Coop" && started->maps[0].gameMode == "gpm_sp"
			&& started->maps[0].size == 32);
		CHECK(started->ticketRatio == 200 && started->bots == 8 && started->botSkill == 0.75f);
	}

	// Friendly fire: the box starts ticked (it shows tkPunishEnabled,
	// 0x10055ef0), but until setFriendlyFire the percentages are the
	// settings files'; reset (0x100549b0) goes back to them.
	const auto friendlyFire = [&]() -> std::optional<bool> {
		started.reset();
		call(vm, natives, "dice.bf2.Multiplay", "createServer");
		return started ? started->friendlyFire : std::nullopt;
	};
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.ServerSettings", "getFriendlyFire")));
	CHECK(!friendlyFire() && started);
	call(vm, natives, "dice.bf2.ServerSettings", "setFriendlyFire", {avm1::Value(false)});
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.ServerSettings", "getFriendlyFire")));
	CHECK(friendlyFire() == false);
	call(vm, natives, "dice.bf2.ServerSettings", "cancel"); // not applied
	CHECK(!friendlyFire() && started);
	call(vm, natives, "dice.bf2.ServerSettings", "setFriendlyFire", {avm1::Value(true)});
	call(vm, natives, "dice.bf2.ServerSettings", "apply");
	call(vm, natives, "dice.bf2.ServerSettings", "cancel");
	CHECK(friendlyFire() == true);
	call(vm, natives, "dice.bf2.ServerSettings", "reset");
	CHECK(!friendlyFire() && started);
	call(vm, natives, "dice.bf2.ServerSettings", "setFriendlyFire", {avm1::Value(true)});
	call(vm, natives, "dice.bf2.ServerSettings", "apply");
	CHECK(friendlyFire() == true);
	const auto scratch = std::filesystem::temp_directory_path() / "bf2142-friendly-fire-profiles-test";
	std::filesystem::remove_all(scratch);
	menu::SettingsObjects objects;
	menu::LocalProfileManager profiles(objects);
	profiles.setDirectory(scratch.string());
	bindings.setLocalProfiles(&profiles);
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Profile", "createOfflineAccount", {avm1::Value("Other")}))); // 0x0048f7ce
	CHECK(!friendlyFire() && started);
	std::filesystem::remove_all(scratch);
}

// enhanced.singleplayAllModes: the singleplayer page lists every mode and
// size, each row naming its mode, and a chosen map starts in its own mode.
// Off (or on another page's filter) the page keeps to gpm_sp, as retail.
TEST(MenuBindings_SingleplayAllModes)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	bool allModes = false;
	bindings.singleplayAllModes = [&allModes] { return allModes; };
	bindings.setMaps({{"Suez_Canal", "gpm_ti", 48}, {"Suez_Canal", "gpm_sp", 32}, {"Minsk", "gpm_cq", 16}});
	avm1::Interpreter vm;
	const auto& available = natives.listRows("mapListAvailable");
	const auto image = [&](const char* id) {
		return vm.toString(call(vm, natives, "dice.bf2.Multiplay", "getMapImage", {avm1::Value(id)}));
	};

	call(vm, natives, "dice.bf2.Multiplay", "setFilterGameMode", {avm1::Value("gpm_sp")});
	CHECK(available.size() == 1 && available[0][0] == "Suez Canal - 32");

	allModes = true;
	call(vm, natives, "dice.bf2.Multiplay", "setFilterGameMode", {avm1::Value("gpm_sp")});
	CHECK(available.size() == 3);
	CHECK(available.size() == 3 && available[0][0] == "Minsk - 16 - gpm_cq");
	CHECK(available.size() == 3 && available[1][0] == "Suez Canal - 32 - gpm_sp");
	CHECK(available.size() == 3 && available[2][0] == "Suez Canal - 48 - gpm_ti");
	CHECK(image("Suez_Canal 32") == "/Levels/Suez_Canal/Info/gpm_sp_32_preview.png");
	CHECK(image("Suez_Canal 48") == "/Levels/Suez_Canal/Info/gpm_ti_48_preview.png");

	call(vm, natives, "dice.bf2.Multiplay", "addMapIndexToMapList", {avm1::Value(2)});
	CHECK(natives.listRows("mapListChosen").size() == 1 && natives.listRows("mapListChosen")[0][0] == "Suez Canal - 48 - gpm_ti");
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "createServer")));
	CHECK(started && started->maps.size() == 1);
	if (started && !started->maps.empty()) {
		CHECK(started->maps[0].level == "Suez_Canal" && started->maps[0].gameMode == "gpm_ti" && started->maps[0].size == 48);
	}

	// Another page's filter is left as it was.
	call(vm, natives, "dice.bf2.Multiplay", "setFilterGameMode", {avm1::Value("gpm_cq")});
	CHECK(available.size() == 1 && available[0][0] == "Minsk - 16");
}

// enhanced.singleplayBotCount's rule (playersForMap): min(target, the
// map's size) players with you counted, so one bot less; per map. Without
// a target, retail's MaxBots less you on every map.
TEST(MenuBindings_SingleplayBotCountRule)
{
	menu::GameSetup setup;
	const auto bots = [&setup](int size) { return menu::playersForMap(setup, size).bots; };
	const auto maxPlayers = [&setup](int size) { return menu::playersForMap(setup, size).maxPlayers; };

	// Retail (no target): the page's 16 with you, 16 players, every size.
	setup.bots = 16;
	setup.maxPlayers = 16;
	setup.botsIncludeHumans = true;
	for (int size : {16, 32, 64}) {
		CHECK(bots(size) == 15 && maxPlayers(size) == 16);
	}
	setup.botsIncludeHumans = false;
	CHECK(bots(64) == 16 && maxPlayers(64) == 16);
	setup.botsIncludeHumans = true;

	// A target above every size: each map full.
	setup.playerTarget = 64;
	CHECK(bots(16) == 15 && maxPlayers(16) == 16);
	CHECK(bots(32) == 31 && maxPlayers(32) == 32);
	CHECK(bots(64) == 63 && maxPlayers(64) == 64);
	// Below: the target, whatever the size.
	setup.playerTarget = 24;
	CHECK(bots(16) == 15);
	CHECK(bots(32) == 23 && maxPlayers(32) == 24);
	CHECK(bots(64) == 23 && maxPlayers(64) == 24);
	// The page's maximum is only raised, never lowered.
	setup.maxPlayers = 64;
	CHECK(bots(32) == 23 && maxPlayers(32) == 64);
	setup.maxPlayers = 16;
	// Just you: no bots.
	setup.playerTarget = 1;
	CHECK(bots(16) == 0 && bots(64) == 0 && maxPlayers(64) == 16);
	// An unknown size caps nothing.
	setup.playerTarget = 40;
	CHECK(bots(0) == 39);

	// Without MaxBotsIncludeHumans the target counts the bots alone, still
	// with room for you on the map.
	setup.botsIncludeHumans = false;
	setup.playerTarget = 24;
	CHECK(bots(16) == 15 && bots(32) == 24 && bots(64) == 24);
	CHECK(maxPlayers(32) == 25);
	setup.playerTarget = 64;
	CHECK(bots(64) == 63 && maxPlayers(64) == 64);
	CHECK(bots(0) == 64);
}

// The target's setter and getter (1..64, saved by name) and the setup it
// feeds: only with the option on and only for the singleplayer page's
// startServer (setSingleplayStarting); otherwise retail's.
TEST(MenuBindings_SingleplayBotCountSetup)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	bindings.setMaps({{"Belgrade", "gpm_sp", 16}, {"Camp_Gibraltar_Coop", "gpm_sp", 32}});
	avm1::Interpreter vm;
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };

	CHECK(bindings.singleplayPlayers() == menu::MenuBindings::kSingleplayPlayersDefault);
	bindings.setSingleplayPlayers(24);
	CHECK(bindings.singleplayPlayers() == 24);
	CHECK(bindings.setting("GeneralSettings.SingleplayBotCount", 0) == 24);
	bindings.setSingleplayPlayers(0);
	CHECK(bindings.singleplayPlayers() == 1);
	bindings.setSingleplayPlayers(200);
	CHECK(bindings.singleplayPlayers() == 64);
	bindings.setSingleplayPlayers(24);

	// The page's own settings at startServer.
	call(vm, natives, "dice.bf2.GeneralSettings", "setMaxBots", {avm1::Value(16)});
	call(vm, natives, "dice.bf2.ServerSettings", "setMaxPlayers", {avm1::Value(16)});
	call(vm, natives, "dice.bf2.Multiplay", "setFilterGameMode", {avm1::Value("gpm_sp")});
	call(vm, natives, "dice.bf2.Multiplay", "addMapIndexToMapList", {avm1::Value(1)});
	call(vm, natives, "dice.bf2.Multiplay", "addMapIndexToMapList", {avm1::Value(0)});

	// Off (unset): retail.
	bindings.setSingleplayStarting(true);
	CHECK(bindings.gameSetup().playerTarget == 0);
	bool on = false;
	bindings.singleplayBotCount = [&on] { return on; };
	CHECK(bindings.gameSetup().playerTarget == 0);
	// On, but not the singleplayer page's start (the create-server page).
	on = true;
	bindings.setSingleplayStarting(false);
	CHECK(bindings.gameSetup().playerTarget == 0);
	// On, from the page: the target, each map's count from its own size.
	bindings.setSingleplayStarting(true);
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "createServer")));
	bindings.setSingleplayStarting(false);
	CHECK(started && started->playerTarget == 24 && started->bots == 16 && started->maps.size() == 2);
	if (started && started->maps.size() == 2) {
		CHECK(menu::playersForMap(*started, started->maps[0].size).bots == 23); // the 32
		CHECK(menu::playersForMap(*started, started->maps[1].size).bots == 15); // the 16
	}
}

// The shipped menu after an offline login, drawn with the engine's fonts:
// the frames carry text, and a frame drawn twice is the same. With
// $BF2142_MENU_BENCH set, prints the time Player::frame() takes.
TEST(MenuBindings_FrameText)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	CHECK(menu.load(gameDir, true));
	menu.run(3);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(2);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(2);
	CHECK(menu.click("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0"));
	CHECK(menu.click("login.btnLogin"));
	menu.run(5);
	CHECK(bindings.soldierName() == "tester");

	// A digest of a frame's batches (FNV-1a over textures and vertices).
	const auto digest = [](const MenuFrame& frame, size_t& textQuads) {
		uint64_t h = 1469598103934665603ull;
		const auto mix = [&h](const void* p, size_t n) {
			for (size_t i = 0; i < n; ++i) {
				h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
			}
		};
		textQuads = 0;
		for (const MenuBatch& b : frame.batches) {
			mix(b.texture.data(), b.texture.size());
			mix(b.vertices.data(), b.vertices.size() * sizeof(MenuVertex));
			if (b.texture.rfind("Fonts/", 0) == 0) {
				textQuads += b.vertices.size() / 6;
			}
		}
		return h;
	};
	size_t quads = 0, quadsAgain = 0;
	const uint64_t first = digest(menu.player.frame(), quads);
	const uint64_t again = digest(menu.player.frame(), quadsAgain);
	CHECK(quads > 100);
	CHECK(first == again && quads == quadsAgain);
	if (std::getenv("BF2142_MENU_BENCH")) {
		const int frames = 300;
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < frames; ++i) {
			menu.player.frame();
		}
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::fprintf(stderr, "menu frame: %.3f ms (%zu text quads, digest %016llx)\n", ms / frames, quads,
			static_cast<unsigned long long>(first));
	}
}

// The shipped menu: offline login, the singleplayer page's instant action.
TEST(MenuBindings_InstantAction)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	std::vector<menu::MenuMap> maps;
	maps.push_back({"Belgrade", "gpm_sp", 16});
	for (int i = 1; i <= 24; ++i) maps.push_back({"Map" + std::to_string(i), "gpm_sp", 16});
	bindings.setMaps(maps);
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	CHECK(menu.load(gameDir));
	menu.run(3);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(2);
	// "No internet connection": OK plays offline.
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(2);
	CHECK(bindings.offlineMode());
	CHECK(menu.click("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0"));
	CHECK(menu.click("login.btnLogin"));
	menu.run(5);
	CHECK(bindings.soldierName() == "tester");

	CHECK(menu.click("FlashMenu.btnSingleplay"));
	menu.run(3);
	const std::string rows = "singleplay.mc_singleplayer.mcMapsAvailable.m_mcContainer.contents.holder_list.holder_list.";
	CHECK(menu.text(rows + "row0.cell0.text") == "Belgrade - 16");
	// The shipped scroll pane requires Mouse.onMouseWheel(delta, target).
	bool hovered = false;
	for (const auto& c : menu.player.clickables()) {
		if (c.target.find("mcMapsAvailable") != std::string::npos && c.target.find("row0") != std::string::npos) {
			menu.player.mouseMove(c.x + c.width / 2, c.y + c.height / 2);
			hovered = true;
			break;
		}
	}
	CHECK(hovered);
	menu.player.mouseWheel(-3);
	menu.run(0.2);

	CHECK(menu.text(rows + "row0.cell0.text") != "Belgrade - 16");
	// The scroll bar's thumb follows: a fraction of its track, not pinned to the bottom
	// (the list's scroll natives answer the position as a fraction of the scrollable rows).
	const std::string pane = "singleplay.mc_singleplayer.mcMapsAvailable.";
	const auto thumb = [&] {
		const double top = std::stod(menu.text(pane + "m_dragTop")), length = std::stod(menu.text(pane + "iScrollableLength"));
		return (std::stod(menu.text(pane + "m_mcScrollVertical.slider._y")) - top) / length;
	};
	const double scrolled = thumb();
	CHECK(scrolled > 0.0 && scrolled < 0.5); // 3 rows of 25 (about 12 shown)
	menu.player.mouseWheel(30);
	menu.run(0.2);
	CHECK(menu.text(rows + "row0.cell0.text") == "Belgrade - 16");
	CHECK(thumb() == 0.0);
	std::fprintf(stderr, "scrollbar thumb after 3 rows: %.3f, back at the top: %.3f\n", scrolled, thumb());
	// Dragging the thumb scrolls too. The rows' clip lies above the scroll
	// bar under a setMask(): the press must reach the thumb, not a row.
	std::optional<Player::Clickable> slider;
	for (const auto& c : menu.player.clickables()) {
		if (c.target == "_level0." + pane + "m_mcScrollVertical.slider") {
			slider = c;
		}
	}
	CHECK(slider.has_value());
	if (slider) {
		const float x = slider->x + slider->width / 2, y = slider->y + slider->height / 2;
		menu.player.mouseMove(x, y);
		menu.player.mouseDown();
		for (int k = 1; k <= 4; ++k) {
			menu.run(0.05);
			menu.player.mouseMove(x, y + k * 10);
		}
		menu.run(0.1);
		CHECK(menu.text(rows + "row0.cell0.text") != "Belgrade - 16");
		const double dragged = thumb();
		CHECK(dragged > 0.0 && dragged < 1.0);
		// Released, the thumb no longer follows the mouse.
		menu.player.mouseUp();
		menu.run(0.1);
		menu.player.mouseMove(x, y + 80);
		menu.run(0.2);
		CHECK(thumb() == dragged);
		std::fprintf(stderr, "scrollbar thumb after a 40 px drag: %.3f\n", dragged);
	}
	CHECK(menu.click(rows + "row0"));
	CHECK(menu.click("singleplay.mc_singleplayer.btnInstantAction"));
	menu.run(1);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(1);
	CHECK(started && !started->maps.empty());
	if (started && !started->maps.empty()) {
		// Instant Action chooses a random available map.
		CHECK(std::any_of(maps.begin(), maps.end(), [&](const auto& map) { return map.level == started->maps[0].level; }));
		CHECK(started->maps[0].gameMode == "gpm_sp" && started->maps[0].size == 16);
	}
	if (started) {
		CHECK(started->bots == 16 && started->botsIncludeHumans && started->ticketRatio == 200 && started->spawnTime == 15);
		CHECK(started->friendlyFire == true); // the page's setFriendlyFire(true)
	}
	bool disconnected = false;
	bindings.onDisconnect = [&] { disconnected = true; };
	const auto chosenBefore = menu.player.natives().listRows("mapListChosen").size();
	menu::updateMenuGameState(menu.player, bindings, true);
	menu.run(2);
	CHECK(menu.player.natives().listRows("mapListChosen").size() == chosenBefore);
	CHECK(!menu.click("singleplay.mc_singleplayer.btnInstantAction"));
	CHECK(!menu.click("singleplay.mc_singleplayer.btnStartPlaylist"));
	CHECK(menu.click("singleplay.mc_singleplayer.btnDisconnect2"));
	menu.run(1);
	CHECK(disconnected);
	disconnected = false;
	CHECK(menu.click("singleplay.mc_singleplayer.btnDisconnect"));
	menu.run(1);
	CHECK(disconnected);
	menu::updateMenuGameState(menu.player, bindings, false);
	menu.run(1);
	CHECK(menu.click("singleplay.mc_singleplayer.btnInstantAction"));
	CHECK(!menu.click("singleplay.mc_singleplayer.btnDisconnect2"));
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// --menu with +level: startLevel starts the installed spelling of the
// level in its mode at the nearest size, the profile's settings with the
// command line's bots, skill and time limit over them; a level or a mode
// that isn't installed starts nothing.
TEST(MenuBindings_StartLevel)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	bindings.setMaps({{"Cerbere_Landing", "gpm_sp", 16}, {"Cerbere_Landing", "gpm_sp", 32}, {"Cerbere_Landing", "gpm_cq", 64},
		{"Minsk", "gpm_ti", 48}});
	avm1::Interpreter vm;
	call(vm, natives, "dice.bf2.GeneralSettings", "setMaxBots", {avm1::Value(8)});
	call(vm, natives, "dice.bf2.GeneralSettings", "setBotSkill", {avm1::Value(0.25)});
	call(vm, natives, "dice.bf2.ServerSettings", "setTicketRatio", {avm1::Value(150)});

	menu::MenuBindings::LevelStart start;
	start.map = {"nowhere", "gpm_cq", 16};
	CHECK(!bindings.startLevel(start));
	start.map = {"cerbere_landing", "gpm_ti", 16};
	CHECK(!bindings.startLevel(start));
	CHECK(!started);

	// The profile's settings: MaxBots counts the player.
	start.map = {"cerbere_landing", "GPM_SP", 20};
	CHECK(bindings.startLevel(start));
	CHECK(started && started->maps.size() == 1);
	if (started && started->maps.size() == 1) {
		CHECK(started->maps[0].level == "Cerbere_Landing" && started->maps[0].gameMode == "gpm_sp" && started->maps[0].size == 16);
		CHECK(started->bots == 8 && started->botsIncludeHumans && started->botSkill == 0.25f && started->ticketRatio == 150);
		CHECK(menu::playersForMap(*started, 16).bots == 7);
		CHECK(!started->botsGiven && !started->botSkillGiven); // the AI scripts may override them
	}

	// The command line's: that many bots, its skill and time limit.
	started.reset();
	start.map = {"Cerbere_Landing", "gpm_sp", 28};
	start.bots = 40;
	start.botSkill = 0.75f;
	start.timeLimit = 600;
	CHECK(bindings.startLevel(start));
	if (started && started->maps.size() == 1) {
		CHECK(started->maps[0].size == 32);
		const menu::MapPlayers players = menu::playersForMap(*started, 32);
		CHECK(players.bots == 40 && players.maxPlayers >= 41);
		CHECK(started->botSkill == 0.75f && started->timeLimit == 600);
		CHECK(started->botsGiven && started->botSkillGiven);
	}
	start.bots = 0;
	CHECK(bindings.startLevel(start));
	CHECK(started && menu::playersForMap(*started, 32).bots == 0);
}

// The shipped menu for a direct start: the game logs in on the login page
// (offline, the account's first soldier), opens the singleplayer page, and
// the level it starts is the menu's game: DISCONNECT where instant action
// was, and leaving the game gives the page back.
TEST(MenuBindings_DirectStartSignIn)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	bindings.setMaps({{"Belgrade", "gpm_sp", 16}, {"Cerbere_Landing", "gpm_sp", 16}});
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	CHECK(menu.load(gameDir));
	CHECK(bindings.defaultLoginName().empty());
	CHECK(menu::signInForDirectStart(menu.player, bindings, "Tester"));
	CHECK(bindings.loggedIn() && bindings.offlineMode() && bindings.soldierName() == "Tester");
	CHECK(bindings.defaultLoginName() == "Tester");
	CHECK(menu::showSingleplayPage(menu.player));

	menu::MenuBindings::LevelStart start;
	start.map = {"cerbere_landing", "gpm_sp", 16};
	start.bots = 5;
	CHECK(bindings.startLevel(start));
	CHECK(started && !started->maps.empty() && started->maps[0].level == "Cerbere_Landing");
	CHECK(started && !started->friendlyFire); // the page's script hasn't run its setFriendlyFire
	menu::updateMenuGameState(menu.player, bindings, true);
	menu.run(1);
	CHECK(!menu.click("singleplay.mc_singleplayer.btnInstantAction"));
	bool disconnected = false;
	bindings.onDisconnect = [&] { disconnected = true; };
	CHECK(menu.click("singleplay.mc_singleplayer.btnDisconnect"));
	menu.run(1);
	CHECK(disconnected);
	menu::updateMenuGameState(menu.player, bindings, false);
	menu.run(1);
	CHECK(menu.click("singleplay.mc_singleplayer.btnInstantAction"));
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// enhanced.singleplayBotCount on the shipped singleplayer page: off, the
// page is retail's (no slider, 16 players); on, a MAX PLAYERS slider
// beside the bot skill, dragged with the mouse, whose target the playlist
// and instant action start with; off again, the page is retail's again.
TEST(MenuBindings_SingleplayBotCountPage)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	bindings.setMaps({{"Belgrade", "gpm_sp", 16}, {"Suez_Canal", "gpm_sp", 32}});
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&started](const menu::GameSetup& setup) { started = setup; };
	bool on = false;
	bindings.singleplayBotCount = [&on] { return on; };
	menu.player.setTickHook([&bindings](Player& player) { menu::updateSingleplayBotCount(player, bindings); });
	CHECK(menu.load(gameDir));
	menu.run(3);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(2);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(2);
	CHECK(menu.click("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0"));
	CHECK(menu.click("login.btnLogin"));
	menu.run(5);
	CHECK(menu.click("FlashMenu.btnSingleplay"));
	menu.run(3);
	const std::string page = "singleplay.mc_singleplayer";
	const auto shown = [&] { return menu.player.evaluate(page + ".mcBotCount").isObject(); };
	const auto thumb = [&]() -> std::optional<Player::Clickable> {
		for (const auto& c : menu.player.clickables()) {
			if (c.target == "_level0." + page + ".mcBotCount.mcSliderContainer.mcSlider") {
				return c;
			}
		}
		return std::nullopt;
	};
	avm1::Interpreter& vm = *menu.player.interpreter();
	CHECK(!shown());
	CHECK(!thumb());

	on = true;
	menu.run(0.1);
	CHECK(shown());
	CHECK(menu.text(page + ".mcBotCountNumber.m_mcLabel.labelTextField.text") == "16");
	// Beside the bot skill: on its slider's line, right of it.
	std::optional<Player::Clickable> skill;
	for (const auto& c : menu.player.clickables()) {
		if (c.target == "_level0." + page + ".mcBotSkill.mcSliderContainer.mcSlider") {
			skill = c;
		}
	}
	const std::optional<Player::Clickable> before = thumb();
	CHECK(skill && before && std::fabs(before->y - skill->y) < 1 && before->x > skill->x + 150);

	// Dragged to the right end with the mouse: 64 players.
	if (before) {
		const float x = before->x + before->width / 2, y = before->y + before->height / 2;
		menu.player.mouseMove(x, y);
		menu.player.mouseDown();
		for (int k = 1; k <= 8; ++k) {
			menu.run(0.05);
			menu.player.mouseMove(x + k * 40, y);
		}
		menu.run(1);
		menu.player.mouseUp();
		menu.run(0.1);
	}
	CHECK(bindings.singleplayPlayers() == 64);
	CHECK(menu.text(page + ".mcBotCountNumber.m_mcLabel.labelTextField.text") == "64");
	// Set as the page sets its sliders: 24.
	const avm1::Value slider = menu.player.evaluate(page + ".mcBotCount");
	vm.callMember(slider, "setPercent", {avm1::Value(23.0 / 63.0)});
	vm.callMember(menu.player.evaluate(page), "adjustBotCount", {});
	CHECK(bindings.singleplayPlayers() == 24);
	CHECK(menu.text(page + ".mcBotCountNumber.m_mcLabel.labelTextField.text") == "24");

	// START PLAYLIST with the 32 map: the target goes with the game.
	vm.callMember(menu.player.evaluate(page), "addMap", {avm1::Value(1)});
	menu.run(0.5);
	CHECK(menu.click(page + ".btnStartPlaylist"));
	menu.run(1);
	CHECK(started && started->playerTarget == 24 && !started->maps.empty());
	if (started && !started->maps.empty()) {
		CHECK(started->maps[0].level == "Suez_Canal" && menu::playersForMap(*started, started->maps[0].size).bots == 23);
	}
	// The create-server page's createServer, outside the page's start: retail.
	CHECK(bindings.gameSetup().playerTarget == 0);
	// Instant action (through the page's startServer too).
	started.reset();
	CHECK(menu.click(page + ".btnInstantAction"));
	menu.run(1);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(1);
	CHECK(started && started->playerTarget == 24);

	// Off again: the slider goes and the page starts as retail's.
	on = false;
	menu.run(0.1);
	CHECK(!shown());
	CHECK(!thumb());
	started.reset();
	vm.callMember(menu.player.evaluate(page), "addMap", {avm1::Value(1)});
	menu.run(0.5);
	CHECK(menu.click(page + ".btnStartPlaylist"));
	menu.run(1);
	CHECK(started && started->playerTarget == 0 && started->bots == 16 && started->maxPlayers == 16);
	for (const std::string& e : menu.player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(menu.player.scriptErrors().empty());
}

// The controls page: keys shown by the engine's input number, and a key
// pressed bound in a slot.
TEST(MenuBindings_Controls)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	input::ControlMaps controls;
	input::ControlMaps::Map& infantry = controls.create(input::ControlMaps::kInfantry);
	infantry["c_PIThrottle"] = {{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_W", 1},
		{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_S", -1}};
	infantry["c_PIFire"] = {{input::Binding::Kind::Button, "IDFMouse", "IDButton_0"}};
	bindings.setControls(&controls);
	avm1::Interpreter vm;
	call(vm, natives, "dice.bf2.ControlSettings", "setActiveControlMap", {avm1::Value("0")});
	const double throttle = input::inputNumber("c_PIThrottle"), fire = input::inputNumber("c_PIFire");
	CHECK(throttle == 3);
	const auto shown = [&](double id, bool secondary, bool negative) {
		return vm.toString(call(vm, natives, "dice.bf2.ControlSettings", "getMappedString",
			{avm1::Value(id), avm1::Value(secondary), avm1::Value(negative)}));
	};
	CHECK(shown(throttle, false, false) == "W");
	CHECK(shown(throttle, false, true) == "S");
	CHECK(shown(fire, false, false) == "Mouse 1");
	CHECK(shown(fire, true, false).empty());
	// Q pressed, then bound as fire's secondary.
	bindings.setLastInput("IDKey_Q");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ControlSettings", "mapInput",
		{avm1::Value(fire), avm1::Value(true), avm1::Value(false), avm1::Value(false)})) == 0); // 0: bound
	CHECK(shown(fire, true, false) == "Q");
	CHECK(controls.pressed(input::ControlMaps::kInfantry, "c_PIFire",
		[](const std::string& control) { return control == "IDKey_Q"; }));
	// A gamepad's button as fire's secondary, its stick pushed up (negative)
	// as throttle's forward: an inverted axis mapping.
	bindings.setLastInput("IDFGameController_0", "IDButton_5", 1);
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ControlSettings", "mapInput",
		{avm1::Value(fire), avm1::Value(true), avm1::Value(false), avm1::Value(false)})) == 0); // 0: bound
	CHECK(shown(fire, true, false) == "Joy Button 5");
	bindings.setLastInput("IDFGameController_0", "IDAxis_1", -1);
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ControlSettings", "mapInput",
		{avm1::Value(throttle), avm1::Value(true), avm1::Value(false), avm1::Value(false)})) == 0);
	const input::Binding* axis = controls.binding(input::ControlMaps::kInfantry, "c_PIThrottle", 1, 1);
	CHECK(axis && axis->kind == input::Binding::Kind::Axis && axis->sign == -1 && axis->device == "IDFGameController_0");
	CHECK(shown(throttle, true, false) == "Joy Axis 1");
	CHECK(shown(throttle, false, false) == "W"); // the primary kept
	// With the game's strings: the localized CONTROLLER_ key.
	natives.setLocalizer([](const std::string& key) {
		return key == "CONTROLLER_IDFGameController_IDButton_5" ? std::string("Joy Button 5 (loc)") : key;
	});
	CHECK(shown(fire, true, false) == "Joy Button 5 (loc)");

	// A key another input has (W, the throttle's): error 1, nothing bound
	// until forceSetLastInput, which takes it off the throttle. The prompt
	// names the throttle as the original's table does.
	natives.setLocalizer([](const std::string& key) { return key == "HEADER_forward" ? std::string("Forward") : key; });
	bindings.setLastInput("IDKey_W");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ControlSettings", "mapInput",
		{avm1::Value(fire), avm1::Value(false), avm1::Value(false), avm1::Value(false)})) == 1);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ControlSettings", "getLastDuplicateInput")) == "Forward");
	CHECK(shown(fire, false, false) == "Mouse 1");
	call(vm, natives, "dice.bf2.ControlSettings", "forceSetLastInput");
	CHECK(shown(fire, false, false) == "W");
	CHECK(shown(throttle, false, false).empty());
	CHECK(menu::MenuBindings::controlHeader(input::ControlMaps::kInfantry, "c_PIThrottle", true) == "HEADER_backwark");

	// The game map (5) numbers its inputs as c_GI: 55 the scoreboard.
	input::ControlMaps::Map& game = controls.create(input::ControlMaps::kGame);
	game["c_GIShowScoreboard"] = {{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_Tab", 1}};
	call(vm, natives, "dice.bf2.ControlSettings", "setActiveControlMap", {avm1::Value("5")});
	CHECK(shown(55, false, false) == "Tab");
	CHECK(menu::MenuBindings::controlHeader(input::ControlMaps::kGame, "c_GIShowScoreboard", false) == "HEADER_scoreboard");
}

// The alternate sprint on forward's key (1000, a double tap): never the
// duplicate the page asks about (0x00683a26), gone when forward loses the
// key (0x00693a7e), back when forward gets one (0x00693bc3).
TEST(MenuBindings_ForwardAndAltSprint)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	input::ControlMaps controls;
	const std::string infantry = input::ControlMaps::kInfantry;
	input::ControlMaps::Map& map = controls.create(infantry);
	map["c_PIThrottle"] = {{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_W", 1},
		{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_S", -1}};
	map["c_PIAltSprint"] = {{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_W", 1, false}};
	map["c_PIAltSprint"][0].doubleTap = true;
	map["c_PIFire"] = {{input::Binding::Kind::Button, "IDFMouse", "IDButton_0"}};
	bindings.setControls(&controls);
	natives.setLocalizer([](const std::string& key) { return key; });
	avm1::Interpreter vm;
	call(vm, natives, "dice.bf2.ControlSettings", "setActiveControlMap", {avm1::Value("0")});
	const double throttle = input::inputNumber("c_PIThrottle"), fire = input::inputNumber("c_PIFire");
	const auto mapInput = [&](double id, bool negative, const char* key) {
		bindings.setLastInput(key);
		return vm.toNumber(call(vm, natives, "dice.bf2.ControlSettings", "mapInput",
			{avm1::Value(id), avm1::Value(false), avm1::Value(negative), avm1::Value(false)}));
	};
	const auto force = [&] { call(vm, natives, "dice.bf2.ControlSettings", "forceSetLastInput"); };
	const auto alt = [&] { return controls.binding(infantry, "c_PIAltSprint", 0, 1); };
	// W again: no question.
	CHECK(mapInput(throttle, false, "IDKey_W") == 0);
	CHECK(alt() && alt()->control == "IDKey_W" && alt()->doubleTap);
	// Fire on W: the question names forward, and both lose the key.
	CHECK(mapInput(fire, false, "IDKey_W") == 1);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ControlSettings", "getLastDuplicateInput")) == "HEADER_forward");
	CHECK(alt() != nullptr);
	force();
	CHECK(!controls.binding(infantry, "c_PIThrottle", 0, 1) && !alt());
	// Forward on another key brings it back there.
	CHECK(mapInput(throttle, false, "IDKey_T") == 0);
	CHECK(alt() && alt()->control == "IDKey_T" && alt()->doubleTap);
	// Backward's key taken leaves it alone.
	CHECK(mapInput(fire, false, "IDKey_S") == 1);
	force();
	CHECK(alt() && alt()->control == "IDKey_T");
	// A profile with 10000 on forward's key: binding forward to
	// its own key asks once, then the double tap is back.
	map["c_PIThrottle"][0].control = "IDKey_W";
	map["c_PIAltSprint"] = {{input::Binding::Kind::Key, "IDFKeyboard", "IDKey_W", 1, false}};
	CHECK(mapInput(throttle, false, "IDKey_W") == 1);
	force();
	CHECK(alt() && alt()->control == "IDKey_W" && alt()->doubleTap);
	CHECK(controls.script().find("c_PIAltSprint IDFKeyboard IDKey_W 1000 0") != std::string::npos);
	// By way of a free key it doesn't ask.
	map["c_PIAltSprint"][0].doubleTap = false;
	CHECK(mapInput(throttle, false, "IDKey_Up") == 0 && mapInput(throttle, false, "IDKey_W") == 0);
	CHECK(alt() && alt()->control == "IDKey_W" && alt()->doubleTap);
}

// The audio page's radios (0x100108c0, 0x100109c0): the provider and the
// sound quality by name, what the page set coming back.
TEST(MenuBindings_AudioRadios)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	avm1::Interpreter vm;
	const auto get = [&](const char* member) { return vm.toString(call(vm, natives, "dice.bf2.AudioSettings", member)); };
	CHECK(get("getSelectedProvider") == "software" && get("getSelectedSoundQuality") == "Medium");
	call(vm, natives, "dice.bf2.AudioSettings", "setProvider", {avm1::Value("Hardware")});
	call(vm, natives, "dice.bf2.AudioSettings", "setSoundQuality", {avm1::Value("UltraHigh")});
	CHECK(get("getSelectedProvider") == "hardware" && get("getSelectedSoundQuality") == "UltraHigh");
}

// A slider's value is its m_percent, a Number object (the Slider class's
// update makes one): the setters take it as the number it holds, so the
// audio page's volumes reach the profile's Audio.con when applied.
TEST(MenuBindings_SliderNumberObjects)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	menu::SettingsObjects objects;
	bindings.setSettingsObjects(&objects);
	avm1::Interpreter vm;
	const auto number = [&](double v) {
		return avm1::Value(vm.construct(vm.getMember(avm1::Value(vm.global()), "Number"), {avm1::Value(v)}));
	};
	CHECK(number(0.25).isObject());
	call(vm, natives, "dice.bf2.AudioSettings", "setEffectsVolume", {number(0.25)});
	call(vm, natives, "dice.bf2.AudioSettings", "setMusicVolume", {number(0.5)});
	call(vm, natives, "dice.bf2.AudioSettings", "apply");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.AudioSettings", "getEffectsVolume")) == 0.25);
	CHECK(objects.get("AudioSettings.EffectsVolume") == "0.25");
	CHECK(objects.get("AudioSettings.MusicVolume") == "0.5");
	CHECK(objects.audioScript().find("AudioSettings.setEffectsVolume 0.25") != std::string::npos);
	CHECK(bindings.setting("AudioSettings.MusicVolume", 1) == 0.5);
}

// The audio page's RESET TO DEFAULT (0x10010a60) applies what it reset
// as its apply does (0x10010bd0: apply(1), the profile saved), so the
// defaults reach Audio.con; the general and video pages' resets
// (0x100549b0, 0x1005b9d0) only reset the page.
TEST(MenuBindings_AudioResetApplies)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	menu::SettingsObjects objects;
	bindings.setSettingsObjects(&objects);
	avm1::Interpreter vm;
	call(vm, natives, "dice.bf2.AudioSettings", "setEffectsVolume", {avm1::Value(0.25)});
	call(vm, natives, "dice.bf2.AudioSettings", "apply");
	CHECK(objects.get("AudioSettings.EffectsVolume") == "0.25");
	CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.AudioSettings", "reset")));
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.AudioSettings", "getEffectsVolume")) == 1);
	CHECK(objects.get("AudioSettings.EffectsVolume") == "1");
	CHECK(bindings.setting("AudioSettings.EffectsVolume", 0) == 1);
	// The video page's reset leaves the applied values until its apply.
	call(vm, natives, "dice.bf2.VideoSettings", "setViewDistanceScale", {avm1::Value(0.5)});
	call(vm, natives, "dice.bf2.VideoSettings", "apply");
	call(vm, natives, "dice.bf2.VideoSettings", "reset");
	CHECK(objects.get("VideoSettings.ViewDistanceScale") == "0.5");
}

// The controls page's mouse settings are the active map's (0x00497fa0 ..
// 0x00498080): they reach the map's ControlMap lines in Controls.con.
TEST(MenuBindings_MouseSettingsOnTheMap)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	input::ControlMaps controls;
	controls.create(input::ControlMaps::kInfantry);
	controls.create(input::ControlMaps::kAir);
	bindings.setControls(&controls);
	avm1::Interpreter vm;
	const auto cs = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.ControlSettings", member, std::move(args));
	};
	cs("setActiveControlMap", {avm1::Value("0")});
	CHECK(vm.toNumber(cs("getMouseSensitivity")) == 1);
	cs("setMouseSensitivity", {avm1::Value(2.5)});
	cs("setMouseYAWFactor", {avm1::Value(2)});
	cs("setInvertMouse", {avm1::Value(true)});
	cs("setMouseSensitivity", {avm1::Value(25)}); // 0..10 (0x006802a0)
	CHECK(vm.toNumber(cs("getMouseSensitivity")) == 10);
	cs("setMouseSensitivity", {avm1::Value(2.5)});
	CHECK(vm.toNumber(cs("getMouseSensitivity")) == 2.5 && avm1::toBoolean(cs("getInvertMouse")));
	const input::ControlMaps::MapSettings foot = controls.settingsOf(input::ControlMaps::kInfantry);
	CHECK(foot.mouseSensitivity == 2.5f && foot.yawFactor == 2 && foot.pitchFactor == 1 && foot.invertMouse);
	// The aircraft's map keeps its own.
	cs("setActiveControlMap", {avm1::Value("2")});
	CHECK(vm.toNumber(cs("getMouseSensitivity")) == 1 && !avm1::toBoolean(cs("getInvertMouse")));
	const std::string script = controls.script();
	CHECK(script.find("ControlMap.mouseSensitivity 2.5") != std::string::npos);
	CHECK(script.find("ControlMap.invertMouse 1") != std::string::npos);
	CHECK(script.find("ControlMap.setYawFactor 2") != std::string::npos);
	// The page's RESET TO DEFAULT (ControlSettings.reset, 0x10016490) is
	// resetDefault's code: the game's controls again.
	menu::SettingsObjects objects;
	menu::LocalProfileManager profiles(objects);
	bindings.setLocalProfiles(&profiles);
	int resets = 0;
	profiles.onResetControls = [&] { ++resets; };
	cs("reset");
	CHECK(resets == 1);
	cs("resetDefault");
	CHECK(resets == 2);
}

// The video page's presets (0x1005ba10 -> 0x00497200 -> RendDX9
// 0x1000f780): the scheme sets the qualities, the display mode, the
// antialiasing, the view distance and bloom; custom (3) leaves them.
TEST(MenuBindings_VideoPresets)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	bindings.setDisplayModes({"800x600@60Hz", "1024x768@60Hz", "1024x768@75Hz", "1280x720@60Hz"});
	bindings.setAntialiasingModes({"Off", "2Samples", "4Samples"});
	avm1::Interpreter vm;
	const auto video = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.VideoSettings", member, std::move(args));
	};
	const auto qualities = [&] {
		std::string q;
		for (const char* name : {"getTerrainQuality", "getGeometryQuality", "getLightingQuality", "getDynamicLightingQuality",
				 "getDynamicShadowsQuality", "getEffectsQuality", "getTextureQuality", "getTextureFilteringQuality"}) {
			q += std::to_string(static_cast<int>(vm.toNumber(video(name))));
		}
		return q;
	};
	video("setVideoOptionScheme", {avm1::Value(0)});
	CHECK(qualities() == "11100121");
	CHECK(vm.toString(video("getResolution")) == "800x600@60Hz");
	CHECK(vm.toString(video("getAntialiasing")) == "Off");
	CHECK(std::fabs(vm.toNumber(video("getViewDistanceScale")) - 0.75) < 1e-6);
	CHECK(!avm1::toBoolean(video("getBloomEnabled")));
	CHECK(vm.toNumber(video("getVideoOptionScheme")) == 0);
	video("setVideoOptionScheme", {avm1::Value(1)});
	CHECK(qualities() == "22222232");
	CHECK(avm1::toBoolean(video("getBloomEnabled")));
	video("setVideoOptionScheme", {avm1::Value(2)});
	CHECK(qualities() == "33333333");
	CHECK(vm.toString(video("getResolution")) == "1024x768@60Hz");
	CHECK(vm.toString(video("getAntialiasing")) == "2Samples");
	CHECK(vm.toNumber(video("getViewDistanceScale")) == 1);
	// Custom: the page's own values stay.
	video("setTerrainQuality", {avm1::Value(1)});
	video("setVideoOptionScheme", {avm1::Value(3)});
	CHECK(qualities() == "13333333");
	CHECK(vm.toNumber(video("getVideoOptionScheme")) == 3);
}

// SwiffHost's and MenuTeamManager's console objects (credits.con,
// gameModes.con, menuTeams.con) and the credits roll's slots: 40 lines 20 px
// apart from the stage's bottom, moving up at the speed (twips a second,
// 500..4000), recycled at the top and looping.
TEST(MenuBindings_MenuHostAndCredits)
{
	Console console;
	ui::CreditsScroller scroller;
	menu::MenuHost host;
	host.scroller = &scroller;
	menu::registerMenuHostConsole(console, host);
	std::string out;
	for (const char* line : {"swiffHost.setScrollFadeSpeed 200", "swiffHost.setScrollSpeed 800",
			 "swiffHost.setScrollerRect 200 195 1000 648", "swiffHost.addCredit \"DIGITAL ILLUSIONS CE\" 2",
			 "swiffHost.addCredit \"\" 0", "swiffHost.addCredit \"CREDITS_DICE_producer\" 1", "swiffHost.addGameMode \"gpm_cq\" \"Conquest\"",
			 "MenuTeamManager.addTeam \"EU\" \"objects/kits/eu\"", "MenuTeamManager.addKit \"EU_Recon.con\"",
			 "swiffHost.addAward 0 105 2 7"}) {
		CHECK(console.execute(line, out, ConsoleAccess::Anyone) != ConsoleResult::Error);
	}
	CHECK(scroller.credits().size() == 3 && scroller.credits()[2].size == 1 && scroller.fadeSpeed() == 200);
	CHECK(scroller.speed() == 800);
	scroller.setSpeed(100);
	CHECK(scroller.speed() == 500);
	scroller.setSpeed(800);
	CHECK(host.gameModeName("GPM_CQ") == "Conquest" && host.gameModeName("gpm_ti") == "N/A");
	CHECK(host.teams.size() == 1 && host.teams[0].kits.size() == 1 && host.teams[0].path == "objects/kits/eu");
	CHECK(host.awards.size() == 1 && host.awards[0].kind == 1 && host.awards[0].nameKey == "AWARD_NAME_105_2");
	// On: 40 slots from 768 px, 20 px apart, lines in turn (3 lines loop).
	scroller.enable(true);
	CHECK(scroller.slots().size() == 40 && scroller.slots()[0].y == 15360 && scroller.slots()[1].y == 15760);
	CHECK(scroller.slots()[3].line == 0 && scroller.slots()[4].line == 1);
	// 20 s at 800 twips a second: 16000 twips up; the first slots gone.
	for (int i = 0; i < 200; ++i) {
		scroller.addTime(0.1);
	}
	CHECK(scroller.slots().size() == 40 && scroller.slots()[0].y >= -400 && scroller.slots()[0].y < 0);
	CHECK(std::fabs(scroller.slots()[1].y - scroller.slots()[0].y - 400) < 0.01f);
	CHECK(scroller.slots().back().line == (scroller.slots().front().line + 39) % 3);
	scroller.enable(false);
	CHECK(scroller.slots().empty());
}

// The favourites (Multiplay, GeneralSettings' list): a listed server's star,
// a server by its address, the quick list's "Favorites" rows, removal,
// and the profile's General.con lines.
TEST(MenuBindings_Favourites)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	menu::SettingsObjects objects;
	bindings.setSettingsObjects(&objects);
	avm1::Interpreter vm;
	const auto mp = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Multiplay", member, std::move(args));
	};
	// The quick list before: Favorites, a gap, Live servers, then the 12.
	natives.call(vm, "dice.bf2.Multiplay", "startBrowse", {});
	bindings.finishJobs();
	mp("isBrowsing");
	auto quick = natives.listRows("serverListQuick");
	CHECK(quick.size() == 15);
	// A listed server's star: added with its name, refused the second time.
	CHECK(avm1::toBoolean(mp("addFavouriteServer", {avm1::Value("10.0.0.3 17569 29900")})));
	CHECK(!avm1::toBoolean(mp("addFavouriteServer", {avm1::Value("10.0.0.3 17569 29900")})));
	CHECK(!avm1::toBoolean(mp("addFavouriteServer", {avm1::Value("10.9.9.9 16567 29900")}))); // not listed
	// By address: a bad one and a duplicate raise the game's messages.
	CHECK(!avm1::toBoolean(mp("validateIp", {avm1::Value("10.0.0.256")})));
	CHECK(!avm1::toBoolean(mp("validateIp", {avm1::Value("10.0.0")})));
	CHECK(avm1::toBoolean(mp("validateIp", {avm1::Value("192.168.1.20")})));
	CHECK(!avm1::toBoolean(mp("addFavourite", {avm1::Value("Mine"), avm1::Value("1.2.3"), avm1::Value(16567)})));
	CHECK(vm.toString(call(vm, natives, "dice.MessageHandler", "getLastText")) == "invalidip");
	CHECK(avm1::toBoolean(mp("addFavourite", {avm1::Value("Mine"), avm1::Value("192.168.1.20"), avm1::Value(16567)})));
	CHECK(!avm1::toBoolean(mp("addFavourite", {avm1::Value("Again"), avm1::Value("192.168.1.20"), avm1::Value(16567)})));
	CHECK(vm.toString(call(vm, natives, "dice.MessageHandler", "getLastText")) == "serveralreadyfavorite");
	const auto favourites = bindings.favouriteServers();
	CHECK(favourites.size() == 2);
	CHECK(favourites.size() == 2 && favourites[0].name == "Fake server 3" && favourites[1].ip == "192.168.1.20");
	// General.con's lines, as the original writes them.
	CHECK(objects.generalScript().find("GeneralSettings.addFavouriteServer \"192.168.1.20\" 16567 \"Mine\" 0") != std::string::npos);
	// The quick list: Favorites, the two, a gap, Live servers, the 12.
	quick = natives.listRows("serverListQuick");
	CHECK(quick.size() == 17);
	CHECK(quick.size() == 17 && quick[1][0] == "Fake server 3" && quick[2][0] == "Mine" && quick[2][1].empty());
	CHECK(natives.listRows("favouriteServers").size() == 2);
	// Joining one by its address uses it like any other server.
	CHECK(avm1::toBoolean(mp("joinServer", {avm1::Value("192.168.1.20 16567 0")})));
	CHECK(bindings.joinedHost() == "192.168.1.20");
	// Removed by "ip port" and by a row's address.
	CHECK(avm1::toBoolean(mp("removeFavourite", {avm1::Value("192.168.1.20 16567")})));
	CHECK(!avm1::toBoolean(mp("removeFavourite", {avm1::Value("192.168.1.20 16567")})));
	CHECK(avm1::toBoolean(mp("removeFavouriteServer", {avm1::Value("10.0.0.3 17569 29900")})));
	CHECK(bindings.favouriteServers().empty() && natives.listRows("serverListQuick").size() == 15);
	CHECK(!avm1::toBoolean(mp("isServerOnline", {avm1::Value("10.0.0.3 17569 29900")})));
	// The in-game HUD's removal (slot 0x190 for the joined server): the
	// lists shown again.
	CHECK(avm1::toBoolean(mp("addFavourite", {avm1::Value("Mine"), avm1::Value("192.168.1.20"), avm1::Value(16567)})));
	CHECK(natives.listRows("serverListQuick").size() == 16);
	CHECK(!bindings.removeFavouriteServer("192.168.1.20", 16568));
	CHECK(bindings.removeFavouriteServer("192.168.1.20", 16567));
	CHECK(bindings.favouriteServers().empty() && natives.listRows("serverListQuick").size() == 15);

	// The history from the profile's file: made a favourite, removed.
	objects.setList("GeneralSettings.ServerHistory", {"\"10.1.1.1\" 16567 \"Old one\" 29901"});
	CHECK(avm1::toBoolean(mp("addHistoryToFavourites", {avm1::Value("10.1.1.1 16567")})));
	CHECK(bindings.favouriteServers().size() == 1 && bindings.favouriteServers()[0].name == "Old one"
		&& bindings.favouriteServers()[0].queryPort == 29901);
	call(vm, natives, "dice.bf2.GeneralSettings", "removeServer", {avm1::Value("10.1.1.1 16567 29901")});
	CHECK(bindings.favouriteServers().empty() && bindings.favouriteServers(true).size() == 1);
	mp("clearHistory");
	CHECK(bindings.favouriteServers(true).empty());

	// The direct IP (GSConnectToIpHost / Port, 17567 unset).
	CHECK(vm.toNumber(mp("getConnectToIpPort")) == 17567);
	mp("setConnectToIpHost", {avm1::Value("192.168.1.30")});
	mp("setConnectToIpPort", {avm1::Value(16568)});
	CHECK(vm.toString(mp("getConnectToIpHost")) == "192.168.1.30" && vm.toNumber(mp("getConnectToIpPort")) == 16568);
	CHECK(objects.userSettingsScript().find("SettingsManager.stringSet GSConnectToIpHost \"192.168.1.30\"") != std::string::npos);

	// The browser's check boxes: bits of the toggle filters (0x4c382).
	CHECK(avm1::toBoolean(mp("getToggleFilter", {avm1::Value(2)})));
	CHECK(!avm1::toBoolean(mp("getToggleFilter", {avm1::Value(1)})));
	mp("setToggleFilter", {avm1::Value(1), avm1::Value(true), avm1::Value("numplayers>0")});
	CHECK(avm1::toBoolean(mp("getToggleFilter", {avm1::Value(1)})));
	mp("setToggleFilter", {avm1::Value(2), avm1::Value(true), avm1::Value("%%")});
	CHECK(!avm1::toBoolean(mp("getToggleFilter", {avm1::Value(2)})));
	CHECK(objects.get("GeneralSettings.ToggleFilters") == std::to_string((0x4c382 | 1) & ~2));
	mp("setJoinPassword", {avm1::Value("secret")});
	CHECK(vm.toString(mp("getJoinPassword")) == "secret");
}

// The map list's own natives, the current game, Singleplay, Cursor and
// Logic's small ones, the settings resets.
TEST(MenuBindings_OfflineNatives)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	bindings.setMaps({{"Minsk", "gpm_cq", 32}, {"Belgrade", "gpm_sp", 16}});
	avm1::Interpreter vm;
	const auto mp = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Multiplay", member, std::move(args));
	};
	mp("addMapToMapList", {avm1::Value("Camp_Gibraltar"), avm1::Value("gpm_ti"), avm1::Value(64)});
	mp("addMapToMapList", {avm1::Value(""), avm1::Value("gpm_ti"), avm1::Value(64)}); // no name: nothing
	mp("setFilterGameMode", {avm1::Value("gpm_sp")});
	mp("addMapIndexToMapList", {avm1::Value(0)});
	CHECK(natives.listRows("mapListChosen").size() == 2);
	CHECK(vm.toString(mp("getMapName", {avm1::Value(0)})) == "Camp Gibraltar");
	CHECK(vm.toString(mp("getMapName", {avm1::Value(5)})).empty());
	CHECK(avm1::toBoolean(mp("moveMapInList", {avm1::Value(1), avm1::Value(true)}))); // Belgrade up
	CHECK(vm.toString(mp("getMapName", {avm1::Value(0)})) == "Belgrade");
	mp("moveMapInList", {avm1::Value(1), avm1::Value(false)}); // the last can't go down
	CHECK(vm.toString(mp("getMapName", {avm1::Value(1)})) == "Camp Gibraltar");
	mp("setMapList", {avm1::Value("x")});
	CHECK(natives.listRows("mapListChosen").size() == 2);

	// The current game: none, then the one started, none after leaving.
	CHECK(vm.toString(mp("getCurrentMapName")) == "$noCurrentGame");
	CHECK(vm.toNumber(mp("getCurrentMapSize")) == 0);
	CHECK(avm1::toBoolean(mp("createServer")));
	CHECK(vm.toString(mp("getCurrentMapName")) == "Belgrade" && vm.toString(mp("getCurrentMapGameMode")) == "gpm_sp");
	CHECK(vm.toNumber(mp("getCurrentMapSize")) == 16 && vm.toNumber(mp("getCurrentMapMaxPlayers")) == 64);
	call(vm, natives, "dice.bf2.Logic", "disconnectGame");
	CHECK(vm.toString(mp("getCurrentMapName")) == "$noCurrentGame");

	// Singleplay's do nothing; the cursor keeps its name and switch.
	for (const char* member : {"chooseMission", "getBotSkills", "setBotSkills"}) {
		CHECK(natives.isBound("dice.bf2.Singleplay", member));
		CHECK(call(vm, natives, "dice.bf2.Singleplay", member).isUndefined());
	}
	// The cursor: setCursor's name stops at SwiffRender's stub (0x101177b0)
	// and shows the window's cursor; getCursor answers "" (0x101177c0).
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Cursor", "getCursor")).empty() && !bindings.cursorShown());
	call(vm, natives, "dice.bf2.Cursor", "setCursor", {avm1::Value("hand")});
	call(vm, natives, "dice.bf2.Cursor", "enableCursor", {avm1::Value(false)});
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Cursor", "getCursor")).empty() && bindings.cursorShown());
	CHECK(!bindings.cursorEnabled());

	// Logic: the activate reason, the frame label, the wait cursor, decimals.
	call(vm, natives, "dice.bf2.Logic", "setActivateReason", {avm1::Value(2)});
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.Logic", "getActivateReason")) == 2);
	call(vm, natives, "dice.bf2.Logic", "setFrameLabel", {avm1::Value("options")});
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Logic", "getFrameLabel")) == "options");
	call(vm, natives, "dice.bf2.Logic", "beginWaitState", {avm1::Value(1)});
	CHECK(bindings.waitCursor() == 1);
	call(vm, natives, "dice.bf2.Logic", "endWaitState");
	CHECK(bindings.waitCursor() == 0);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Logic", "setDecimals", {avm1::Value(3.14159), avm1::Value(2)})) == "3.14");

	// GeneralSettings' resets: the HUD page's values back to 0x0049bdf0's.
	call(vm, natives, "dice.bf2.GeneralSettings", "setHUDTransparency", {avm1::Value(0.5)});
	call(vm, natives, "dice.bf2.GeneralSettings", "setCrosshairColor",
		{avm1::Value(1), avm1::Value(2), avm1::Value(3), avm1::Value(4)});
	call(vm, natives, "dice.bf2.GeneralSettings", "resetHud");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.GeneralSettings", "getHUDTransparency")) == 0);
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.GeneralSettings", "getMinimapTransparency")) == 1.0 - 170.0 / 255.0);
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.GeneralSettings", "getCrosshairColor")) == static_cast<double>(0xffffffffu));
	call(vm, natives, "dice.bf2.GeneralSettings", "resetMessage");
	CHECK(bindings.setting("GeneralSettings.ChatMessagesFilter", 0) == 1);
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.VideoSettings", "needsReboot")));
	// The antialiasing modes are the renderer's (RendDX9's 0x1000fb60 lists
	// only the multisample types the device takes), not a fixed four.
	const auto antialiasing = [&] {
		std::vector<std::string> values;
		const avm1::Value list = call(vm, natives, "dice.bf2.VideoSettings", "getAvailableAntialiasing");
		const int n = static_cast<int>(vm.toNumber(vm.getMember(list, "length")));
		for (int i = 0; i < n; ++i) {
			values.push_back(vm.toString(vm.getMember(vm.getMember(list, std::to_string(i)), "value")));
		}
		return values;
	};
	CHECK((antialiasing() == std::vector<std::string> {"Off"}));
	bindings.setAntialiasingModes(listAntialiasingModes({4, 2}));
	CHECK((antialiasing() == std::vector<std::string> {"Off", "2Samples", "4Samples"}));
}

// The select boxes SwiffPlayer.dll fills itself (0x100653f0): the bot
// skills (0x10061310) and the game modes (0x100690b0), with an "All" row
// when the third argument is 1.
TEST(MenuBindings_SelectBoxes)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	bindings.setMaps({{"Minsk", "gpm_ti", 32}, {"Belgrade", "gpm_sp", 16}, {"Minsk", "gpm_cq", 64}});
	avm1::Interpreter vm;
	natives.install(vm);
	const avm1::Value bf2 = vm.getMember(vm.getMember(avm1::Value(vm.global()), "dice"), "bf2");
	const auto box = [&](const char* args) {
		const avm1::Value list =
			vm.constructWith(vm.getMember(bf2, "List"), {avm1::Value::null(), avm1::Value("selectBoxLarge"), avm1::Value(args)});
		vm.callMember(list, "fillList", {avm1::Value(true)});
		return list;
	};
	const avm1::Value skills = box("botSkill 3");
	CHECK(vm.toNumber(vm.getMember(skills, "m_rowCount")) == 3);
	CHECK(vm.toNumber(vm.getMember(skills, "m_selectedIndex")) == 1);
	const avm1::Value hard = vm.callMember(skills, "selectRow", {avm1::Value(2)});
	CHECK(vm.toString(vm.getMember(hard, "rowValue")) == "HEADER_hard");

	// The modes in the level scan's order (0x004643d0 / 0x00462750): the
	// levels as NTFS lists them (without regard to case), each .desc's
	// modes in the file's order; without a .desc its server.zip's.
	{
		NativeRegistry scanNatives;
		menu::MenuBindings scan(scanNatives, fake.services());
		scan.readFile = [](const std::string& path, std::string& text) {
			if (path == "Levels/Minsk/Info/Minsk.desc") {
				text = "<map><modes><mode type=\"gpm_ti\"></mode><mode type=\"GPM_CQ\"></mode></modes></map>";
				return true;
			}
			if (path == "Levels/Belgrade/Info/Belgrade.desc") {
				text = "<map><modes><mode type=\"gpm_coop\"></mode><mode type=\"gpm_cq\"></mode></modes></map>";
				return true;
			}
			return false;
		};
		scan.setMaps({{"Minsk", "gpm_cq", 32}, {"Minsk", "gpm_ti", 32}, {"aegis", "gpm_nv", 16}, {"Belgrade", "gpm_cq", 16}});
		CHECK((scan.allGameModes() == std::vector<std::string> {"gpm_nv", "gpm_coop", "gpm_cq", "gpm_ti"}));
	}

	// gpm_sp and sp1 are not offered (0x10069160).
	const avm1::Value modes = box("gameModes 4 1");
	CHECK(vm.toNumber(vm.getMember(modes, "m_rowCount")) == 3); // All, then each mode once
	const avm1::Value all = vm.callMember(modes, "selectRow", {avm1::Value(0)});
	CHECK(vm.toNumber(vm.getMember(all, "rowIndex")) == -1 && vm.toString(vm.getMember(all, "rowData")) == "all");
	const avm1::Value cq = vm.callMember(modes, "selectRow", {avm1::Value(1)});
	CHECK(vm.toNumber(vm.getMember(cq, "rowIndex")) == 0 && vm.toString(vm.getMember(cq, "rowData")) == "gpm_cq");
	const avm1::Value plain = box("gameModes 3 0");
	CHECK(vm.toNumber(vm.getMember(plain, "m_rowCount")) == 2);
	CHECK(vm.toNumber(vm.getMember(plain, "m_selectedIndex")) == 0); // none set: gpm_cq
	// setGameModeIndex (0x10057870): the mode of that row becomes the
	// server's and the available maps' (Minsk's Titan map only).
	call(vm, natives, "dice.bf2.ServerSettings", "setGameModeIndex", {avm1::Value(1)});
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ServerSettings", "getGameMode")) == "gpm_ti");
	CHECK(natives.listRows("mapListAvailable").size() == 1);
	// The box chooses the settings' mode, found before gpm_sp left the list
	// (Belgrade gpm_sp, Minsk gpm_cq, Minsk gpm_ti: gpm_ti was row 2, now
	// past the end; the original reads it the same way).
	CHECK(vm.toNumber(vm.getMember(box("gameModes 3 0"), "m_selectedIndex")) == 2);

	// A fill that chooses a row calls the holder's rowRelease with that row
	// as this once it is shown (0x10081800), as a click would.
	auto holder = vm.newObject();
	std::vector<avm1::ObjectRef> rows;
	for (int i = 0; i < 3; ++i) {
		rows.push_back(vm.newObject());
		vm.setMember(avm1::Value(holder), std::to_string(i), avm1::Value(rows.back()));
	}
	avm1::Value released;
	int releases = 0;
	vm.setMember(avm1::Value(holder), "rowRelease", avm1::Value(vm.newFunction([&](avm1::Interpreter&, avm1::CallArgs& c) {
		released = avm1::Value(c.thisObject);
		++releases;
		return avm1::Value();
	})));
	const avm1::Value shown = vm.constructWith(
		vm.getMember(bf2, "List"), {avm1::Value(holder), avm1::Value("selectBoxLarge"), avm1::Value("botSkill 3")});
	vm.callMember(shown, "fillList", {avm1::Value(true)});
	CHECK(releases == 1 && released.object() == rows[1]); // Normal
	vm.callMember(shown, "scrollDown", {});
	CHECK(releases == 1); // once a fill
}

// dice.bf2.Mod over the installed mods (each Mod.desc).
TEST(MenuBindings_Mods)
{
	const auto mod = menu::MenuBindings::parseModDesc("mods/bf2142",
		"<mod>\n\t<title> HEADER_MODTITLE </title>\n\t<desc> TEXT_MODDESC </desc>\n\t<url> http://www.battlefield.com</url>\n"
		"\t<logo> mod.png </logo>\n\t<music> sound/music/2142MenuMusic.ogg </music> \n\t<version> 1.51 </version>\n</mod>");
	CHECK(mod.title == "HEADER_MODTITLE" && mod.url == "http://www.battlefield.com" && mod.logo == "mod.png" && mod.version == "1.51");
	Fake fake;
	NativeRegistry natives;
	natives.setLocalizer([](const std::string& key) { return key == "HEADER_MODTITLE" ? std::string("Battlefield 2142") : key; });
	menu::MenuBindings bindings(natives, fake.services());
	std::string activated;
	bindings.onActivateMod = [&activated](const std::string& path) { activated = path; };
	std::vector<menu::MenuBindings::ModEntry> mods {mod};
	if (const char* dir = std::getenv("BF2142_GAME_DIR")) {
		mods = menu::MenuBindings::findMods(dir);
	}
	// Additional installed mods may sort before the base game.
	size_t baseIndex = 0;
	while (baseIndex < mods.size() && mods[baseIndex].path != "mods/bf2142") {
		++baseIndex;
	}
	CHECK(baseIndex < mods.size());
	if (baseIndex == mods.size()) {
		return;
	}
	CHECK(mods[baseIndex].version == "1.51");
	bindings.setMods(mods, "mods/bf2142");
	avm1::Interpreter vm;
	const auto m = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Mod", member, std::move(args));
	};
	CHECK(vm.toNumber(m("getNumMods")) == static_cast<double>(mods.size()));
	CHECK(natives.listRows("mods").size() == mods.size() && natives.listRows("mods")[baseIndex][0] == "Battlefield 2142");
	CHECK(vm.toString(m("getCurrentModName")) == "bf2142");
	CHECK(vm.toString(m("getModTitle")).empty()); // none selected
	m("activateMod");
	CHECK(activated.empty());
	m("selectMod", {avm1::Value(static_cast<double>(baseIndex))});
	CHECK(vm.toString(m("getModTitle")) == "Battlefield 2142");
	CHECK(vm.toString(m("getModPath")) == "mods/bf2142" && vm.toString(m("getModPathShort")) == "bf2142");
	CHECK(vm.toString(m("getModLogo")) == "mod.png" && vm.toString(m("getModVersion")) == "1.51");
	m("activateMod");
	CHECK(activated == "mods/bf2142");
}

// Every native SwiffPlayer registers (NativeTable.cpp's 702) is bound by
// the menu bindings, or is one of these, each kind as docs/uncited.md's
// "Menu natives" table lists it. A binding added for one of them, or a
// native left in neither, fails here, so the table stays true.
namespace {

struct NativeKind {
	const char* kind;
	const char* object;
	std::vector<const char*> members;
};

const NativeKind kUnboundNatives[] = {
	// Bound outside MenuBindings: the player's built-ins (Player::installDefaults,
	// NativeList's methods and fields), main.cpp's sound, music and credits.
	{"elsewhere", "dice.bf2.Locale", {"getString", "getStringUppercase", "getLanguage", "getTextboxWidth", "convertToWide"}},
	{"elsewhere", "dice.bf2.Logic", {"active", "setScrollSpeed", "enableScroller", "enableTab"}},
	{"elsewhere", "dice.bf2.Mouse", {"insideMovieClip"}},
	{"elsewhere", "dice.bf2.List", {"fillList", "abortFill", "sortList", "refreshList", "scrollUp", "scrollDown", "pageUp",
		"pageDown", "setFirstIndex", "scrollPercent", "scrollToSelection", "selectRow", "setArgs", "m_firstIndex",
		"m_rowCount", "m_selectedIndex"}},
	{"elsewhere", "dice.bf2.Sound", {"playSound", "stopSound", "playMenuMusic", "stopMenuMusic"}},
	{"elsewhere", "dice.bf2.Multiplay", {"getScrollFadeSpeed"}},
	// Online only: the master server's revisions and query filters, HTTP,
	// news, the EA account and registration, BFHQ, buddies, leaderboards,
	// sponsors, demo and logo downloads.
	{"online", "dice.General", {"getHostVersion", "cacheExtendedServerInfo", "setEquipmentIndex", "getHttpFile",
		"getHttpFileAsync", "isDownloading", "getDownloadedContent"}},
	{"online", "dice.bf2.Logic", {"getEANews", "getNextNewsTicker", "getBFWebsiteUrl", "launchEreg2"}},
	{"online", "dice.bf2.Multiplay", {"setBrowser", "getBrowser", "setFilter", "sort",
		"updateFilter", "setHighestPing", "getSponsorText", "getSponsorLogoUrl", "isDownloadingDemo", "getDownloadingHostname",
		"getDownloadingUrl", "getDownloadingDate", "getDownloadingProgress", "downloadDemo", "stopDownloadDemo",
		"hasDemoDownloadFailed", "downloadServerLogo", "getSelectedLeaderboardCategoryId"}},
	{"online", "dice.bf2.Profile", {"createOnlineAccount", "loginOnlineAccount", "loginOnlineAccountWithEmail",
		"loginOnlineAccountWithNick", "searchUniquePlayer", "searchPlayer", "setComparePlayer", "clearComparePlayer",
		"setStatPlayer", "getStatPlayer", "getStatPlayerName", "isMyProfile", "setActivePlayer", "newGamespyProfile",
		"getAccountInfo", "getAccountInfoEmail",
		"getAccountBirthDate", "getAccountInfoParentalEmail", "getAccountInfoCountryIndex", "getAccountInfoAllowEAEmail",
		"getAccountInfoAllowThirdPartyEmail", "updateAccountInfo", "updatePassword", "hasRetailerWeapon",
		"hasRetailerRankup"}},
	{"online", "dice.bf2.BuddySystem", {"sendBuddyRequest", "authBuddyRequest", "denyBuddyRequest", "removeBuddy",
		"sendBuddyMessage", "getBuddiesOnlineString", "searchForNick", "getBuddyMessage", "muteBuddy", "getSystemMessage",
		"registerCallback", "hasMessages"}},
	{"online", "dice.bf2.PlayerStats", {"searchLeaderBoard", "getLeaderBoardPosition", "getLeaderBoardSelectRow"}},
	{"online", "dice.bf2.ServerInfo", {"getSponsorText", "getCustomMapURL"}},
	{"online", "dice.bf2.GeneralSettings", {"updateLastAwardsCheckDate"}},
	// Leave the game: a web browser, the EA downloader, another program,
	// a restart.
	{"external", "dice.General", {"executePath"}},
	{"external", "dice.bf2.Logic", {"launchEADownloader", "restartExe"}},
	{"external", "dice.bf2.Multiplay", {"browse"}},
	{"external", "dice.bf2.Mod", {"browseHomepage"}},
	// Development: the authoring tool's assert, the shader switch, the
	// context menu.
	{"dev", "dice.bf2.Logic", {"assert"}},
	{"dev", "dice.bf2.Shader", {"setShader"}},
	{"dev", "dice.bf2.Mouse", {"registerContextMenu"}},
	// Unreached: dice.lists.List's data source (getListEntries 0x10026e90
	// and its revision, flush, filter and sort), whose only user, the AS
	// class dice.UIs.Lists.ColumnList (sprite 821), neither movie places or
	// attaches; the pages' lists are dice.bf2.List's.
	{"unreached", "dice.General", {"flushList", "getListRevision", "getListEntries", "setFilter", "setSortOrder"}},
};

} // namespace

TEST(MenuBindings_NativeCoverage)
{
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	menu::EndOfRoundBindings endOfRound(natives);
	std::map<std::string, std::string> kinds;
	for (const NativeKind& k : kUnboundNatives) {
		for (const char* member : k.members) {
			const std::string name = std::string(k.object) + "." + member;
			CHECK(kinds.emplace(name, k.kind).second); // listed once
		}
	}
	size_t bound = 0;
	std::map<std::string, int> counts;
	for (size_t i = 0; i < kNativeSlotCount; ++i) {
		const NativeSlotSpec& slot = kNativeSlots[i];
		const std::string name = std::string(slot.object) + "." + slot.member;
		const bool isBound = natives.isBound(slot.object, slot.member);
		const auto kind = kinds.find(name);
		if (isBound) {
			++bound;
			if (kind != kinds.end()) {
				std::fprintf(stderr, "bound but listed as %s: %s\n", kind->second.c_str(), name.c_str());
			}
			CHECK(kind == kinds.end());
		} else {
			if (kind == kinds.end()) {
				std::fprintf(stderr, "unbound and not listed: %s\n", name.c_str());
			}
			CHECK(kind != kinds.end());
			if (kind != kinds.end()) {
				++counts[kind->second];
			}
		}
		if (const char* dump = std::getenv("BF2142_NATIVE_TABLE")) {
			static std::FILE* out = std::fopen(dump, "w");
			if (out) {
				std::fprintf(out, "%s\t%s\t%s\n", slot.object, slot.member,
					isBound ? "bound" : kind != kinds.end() ? kind->second.c_str() : "?");
				std::fflush(out);
			}
		}
	}
	CHECK(kNativeSlotCount == 702);
	CHECK(bound + counts["elsewhere"] + counts["online"] + counts["external"] + counts["dev"] + counts["unreached"]
			  + counts["missing"]
		  == kNativeSlotCount);
	CHECK(counts["missing"] == 0);
}

// The command line's join and host (0x00404780's activation types, the
// Logic natives the main page calls), local demos and bookmarks, the map
// texts from the levels' .desc files, the server info popup's texts and
// the small Logic natives.
TEST(MenuBindings_CommandLineDemosAndTexts)
{
	using CommandLine = menu::MenuBindings::CommandLine;
	CommandLine join;
	join.joinAddress = "81.2.3.4";
	CHECK(menu::MenuBindings::commandLineActivation(join, false) == 2);
	join.joinAddress = "192.168.0.7";
	CHECK(menu::MenuBindings::commandLineActivation(join, false) == 3);
	join.joinAddress = "172.20.1.1";
	CHECK(menu::MenuBindings::commandLineActivation(join, false) == 3);
	CHECK(menu::MenuBindings::commandLineActivation(CommandLine {}, false) == 0);
	CommandLine host;
	host.hostServer = true;
	CHECK(menu::MenuBindings::commandLineActivation(host, true) == 4);
	CHECK(menu::MenuBindings::commandLineActivation(host, false) == 5);

	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	avm1::Interpreter vm;
	const auto logic = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Logic", member, std::move(args));
	};
	const auto mp = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Multiplay", member, std::move(args));
	};
	// The main page spells it getCommandline: it reaches getCommandLine.
	CHECK(natives.memberNamed("dice.bf2.Logic", "getCommandline") == "getCommandLine");
	CHECK(vm.toNumber(logic("getCommandLine")) == 0);
	std::string joined;
	bindings.onJoin = [&](const std::string& h, uint16_t p) { joined = h + ":" + std::to_string(p); };
	CommandLine line;
	line.joinAddress = "10.0.0.5";
	line.port = 17571;
	line.password = "pw";
	bindings.setCommandLine(line);
	CHECK(vm.toNumber(logic("getCommandLine")) == 3);
	CHECK(vm.toString(logic("getCommandlineServer")) == "10.0.0.5");
	CHECK(vm.toString(logic("getCommandlineServerPassword")) == "pw");
	CHECK(avm1::toBoolean(logic("joinCommandlineServer")) && joined == "10.0.0.5:17571");
	CHECK(vm.toString(mp("getJoinPassword")) == "pw");
	logic("setCommandLine", {avm1::Value(0)});
	CHECK(bindings.commandLineType() == 0);
	// Hosting: the command line's level, else the map list.
	std::optional<menu::GameSetup> started;
	bindings.onStartGame = [&](const menu::GameSetup& setup) { started = setup; };
	CommandLine hostLine;
	hostLine.hostServer = true;
	hostLine.level = "Minsk";
	hostLine.gameMode = "gpm_ti";
	bindings.setCommandLine(hostLine);
	CHECK(bindings.commandLineType() == 5);
	logic("beginWaitState", {avm1::Value(1)});
	logic("startCommandlineServer");
	CHECK(started && started->maps.size() == 1 && started->maps[0].level == "Minsk" && started->maps[0].gameMode == "gpm_ti");
	CHECK(bindings.waitCursor() == 0);

	// The small ones: the asynchronous flag, the loading flag, Caps Lock,
	// deleteCurrentProfile (a bare return).
	CHECK(!avm1::toBoolean(logic("getAsync")));
	logic("setAsync", {avm1::Value(true)});
	CHECK(avm1::toBoolean(logic("getAsync")));
	logic("setIsLoading", {avm1::Value(true)});
	CHECK(avm1::toBoolean(logic("getIsLoading")));
	CHECK(!avm1::toBoolean(logic("isCapsLockPressed")));
	bindings.capsLock = [] { return true; };
	CHECK(avm1::toBoolean(logic("isCapsLockPressed")));
	CHECK(call(vm, natives, "dice.bf2.Profile", "deleteCurrentProfile").isUndefined());

	// Local demos: the folder's files with a readable header, their rows,
	// playing and deleting one.
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / "bf2142_menu_demos";
	fs::remove_all(dir);
	fs::create_directories(dir);
	{
		net::DemoHeader header;
		header.serverName = "Test server";
		header.level = "Camp_Gibraltar";
		header.gameMode = "gpm_cq";
		header.started = 0;
		net::DemoWriter writer;
		CHECK(writer.open((dir / "a.bf2142demo").string(), header));
		writer.close(0);
		std::ofstream((dir / "b.bf2142demo").string()) << "not a demo";
		std::ofstream((dir / "c.txt").string()) << "x";
	}
	bindings.gameModeName = [](const std::string& mode) { return mode == "gpm_cq" ? std::string("Conquest") : std::string("N/A"); };
	bindings.setDemoDirectory(dir.string());
	CHECK(bindings.demos().size() == 1);
	const auto demoRows = natives.listRows("demos");
	CHECK(demoRows.size() == 1 && demoRows[0].size() == 4);
	CHECK(demoRows.size() == 1 && demoRows[0][1] == "a" && demoRows[0][2] == "Camp Gibraltar" && demoRows[0][3] == "Conquest");
	std::string played;
	bindings.onPlayDemo = [&](const std::string& path) { played = path; };
	mp("playDemo", {avm1::Value(0)});
	CHECK(played == (dir / "a.bf2142demo").string());
	mp("deleteDemo", {avm1::Value(0)});
	CHECK(bindings.demos().empty() && natives.listRows("demos").empty() && !fs::exists(dir / "a.bf2142demo"));
	fs::remove_all(dir);

	// Bookmarks: LocalProfile.addDemoBookmark's entries.
	menu::SettingsObjects objects;
	bindings.setSettingsObjects(&objects);
	objects.setList("LocalProfile.DemoBookmark", {"\"Server one\" \"Minsk\" \"http://x/1\" 0", "\"Two\" \"Belgrade\" \"u\" 1200000000"});
	CHECK(vm.toNumber(mp("getNumDemoBookmarks")) == 2);
	CHECK(avm1::toBoolean(mp("deleteDemoBookmark", {avm1::Value(0)})));
	CHECK(!avm1::toBoolean(mp("deleteDemoBookmark", {avm1::Value(5)})));
	CHECK(objects.list("LocalProfile.DemoBookmark").size() == 1);
	const auto bookmarkRows = natives.listRows("demobm");
	CHECK(bookmarkRows.size() == 1 && bookmarkRows[0][1] == "Two" && bookmarkRows[0][2] == "Belgrade");
	// Its date alone (0x10064510 -> 0x10007b70), in the game's language.
	CHECK(bookmarkRows.size() == 1 && bookmarkRows[0][0] == io::formatDate(std::time_t(1200000000), 0x409)
		&& bookmarkRows[0][0].find(':') == std::string::npos && !bookmarkRows[0][0].empty());
	CHECK(!avm1::toBoolean(mp("getHasNewBookmark")));
	mp("setHasNewBookmark", {avm1::Value(true)});
	CHECK(avm1::toBoolean(mp("getHasNewBookmark")));
	// A joined server's demo notice (0x004b4710): the bookmark added, the flag set.
	mp("setHasNewBookmark", {avm1::Value(false)});
	bindings.addDemoBookmark("Three", "Minsk", "http://x/3", 1200000000);
	CHECK(vm.toNumber(mp("getNumDemoBookmarks")) == 2 && avm1::toBoolean(mp("getHasNewBookmark")));
	CHECK(objects.list("LocalProfile.DemoBookmark").back() == "\"Three\" \"Minsk\" \"http://x/3\" 1200000000");
	CHECK(natives.listRows("demobm").size() == 2 && natives.listRows("demobm")[1][1] == "Three");

	// The map texts: a level's .desc (its name, briefing locid, modes).
	bindings.setMaps({{"Minsk", "gpm_ti", 32}, {"Minsk", "gpm_cq", 64}});
	bindings.readFile = [](const std::string& path, std::string& text) {
		if (path != "Levels/Minsk/Info/Minsk.desc") {
			return false;
		}
		text = "<map><name> Minsk </name><briefing locid=\"LEVEL_minsk\">Text</briefing><modes>"
			   "<mode type=\"gpm_ti\"><maptype players=\"32\" locid=\"GM_ti\">x</maptype></mode>"
			   "<mode type=\"gpm_cq\"><maptype players=\"64\" locid=\"GM_cq\">y</maptype></mode></modes></map>";
		return true;
	};
	CHECK(vm.toString(mp("getMapDescriptionFromId", {avm1::Value("Minsk 32")})) == "LEVEL_minsk");
	CHECK(vm.toString(mp("getMapDescriptionFromText", {avm1::Value("Minsk")})) == "LEVEL_minsk");
	CHECK(vm.toString(mp("getMapDescriptionFromId", {avm1::Value("Nowhere")})).empty());
	CHECK(vm.toString(mp("getMapPathFromName", {avm1::Value("Minsk")})) == "Minsk");
	CHECK(vm.toString(mp("getMapPathFromName", {avm1::Value("Elsewhere")})) == "Elsewhere");
	CHECK(vm.toString(mp("getSelectedFilterGameModeId")) == "gpm_ti");
	CHECK(vm.toString(mp("getGameModeFromId", {avm1::Value("gpm_cq")})).empty());
	CHECK(vm.toString(mp("getTeamName", {avm1::Value(0)})).empty());

	// The server info popup: the server its lists name.
	natives.call(vm, "dice.bf2.Multiplay", "startBrowse", {});
	bindings.finishJobs();
	mp("isBrowsing");
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ServerInfo", "getMapName")).empty());
	auto info = std::make_shared<NativeList>(natives, nullptr);
	info->listId = "serverExtendedInfo";
	natives.callList(vm, *info, "setArgs", {avm1::Value("10.0.0.2 17568 29900")});
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ServerInfo", "getMapName")) == "camp_gibraltar");
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.ServerInfo", "getMaxPlayers")) == 64);
	CHECK(vm.toString(call(vm, natives, "dice.bf2.ServerInfo", "getBackgroundTitle")) == "gpm_cq");
	mp("setCurrentServerId", {avm1::Value("10.0.0.2 17568 29900")});
	mp("clearServerId");
}

// The loading screen's Client.* and EndOfRound's level texts.
TEST(EndOfRoundBindings_ClientAndTexts)
{
	NativeRegistry natives;
	menu::EndOfRoundBindings eor(natives);
	avm1::Interpreter vm;
	const auto client = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return call(vm, natives, "dice.bf2.Client", member, std::move(args));
	};
	menu::RoundSummary s;
	s.validRound = true;
	s.previousMapDescriptionKey = "LEVEL_x";
	s.previousGameModeDescriptionKey = "GM_x";
	s.eorType = 2;
	s.timeUntilRestart = 12.5f;
	s.currentLoadFile = "Levels/Minsk/client.zip";
	eor.setSummary(s);
	CHECK(vm.toNumber(client("getEORType")) == 0);
	CHECK(vm.toNumber(client("getTimeUntilRestart")) == 12.5);
	CHECK(vm.toNumber(client("getTotalTimeUntilRestart")) == 0);
	CHECK(vm.toString(client("getCurrentLoadFile")) == "Levels/Minsk/client.zip");
	CHECK(avm1::toBoolean(client("hasUserEscapedFromGame")));
	CHECK(vm.toString(client("getPlayerName", {avm1::Value("Default")})) == "Default");
	client("setPlayerName", {avm1::Value("Ghost")});
	CHECK(vm.toString(client("getPlayerName", {avm1::Value("Default")})) == "Ghost");
	client("setCommandlineOption", {avm1::Value("+joinServer 1.2.3.4")});
	CHECK(vm.toString(client("getCommandlineOption")) == "+joinServer 1.2.3.4");
	const auto e = [&](const char* member, std::vector<avm1::Value> args = {}) {
		return vm.toString(call(vm, natives, "dice.bf2.EndOfRound", member, std::move(args)));
	};
	CHECK(e("getPreviousMapDescription") == "LEVEL_x");
	CHECK(e("getPreviousMapGameModeDescription") == "GM_x");
	CHECK(e("getKitNameFromId", {avm1::Value(4)}) == "specops");
	CHECK(e("getKitNameFromId", {avm1::Value(7)}).empty());
	const menu::LevelDescription desc = menu::parseLevelDescription(
		"<map><name>M</name><briefing locid=\"\">Brief</briefing><modes><mode type=\"gpm_cq\">"
		"<maptype players=\"16\">Sixteen</maptype></mode><mode type=\"gpm_ti\"></mode></modes></map>",
		"gpm_cq", 16);
	CHECK(desc.briefing == "Brief" && desc.gameModeText == "Sixteen");
	CHECK(desc.modes.size() == 2 && desc.modes[1] == "gpm_ti");
}

// The create-server page of the shipped menu, offline: the GAME MODE box
// shows the mode the page's own setValue chose, not its TEXT_ key.
TEST(MenuBindings_CreateServerGameMode)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	bindings.setMaps({{"Belgrade", "gpm_coop", 16}, {"Belgrade", "gpm_cq", 32}, {"Belgrade", "gpm_sp", 16},
		{"Minsk", "gpm_ti", 64}, {"Minsk", "sp1", 16}});
	CHECK(menu.load(gameDir));
	menu.run(3);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(2);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(2);
	CHECK(menu.click("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0"));
	CHECK(menu.click("login.btnLogin"));
	menu.run(5);
	CHECK(menu.click("FlashMenu.btnMultiplay"));
	menu.run(3);
	CHECK(menu.click("FlashMenu.local_join"));
	menu.run(3);
	// The CREATE tab.
	menu.player.mouseMove(470, 61);
	menu.player.tick();
	menu.player.mouseDown();
	menu.player.tick();
	menu.player.mouseUp();
	menu.run(3);
	const std::string page = "multiplay.mc_local_create.";
	// The page's createServerInit calls mcGameMode.setValue("TEXT_gpm_ti", 2):
	// the label takes the key and the change handler picks the third mode
	// (setGameModeIndex, 0x10057870: sp1 and gpm_sp left out, so gpm_ti).
	// Its fillList (0x10069160) chooses that mode (found before gpm_sp left
	// the list: row 3, out of view) and marks the box (+0x18); its
	// selectRow(2) (0x10081260) redraws the rows, and the drawer calls row
	// 2's rowRelease (0x10081800), whose setValue gives the label the
	// mode's name.
	CHECK(menu.text(page + "mcGameMode.mcSelectBox.labelSelectBox.text") == menu.strings.text("TEXT_gpm_ti"));
	avm1::Interpreter& vm = *menu.player.interpreter();
	CHECK(vm.toString(call(vm, menu.player.natives(), "dice.bf2.ServerSettings", "getGameMode")) == "gpm_ti");
	CHECK(menu.player.natives().listRows("gameModes").size() == 3); // coop, cq, ti
	// The available maps follow the mode (SwiffHost slot 0x170, 0x00479e80).
	CHECK(menu.player.natives().listRows("mapListAvailable").size() == 1);
	CHECK(menu.player.scriptErrors().empty());
}

// The same page with a mod of many modes (Project Remaster): the box shows
// 3 rows ("gameModes 3 0", 0x10065610's +0x1c), so the fill's late choice
// (gpm_ti found at row 3 before gpm_sp left the list) is out of view, is
// never released, and the page stays on Titan; with every row clip counted
// the late row was released and the page moved on to another mode.
TEST(MenuBindings_CreateServerManyGameModes)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	Fake fake;
	fake.reachable = false;
	Menu menu;
	menu::MenuBindings bindings(menu.player.natives(), fake.services());
	// Levels with no .desc in the game: each adds its mode in level order.
	bindings.setMaps({{"Zz1", "gpm_coop", 16}, {"Zz2", "gpm_sp", 16}, {"Zz3", "gpm_cq", 32}, {"Zz4", "gpm_ti", 48},
		{"Zz5", "gpm_nv", 32}, {"Zz6", "gpm_sl", 32}});
	CHECK(menu.load(gameDir));
	menu.run(3);
	CHECK(menu.click("login.mcAccountName.mcInput.inputField"));
	menu.type("tester");
	CHECK(menu.click("login.btnLogin"));
	menu.run(0.5);
	bindings.finishJobs();
	menu.run(2);
	CHECK(menu.click("MessageHandler.btnOk"));
	menu.run(2);
	CHECK(menu.click("login.ScrollTainer.m_mcContainer.contents.holder_list.holder_list.row0"));
	CHECK(menu.click("login.btnLogin"));
	menu.run(5);
	CHECK(menu.click("FlashMenu.btnMultiplay"));
	menu.run(3);
	CHECK(menu.click("FlashMenu.local_join"));
	menu.run(3);
	menu.player.mouseMove(470, 61);
	menu.player.tick();
	menu.player.mouseDown();
	menu.player.tick();
	menu.player.mouseUp();
	menu.run(3);
	const std::string page = "multiplay.mc_local_create.";
	avm1::Interpreter& vm = *menu.player.interpreter();
	CHECK(menu.player.natives().listRows("gameModes").size() == 5); // coop, cq, ti, nv, sl
	CHECK(vm.toString(call(vm, menu.player.natives(), "dice.bf2.ServerSettings", "getGameMode")) == "gpm_ti");
	CHECK(menu.text(page + "mcGameMode.mcSelectBox.labelSelectBox.text") == menu.strings.text("TEXT_gpm_ti"));
	// Rows past the third are hidden, as 0x10065610 hides them.
	const avm1::Value row3 = menu.player.evaluate(page + "mcGameMode.m_mcContainer.contents.holder_list.holder_list.row3");
	CHECK(row3.isObject() && !avm1::toBoolean(vm.getMember(row3, "_visible")));
	// No password: "" (0 showed as "*" in the masked box).
	CHECK(vm.toString(call(vm, menu.player.natives(), "dice.bf2.ServerSettings", "getPassword")).empty());
	CHECK(menu.player.scriptErrors().empty());
}

// The maps a mode offers come from the levels' .desc files (0x00479e80
// over 0x00462750's records), read as TinyXML keeps them: a level whose
// server.zip has a mode its .desc doesn't list offers none, and a .desc
// broken by an end tag without '>' loses every mode after it (Remaster's
// Camp_Gibraltar: gpm_ti after its Deathmatch "</maptype").
TEST(MenuBindings_AvailableMapsFromLevelDescriptions)
{
	const std::string broken = "<map><name>Camp</name><modes>"
		"<mode type=\"gpm_cq\"><maptype players=\"16\">a</maptype><maptype players=\"32\">b</maptype></mode>"
		"<mode type=\"Deathmatch\">\n<maptype players=\"12\" locid=\"x\">c</maptype\n</mode>"
		"<mode type=\"gpm_ti\"><maptype players=\"48\">d</maptype></mode></modes></map>";
	const menu::LevelDescription camp = menu::parseLevelDescription(broken, "Deathmatch", 12);
	CHECK(camp.modes == std::vector<std::string>({"gpm_cq", "Deathmatch"}));
	CHECK(camp.modeSizes.size() == 2 && camp.modeSizes[0] == std::vector<int>({16, 32}) && camp.modeSizes[1] == std::vector<int>({12}));
	CHECK(camp.gameModeText == "c");
	// A well-formed file is read whole (declarations, comments, quoted '>').
	const std::string good = "<?xml version=\"1.0\"?><!-- x --><map a=\"1 > 0\"><modes><mode type=\"gpm_ti\">"
		"<maptype players=\"48\"/></mode></modes></map>";
	CHECK(menu::tinyXmlKept(good) == good);

	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	avm1::Interpreter vm;
	natives.install(vm);
	// server.zip: Belgrade, Camp, Minsk and NoDesc all have gpm_ti 48.
	bindings.setMaps({{"Belgrade", "gpm_cq", 32}, {"Belgrade", "gpm_ti", 48}, {"Camp", "gpm_cq", 16}, {"Camp", "gpm_ti", 48},
		{"Minsk", "gpm_ti", 48}, {"NoDesc", "gpm_ti", 48}});
	bindings.readFile = [&broken](const std::string& path, std::string& text) {
		if (path == "Levels/Camp/Info/Camp.desc") {
			text = broken;
		} else if (path == "Levels/Belgrade/Info/Belgrade.desc") {
			text = "<map><modes><mode type=\"gpm_cq\"><maptype players=\"16\"/><maptype players=\"32\"/></mode></modes></map>";
		} else if (path == "Levels/Minsk/Info/Minsk.desc") {
			text = "<map><modes><mode type=\"gpm_ti\"><maptype players=\"48\"/></mode></modes></map>";
		} else {
			return false;
		}
		return true;
	};
	const avm1::Value mp = vm.getMember(vm.getMember(vm.getMember(avm1::Value(vm.global()), "dice"), "bf2"), "Multiplay");
	vm.callMember(mp, "setFilterGameMode", {avm1::Value("gpm_ti")});
	CHECK(natives.listRows("mapListAvailable") == NativeRegistry::Rows({{"Minsk - 48"}, {"NoDesc - 48"}}));
	vm.callMember(mp, "setFilterGameMode", {avm1::Value("gpm_cq")});
	CHECK(natives.listRows("mapListAvailable")
		== NativeRegistry::Rows({{"Belgrade - 16"}, {"Belgrade - 32"}, {"Camp - 16"}, {"Camp - 32"}}));
}

// The LAN server's rules in the info popup (0x10068150 / 0x10068380), the
// lists' time cells (0x100657b0 / 0x1006a840), the credits' images, the
// Profile equipment natives from the kit files and the hardware probes.
TEST(MenuBindings_ServerRulesTimesKitsAndProbes)
{
	Fake fake;
	menu::MenuServices services = fake.services();
	net::ServerEntry lan;
	lan.ip = "192.168.1.5";
	lan.port = 29900;
	lan.fields = {{"hostname", "Lan Party"}, {"hostport", "17567"}, {"bf2142_friendlyfire", "1"}, {"roundtime", "3"},
		{"bf2142_spawntime", "14.6"}, {"timelimit", "1800"}, {"bf2142_ticketratio", "150"}, {"bf2142_teamratio", "100"},
		{"bf2142_autobalanced", "0"}, {"bf2142_allow_spectators", "1"}};
	services.browseLan = [lan] { return std::vector<net::ServerEntry> {lan}; };
	NativeRegistry natives;
	natives.setLocalizer([](const std::string& key) {
		return key == "HEADER_on" ? std::string("ON") : key == "HEADER_off" ? std::string("OFF")
			: key == "TEXT_timeformat_hhmm" ? std::string("#HH#:#MM#") : key;
	});
	menu::MenuBindings bindings(natives, services);
	avm1::Interpreter vm;
	natives.install(vm);
	const avm1::Value bf2 = vm.getMember(vm.getMember(avm1::Value(vm.global()), "dice"), "bf2");
	const auto list = [&](const char* id, const char* args) {
		return vm.constructWith(vm.getMember(bf2, "List"), {avm1::Value::null(), avm1::Value(id), avm1::Value(args)});
	};
	const avm1::Value servers = list("serverListLAN", "");
	vm.callMember(servers, "fillList", {avm1::Value(true)});
	bindings.finishJobs();
	vm.callMember(servers, "fillList", {avm1::Value(false)});
	CHECK(natives.listRows("serverListLAN").size() == 1);

	// The rules: label and value, the minutes of the time limit, on / off.
	vm.callMember(list("serverExtendedInfo", "192.168.1.5 17567 29900"), "fillList", {avm1::Value(true)});
	const auto& rules = natives.listRows("serverExtendedInfo");
	CHECK(rules.size() == 8);
	if (rules.size() == 8) {
		CHECK(rules[0][0] == "SERVERINFO_friendlyfire" && rules[0][1] == "ON");
		CHECK(rules[1][1] == "3" && rules[2][1] == "15" && rules[3][1] == "30" && rules[4][1] == "150");
		CHECK(rules[5][1] == "100" && rules[6][1] == "OFF" && rules[7][0] == "HEADER_allowspectator" && rules[7][1] == "ON");
	}
	// An unknown server: the labels alone.
	vm.callMember(list("serverExtendedInfo", "10.0.0.1 17567 29900"), "fillList", {avm1::Value(true)});
	CHECK(natives.listRows("serverExtendedInfo").size() == 8 && natives.listRows("serverExtendedInfo")[0][1].empty());

	// #HH#:#MM# from minutes and from seconds.
	CHECK(menu::MenuBindings::hoursMinutes("#HH#:#MM#", 125) == "02:05");
	CHECK(menu::MenuBindings::hoursMinutesFromSeconds("#HH#:#MM#", 3 * 3600 + 7 * 60 + 59) == "03:07");
	CHECK(menu::MenuBindings::hoursMinutes("#MM# min", 61) == "01 min");

	// The credits' images: those that exist of images/credits/1..113.png.
	std::map<std::string, std::string> files = {{"Menu/External/FlashMenu/images/credits/2.png", "png"},
		{"objects/kits/eu/EU_Recon.con",
			"ObjectTemplate.create Kit EU_Recon\nObjectTemplate.addTemplate Knife\nObjectTemplate.addTemplate eu_sni\n"
			"ObjectTemplate.sprintStaminaDissipationFactor \t0.2\n"},
		{"objects/weapons/handheld/eu_sni/Weapon.desc",
			"<weapon>\n\t<name locid=\"KILLMESSAGE_WEAPON_eu_sni\">Dummy</name>\n"
			"\t<description locid=\"WEAPON_DESCRIPTION_eu_sni\">Dummy</description>\n</weapon>\n"}};
	bindings.readFile = [&files](const std::string& path, std::string& text) {
		const auto it = files.find(path);
		if (it == files.end()) {
			return false;
		}
		text = it->second;
		return true;
	};
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Logic", "getRandomCreditsTexture")).empty());
	call(vm, natives, "dice.bf2.Logic", "cacheCredits");
	CHECK(vm.toString(call(vm, natives, "dice.bf2.Logic", "getRandomCreditsTexture")) == "images/credits/2.png");

	// The equipment of menuTeams.con's kits.
	menu::MenuHost host;
	host.teams = {{"EU", "objects/kits/eu", {"EU_Recon.con"}}};
	bindings.menuHost = &host;
	const auto profile = [&](const char* member, std::vector<avm1::Value> args) {
		return call(vm, natives, "dice.bf2.Profile", member, std::move(args));
	};
	CHECK(vm.toString(profile("getEquipmentName", {avm1::Value("EU_SNI")})) == "KILLMESSAGE_WEAPON_eu_sni");
	CHECK(vm.toString(profile("getEquipmentDescription", {avm1::Value("eu_sni")})) == "WEAPON_DESCRIPTION_eu_sni");
	CHECK(vm.toString(profile("getEquipmentName", {avm1::Value("Knife")})) == "Knife"); // no Weapon.desc
	CHECK(vm.toString(profile("getEquipmentName", {avm1::Value("nothing")})).empty());
	CHECK(std::fabs(vm.toNumber(profile("getSprint", {avm1::Value(0), avm1::Value(0)})) - 0.8) < 1e-6);
	CHECK(profile("setSelectedEquipment", {avm1::Value("eu_sni")}).isUndefined());

	// The probes, as on supported hardware.
	CHECK(vm.toNumber(call(vm, natives, "dice.bf2.VideoSettings", "detectVideoScheme")) == 2);
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.VideoSettings", "isRunningWithUnsupportedDrivers")));
	CHECK(!avm1::toBoolean(call(vm, natives, "dice.bf2.AudioSettings", "isInCriticalState")));
}

// The menu's setPlayedVOHelp: a key listed once (any case), saved to
// General.con, and then reported played by checkPlayedVOHelp.
TEST(MenuBindings_SetPlayedVOHelpPersists)
{
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "bf2142_menu_playedhelp_test";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir / "Default");
	Fake fake;
	NativeRegistry natives;
	menu::MenuBindings bindings(natives, fake.services());
	menu::SettingsObjects objects;
	objects.setDirectory(dir.string(), "Default");
	bindings.setSettingsObjects(&objects);
	avm1::Interpreter vm;
	const auto gs = [&](const char* member, const char* key) {
		return call(vm, natives, "dice.bf2.GeneralSettings", member, {avm1::Value(key)});
	};
	CHECK(!avm1::toBoolean(gs("checkPlayedVOHelp", "HUD_HELP_Menu")));
	gs("setPlayedVOHelp", "HUD_HELP_Menu");
	gs("setPlayedVOHelp", "hud_help_menu");
	CHECK(avm1::toBoolean(gs("checkPlayedVOHelp", "HUD_HELP_MENU")));
	CHECK(objects.list("GeneralSettings.PlayedVOHelp").size() == 1);
	std::ifstream in(dir / "Default" / "General.con");
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	CHECK(text.find("GeneralSettings.setPlayedVOHelp \"HUD_HELP_Menu\"") != std::string::npos);
	std::filesystem::remove_all(dir);
}

// SwiffPlayer's language -> LCID table (0x10007730, RendDX9 0x1017af30) and
// the locale defaults GetNumberFormatA / GetDateFormatA / GetTimeFormatA
// give the menus (0x10007c60, 0x10007b70, 0x10007bf0, 0x10007aa0).
TEST(LocaleFormat_LanguagesAndFormats)
{
	CHECK(io::languageLcid("English") == 0x409);
	CHECK(io::languageLcid("German") == 0x407);
	CHECK(io::languageLcid("Thai") == 0x41e);
	CHECK(io::languageLcid("Chinese") == 0xc04);
	// The game's own Chinese names aren't in the table: LCID 0, the user's
	// default locale (English's here).
	CHECK(io::languageLcid("Chinese_Simplified") == 0);
	CHECK(io::languageLcid("english") == 0);
	// Numbers: the separators, grouping by three, two decimals rounded.
	CHECK(io::formatNumber("1234.50", 0x409) == "1,234.50");
	CHECK(io::formatNumber("1234.50", 0x407) == "1.234,50");
	CHECK(io::formatNumber("1234567.5", 0x40c) == "1\xc2\xa0" "234\xc2\xa0" "567,50");
	CHECK(io::formatNumber("0.5", 0x409) == "0.50");
	CHECK(io::formatNumber(".125", 0x409) == "0.13");
	CHECK(io::formatNumber("9.999", 0x409) == "10.00");
	CHECK(io::formatNumber("-3.14159", 0x407) == "-3,14");
	CHECK(io::formatNumber("12", 0) == "12.00");
	CHECK(io::formatNumber("abc", 0x409) == "abc"); // not a number: unchanged
	// Dates and times on 5 March 2007, 14:07:09.
	std::tm t {};
	t.tm_year = 107;
	t.tm_mon = 2;
	t.tm_mday = 5;
	t.tm_hour = 14;
	t.tm_min = 7;
	t.tm_sec = 9;
	CHECK(io::formatDate(t, 0x409) == "3/5/2007");
	CHECK(io::formatDate(t, 0x407) == "05.03.2007");
	CHECK(io::formatDate(t, 0x41d) == "2007-03-05");
	CHECK(io::formatDate(t, 0x413) == "5-3-2007");
	CHECK(io::formatDate(t, 0x41e) == "5/3/2550"); // the Buddhist era
	CHECK(io::formatTime(t, 0x409, true) == "2:07:09 PM");
	CHECK(io::formatTime(t, 0x409, false) == "2:07 PM");
	CHECK(io::formatTime(t, 0x407, false) == "14:07");
	CHECK(io::formatTime(t, 0x410, true) == "14.07.09");
	CHECK(io::formatTime(t, 0x412, false) == "\xec\x98\xa4\xed\x9b\x84 2:07");
	CHECK(io::formatDate(std::time_t(0), 0x409).empty() && io::formatDateTime(std::time_t(0), 0x409).empty());
	const std::time_t when = 1200000000;
	CHECK(io::formatDateTime(when, 0x407) == io::formatDate(when, 0x407) + " " + io::formatTime(when, 0x407, true));
}

// A server's texts kept in the profile (the demo notice's bookmark, a
// favourite's name: port addition, consoleQuotable): quotes, line breaks,
// ';' and a redirect stay inside their argument, so Profile.con and
// General.con run back as the same calls and nothing else, and the text
// comes back as close as the console can hold it. The bookmarks keep the
// newest MenuBindings::kMaxDemoBookmarks.
TEST(MenuBindings_ServerTextInTheProfile)
{
	namespace fs = std::filesystem;
	const fs::path scratch = fs::temp_directory_path() / "bf2142_server_text_test";
	fs::remove_all(scratch);
	const char* previousConfig = std::getenv("BF2142_CONFIG_DIR");
	const std::string savedConfig = previousConfig ? previousConfig : "";
	test::setEnv("BF2142_CONFIG_DIR", scratch.string().c_str());
	const std::string dir = menu::SettingsObjects::defaultDirectory();
	CHECK(fs::path(dir).parent_path() == scratch);

	const std::string hostile = "Evil\" 0\nCanary.fire\r\nvar v_pwned = 1\r\"; Canary.fire; \" > pwned.txt\tend";
	const std::string map = "Minsk\" \"x\nbeginRem";
	const std::string url = "http://x/\"\nCanary.fire\n";
	const std::string kept = menu::consoleQuotable(hostile);
	CHECK(kept == "Evil' 0 Canary.fire  var v_pwned = 1 '; Canary.fire; '> pwned.txt end");
	CHECK(menu::consoleQuotable(kept) == kept); // the same text comes back unchanged
	CHECK(menu::consoleQuotable("a>b >> c") == "a>b>> c");
	CHECK(menu::consoleQuotable(std::string(300, 'x'), menu::kMaxServerText).size() == menu::kMaxServerText);
	CHECK(menu::consoleQuotable("\xc3\xa9\xc3\xa9", 3) == "\xc3\xa9"); // not inside a UTF-8 sequence

	{
		Fake fake;
		NativeRegistry natives;
		menu::MenuBindings bindings(natives, fake.services());
		menu::SettingsObjects objects;
		objects.setDirectory(dir);
		bindings.setSettingsObjects(&objects);
		avm1::Interpreter vm;
		bindings.addDemoBookmark(hostile, map, url, 1200000000);
		CHECK(avm1::toBoolean(call(vm, natives, "dice.bf2.Multiplay", "addFavourite",
			{avm1::Value(hostile), avm1::Value("192.168.1.20"), avm1::Value(16567)})));
		// A list entry put in as it came, without the quoting, is still
		// written as its one call.
		objects.setList("GeneralSettings.ServerHistory", {"\"10.0.0.1\" 1\nCanary.fire 2 \"a\"\r\nCanary.fire 0"});
		CHECK(objects.save());
	}
	const auto lines = [](const fs::path& path) {
		std::ifstream in(path);
		std::vector<std::string> out;
		for (std::string line; std::getline(in, line);) {
			out.push_back(line);
		}
		return out;
	};
	const auto profileLines = lines(fs::path(dir) / "0001" / "Profile.con");
	const auto generalLines = lines(fs::path(dir) / "0001" / "General.con");
	CHECK(!profileLines.empty() && !generalLines.empty());
	int bookmarkLines = 0, favouriteLines = 0;
	for (const std::string& line : profileLines) {
		CHECK(line.rfind("LocalProfile.", 0) == 0);
		bookmarkLines += line.rfind("LocalProfile.addDemoBookmark ", 0) == 0;
	}
	for (const std::string& line : generalLines) {
		CHECK(line.rfind("GeneralSettings.", 0) == 0);
		favouriteLines += line.rfind("GeneralSettings.addFavouriteServer ", 0) == 0;
	}
	CHECK(bookmarkLines == 1 && favouriteLines == 1);

	// Run back by a new game: only the profile's own calls, nothing else.
	{
		Console console;
		bool fired = false;
		ConsoleMethod canary;
		canary.name = "Canary.fire";
		canary.access = ConsoleAccess::Anyone;
		canary.maxArgs = 12;
		canary.invoke = [&fired](const std::vector<std::string>&) {
			fired = true;
			return std::string();
		};
		console.registerMethod(std::move(canary));
		std::string output;
		console.execute("Canary.fire", output, ConsoleAccess::Anyone);
		CHECK(fired); // the canary works
		fired = false;
		std::vector<std::string> ran;
		console.setLineFilter([&ran](const std::string& line) {
			ran.push_back(line);
			return false;
		});
		menu::SettingsObjects loaded;
		loaded.registerConsole(console);
		loaded.setDirectory(dir);
		const std::string profileBefore = [&] {
			std::ifstream in(fs::path(dir) / "0001" / "Profile.con");
			std::stringstream text;
			text << in.rdbuf();
			return text.str();
		}();
		CHECK(loaded.load(console));
		CHECK(!fired);
		std::string value;
		CHECK(!console.getVariable("v_pwned", value));
		for (const std::string& line : ran) {
			CHECK(line.rfind("Canary", 0) != 0 && line.rfind("var", 0) != 0 && line.rfind("beginRem", 0) != 0);
		}
		CHECK(!fs::exists("pwned.txt") && !fs::exists(fs::path(dir) / "0001" / "pwned.txt"));
		// The texts as kept, each its own argument.
		Fake fake;
		NativeRegistry natives;
		menu::MenuBindings bindings(natives, fake.services());
		bindings.setSettingsObjects(&loaded);
		const auto favourites = bindings.favouriteServers();
		CHECK(favourites.size() == 1 && favourites[0].name == kept && favourites[0].ip == "192.168.1.20" && favourites[0].port == 16567);
		const auto& marks = loaded.list("LocalProfile.DemoBookmark");
		CHECK(marks.size() == 1);
		CHECK(marks.size() == 1
			&& marks[0] == menu::quotedConsoleArgument(hostile) + " " + menu::quotedConsoleArgument(map) + " "
					+ menu::quotedConsoleArgument(url) + " 1200000000");
		CHECK(loaded.list("GeneralSettings.ServerHistory").size() == 1);
		// Written again, the same file.
		CHECK(loaded.profileScript() == profileBefore);
	}

	// The bookmarks: the newest kMaxDemoBookmarks, the oldest dropped.
	{
		Fake fake;
		NativeRegistry natives;
		menu::MenuBindings bindings(natives, fake.services());
		menu::SettingsObjects objects;
		bindings.setSettingsObjects(&objects);
		const size_t limit = menu::MenuBindings::kMaxDemoBookmarks;
		for (size_t i = 0; i < limit + 50; ++i) {
			bindings.addDemoBookmark("Server " + std::to_string(i), "Minsk", "u", static_cast<uint32_t>(i));
		}
		const auto& marks = objects.list("LocalProfile.DemoBookmark");
		CHECK(marks.size() == limit);
		CHECK(!marks.empty() && marks.front() == "\"Server 50\" \"Minsk\" \"u\" 50");
		CHECK(!marks.empty() && marks.back() == "\"Server " + std::to_string(limit + 49) + "\" \"Minsk\" \"u\" " + std::to_string(limit + 49));
	}

	if (savedConfig.empty()) {
		test::unsetEnv("BF2142_CONFIG_DIR");
	} else {
		test::setEnv("BF2142_CONFIG_DIR", savedConfig.c_str());
	}
	fs::remove_all(scratch);
}
