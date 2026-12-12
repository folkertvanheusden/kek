#pragma once

#include "gen.h"
#include <cstring>
#if IS_POSIX
#include <ArduinoJson.h>
#endif
#include <algorithm>
#include <cstdint>
#include <string>
#include "cpu.h"
#include "device.h"
#include "memory.h"


#define ADDR_PDR_SV_START 0172200
#define ADDR_PDR_SV_END   0172240
#define ADDR_PAR_SV_START 0172240
#define ADDR_PAR_SV_END   0172300

#define ADDR_PDR_K_START 0172300
#define ADDR_PDR_K_END   0172340
#define ADDR_PAR_K_START 0172340
#define ADDR_PAR_K_END   0172400

#define ADDR_PDR_U_START 0177600
#define ADDR_PDR_U_END   0177640
#define ADDR_PAR_U_START 0177640
#define ADDR_PAR_U_END   0177700


typedef enum { T_PROCEED, T_ABORT_4, T_TRAP_250 } trap_action_t;

typedef int ppi_t;

typedef struct {
	uint16_t virtual_address;
	uint8_t  apf;  // active page field
	uint32_t physical_instruction;
	bool     physical_instruction_is_psw;
	uint32_t physical_data;
	bool     physical_data_is_psw;
} memory_addresses_t;

typedef struct {
	uint32_t par_preshifted;
	uint16_t pdr;
} page_t;

class mmu final : public device
{
private:
	// 8 pages, D/I, 3 modes and 1 invalid mode
	page_t   pages[64];

	uint16_t MMR0    { 0 };
	uint16_t MMR1    { 0 };
	bool     MMR1nr  { false };  // false = lower, true = upper
	uint16_t MMR2    { 0 };
	uint16_t MMR3    { 0 };
	uint16_t CPUERR  { 0 };
	uint16_t PIR     { 0 };
	uint16_t CSR     { 0 };
	uint32_t io_base { 0 };
	uint32_t ram_limit { 0 };  // min(io_base, memory size): below it a physical address is plain RAM

	// per run mode. Cleared by everything that changes the translation.
	page_maps_t page_maps[4] { };

	memory  *m      { nullptr };
	cpu     *c      { nullptr };

#if IS_POSIX
	JsonDocument add_par_pdr(const int run_mode, const d_i_space_t d) const;
	void set_par_pdr(const JsonVariantConst j_in, const int run_mode, const d_i_space_t d);
#endif

	void update_io_base() {
		io_base   = is_enabled() ? (getMMR3() & 16 ? 017760000 : 0760000) : 0160000;
		ram_limit = m ? std::min(io_base, m->get_memory_size()) : 0;
		memset(page_maps, 0x00, sizeof page_maps);
	}

	void verify_page_access(const ppi_t page_index, const bool is_write);
	void verify_page_length(const uint16_t virt_addr, const ppi_t page_index);

public:
	mmu();
	virtual ~mmu();

	void     begin(memory *const m, cpu *const c);

#if IS_POSIX
	JsonDocument serialize() const;
	static mmu *deserialize(const JsonVariantConst j, memory *const m, cpu *const c);
#endif

	void     mmudebug(const uint16_t a);

	void     reset(const bool hard) override;

	void     dump_par_pdr(console *const cnsl, const int run_mode, const d_i_space_t d, const std::string & name, const int state, const std::optional<int> & selection) const;
	void     show_state(console *const cnsl) const override;

	const page_maps_t *get_page_maps() const { return page_maps; }
	void     fill_page_map(const int run_mode, const uint16_t a, const d_i_space_t space, const bool is_write);
	void     clear_page_map(const int run_mode, const int page) {
		if (is_enabled()) {
			// both: without separate D-space, the d_space entry is made from the I-space page
			for(int i : { page, page + 8 })
				page_maps[run_mode].read[i].size = page_maps[run_mode].write[i].size = 0;
		}
		else {  // every mode uses the kernel I-space pages
			memset(page_maps, 0x00, sizeof page_maps);
		}
	}


	bool     is_enabled() const { return MMR0 & 1; }
	bool     is_locked()  const { return MMR0 & 0160000; }

