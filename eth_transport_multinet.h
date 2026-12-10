// Network transport without a tunnel box: DECnet goes over a Multinet (TCP)
// link to a router, all other frames go to the "ip" transport.
// Released under MIT license

#pragma once

#include "gen.h"
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "eth_transport.h"
#include "my_lock.h"


class eth_transport_multinet: public eth_transport
{
private:
	const std::string    host;
	const int            port { 0       };
	eth_transport *const ip   { nullptr };  // may be nullptr: DECnet only

	mutable my_lock lock;
	std::deque<std::vector<uint8_t> > for_guest;

	int      fd              { -1    };
	bool     up              { false };  // routing init received
	bool     broken          { false };  // close the connection
	std::vector<uint8_t> rx_data;

	uint8_t  guest_mac[6]    {   };
	uint16_t guest_node      { 0 };
	uint16_t linked_node     { 0 };  // address the connection was set up with
	uint16_t router_node     { 0 };
	uint16_t router_timer    { 0 };

	uint64_t guest_heard     { 0 };
	uint64_t router_heard    { 0 };
	uint64_t next_connect    { 0 };
	uint64_t next_hello      { 0 };
	uint64_t next_rtr_hello  { 0 };

	uint32_t n_connects      { 0 };
	uint32_t n_to_router     { 0 };
	uint32_t n_from_router   { 0 };

	void from_guest_decnet(const uint8_t *const data, const size_t n);
	void from_router      (const uint8_t *const data, const size_t n);
	void to_guest         (const uint8_t *const destination, const std::vector<uint8_t> & message);
	void send_to_router   (const std::vector<uint8_t> & message);
	void send_router_hello();
	void connect_link     ();
	void close_link       ();
	void service          (const int wait_ms);

public:
	eth_transport_multinet(const std::string & host, const int port, eth_transport *const ip);
	virtual ~eth_transport_multinet();

	bool begin() override;

	std::string identifier() const override;
	void show_state(console *const cnsl) const override;

	bool transmit(const uint8_t *const data, const size_t n_bytes) override;
	std::pair<uint8_t *, size_t> get(const int timeout) override;
};
