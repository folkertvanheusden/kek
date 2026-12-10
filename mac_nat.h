// A Wi-Fi station may only use its own MAC address. This lets the PDP-11
// share that of the board: frames are told apart by IP address.
// Released under MIT license

#pragma once

#include <cstddef>
#include <cstdint>


class mac_nat
{
private:
	uint8_t station_mac[6] {   };
	uint8_t guest_mac  [6] {   };
	uint8_t guest_ip   [4] {   };

public:
	enum target_t { for_host = 1, for_guest = 2, for_both = 3 };

	void set_station_mac(const uint8_t mac[6]);

	// rewrite a frame of the guest before it is put on the air
	void outbound(uint8_t *const frame, const size_t n);

	// who is a received frame for?
	target_t classify(const uint8_t *const frame, const size_t n);
	// rewrite a copy of a received frame before it is given to the guest
	void inbound(uint8_t *const frame, const size_t n) const;
};
