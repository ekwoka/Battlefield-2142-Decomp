#include "OnlineSession.h"

#include "OnlineConfig.h"
#include "PlayerAuth.h"

#include <chrono>

namespace dice::hfe::net {

namespace {

std::string feslFailure(const std::string& step, const std::optional<FeslMessage>& reply, long* code)
{
	if (!reply) {
		return step + ": no reply";
	}
	if (code) {
		*code = reply->errorCode();
	}
	return step + ": " + feslErrorName(reply->errorCode()) + " (" + reply->get("errorCode") + ")";
}

// The failure of `txn` (no reply: code 0).
std::string failed(const std::string& txn, const std::optional<FeslMessage>& reply, FeslFailure* failure)
{
	if (failure) {
		*failure = {};
		failure->txn = txn;
		if (reply) {
			failure->code = reply->errorCode();
			failure->fields = reply->fieldErrors();
		}
	}
	return feslFailure(txn, reply, nullptr);
}

bool good(const std::optional<FeslMessage>& reply) { return reply && !reply->isError(); }

} // namespace

OnlineSession::OnlineSession()
{
	m_fesl.onLog = [this](const std::string& line) { log(line); };
}

OnlineSession::~OnlineSession() { logout(); }

void OnlineSession::log(const std::string& text) const
{
	if (onLog) {
		onLog(text);
	}
}

OnlineEndpoints OnlineSession::endpoints() const { return m_endpoints ? *m_endpoints : onlineConfig().endpoints; }

bool OnlineSession::connectFesl(std::string* error)
{
	const OnlineEndpoints e = endpoints();
	std::string why;
	if (!m_fesl.connect(e.fesl.host, e.fesl.port, 10, &why, e.feslTls)) {
		if (error) {
			*error = "FESL " + e.fesl.text() + ": " + why;
		}
		log("fesl: not connected: " + why);
		return false;
	}
	log("fesl: connected to " + e.fesl.text() + (e.feslTls ? " (TLS)" : " (plain TCP)"));
	return true;
}

std::optional<FeslAccount> OnlineSession::loginAccount(const std::string& name, const std::string& password, std::string* error,
	long* feslError)
{
	logout();
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto fail = [&](const std::string& why) -> std::optional<FeslAccount> {
		if (error) {
			*error = why;
		}
		return std::nullopt;
	};
	m_account = {};
	m_identity = {};
	std::string why;
	if (!connectFesl(&why)) {
		return fail(why);
	}
	auto reply = m_fesl.hello();
	if (!good(reply)) {
		return fail(feslFailure("hello", reply, feslError));
	}
	reply = m_fesl.login(name, password);
	if (!good(reply)) {
		return fail(feslFailure("login", reply, feslError));
	}
	m_account.displayName = reply->text("displayName");
	m_account.lkey = reply->text("lkey");
	m_account.userId = reply->number("userId");
	m_account.profileId = reply->number("profileId");
	reply = m_fesl.subAccounts();
	if (!good(reply)) {
		return fail(feslFailure("sub-accounts", reply, feslError));
	}
	m_account.soldiers = reply->list("subAccounts");
	log("fesl: logged in as " + m_account.displayName + " (user " + std::to_string(m_account.userId) + ", "
		+ std::to_string(m_account.soldiers.size()) + " soldiers)");
	return m_account;
}

bool OnlineSession::presence(OnlineIdentity identity, std::string* error, FeslFailure* failure)
{
	const auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	auto reply = m_fesl.gameSpyPreAuth();
	if (!good(reply)) {
		return fail(failed("GameSpyPreAuth", reply, failure));
	}
	const std::string ticket = reply->text("ticket");
	const std::string challenge = reply->text("challenge");
	const OnlineEndpoints e = endpoints();
	std::string why;
	if (!m_gp.connect(e.gpcm.host, e.gpcm.port, 10, &why)) {
		if (failure) {
			*failure = {"GP", 0, {}};
		}
		log("gpcm: cannot connect to " + e.gpcm.text() + ": " + why);
		return fail("GP " + e.gpcm.text() + ": " + why);
	}
	const auto gp = m_gp.loginPreAuthenticated(ticket, challenge, &why);
	if (!gp) {
		if (failure) {
			*failure = {"GP", 0, {}};
		}
		log("gpcm: login refused: " + why);
		return fail("GP login: " + why);
	}
	identity.loginTicket = gp->loginTicket;
	log("gpcm: logged in as " + gp->uniquenick + " (profile " + std::to_string(gp->profileId) + ", login ticket "
		+ std::to_string(gp->loginTicket.size()) + " characters)");
	m_identity = identity;
	return true;
}

bool OnlineSession::loginSoldier(const std::string& soldier, std::string* error, long* feslError)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	if (!m_fesl.connected()) {
		return fail("not logged in to the account service");
	}
	const std::string nick = soldier.empty() && !m_account.soldiers.empty() ? m_account.soldiers.front() : soldier;
	if (nick.empty()) {
		return fail("the account has no soldiers");
	}
	auto reply = m_fesl.loginSubAccount(nick);
	if (!good(reply)) {
		return fail(feslFailure("soldier login", reply, feslError));
	}
	OnlineIdentity identity;
	identity.soldier = nick;
	identity.profileId = reply->number("profileId");
	identity.nameChecksum = nameChecksum(nick); // 0x004a1d70 case 0xb -> 0x005795f0
	identity.cdKey = m_cdKey ? *m_cdKey : onlineConfig().credentials.cdKey;
	log("fesl: soldier " + nick + " (profile " + std::to_string(identity.profileId) + ")");
	FeslFailure failure;
	if (!presence(identity, error, &failure)) {
		if (feslError) {
			*feslError = failure.code;
		}
		return false;
	}
	return true;
}

