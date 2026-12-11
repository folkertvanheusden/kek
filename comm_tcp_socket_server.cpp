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
	uint8_t dont_auth[]        = { 0xff, 0xf4, 0x25 };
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

bool comm_tcp_socket_server::has_data()
{
	my_unique_lock lck(&cfd_lock);
	if (cfd == INVALID_SOCKET)
		return false;

#if defined(_WIN32)
	WSAPOLLFD fds[] { { cfd, POLLIN, 0 } };
	int rc = WSAPoll(fds, 1, 0);
#else
	pollfd    fds[] { { cfd, POLLIN, 0 } };
	int rc = poll(fds, 1, 0);
#endif
	return rc == 1;
}

// A read or write on use_fd failed: end that session, but only if it is still the current one. A new client may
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
	uint8_t c = 0;

	while(!stop_flag) {
		int use_fd = -1;
		{
			my_unique_lock lck(&cfd_lock);
			use_fd = cfd;
		}

#if defined(_WIN32)
		WSAPOLLFD fds[] { { use_fd, POLLIN, 0 } };
#else
		pollfd    fds[] { { use_fd, POLLIN, 0 } };
#endif
#if defined(_WIN32)
		int rc = WSAPoll(fds, 1, 100);
#else
		int rc = poll(fds, 1, 100);
#endif
		if (rc <= 0)
			continue;

		if (recv(use_fd, reinterpret_cast<char *>(&c), 1, 0) <= 0) {
			DOLOG(log_ss::LS_COMM, "comm_tcp_socket_server::get_byte: failed");
			drop_session(use_fd);
			continue;  // no byte was read: wait for the next session instead of returning a 0
		}
		break;
	}

	return c;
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
