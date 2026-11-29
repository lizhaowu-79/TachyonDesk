// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// Multi-machine registry backed by machines.ini (docs/agent-design.md §3.1).
// Passwords and AgentTokens are never stored in machines.ini; they live in
// Windows Credential Manager via CredentialManager.

#pragma once

#ifdef _WIN32

#include <string>
#include <vector>

struct MachineProfile {
	std::string alias;
	std::string host;         // direct host (or empty if using repeater)
	int port = 5701;          // direct port
	std::string repeater;     // optional "host:port"
	std::string repeaterId;   // optional "ID:123456"
	std::string encryption;   // "tls" | "none" | "dsm"
	std::string description;
	std::vector<std::string> tags;
	std::string approval = "confirm_dangerous"; // "auto" | "confirm_dangerous" | "step_by_step"
	std::string defaultCwd;
	std::string defaultShell = "powershell";
};

class MachineStore {
public:
	static std::wstring DefaultPath();
	static bool IsValidAlias(const std::string& alias);

	explicit MachineStore(std::wstring path = {});

	bool Load();
	bool Save() const;

	const std::wstring& Path() const { return m_path; }
	std::vector<MachineProfile> List() const;
	bool Get(const std::string& alias, MachineProfile& out) const;
	bool Upsert(const MachineProfile& profile);
	bool Remove(const std::string& alias);

private:
	std::wstring m_path;
	std::vector<MachineProfile> m_machines;
};

#endif // _WIN32
