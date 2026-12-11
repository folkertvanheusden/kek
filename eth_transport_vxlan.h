#include "gen.h"
#include <cstdint>
#include <string>
#if defined(BUILD_FOR_PICO2W)
#include <WiFiUdp.h>
#endif

#include "eth_transport.h"


class eth_transport_vxlan: public eth_transport
{
private:
	const std::string peer;
	const int         port { 4789 };
	const uint32_t    id   { 0    };
#if defined(BUILD_FOR_PICO2W)
	WiFiUDP           udp;
#elif defined(TEENSY4_1)
	qn::EthernetUDP   udp;
#else
	int               fd   { -1   };
#endif
	eth_transport *const ip { nullptr };  // non-DEC frames (IP, ARP), may be nullptr

	std::pair<uint8_t *, size_t> get_tunnel(const int timeout);

public:
	// With "ip" set, only DEC frames (0x60xx: DECnet, MOP, LAT) use the
	// tunnel and all others go to "ip", e.g. the board's own Wi-Fi.
	eth_transport_vxlan(const std::string & peer, const int port = 4789, const uint32_t id = 0, eth_transport *const ip = nullptr);
	virtual ~eth_transport_vxlan();

	bool begin() override;

	std::string identifier() const override;
	void show_state(console *const cnsl) const override;

	bool transmit(const uint8_t *const data, const size_t n_bytes) override;
	std::pair<uint8_t *, size_t> get(const int timeout) override;
};
