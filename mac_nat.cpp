// Released under MIT license

#include <cstring>

#include "mac_nat.h"

// offsets in an Ethernet frame
constexpr const size_t arp_sha = 22, arp_spa = 28, arp_tha = 32, arp_tpa = 38, arp_size = 42;
constexpr const size_t ip_proto = 23, ip_src = 26, ip_dst = 30, ip_size = 34;

static bool is_zero(const uint8_t *const p, const size_t n)
{
	for(size_t i=0; i<n; i++) {
		if (p[i])
			return false;
	}
	return true;
}

// returns the offset of the BOOTP message or 0
static size_t dhcp_offset(const uint8_t *const f, const size_t n, const uint8_t from_port, const uint8_t to_port)
{
	if (n < ip_size || f[12] != 0x08 || f[13] != 0x00 || f[ip_proto] != 17)
		return 0;

	const size_t udp = 14 + (f[14] & 15) * 4;
	if (n < udp + 8 + 44 || f[udp] != 0 || f[udp + 1] != from_port || f[udp + 2] != 0 || f[udp + 3] != to_port)
		return 0;

	return udp + 8;
}

void mac_nat::set_station_mac(const uint8_t mac[6])
{
	memcpy(station_mac, mac, 6);
}

void mac_nat::outbound(uint8_t *const f, const size_t n)
{
	if (n < 14)
		return;

	memcpy(guest_mac, &f[6], 6);
	memcpy(&f[6], station_mac, 6);

	if (f[12] == 0x08 && f[13] == 0x06 && n >= arp_size) {
		if (is_zero(&f[arp_spa], 4) == false)
			memcpy(guest_ip, &f[arp_spa], 4);
		memcpy(&f[arp_sha], station_mac, 6);
		return;
	}

	if (f[12] == 0x08 && f[13] == 0x00 && n >= ip_size && is_zero(&f[ip_src], 4) == false)
		memcpy(guest_ip, &f[ip_src], 4);

	// ask the DHCP server to broadcast its answer: it would otherwise send
	// it to the MAC address of the PDP-11
	const size_t bootp = dhcp_offset(f, n, 68, 67);
	if (bootp) {
		f[bootp + 10] |= 0x80;
		f[bootp - 2] = f[bootp - 1] = 0;  // no UDP checksum
	}
}

mac_nat::target_t mac_nat::classify(const uint8_t *const f, const size_t n)
{
	if (n < 14 || is_zero(guest_mac, 6))
		return for_host;

	const bool group      = f[0] & 1;
	const bool have_ip    = is_zero(guest_ip, 4) == false;

	if (f[12] == 0x08 && f[13] == 0x06 && n >= arp_size) {
		if (have_ip && memcmp(&f[arp_tpa], guest_ip, 4) == 0)
			return for_guest;
		return for_host;
	}

	if (f[12] == 0x08 && f[13] == 0x00 && n >= ip_size) {
		const size_t bootp = dhcp_offset(f, n, 67, 68);
		if (bootp) {
			if (n < bootp + 34 || memcmp(&f[bootp + 28], guest_mac, 6) != 0)
				return for_host;
			if (is_zero(&f[bootp + 16], 4) == false)  // the address offered
				memcpy(guest_ip, &f[bootp + 16], 4);
			return for_guest;
		}

		if (have_ip && memcmp(&f[ip_dst], guest_ip, 4) == 0)
			return for_guest;

		return group ? for_both : for_host;
	}

	return for_host;
}

void mac_nat::inbound(uint8_t *const f, const size_t n) const
{
	if (n < 14 || (f[0] & 1))
		return;

	memcpy(&f[0], guest_mac, 6);

	if (f[12] == 0x08 && f[13] == 0x06 && n >= arp_size)
		memcpy(&f[arp_tha], guest_mac, 6);
}
