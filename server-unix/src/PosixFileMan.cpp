// This file is part of TachyonDesk
//
// SPDX-License-Identifier: GPL-3.0-or-later
//

#include "PosixFileMan.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

namespace tachyon {

namespace {

constexpr uint64_t kUnixToFiletimeEpoch = 11644473600ULL;

uint64_t TimespecToFiletime(const struct timespec& ts)
{
	if (ts.tv_sec < 0)
		return 0;
	return (static_cast<uint64_t>(ts.tv_sec) + kUnixToFiletimeEpoch) * 10000000ULL +
		static_cast<uint64_t>(ts.tv_nsec) / 100ULL;
}

void FiletimeToTimespec(uint64_t ft, struct timespec& ts)
{
	if (ft < kUnixToFiletimeEpoch * 10000000ULL) {
		ts.tv_sec = 0;
		ts.tv_nsec = 0;
		return;
	}
	uint64_t ticks = ft - kUnixToFiletimeEpoch * 10000000ULL;
	ts.tv_sec = static_cast<time_t>(ticks / 10000000ULL);
	ts.tv_nsec = static_cast<long>((ticks % 10000000ULL) * 100ULL);
}

uint32_t AttrsFromStat(const struct stat& st, const std::string& name)
{
	uint32_t attr = 0;
	if (S_ISDIR(st.st_mode))
		attr |= fileman::kAttrDirectory;
	if (!name.empty() && name[0] == '.')
		attr |= fileman::kAttrHidden;
	if ((st.st_mode & S_IWUSR) == 0 && (st.st_mode & S_IWGRP) == 0 && (st.st_mode & S_IWOTH) == 0)
		attr |= fileman::kAttrReadOnly;
	return attr;
}

std::string PosixDirName(const std::string& path)
{
	if (path == "/")
		return "/";
	size_t pos = path.find_last_of('/');
	if (pos == std::string::npos || pos == 0)
		return "/";
	return path.substr(0, pos);
}

std::string PosixJoin(const std::string& dir, const std::string& name)
{
	if (dir.empty())
		return name;
	if (dir.back() == '/')
		return dir + name;
	return dir + "/" + name;
}

bool DeleteRecursive(const std::string& path, int& errOut)
{
	struct stat st{};
	if (::lstat(path.c_str(), &st) != 0) {
		errOut = errno;
		return false;
	}
	if (!S_ISDIR(st.st_mode)) {
		if (::unlink(path.c_str()) != 0) {
			errOut = errno;
			return false;
		}
		return true;
	}
	DIR* d = ::opendir(path.c_str());
	if (!d) {
		errOut = errno;
		return false;
	}
	struct dirent* ent;
	while ((ent = ::readdir(d)) != nullptr) {
		const char* name = ent->d_name;
		if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
			continue;
		std::string child = PosixJoin(path, name);
		if (!DeleteRecursive(child, errOut)) {
			::closedir(d);
			return false;
		}
	}
	::closedir(d);
	if (::rmdir(path.c_str()) != 0) {
		errOut = errno;
		return false;
	}
	return true;
}

std::string MakeRandomTempPath(const std::string& target)
{
	static std::atomic<uint64_t> counter{1};
	std::string dir = PosixDirName(target);
	char buf[64];
	std::snprintf(buf, sizeof(buf), ".tachyon-tmp-%ld-%llu.part",
		static_cast<long>(::getpid()),
		static_cast<unsigned long long>(counter.fetch_add(1)));
	return PosixJoin(dir, buf);
}

} // namespace

uint32_t PosixFileManServer::StatusFromErrno(int err)
{
	switch (err) {
	case 0: return fileman::kOk;
	case ENOENT:
	case ENOTDIR: return fileman::kErrNotFound;
	case EACCES:
	case EPERM:
	case EROFS: return fileman::kErrAccess;
	case EEXIST: return fileman::kErrExists;
	case EINVAL:
	case ENAMETOOLONG: return fileman::kErrBadPath;
	case ENOSPC:
	case EDQUOT: return fileman::kErrDiskFull;
	case EBUSY: return fileman::kErrBusy;
	default: return fileman::kErrIo;
	}
}

bool PosixFileManServer::IsAcceptablePosixPath(const std::string& path)
{
	if (path.empty() || path.size() > fileman::kMaxPathBytes)
		return false;
	if (path[0] != '/')
		return false;
	if (path.find('\0') != std::string::npos)
		return false;
	size_t i = 1;
	while (i < path.size()) {
		size_t next = path.find('/', i);
		size_t len = (next == std::string::npos) ? (path.size() - i) : (next - i);
		std::string comp = path.substr(i, len);
		if (comp == "..")
			return false;
		if (next == std::string::npos)
			break;
		i = next + 1;
	}
	return true;
}

PosixFileManServer::PosixFileManServer(Callbacks cb)
	: m_cb(std::move(cb))
{
}

PosixFileManServer::~PosixFileManServer()
{
	Stop();
}

void PosixFileManServer::Start()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_started)
		return;
	m_stop = false;
	m_started = true;
	m_worker = std::thread(&PosixFileManServer::WorkerMain, this);
}

