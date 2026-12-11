// (C) 2018-2026 by Folkert van Heusden
// Released under MIT license

#pragma once

#include "gen.h"
#if IS_POSIX
#include <ArduinoJson.h>
#endif
#include <assert.h>
#include <mutex>
#include <stdint.h>
#include <stdio.h>

#include "device.h"
#include "dc11.h"
#include "dz11.h"
#include "log.h"
#include "mmu.h"
#include "rk05.h"
#include "rl02.h"
#include "rp06.h"
#if !defined(TEENSY4_1)
#include "tm-11.h"
#endif

#define ADDR_MMR0 0177572
#define ADDR_MMR1 0177574
#define ADDR_MMR2 0177576
#define ADDR_MMR3 0172516

#define ADDR_PIR  0177772
#define ADDR_LFC  0177546  // line frequency
#define ADDR_MAINT 0177750
#define ADDR_CONSW 0177570
#define ADDR_LP11CSR 0177514  // printer

#define ADDR_PSW      0177776
#define ADDR_STACKLIM 0177774
#define ADDR_KERNEL_R 0177700
#define ADDR_USER_R   0177710
#define ADDR_KERNEL_SP 0177706
#define ADDR_PC       0177707
#define ADDR_SV_SP    0177716
#define ADDR_USER_SP  0177717

#define ADDR_CPU_ERR 0177766
#define ADDR_SYSSIZE 0177760
#define ADDR_MICROPROG_BREAK_REG 0177770
#define ADDR_CCR 0177746
#define ADDR_SYSTEM_ID 0177764

class console;
class cpu;
class deqna;
class deuna;
class kw11_l;
class memory;
#if !defined(TEENSY4_1)
class tm_11;
#endif
class tty;

typedef struct {
	bool is_psw;
} write_rc_t;

class bus: public device
{
private:
	cpu     *c       { nullptr };
#if !defined(TEENSY4_1)
	tm_11   *tm11    { nullptr };
#endif
	rk05    *rk05_   { nullptr };
	rl02    *rl02_   { nullptr };
	tty     *tty_    { nullptr };
	kw11_l  *kw11_l_ { nullptr };
	mmu     *mmu_    { nullptr };
	memory  *m       { nullptr };
	dc11    *dc11_   { nullptr };
	dz11    *dz11_   { nullptr };
	rp06    *rp06_   { nullptr };
	deqna   *deqna_  { nullptr };
	deuna   *deuna_  { nullptr };

	uint16_t microprogram_break_register { 0 };

	uint16_t console_switches { 0 };
	uint16_t console_leds     { 0 };

	// 11/70 Unibus map: 32 registers of 2 words (low 16 bits, high 6 bits)
	uint16_t unibus_map[64] { };

	uint16_t read_IO (const uint16_t a, const word_mode_t word_mode, const int run_mode, const d_i_space_t space, const int page, const int page_index);
	bool     write_IO(const uint16_t a, const word_mode_t word_mode,                                              const int page, uint16_t value);

	void     verify_pointer_bounds(const uint32_t m_offset, const int page_index);

public:
	bus();
	~bus();

#if IS_POSIX
	JsonDocument serialize() const;
	static bus *deserialize(const JsonDocument j, console *const cnsl, kek_event_t *const event);
#endif

	void reset(const bool hard) override;
	void init ();

	void show_state(console *const cnsl) const override;

	void     set_console_switches(const uint16_t new_state       ) { console_switches = new_state; }
	void     set_console_switch  (const int bit, const bool state) { console_switches &= ~(1 << bit); console_switches |= state << bit; }
	uint16_t get_console_switches() { return console_switches; }
	void     set_debug_mode      () { console_switches |= 128; }
	uint16_t get_console_leds    () { return console_leds;     }

	void set_memory_size(const int n_pages);
	uint32_t get_memory_size() const { return m->get_memory_size(); }

	void add_ram   (memory *const m      );
	void add_cpu   (cpu    *const c      );
	void add_mmu   (mmu    *const mmu_   );
#if !defined(TEENSY4_1)
	void add_tm11  (tm_11  *const tm11   );
#endif
	void add_rk05  (rk05   *const rk05_  );
	void add_rl02  (rl02   *const rl02_  );
	void add_tty   (tty    *const tty_   );
	void add_KW11_L(kw11_l *const kw11_l_);
	void add_DC11  (dc11   *const dc11_  );
	void add_DZ11  (dz11   *const dz11_  );
	// required to release devices when doing a reload
	void del_DZ11  ();
	void add_RP06  (rp06   *const rp06_  );
	void add_DEQNA (deqna  *const deqna_ );
	void add_DEUNA (deuna  *const deuna_ );

