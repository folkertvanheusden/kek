#include "gen.h"
#if defined(linux)
#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "eth_transport.h"


// Puts the guest's frames straight onto a wired host interface (AF_PACKET), with the guest's own MAC
// address, and hands back what is sent to that address. This is the Linux counterpart of the ESP32's
// eth_transport_wifi: the IP side of a vxlan transport, so DECnet/MOP/LAT use the tunnel and IP and
// ARP use the normal network. No TAP device, kernel bridge or NAT is needed (a wired LAN accepts any
// source MAC; Wi-Fi does not, hence mac_nat there), but it needs root (CAP_NET_RAW, CAP_NET_ADMIN).
//
// The host itself is reached as well, without TUN/TAP/veth (the Luckfox kernel has none of them):
// - host -> guest: the host's own frames leave through the interface; the packet socket sees them as
//   PACKET_OUTGOING and those addressed to the guest are passed on.
// - guest -> host: IPv4 frames for the host's MAC are sent on the loopback interface instead, which
//   the kernel receives as incoming traffic.
// - ARP: loopback does not do ARP. Requests from the guest for the host's address are answered here,
//   and the guest's IP/MAC pairs (from its ARP frames) go into the host's neighbour table (netlink).
class eth_transport_packet: public eth_transport
{
private:
	const std::string dev_name;
	int               fd       { -1 };
	int               lo_fd    { -1 };
	int               nl_fd    { -1 };
	int               if_index { -1 };
	int               lo_index { -1 };
	uint8_t           host_mac[6] { };

	mutable std::mutex lock;  // transmit() and get() run on different threads
	// Source MACs the guest transmitted with: unicast frames are only passed on when addressed to one
	// of these (the guest changes its MAC, e.g. DECnet sets AA-00-04-00-xx-xx).
	std::set<uint64_t> guest_macs;
	std::deque<std::vector<uint8_t> > pending;      // frames made here for the guest (ARP replies)
	std::map<uint32_t, std::pair<uint64_t, uint64_t> > neighbours;  // guest IP -> MAC, when set

	bool for_guest(const uint8_t *const frame, const size_t n) const;
	bool host_ipv4(uint32_t *const ip) const;
	void handle_guest_arp(const uint8_t *const frame, const size_t n);
	void set_neighbour(const uint32_t ip, const uint8_t *const mac);

public:
	eth_transport_packet(const std::string & dev_name);
	virtual ~eth_transport_packet();

	bool begin() override;

	std::string identifier() const override;

	bool transmit(const uint8_t *const data, const size_t n_bytes) override;
	std::pair<uint8_t *, size_t> get(const int timeout) override;
};
#endif
