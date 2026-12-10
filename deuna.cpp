// DEUNA/DELUA Unibus Ethernet, behaving as a DELUA.
// Register and ring behaviour follows pdp11_xu.c of SimH.
// Released under MIT license

#include "gen.h"
#include <algorithm>
#include <cstring>

#include "console.h"
#include "cpu.h"
#include "deuna.h"
#include "log.h"
#include "utils.h"

// PCSR0
constexpr const uint16_t PCEI = 040000, RXI  = 020000, TXI  = 010000, DNI  = 04000;
constexpr const uint16_t INTR = 0200,   INTE = 0100,   RSET = 040;
// PCSR1
constexpr const uint16_t TYPE_DELUA = 020, STATE = 017;
constexpr const uint16_t STATE_READY = 2, STATE_RUNNING = 3, STATE_HALT = 010;
// mode register
constexpr const uint16_t MODE_PROM = 0100000, MODE_ENAL = 040000, MODE_DRDC = 020000, MODE_LOOP = 4;
// ring entry, third word
constexpr const uint16_t OWN = 0100000, ERRS = 040000, MTCH = 020000, STF = 01000, ENF = 0400;

constexpr const size_t min_frame = 60;
constexpr const size_t max_frame = 1514;
constexpr const size_t max_queued_frames = 8;

