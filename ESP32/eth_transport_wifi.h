// Frames straight onto the Wi-Fi of the board, which stays in use by the
// board itself as well. See mac_nat.h.
// Released under MIT license

#pragma once

#include "gen.h"
#include <string>

#include "eth_transport.h"
#include "mac_nat.h"


class eth_transport_wifi: public eth_transport
{
public:
	eth_transport_wifi();
	virtual ~eth_transport_wifi();

	bool begin() override;

	std::string identifier() const override;

	bool transmit(const uint8_t *const data, const size_t n_bytes) override;
	std::pair<uint8_t *, size_t> get(const int timeout) override;
};
