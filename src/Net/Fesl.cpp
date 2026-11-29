#include "Fesl.h"

#include "OnlineConfig.h"
#include "PlayerAuth.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstring>

namespace dice::hfe::net {

namespace {

constexpr size_t kHeaderSize = 12;
// The client's id word: 0xC0000000 with the transaction number (servers
// answer with 0x80000000 and their own count; OpenSpy reads only TID).
constexpr uint32_t kClientRequest = 0xc0000000;

void put32(std::vector<uint8_t>& out, uint32_t v)
{
	for (int shift = 24; shift >= 0; shift -= 8) {
		out.push_back(static_cast<uint8_t>(v >> shift));
	}
}

uint32_t get32(const uint8_t* p)
{
	return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

int hexDigit(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

} // namespace

const char* feslErrorName(long code)
{
	switch (code) {
	case 21: return "invalid field";
	case 99: return "system error";
	case 101: return "no such account";
	case 122: return "wrong password";
	// 0x004a1d70 case 0x11 takes it, as 21, for SendAccountName's
	// LOCERROR_emailnotfound (OpenSpy has no such code).
	case 142: return "no account with that email";
	case 160: return "the name is taken";
	case 163: return "no more soldiers";
	case 182: return "no error";
	default: return "error";
	}
}

std::string feslLogValue(const std::string& key, const std::string& value)
{
	// The secrets: passwords, the CD key (RegisterGame's code), the
	// remembered login, session keys and GameSpy's ticket.
	static const char* const secrets[] = {"password", "encryptedInfo", "code", "lkey", "ticket", "challenge", "sessionKey"};
	for (const char* secret : secrets) {
		if (key == secret) {
			return "***";
		}
	}
	if ((key == "email" || key == "parentalEmail") && !value.empty()) {
		const size_t at = value.find('@');
		return value.substr(0, at == 0 ? 0 : 1) + "***" + (at == std::string::npos ? std::string() : value.substr(at));
	}
	return value;
}

std::string feslEscape(const std::string& value)
{
	// 0x008097d0: the table 0x009c17a0's bit 1 marks the bytes written
	// as %xx (0x00-0x1f, '"', '%', '=', 0x7f), digits from 0x009c18a0.
	static const char digits[] = "0123456789abcdef";
	const bool quoted = value.find_first_of(" ,") != std::string::npos;
	std::string out = quoted ? "\"" : "";
	for (const char ch : value) {
		const auto c = static_cast<unsigned char>(ch);
		if (c < 0x20 || c == '"' || c == '%' || c == '=' || c == 0x7f) {
			out += '%';
			out += digits[c >> 4];
			out += digits[c & 15];
		} else {
			out += ch;
		}
	}
	if (quoted) {
		out += '"';
	}
	return out;
}

long feslNumber(const std::string& value)
{
	// 0x00807c60.
	size_t i = 0;
	long sign = 1, base = 10;
	if (i < value.size() && value[i] == '-') {
		sign = -1;
		++i;
	} else if (i < value.size() && (value[i] == '$' || value[i] == '+')) {
		base = value[i] == '$' ? 16 : 10;
		++i;
	}
	long n = 0;
	for (; i < value.size(); ++i) {
		const int d = hexDigit(value[i]);
		if (d < 0 || d >= base) {
			break;
		}
		n = n * base + d;
	}
	return n * sign;
}

std::vector<std::pair<std::string, long>> FeslMessage::fieldErrors() const
{
	// 0x00801ac0: until a fieldName is missing.
	std::vector<std::pair<std::string, long>> out;
	for (int i = 0;; ++i) {
		const std::string at = "errorContainer." + std::to_string(i) + ".";
		if (!find(at + "fieldName")) {
			return out;
		}
		const std::string* error = find(at + "fieldError");
		out.emplace_back(text(at + "fieldName"), error ? feslNumber(feslUnquote(*error)) : -1);
	}
}

std::vector<FeslCountry> feslCountries(const FeslMessage& reply)
{
	// 0x00801e90 / 0x00801c40: until a description is missing; the age
	// limits 18 and 13 when not given (OpenSpy gives none).
	std::vector<FeslCountry> out;
	for (int i = 0;; ++i) {
		const std::string at = "countryList." + std::to_string(i) + ".";
		if (!reply.find(at + "description")) {
			return out;
		}
		FeslCountry c;
		c.description = reply.text(at + "description");
		c.isoCode = reply.text(at + "ISOCode");
		c.parentalControlAgeLimit = static_cast<int>(reply.number(at + "parentalControlAgeLimit", 18));
		c.registrationAgeLimit = static_cast<int>(reply.number(at + "registrationAgeLimit", 13));
		out.push_back(c);
	}
}

std::string feslTermsText(const std::string& tos)
{
	// 0x004a0360.
	std::string s = tos;
	if (const size_t body = s.find("<body"); body != std::string::npos) {
		const size_t end = s.find('>', body);
		s = end == std::string::npos ? std::string() : s.substr(end + 1);
	}
	s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '\n' || c == '\r'; }), s.end());
	for (size_t at = s.find("<br>"); at != std::string::npos; at = s.find("<br>", at)) {
		s.replace(at, 4, "\n");
	}
	for (size_t at = s.find("<a "); at != std::string::npos; at = s.find("<a ", at)) {
		const size_t url = s.find("http://", at);
		const size_t urlEnd = url == std::string::npos ? std::string::npos : s.find_first_of("\" >", url);
		if (url == std::string::npos || urlEnd == std::string::npos) {
			break;
		}
		const std::string link = " ( " + s.substr(url, urlEnd - url) + " ) ";
		const size_t tagEnd = s.find('>', at);
		s.erase(at, tagEnd == std::string::npos ? std::string::npos : tagEnd - at + 1);
		const size_t close = s.find("</a", at);
		if (close == std::string::npos) {
			break;
		}
		const size_t closeEnd = s.find('>', close);
		s.replace(close, closeEnd == std::string::npos ? std::string::npos : closeEnd - close + 1, link);
	}
	// The other tags: each '<' to the first '>' of the text (0x004a0360
	// looks for it from the start, so a stray '>' before the tag drops
	// the rest).
	for (size_t at = s.find('<'); at != std::string::npos; at = s.find('<', at)) {
		const size_t end = s.find('>');
		s.erase(at, end == std::string::npos || end < at ? std::string::npos : end - at + 1);
	}
	return s;
}

