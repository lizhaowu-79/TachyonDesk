// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "PosixShell.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace tachyon {

namespace {

constexpr size_t kReadBufSize = 64 * 1024;
constexpr size_t kMaxActiveJobs = 16;

void CloseFd(int& fd)
{
	if (fd >= 0) {
		::close(fd);
		fd = -1;
	}
}

bool WriteAll(int fd, const uint8_t* data, size_t len)
{
	size_t off = 0;
	while (off < len) {
		ssize_t n = ::write(fd, data + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

bool HasExecutable(const char* path)
{
	return ::access(path, X_OK) == 0;
}

std::vector<std::string> BuildArgv(uint8_t shellType, const std::string& command)
{
	if (shellType == agentproto::kShellPwsh) {
		if (HasExecutable("/usr/bin/pwsh"))
			return {"/usr/bin/pwsh", "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", command};
		if (HasExecutable("/usr/local/bin/pwsh"))
			return {"/usr/local/bin/pwsh", "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", command};
	}
	if (HasExecutable("/bin/bash"))
		return {"/bin/bash", "-c", command};
	return {"/bin/sh", "-c", command};
}

} // namespace

struct PosixShellManager::Job {
	uint32_t jobId = 0;
	pid_t pid = -1;
	uint32_t maxOutputBytes = 0;
	int stdinFd = -1;
	int stdoutFd = -1;
	int stderrFd = -1;

	std::mutex stdinMutex;
	std::atomic<uint64_t> totalBytes{0};
	std::atomic<bool> truncated{false};
	std::atomic<uint32_t> stdoutSeq{0};
	std::atomic<uint32_t> stderrSeq{0};
	std::atomic<uint8_t> stopReason{agentproto::kExitNormal};
	std::atomic<bool> done{false};

	std::thread stdoutThread;
	std::thread stderrThread;
	std::thread waitThread;

	void CloseStdin()
	{
		std::lock_guard<std::mutex> lk(stdinMutex);
		CloseFd(stdinFd);
	}

	void KillProcessGroup(uint8_t reason)
	{
		stopReason.store(reason);
		if (pid > 0) {
			::kill(-pid, SIGTERM);
			::kill(-pid, SIGKILL);
		}
	}

	void JoinThreads()
	{
		if (waitThread.joinable())
			waitThread.join();
		if (stdoutThread.joinable())
			stdoutThread.join();
		if (stderrThread.joinable())
			stderrThread.join();
	}

	~Job()
	{
		JoinThreads();
		CloseStdin();
		CloseFd(stdoutFd);
		CloseFd(stderrFd);
	}
};

PosixShellManager::PosixShellManager(Callbacks cb)
	: m_cb(std::move(cb))
{
}

PosixShellManager::~PosixShellManager()
{
	KillAll(agentproto::kExitDisconnect);
}

void PosixShellManager::ReapFinished()
{
	std::vector<std::shared_ptr<Job>> dead;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		dead.swap(m_finished);
	}
	dead.clear();
}

agentproto::ShellStarted PosixShellManager::Start(const agentproto::ShellStart& req)
{
	ReapFinished();

	agentproto::ShellStarted resp;
	resp.reqId = req.reqId;

	if (req.command.empty()) {
		resp.status = agentproto::kErrBadRequest;
		resp.message = "empty command";
		return resp;
	}

	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_stopping) {
			resp.status = agentproto::kErrDisabled;
			resp.message = "shell manager stopping";
			return resp;
		}
		if (m_jobs.size() >= kMaxActiveJobs) {
			resp.status = agentproto::kErrBusy;
			resp.message = "too many concurrent shell jobs";
			return resp;
		}
	}

	int inPipe[2] = {-1, -1};
	int outPipe[2] = {-1, -1};
	int errPipe[2] = {-1, -1};
	const bool mergeStderr = (req.flags & agentproto::kShellMergeStderr) != 0;