void PosixFileManServer::Stop()
{
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (!m_started)
			return;
		m_stop = true;
		m_cond.notify_all();
	}
	if (m_worker.joinable())
		m_worker.join();
	CloseAll();
	std::lock_guard<std::mutex> lk(m_mutex);
	m_jobs.clear();
	m_started = false;
}

void PosixFileManServer::OnMessage(uint8_t subtype, std::vector<uint8_t>& payload)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (!m_started || m_stop)
		return;
	m_jobs.push_back(Job{subtype, std::move(payload)});
	m_cond.notify_one();
}

void PosixFileManServer::WorkerMain()
{
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lk(m_mutex);
			m_cond.wait(lk, [&] { return m_stop || !m_jobs.empty(); });
			if (m_stop && m_jobs.empty())
				break;
			job = std::move(m_jobs.front());
			m_jobs.pop_front();
		}
		Handle(job);
	}
}

void PosixFileManServer::Reply(uint32_t reqId, uint32_t status,
                               const std::vector<uint8_t>& body,
                               const std::string& message, uint8_t flags)
{
	fileman::ReplyHeader hdr;
	hdr.reqId = reqId;
	hdr.status = status;
	hdr.flags = flags;
	hdr.message = message;
	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, fileman::kReply, fileman::EncodeReply(hdr, body));
}

void PosixFileManServer::ReplyErrno(uint32_t reqId, int err)
{
	Reply(reqId, StatusFromErrno(err), {}, std::strerror(err));
}

void PosixFileManServer::Handle(Job& job)
{
	const uint8_t* p = job.payload.data();
	const size_t n = job.payload.size();

	switch (job.subtype) {
	case fileman::kRoots: {
		uint32_t reqId = 0;
		if (!fileman::DecodeRootsRequest(p, n, reqId))
			return;
		DoRoots(reqId);
		break;
	}
	case fileman::kList: {
		uint32_t reqId = 0;
		std::string path;
		if (!fileman::DecodePathRequest(p, n, reqId, path))
			return;
		DoList(reqId, path);
		break;
	}
	case fileman::kStat: {
		uint32_t reqId = 0;
		std::string path;
		if (!fileman::DecodePathRequest(p, n, reqId, path))
			return;
		DoStat(reqId, path);
		break;
	}
	case fileman::kMkDir: {
		uint32_t reqId = 0;
		std::string path;
		if (!fileman::DecodePathRequest(p, n, reqId, path))
			return;
		DoMkDir(reqId, path);
		break;
	}
	case fileman::kRename: {
		fileman::RenameRequest r;
		if (!fileman::DecodeRename(p, n, r))
			return;
		DoRename(r);
		break;
	}
	case fileman::kDelete: {
		uint32_t reqId = 0;
		std::string path;
		if (!fileman::DecodePathRequest(p, n, reqId, path))
			return;
		DoDelete(reqId, path);
		break;
	}
	case fileman::kOpenRead: {
		uint32_t reqId = 0;
		std::string path;
		if (!fileman::DecodePathRequest(p, n, reqId, path))
			return;
		DoOpenRead(reqId, path);
		break;
	}
	case fileman::kRead: {
		fileman::ReadRequest r;
		if (!fileman::DecodeRead(p, n, r))
			return;
		DoRead(r);
		break;
	}
	case fileman::kClose: {
		uint32_t reqId = 0;
		uint32_t handle = 0;
		if (!fileman::DecodeHandleRequest(p, n, reqId, handle))
			return;
		DoClose(reqId, handle);
		break;
	}
	case fileman::kOpenWrite: {
		fileman::OpenWriteRequest r;
		if (!fileman::DecodeOpenWrite(p, n, r))
			return;
		DoOpenWrite(r);
		break;
	}
	case fileman::kWrite: {
		fileman::WriteHeader h;
		if (!fileman::DecodeWriteHeader(p, n, h))
			return;
		DoWrite(h, p + fileman::kWriteHeaderSize, n - fileman::kWriteHeaderSize);
		break;
	}
	case fileman::kCloseWrite: {
		fileman::CloseWriteRequest r;
		if (!fileman::DecodeCloseWrite(p, n, r))
			return;
		DoCloseWrite(r);
		break;
	}
	default:
		break;
	}
}

