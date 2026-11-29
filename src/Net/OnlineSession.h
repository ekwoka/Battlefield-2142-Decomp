// The whole login a retail client does before it joins a server, against
// the configured services (OnlineConfig.h):
//   1. FESL (Fesl.h): Hello, Login, GetSubAccounts (the menu's account
//      page, EAOnlineManager 0x004a1d70 cases 1-3);
//   2. FESL LoginSubAccount (the soldier: its profile id, and the name's
//      checksum, 0x004a1d70 case 0xb) and GameSpyPreAuth (case 0x13: the
//      ticket and challenge);
//   3. GameSpy Presence (GameSpyPresence.h): the pre-authenticated login
//      with that ticket (0x0048b880), whose login ticket is the auth the
//      game server is shown (0x0048b350 -> EAOnlineManager slot 0x70).
// Then both connections stay open (keepAlive: a thread answering FESL's
// pings and reading GP's keep-alives) while the game runs, as the retail
// client keeps them; logout() says goodbye.
#pragma once

#include "Fesl.h"
#include "GameSpyPresence.h"
#include "OnlineConfig.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace dice::hfe::net {

// What a game connection needs from the login (GameClientOptions).
struct OnlineIdentity {
	std::string soldier;
	long profileId = 0;
	uint32_t nameChecksum = 0;
	std::string loginTicket; // GP's "lt"
	std::string cdKey;
	bool valid() const { return profileId > 0; }
};

// Which request of a sequence failed and how (FESL's errorCode, 0 when
// the service wasn't reached or didn't answer, and its field errors).
struct FeslFailure {
	std::string txn;
	long code = 0;
	std::vector<std::pair<std::string, long>> fields;
	// No reply in the request's time with the connection open (retail's
	// SDK completes such a transaction with -0x66, 0x00833450, which
	// 0x004a1730 makes LOCERROR_servertimeout).
	bool timedOut = false;
};

class OnlineSession {
public:
	OnlineSession();
	~OnlineSession();
	// Step 1. `error` says what failed; `feslError` the errorCode (0 when
	// the service wasn't reached or answered oddly).
	std::optional<FeslAccount> loginAccount(const std::string& name, const std::string& password, std::string* error = nullptr,
		long* feslError = nullptr);
	// Steps 2 and 3 (the first soldier when `soldier` is empty).
	bool loginSoldier(const std::string& soldier, std::string* error = nullptr, long* feslError = nullptr);

	// The menu's account pages (Fesl.h; EAOnlineManager 0x004a3ff0,
	// 0x004a3870, 0x004a3c00, 0x004a3620). The connection stays open from
	// the preparation on (pings answered) as the retail client keeps it.
	// Connects (and says Hello) unless connected, and fetches the terms
	// and the countries unless it has them.
	bool prepareAccountCreation(std::string* error = nullptr, FeslFailure* failure = nullptr);
	const std::string& termsOfService() const { return m_tos; }
	const std::vector<FeslCountry>& countries() const { return m_countries; }
	// AddAccount, Login and RegisterGame on the prepared connection; the
	// new account is logged in (no soldiers yet).
	std::optional<FeslAccount> createAccount(const FeslNewAccount& account, std::string* error = nullptr,
		FeslFailure* failure = nullptr);
	// AddSubAccount, then the new soldier logged in (LoginSubAccount,
	// GetSubAccounts, GetAccount, GameSpyPreAuth, GameSpy Presence).
	bool createSoldier(const std::string& soldier, std::string* error = nullptr, FeslFailure* failure = nullptr);
	// DisableSubAccount and GetSubAccounts.
	bool disableSoldier(const std::string& soldier, std::string* error = nullptr, FeslFailure* failure = nullptr);
	// The login page's RETRIEVE DETAILS (EAOnlineManager 0x004a36f0 and
	// 0x004a37b0): connects (and says Hello) unless connected, then
	// SendAccountName with the address or SendPassword with the account
	// name. True when the service took it (it mails the details).
	bool retrieveAccountName(const std::string& email, std::string* error = nullptr, FeslFailure* failure = nullptr)
	{
		return retrieve(false, email, error, failure);
	}
	bool retrievePassword(const std::string& name, std::string* error = nullptr, FeslFailure* failure = nullptr)
	{
		return retrieve(true, name, error, failure);
	}
	// All three with the configured credentials (or the ones given).
	bool login(const std::string& name, const std::string& password, const std::string& soldier, std::string* error = nullptr);
	void keepAlive();
	void logout();
	// Services other than the configured ones (tests' emulators).
	void setEndpoints(const OnlineEndpoints& endpoints) { m_endpoints = endpoints; }
	void setCdKey(const std::string& key) { m_cdKey = key; }
	// How long RETRIEVE DETAILS waits for its reply (retail's 10 s,
	// 0x004a2770; shorter in tests).
	void setRetrievalTimeout(int milliseconds) { m_retrievalTimeout = milliseconds; }

	const FeslAccount& account() const { return m_account; }
	OnlineIdentity identity() const;
	bool loggedIn() const { return m_identity.valid(); }
	// Progress lines ("fesl: logged in as ...").
	std::function<void(const std::string&)> onLog;

private:
	void log(const std::string& text) const;
	OnlineEndpoints endpoints() const;
	bool connectFesl(std::string* error);
	// The connection and its Hello unless connected (m_mutex held).
	bool ensureConnected(std::string* error, FeslFailure* failure);
	bool retrieve(bool password, const std::string& value, std::string* error, FeslFailure* failure);
	// GameSpyPreAuth and GameSpy Presence for a soldier logged in to FESL.
	bool presence(OnlineIdentity identity, std::string* error, FeslFailure* failure);
	std::string m_tos;
	std::vector<FeslCountry> m_countries;
	mutable std::mutex m_mutex;
	FeslClient m_fesl;
	GpClient m_gp;
	FeslAccount m_account;
	OnlineIdentity m_identity;
	std::optional<OnlineEndpoints> m_endpoints;
	std::optional<std::string> m_cdKey;
	int m_retrievalTimeout = 10000;
	std::thread m_keepAlive;
	std::atomic<bool> m_running {false};
};

} // namespace dice::hfe::net