const std::string* FeslMessage::find(const std::string& key) const
{
	for (const auto& [name, value] : fields) {
		if (name == key) {
			return &value;
		}
	}
	return nullptr;
}

std::string FeslMessage::get(const std::string& key) const
{
	const std::string* value = find(key);
	return value ? *value : std::string();
}

std::string FeslMessage::text(const std::string& key) const { return feslUnquote(get(key)); }

long FeslMessage::number(const std::string& key, long otherwise) const
{
	const std::string* value = find(key);
	return value && !value->empty() ? std::strtol(value->c_str(), nullptr, 10) : otherwise;
}

std::vector<std::string> FeslMessage::list(const std::string& name) const
{
	std::vector<std::string> values;
	const long count = number(name + ".[]");
	for (long i = 0; i < count; ++i) {
		values.push_back(text(name + "." + std::to_string(i)));
	}
	return values;
}

std::string feslUnquote(const std::string& value)
{
	std::string s = value;
	if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
		s = s.substr(1, s.size() - 2);
	}
	std::string out;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '%' && i + 2 < s.size() && hexDigit(s[i + 1]) >= 0 && hexDigit(s[i + 2]) >= 0) {
			out += static_cast<char>(hexDigit(s[i + 1]) * 16 + hexDigit(s[i + 2]));
			i += 2;
		} else {
			out += s[i];
		}
	}
	return out;
}

