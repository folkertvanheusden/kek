// (C) 2018-2026 by Folkert van Heusden
// Released under MIT license

#pragma once

#include "gen.h"
#include "fp11.h"
#if IS_POSIX
#include <ArduinoJson.h>
#endif
#include <array>
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <set>
#include <stdint.h>
#include <unordered_map>
#include <vector>


class breakpoint;
class bus;
class mmu;

constexpr const int      max_stacktrace_depth = 16;
constexpr const uint16_t B16_MSBSET = 0x8000;
constexpr const uint32_t B32_MSBSET = 0x80000000;
constexpr const uint32_t B32_MSWSET = 0xffff0000;
constexpr const uint64_t B64_MSWSET = 0xffffffff00000000ll;

typedef struct {
	word_mode_t    word_mode;
	d_i_space_t    space;

	bool           is_addr;
	union {
		uint16_t       addr;
		int            reg;
	};

	uint16_t       value;
} gam_rc_t;

// Accesses to a page that was already translated and checked: virtual addresses lo...lo+size-1
// are plain RAM at base + address and may be read (or written). size 0: not (yet) known.
typedef struct {
	uintptr_t base;
	uint16_t  lo;
	uint16_t  size;
} page_map_t;

// per run mode, page_map_index(): one for reads (incl. instruction fetches), one for writes
typedef struct {
	page_map_t read [16];
	page_map_t write[16];
} page_maps_t;

constexpr int page_map_index(const d_i_space_t space, const uint16_t a) { return (a >> 13) + (space == d_space ? 8 : 0); }

class cpu
{
private:
	uint16_t regs0_5[2][6]; // R0...5, selected by bit 11 in PSW, 
	uint16_t sp[3 + 1]; // stackpointers, MF../MT.. select via 12/13 from PSW, others via 14/15
	uint16_t pc                 { 0     };
	uint16_t psw                { 0     };
	// R0..R7 of the current register set and mode: get/set/add_register() go through this instead of
	// testing PSW bit 11 (register set) and bits 14-15 (which SP) on every access. update_reg_ptrs()
	// must follow every change of those PSW bits.
	uint16_t *reg_ptr[8]        {       };
	const page_maps_t *all_page_maps { nullptr };  // mmu::page_maps
	const page_maps_t *page_maps     { nullptr };  // of the current run mode, also set by update_reg_ptrs()
	void update_reg_ptrs() {
		page_maps = &all_page_maps[getPSW_runmode()];
		const int set = get_register_set();
		for(int i=0; i<6; i++)
			reg_ptr[i] = &regs0_5[set][i];
		reg_ptr[6] = &sp[getPSW_runmode()];
		reg_ptr[7] = &pc;
	}
	fp11_state_t fp;
	uint16_t stack_limit_register { 0400 };
	int      processing_trap_depth { 0  };
	std::optional<int> delayed_trap {   };  // invoked after completion of the instruction
	int      kw11l_counter      { 0     };
	bool     wait_stuck         { false };
	uint64_t trap_counter       { 0     };
	std::unordered_map<uint16_t, uint32_t> trap_counts;
	// two halves: a 64-bit increment for every instruction is slow on a 32-bit CPU
	uint32_t instructions_executed_low  { 0 };
	uint32_t instructions_executed_high { 0 };
	uint16_t last_trap_vector   { 0     };

	// vector, 8 levels
	std::array<std::set<uint16_t>, 8> queued_interrupts;
	abool        any_queued_interrupts { false };
#if defined(FREERTOS)
	SemaphoreHandle_t       qi_lock { xSemaphoreCreateBinary() };
	QueueHandle_t           qi_q    { xQueueCreate(16, 1)      };
#else
	std::mutex              qi_lock;
	std::condition_variable qi_cv;
#endif

	std::unordered_map<int, breakpoint *> breakpoints;
	int                     bp_nr       { 0 };

	bus *const b    { nullptr };
	mmu *const mmu_ { nullptr };

	kek_event_t *const event { nullptr };
	console     *cnsl        { nullptr };

