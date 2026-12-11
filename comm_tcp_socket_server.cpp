// (C) 2024-2026 by Folkert van Heusden
// Released under MIT license

#include "gen.h"

#if defined(ESP32) || defined(BUILD_FOR_PICO2W)
#include <Arduino.h>
#endif
#if defined(ESP32) || defined(BUILD_FOR_PICO2W)
#include <lwip/sockets.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <driver/uart.h>
#elif defined(_WIN32)
#include "win32.h"
#else
#define closesocket close
#include <poll.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#endif
#include <cstring>
#if IS_POSIX
#include <errno.h>
#include <fcntl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#endif
#if defined(__FreeBSD__)
#include <netinet/in.h>
#endif

#include "comm_tcp_socket_server.h"
#include "log.h"
#include "utils.h"

#if defined(MSG_NOSIGNAL)
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif


void comm_tcp_socket_server::setup_telnet_session()
{
	uint8_t dont_auth[]        = { 0xff, 0xfe, 0x25 };  // was ff f4 (IAC IP): clients printed the 0x25 as "%"
	uint8_t suppress_goahead[] = { 0xff, 0xfb, 0x03 };
	uint8_t dont_linemode[]    = { 0xff, 0xfe, 0x22 };
	uint8_t dont_new_env[]     = { 0xff, 0xfe, 0x27 };
	uint8_t will_echo[]        = { 0xff, 0xfb, 0x01 };
	uint8_t dont_echo[]        = { 0xff, 0xfe, 0x01 };
	uint8_t noecho[]           = { 0xff, 0xfd, 0x2d };
	// uint8_t charset[]          = { 0xff, 0xfb, 0x01 };

	send_data(dont_auth, sizeof dont_auth);
	send_data(suppress_goahead, sizeof suppress_goahead);
	send_data(dont_linemode, sizeof dont_linemode);
	send_data(dont_new_env, sizeof dont_new_env);
	send_data(will_echo, sizeof will_echo);
	send_data(dont_echo, sizeof dont_echo);
	send_data(noecho, sizeof noecho);
}

comm_tcp_socket_server::comm_tcp_socket_server(const int port, const bool setup_telnet) :
	port(port),
	setup_telnet(setup_telnet)
{
}

comm_tcp_socket_server::~comm_tcp_socket_server()
{
	stop_flag = true;

	if (th) {
		th->join();
		delete th;
	}

	if (fd != INVALID_SOCKET)
		closesocket(fd);
	if (cfd != INVALID_SOCKET)
		closesocket(cfd);

	DOLOG(log_ss::LS_COMM, "destructor for port %d finished", port);
}

bool comm_tcp_socket_server::begin()
{
	th = new std::thread(std::ref(*this));

	return true;
}

bool comm_tcp_socket_server::is_connected()
{
	my_unique_lock lck(&cfd_lock);
	return cfd != INVALID_SOCKET;
}

// Telnet (RFC 854) on the input side, when setup_telnet is set: the client's answers to our option
// negotiation (IAC WILL/WONT/DO/DONT x), sub-negotiations (IAC SB ... IAC SE) and other commands are
// protocol, not keystrokes. Passed on, they reached the PDP-11 as garbage ("}|-": 0xfd 0xfc 0x2d with
// bit 7 stripped). Enter arrives as CR NUL or CR LF; only the CR is passed on. IAC IAC is a 0xff.
void comm_tcp_socket_server::telnet_input(const uint8_t c)
{
	switch(tn_state) {
		case tn_cr:
			tn_state = tn_data;
			if (c == 0 || c == '\n')
				break;
			[[fallthrough]];
		case tn_data:
			if (c == 0xff)
				tn_state = tn_iac;
			else {
				pending.push_back(c);
				if (c == '\r')
					tn_state = tn_cr;
			}
			break;
		case tn_iac:
			if (c == 0xff) {         // escaped 0xff
				pending.push_back(c);
				tn_state = tn_data;
			}
			else if (c >= 251)       // WILL WONT DO DONT: one option byte follows
				tn_state = tn_option;
			else if (c == 250)       // SB
				tn_state = tn_sb;
			else                     // NOP, AYT, IP, ...: ignored
				tn_state = tn_data;
			break;
		case tn_option:
			tn_state = tn_data;
			break;
		case tn_sb:
			if (c == 0xff)
				tn_state = tn_sb_iac;
			break;
		case tn_sb_iac:
			tn_state = c == 240 ? tn_data : tn_sb;  // SE ends it
			break;
	}
}

// Reads what the socket has (waiting up to timeout ms) into "pending", through the telnet filter if enabled.
// Called with cfd_lock held.
void comm_tcp_socket_server::fill_pending(const int timeout)
{
	if (cfd == INVALID_SOCKET)
		return;

#if defined(_WIN32)
	WSAPOLLFD fds[] { { cfd, POLLIN, 0 } };
	int rc = WSAPoll(fds, 1, timeout);
#else
	pollfd    fds[] { { cfd, POLLIN, 0 } };
	int rc = poll(fds, 1, timeout);
#endif
	if (rc <= 0)
		return;

	uint8_t buffer[64];
	int     n = recv(cfd, reinterpret_cast<char *>(buffer), sizeof buffer, 0);
	if (n <= 0) {
		DOLOG(log_ss::LS_COMM, "comm_tcp_socket_server: read failed, session ends");
		closesocket(cfd);
		cfd = INVALID_SOCKET;
		return;
	}

	for(int i=0; i<n; i++) {
		if (setup_telnet)
			telnet_input(buffer[i]);
		else
			pending.push_back(buffer[i]);
	}
}