	ppi_t    calc_par_pdr_index(const int run_mode, const d_i_space_t d, const int apf) const { return apf + ((d == d_space) << 3) + (run_mode << 4); }
	std::tuple<int, bool, int> explode_page_index(const ppi_t page) { return { page >> 4, (page >> 3) & 1, page & 7 }; }
	void     set_page_accessed  (const ppi_t page_index) { pages[page_index].pdr |= 1 << 7; }
	void     set_page_written_to(const ppi_t page_index) { pages[page_index].pdr |= (1 << 6) | (1 << 7); }  // implicit set_page_accessed
	int      get_access_control (const ppi_t page_index) { return pages[page_index].pdr & 7; }
	int      get_pdr_len        (const ppi_t page_index) { return (pages[page_index].pdr >> 8) & 127; }
	int      get_pdr_direction  (const ppi_t page_index) { return pages[page_index].pdr & 8; }
	uint32_t get_physical_memory_offset(const ppi_t page_index) const { return pages[page_index].par_preshifted; }
	// MMR3 has a "use data space" bit per mode: kernel 4, supervisor 2, user 1
	bool     get_use_data_space(const int run_mode) const { return MMR3 & ((0x1024 >> (run_mode * 4)) & 7); }
	uint32_t get_io_base() const { return io_base; }
	uint32_t get_ram_limit() const { return ram_limit; }

	memory_addresses_t            calculate_physical_address(const int run_mode, const uint16_t a) const;
	std::pair<trap_action_t, int> get_trap_action(const int page_index, const bool is_write);
	// Translation with the MMU on (or a write in maintenance mode); may trap.
	std::pair<uint32_t, int>      calculate_physical_address_mapped(const int run_mode, const uint16_t a, const bool is_write, const d_i_space_t space);

	// Virtual -> physical for every memory access. Inline on purpose: with relocation off
	// (MMR0 bit 0 clear, not a maintenance-mode write) the result is the 16-bit address itself
	// plus the kernel I-space page index a >> 13, and that must cost no more than a test of MMR0.
	// Out of line it was a call per access, ~10 % of the run time with the MMU off on a
	// Cortex-A7. The mapped case stays out of line to keep the inlined code small.
	std::pair<uint32_t, int>      calculate_physical_address(const int run_mode, const uint16_t a, const bool is_write, const d_i_space_t space) {
		if (is_enabled() || (is_write && (MMR0 & (1 << 8 /* maintenance check */)))) [[unlikely]]
			return calculate_physical_address_mapped(run_mode, a, is_write, space);
		return { a, a >> 13 };
	}

	inline uint16_t getMMR0()  const { return  MMR0; }
	inline uint16_t getMMR1()  const { return  MMR1; }
	inline uint16_t getMMR2()  const { return  MMR2; }
	inline uint16_t getMMR3()  const { return  MMR3; }

	void     setMMR0_as_is(uint16_t value);
	void     setMMR0(const uint16_t value);
	void     setMMR1(const uint16_t value);
	void     setMMR2(const uint16_t value);
	void     setMMR3(const uint16_t value);

	void     MMRStartInstruction(const uint16_t pc) {  // for every instruction
		if (!(MMR0 & 0160000)) {
			MMR2   = pc;
			MMR1   = 0;
			MMR1nr = false;
		}
	}

	bool     isMMR1Locked() const { return MMR0 & 0160000; }
	void     clearMMR1();
	// Records an auto-increment/decrement for MMR1 (undone by an MMU abort). Inline: it runs for
	// every (Rn)+, -(Rn), @(Rn)+ and @-(Rn) operand, and as a call it took ~3 % of the run time.
	void     add_to_MMR1(const int8_t delta, const uint8_t reg) {
		assert(reg <= 7);
		assert(delta >= -2 && delta <= 2);
		assert((getMMR0() & 0160000) == 0);  // MMR1 should not be locked

		if (MMR1nr) {
			MMR1  |= (delta & 31) << 11;
			MMR1  |= reg << 8;
		}
		else {
			MMR1  |= (delta & 31) << 3;
			MMR1  |= reg;
			MMR1nr = true;
		}
	}

	void     trap_if_odd(const int page_index);

	uint16_t getCPUERR() const { return CPUERR; }
	void     clrCPUERR() { CPUERR = 0; }
	void     setCPUERRBit(const int bit);

	uint16_t getPIR() const { return PIR; };
	void     setPIR(const uint16_t v) { PIR = v; }

	uint16_t read_par(const uint32_t a, const int run_mode);
	uint16_t read_pdr(const uint32_t a, const int run_mode);

	void     write_pdr(const uint32_t a, const int run_mode, const uint16_t value, const word_mode_t word_mode);
	void     write_par(const uint32_t a, const int run_mode, const uint16_t value, const word_mode_t word_mode);

	uint8_t  read_byte(const uint16_t addr) override;
	uint16_t read_word(const uint16_t addr) override;

	void     write_byte(const uint16_t addr, const uint8_t v) override;
	void     write_word(const uint16_t addr, uint16_t v)      override;
};
