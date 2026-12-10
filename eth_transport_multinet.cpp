// Towards the PDP-11 this behaves as a DECnet Phase IV router on the
// Ethernet. Towards the Multinet router it is an endnode with the address of
// the PDP-11. So the PDP-11 must be an endnode.
// Released under MIT license

#if !defined(_WIN32)
#include "gen.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#if defined(ESP32)
#include <arpa/inet.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <sys/socket.h>
#else
#include <netdb.h>
#include <poll.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#include "console.h"
#include "eth_transport_multinet.h"
#include "log.h"
#include "utils.h"

constexpr const uint16_t p2p_block_size    = 576;
constexpr const uint16_t lan_block_size    = 591;
constexpr const uint16_t hello_interval    = 15;  // seconds, towards the router
constexpr const uint16_t lan_hello         = 10;  // seconds, towards the PDP-11
constexpr const uint64_t guest_timeout_ms  = 60000;
constexpr const uint64_t reconnect_ms      = 10000;
constexpr const size_t   max_queued        = 16;

constexpr const uint8_t all_endnodes[] { 0xab, 0x00, 0x00, 0x04, 0x00, 0x00 };

static uint64_t now_ms()
{
	return get_us() / 1000;
}

static uint16_t get16(const uint8_t *const p)
{
	return p[0] | (p[1] << 8);
}

static void put16(std::vector<uint8_t> & v, const uint16_t value)
{
	v.push_back(value);
	v.push_back(value >> 8);
}

static void put_node_mac(std::vector<uint8_t> & v, const uint16_t node)
{
	v.insert(v.end(), { 0xaa, 0x00, 0x04, 0x00 });
	put16(v, node);
}

static std::string node_name(const uint16_t node)
{
	return format("%d.%d", node >> 10, node & 1023);
}

eth_transport_multinet::eth_transport_multinet(const std::string & host, const int port, eth_transport *const ip):
	host(host),
	port(port),
	ip(ip)
{
}

eth_transport_multinet::~eth_transport_multinet()
{
	close_link();
	delete ip;
}

bool eth_transport_multinet::begin()
{
	return ip == nullptr || ip->begin();
}

std::string eth_transport_multinet::identifier() const
{
	return format("multinet:%s:%d", host.c_str(), port) + (ip ? "+" + ip->identifier() : std::string(""));
}

void eth_transport_multinet::show_state(console *const cnsl) const
{
	{
		my_unique_lock lck(&lock);
		cnsl->put_string_lf(format("Multinet %s:%d: %s, connects: %u", host.c_str(), port,
					up ? "up" : (fd == -1 ? "not connected" : "waiting for the router"), unsigned(n_connects)));
		cnsl->put_string_lf(format("PDP-11: %s, router: %s, messages to router: %u, from router: %u",
					node_name(guest_node).c_str(), node_name(router_node).c_str(), unsigned(n_to_router), unsigned(n_from_router)));
	}

	if (ip)
		ip->show_state(cnsl);
}

// queue a routing message as an Ethernet frame for the PDP-11 (lock held)
void eth_transport_multinet::to_guest(const uint8_t *const destination, const std::vector<uint8_t> & message)
{
	if (for_guest.size() >= max_queued)
		return;

	std::vector<uint8_t> frame(destination, destination + 6);
	put_node_mac(frame, router_node);
	frame.push_back(0x60);
	frame.push_back(0x03);
	put16(frame, message.size());
	frame.insert(frame.end(), message.begin(), message.end());
	if (frame.size() < 60)
		frame.resize(60);

	for_guest.push_back(std::move(frame));
}

// (lock held) the connection itself is only closed by the receiving thread
void eth_transport_multinet::send_to_router(const std::vector<uint8_t> & message)
{
	if (fd == -1 || broken)
		return;

	std::vector<uint8_t> out;
	put16(out, message.size());
	put16(out, 0);
	out.insert(out.end(), message.begin(), message.end());

	if (send(fd, out.data(), out.size(), MSG_DONTWAIT) != ssize_t(out.size())) {
		DOLOG(log_ss::LS_ETH, "multinet: send failed: %s", strerror(errno));
		broken = true;
	}
	else {
		n_to_router++;
	}
}

void eth_transport_multinet::send_router_hello()
{
	std::vector<uint8_t> m { 0x0b, 2, 0, 0 };  // router hello, version 2.0.0
	put_node_mac(m, router_node);
	m.push_back(2);  // level 1 router
	put16(m, lan_block_size);
	m.push_back(64);  // priority
	m.push_back(0);   // area
	put16(m, lan_hello);
	m.push_back(0);   // mpd
	m.insert(m.end(), { 8, 0, 0, 0, 0, 0, 0, 0, 0 });  // empty router list

	to_guest(all_endnodes, m);
}

