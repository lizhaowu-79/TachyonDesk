// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

// POSIX server-side implementation of extension channel 5 (common/FileManProto.h).

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/ExtChannel.h"
#include "common/FileManProto.h"

namespace tachyon {

class PosixFileManServer {
public:
	struct Callbacks {
		std::function<bool(extmsg::ExtPriority prio, uint8_t subtype,
		                   const std::vector<uint8_t>& payload)> send;
		std::function<void(int level, const std::string& msg)> log;
	};

	explicit PosixFileManServer(Callbacks cb);
	~PosixFileManServer();

	PosixFileManServer(const PosixFileManServer&) = delete;
	PosixFileManServer& operator=(const PosixFileManServer&) = delete;

	void Start();
	void Stop();
	void OnMessage(uint8_t subtype, std::vector<uint8_t>& payload);

	static uint32_t StatusFromErrno(int err);
	static bool IsAcceptablePosixPath(const std::string& path);

private:
	struct Job {
		uint8_t subtype = 0;
		std::vector<uint8_t> payload;
	};

	struct OpenFile {
		int fd = -1;
		bool write = false;
		std::string target;
		std::string temp;
		uint64_t written = 0;
		uint32_t failed = fileman::kOk;
		bool overwrite = false;
		bool resumable = false;
	};

	void WorkerMain();
	void Handle(Job& job);
	void Reply(uint32_t reqId, uint32_t status, const std::vector<uint8_t>& body = {},
	           const std::string& message = {}, uint8_t flags = 0);
	void ReplyErrno(uint32_t reqId, int err);

	void DoRoots(uint32_t reqId);
	void DoList(uint32_t reqId, const std::string& path);
	void DoStat(uint32_t reqId, const std::string& path);
	void DoMkDir(uint32_t reqId, const std::string& path);
	void DoRename(const fileman::RenameRequest& r);
	void DoDelete(uint32_t reqId, const std::string& path);
	void DoOpenRead(uint32_t reqId, const std::string& path);
	void DoRead(const fileman::ReadRequest& r);
	void DoClose(uint32_t reqId, uint32_t handle);
	void DoOpenWrite(const fileman::OpenWriteRequest& r);
	void DoWrite(const fileman::WriteHeader& h, const uint8_t* bytes, size_t n);
	void DoCloseWrite(const fileman::CloseWriteRequest& r);
	void CloseAll();

	Callbacks m_cb;
	std::thread m_worker;
	std::mutex m_mutex;
	std::condition_variable m_cond;
	std::deque<Job> m_jobs;
	bool m_stop = false;
	bool m_started = false;

	std::map<uint32_t, OpenFile> m_open;
	uint32_t m_nextHandle = 1;
};

} // namespace tachyon