bool OnlineSession::prepareAccountCreation(std::string* error, FeslFailure* failure)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		const auto fail = [&](const std::string& why) {
			if (error) {
				*error = why;
			}
			return false;
		};
		if (failure) {
			*failure = {};
		}
		// 0x004a3ff0's steps 0, 1 and 2: the connection (0x004a0270), then
		// GetTos and GetCountryList unless they were fetched before.
		if (!m_fesl.connected()) {
			std::string why;
			if (!connectFesl(&why)) {
				if (failure) {
					failure->txn = "connect";
				}
				return fail(why);
			}
			auto reply = m_fesl.hello();
			if (!good(reply)) {
				return fail(failed("Hello", reply, failure));
			}
		}
		if (m_tos.empty()) {
			auto reply = m_fesl.termsOfService();
			if (!good(reply)) {
				return fail(failed("GetTos", reply, failure));
			}
			m_tos = feslTermsText(reply->text("tos"));
		}
		if (m_countries.empty()) {
			auto reply = m_fesl.countryList();
			if (!good(reply)) {
				return fail(failed("GetCountryList", reply, failure));
			}
			m_countries = feslCountries(*reply);
		}
		log("fesl: account creation ready (" + std::to_string(m_countries.size()) + " countries, terms "
			+ std::to_string(m_tos.size()) + " characters)");
	}
	keepAlive();
	return true;
}

std::optional<FeslAccount> OnlineSession::createAccount(const FeslNewAccount& account, std::string* error, FeslFailure* failure)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto fail = [&](const std::string& why) -> std::optional<FeslAccount> {
		if (error) {
			*error = why;
		}
		return std::nullopt;
	};
	if (failure) {
		*failure = {};
	}
	// 0x004a2770: a request other than the connection's without one
	// fails at once (error 2, no connection).
	if (!m_fesl.connected()) {
		if (failure) {
			failure->txn = "connect";
		}
		return fail("not connected to the account service");
	}
	auto reply = m_fesl.addAccount(account);
	if (!good(reply)) {
		return fail(failed("AddAccount", reply, failure));
	}
	log("fesl: account " + account.name + " created (user " + reply->get("userId") + ")");
	reply = m_fesl.login(account.name, account.password, 10000, true);
	if (!good(reply)) {
		return fail(failed("Login", reply, failure));
	}
	m_account = {};
	m_identity = {};
	m_account.displayName = reply->text("displayName");
	m_account.lkey = reply->text("lkey");
	m_account.userId = reply->number("userId");
	m_account.profileId = reply->number("profileId");
	const std::string cdKey = m_cdKey ? *m_cdKey : onlineConfig().credentials.cdKey;
	reply = m_fesl.registerGame(cdKey, account.name, account.password);
	if (!good(reply)) {
		return fail(failed("RegisterGame", reply, failure));
	}
	log("fesl: logged in as " + m_account.displayName + " (user " + std::to_string(m_account.userId) + ", a new account)");
	return m_account;
}