	memory *getRAM()    { return m;       }
	cpu    *getCpu()    { return c;       }
	kw11_l *getKW11_L() { return kw11_l_; }
	tty    *getTty()    { return tty_;    }
	mmu    *getMMU()    { return mmu_;    }
	rk05   *getRK05()   { return rk05_;   }
	rl02   *getRL02()   { return rl02_;   }
	dc11   *getDC11()   { return dc11_;   }
	dz11   *getDZ11()   { return dz11_;   }
#if !defined(TEENSY4_1)
	tm_11  *getTM11()   { return tm11;    }
#endif
	rp06   *getRP06()   { return rp06_;   }
	deqna  *getDEQNA()  { return deqna_;  }
	deuna  *getDEUNA()  { return deuna_;  }

	// Everything read() does not do inline: I/O page, address beyond the end of RAM, odd word
	// address. Takes the already translated address, as translating again could trap twice.
	uint16_t read_slow(const uint16_t addr_in, const word_mode_t word_mode, const int run_mode, const d_i_space_t space, const uint32_t m_offset, const int page_index);

	// Every CPU data and instruction fetch comes through here, so it is inline with only the
	// common case in it: an aligned access to RAM. Out of line, saving and restoring registers
	// on entry and exit alone took ~14 % of the run time on a Cortex-A7. Keep the inline part
	// small; anything rare belongs in read_slow(). It must behave exactly like read_slow()
	// would for the same access (same page-accessed bit, same logging).
	uint16_t read(const uint16_t addr_in, const word_mode_t word_mode, const int run_mode, const d_i_space_t space_in = i_space) {
		// D-space only matters when asked for: i_space callers skip reading MMR3
		auto space = space_in != i_space && mmu_->get_use_data_space(run_mode) ? space_in : i_space;
		const auto [ m_offset, page_index ] = mmu_->calculate_physical_address(run_mode, addr_in, false, space);

		if (m_offset < mmu_->get_io_base() && m_offset < m->get_memory_size() && (word_mode == wm_byte || (m_offset & 1) == 0)) [[likely]] {
			mmu_->set_page_accessed(page_index);
			uint16_t temp = word_mode == wm_byte ? m->read_byte(m_offset) : m->read_word(m_offset);
			DOLOG(log_ss::LS_BUS, "READ from %06o/%07o %c %c: %06o (%d)", addr_in, m_offset, space == d_space ? 'D' : 'I', word_mode == wm_byte ? 'B' : 'W', temp, run_mode);
			return temp;
		}

		return read_slow(addr_in, word_mode, run_mode, space, m_offset, page_index);
	}
	uint8_t  read_byte(const uint16_t a) override { return read(a, wm_byte, c->getPSW_runmode()); }
	uint16_t read_word(const uint16_t a, const d_i_space_t s) { return read(a, wm_word, c->getPSW_runmode(), s); }
	uint16_t read_word(const uint16_t a) override { return read_word(a, i_space); }
	std::optional<uint16_t> peek_word(const int run_mode, const uint16_t a);
	// translate an 18-bit Unibus DMA address to a physical address
	uint32_t unibus_map_address(const uint32_t a) const;
	uint8_t  read_unibus_byte(const uint32_t a) const;
	uint16_t read_unibus_word(const uint32_t a) const;
	uint16_t read_physical(const uint32_t a);
	uint16_t read_physical_byte(const uint32_t a);

	// Counterpart of read_slow() for writes.
	bool     write_slow(const uint16_t addr_in, const word_mode_t word_mode, const uint16_t value, const d_i_space_t space, const uint32_t m_offset, const int page_index);

	// Inline for the same reason as read(); returns false for RAM (no I/O side effect).
	bool     write(const uint16_t addr_in, const word_mode_t word_mode, const uint16_t value, const int run_mode, const d_i_space_t space_in = i_space) {
		auto space = space_in != i_space && mmu_->get_use_data_space(run_mode) ? space_in : i_space;
		const auto [ m_offset, page_index ] = mmu_->calculate_physical_address(run_mode, addr_in, true, space);

		if (m_offset < mmu_->get_io_base() && m_offset < m->get_memory_size() && (word_mode == wm_byte || (m_offset & 1) == 0)) [[likely]] {
			DOLOG(log_ss::LS_BUS, "WRITE to %06o/%07o %c %c: %06o", addr_in, m_offset, space == d_space ? 'D' : 'I', word_mode == wm_byte ? 'B' : 'W', value);
			mmu_->set_page_written_to(page_index);
			if (word_mode == wm_byte)
				m->write_byte(m_offset, value);
			else
				m->write_word(m_offset, value);
			return false;
		}

		return write_slow(addr_in, word_mode, value, space, m_offset, page_index);
	}
	void     write_unibus_byte(const uint32_t a, const uint8_t value);
	void     write_byte(const uint16_t a, const uint8_t value) override { write(a, wm_byte, value, c->getPSW_runmode()); }
	void     write_word(const uint16_t a, const uint16_t value, const d_i_space_t s) { write(a, wm_word, value, c->getPSW_runmode(), s); }
	void     write_word(const uint16_t a, const uint16_t value) override { write_word(a, value, i_space); }
	void     write_physical(const uint32_t a, const uint16_t value);
	void     write_unibus_word(const uint32_t a, const uint16_t value);
};