	bool     check_pending_interrupts() const;  // needs the 'qi_lock'-lock
	void     execute_any_pending_interrupt();

	uint32_t shifter(uint32_t value, int shift, bool is32b);

	uint16_t add_register(const int nr, const uint16_t value);
	void     add_to_MMR1(const int reg, const int delta);

	gam_rc_t getGAM(const uint8_t mode, const uint8_t reg, const word_mode_t word_mode, const bool read_value = true);
	gam_rc_t getGAMAddress(const uint8_t mode, const int reg, const word_mode_t word_mode);
	bool     putGAM(const gam_rc_t & g, const uint16_t value); // returns false when flag registers should not be updated
	// out-of-line halves of getGAM()/putGAM() for the memory addressing modes, see cpu.cpp
	gam_rc_t getGAM_memory(const uint8_t mode, const uint8_t reg, const word_mode_t word_mode, const bool read_value);
	bool     putGAM_memory(const gam_rc_t & g, const uint16_t value);
	void     instr_mov(const uint16_t instr);  // MOV/MOVB, also called directly by step_instruction()

	// FP11, see fp11.cpp
	typedef struct {
		uint16_t    addr;
		d_i_space_t space;
		int         reg;    // register to change when the instruction completes, or -1
		int         delta;
	} fp_operand_t;

	fp_operand_t fp_address    (const uint8_t spec, const int length);
	bool         fp_operand    (const uint8_t spec, const int length, fp_operand_t *const o);
	void         fp_commit     (const fp_operand_t & o);
	uint16_t     fp_read_word  (const fp_operand_t & o, const int offset);
	void         fp_write_words(const fp_operand_t & o, const uint64_t value, const int n);
	uint16_t     fp_load_word  (const uint8_t spec);
	void         fp_store_word (const uint8_t spec, const uint16_t v);
	bool         fp_load       (const uint8_t spec, const fp_operand_t & o, const int length, uint64_t *const v);
	void         fp_store      (const uint8_t spec, const fp_operand_t & o, const int length, const uint64_t v);
	void         fp_set_ac     (const int nr, const uint64_t v);
	void         floating_point_instruction(const uint16_t instr);

	std::optional<bool> conditional_branch_instructions_evaluate(const uint16_t instr) const;
	bool double_operand_instructions(const uint16_t instr);
	bool additional_double_operand_instructions(const uint16_t instr);
	bool single_operand_instructions(const uint16_t instr);
	bool conditional_branch_instructions(const uint16_t instr);
	bool condition_code_operations(const uint16_t instr);
	bool misc_operations(const uint16_t instr);

	struct operand_parameters {
		std::string operand;
		int         length;
		int         instruction_part;
		uint16_t    work_value;
		bool        valid;
		std::optional<std::string> error;
	};

	operand_parameters addressing_to_string(const uint8_t mode_register, const uint16_t pc, const word_mode_t word_mode) const;
	uint16_t peek_dst(const int mode, const int reg, const uint16_t pc, const word_mode_t word_mode) const;

public:
	explicit cpu(bus *const b, kek_event_t *const event);
	~cpu();

	void set_console(console *const cnsl) { this->cnsl = cnsl; }

#if IS_POSIX
	JsonDocument serialize();
	static cpu *deserialize(const JsonVariantConst j, bus *const b, kek_event_t *const event);
#endif

	std::optional<std::pair<breakpoint &, const std::string> > check_breakpoint();
	int                         set_breakpoint(breakpoint *const bp);
	bool                        remove_breakpoint(const int bp_id);
	std::unordered_map<int, breakpoint *> list_breakpoints();

	void disassemble(void) const;
	std::unordered_map<std::string, std::vector<std::string> > disassemble(const uint16_t addr) const;

	bus *getBus() { return b; }