std::vector<uint8_t> encodeFesl(const FeslMessage& message)
{
	std::string body;
	for (const auto& [key, value] : message.fields) {
		body += key + "=" + value + "\n";
	}
	std::vector<uint8_t> out;
	put32(out, message.type);
	put32(out, message.id);
	put32(out, static_cast<uint32_t>(kHeaderSize + body.size() + 1));
	out.insert(out.end(), body.begin(), body.end());
	out.push_back(0);
	return out;
}

std::vector<FeslMessage> takeFeslMessages(std::vector<uint8_t>& buffer, bool* bad)
{
	std::vector<FeslMessage> messages;
	size_t at = 0;
	while (buffer.size() - at >= kHeaderSize) {
		const uint32_t length = get32(buffer.data() + at + 8);
		if (length < kHeaderSize || length > (1u << 20)) {
			if (bad) {
				*bad = true;
			}
			buffer.clear();
			return messages;
		}
		if (buffer.size() - at < length) {
			break;
		}
		FeslMessage message;
		message.type = get32(buffer.data() + at);
		message.id = get32(buffer.data() + at + 4);
		std::string body(reinterpret_cast<const char*>(buffer.data() + at + kHeaderSize), length - kHeaderSize);
		if (const size_t nul = body.find('\0'); nul != std::string::npos) {
			body.resize(nul);
		}
		size_t line = 0;
		while (line < body.size()) {
			size_t end = body.find('\n', line);
			if (end == std::string::npos) {
				end = body.size();
			}
			const std::string text = body.substr(line, end - line);
			const size_t equals = text.find('=');
			// A quoted value not closed on its line goes on.
			std::string* open = message.fields.empty() ? nullptr : &message.fields.back().second;
			if (open && !open->empty() && open->front() == '"' && (open->size() == 1 || open->back() != '"')) {
				*open += "\n" + text;
			} else if (equals != std::string::npos) {
				message.fields.emplace_back(text.substr(0, equals), text.substr(equals + 1));
			}
			line = end + 1;
		}
		messages.push_back(std::move(message));
		at += length;
	}
	buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(at));
	return messages;
}

bool FeslClient::connect(const std::string& host, uint16_t port, int timeoutSeconds, std::string* error, bool tls)
{
	m_received.clear();
	m_pending.clear();
	m_nextTid = 1;
	m_tls = tls;
	if (!hostAllowed(host)) {
		if (error) {
			*error = hostRefusal(host);
		}
		m_connected = false;
		return false;
	}
	if (tls) {
		m_connected = m_socket.connect(host, port, timeoutSeconds, error);
	} else {
		m_connected = m_plain.connect(host, port, timeoutSeconds);
		if (!m_connected && error) {
			*error = "cannot connect to " + host + ":" + std::to_string(port);
		}
	}
	return m_connected;
}

bool FeslClient::connectConfigured(int timeoutSeconds, std::string* error)
{
	const OnlineEndpoints& e = onlineConfig().endpoints;
	return connect(e.fesl.host, e.fesl.port, timeoutSeconds, error, e.feslTls);
}

int FeslClient::receive(int timeoutMilliseconds)
{
	return m_tls ? m_socket.receive(m_received, timeoutMilliseconds) : m_plain.receiveFor(m_received, timeoutMilliseconds);
}

bool FeslClient::send(const FeslMessage& message)
{
	if (!m_connected || !(m_tls ? m_socket.send(encodeFesl(message)) : m_plain.send(encodeFesl(message)))) {
		m_connected = false;
		return false;
	}
	return true;
}