bool OnlineSession::createSoldier(const std::string& soldier, std::string* error, FeslFailure* failure)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	if (failure) {
		*failure = {};
	}
	if (!m_fesl.connected()) {
		if (failure) {
			failure->txn = "connect";
		}
		return fail("not logged in to the account service");
	}
	// 0x004a3c00's steps 4, 0xb, 0xd, 0xe and 0x13.
	auto reply = m_fesl.addSubAccount(soldier);
	if (!good(reply)) {
		return fail(failed("AddSubAccount", reply, failure));
	}
	reply = m_fesl.loginSubAccount(soldier);
	if (!good(reply)) {
		return fail(failed("LoginSubAccount", reply, failure));
	}
	OnlineIdentity identity;
	identity.soldier = soldier;
	identity.profileId = reply->number("profileId");
	identity.nameChecksum = nameChecksum(soldier);
	identity.cdKey = m_cdKey ? *m_cdKey : onlineConfig().credentials.cdKey;
	reply = m_fesl.subAccounts();
	if (!good(reply)) {
		return fail(failed("GetSubAccounts", reply, failure));
	}
	m_account.soldiers = reply->list("subAccounts");
	reply = m_fesl.getAccount();
	if (!good(reply)) {
		return fail(failed("GetAccount", reply, failure));
	}
	log("fesl: soldier " + soldier + " created (profile " + std::to_string(identity.profileId) + "; the account has "
		+ std::to_string(m_account.soldiers.size()) + ")");
	return presence(identity, error, failure);
}

bool OnlineSession::disableSoldier(const std::string& soldier, std::string* error, FeslFailure* failure)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	if (failure) {
		*failure = {};
	}
	if (!m_fesl.connected()) {
		if (failure) {
			failure->txn = "connect";
		}
		return fail("not logged in to the account service");
	}
	auto reply = m_fesl.disableSubAccount(soldier);
	if (!good(reply)) {
		return fail(failed("DisableSubAccount", reply, failure));
	}
	reply = m_fesl.subAccounts();
	if (!good(reply)) {
		return fail(failed("GetSubAccounts", reply, failure));
	}
	m_account.soldiers = reply->list("subAccounts");
	log("fesl: soldier " + soldier + " removed (the account has " + std::to_string(m_account.soldiers.size()) + ")");
	return true;
}

bool OnlineSession::login(const std::string& name, const std::string& password, const std::string& soldier, std::string* error)
{
	return loginAccount(name, password, error) && loginSoldier(soldier, error);
}

void OnlineSession::keepAlive()
{
	if (m_running.exchange(true)) {
		return;
	}
	m_keepAlive = std::thread([this] {
		while (m_running) {
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_fesl.pump(0);
				m_gp.pump(0);
			}
			for (int i = 0; i < 10 && m_running; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}
		}
	});
}

void OnlineSession::logout()
{
	m_running = false;
	if (m_keepAlive.joinable()) {
		m_keepAlive.join();
	}
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_gp.connected()) {
		m_gp.logout();
	}
	if (m_fesl.connected()) {
		m_fesl.goodbye();
	}
	m_identity = {};
}

OnlineIdentity OnlineSession::identity() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_identity;
}

} // namespace dice::hfe::net
