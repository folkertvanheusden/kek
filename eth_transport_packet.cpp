#include "gen.h"
#if defined(linux)
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include "eth_transport_packet.h"
#include "log.h"
#include "utils.h"


constexpr const size_t   max_frame        = 1536;
constexpr const uint64_t neighbour_renew  = 30000;  // ms between refreshes of an unchanged entry

static uint64_t mac_key(const uint8_t *const m)
{
	uint64_t k = 0;
	for(int i=0; i<6; i++)
		k = (k << 8) | m[i];
	return k;
}

// DEC protocols (0x6000-0x600f: MOP, DECnet, LAT) go over the tunnel; the vxlan transport sends
// only the other frames here, and frames of those types are not taken from the LAN either.
static bool is_dec(const uint8_t *const frame)
{
	return frame[12] == 0x60 && (frame[13] & 0xf0) == 0x00;
}

static uint16_t ethertype(const uint8_t *const frame)
{
	return (frame[12] << 8) | frame[13];
}

static uint32_t sum16(const uint8_t *p, size_t n, uint32_t sum)
{
	for(; n > 1; p += 2, n -= 2)
		sum += (p[0] << 8) | p[1];
	if (n)
		sum += p[0] << 8;
	return sum;
}

static uint16_t fold(uint32_t sum)
{
	while(sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return ~sum & 0xffff;
}

// The host's own TCP/UDP frames are seen before the NIC fills in the checksum (TX checksum offload:
// the field holds only the pseudo-header sum), so the guest would drop them. Compute it here.
static void fix_l4_checksum(uint8_t *const frame, const size_t n)
{
	if (n < 34 || ethertype(frame) != 0x0800)
		return;
	uint8_t *ip  = frame + 14;
	size_t   ihl = (ip[0] & 0x0f) * 4;
	size_t   len = (ip[2] << 8) | ip[3];
	if ((ip[0] >> 4) != 4 || ihl < 20 || len < ihl || 14 + len > n)
		return;
	if (((ip[6] & 0x3f) | ip[7]) != 0)  // fragment: the checksum covers the whole datagram
		return;

	uint8_t  proto = ip[9];
	uint8_t *l4    = ip + ihl;
	size_t   l4len = len - ihl;
	size_t   at;
	if (proto == 6 && l4len >= 20)
		at = 16;
	else if (proto == 17 && l4len >= 8)
		at = 6;
	else
		return;
	if (proto == 17 && l4[6] == 0 && l4[7] == 0)  // UDP without checksum
		return;

	l4[at] = l4[at + 1] = 0;
	uint32_t sum = sum16(ip + 12, 8, 0) + proto + l4len;  // pseudo header
	uint16_t c   = fold(sum16(l4, l4len, sum));
	if (proto == 17 && c == 0)
		c = 0xffff;
	l4[at]     = c >> 8;
	l4[at + 1] = c;
}

eth_transport_packet::eth_transport_packet(const std::string & dev_name): dev_name(dev_name)
{
}

eth_transport_packet::~eth_transport_packet()
{
	if (fd != -1)
		close(fd);
	if (lo_fd != -1)
		close(lo_fd);
	if (nl_fd != -1)
		close(nl_fd);
}

static int interface_index(const int fd, const std::string & name, uint8_t *const mac)
{
	ifreq ifr { };
	strncpy(ifr.ifr_name, name.c_str(), IFNAMSIZ - 1);
	if (ioctl(fd, SIOCGIFINDEX, &ifr) == -1)
		return -1;
	int index = ifr.ifr_ifindex;
	if (mac && ioctl(fd, SIOCGIFHWADDR, &ifr) == 0)
		memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);
	return index;
}

// protocol 0: the socket only sends, it receives nothing
static int packet_socket(const int if_index, const uint16_t protocol)
{
	int fd = socket(AF_PACKET, SOCK_RAW, htons(protocol));
	if (fd == -1)
		return -1;

	sockaddr_ll sll { };
	sll.sll_family   = AF_PACKET;
	sll.sll_protocol = htons(protocol);
	sll.sll_ifindex  = if_index;
	if (bind(fd, reinterpret_cast<sockaddr *>(&sll), sizeof sll) == -1) {
		close(fd);
		return -1;
	}

	return fd;
}

