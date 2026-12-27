// urfd -- The universal reflector
// Copyright © 2024 Thomas A. Early N7TAE
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <algorithm>
#include <iostream>
#include <sstream>
#include <unistd.h>
#include <thread>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <cctype>
#include <cstring>
#include <fstream>

#include "TCSocket.h"
#include "Version.h"
#include "RejectLog.h"
#include "SHA256.h"
#include "ThreadName.h"

// what a poll() says about a connection, the one place that decides it
enum class EPeer { alive, lost, closed, invalid };

#ifdef POLLRDHUP
#define TC_HANGUP (POLLHUP | POLLRDHUP)	// Linux: a FIN alone is only readable otherwise
#else
#define TC_HANGUP POLLHUP				// macOS, BSD: a FIN sets POLLHUP
#endif

// invalid: the descriptor is no longer open, it is forgotten, not closed (its
// number may be another socket's by then); lost: an error (a reset); closed: the
// peer's FIN or hangup. With keepData, a lost or closed one with bytes still
// waiting stays alive: its reader takes them (a tcd's last report) and then the
// EOF or the error, and closes
static EPeer classify(int fd, short revents, bool keepData)
{
	if (revents & POLLNVAL)
		return EPeer::invalid;
	if (!(revents & (POLLERR | TC_HANGUP)))
		return EPeer::alive;
	int waiting = 0;
	if (keepData && 0 == ioctl(fd, FIONREAD, &waiting) && waiting > 0)
		return EPeer::alive;
	return (revents & POLLERR) ? EPeer::lost : EPeer::closed;
}