	if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0 || (!mergeStderr && ::pipe(errPipe) != 0)) {
		CloseFd(inPipe[0]); CloseFd(inPipe[1]);
		CloseFd(outPipe[0]); CloseFd(outPipe[1]);
		CloseFd(errPipe[0]); CloseFd(errPipe[1]);
		resp.status = agentproto::kErrInternal;
		resp.message = std::string("pipe failed: ") + std::strerror(errno);
		return resp;
	}

	const std::vector<std::string> argvStrings = BuildArgv(req.shellType, req.command);
	std::vector<char*> argv;
	argv.reserve(argvStrings.size() + 1);
	for (const auto& s : argvStrings)
		argv.push_back(const_cast<char*>(s.c_str()));
	argv.push_back(nullptr);

	pid_t pid = ::fork();
	if (pid < 0) {
		CloseFd(inPipe[0]); CloseFd(inPipe[1]);
		CloseFd(outPipe[0]); CloseFd(outPipe[1]);
		CloseFd(errPipe[0]); CloseFd(errPipe[1]);
		resp.status = agentproto::kErrInternal;
		resp.message = std::string("fork failed: ") + std::strerror(errno);
		return resp;
	}

	if (pid == 0) {
		// Child process: place in its own process group for clean tree termination.
		::setpgid(0, 0);

		::dup2(inPipe[0], STDIN_FILENO);
		::dup2(outPipe[1], STDOUT_FILENO);
		if (mergeStderr)
			::dup2(outPipe[1], STDERR_FILENO);
		else
			::dup2(errPipe[1], STDERR_FILENO);

		CloseFd(inPipe[0]); CloseFd(inPipe[1]);
		CloseFd(outPipe[0]); CloseFd(outPipe[1]);
		CloseFd(errPipe[0]); CloseFd(errPipe[1]);

		if (!req.cwd.empty()) {
			if (::chdir(req.cwd.c_str()) != 0) {
				const char* msg = "chdir failed\n";
				ssize_t ignored = ::write(STDERR_FILENO, msg, std::strlen(msg));
				(void)ignored;
				::_exit(127);
			}
		}

		::setenv("LANG", "C.UTF-8", 0);
		::setenv("LC_ALL", "C.UTF-8", 0);
		::execvp(argv[0], argv.data());
		::_exit(127);
	}

	// Parent process.
	::setpgid(pid, pid);
	CloseFd(inPipe[0]);
	CloseFd(outPipe[1]);
	CloseFd(errPipe[1]);

	auto job = std::make_shared<Job>();
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		job->jobId = m_nextJobId++;
		job->pid = pid;
		job->maxOutputBytes = req.maxOutputBytes;
		job->stdinFd = inPipe[1];
		job->stdoutFd = outPipe[0];
		job->stderrFd = mergeStderr ? -1 : errPipe[0];
		m_jobs[job->jobId] = job;
	}

	auto startReader = [this, job](int fd, uint8_t stream) {
		return std::thread([this, job, fd, stream]() {
			std::vector<uint8_t> buf(kReadBufSize);
			while (true) {
				ssize_t n = ::read(fd, buf.data(), buf.size());
				if (n < 0) {
					if (errno == EINTR)
						continue;
					break;
				}
				if (n == 0)
					break;

				size_t count = static_cast<size_t>(n);
				if (job->maxOutputBytes > 0) {
					uint64_t prev = job->totalBytes.load();
					if (prev >= job->maxOutputBytes) {
						job->truncated.store(true);
						continue;
					}
					uint64_t remain = static_cast<uint64_t>(job->maxOutputBytes) - prev;
					if (count > remain) {
						count = static_cast<size_t>(remain);
						job->truncated.store(true);
					}
				}
				job->totalBytes.fetch_add(count);

				agentproto::ShellOutput out;
				out.jobId = job->jobId;
				out.stream = stream;
				out.seq = (stream == agentproto::kStreamStdout)
					? ++job->stdoutSeq
					: ++job->stderrSeq;
				out.data.assign(buf.data(), buf.data() + count);
				if (m_cb.onOutput)
					m_cb.onOutput(out);
			}
		});
	};

	job->stdoutThread = startReader(job->stdoutFd, agentproto::kStreamStdout);
	if (job->stderrFd >= 0)
		job->stderrThread = startReader(job->stderrFd, agentproto::kStreamStderr);

	job->waitThread = std::thread([this, job]() {
		int status = 0;
		pid_t r = 0;
		do {
			r = ::waitpid(job->pid, &status, 0);
		} while (r < 0 && errno == EINTR);

		// Drain stdout/stderr completely before emitting ShellExit so
		// finalStdoutSeq / finalStderrSeq match every chunk sent.
		if (job->stdoutThread.joinable())
			job->stdoutThread.join();
		if (job->stderrThread.joinable())
			job->stderrThread.join();

		int32_t exitCode = -1;
		uint8_t reason = job->stopReason.load();
		if (r == job->pid) {
			if (WIFEXITED(status)) {
				exitCode = WEXITSTATUS(status);
			} else if (WIFSIGNALED(status)) {
				exitCode = 128 + WTERMSIG(status);
				if (reason == agentproto::kExitNormal)
					reason = agentproto::kExitKilled;
			}
		} else {
			reason = agentproto::kExitError;
		}

		agentproto::ShellExit ex;
		ex.jobId = job->jobId;
		ex.exitCode = exitCode;
		ex.reason = reason;
		ex.truncated = job->truncated.load();
		ex.finalStdoutSeq = job->stdoutSeq.load();
		ex.finalStderrSeq = job->stderrSeq.load();

		job->CloseStdin();
		job->done.store(true);

		{
			std::lock_guard<std::mutex> lk(m_mutex);
			auto it = m_jobs.find(job->jobId);
			if (it != m_jobs.end()) {
				m_finished.push_back(it->second);
				m_jobs.erase(it);
			}
		}

		if (m_cb.onExit)
			m_cb.onExit(ex);
	});

	resp.jobId = job->jobId;
	resp.pid = static_cast<uint32_t>(pid);
	resp.status = agentproto::kOk;
	return resp;
}

bool PosixShellManager::SendInput(const agentproto::ShellInput& req)
{
	std::shared_ptr<Job> job;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		auto it = m_jobs.find(req.jobId);
		if (it == m_jobs.end())
			return false;
		job = it->second;
	}

	bool ok = true;
	if (!req.data.empty()) {
		std::lock_guard<std::mutex> lk(job->stdinMutex);
		if (job->stdinFd < 0)
			return false;
		ok = WriteAll(job->stdinFd, req.data.data(), req.data.size());
	}
	if (req.eof)
		job->CloseStdin();
	return ok;
}

bool PosixShellManager::Kill(uint32_t jobId)
{
	std::shared_ptr<Job> job;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		auto it = m_jobs.find(jobId);
		if (it == m_jobs.end())
			return false;
		job = it->second;
	}
	job->KillProcessGroup(agentproto::kExitKilled);
	return true;
}

void PosixShellManager::KillAll(uint8_t reason)
{
	std::vector<std::shared_ptr<Job>> active;
	std::vector<std::shared_ptr<Job>> finished;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_stopping = true;
		for (auto& kv : m_jobs)
			active.push_back(kv.second);
		m_jobs.clear();
		finished.swap(m_finished);
	}

	for (auto& job : active)
		job->KillProcessGroup(reason);
	for (auto& job : active)
		job->JoinThreads();
	active.clear();
	finished.clear();
}

} // namespace tachyon