bool eth_transport_packet::begin()
{
	int probe = socket(AF_INET, SOCK_DGRAM, 0);
	if_index  = interface_index(probe, dev_name, host_mac);
	lo_index  = interface_index(probe, "lo", nullptr);
	close(probe);
	if (if_index == -1) {
		DOLOG(log_ss::LS_ETH, "interface %s: %s", dev_name.c_str(), strerror(errno));
		return false;
	}

	fd = packet_socket(if_index, ETH_P_ALL);
	if (fd == -1) {
		DOLOG(log_ss::LS_ETH, "AF_PACKET socket on %s: %s (needs root)", dev_name.c_str(), strerror(errno));
		return false;
	}

	// the guest has its own MAC address: without promiscuous mode the NIC drops frames sent to it
	packet_mreq mr { };
	mr.mr_ifindex = if_index;
	mr.mr_type    = PACKET_MR_PROMISC;
	if (setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mr, sizeof mr) == -1)
		DOLOG(log_ss::LS_ETH, "promiscuous mode on %s: %s", dev_name.c_str(), strerror(errno));

	// host <-> guest (see the header); without these the guest still reaches the rest of the network
	if (lo_index == -1 || (lo_fd = packet_socket(lo_index, 0)) == -1)
		DOLOG(log_ss::LS_ETH, "no loopback packet socket: the host cannot reach the guest");
	nl_fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
	if (nl_fd == -1)
		DOLOG(log_ss::LS_ETH, "netlink: %s", strerror(errno));

	return true;
}

std::string eth_transport_packet::identifier() const
{
	return "packet:" + dev_name;
}

// the host's IPv4 address on the interface, network order; read each time, DHCP may change it
bool eth_transport_packet::host_ipv4(uint32_t *const ip) const
{
	int probe = socket(AF_INET, SOCK_DGRAM, 0);
	ifreq ifr { };
	strncpy(ifr.ifr_name, dev_name.c_str(), IFNAMSIZ - 1);
	bool ok = ioctl(probe, SIOCGIFADDR, &ifr) == 0;
	close(probe);
	if (ok)
		*ip = reinterpret_cast<sockaddr_in *>(&ifr.ifr_addr)->sin_addr.s_addr;
	return ok;
}

// "ip neigh replace <ip> lladdr <mac> dev <interface>", so the host sends to the guest directly
void eth_transport_packet::set_neighbour(const uint32_t ip, const uint8_t *const mac)
{
	if (nl_fd == -1)
		return;

	uint64_t now = get_ms();
	auto     it  = neighbours.find(ip);
	if (it != neighbours.end() && it->second.first == mac_key(mac) && now - it->second.second < neighbour_renew)
		return;
	neighbours[ip] = { mac_key(mac), now };

	struct {
		nlmsghdr h;
		ndmsg    n;
		char     attrs[64];
	} req { };
	req.h.nlmsg_type    = RTM_NEWNEIGH;
	req.h.nlmsg_flags   = NLM_F_REQUEST | NLM_F_CREATE | NLM_F_REPLACE;
	req.h.nlmsg_len     = NLMSG_LENGTH(sizeof(ndmsg));
	req.n.ndm_family    = AF_INET;
	req.n.ndm_ifindex   = if_index;
	req.n.ndm_state     = NUD_REACHABLE;  // ages out; the host's ARP request then reaches the guest

	auto add_attr = [&req](const uint16_t type, const void *const data, const size_t len) {
		rtattr *a = reinterpret_cast<rtattr *>(reinterpret_cast<char *>(&req) + NLMSG_ALIGN(req.h.nlmsg_len));
		a->rta_type = type;
		a->rta_len  = RTA_LENGTH(len);
		memcpy(RTA_DATA(a), data, len);
		req.h.nlmsg_len = NLMSG_ALIGN(req.h.nlmsg_len) + RTA_ALIGN(a->rta_len);
	};
	add_attr(NDA_DST,    &ip, 4);
	add_attr(NDA_LLADDR, mac, 6);

	sockaddr_nl kernel { };
	kernel.nl_family = AF_NETLINK;
	if (sendto(nl_fd, &req, req.h.nlmsg_len, 0, reinterpret_cast<sockaddr *>(&kernel), sizeof kernel) == -1)
		DOLOG(log_ss::LS_ETH, "netlink RTM_NEWNEIGH: %s", strerror(errno));
}

// ARP from the guest: note its address for the host, and answer it when it asks for the host's
void eth_transport_packet::handle_guest_arp(const uint8_t *const frame, const size_t n)
{
	if (n < 42)
		return;
	const uint8_t *arp = frame + 14;
	// Ethernet / IPv4 only
	if (arp[0] != 0 || arp[1] != 1 || arp[2] != 8 || arp[3] != 0 || arp[4] != 6 || arp[5] != 4)
		return;

	uint16_t op = (arp[6] << 8) | arp[7];
	uint32_t sender_ip, target_ip;
	memcpy(&sender_ip, arp + 14, 4);
	memcpy(&target_ip, arp + 24, 4);

	if (sender_ip != 0)
		set_neighbour(sender_ip, arp + 8);

	uint32_t my_ip = 0;
	if (op != 1 || !host_ipv4(&my_ip) || target_ip != my_ip)
		return;

	std::vector<uint8_t> reply(42);
	memcpy(&reply[0], arp + 8, 6);         // to the asking guest
	memcpy(&reply[6], host_mac, 6);
	reply[12] = 0x08;
	reply[13] = 0x06;
	memcpy(&reply[14], arp, 6);            // htype, ptype, hlen, plen
	reply[20] = 0;
	reply[21] = 2;                         // reply
	memcpy(&reply[22], host_mac, 6);       // sender: the host
	memcpy(&reply[28], &my_ip, 4);
	memcpy(&reply[32], arp + 8, 6);        // target: the guest
	memcpy(&reply[38], arp + 14, 4);
	reply.resize(60);                      // minimum frame size

	pending.push_back(std::move(reply));
}