bool comm_tcp_socket_server::has_data()
{
	my_unique_lock lck(&cfd_lock);
	if (pending.empty())
		fill_pending(0);
	return !pending.empty();
}

// A write on use_fd failed: end that session, but only if it is still the current one. A new client may
// have taken over in the meantime (operator()()), and closing "cfd" here then dropped the new, working session.
void comm_tcp_socket_server::drop_session(const SOCKET use_fd)
{
	my_unique_lock lck(&cfd_lock);
	if (cfd == use_fd && cfd != INVALID_SOCKET) {
		closesocket(cfd);
		cfd = INVALID_SOCKET;
	}
}

uint8_t comm_tcp_socket_server::get_byte()
{
	while(!stop_flag) {
		{
			my_unique_lock lck(&cfd_lock);
			if (pending.empty())
				fill_pending(0);
			if (!pending.empty()) {
				uint8_t c = pending.front();
				pending.pop_front();
				return c;
			}
		}
		// nothing yet (or only telnet protocol): wait without holding the lock, so send_data() and a
		// takeover are not blocked
		myusleep(10000);
	}

	return 0;
}

void comm_tcp_socket_server::send_data(const uint8_t *const in, const size_t n)
{
	const uint8_t *p   = in;
	size_t         len = n;

	while(len > 0) {
		SOCKET use_fd = INVALID_SOCKET;
		{
			my_unique_lock lck(&cfd_lock);
			use_fd = cfd;
		}
		if (use_fd == INVALID_SOCKET)  // not connected
			return;

		// MSG_NOSIGNAL: a client that went away must not raise SIGPIPE, which ends kek
		int rc = send(use_fd, reinterpret_cast<const char *>(p), len, SEND_FLAGS);
		if (rc <= 0) {
			DOLOG(log_ss::LS_COMM, "comm_tcp_socket_server::send_data: failed");
			drop_session(use_fd);
			break;
		}
		p   += rc;
		len -= rc;
	}
}

void comm_tcp_socket_server::operator()()
{
	set_thread_name("kek:COMMTCPS");

	DOLOG(log_ss::LS_COMM, "TCP comm thread started for port %d", port);

	fd = socket(AF_INET, SOCK_STREAM, 0);

#if !defined(_WIN32)
	int reuse_addr = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char *>(&reuse_addr), sizeof(reuse_addr)) == -1) {
		closesocket(fd);
		fd = INVALID_SOCKET;

		DOLOG(log_ss::LS_COMM, "Cannot set reuseaddress for port %d (comm_tcp_socket_server)", port);
		return;
	}
#endif
	set_nodelay(fd);

	sockaddr_in listen_addr;
	memset(&listen_addr, 0, sizeof(listen_addr));
	listen_addr.sin_family      = AF_INET;
	listen_addr.sin_addr.s_addr = htonl(INADDR_ANY);
	listen_addr.sin_port        = htons(port);

	if (bind(fd, reinterpret_cast<struct sockaddr *>(&listen_addr), sizeof(listen_addr)) == -1) {
		DOLOG(log_ss::LS_COMM, "Cannot bind to port %d (send_datacomm_tcp_socket_server): %s", port, strerror(errno));

		closesocket(fd);
		fd = INVALID_SOCKET;
		return;
	}

	if (listen(fd, SOMAXCONN) == -1) {
		closesocket(fd);
		fd = INVALID_SOCKET;

		DOLOG(log_ss::LS_COMM, "Cannot listen on port %d (comm_tcp_socket_server)", port);
		return;
	}

#if defined(_WIN32)
	WSAPOLLFD fds[] { { fd, POLLIN, 0 } };
#else
	pollfd    fds[] { { fd, POLLIN, 0 } };
#endif

	while(!stop_flag) {
#if defined(_WIN32)
		int rc = WSAPoll(fds, 1, 100);
#else
		int rc = poll(fds, 1, 100);
#endif
		// nothing, or an error such as EINTR: the current session is not affected
		if (rc <= 0 || (fds[0].revents & POLLIN) == 0)
			continue;

		SOCKET temp = accept(fd, nullptr, nullptr);
		if (temp == INVALID_SOCKET)  // e.g. the client gave up already: keep the current session
			continue;

		set_nodelay(temp);
		DOLOG(log_ss::LS_COMM, "Connected with %s", get_endpoint_name(temp).c_str());

		// A new client takes over from the current one (which may be a dead connection that never sent a FIN).
		// Swap first and close the old one afterwards, so other threads never use a closed descriptor that
		// accept() could have handed out again.
		SOCKET old = INVALID_SOCKET;
		{
			my_unique_lock lck(&cfd_lock);
			old = cfd;
			cfd = temp;
			pending.clear();  // input and telnet state belong to the session
			tn_state = tn_data;
		}
		if (old != INVALID_SOCKET) {
			closesocket(old);
			DOLOG(log_ss::LS_COMM, "Restarting session for port %d", port);
		}

		if (setup_telnet)
			setup_telnet_session();
	}

	DOLOG(log_ss::LS_COMM, "comm_tcp_socket_server thread terminating");
}

#if IS_POSIX
JsonDocument comm_tcp_socket_server::serialize() const
{
	JsonDocument j;

	j["comm-backend-type"] = "tcp-server";
	j["port"] = port;
	j["setup-telnet"] = setup_telnet;

	return j;
}

comm_tcp_socket_server *comm_tcp_socket_server::deserialize(const JsonVariantConst j)
{
	comm_tcp_socket_server *r = new comm_tcp_socket_server(j["port"].as<int>(), j["setup-telnet"].as<bool>());
	return r;
}
#endif
