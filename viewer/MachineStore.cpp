// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#ifdef _WIN32

#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>

#include "MachineStore.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace {

std::string Trim(const std::string& s)
{
	size_t a = 0;
	while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
	size_t b = s.size();
	while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
	return s.substr(a, b - a);
}

std::vector<std::string> SplitCsv(const std::string& s)
{
	std::vector<std::string> out;
	std::stringstream ss(s);
	std::string item;
	while (std::getline(ss, item, ',')) {
		item = Trim(item);
		if (!item.empty())
			out.push_back(std::move(item));
	}
	return out;
}

std::string JoinCsv(const std::vector<std::string>& items)
{
	std::string out;
	for (size_t i = 0; i < items.size(); ++i) {
		if (i > 0) out.push_back(',');
		out.append(items[i]);
	}
	return out;
}

void EnsureParentDir(const std::wstring& filePath)
{
	const size_t pos = filePath.find_last_of(L"\\/");
	if (pos == std::wstring::npos)
		return;
	const std::wstring dir = filePath.substr(0, pos);
	SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
}

} // namespace

std::wstring MachineStore::DefaultPath()
{
	wchar_t exe[MAX_PATH] = {};
	const DWORD n = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
	if (n > 0 && n < ARRAYSIZE(exe)) {
		std::wstring dir(exe, n);
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos)
			dir.resize(slash + 1);
		const std::wstring marker = dir + L"tachyon.portable";
		if (GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES)
			return dir + L"machines.ini";
	}
	wchar_t appData[MAX_PATH] = {};
	if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) {
		return std::wstring(appData) + L"\\TachyonDesk\\machines.ini";
	}
	return L"machines.ini";
}

bool MachineStore::IsValidAlias(const std::string& alias)
{
	if (alias.empty() || alias.size() > 64)
		return false;
	for (unsigned char c : alias) {
		if (!std::isalnum(c) && c != '-' && c != '_' && c != '.')
			return false;
	}
	return true;
}

MachineStore::MachineStore(std::wstring path)
	: m_path(path.empty() ? DefaultPath() : std::move(path))
{
}

bool MachineStore::Load()
{
	m_machines.clear();
	std::ifstream ifs(m_path, std::ios::binary);
	if (!ifs)
		return true; // missing file is simply an empty registry

	MachineProfile* current = nullptr;
	std::string line;
	while (std::getline(ifs, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const std::string t = Trim(line);
		if (t.empty() || t[0] == ';' || t[0] == '#')
			continue;
		if (t.front() == '[' && t.back() == ']') {
			const std::string sec = Trim(t.substr(1, t.size() - 2));
			const std::string prefix = "machine.";
			if (sec.size() > prefix.size() && sec.compare(0, prefix.size(), prefix) == 0) {
				const std::string alias = sec.substr(prefix.size());
				if (IsValidAlias(alias)) {
					m_machines.push_back(MachineProfile{});
					current = &m_machines.back();
					current->alias = alias;
				} else {
					current = nullptr;
				}
			} else {
				current = nullptr;
			}
			continue;
		}
		if (!current)
			continue;
		const size_t eq = t.find('=');
		if (eq == std::string::npos)
			continue;
		const std::string k = Trim(t.substr(0, eq));
		const std::string v = Trim(t.substr(eq + 1));
		if (k == "host") current->host = v;
		else if (k == "port") {
			try { current->port = std::stoi(v); } catch (...) {}
		}
		else if (k == "repeater") current->repeater = v;
		else if (k == "repeater_id") current->repeaterId = v;
		else if (k == "encryption") current->encryption = v;
		else if (k == "description") current->description = v;
		else if (k == "tags") current->tags = SplitCsv(v);
		else if (k == "approval") {
			if (v == "auto" || v == "confirm_dangerous" || v == "step_by_step")
				current->approval = v;
		}
		else if (k == "default_cwd") current->defaultCwd = v;
		else if (k == "default_shell") current->defaultShell = v;
	}
	return true;
}

bool MachineStore::Save() const
{
	EnsureParentDir(m_path);
	std::ofstream ofs(m_path, std::ios::binary | std::ios::trunc);
	if (!ofs)
		return false;
	ofs << "; TachyonDesk AI Agent multi-machine registry (secrets are stored in Windows Credential Manager)\n\n";
	for (const auto& m : m_machines) {
		ofs << "[machine." << m.alias << "]\n";
		if (!m.host.empty()) ofs << "host=" << m.host << "\n";
		if (m.port > 0) ofs << "port=" << m.port << "\n";
		if (!m.repeater.empty()) ofs << "repeater=" << m.repeater << "\n";
		if (!m.repeaterId.empty()) ofs << "repeater_id=" << m.repeaterId << "\n";
		if (!m.encryption.empty()) ofs << "encryption=" << m.encryption << "\n";
		if (!m.description.empty()) ofs << "description=" << m.description << "\n";
		if (!m.tags.empty()) ofs << "tags=" << JoinCsv(m.tags) << "\n";
		ofs << "approval=" << (m.approval.empty() ? "confirm_dangerous" : m.approval) << "\n";
		if (!m.defaultCwd.empty()) ofs << "default_cwd=" << m.defaultCwd << "\n";
		if (!m.defaultShell.empty()) ofs << "default_shell=" << m.defaultShell << "\n";
		ofs << "\n";
	}
	return ofs.good();
}

std::vector<MachineProfile> MachineStore::List() const
{
	return m_machines;
}

bool MachineStore::Get(const std::string& alias, MachineProfile& out) const
{
	for (const auto& m : m_machines) {
		if (m.alias == alias) {
			out = m;
			return true;
		}
	}
	return false;
}

bool MachineStore::Upsert(const MachineProfile& profile)
{
	if (!IsValidAlias(profile.alias))
		return false;
	for (auto& m : m_machines) {
		if (m.alias == profile.alias) {
			m = profile;
			return true;
		}
	}
	m_machines.push_back(profile);
	return true;
}

bool MachineStore::Remove(const std::string& alias)
{
	const size_t before = m_machines.size();
	m_machines.erase(
		std::remove_if(m_machines.begin(), m_machines.end(),
			[&](const MachineProfile& m) { return m.alias == alias; }),
		m_machines.end());
	return m_machines.size() != before;
}

#endif // _WIN32
