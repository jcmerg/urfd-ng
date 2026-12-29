// CredentialService -- logins from a program of the operator, see CredentialStore.h
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <iostream>

#include "Global.h"

static constexpr auto kAskAgain = std::chrono::seconds(10);	// a question without an answer
static constexpr size_t kMaxAsked = 100;	// at a time; anyone can begin a login

void CCredentialStore::StartProgram(void)
{
	m_ByProgram = true;
	// the cache is the way of an answer to the login's next try
	m_Cfg.cachettl = std::max(m_Cfg.cachettl, 60u);
	m_Cfg.negativettl = std::max(m_Cfg.negativettl, 60u);
	m_Cfg.cachesize = std::max(m_Cfg.cachesize, 100u);
	g_Services.SetHandler("credential_result", [this](const SService &s, uint32_t login, const nlohmann::json &m) { OnResult(s, login, m); });
	std::cout << "Credentials: from service " << m_Cfg.service << ", cache " << m_Cfg.cachettl << " s for " << m_Cfg.cachesize
	          << " logins, unknown users " << m_Cfg.negativettl << " s" << std::endl;
}

void CCredentialStore::OnService(uint32_t login)
{
	std::lock_guard<std::mutex> lock(m_AskMutex);
	m_Login = login;
	m_Asked.clear();
}

const char *CCredentialStore::WhyError(void) const
{
	if (!m_ByProgram)
		return "credential database unavailable";
	std::lock_guard<std::mutex> lock(m_AskMutex);
	return m_Login ? "the program did not answer yet" : "the program is not connected";
}

void CCredentialStore::Prefetch(const ECredService &service, const std::string &user)
{
	if (m_ByProgram && ValidUser(user))
		Ask(service, user);
}

bool CCredentialStore::Ask(const ECredService &service, const std::string &user)
{
	const auto now = std::chrono::steady_clock::now();
	const std::string key = Key(service, user);
	uint32_t login;
	uint64_t ref;
	{
		std::lock_guard<std::mutex> lock(m_AskMutex);
		if (!m_Login)
			return false;
		{
			// here, where no answer can come in between
			std::lock_guard<std::mutex> cache(m_CacheMutex);
			const auto it = m_Index.find(key);
			if (it != m_Index.end() && it->second->expires > now)
				return true;
		}
		for (auto it = m_Asked.begin(); it != m_Asked.end(); )
			it = now - it->second.asked >= kAskAgain ? m_Asked.erase(it) : std::next(it);
		if (m_Asked.size() >= kMaxAsked || std::any_of(m_Asked.begin(), m_Asked.end(), [&key](const auto &a) { return a.second.key == key; }))
			return true;
		login = m_Login;
		ref = ++m_LastRef;
		m_Asked[ref] = { key, now };
	}
	g_Services.Send(login, { { "type", "credential" }, { "ref", ref }, { "service", service.Name() }, { "user", user } });
	return true;
}

void CCredentialStore::OnResult(const SService &service, uint32_t login, const nlohmann::json &message)
{
	const auto ref = message.value("ref", nlohmann::json());
	std::string wrong;
	if (!service.credentials)
		wrong = "not allowed (Allow = credentials)";
	else
	{
		const bool found = message.at("found").get<bool>();
		SCredential cred;
		if (found)
		{
			// it has to be there: an empty one lets anyone in
			cred.password = message.at("password").get<std::string>();
			cred.callsign = message.value("callsign", "");
		}
		const uint64_t number = ref.get<uint64_t>();
		std::lock_guard<std::mutex> lock(m_AskMutex);
		const auto it = m_Asked.find(number);
		if (it == m_Asked.end())
			wrong = "ref: no open question";
		else
		{
			CachePut(it->second.key, found, cred);
			m_Asked.erase(it);
		}
	}
	if (!wrong.empty())
		g_Services.Send(login, ServiceError(ref, wrong));
}
