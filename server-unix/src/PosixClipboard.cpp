// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "PosixClipboard.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace tachyon {

namespace {

bool ToolInPath(const char* name)
{
	const char* pathEnv = std::getenv("PATH");
	if (!pathEnv)
		return false;
	std::string paths(pathEnv);
	size_t start = 0;
	while (start <= paths.size()) {
		size_t sep = paths.find(':', start);
		std::string dir = (sep == std::string::npos)
			? paths.substr(start)
			: paths.substr(start, sep - start);
		if (!dir.empty()) {
			std::string full = dir + "/" + name;
			if (::access(full.c_str(), X_OK) == 0)
				return true;
		}
		if (sep == std::string::npos)
			break;
		start = sep + 1;
	}
	return false;
}

bool RunCaptureStdout(const std::vector<const char*>& argv,
                      std::string& out, uint32_t maxBytes,
                      bool& truncated, std::string& errOut)
{
	int pfd[2];
	if (::pipe(pfd) != 0) {
		errOut = std::string("pipe failed: ") + std::strerror(errno);
		return false;
	}

	pid_t pid = ::fork();
	if (pid < 0) {
		::close(pfd[0]);
		::close(pfd[1]);
		errOut = std::string("fork failed: ") + std::strerror(errno);
		return false;
	}

	if (pid == 0) {
		::dup2(pfd[1], STDOUT_FILENO);
		::close(pfd[0]);
		::close(pfd[1]);
		::execvp(argv[0], const_cast<char* const*>(argv.data()));
		::_exit(127);
	}

	::close(pfd[1]);
	out.clear();
	truncated = false;
	char buf[16384];
	while (true) {
		ssize_t n = ::read(pfd[0], buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		size_t count = static_cast<size_t>(n);
		if (maxBytes > 0) {
			if (out.size() >= maxBytes) {
				truncated = true;
				continue;
			}
			size_t remain = static_cast<size_t>(maxBytes) - out.size();
			if (count > remain) {
				count = remain;
				truncated = true;
			}
		}
		out.append(buf, count);
	}
	::close(pfd[0]);

	int status = 0;
	while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		errOut = "clipboard utility returned non-zero status";
		return false;
	}
	return true;
}

bool RunFeedStdin(const std::vector<const char*>& argv,
                  const std::string& input, std::string& errOut)
{
	int pfd[2];
	if (::pipe(pfd) != 0) {
		errOut = std::string("pipe failed: ") + std::strerror(errno);
		return false;
	}

	pid_t pid = ::fork();
	if (pid < 0) {
		::close(pfd[0]);
		::close(pfd[1]);
		errOut = std::string("fork failed: ") + std::strerror(errno);
		return false;
	}

	if (pid == 0) {
		::dup2(pfd[0], STDIN_FILENO);
		::close(pfd[0]);
		::close(pfd[1]);
		::execvp(argv[0], const_cast<char* const*>(argv.data()));
		::_exit(127);
	}

	::close(pfd[0]);
	size_t off = 0;
	while (off < input.size()) {
		ssize_t n = ::write(pfd[1], input.data() + off, input.size() - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		off += static_cast<size_t>(n);
	}
	::close(pfd[1]);

	int status = 0;
	while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		errOut = "clipboard utility returned non-zero status";
		return false;
	}
	return true;
}

} // namespace

PosixClipboard::PosixClipboard()
{
	const char* wayland = std::getenv("WAYLAND_DISPLAY");
	if (wayland && wayland[0] != '\0' && ToolInPath("wl-paste") && ToolInPath("wl-copy")) {
		m_tool = Tool::Wayland;
	} else if (ToolInPath("xclip")) {
		m_tool = Tool::Xclip;
	} else if (ToolInPath("xsel")) {
		m_tool = Tool::Xsel;
	}
}

bool PosixClipboard::GetText(std::string& out, uint32_t maxBytes, bool& truncated, std::string& errOut)
{
	switch (m_tool) {
	case Tool::Wayland:
		return RunCaptureStdout({"wl-paste", "--no-newline", nullptr}, out, maxBytes, truncated, errOut);
	case Tool::Xclip:
		return RunCaptureStdout({"xclip", "-selection", "clipboard", "-out", nullptr}, out, maxBytes, truncated, errOut);
	case Tool::Xsel:
		return RunCaptureStdout({"xsel", "--clipboard", "--output", nullptr}, out, maxBytes, truncated, errOut);
	case Tool::None:
	default:
		errOut = "no clipboard tool available (install wl-clipboard, xclip, or xsel)";
		return false;
	}
}

bool PosixClipboard::SetText(const std::string& utf8, std::string& errOut)
{
	switch (m_tool) {
	case Tool::Wayland:
		return RunFeedStdin({"wl-copy", nullptr}, utf8, errOut);
	case Tool::Xclip:
		return RunFeedStdin({"xclip", "-selection", "clipboard", "-in", nullptr}, utf8, errOut);
	case Tool::Xsel:
		return RunFeedStdin({"xsel", "--clipboard", "--input", nullptr}, utf8, errOut);
	case Tool::None:
	default:
		errOut = "no clipboard tool available (install wl-clipboard, xclip, or xsel)";
		return false;
	}
}

} // namespace tachyon