// a DECnet frame sent by the PDP-11
void eth_transport_multinet::from_guest_decnet(const uint8_t *const data, const size_t n)
{
	if (n < 17)
		return;

	size_t         len = get16(&data[14]);
	const uint8_t *p   = &data[16];
	if (len > n - 16 || len == 0)
		return;

	if (*p & 0x80) {  // padding
		const size_t pad = *p & 0x7f;
		if (pad >= len)
			return;
		p   += pad;
		len -= pad;
	}

	my_unique_lock lck(&lock);

	if (*p & 1) {  // control: only the hellos matter, they tell who the PDP-11 is
		const int type = (*p >> 1) & 7;
		if ((type == 5 || type == 6) && len >= 10) {
			memcpy(guest_mac, &data[6], 6);
			guest_node  = get16(p + 8);
			guest_heard = now_ms();
		}
		return;
	}

	if (!up)
		return;

	if ((*p & 7) == 6 && len >= 21) {  // long data header -> short
		std::vector<uint8_t> m { uint8_t(0x02 | (*p & 0x18)) };
		put16(m, get16(p + 7));   // destination
		put16(m, get16(p + 15));  // source
		m.push_back(p[18]);       // visit count
		m.insert(m.end(), p + 21, p + len);
		send_to_router(m);
	}
	else if ((*p & 7) == 2) {
		send_to_router(std::vector<uint8_t>(p, p + len));
	}
}

// a message of the Multinet router (lock held)
void eth_transport_multinet::from_router(const uint8_t *const data, const size_t n)
{
	const uint8_t *p   = data;
	size_t         len = n;

	if (len && (*p & 0x80)) {
		const size_t pad = *p & 0x7f;
		if (pad >= len)
			return;
		p   += pad;
		len -= pad;
	}
	if (len == 0)
		return;

	router_heard = now_ms();
	n_from_router++;

	if (*p & 1) {  // control
		if (((*p >> 1) & 7) == 0 && len >= 11) {  // initialization
			router_node  = get16(p + 1);
			router_timer = get16(p + 9);
			if (p[3] & 4) {  // verification requested: only an empty one is supported
				std::vector<uint8_t> v { 0x03 };
				put16(v, linked_node);
				v.push_back(0);
				send_to_router(v);
			}
			up             = true;
			next_hello     = now_ms() + hello_interval * 1000;
			next_rtr_hello = 0;
			DOLOG(log_ss::LS_ETH, "multinet: link to %s is up", node_name(router_node).c_str());
		}
		return;
	}

	uint16_t       destination = 0;
	uint16_t       source      = 0;
	uint8_t        visit       = 0;
	const uint8_t *payload     = nullptr;

	if ((*p & 7) == 2 && len >= 6) {
		destination = get16(p + 1);
		source      = get16(p + 3);
		visit       = p[5];
		payload     = p + 6;
	}
	else if ((*p & 7) == 6 && len >= 21) {
		destination = get16(p + 7);
		source      = get16(p + 15);
		visit       = p[18];
		payload     = p + 21;
	}

	// a returned packet may have the addresses swapped or not
	if (!up || payload == nullptr || (destination != guest_node && !((*p & 0x10) && source == guest_node)))
		return;

	std::vector<uint8_t> m { uint8_t(0x06 | (*p & 0x18)), 0, 0 };
	put_node_mac(m, destination);
	m.push_back(0);
	m.push_back(0);
	put_node_mac(m, source);
	m.insert(m.end(), { 0, visit, 0, 0 });
	m.insert(m.end(), payload, p + len);

	to_guest(guest_mac, m);
}

void eth_transport_multinet::close_link()
{
	if (fd != -1) {
		close(fd);
		fd = -1;
	}
	up          = false;
	broken      = false;
	linked_node = 0;
	rx_data.clear();
}

