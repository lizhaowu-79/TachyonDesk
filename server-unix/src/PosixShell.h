// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// POSIX streaming shell runner for kChAgent (channel 6).
// Uses fork/exec + setpgid so killing a job terminates the full process group.

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/AgentProto.h"

namespace tachyon {

class PosixShellManager {
public:
	struct Callbacks {
		std::function<void(const agentproto::ShellOutput&)> onOutput;
		std::function<void(const agentproto::ShellExit&)> onExit;
		std::function<void(int level, const std::string& msg)> log;
	};

	explicit PosixShellManager(Callbacks cb);
	~PosixShellManager();

	PosixShellManager(const PosixShellManager&) = delete;
	PosixShellManager& operator=(const PosixShellManager&) = delete;

	agentproto::ShellStarted Start(const agentproto::ShellStart& req);
	bool SendInput(const agentproto::ShellInput& req);
	bool Kill(uint32_t jobId);
	void KillAll(uint8_t reason = agentproto::kExitDisconnect);

private:
	struct Job;
	void ReapFinished();

	Callbacks m_cb;
	std::mutex m_mutex;
	std::map<uint32_t, std::shared_ptr<Job>> m_jobs;
	std::vector<std::shared_ptr<Job>> m_finished;
	uint32_t m_nextJobId = 1;
	bool m_stopping = false;
};

} // namespace tachyon