// The server's own requests: keep-alive pings and memory checks.
void FeslClient::answer(const FeslMessage& message)
{
	if (message.type != kFeslSystem) {
		return;
	}
	const std::string txn = message.txn();
	if (txn == "Ping") {
		send({kFeslSystem, 0x80000000, {{"TXN", "Ping"}}});
	} else if (txn == "MemCheck") {
		// 0x00815360 / 0x008151c0: the result is the checked memory's hash
		// XOR the salt; with no regions asked (memcheck.[]=0) it stays empty.
		send({kFeslSystem, 0x80000000, {{"TXN", "MemCheck"}, {"result", ""}}});
	} else {
		return;
	}
	// OpenSpy parses one message per read: keep the next one apart.
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

bool FeslClient::pump(int timeoutMilliseconds)
{
	if (!m_connected) {
		return false;
	}
	if (receive(timeoutMilliseconds) < 0) {
		m_connected = false;
		return false;
	}
	bool bad = false;
	for (FeslMessage& message : takeFeslMessages(m_received, &bad)) {
		m_pending.push_back(std::move(message));
	}
	std::vector<FeslMessage> keep;
	for (FeslMessage& message : m_pending) {
		if (message.type == kFeslSystem && (message.txn() == "Ping" || message.txn() == "MemCheck")) {
			answer(message);
		} else {
			keep.push_back(std::move(message));
		}
	}
	m_pending = std::move(keep);
	if (bad) {
		m_connected = false;
	}
	return m_connected;
}

std::optional<FeslMessage> FeslClient::request(uint32_t type, std::vector<std::pair<std::string, std::string>> fields,
	int timeoutMilliseconds)
{
	const uint32_t tid = m_nextTid++;
	FeslMessage message {type, kClientRequest | tid, {}};
	message.fields.emplace_back("TXN", fields.empty() ? std::string() : fields.front().second);
	message.fields.emplace_back("TID", std::to_string(tid));
	for (size_t i = fields.empty() ? 0 : 1; i < fields.size(); ++i) {
		message.fields.emplace_back(fields[i].first, feslEscape(fields[i].second));
	}
	const std::string txn = message.fields.front().second;
	const std::string what = std::string(type == kFeslSystem ? "fsys " : "acct ") + txn + " (TID " + std::to_string(tid) + ")";
	// On a failure, what was sent too (the values as feslLogValue shows them).
	const auto report = [&](const std::string& outcome, bool failed = true) {
		if (!onLog) {
			return;
		}
		onLog("fesl: " + what + " -> " + outcome);
		if (failed) {
			std::string sent;
			for (size_t i = fields.empty() ? 0 : 1; i < fields.size(); ++i) {
				sent += std::string(sent.empty() ? "" : ", ") + fields[i].first + "=" + feslLogValue(fields[i].first, fields[i].second);
			}
			onLog("fesl: " + what + " sent: " + (sent.empty() ? std::string("no fields") : sent));
		}
	};
	m_lastTimedOut = false;
	if (!send(message)) {
		report("not sent: the connection is closed");
		return std::nullopt;
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMilliseconds);
	const auto matches = [&](const FeslMessage& reply) {
		if (reply.txn() != txn) {
			return false;
		}
		if (reply.find("TID")) {
			return reply.number("TID") == static_cast<long>(tid);
		}
		return reply.type == type;
	};
	const auto outcome = [&](const FeslMessage& reply) {
		if (!reply.isError()) {
			return std::string("ok");
		}
		std::string text = "error " + reply.get("errorCode") + " (" + feslErrorName(reply.errorCode()) + ")";
		for (const auto& [field, code] : reply.fieldErrors()) {
			text += ", " + field + " " + std::to_string(code);
		}
		return text;
	};
	for (;;) {
		// Messages that came with an earlier reply (the greeting's
		// MemCheck) are answered first.
		std::vector<FeslMessage> pending = std::move(m_pending);
		m_pending.clear();
		std::optional<FeslMessage> found;
		for (FeslMessage& reply : pending) {
			if (!found && matches(reply)) {
				found = std::move(reply);
			} else if (reply.type == kFeslSystem && (reply.txn() == "Ping" || reply.txn() == "MemCheck")) {
				answer(reply);
			} else {
				m_pending.push_back(std::move(reply));
			}
		}
		if (found) {
			report(outcome(*found), found->isError());
			return found;
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			m_lastTimedOut = true;
			report("no reply in " + (timeoutMilliseconds % 1000 ? std::to_string(timeoutMilliseconds) + " ms"
																: std::to_string(timeoutMilliseconds / 1000) + " s"));
			return std::nullopt;
		}
		if (receive(100) < 0) {
			m_connected = false;
			report("the connection closed");
			return std::nullopt;
		}
		bool bad = false;
		for (FeslMessage& reply : takeFeslMessages(m_received, &bad)) {
			m_pending.push_back(std::move(reply));
		}
		if (bad) {
			m_connected = false;
			report("a message that cannot be read; disconnected");
			return std::nullopt;
		}
	}
}

std::optional<FeslMessage> FeslClient::hello(int timeoutMilliseconds)
{
	// 0x008154f0, with what 0x004a0000 passes: the client string, the
	// language's SKU and locale, and the SDK's own version.
	return request(kFeslSystem,
		{{"TXN", "Hello"}, {"clientString", "bf2142-pc"}, {"sku", "bf2142-pc"}, {"locale", "en_US"},
			{"clientPlatform", "PC"}, {"clientVersion", "1.51"}, {"SDKVersion", "2.8.0.0"}, {"protocolVersion", "2.0"},
			{"fragmentSize", "2048"}},
		timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::login(const std::string& name, const std::string& password, int timeoutMilliseconds,
	bool returnEncryptedInfo)
{
	// 0x00801ef0 (no saved encrypted login).
	return request(kFeslAccount,
		{{"TXN", "Login"}, {"returnEncryptedInfo", returnEncryptedInfo ? "1" : "0"}, {"name", name}, {"password", password},
			{"machineId", ""}, {"macAddr", "$000000000000"}},
		timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::subAccounts(int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "GetSubAccounts"}}, timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::loginSubAccount(const std::string& soldier, int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "LoginSubAccount"}, {"name", soldier}}, timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::gameSpyPreAuth(int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "GameSpyPreAuth"}}, timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::termsOfService(int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "GetTos"}}, timeoutMilliseconds); // 0x008021c0
}