// only called by the receiving thread, without the lock
void eth_transport_multinet::connect_link()
{
	addrinfo hints { };
	hints.ai_family   = AF_INET;
	hints.ai_socktype = SOCK_STREAM;

	addrinfo *res = nullptr;
	if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || res == nullptr) {
		DOLOG(log_ss::LS_ETH, "multinet: cannot resolve %s", host.c_str());
		return;
	}

	int s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	if (s != -1) {
		fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);

		bool ok = connect(s, res->ai_addr, res->ai_addrlen) == 0;
		if (!ok && errno == EINPROGRESS) {
			pollfd fds[] { { s, POLLOUT, 0 } };
			int       error = 0;
			socklen_t size  = sizeof error;
			ok = poll(fds, 1, 2000) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0;
		}

		if (!ok) {
			DOLOG(log_ss::LS_ETH, "multinet: cannot connect to %s:%d", host.c_str(), port);
			close(s);
			s = -1;
		}
	}

	freeaddrinfo(res);

	if (s == -1)
		return;

	my_unique_lock lck(&lock);
	fd           = s;
	linked_node  = guest_node;
	router_heard = now_ms();
	n_connects++;

	std::vector<uint8_t> init { 0x01 };
	put16(init, linked_node);
	init.push_back(3);  // endnode
	put16(init, p2p_block_size);
	init.insert(init.end(), { 2, 0, 0 });  // version
	put16(init, hello_interval);
	init.push_back(0);
	send_to_router(init);
}

// connection setup, timers and reception. waits at most wait_ms for data
void eth_transport_multinet::service(const int wait_ms)
{
	const uint64_t now        = now_ms();
	bool           do_connect = false;
	int            s          = -1;

	{
		my_unique_lock lck(&lock);

		const bool guest_alive = guest_node != 0 && now - guest_heard < guest_timeout_ms;

		if (fd != -1) {
			const uint64_t listen_ms = 3000ull * (router_timer ? router_timer : hello_interval);
			if (broken || !guest_alive || linked_node != guest_node || now - router_heard > listen_ms)
				close_link();
		}

		if (fd == -1 && guest_alive && now >= next_connect) {
			next_connect = now + reconnect_ms;
			do_connect   = true;
		}

		if (up) {
			if (now >= next_hello) {
				next_hello = now + hello_interval * 1000;
				std::vector<uint8_t> hello { 0x05 };
				put16(hello, linked_node);
				hello.push_back(10);
				hello.insert(hello.end(), 10, 0xaa);
				send_to_router(hello);
			}

			if (now >= next_rtr_hello) {
				next_rtr_hello = now + lan_hello * 1000;
				send_router_hello();
			}
		}

		s = fd;
	}

	if (do_connect) {
		connect_link();
		return;
	}

	if (s == -1) {
		if (wait_ms)
			myusleep(wait_ms * 1000);
		return;
	}

	pollfd fds[] { { s, POLLIN, 0 } };
	if (poll(fds, 1, wait_ms) <= 0)
		return;

	uint8_t buffer[640];
	const int rc = recv(s, buffer, sizeof buffer, 0);

	my_unique_lock lck(&lock);

	if (rc == 0 || (rc < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
		DOLOG(log_ss::LS_ETH, "multinet: connection closed");
		close_link();
		return;
	}
	if (rc < 0)
		return;

	rx_data.insert(rx_data.end(), buffer, buffer + rc);

	size_t at = 0;
	while(rx_data.size() - at >= 4) {
		const size_t len = get16(&rx_data[at]);
		if (len > 1600) {  // not a Multinet peer
			broken = true;
			break;
		}
		if (rx_data.size() - at < 4 + len)
			break;
		from_router(&rx_data[at + 4], len);
		at += 4 + len;
	}
	rx_data.erase(rx_data.begin(), rx_data.begin() + at);
}

bool eth_transport_multinet::transmit(const uint8_t *const data, const size_t n_bytes)
{
	if (n_bytes < 14)
		return false;

	pkt_cnt_tx++;

	const uint16_t type = (data[12] << 8) | data[13];

	if (type == 0x6003) {
		from_guest_decnet(data, n_bytes);
		return true;
	}

	if ((type & 0xfff0) == 0x6000)  // MOP, LAT: stay on the (virtual) Ethernet
		return true;

	return ip == nullptr || ip->transmit(data, n_bytes);
}

std::pair<uint8_t *, size_t> eth_transport_multinet::get(const int timeout)
{
	const uint64_t end = now_ms() + timeout;

	do {
		{
			my_unique_lock lck(&lock);

			if (for_guest.empty() == false) {
				const auto & frame = for_guest.front();
				const size_t n     = frame.size();
				uint8_t     *copy  = new uint8_t[n];
				memcpy(copy, frame.data(), n);
				for_guest.pop_front();
				pkt_cnt_rx++;
				return { copy, n };
			}
		}

		if (ip) {
			service(0);
			auto rc = ip->get(5);
			if (rc.first) {
				pkt_cnt_rx++;
				return rc;
			}
		}
		else {
			service(5);
		}
	}
	while(now_ms() < end);

	return { nullptr, 0 };
}
#endif