	void     reset();
	bool     step ();
	// Same effect as "while(*stop_event == EVENT_NONE) step();", but the loop and the try are
	// hoisted out of the per-instruction path: see cpu.cpp.
	void     run_until(kek_event_t *const stop_event);
	// The two halves of step(), shared by step() and run_until().
	void     step_interrupts ();  // count the instruction, take a pending interrupt or trap
	uint16_t read_mem_slow (const uint16_t a, const word_mode_t word_mode, const d_i_space_t space);
	bool     write_mem_slow(const uint16_t a, const word_mode_t word_mode, const uint16_t value, const d_i_space_t space);
	uint16_t read_mem (const uint16_t a, const word_mode_t word_mode, const d_i_space_t space);  // in the current run mode
	bool     write_mem(const uint16_t a, const word_mode_t word_mode, const uint16_t value, const d_i_space_t space);  // as bus::write()
	uint16_t fetch_word();        // read the word at the PC
	bool     step_instruction();  // fetch, decode, execute; throws an int on a trap

	uint64_t get_instructions_executed_count() const { return (uint64_t(instructions_executed_high) << 32) | instructions_executed_low; }
	uint32_t calc_instruction_duration(const uint16_t pc) const;  // nanoseconds
	uint64_t get_trap_counter() const { return trap_counter; }
	auto     get_trap_counts() const { return trap_counts; }

	void     push_stack(const uint16_t v);
	uint16_t pop_stack();

	void     reset_last_trap_vector() { last_trap_vector = 0; }
	uint16_t get_last_trap_vector() const { return last_trap_vector; }

	void init_interrupt_queue();
	void queue_interrupt(const uint8_t level, const uint16_t vector);
	void pir_changed() { any_queued_interrupts = true; }  // look at the PIR again
	void unqueue_interrupt(const uint8_t level, const uint16_t vector);
	std::array<std::set<uint16_t>, 8> get_queued_interrupts() const { return queued_interrupts; }
	bool check_if_interrupts_pending() const { return any_queued_interrupts; }

	void trap(uint16_t vector, const int new_ipl = -1);

	bool getPSW_c() const;
	bool getPSW_v() const;
	bool getPSW_z() const;
	bool getPSW_n() const;
	int  getPSW_spl() const;
	bool getBitPSW(const int bit) const;
	int  getPSW_runmode() const { return psw >> 14; };
	int  getPSW_prev_runmode() const { return (psw >> 12) & 3; };
	bool get_register_set() const { return psw & 04000; }

	void setPSW_c(const bool v);
	void setPSW_v(const bool v);
	void setPSW_z(const bool v);
	void setPSW_n(const bool v);
	void setPSW_spl(const int v);
	void setBitPSW(const int bit, const bool v);
	void setPSW_flags_nzv(const uint16_t value, const word_mode_t word_mode);

	uint16_t getPSW() const { return psw; }
	void     setPSW(const uint16_t v, const bool limited);

	uint16_t get_stack_limit_register() { return stack_limit_register; }
	void     set_stack_limit_register(const uint16_t v) { stack_limit_register = v; }

	uint16_t get_stackpointer(const int which) const { assert(which >= 0 && which < 4); return sp[which]; }
	uint16_t getPC() const { return pc; }
	fp11_state_t & get_fp11_state() { return fp; }
	void set_stackpointer(const int which, const uint16_t value) { assert(which >= 0 && which < 4); sp[which] = value; }
	void setPC(const uint16_t value) { pc = value; }

	void set_register(const int nr, const uint16_t value);
	void set_registerLowByte(const int nr, const word_mode_t word_mode, const uint16_t value);
	// used by 'main' for json-validation
	void lowlevel_register_set(const uint8_t set, const uint8_t reg, const uint16_t value);
	void lowlevel_register_sp_set(const uint8_t set, const uint16_t value);
	uint16_t lowlevel_register_get(const uint8_t set, const uint8_t reg) const;
	void lowlevel_psw_set(const uint16_t value) { psw = value; update_reg_ptrs(); }
	uint16_t lowlevel_register_sp_get(const uint8_t nr) const { return sp[nr]; }

	uint16_t  get_register        (const int nr) const;
	uint16_t *get_register_pointer(const int nr);

	bool put_result(const gam_rc_t & g, const uint16_t value);
};