std::optional<FeslMessage> FeslClient::countryList(int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "GetCountryList"}}, timeoutMilliseconds); // 0x00802190
}

std::optional<FeslMessage> FeslClient::addAccount(const FeslNewAccount& a, int timeoutMilliseconds)
{
	// 0x00801fa0: the parental address only when there is one; the flags
	// as 0 / 1.
	std::vector<std::pair<std::string, std::string>> fields {{"TXN", "AddAccount"}, {"name", a.name}, {"password", a.password},
		{"email", a.email}, {"DOBDay", std::to_string(a.dobDay)}, {"DOBMonth", std::to_string(a.dobMonth)},
		{"DOBYear", std::to_string(a.dobYear)}, {"zipCode", a.zipCode}, {"countryCode", a.countryCode}};
	if (!a.parentalEmail.empty()) {
		fields.emplace_back("parentalEmail", a.parentalEmail);
	}
	fields.emplace_back("eaMailFlag", a.eaMailFlag ? "1" : "0");
	fields.emplace_back("thirdPartyMailFlag", a.thirdPartyMailFlag ? "1" : "0");
	return request(kFeslAccount, std::move(fields), timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::registerGame(const std::string& cdKey, const std::string& name, const std::string& password,
	int timeoutMilliseconds)
{
	// 0x00802350 as 0x004a2770's step 7 calls it: the CD key (0x00576d20
	// reads it), "GAME-BF2142", "pc" (0x00928328), the name and password.
	std::vector<std::pair<std::string, std::string>> fields {
		{"TXN", "RegisterGame"}, {"code", cdKey}, {"game", "GAME-BF2142"}, {"platform", "pc"}};
	if (!name.empty()) {
		fields.emplace_back("name", name);
	}
	if (!password.empty()) {
		fields.emplace_back("password", password);
	}
	return request(kFeslAccount, std::move(fields), timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::addSubAccount(const std::string& soldier, int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "AddSubAccount"}, {"name", soldier}}, timeoutMilliseconds); // 0x00802090
}

std::optional<FeslMessage> FeslClient::disableSubAccount(const std::string& soldier, int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "DisableSubAccount"}, {"name", soldier}}, timeoutMilliseconds); // 0x008020d0
}