// a connection looked at without reading from it; readable: something to read (data or the EOF)
static EPeer probePeer(int fd, bool keepData, bool *readable = nullptr)
{
	struct pollfd pfd = { fd, (short)(POLLIN | TC_HANGUP), 0 };
	const int rv = poll(&pfd, 1, 0);
	if (readable)
		*readable = rv > 0 && (pfd.revents & POLLIN);
	return rv > 0 ? classify(fd, pfd.revents, keepData) : EPeer::alive;
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

// Authentication of a transcoder connection, when both sides have a Password
// (urfd 4.16.0, tcd 0.8.0): after the module byte the reflector sends the magic
// "TCA1" and a 32 byte random challenge, tcd answers with
// HMAC-SHA256(Password, challenge + module byte), and the reflector confirms
// with 'A' or closes the connection. Only an authenticated connection replaces
// the one a module already has.
//
// A standby tcd (StandbyModules in tcd.ini, urfd 4.26.0, tcd 0.11.0) sends the
// module letter in lower case. After the handshake the reflector answers it with
// 'S' when it takes the module (no other tcd has it) or 'B' (busy) and closes.
// A standby connection never replaces another one, a normal connection replaces a
// standby one: the standby tcd takes over while the other is gone and gives the
// module back when it returns. The password digest covers the upper case letter.
//
// A private channel (PrivateCode.h) sends its PrivateCode, as a standby one its
// PrivateStandbyCode. Both get the answer 'S' or 'B' above, 'B' also for a normal
// one while another normal one has the channel: which of several tcds takes a
// channel does not matter, and none logs a refusal. An older urfd closes the
// connection. The password digest covers the PrivateCode.
#define TC_AUTH_MAGIC     "TCA1"
#define TC_AUTH_MAGIC_LEN 4
#define TC_AUTH_NONCE_LEN 32
#define TC_AUTH_OK        'A'
#define TC_STANDBY_OK     'S'
#define TC_STANDBY_BUSY   'B'
#define TC_PENDING_MAX     8	// connections in their handshake at a time
#define TC_PENDING_TIMEOUT 2	// seconds for the whole handshake
#define TC_READY_TIMEOUT   (2 * TC_IO_TIMEOUT)	// seconds one through its handshake may wait for its module's lock
#define TC_PING_TIMEOUT    20	// seconds without a packet from a tcd that pings (every 5 s)
#define TC_IO_TIMEOUT      10	// seconds a send to or a receive from a tcd may block (it stopped reading, or
                          	// froze in the middle of a packet); a network stall shorter than that passes

static void hmac_sha256(const std::string &key, const uint8_t *msg, size_t len, uint8_t *out)
{
	CSHA256 sha;
	uint8_t k[64] = { 0 };
	if (key.size() > sizeof(k))
		sha.buffer((const uint8_t *)key.data(), key.size(), k);
	else
		memcpy(k, key.data(), key.size());

	std::vector<uint8_t> inner(64 + len), outer(64 + 32);
	for (unsigned i = 0; i < 64; i++)
	{
		inner[i] = k[i] ^ 0x36;
		outer[i] = k[i] ^ 0x5c;
	}
	memcpy(inner.data() + 64, msg, len);
	sha.buffer(inner.data(), inner.size(), outer.data() + 64);
	sha.buffer(outer.data(), outer.size(), out);
}

static void auth_digest(const std::string &password, const uint8_t *nonce, char module, uint8_t *out)
{
	uint8_t msg[TC_AUTH_NONCE_LEN + 1];
	memcpy(msg, nonce, TC_AUTH_NONCE_LEN);
	msg[TC_AUTH_NONCE_LEN] = (uint8_t)module;
	hmac_sha256(password, msg, sizeof(msg), out);
}

void CTCSocket::initLocks(void)
{
	m_Locks.clear();
	for (size_t i = 0; i < m_Pfd.size(); i++)
		m_Locks.push_back(std::make_unique<std::recursive_mutex>());
}

void CTCSocket::closePos(size_t pos)
{
	auto lock = lockPos(pos);
	if (m_Pfd[pos].fd < 0)
		return;
	shutdown(m_Pfd[pos].fd, SHUT_RDWR); // may fail if already disconnected, that's OK
	close(m_Pfd[pos].fd);
	setPos(pos, -1);
}

// the one place a module's connection changes: its codec thread waits on the one
// it saw outside the lock, the module's wake (CWakeFd) has it look again
void CTCSocket::setPos(size_t pos, int fd)
{
	auto lock = lockPos(pos);
	m_Pfd[pos].fd = fd;
	if (pos < m_Connections.size())
		m_Connections[pos]++;
	if (pos < m_YsfGain.size())
		m_YsfGain[pos] = 0;	// another tcd, or none: its settings come with its first ping
	if (pos < m_TcdVersion.size())
		m_TcdVersion[pos] = TCD_VERSION_NONE;
	wakePos(pos);
}

uint32_t CTCSocket::GetConnectionCount(char module) const
{
	const auto pos = m_Modules.find(module);
	return pos < m_Connections.size() ? m_Connections[pos].load() : 0;
}

const CWakeFd *CTCSocket::GetWake(char module) const
{
	const auto pos = m_Modules.find(module);
	return pos < m_Wake.size() ? m_Wake[pos].get() : nullptr;
}

void CTCSocket::wakePos(size_t pos) const
{
	if (pos < m_Wake.size())
		m_Wake[pos]->Signal();
}

CTCSocket::~CTCSocket()
{
	Close();
}

void CTCSocket::Close()
{
	for (size_t i = 0; i < m_Pfd.size(); i++)
		closePos(i);
	// the entries stay, each now -1: codec threads still running at shutdown look
	// them up by module and must find a closed socket, not a vector emptied under them
}

void CTCSocket::Close(char mod)
{
	auto pos = m_Modules.find(mod);
	if (std::string::npos == pos)
	{
		std::cerr << m_Prefix << "Could not find module '" << ModuleLabel(mod) << "'" << std::endl;
		return;
	}
	auto lock = lockPos(pos);
	if (m_Pfd[pos].fd < 0)
	{
		std::cerr << m_Prefix << "Close(" << ModuleLabel(mod) << ") is already closed" << std::endl;
		return;
	}
	closePos(pos);
}

void CTCSocket::Close(int fd)
{
	if (fd < 0)
		return;

	// one module's lock at a time: a caller holding another one must use closePos
	for (size_t i = 0; i < m_Pfd.size(); i++)
	{
		auto lock = lockPos(i);
		if (fd == m_Pfd[i].fd)
		{
			closePos(i);
			return;
		}
	}
}

bool CTCSocket::IsModuleConnected(char module)
{
	auto pos = m_Modules.find(module);
	if (std::string::npos == pos)
		return false;
	auto lock = lockPos(pos);
	if (m_Pfd[pos].fd < 0)
		return false;

	// Quick non-blocking poll to detect dead sockets (the keepalive, a tcd that closed its end)
	const auto peer = probePeer(m_Pfd[pos].fd, true);
	if (EPeer::invalid == peer)
	{
		std::cerr << m_Prefix << "Transcoder module '" << ModuleLabel(module) << "' connection no longer open, dropping it" << std::endl;
		setPos(pos, -1);	// forgotten, not closed
		return false;
	}
	if (EPeer::alive != peer)
	{
		std::cerr << m_Prefix << "Transcoder module '" << ModuleLabel(module) << "' connection " << (EPeer::lost == peer ? "lost" : "closed by the transcoder") << std::endl;
		closePos(pos);
		return false;
	}
	return true;
}

int CTCSocket::GetFD(char module) const
{
	auto pos = m_Modules.find(module);
	if (std::string::npos == pos)
		return -1;
	auto lock = lockPos(pos);
	return m_Pfd[pos].fd;
}

char CTCSocket::GetMod(int fd) const
{
	for (unsigned i=0; i<m_Pfd.size(); i++)
	{
		if (fd == m_Pfd[i].fd)
		{
			return m_Modules[i];
		}
	}
	return '?';
}

bool CTCServer::AnyAreClosed()
{
	// every module: a standby tcd must not wait for a dead connection that sits
	// behind a module nobody has
	bool any = false;
	for (unsigned i = 0; i < m_Pfd.size(); i++)
	{
		// a module whose codec thread holds its lock (a send or a receive under way, a
		// stuck one ends after TC_IO_TIMEOUT) is looked at next time: waiting here
		// held up the handshakes of the connections TryAccept serves
		std::unique_lock<std::recursive_mutex> lock(*m_Locks[i], std::try_to_lock);
		if (!lock.owns_lock())
			continue;
		if (m_Pfd[i].fd < 0)
		{
			any = true;
			continue;
		}

		// Actively probe for dead connections (e.g. half-open after network outage),
		// and for a tcd that closed its end (stopped): that is only readable
		// otherwise, and a standby tcd would be told busy until something reads it
		bool readable = false;
		const auto peer = probePeer(m_Pfd[i].fd, true, &readable);
		if (EPeer::invalid == peer)
		{
			// no longer open: forgotten, not closed (its number may be another socket's by now)
			std::cerr << "Transcoder module '" << ModuleLabel(m_Modules[i]) << "' connection no longer open (maintenance probe)" << std::endl;
			setPos(i, -1);	// forgotten, not closed
			any = true;
		}
		else if (EPeer::alive != peer)
		{
			std::cerr << "Transcoder module '" << ModuleLabel(m_Modules[i]) << "' connection " << (EPeer::lost == peer ? "lost" : "closed by the transcoder") << " (maintenance probe)" << std::endl;
			closePos(i);
			any = true;
		}
		// a tcd that pings this connection (0.22.8 and later, every 5 s) and went
		// quiet: hung, while its kernel still answers the TCP keepalive. Closed, so a
		// standby tcd can take the module over; the tcd reconnects once it runs again
		// (a connection with something to read is alive: urfd itself may have stood still)
		else if (m_Pinged[i] && !readable && std::chrono::steady_clock::now() - m_LastRx[i] > std::chrono::seconds(TC_PING_TIMEOUT))
		{
			std::cerr << "Transcoder module '" << ModuleLabel(m_Modules[i]) << "' sent nothing for " << TC_PING_TIMEOUT << " s, its pings stopped (hung?): closing the connection" << std::endl;
			closePos(i);
			any = true;
		}
	}
	return any;
}

bool CTCSocket::Send(const STCPacket *packet, uint32_t *connection)
{
	auto pos = m_Modules.find(packet->module);
	if (pos == std::string::npos)
	{
		if(packet->codec_in == ECodecType::ping)
		{
			pos = 0; // There is at least one transcoding module, use it to send the ping
		}
		else
		{
			std::cerr << m_Prefix << "Can't Send() this packet to unconfigured module '" << ModuleLabel(packet->module) << "'" << std::endl;
			return true;
		}
	}
	if (sendBlocked())
		return true;	// before the lock: a sender stuck on that socket holds it
	auto lock = lockPos(pos);
	if (m_Pfd[pos].fd < 0 || sendBlocked())
		return true;	// closed meanwhile (a ping of tcd's reconnect thread)
	if (connection && pos < m_Connections.size())
		*connection = m_Connections[pos];
	unsigned count = 0;
	auto data = (const unsigned char *)packet;
	do {
		auto n = send(m_Pfd[pos].fd, data+count, sizeof(STCPacket)-count, MSG_NOSIGNAL);
		if (n <= 0)
		{
			if (0 == n)
			{
				std::cerr << m_Prefix << "CTCSocket::Send: socket on module '" << ModuleLabel(packet->module) << "' has been closed!" << std::endl;
			}
			else if (errno == EAGAIN || errno == EWOULDBLOCK)
			{
				// the sockets time out (SO_SNDTIMEO): a peer that stopped reading
				onSendTimeout(pos);
			}
			else
			{
				const int err = errno;
				std::cerr << m_Prefix << "CTCSocket::Send: " << strerror(err) << std::endl;
			}
			closePos(pos);
			return true;
		}
		count += n;
	} while (count < sizeof(STCPacket));
	return false;
}

void CTCSocket::onSendTimeout(size_t pos)
{
	// the reflector's sockets: a tcd that stopped reading
	std::cerr << m_Prefix << "Transcoder for module '" << ModuleLabel(m_Modules[pos]) << "' took no packet for " << TC_IO_TIMEOUT << " s (hung?): closing the connection" << std::endl;
}

bool CTCSocket::receive(int fd, STCPacket *packet)
{
	// called once poll() saw POLLIN, under the module's lock (the fd can't be closed
	// and given to a new connection meanwhile). A packet has TC_IO_TIMEOUT to arrive
	// whole, counted over all its parts: only a part that is not there yet waits, and
	// for what is left of it, on both sides (the sockets have no SO_RCVTIMEO). A part
	// when the time runs out (a peer that froze in the middle of a packet) is an error
	// and the caller closes: handed on as a packet, its rest was garbage, and the bytes
	// still to come were read as the next packet's start. Every error is logged here
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(TC_IO_TIMEOUT);
	size_t count = 0;
	while (count < sizeof(STCPacket))
	{
		auto n = recv(fd, (char *)packet + count, sizeof(STCPacket) - count, MSG_DONTWAIT);
		if (n > 0)
		{
			count += n;
			continue;
		}
		if (0 == n)
		{
			if (count)
				std::cerr << m_Prefix << "Transcoder packet on module '" << ModuleLabel(GetMod(fd)) << "' incomplete (" << count << " of " << sizeof(STCPacket) << " bytes, connection closed)" << std::endl;
			else
				std::cerr << m_Prefix << "Transcoder connection on module '" << ModuleLabel(GetMod(fd)) << "' closed by the other end" << std::endl;
			return true;
		}
		if (EINTR == errno)
			continue;
		if (EAGAIN != errno && EWOULDBLOCK != errno)
		{
			std::cerr << m_Prefix << "Transcoder connection on module '" << ModuleLabel(GetMod(fd)) << "': receive failed (" << strerror(errno) << ")" << std::endl;
			return true;
		}

		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		struct pollfd pfd = { fd, POLLIN, 0 };
		const int rv = left > 0 ? poll(&pfd, 1, (int)left) : 0;
		if (rv < 0 && EINTR == errno)
			continue;
		if (rv < 0)
		{
			std::cerr << m_Prefix << "Transcoder connection on module '" << ModuleLabel(GetMod(fd)) << "': poll failed (" << strerror(errno) << ") with " << count << " of " << sizeof(STCPacket) << " bytes read" << std::endl;
			return true;
		}
		if (0 == rv)
		{
			std::cerr << m_Prefix << "Transcoder packet on module '" << ModuleLabel(GetMod(fd)) << "' incomplete (" << count << " of " << sizeof(STCPacket) << " bytes after " << TC_IO_TIMEOUT << " s, hung?): closing the connection" << std::endl;
			return true;
		}
	}
	return false;
}

ETCReceive CTCServer::Receive(char module, STCPacket *packet, int ms, int *fd, uint32_t *connection)
{
	if (fd)
		*fd = -1;
	const auto pos = m_Modules.find(module);
	if (pos == std::string::npos)
	{
		std::cerr << "Can't receive on unconfigured module '" << ModuleLabel(module) << "'" << std::endl;
		return ETCReceive::none;
	}

	// held over the poll: the codec threads poll with 0 ms
	auto lock = lockPos(pos);
	auto pfds = &m_Pfd[pos];
	// the one exit once the lock is held: the caller waits on the connection as it is left here
	if (connection && pos < m_Connections.size())
		*connection = m_Connections[pos];	// what it reads from (before a close below)
	auto done = [&](ETCReceive r) { if (fd) *fd = pfds->fd; return r; };
	if (pfds->fd < 0)
		return done(ETCReceive::none);

	auto n = poll(pfds, 1, ms);
	if (n < 0 && EINTR == errno)
		return done(ETCReceive::none);	// a signal, the connection is fine
	if (n < 0)
	{
		perror("Recieve poll");
		closePos(pos);
		return done(ETCReceive::none);
	}

	if (0 == n)
		return done(ETCReceive::none);	// timeout

	bool rv = false;
	if (pfds->revents & POLLIN)
	{
		rv = receive(pfds->fd, packet);
		if (!rv)
			heard(pos, packet->codec_in == ECodecType::ping);
	}

	// an error or hangup that came with the data: closed once nothing is left to read
	// (the codec thread comes back for the rest in the same round, a tcd's last
	// report among it)
	const auto peer = rv ? EPeer::alive : classify(pfds->fd, pfds->revents, true);
	if (EPeer::invalid == peer)
	{
		// the descriptor is no longer open (closed at shutdown): forget it, or the
		// codec thread polls it again at once, forever
		std::cerr << "Transcoder connection on module '" << ModuleLabel(module) << "' no longer open, dropping it" << std::endl;
		setPos(pos, -1);	// forgotten, not closed
	}
	else if (EPeer::alive != peer)
	{
		std::cerr << "Transcoder connection on module '" << ModuleLabel(module) << "' " << (EPeer::lost == peer ? "failed" : "closed by the transcoder") << ", closing it" << std::endl;
		closePos(pos);
	}

	if (rv)
		closePos(pos);

	// only an error or hangup, nothing read: there is no packet
	if (rv || !(pfds->revents & POLLIN))
		return done(ETCReceive::none);

	if (packet->codec_in == ECodecType::ping)
	{
		KeepReport(*packet);
		if (EPeer::alive == peer)	// not of a connection just closed
			KeepSettings(pos, *packet);
		return done(ETCReceive::ping);
	}
	return done(ETCReceive::packet);
}

void CTCServer::KeepReport(const STCPacket &packet)
{
	STCReport report;
	if (!GetTCReport(packet, report))
		return;	// a plain ping
	std::lock_guard<std::mutex> lock(m_ReportMutex);
	if (m_Reports.size() < 256)	// taken every 100 ms (MaintenanceThread): one report per stream is far fewer
		m_Reports.push_back({ packet.module, packet.streamid, report });
}

void CTCServer::KeepSettings(size_t pos, const STCPacket &packet)
{
	if (pos >= m_YsfGain.size() || pos >= m_TcdVersion.size())
		return;
	STCSettings settings;
	if (!GetTCSettings(packet, settings))
	{
		// a plain ping, without settings or a report of any version: a tcd before
		// 0.23.10, which sends no settings
		uint32_t magic;
		memcpy(&magic, packet.usrp, sizeof(magic));
		if (packet.codec_in == ECodecType::ping && magic != TC_SETTINGS_MAGIC && magic != TC_REPORT_MAGIC)
			KeepVersion(pos, 0);
		return;
	}
	const int8_t gain = int8_t(std::clamp(int(settings.ysf_gain), -24, 12));
	const uint8_t flags = settings.flags & (TC_SETTINGS_DMR_UNCHANGED | TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR);
	const uint16_t both = uint16_t(uint8_t(gain)) | uint16_t(flags << 8);
	const uint16_t was = m_YsfGain[pos].exchange(both);
	const uint16_t ysf = 0xffu | (TC_SETTINGS_DMR_UNCHANGED << 8);
	if ((was & ysf) != (both & ysf))
		std::cout << "Transcoder of module '" << ModuleLabel(m_Modules[pos]) << "': YSF DN " << (gain > 0 ? "+" : "") << int(gain) << " dB to DMR"
		          << ((flags & TC_SETTINGS_DMR_UNCHANGED) ? ", not for DMR/YSF DN sources (passed on unchanged)" : "") << std::endl;
	const uint8_t none = flags & (TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR);
	if (none && none != ((was >> 8) & (TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR)))
		std::cout << "Transcoder of module '" << ModuleLabel(m_Modules[pos]) << "': no vocoder for "
		          << (none == (TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR) ? "D-Star and DMR, their" : none == TC_SETTINGS_NO_DSTAR ? "D-Star, its" : "DMR, its")
		          << " streams pass untranscoded" << std::endl;
	KeepVersion(pos, (settings.flags & TC_SETTINGS_VERSION)
		? (uint32_t(settings.ver_major) << 16) | (uint32_t(settings.ver_minor) << 8) | uint32_t(settings.ver_revision) : 0);
}

// tcd's release (0: one before 4.44.1, which does not send it), said once per
// release while urfd runs: a tcd serves many modules, each of them its own
// connection, and several tcds of different releases reconnect in any order
void CTCServer::KeepVersion(size_t pos, uint32_t ver)
{
	if (m_TcdVersion[pos].exchange(ver) == ver)
		return;
	{
		std::lock_guard<std::mutex> lock(m_LoggedMutex);
		if (!m_LoggedVersions.insert(ver).second)
			return;
	}
	const uint32_t own = (uint32_t(URFD_VERSION_MAJOR) << 16) | (uint32_t(URFD_VERSION_MINOR) << 8) | uint32_t(URFD_VERSION_REVISION);
	std::ostringstream line;
	line << "Transcoder: ";
	if (ver)
		line << "tcd " << (ver >> 16) << '.' << ((ver >> 8) & 0xffu) << '.' << (ver & 0xffu);
	else
		line << "a tcd before 4.44.1";
	line << " (first on module '" << ModuleLabel(m_Modules[pos]) << "')";
	if (ver != own)
		line << ", this urfd is " << URFD_VERSION_MAJOR << '.' << URFD_VERSION_MINOR << '.' << URFD_VERSION_REVISION
		     << ": transcoding works, but use the same release for both (what a newer side adds needs the other one too)";
	line << '\n';
	std::cout << line.str() << std::flush;
}

int CTCServer::GetYsfGain(char module, bool same_mode) const
{
	const auto pos = m_Modules.find(module);
	if (pos >= m_YsfGain.size())
		return 0;
	const uint16_t both = m_YsfGain[pos].load(std::memory_order_relaxed);
	if (same_mode && ((both >> 8) & TC_SETTINGS_DMR_UNCHANGED))
		return 0;
	return int(int8_t(both & 0xffu));
}

uint8_t CTCServer::NoVocoder(char module) const
{
	const auto pos = m_Modules.find(module);
	if (pos >= m_YsfGain.size())
		return 0;
	return uint8_t(m_YsfGain[pos].load(std::memory_order_relaxed) >> 8) & (TC_SETTINGS_NO_DSTAR | TC_SETTINGS_NO_DMR);
}

bool CTCServer::Open(const std::string &address, const std::string &modules, uint16_t port)
{
	// called once (CReflector::Start), before the codec threads, which then hold
	// the connections and wakes made here
	m_Modules.assign(modules);

	m_Ip = CIp(address.c_str(), AF_UNSPEC, SOCK_STREAM, port);

	m_Pfd.resize(m_Modules.size());
	for (auto &pf : m_Pfd)
	{
		pf.fd = -1;
		pf.events = POLLIN;
		pf.revents = 0;
	}
	m_Standby.assign(m_Modules.size(), false);
	m_LastRx.assign(m_Modules.size(), std::chrono::steady_clock::now());
	m_Pinged.assign(m_Modules.size(), 0);
	initLocks();
	m_Connections = std::vector<std::atomic<uint32_t>>(m_Modules.size());
	m_YsfGain = std::vector<std::atomic<uint16_t>>(m_Modules.size());
	m_TcdVersion = std::vector<std::atomic<uint32_t>>(m_Modules.size());
	for (auto &v : m_TcdVersion)
		v = TCD_VERSION_NONE;
	// the codec threads' wakes, before they start (a frame pushed, a connection's change)
	m_Wake.clear();
	for (size_t i = 0; i < m_Modules.size(); i++)
	{
		m_Wake.push_back(std::make_unique<CWakeFd>());
		if (!m_Wake[i]->Open())
			std::cerr << "Transcoder module '" << ModuleLabel(m_Modules[i]) << "': no wake descriptor (" << strerror(errno) << "), its codec thread looks every 20 ms" << std::endl;
	}

	// Create persistent listen socket
	m_ListenFd = socket(m_Ip.GetFamily(), SOCK_STREAM, 0);
	if (m_ListenFd < 0)
	{
		perror("Open socket");
		return true;
	}

	int yes = 1;
	if (setsockopt(m_ListenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(int)) < 0)
	{
		close(m_ListenFd);
		m_ListenFd = -1;
		perror("Open setsockopt");
		return true;
	}

	if (bind(m_ListenFd, m_Ip.GetCPointer(), m_Ip.GetSize()) < 0)
	{
		close(m_ListenFd);
		m_ListenFd = -1;
		perror("Open bind");
		return true;
	}

	if (listen(m_ListenFd, 3) < 0)
	{
		perror("Open listen");
		close(m_ListenFd);
		m_ListenFd = -1;
		return true;
	}

	// Set listen socket non-blocking for use with TryAccept
	int flags = fcntl(m_ListenFd, F_GETFL, 0);
	fcntl(m_ListenFd, F_SETFL, flags | O_NONBLOCK);

	// the modules a tcd may connect for now, not every module that has a slot
	std::string accepted;
	for (char m : m_Modules)
		if (!m_Accept || m_Accept(m))
			accepted += ModuleLabel(m);
	std::cout << "Waiting at " << m_Ip << " for transcoder connections for modules " << accepted << (m_Password.empty() ? "" : ", password required") << "..." << std::endl;

	// Non-blocking: don't wait for TCD here, maintenance thread handles it
	return false;
}

// A new connection waits in m_Pending, non-blocking, until it has sent its module
// byte and, with a Password, answered the challenge. TryAccept() moves each one on
// as far as its data allows and never waits on one, so a peer that sends nothing
// holds up neither this status thread nor the next connection.
void CTCServer::TryAccept(int ms)
{
	if (m_ListenFd < 0)
		return;

	// Probe existing connections for dead sockets first
	AnyAreClosed();

	// Poll the listen socket and the connections in their handshake
	std::vector<struct pollfd> pfds(1 + m_Pending.size());
	pfds[0] = { m_ListenFd, POLLIN, 0 };
	// one through its handshake (ready) only waits for its module's lock: polled,
	// its peer closing or sending made poll() return at once, again and again
	for (unsigned i = 0; i < m_Pending.size(); i++)
		pfds[i + 1] = { m_Pending[i].ready ? -1 : m_Pending[i].fd, POLLIN, 0 };
	if (poll(pfds.data(), pfds.size(), ms) < 0)
		return;

	const auto now = std::chrono::steady_clock::now();
	std::vector<SPending> waiting;
	for (unsigned i = 0; i < m_Pending.size(); i++)
	{
		auto &p = m_Pending[i];
		// one through its handshake waits for its module's lock only (establish); its
		// peer may leave meanwhile: dropped then, not kept in a pending slot until
		// the lock is free
		bool done = p.ready ? (establish(p) || droppedGone(p)) : (pfds[i + 1].revents ? advance(p) : false);
		if (! done && now > p.deadline)
		{
			std::cerr << "Transcoder connection from " << p.peer << " dropped: " << (p.ready ? "its module stayed busy" : p.module ? "no answer to the password challenge" : "no module byte") << std::endl;
			close(p.fd);
			done = true;
		}
		if (! done)
			waiting.push_back(p);
	}
	m_Pending.swap(waiting);

	if (pfds[0].revents & POLLIN)
		acceptnew();
}

void CTCServer::acceptnew()
{
	// a bounded number per call, so a flood of connections can't keep the status thread here
	for (unsigned i = 0; i < TC_PENDING_MAX; i++)
	{
		SPending p {};
		socklen_t sin_size = sizeof(struct sockaddr_storage);
		p.fd = accept(m_ListenFd, p.peer.GetPointer(), &sin_size);
		if (p.fd < 0)
		{
			if (errno != EAGAIN && errno != EWOULDBLOCK)
				perror("Accept accept");
			return;
		}

		// non-blocking for the handshake; BSD hands the listen socket's O_NONBLOCK on, Linux does not
		fcntl(p.fd, F_SETFL, fcntl(p.fd, F_GETFL, 0) | O_NONBLOCK);
		p.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(TC_PENDING_TIMEOUT);

		// the oldest makes room: a tcd answers within a round trip, a flood would have to
		// outpace that to push it out
		if (m_Pending.size() >= TC_PENDING_MAX)
		{
			std::cerr << "Too many transcoder connections in their handshake, dropping the one from " << m_Pending.front().peer << std::endl;
			close(m_Pending.front().fd);
			m_Pending.erase(m_Pending.begin());
		}
		m_Pending.push_back(p);
	}
}

// returns true when the connection has left the handshake, established or closed
bool CTCServer::advance(SPending &p)
{
	if (0 == p.module)
	{
		char mod;
		auto n = recv(p.fd, &mod, 1, 0);
		if (n < 0 && (EAGAIN == errno || EWOULDBLOCK == errno))
			return false;
		if (n != 1)
		{
			if (RejectLog("Transcoder: refused connections", p.peer.GetAddress()))
				std::cerr << "Transcoder connection from " << p.peer << " closed without a module byte" << std::endl;
			close(p.fd);
			return true;
		}
		// a standby tcd sends the letter in lower case
		bool standby = mod >= 'a' && mod <= 'z';
		if (standby)
			mod -= 'a' - 'A';
		else
			standby = FromPrivateStandby(mod);
		if (IsPrivateCode(mod) && m_Accept && !m_Accept(mod))
		{
			// private calls are off or have fewer channels: tcd asks again, no news
			close(p.fd);
			return true;
		}
		if (0 == mod || std::string::npos == m_Modules.find(mod) || (m_Accept && !m_Accept(mod)))
		{
			if (RejectLog("Transcoder: refused connections", p.peer.GetAddress()))
			{
				// scanners send anything: a byte that is not printable as hex, so the log stays one line
				char shown[8];
				if (std::isprint((unsigned char)mod))
					snprintf(shown, sizeof(shown), "'%c'", mod);
				else
					snprintf(shown, sizeof(shown), "0x%02x", (unsigned char)mod);
				std::cerr << "New connection for module " << shown << " from " << p.peer << ", but it's not configured!" << std::endl;
			}
			close(p.fd);
			return true;
		}
		p.module = mod;
		p.standby = standby;

		if (m_Password.empty())
		{
			p.ready = true;
			p.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(TC_READY_TIMEOUT);
			return establish(p);
		}

		uint8_t challenge[TC_AUTH_MAGIC_LEN + TC_AUTH_NONCE_LEN];
		memcpy(challenge, TC_AUTH_MAGIC, TC_AUTH_MAGIC_LEN);
		std::ifstream urandom("/dev/urandom", std::ios::binary);
		if (! urandom.read((char *)challenge + TC_AUTH_MAGIC_LEN, TC_AUTH_NONCE_LEN))
		{
			std::cerr << "Transcoder authentication: could not read /dev/urandom" << std::endl;
			close(p.fd);
			return true;
		}
		memcpy(p.nonce, challenge + TC_AUTH_MAGIC_LEN, TC_AUTH_NONCE_LEN);
		// nothing was sent on this socket yet, so its buffer takes the 36 bytes at once
		if ((ssize_t)sizeof(challenge) != send(p.fd, challenge, sizeof(challenge), MSG_NOSIGNAL))
		{
			std::cerr << "Transcoder authentication: could not send the challenge for module '" << ModuleLabel(p.module) << "' to " << p.peer << std::endl;
			close(p.fd);
			return true;
		}
		return false;
	}

	auto n = recv(p.fd, p.answer + p.got, sizeof(p.answer) - p.got, 0);
	if (n < 0 && (EAGAIN == errno || EWOULDBLOCK == errno))
		return false;
	if (n <= 0)
	{
		if (RejectLog("Transcoder: refused connections", p.peer.GetAddress()))
			std::cerr << "Transcoder connection for module '" << ModuleLabel(p.module) << "' from " << p.peer << " refused: no answer to the password challenge" << std::endl;
		close(p.fd);
		return true;
	}
	p.got += n;
	if (p.got < sizeof(p.answer))
		return false;

	uint8_t expected[32];
	auth_digest(m_Password, p.nonce, p.module, expected);
	uint8_t diff = 0;
	for (unsigned i = 0; i < sizeof(expected); i++)
		diff |= p.answer[i] ^ expected[i];
	if (diff)
	{
		if (RejectLog("Transcoder: refused connections", p.peer.GetAddress()))
			std::cerr << "Transcoder connection for module '" << ModuleLabel(p.module) << "' from " << p.peer << " refused: wrong password" << std::endl;
		close(p.fd);
		return true;
	}

	const char ok = TC_AUTH_OK;
	if (1 != send(p.fd, &ok, 1, MSG_NOSIGNAL))
	{
		close(p.fd);
		return true;
	}
	p.ready = true;
	p.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(TC_READY_TIMEOUT);
	return establish(p);
}

// true when the peer of a connection in m_Pending has left: the connection is gone then
bool CTCServer::droppedGone(SPending &p)
{
	// a ping waiting in it does not keep it: there is nobody to read it
	const auto peer = probePeer(p.fd, false);
	if (EPeer::alive == peer)
		return false;
	// a pending fd is m_Pending's alone, nothing else closes it: invalid can't happen
	if (RejectLog("Transcoder: connections gone before established", p.peer.GetAddress()))
		std::cerr << "Transcoder connection for module '" << ModuleLabel(p.module) << "' from " << p.peer << " " << (EPeer::lost == peer ? "lost" : "closed") << " before it was established" << std::endl;
	close(p.fd);
	return true;
}

// returns false when the module's lock is taken: tried again by the next TryAccept()
bool CTCServer::establish(SPending &p)
{
	const auto pos = m_Modules.find(p.module);
	// not waiting for a codec thread that holds the lock (a send or a receive under
	// way, a stuck one ends after TC_IO_TIMEOUT), as in AnyAreClosed(): this thread
	// serves the other connections and modules meanwhile
	std::unique_lock<std::recursive_mutex> lock(*m_Locks[pos], std::try_to_lock);
	if (!lock.owns_lock())
		return false;

	// a tcd that left right after its handshake is not installed as a dead connection
	if (droppedGone(p))
		return true;

	// switched off by a reload during the handshake
	if (m_Accept && !m_Accept(p.module))
	{
		close(p.fd);
		return true;
	}

	if (p.standby || IsPrivateCode(p.module))
	{
		// a standby tcd gets the module only while no other tcd has it, a private
		// channel of a normal one also in place of a standby one
		const bool free = m_Pfd[pos].fd < 0 || (!p.standby && m_Standby[pos]);
		const char answer = free ? TC_STANDBY_OK : TC_STANDBY_BUSY;
		if (1 != send(p.fd, &answer, 1, MSG_NOSIGNAL) || TC_STANDBY_BUSY == answer)
		{
			close(p.fd);
			return true;
		}
		if (p.standby)
			std::cout << "Standby transcoder from " << p.peer << " takes over module '" << ModuleLabel(p.module) << "'" << std::endl;
	}

	// A second tcd for a module that has a live one: refused, or the two would
	// replace each other's connection without end. TryAccept() has probed the
	// connection just now, so it is alive as far as we can tell: a tcd that
	// stopped or restarted has closed it, one that vanished (network) is found by
	// the TCP keepalive within half a minute, and its reconnect gets through then.
	if (m_Pfd[pos].fd >= 0 && !m_Standby[pos] && !p.standby)
	{
		if (RejectLog("Transcoder: second connections", p.peer.GetAddress()))
			std::cerr << "Transcoder connection for module '" << ModuleLabel(p.module) << "' from " << p.peer << " refused: module '" << ModuleLabel(p.module) << "' has a live transcoder connection (a second tcd for the same modules?)" << std::endl;
		close(p.fd);
		return true;
	}

	// blocking again for normal operation
	fcntl(p.fd, F_SETFL, fcntl(p.fd, F_GETFL, 0) & ~O_NONBLOCK);

	// a normal connection replaces a standby one
	if (m_Pfd[pos].fd >= 0)
	{
		std::cout << "Transcoder for module '" << ModuleLabel(p.module) << "' is back, the standby one gives it up" << std::endl;
		closePos(pos);
	}
	m_Standby[pos] = p.standby;

	// Enable TCP keepalive to detect dead connections
	int keepalive = 1;
	setsockopt(p.fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
	int idle = 10;      // start probes after 10s idle
	int interval = 5;   // probe every 5s
	int count = 3;      // 3 failed probes = dead
	setsockopt(p.fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
	setsockopt(p.fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
	setsockopt(p.fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));

	// Send every frame at once: with Nagle, a frame waits for the ACK of the
	// previous one, which the peer delays until it has data of its own to send
	int nodelay = 1;
	setsockopt(p.fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

	// a tcd that hangs while a stream is on the air stops reading: its buffers fill
	// and a send would block for good, holding the module's lock. It gives up after
	// TC_IO_TIMEOUT, and the connection is closed (one that froze in the middle of a
	// packet: receive() keeps its own TC_IO_TIMEOUT)
	struct timeval iotimeout = { TC_IO_TIMEOUT, 0 };
	setsockopt(p.fd, SOL_SOCKET, SO_SNDTIMEO, &iotimeout, sizeof(iotimeout));

	{ std::ostringstream s; s << "File descriptor " << p.fd << " opened TCP port for module '" << ModuleLabel(p.module) << "' on " << p.peer; std::cout << s.str() << std::endl; }

	m_LastRx[pos] = std::chrono::steady_clock::now();
	m_Pinged[pos] = 0;
	setPos(pos, p.fd);
	return true;
}

bool CTCClient::Open(const std::string &address, const std::string &modules, uint16_t port)
{
	m_Address.assign(address);
	m_Modules.assign(modules);
	m_Port = port;

	m_Pfd.resize(m_Modules.size());
	for (auto &pf : m_Pfd)
	{
		pf.fd = -1;
		pf.events = POLLIN;
	}
	m_StandbyState.assign(m_Modules.size(), 0);
	initLocks();

	std::cout << m_Prefix << "Connecting to the TCP server..." << std::endl;

	// a module the reflector does not take now (not in its [Transcoder] Modules,
	// a wrong password, the reflector down or not started yet) is tried again by
	// ReConnect(), so tcd starts completely (monitor included) and keeps running;
	// a standby module that another tcd has is no news, Connect() tells about it
	std::string missing;
	bool silent = false;	// the host did not answer one: the others go to ReConnect() at once
	for (char c : modules)
	{
		if (IsPrivateCode(c))
			continue;	// the first round of ReConnect(): the modules do not wait for them
		const auto before = std::chrono::steady_clock::now();
		if ((silent || Connect(c, false) || GetFD(c) < 0) && !IsStandby(c))
			missing += c;
		if (std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(1900))
			silent = true;
	}
	if (!missing.empty())
		std::cerr << m_Prefix << "Module(s) " << missing << " not connected yet (reflector not reachable or refused them), tried again every few seconds" << std::endl;
	return false;
}

bool CTCClient::Connect(char module, bool blocking, int *fd_out)
{
	const auto pos = m_Modules.find(module);
	if (pos == std::string::npos)
	{
		std::cerr << m_Prefix << "CTCClient::Connect: could not find module '" << ModuleLabel(module) << "' in configured modules!" << std::endl;
		return true;
	}
	CIp ip(m_Address.c_str(), AF_UNSPEC, SOCK_STREAM, m_Port);

	auto fd = socket(ip.GetFamily(), SOCK_STREAM, 0);
	if (fd < 0)
	{
		std::cerr << m_Prefix << "Could not open socket for module '" << ModuleLabel(module) << "'" << std::endl;
		{ const int err = errno; std::cerr << m_Prefix << "TC client socket: " << strerror(err) << std::endl; }
		return true;
	}

	int yes = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(int)))
	{
		std::cerr << m_Prefix << "Moudule " << ModuleLabel(module) << " error:";
		{ const int err = errno; std::cerr << "setsockopt: " << strerror(err) << std::endl; }
		close(fd);
		return true;
	}

	if (blocking)
	{
		// Initial startup: block until reflector is available
		unsigned count = 0;
		while (connect(fd, ip.GetCPointer(), ip.GetSize()))
		{
			if (ECONNREFUSED == errno)
			{
				if (0 == ++count % 100) std::cout << m_Prefix << "Connection refused! Restart the reflector." << std::endl;
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
			else
			{
				std::cerr << m_Prefix << "Module " << ModuleLabel(module) << " error: ";
				{ const int err = errno; std::cerr << "connect: " << strerror(err) << std::endl; }
				close(fd);
				return true;
			}
		}
	}
	else
	{
		// Reconnect: at most 2 s, a host that drops the SYNs would hold a blocking
		// connect() for minutes and with it the thread that reads the reflector
		const int flags = fcntl(fd, F_GETFL, 0);
		fcntl(fd, F_SETFL, flags | O_NONBLOCK);
		int err = 0;
		if (connect(fd, ip.GetCPointer(), ip.GetSize()))
		{
			err = errno;
			if (EINPROGRESS == err)
			{
				struct pollfd pfd = { fd, POLLOUT, 0 };
				const int rv = poll(&pfd, 1, 2000);
				socklen_t len = sizeof(err);
				if (0 == rv)
					err = ETIMEDOUT;
				else if (rv < 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len))
					err = errno;
			}
		}
		if (err)
		{
			if (err != ECONNREFUSED)
				std::cerr << m_Prefix << "Reconnect module " << ModuleLabel(module) << ": connect: " << strerror(err) << std::endl;
			close(fd);
			return false;
		}
		fcntl(fd, F_SETFL, flags);
	}

	const bool standby = IsStandby(module);
	const bool priv = IsPrivateCode(module);	// AskRound logs for them
	// a standby tcd sends it in lower case
	const char id = !standby ? module : priv ? PrivateStandbyCode(module) : char(module + ('a' - 'A'));
	int sent = send(fd, &id, 1, 0); // send the identification byte
	if (sent < 0)
	{
		std::cerr << m_Prefix << "Error sending ID byte to module '" << ModuleLabel(module) << "':" << std::endl;
		{ const int err = errno; std::cerr << m_Prefix << "send: " << strerror(err) << std::endl; }
		close(fd);
		return true;
	}
	else if (0 == sent)
	{
		std::cerr << m_Prefix << "Could not set ID byte to module '" << ModuleLabel(module) << "'" << std::endl;
		close(fd);
		return true;
	}

	if (! m_Password.empty() && authenticate(fd, module, IsAsked(module)))
	{
		close(fd);
		if (standby && !priv && 2 != m_StandbyState[pos])
			std::cerr << m_Prefix << "Module " << ModuleLabel(module) << " (standby): the reflector refused it (not in its [Transcoder] Modules, a wrong Password, or urfd older than 4.26.0), tried again quietly" << std::endl;
		m_StandbyState[pos] = 2;
		return true;
	}

	if (IsAsked(module))
	{
		// the reflector's answer: it takes the module, or another tcd has it
		struct timeval tv = { 2, 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		char answer = 0;
		const auto n = recv(fd, &answer, 1, MSG_WAITALL);
		struct timeval notv = { 0, 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &notv, sizeof(notv));
		if (1 == n && TC_STANDBY_BUSY == answer)
		{
			close(fd);
			if (!priv && 1 != m_StandbyState[pos])
				std::cout << m_Prefix << "Module " << ModuleLabel(module) << " (standby): another transcoder has it, taking over when it is gone" << std::endl;
			m_StandbyState[pos] = 1;
			return false;
		}
		if (1 != n || TC_STANDBY_OK != answer)
		{
			close(fd);
			if (!priv && 2 != m_StandbyState[pos])
				std::cerr << m_Prefix << "Module " << ModuleLabel(module) << " (standby): the reflector refused it (not in its [Transcoder] Modules, or urfd older than 4.26.0), tried again quietly" << std::endl;
			m_StandbyState[pos] = 2;
			return true;
		}
		if (standby)
			std::cout << m_Prefix << "Module " << ModuleLabel(module) << " (standby): no other transcoder has it, taking over" << std::endl;
		m_StandbyState[pos] = 0;
	}

	// with a send timeout (several reflectors): a reflector that stopped reading
	// holds a send that long at most, then the connection is closed (CTCSocket::Send)
	if (m_SendTimeoutMs > 0)
	{
		struct timeval sndtv = { m_SendTimeoutMs / 1000, (m_SendTimeoutMs % 1000) * 1000 };
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sndtv, sizeof(sndtv));
	}

	// Enable TCP keepalive to detect dead connections
	int keepalive = 1;
	setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
	int idle = 10;      // start probes after 10s idle
	int interval = 5;   // probe every 5s
	int cnt = 3;        // 3 failed probes = dead
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
	setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));

	// Send every frame at once, see CTCServer::establish
	int nodelay = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

	{ std::ostringstream s; s << m_Prefix << "File descriptor " << fd << " on " << ip << " opened for module '" << ModuleLabel(module) << "'"; std::cout << s.str() << std::endl; }

	if (fd_out)
	{
		*fd_out = fd;
		return false;
	}
	setPos(pos, fd);
	ping(module);

	return false;
}

