// (C) 2018-2026 by Folkert van Heusden
// Released under MIT license

#include "gen.h"
#if IS_POSIX
#include <ArduinoJson.h>
#endif
#include <thread>

#include "bus.h"
#include "console.h"
#include "device.h"
#include "my_lock.h"


class kw11_l: public device
{
private:
	bus         *const b          { nullptr };
	console           *cnsl       { nullptr };

	my_lock            lc_csr_lock;
#if defined(TEENSY4_1)
	TimerHandle_t      timer      {         };
#elif !defined(FREERTOS) && !defined(ESP32)
	std::thread       *th         { nullptr };
#endif
#if defined(BUILD_FOR_PICO2W)
	repeating_timer    timer      {         };
#endif
	aint               int_frequency { 50   };
	uint16_t           lf_csr     { 0       };
	bool               wall_clock { true    };

	uint64_t           total_ticks   { 0       };
	uint64_t           enabled_ticks { 0       };
	uint64_t           int_triggered { 0       };
	uint64_t           prev_instructions_executed { 0 };
	uint64_t           max_instructions_count { 0 };
	uint64_t           last_instructions_count { 0 };
	uint64_t           ticks_dropped { 0       };

	// ticks not yet taken by the CPU. the interrupt queue holds one 0100 at most, so when the CPU stalls
	// (e.g. disk I/O over NBD) longer than one tick, the others are counted here and handed over one by
	// one after it, instead of being lost and making the OS clock run slow
	aint               pending_ticks { 0       };

	abool              stop_flag  { false   };

	uint8_t  get_lf_crs();
	void     set_lf_crs_b7();

	void     do_interrupt();

public:
	kw11_l(bus *const b);
	virtual ~kw11_l();

	void     reset(const bool hard) override;

	void     show_state(console *const cnsl) const override;

	int      get_interrupt_frequency();
	void     set_interrupt_frequency(const int Hz);

#if IS_POSIX
	JsonDocument serialize();
	static kw11_l *deserialize(const JsonVariantConst j, bus *const b, console *const cnsl);
#endif

	void     begin(console *const cnsl);
	void     tick();
	// called by the CPU when it takes the clock interrupt; true when more ticks are owed
	bool     tick_taken();
#if !defined(TEENSY4_1)
	void     operator()();
#endif

	uint8_t  read_byte(const uint16_t a) override;
	uint16_t read_word(const uint16_t a) override;

	void     write_byte(const uint16_t addr, const uint8_t  v) override;
	void     write_word(const uint16_t addr, const uint16_t v) override;
};