bool eth_transport_packet::transmit(const uint8_t *const data, const size_t n_bytes)
{
	if (n_bytes < 14)
		return false;

	{
		std::lock_guard<std::mutex> lck(lock);
		// learn the guest's address; never take over the host's own
		if ((data[6] & 1) == 0 && memcmp(&data[6], host_mac, 6) != 0)
			guest_macs.insert(mac_key(&data[6]));

		if (ethertype(data) == 0x0806)
			handle_guest_arp(data, n_bytes);
	}

	// IPv4 for the host: the LAN would not bring it back, so hand it to the host's stack via loopback
	if (lo_fd != -1 && memcmp(data, host_mac, 6) == 0 && ethertype(data) == 0x0800) {
		uint8_t frame[max_frame];
		size_t  n = std::min(n_bytes, max_frame);
		memcpy(frame, data, n);
		memset(frame, 0, 6);  // loopback's own address, else the kernel takes it for another host

		sockaddr_ll sll { };
		sll.sll_family  = AF_PACKET;
		sll.sll_ifindex = lo_index;
		sll.sll_halen   = 6;
		if (sendto(lo_fd, frame, n, 0, reinterpret_cast<sockaddr *>(&sll), sizeof sll) == -1) {
			DOLOG(log_ss::LS_ETH, "loopback sendto: %s", strerror(errno));
			return false;
		}
		pkt_cnt_tx++;

		return true;
	}

	sockaddr_ll sll { };
	sll.sll_family  = AF_PACKET;
	sll.sll_ifindex = if_index;
	sll.sll_halen   = 6;
	memcpy(sll.sll_addr, data, 6);

	if (sendto(fd, data, n_bytes, 0, reinterpret_cast<sockaddr *>(&sll), sizeof sll) == -1) {
		DOLOG(log_ss::LS_ETH, "packet sendto: %s", strerror(errno));
		return false;
	}
	pkt_cnt_tx++;

	return true;
}

bool eth_transport_packet::for_guest(const uint8_t *const frame, const size_t n) const
{
	if (n < 14 || is_dec(frame))
		return false;
	if (frame[0] & 1)  // broadcast and multicast
		return true;
	std::lock_guard<std::mutex> lck(lock);
	return guest_macs.count(mac_key(frame)) != 0;
}

std::pair<uint8_t *, size_t> eth_transport_packet::get(const int timeout)
{
	const uint64_t end = get_ms() + timeout;

	for(;;) {
		{
			std::lock_guard<std::mutex> lck(lock);
			if (!pending.empty()) {
				auto    &f   = pending.front();
				uint8_t *out = new uint8_t[f.size()];
				memcpy(out, f.data(), f.size());
				size_t   n   = f.size();
				pending.pop_front();
				pkt_cnt_rx++;
				return { out, n };
			}
		}

		uint64_t now  = get_ms();
		// short polls while waiting, so an ARP reply made by transmit() goes out quickly
		int      left = now >= end ? 0 : int(std::min(end - now, uint64_t(20)));

		pollfd fds[] { { fd, POLLIN, 0 } };
		if (poll(fds, 1, left) <= 0) {
			if (get_ms() >= end)
				return { nullptr, 0 };
			continue;
		}

		uint8_t    *frame = new uint8_t[max_frame];
		sockaddr_ll from { };
		socklen_t   from_len = sizeof from;
		ssize_t     n = recvfrom(fd, frame, max_frame, 0, reinterpret_cast<sockaddr *>(&from), &from_len);

		// PACKET_OUTGOING is what this interface sends: our own copies of the guest's frames are
		// skipped, the host's own frames (source = host MAC) are for the guest when addressed to it
		bool ok = n >= 14 && (from.sll_pkttype != PACKET_OUTGOING || memcmp(frame + 6, host_mac, 6) == 0);
		if (ok && for_guest(frame, n)) {
			if (from.sll_pkttype == PACKET_OUTGOING)
				fix_l4_checksum(frame, n);
			pkt_cnt_rx++;
			return { frame, size_t(n) };
		}

		delete [] frame;
		if (get_ms() >= end)
			return { nullptr, 0 };
	}
}
#endif