std::optional<FeslMessage> FeslClient::getAccount(int timeoutMilliseconds)
{
	return request(kFeslAccount, {{"TXN", "GetAccount"}}, timeoutMilliseconds); // 0x00802490
}

std::optional<FeslMessage> FeslClient::sendAccountName(const std::string& email, int timeoutMilliseconds)
{
	// 0x00802110: the TXN 0x008017e0 names (0x00b45eec), then "email".
	return request(kFeslAccount, {{"TXN", "SendAccountName"}, {"email", email}}, timeoutMilliseconds);
}

std::optional<FeslMessage> FeslClient::sendPassword(const std::string& name, int timeoutMilliseconds)
{
	// 0x00802150: the TXN (0x00b45f88), then "name" (0x00924080, Login's).
	return request(kFeslAccount, {{"TXN", "SendPassword"}, {"name", name}}, timeoutMilliseconds);
}

void FeslClient::goodbye()
{
	if (m_connected) {
		send({kFeslSystem, kClientRequest | m_nextTid++, {{"TXN", "Goodbye"}, {"reason", "GOODBYE_CLIENT_NORMAL"}}});
	}
	m_socket.close();
	m_plain.close();
	m_connected = false;
}

std::optional<FeslSession> feslLogin(FeslClient& client, const std::string& name, const std::string& password,
	const std::string& soldier, std::string* error)
{
	const auto fail = [error](const std::string& step, const std::optional<FeslMessage>& reply) {
		if (error) {
			*error = step + (reply ? std::string(": ") + feslErrorName(reply->number("errorCode")) + " (" + reply->get("errorCode") + ")" +
										   (reply->find("errorContainer.0.fieldError") ? ": " + reply->text("errorContainer.0.fieldError") : "")
									 : ": no reply");
		}
		return std::nullopt;
	};
	if (!client.connected()) {
		std::string why;
		if (!client.connectConfigured(10, &why)) {
			if (error) {
				*error = why;
			}
			return std::nullopt;
		}
	}
	auto reply = client.hello();
	if (!reply || reply->isError()) {
		return fail("hello", reply);
	}
	reply = client.login(name, password);
	if (!reply || reply->isError()) {
		return fail("login", reply);
	}
	FeslSession session;
	session.account.displayName = reply->text("displayName");
	session.account.lkey = reply->text("lkey");
	session.account.userId = reply->number("userId");
	session.account.profileId = reply->number("profileId");
	reply = client.subAccounts();
	if (!reply || reply->isError()) {
		return fail("sub-accounts", reply);
	}
	session.account.soldiers = reply->list("subAccounts");
	session.soldier = soldier.empty() && !session.account.soldiers.empty() ? session.account.soldiers.front() : soldier;
	if (session.soldier.empty()) {
		if (error) {
			*error = "the account has no soldiers";
		}
		return std::nullopt;
	}
	reply = client.loginSubAccount(session.soldier);
	if (!reply || reply->isError()) {
		return fail("soldier login", reply);
	}
	session.soldierProfileId = reply->number("profileId");
	session.soldierNameChecksum = nameChecksum(session.soldier);
	reply = client.gameSpyPreAuth();
	if (!reply || reply->isError()) {
		return fail("GameSpy pre-authentication", reply);
	}
	session.ticket = reply->text("ticket");
	session.challenge = reply->text("challenge");
	return session;
}

} // namespace dice::hfe::net