constexpr const uint8_t broadcast[] { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

#if defined(FREERTOS)
static void thread_wrapper_deuna(void *p)
{
	reinterpret_cast<deuna *>(p)->receiver();
	vTaskDelete(nullptr);
}
#endif

deuna::deuna(bus *const b, const uint8_t mac_address[6], eth_transport *const eth_dev, abool *const activity_flag):
	b(b),
	eth_dev(eth_dev),
	activity_flag(activity_flag)
{
	memcpy(default_mac, mac_address, sizeof default_mac);
	software_reset();
}

deuna::~deuna()
{
	stop_flag = true;
#if defined(FREERTOS)
	while(started && stopped == false)
		vTaskDelay(1);
#else
	if (th) {
		th->join();
		delete th;
	}
#endif
	b->getCpu()->unqueue_interrupt(DEUNA_IRQ_LEVEL, DEUNA_VECTOR);
	delete eth_dev;
}

bool deuna::begin()
{
#if defined(FREERTOS)
	started = xTaskCreate(&thread_wrapper_deuna, "deuna", 4096, this, 1, nullptr) == pdPASS;
	return started;
#else
	th = new std::thread(&deuna::receiver, this);
	return true;
#endif
}

void deuna::software_reset()
{
	pcsr[0] = DNI | INTR;
	pcsr[1] = STATE_READY | TYPE_DELUA;
	pcsr[2] = 0;
	pcsr[3] = 0;
	mode    = 0;
	pcbb    = 0;
	tdrb    = rdrb  = 0;
	telen   = trlen = relen = rrlen = 0;
	txnext  = rxnext = 0;
	n_multicast = 0;
	memcpy(mac, default_mac, sizeof mac);
	received.clear();
}

void deuna::reset(const bool)
{
	my_unique_lock lck(&lock);
	software_reset();
	update_interrupt();
}

void deuna::update_interrupt()
{
	if (pcsr[0] & 0xff00)
		pcsr[0] |= INTR;
	else
		pcsr[0] &= ~INTR;

	if ((pcsr[0] & (INTR | INTE)) == (INTR | INTE))
		b->getCpu()->queue_interrupt(DEUNA_IRQ_LEVEL, DEUNA_VECTOR);
	else
		b->getCpu()->unqueue_interrupt(DEUNA_IRQ_LEVEL, DEUNA_VECTOR);
}

// the controller uses 18 bit unibus addresses, translated by the unibus map
void deuna::dma_read(const uint32_t a, uint8_t *const to, const size_t n) const
{
	for(size_t i=0; i<n; i++)
		to[i] = b->read_unibus_byte(b->unibus_map_address((a + i) & 0777777));
}

void deuna::dma_write(const uint32_t a, const uint8_t *const from, const size_t n)
{
	for(size_t i=0; i<n; i++)
		b->write_unibus_byte(b->unibus_map_address((a + i) & 0777777), from[i]);
}

void deuna::dma_read_words(const uint32_t a, uint16_t *const to, const int n) const
{
	for(int i=0; i<n; i++) {
		uint8_t temp[2] { };
		dma_read(a + i * 2, temp, 2);
		to[i] = temp[0] | (temp[1] << 8);
	}
}

void deuna::dma_write_words(const uint32_t a, const uint16_t *const from, const int n)
{
	for(int i=0; i<n; i++) {
		const uint8_t temp[2] { uint8_t(from[i]), uint8_t(from[i] >> 8) };
		dma_write(a + i * 2, temp, 2);
	}
}

// the "get command" port command: function in the port control block
bool deuna::function()
{
	uint16_t pcb[4] { };
	dma_read_words(pcbb, pcb, 4);

	if (pcb[0] & 0177400)
		return false;

	const uint32_t udbb = pcb[1] | ((pcb[2] & 3) << 16);

	DOLOG(log_ss::LS_ETH, "deuna: function %03o", pcb[0]);

	switch(pcb[0]) {
		case 000:  // no-op
			break;

		case 002:  // read default physical address
			dma_write(pcbb + 2, default_mac, 6);
			break;

		case 004:  // read physical address
			dma_write(pcbb + 2, mac, 6);
			break;

		case 005:  // write physical address
			if (pcb[1] & 1)  // may not be a multicast address
				return false;
			dma_read(pcbb + 2, mac, 6);
			break;

		case 006:  // read multicast list
			dma_write(udbb, &multicast[0][0], std::min(int(pcb[2] >> 8), n_multicast) * 6);
			break;

		case 007: {  // write multicast list
			const int n = pcb[2] >> 8;
			if (n > 10)
				return false;
			dma_read(udbb, &multicast[0][0], n * 6);
			n_multicast = n;
			break;
		}

		case 010: {  // read ring format
			const uint16_t udb[6] { uint16_t(tdrb), uint16_t((telen << 8) | (tdrb >> 16)), trlen,
						uint16_t(rdrb), uint16_t((relen << 8) | (rdrb >> 16)), rrlen };
			dma_write_words(udbb, udb, 6);
			break;
		}

		case 011: {  // write ring format
			if ((pcsr[1] & STATE) == STATE_RUNNING)
				return false;
			uint16_t udb[6] { };
			dma_read_words(udbb, udb, 6);
			if ((udb[0] & 1) || (udb[1] & 0374) || (udb[3] & 1) || (udb[4] & 0374) || udb[5] < 2)
				return false;
			tdrb   = (uint32_t(udb[1] & 3) << 16) | udb[0];
			telen  = udb[1] >> 8;
			trlen  = udb[2];
			rdrb   = (uint32_t(udb[4] & 3) << 16) | udb[3];
			relen  = udb[4] >> 8;
			rrlen  = udb[5];
			txnext = rxnext = 0;
			break;
		}

		case 012:    // read counters
		case 013: {  // read and clear counters
			uint16_t udb[34] { };
			udb[0]  = sizeof udb;
			udb[2]  = n_rx;       udb[3]  = n_rx >> 16;
			udb[8]  = n_rx_bytes; udb[9]  = n_rx_bytes >> 16;
			udb[13] = n_rx_drop;
			udb[14] = n_tx;       udb[15] = n_tx >> 16;
			udb[24] = n_tx_bytes; udb[25] = n_tx_bytes >> 16;
			dma_write_words(udbb, udb, 34);
			if (pcb[0] == 013)
				n_rx = n_tx = n_rx_drop = n_rx_bytes = n_tx_bytes = 0;
			break;
		}

		case 014:  // read mode
			dma_write_words(pcbb + 2, &mode, 1);
			break;

		case 015:  // write mode
			mode = pcb[1];
			break;

		case 016:    // read status
		case 017: {  // read and clear status
			const uint16_t values[3] { 0, 10 /* multicast list size */, 32 };
			dma_write_words(pcbb + 2, values, 3);
			break;
		}

		case 022:  // read system id parameters
		case 023:  // write system id parameters
		case 025:  // write load server address
			break;

		default:
			DOLOG(log_ss::LS_ETH, "deuna: function %03o not implemented", pcb[0]);
			return false;
	}

	return true;
}

bool deuna::accept(const uint8_t *const destination) const
{
	if (mode & MODE_PROM)
		return true;

	if (memcmp(destination, mac, 6) == 0 || memcmp(destination, broadcast, 6) == 0)
		return true;

	if (destination[0] & 1) {
		if (mode & MODE_ENAL)
			return true;

		for(int i=0; i<n_multicast; i++) {
			if (memcmp(destination, multicast[i], 6) == 0)
				return true;
		}
	}

	return false;
}

void deuna::queue_received(const uint8_t *const data, const size_t n)
{
	if (received.size() >= max_queued_frames) {
		n_rx_drop++;
		return;
	}

	std::vector<uint8_t> frame(data, data + n);
	frame.resize(std::max(n, min_frame) + 4);  // padding & room for the CRC
	received.push_back(std::move(frame));
}

// move queued frames into the buffers of the host. returns true if one was completed
bool deuna::process_receive()
{
	bool   completed = false;
	size_t used      = 0;

	if ((pcsr[1] & STATE) != STATE_RUNNING || rrlen == 0)
		return false;

	for(int n=0; n<rrlen && received.empty() == false; n++) {
		const uint32_t ba = rdrb + uint32_t(relen) * 2 * rxnext;
		uint16_t desc[4] { };
		dma_read_words(ba, desc, 4);

		if ((desc[2] & OWN) == 0)  // no free buffer (yet)
			break;

		const auto &   frame = received.front();
		const uint32_t segb  = desc[1] | ((desc[2] & 3) << 16);
		const size_t   wlen  = std::min(frame.size() - used, size_t(desc[0]));

		desc[2] &= ~(OWN | 036000 | STF | ENF);
		if (used == 0)
			desc[2] |= STF;

		dma_write(segb, frame.data() + used, wlen);
		used += wlen;

		desc[3] = frame.size() & 07777;

		if (used == frame.size() || (mode & MODE_DRDC)) {
			desc[2] |= ENF;
			if (mode & MODE_DRDC)
				desc[3] |= 020000;  // no data chaining
			n_rx++;
			n_rx_bytes += frame.size() - 18;
			received.pop_front();
			used      = 0;
			completed = true;
			pcsr[0]  |= RXI;
		}

		// the ownership bit must be the last thing that changes
		dma_write_words(ba + 6, &desc[3], 1);
		dma_write_words(ba + 4, &desc[2], 1);

		if (++rxnext >= rrlen)
			rxnext = 0;
	}

	if (used) {  // ran out of buffers halfway a frame
		received.pop_front();
		n_rx_drop++;
	}

	return completed;
}

void deuna::transmit()
{
	if ((pcsr[1] & STATE) != STATE_RUNNING || trlen == 0)
		return;

	std::vector<uint8_t> frame;
	bool                 too_big = false;

	for(int n=0; n<trlen; n++) {
		const uint32_t ba = tdrb + uint32_t(telen) * 2 * txnext;
		uint16_t desc[4] { };
		dma_read_words(ba, desc, 4);

		if ((desc[2] & OWN) == 0)
			break;

		if (desc[2] & STF) {
			frame.clear();
			too_big = false;
		}

		size_t len = desc[0];
		if (frame.size() + len > max_frame) {
			len     = max_frame - frame.size();
			too_big = true;
		}

		const size_t offset = frame.size();
		frame.resize(offset + len);
		dma_read(desc[1] | ((desc[2] & 3) << 16), frame.data() + offset, len);

		if (desc[2] & ENF) {
			if (frame.size() < min_frame)
				frame.resize(min_frame);
			memcpy(&frame[6], mac, 6);  // the controller fills in the source address

			if (mode & MODE_LOOP)
				queue_received(frame.data(), frame.size());
			else if (eth_dev->transmit(frame.data(), frame.size()) == false)
				desc[2] |= ERRS;

			if (too_big)
				desc[2] |= ERRS;

			if (memcmp(frame.data(), mac, 6) == 0)
				desc[2] |= MTCH;

			n_tx++;
			n_tx_bytes += frame.size() - 14;
			pcsr[0]    |= TXI;
			*activity_flag = true;
		}

		desc[2] &= ~OWN;
		dma_write_words(ba + 4, &desc[2], 1);

		if (++txnext >= trlen)
			txnext = 0;
	}
}

void deuna::port_command(const int command)
{
	const uint16_t state = pcsr[1] & STATE;
	auto set_state = [this](const uint16_t s) { pcsr[1] = (pcsr[1] & ~STATE) | s; };

	DOLOG(log_ss::LS_ETH, "deuna: port command %o", command);

	switch(command) {
		case 000:  // no-op: no "done"
			return;

		case 001:  // get PCB base
			pcbb = (uint32_t(pcsr[3] & 3) << 16) | pcsr[2];
			break;

		case 002:  // get command
			if (function() == false)
				pcsr[0] |= PCEI;
			break;

		case 003:  // self test
			set_state(STATE_READY);
			break;

		case 004:  // start
			if (state != STATE_READY) {
				pcsr[0] |= PCEI;
				return;
			}
			set_state(STATE_RUNNING);
			txnext = rxnext = 0;
			break;

		case 005:  // boot
			pcsr[0] |= PCEI;
			return;

		case 010:  // polling demand
			transmit();
			process_receive();
			break;

		case 016:  // halt
			set_state(STATE_HALT);
			break;

		case 017:  // stop
			if (state != STATE_RUNNING) {
				pcsr[0] |= PCEI;
				return;
			}
			set_state(STATE_READY);
			break;
	}

	pcsr[0] |= DNI;
}

void deuna::write_csr0(const uint16_t v)
{
	pcsr[0] &= ~(v & 0xff00);  // interrupt bits: write 1 to clear

	if (v & RSET)
		software_reset();
	else if ((pcsr[0] ^ v) & INTE) {  // when INTE changes, no command is executed
		pcsr[0] ^= INTE;
		pcsr[0] |= DNI;
	}
	else {
		pcsr[0] = (pcsr[0] & ~017) | (v & 017);
		port_command(v & 017);
	}
}

void deuna::write_word(const uint16_t addr, const uint16_t v)
{
	my_unique_lock lck(&lock);

	const int reg = (addr - DEUNA_BASE) / 2;

	if (reg == 0)
		write_csr0(v);
	else if (reg == 2)
		pcsr[2] = v & 0177776;
	else if (reg == 3)
		pcsr[3] = v & 3;

	update_interrupt();
}

void deuna::write_byte(const uint16_t addr, const uint8_t v)
{
	if (addr == DEUNA_BASE + 1) {  // high byte of PCSR0: only acknowledges
		my_unique_lock lck(&lock);
		pcsr[0] &= ~(v << 8);
		update_interrupt();
		return;
	}

	if (addr == DEUNA_BASE) {
		write_word(addr, v);
		return;
	}

	uint16_t temp = read_word(addr & ~1);
	update_word(&temp, addr & 1, v);
	write_word(addr & ~1, temp);
}

uint16_t deuna::read_word(const uint16_t addr)
{
	my_unique_lock lck(&lock);
	return pcsr[(addr - DEUNA_BASE) / 2];
}

uint8_t deuna::read_byte(const uint16_t addr)
{
	const uint16_t v = read_word(addr & ~1);
	return addr & 1 ? v >> 8 : v;
}

void deuna::receiver()
{
	set_thread_name("deuna:rx");

	while(!stop_flag) {
		auto pkt = eth_dev->get(20);

		{
			my_unique_lock lck(&lock);

			if (pkt.first) {
				if ((pcsr[1] & STATE) == STATE_RUNNING && pkt.second >= 14 && pkt.second <= max_frame && accept(pkt.first)) {
					queue_received(pkt.first, pkt.second);
					*activity_flag = true;
				}
			}

			if (process_receive())
				update_interrupt();
		}

		delete [] pkt.first;
	}

#if defined(FREERTOS)
	stopped = true;
#endif
}

void deuna::show_state(console *const cnsl) const
{
	my_unique_lock lck(&lock);

	cnsl->put_string_lf(format("PCSR0..3: %06o %06o %06o %06o, mode: %06o", pcsr[0], pcsr[1], pcsr[2], pcsr[3], mode));
	cnsl->put_string_lf(format("MAC address: %02x:%02x:%02x:%02x:%02x:%02x, multicast addresses: %d",
				mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], n_multicast));
	cnsl->put_string_lf(format("Received: %u, transmitted: %u, dropped: %u", unsigned(n_rx), unsigned(n_tx), unsigned(n_rx_drop)));

	eth_dev->show_state(cnsl);
}
