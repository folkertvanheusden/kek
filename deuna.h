// DEUNA/DELUA Unibus Ethernet, behaving as a DELUA.
// Released under MIT license

#pragma once

#include "gen.h"
#include <cstdint>
#include <deque>
#include <thread>
#include <vector>

#include "bus.h"
#include "device.h"
#include "eth_transport.h"
#include "my_lock.h"

#define DEUNA_BASE     0174510
#define DEUNA_END     (DEUNA_BASE + 8)
#define DEUNA_VECTOR   0120
#define DEUNA_IRQ_LEVEL 5

class deuna : public device
{
private:
	bus           *const b             { nullptr };
	eth_transport *const eth_dev       { nullptr };
	abool         *const activity_flag { nullptr };

	uint16_t pcsr[4]        {   };
	uint16_t mode           { 0 };
	uint32_t pcbb           { 0 };
	uint32_t tdrb           { 0 };  // transmit ring
	uint32_t rdrb           { 0 };  // receive ring
	uint16_t telen          { 0 };
	uint16_t trlen          { 0 };
	uint16_t relen          { 0 };
	uint16_t rrlen          { 0 };
	uint16_t txnext         { 0 };
	uint16_t rxnext         { 0 };
	uint8_t  default_mac[6] {   };
	uint8_t  mac[6]         {   };
	uint8_t  multicast[10][6] { };
	int      n_multicast    { 0 };

	std::deque<std::vector<uint8_t> > received;

	uint32_t n_rx       { 0 };
	uint32_t n_tx       { 0 };
	uint32_t n_rx_drop  { 0 };
	uint32_t n_rx_bytes { 0 };
	uint32_t n_tx_bytes { 0 };

	abool    stop_flag  { false };
#if defined(FREERTOS)
	abool    stopped    { false };
	bool     started    { false };
#else
	std::thread *th     { nullptr };
#endif
	mutable my_lock lock;

	void     dma_read (const uint32_t a, uint8_t *const to, const size_t n) const;
	void     dma_write(const uint32_t a, const uint8_t *const from, const size_t n);
	void     dma_read_words (const uint32_t a, uint16_t *const to, const int n) const;
	void     dma_write_words(const uint32_t a, const uint16_t *const from, const int n);

	void     software_reset();
	void     update_interrupt();
	void     port_command(const int command);
	bool     function();
	void     transmit();
	bool     process_receive();
	bool     accept(const uint8_t *const destination) const;
	void     queue_received(const uint8_t *const data, const size_t n);
	void     write_csr0(const uint16_t v);

public:
	deuna(bus *const b, const uint8_t mac_address[6], eth_transport *const eth_dev, abool *const activity_flag);
	virtual ~deuna();

	bool begin();

	void receiver();  // public for the thread wrapper

	void reset(const bool hard) override;

	void show_state(console *const cnsl) const override;

	uint8_t  read_byte(const uint16_t addr) override;
	uint16_t read_word(const uint16_t addr) override;

	void write_byte(const uint16_t addr, const uint8_t  v) override;
	void write_word(const uint16_t addr, const uint16_t v) override;
};