void PosixFileManServer::DoRoots(uint32_t reqId)
{
	std::vector<fileman::Root> roots;

	fileman::Root root;
	root.path = "/";
	root.label = "Root";
	root.type = fileman::kRootFixed;
	struct statvfs sv{};
	if (::statvfs("/", &sv) == 0) {
		root.totalBytes = static_cast<uint64_t>(sv.f_blocks) * static_cast<uint64_t>(sv.f_frsize);
		root.freeBytes = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
	}
	roots.push_back(root);

	const char* home = std::getenv("HOME");
	if (home && home[0] == '/') {
		fileman::Root hr;
		hr.path = home;
		hr.label = "Home";
		hr.type = fileman::kRootFolder;
		roots.push_back(hr);

		for (const char* sub : {"Desktop", "Documents", "Downloads"}) {
			std::string p = PosixJoin(home, sub);
			struct stat st{};
			if (::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
				fileman::Root fr;
				fr.path = p;
				fr.label = sub;
				fr.type = fileman::kRootFolder;
				roots.push_back(fr);
			}
		}
	}

	Reply(reqId, fileman::kOk, fileman::EncodeRoots(roots));
}

void PosixFileManServer::DoList(uint32_t reqId, const std::string& path)
{
	if (!IsAcceptablePosixPath(path)) {
		Reply(reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	DIR* d = ::opendir(path.c_str());
	if (!d) {
		ReplyErrno(reqId, errno);
		return;
	}

	std::vector<fileman::Entry> page;
	struct dirent* ent;
	while ((ent = ::readdir(d)) != nullptr) {
		const char* name = ent->d_name;
		if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
			continue;

		std::string full = PosixJoin(path, name);
		struct stat st{};
		if (::lstat(full.c_str(), &st) != 0)
			continue;

		fileman::Entry e;
		e.name = name;
		e.attributes = AttrsFromStat(st, e.name);
		e.size = S_ISDIR(st.st_mode) ? 0 : static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
		e.mtime = TimespecToFiletime(st.st_mtimespec);
#else
		e.mtime = TimespecToFiletime(st.st_mtim);
#endif
		page.push_back(std::move(e));

		if (page.size() >= fileman::kListPageEntries) {
			Reply(reqId, fileman::kOk, fileman::EncodeEntries(page), {}, fileman::kReplyMore);
			page.clear();
		}
	}
	::closedir(d);
	Reply(reqId, fileman::kOk, fileman::EncodeEntries(page));
}

void PosixFileManServer::DoStat(uint32_t reqId, const std::string& path)
{
	if (!IsAcceptablePosixPath(path)) {
		Reply(reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	struct stat st{};
	if (::stat(path.c_str(), &st) != 0) {
		ReplyErrno(reqId, errno);
		return;
	}
	fileman::Entry e;
	size_t slash = path.find_last_of('/');
	e.name = (slash == std::string::npos || path == "/") ? path : path.substr(slash + 1);
	e.attributes = AttrsFromStat(st, e.name);
	e.size = S_ISDIR(st.st_mode) ? 0 : static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
	e.mtime = TimespecToFiletime(st.st_mtimespec);
#else
	e.mtime = TimespecToFiletime(st.st_mtim);
#endif
	Reply(reqId, fileman::kOk, fileman::EncodeStat(e));
}

void PosixFileManServer::DoMkDir(uint32_t reqId, const std::string& path)
{
	if (!IsAcceptablePosixPath(path)) {
		Reply(reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	if (::mkdir(path.c_str(), 0755) != 0) {
		ReplyErrno(reqId, errno);
		return;
	}
	Reply(reqId, fileman::kOk);
}

void PosixFileManServer::DoRename(const fileman::RenameRequest& r)
{
	if (!IsAcceptablePosixPath(r.from) || !IsAcceptablePosixPath(r.to)) {
		Reply(r.reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	if (::rename(r.from.c_str(), r.to.c_str()) != 0) {
		ReplyErrno(r.reqId, errno);
		return;
	}
	Reply(r.reqId, fileman::kOk);
}

void PosixFileManServer::DoDelete(uint32_t reqId, const std::string& path)
{
	if (!IsAcceptablePosixPath(path) || path == "/") {
		Reply(reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	int err = 0;
	if (!DeleteRecursive(path, err)) {
		ReplyErrno(reqId, err);
		return;
	}
	Reply(reqId, fileman::kOk);
}

void PosixFileManServer::DoOpenRead(uint32_t reqId, const std::string& path)
{
	if (!IsAcceptablePosixPath(path)) {
		Reply(reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	if (m_open.size() >= fileman::kMaxOpenHandles) {
		Reply(reqId, fileman::kErrBusy, {}, "too many open files");
		return;
	}
	int fd = ::open(path.c_str(), O_RDONLY);
	if (fd < 0) {
		ReplyErrno(reqId, errno);
		return;
	}
	struct stat st{};
	if (::fstat(fd, &st) != 0) {
		int err = errno;
		::close(fd);
		ReplyErrno(reqId, err);
		return;
	}
	if (S_ISDIR(st.st_mode)) {
		::close(fd);
		Reply(reqId, fileman::kErrBadPath, {}, "cannot open directory for reading");
		return;
	}

	uint32_t handle = m_nextHandle++;
	OpenFile of;
	of.fd = fd;
	of.write = false;
	m_open[handle] = std::move(of);

	fileman::OpenReadReply rep;
	rep.handle = handle;
	rep.size = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
	rep.mtime = TimespecToFiletime(st.st_mtimespec);
#else
	rep.mtime = TimespecToFiletime(st.st_mtim);
#endif
	Reply(reqId, fileman::kOk, fileman::EncodeOpenReadReply(rep));
}

void PosixFileManServer::DoRead(const fileman::ReadRequest& r)
{
	auto it = m_open.find(r.handle);
	if (it == m_open.end() || it->second.write) {
		Reply(r.reqId, fileman::kErrBadHandle, {}, "invalid read handle");
		return;
	}
	if (r.length > fileman::kMaxReadLength) {
		Reply(r.reqId, fileman::kErrBadRequest, {}, "read length exceeds limit");
		return;
	}

	uint64_t off = r.offset;
	uint32_t remaining = r.length;
	std::vector<uint8_t> buf(fileman::kDataPieceBytes);

	while (remaining > 0) {
		size_t chunk = std::min<size_t>(remaining, buf.size());
		ssize_t n = ::pread(it->second.fd, buf.data(), chunk, static_cast<off_t>(off));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ReplyErrno(r.reqId, errno);
			return;
		}
		bool eof = (n == 0) || (static_cast<size_t>(n) < chunk);
		fileman::DataHeader dh;
		dh.handle = r.handle;
		dh.offset = off;
		dh.flags = eof ? fileman::kDataEof : 0;
		if (m_cb.send)
			m_cb.send(extmsg::kPrioBulk, fileman::kData,
			          fileman::EncodeData(dh, buf.data(), static_cast<size_t>(n)));
		off += static_cast<uint64_t>(n);
		remaining -= static_cast<uint32_t>(n);
		if (eof)
			break;
	}
}

void PosixFileManServer::DoClose(uint32_t reqId, uint32_t handle)
{
	auto it = m_open.find(handle);
	if (it == m_open.end()) {
		Reply(reqId, fileman::kErrBadHandle, {}, "invalid handle");
		return;
	}
	if (it->second.fd >= 0)
		::close(it->second.fd);
	if (it->second.write && !it->second.resumable && !it->second.temp.empty())
		::unlink(it->second.temp.c_str());
	m_open.erase(it);
	Reply(reqId, fileman::kOk);
}

void PosixFileManServer::DoOpenWrite(const fileman::OpenWriteRequest& r)
{
	if (!IsAcceptablePosixPath(r.path)) {
		Reply(r.reqId, fileman::kErrBadPath, {}, "invalid POSIX path");
		return;
	}
	if (m_open.size() >= fileman::kMaxOpenHandles) {
		Reply(r.reqId, fileman::kErrBusy, {}, "too many open files");
		return;
	}

	const bool overwrite = (r.flags & fileman::kWriteOverwrite) != 0;
	const bool resumable = (r.flags & fileman::kWriteResume) != 0;

	if (!overwrite) {
		struct stat st{};
		if (::stat(r.path.c_str(), &st) == 0) {
			Reply(r.reqId, fileman::kErrExists, {}, "file already exists");
			return;
		}
	}

	std::string temp = resumable
		? PosixJoin(PosixDirName(r.path), fileman::ResumeTempName(r.path, r.size, r.mtime))
		: MakeRandomTempPath(r.path);

	int flags = O_CREAT | O_WRONLY | (resumable ? 0 : O_TRUNC);
	int fd = ::open(temp.c_str(), flags, 0644);
	if (fd < 0) {
		ReplyErrno(r.reqId, errno);
		return;
	}

	uint64_t resumeOffset = 0;
	if (resumable) {
		struct stat st{};
		if (::fstat(fd, &st) == 0 && st.st_size > 0) {
			resumeOffset = static_cast<uint64_t>(st.st_size);
			if (resumeOffset > r.size)
				resumeOffset = 0;
		}
	}

	uint32_t handle = m_nextHandle++;
	OpenFile of;
	of.fd = fd;
	of.write = true;
	of.target = r.path;
	of.temp = temp;
	of.written = resumeOffset;
	of.overwrite = overwrite;
	of.resumable = resumable;
	m_open[handle] = std::move(of);

	fileman::OpenWriteReply rep;
	rep.handle = handle;
	rep.offset = resumeOffset;
	Reply(r.reqId, fileman::kOk, fileman::EncodeOpenWriteReply(rep));
}

void PosixFileManServer::DoWrite(const fileman::WriteHeader& h, const uint8_t* bytes, size_t n)
{
	auto it = m_open.find(h.handle);
	if (it == m_open.end() || !it->second.write)
		return;
	OpenFile& of = it->second;
	if (of.failed != fileman::kOk) {
		fileman::WriteAck ack{h.handle, of.failed, of.written};
		if (m_cb.send)
			m_cb.send(extmsg::kPrioControl, fileman::kWriteAck, fileman::EncodeWriteAck(ack));
		return;
	}

	size_t off = 0;
	while (off < n) {
		ssize_t w = ::pwrite(of.fd, bytes + off, n - off, static_cast<off_t>(h.offset + off));
		if (w < 0) {
			if (errno == EINTR)
				continue;
			of.failed = StatusFromErrno(errno);
			break;
		}
		off += static_cast<size_t>(w);
	}
	if (of.failed == fileman::kOk && h.offset + n > of.written)
		of.written = h.offset + n;

	fileman::WriteAck ack{h.handle, of.failed, of.written};
	if (m_cb.send)
		m_cb.send(extmsg::kPrioControl, fileman::kWriteAck, fileman::EncodeWriteAck(ack));
}

void PosixFileManServer::DoCloseWrite(const fileman::CloseWriteRequest& r)
{
	auto it = m_open.find(r.handle);
	if (it == m_open.end() || !it->second.write) {
		Reply(r.reqId, fileman::kErrBadHandle, {}, "invalid write handle");
		return;
	}
	OpenFile of = std::move(it->second);
	m_open.erase(it);

	if (of.fd >= 0)
		::close(of.fd);

	if (!r.commit || of.failed != fileman::kOk) {
		if (!of.resumable || !r.commit)
			::unlink(of.temp.c_str());
		Reply(r.reqId, r.commit ? of.failed : fileman::kOk);
		return;
	}

	if (r.mtime != 0) {
		struct timespec times[2]{};
		FiletimeToTimespec(r.mtime, times[0]);
		times[1] = times[0];
		(void)::utimensat(AT_FDCWD, of.temp.c_str(), times, 0);
	}

	if (::rename(of.temp.c_str(), of.target.c_str()) != 0) {
		int err = errno;
		::unlink(of.temp.c_str());
		ReplyErrno(r.reqId, err);
		return;
	}
	Reply(r.reqId, fileman::kOk);
}

void PosixFileManServer::CloseAll()
{
	for (auto& kv : m_open) {
		if (kv.second.fd >= 0)
			::close(kv.second.fd);
		if (kv.second.write && !kv.second.resumable && !kv.second.temp.empty())
			::unlink(kv.second.temp.c_str());
	}
	m_open.clear();
}

} // namespace tachyon