// returns true if the reflector did not accept the password; quiet: no log
bool CTCClient::authenticate(int fd, char module, bool quiet)
{
	struct timeval tv = { 2, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	uint8_t challenge[TC_AUTH_MAGIC_LEN + TC_AUTH_NONCE_LEN];
	auto n = recv(fd, challenge, sizeof(challenge), MSG_WAITALL);
	if (n != (ssize_t)sizeof(challenge) || memcmp(challenge, TC_AUTH_MAGIC, TC_AUTH_MAGIC_LEN))
	{
		if (! quiet)
			std::cerr << m_Prefix << "Module " << ModuleLabel(module) << ": the reflector sent no password challenge, is Password set in its [Transcoder] section?" << std::endl;
		return true;
	}

	uint8_t answer[32];
	auth_digest(m_Password, challenge + TC_AUTH_MAGIC_LEN, module, answer);
	if ((ssize_t)sizeof(answer) != send(fd, answer, sizeof(answer), MSG_NOSIGNAL))
	{
		{ const int err = errno; std::cerr << m_Prefix << "TC client send: " << strerror(err) << std::endl; }
		return true;
	}

	char ok = 0;
	n = recv(fd, &ok, 1, MSG_WAITALL);
	if (n != 1 || ok != TC_AUTH_OK)
	{
		if (! quiet)
			std::cerr << m_Prefix << "Module " << ModuleLabel(module) << ": the reflector refused the password, Password in tcd.ini must be the one of its [Transcoder] section" << std::endl;
		return true;
	}

	struct timeval notv = { 0, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &notv, sizeof(notv));
	return false;
}

void CTCClient::ping(char module)
{
	if (sendBlocked() || GetFD(module) < 0)	// under the module's lock; Send() checks again
		return;
	STCPacket packet{};	// zeroed but for the settings: never read as a report (TCPacketDef.h)
	packet.codec_in = ECodecType::ping;
	packet.module = module;
	STCSettings settings{};
	settings.magic = TC_SETTINGS_MAGIC;
	settings.version = 1;
	settings.ysf_gain = m_SendYsfGain.load();
	const uint8_t none = IsPrivateCode(module) ? m_SendNoVocoderPrivate[PrivateIndex(module)].load() : m_SendNoVocoder.load();
	settings.flags = m_SendFlags.load() | none | TC_SETTINGS_VERSION;
	settings.ver_major = URFD_VERSION_MAJOR;
	settings.ver_minor = URFD_VERSION_MINOR;
	settings.ver_revision = URFD_VERSION_REVISION;
	memcpy(packet.usrp, &settings, sizeof(settings));
	Send(&packet);
}

void CTCClient::ReConnect() // and sometimes ping
{
	auto now = std::chrono::steady_clock::now();
	std::chrono::duration<double> secs = now - m_LastPing;

	// a send to the reflector timed out: it is hung, all its connections go (the
	// flag only after: a sender meanwhile still fails at once), the reconnects follow
	if (m_Hung.load())
	{
		Close();
		m_Hung = false;
	}

	// Probe all sockets to detect dead connections before checking FDs
	for (char m : m_Modules)
		IsModuleConnected(m);

	// whether the connect worker is through, asked before its connections are taken:
	// a worker seen idle has put all of them in m_ConnectReady, none comes later
	const bool idle = !m_ConnectWorker.valid() || m_ConnectWorker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;

	// the connections the worker made: in place now, on this thread
	std::vector<std::pair<size_t, int>> ready;
	{
		std::lock_guard<std::mutex> lock(m_ConnectMutex);
		ready.swap(m_ConnectReady);
	}
	for (auto &[pos, fd] : ready)
	{
		auto plock = lockPos(pos);
		if (m_Pfd[pos].fd < 0)
		{
			setPos(pos, fd);
			ping(m_Modules[pos]);
		}
		else
			close(fd);
	}

	// Check if any module needs reconnecting, and whether any has a connection
	bool need_reconnect = false, connected = false;
	for (char m : m_Modules)
	{
		if (GetFD(m) >= 0)
			connected = true;
		else if (!IsAsked(m))
			need_reconnect = true;
	}

	// the regular modules without a connection, after the backoff
	std::string reconnect;
	if (need_reconnect)
	{
		std::chrono::duration<double> since_last = now - m_LastAttempt;

		if (idle && since_last.count() >= m_BackoffSecs)
		{
			for (char m : m_Modules)
				if (!IsAsked(m) && 0 > GetFD(m))
					reconnect += m;
			m_LastAttempt = now;

			// the next attempt waits longer (max 5s), also after one that connected: a
			// reflector that drops the connection at once (another tcd has the module)
			// must not get a reconnect in a tight loop
			m_BackoffSecs = (m_BackoffSecs < 0.5) ? 0.5 : std::min(m_BackoffSecs * 2.0, 5.0);
		}
	}
	else if (now - m_LastAttempt > std::chrono::seconds(10))
	{
		// connected for a while: the next loss is retried at once
		m_BackoffSecs = 0.0;
	}

	// a standby module another tcd has, and the private channels: asked again every
	// 3 s, quietly and outside the backoff of the others. The private ones not while
	// the reflector is gone: trying them could hold up the modules' reconnect
	std::string ask;
	if (idle && now - m_LastStandby >= std::chrono::seconds(3))
	{
		m_LastStandby = now;
		for (char m : m_Modules)
			if (IsAsked(m) && 0 > GetFD(m) && (!IsPrivateCode(m) || connected || !need_reconnect))
				ask += m;
	}

	// both on the worker thread, one round at a time
	if (!reconnect.empty() || !ask.empty())
		m_ConnectWorker = std::async(std::launch::async, [this, reconnect, ask] {
			SetThreadName("urfd-tc-connect");
			bool silent = false;
			for (char m : reconnect)
			{
				std::cout << m_Prefix << "Reconnecting module " << ModuleLabel(m) << "..." << std::endl;
				const auto before = std::chrono::steady_clock::now();
				ConnectReady(m);
				if (std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(1900))
				{
					silent = true;	// the host did not answer: the other modules wait for the next round
					break;
				}
			}
			if (!silent)
				AskRound(ask);
		});

	// a setting changed: the reflector has it with the next frames, not 5 s later
	if(secs.count() > 5.0 || m_SettingsChanged.exchange(false))
	{
		// on every module's connection (tcd 0.22.8): the reflector closes one that
		// pinged and then went quiet for TC_PING_TIMEOUT, a hung tcd
		for (char m : m_Modules)
			ping(m);
		m_LastPing = now;
	}
}

// a connection for the module that ReConnect() puts in place; false without one
bool CTCClient::ConnectReady(char module)
{
	int fd = -1;
	if (Connect(module, false, &fd) || fd < 0)
		return false;
	std::lock_guard<std::mutex> lock(m_ConnectMutex);
	m_ConnectReady.push_back({ m_Modules.find(module), fd });
	return true;
}

// the standby modules, then the private channels, on the connect worker
void CTCClient::AskRound(const std::string &modules)
{
	std::string busy;	// the private channels another tcd has, as far as that is news
	for (char m : modules)
	{
		if (!IsPrivateCode(m))
		{
			ConnectReady(m);
			continue;
		}
		int &state = m_StandbyState[m_Modules.find(m)];
		const int before = state;
		state = 0;	// Connect() sets it, unless the reflector is gone
		if (ConnectReady(m))
			continue;
		if (1 == state)
		{
			if (1 != before)
				busy += " " + ModuleLabel(m);
			continue;
		}
		// the reflector takes the channels from p1 up to its [Private] Channels, or it
		// is gone: the others wait for the next round
		if (2 == state && 2 != before)
			std::cout << m_Prefix << "Private channels from " << ModuleLabel(m) << " on: the reflector does not take them ([Private] in urfd.ini, a wrong Password, or an older urfd), tried again quietly" << std::endl;
		break;
	}
	if (!busy.empty())
		std::cout << m_Prefix << "Private channels" << busy << ": another transcoder has them, taking over when it is gone" << std::endl;
}

void CTCClient::onSendTimeout(size_t pos)
{
	// the client's sockets (SO_SNDTIMEO, Connect): a reflector that stopped reading
	std::cerr << m_Prefix << "Reflector took no packet on module '" << ModuleLabel(m_Modules[pos]) << "' for " << m_SendTimeoutMs << " ms (hung?): closing its connections" << std::endl;
	m_Hung = true;
}

void CTCClient::PollFds(std::vector<struct pollfd> &out) const
{
	// polled on a copy: another thread (SendToReflector, the reconnect) may close a
	// connection and make a new one meanwhile, maybe with the same fd number. Each
	// one is then read under its module's lock, and only if it is still the one polled
	for (auto pfd : m_Pfd)
	{
		pfd.revents = 0;
		out.push_back(pfd);
	}
}

void CTCClient::Receive(std::queue<std::unique_ptr<STCPacket>> &queue, int ms)
{
	std::vector<struct pollfd> pfds;
	PollFds(pfds);

	auto rv = poll(pfds.data(), pfds.size(), ms);

	if (rv < 0)
	{
		{ const int err = errno; std::cerr << m_Prefix << "Receive poll: " << strerror(err) << std::endl; }
		return;
	}

	if (0 == rv)
		return;

	ReadPolled(pfds.data(), queue);
}

void CTCClient::ReadPolled(const struct pollfd *pfds, std::queue<std::unique_ptr<STCPacket>> &queue)
{
	for (size_t i = 0; i < m_Pfd.size(); i++)
	{
		const auto &pfd = pfds[i];
		if (pfd.fd < 0 || 0 == pfd.revents)
			continue;	// nothing to do: no lock (a module worker in Send may hold it)
		auto lock = lockPos(i);
		if (pfd.fd < 0 || pfd.fd != m_Pfd[i].fd)
			continue;

		if (pfd.revents & POLLIN)
		{
			auto p_tcpack = std::make_unique<STCPacket>();
			if (receive(pfd.fd, p_tcpack.get()))
			{
				p_tcpack.reset();
				if (IsStandby(m_Modules[i]))
					std::cout << m_Prefix << "Module " << ModuleLabel(m_Modules[i]) << " (standby): given back (its transcoder is back, or the link dropped)" << std::endl;
				closePos(i);
				continue;
			}
			queue.push(std::move(p_tcpack));
		}

		// as on the reflector's side: closed once nothing is left to read
		const auto peer = classify(pfd.fd, pfd.revents, true);
		if (EPeer::invalid == peer)
			setPos(i, -1);	// forgotten, not closed
		else if (EPeer::alive != peer)
		{
			const char m = m_Modules[i];
			if (IsStandby(m))
				std::cout << m_Prefix << "Module " << ModuleLabel(m) << " (standby): given back (its transcoder is back, or the link dropped)" << std::endl;
			else
				std::cerr << m_Prefix << "Connection lost on module " << ModuleLabel(m) << ", reconnecting..." << std::endl;
			closePos(i);
		}
	}
}
