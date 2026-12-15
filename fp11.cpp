// FP11 floating point unit of the PDP-11/70, released under MIT license.
//
// The behaviour (rounding, condition codes, exceptions) follows pdp11_fp.c of
// SimH, which carries this notice:
//
//   Copyright (c) 1993-2015, Robert M Supnik
//
//   Permission is hereby granted, free of charge, to any person obtaining a
//   copy of this software and associated documentation files (the "Software"),
//   to deal in the Software without restriction, including without limitation
//   the rights to use, copy, modify, merge, publish, distribute, sublicense,
//   and/or sell copies of the Software, and to permit persons to whom the
//   Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in
//   all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
//   ROBERT M SUPNIK BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
//   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
//   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
//   Except as contained in this notice, the name of Robert M Supnik shall not be
//   used in advertising or otherwise to promote the sale, use or other dealings
//   in this Software without prior written authorization from Robert M Supnik.

#include "bus.h"
#include "cpu.h"
#include "fp11.h"


namespace {

constexpr const uint64_t SIGN     = 1ull << 63;
constexpr const int      EXP_POS  = 55;
constexpr const uint64_t HIDDEN   = 1ull << EXP_POS;
constexpr const uint64_t FRACTION = HIDDEN - 1;
constexpr const uint64_t SINGLE   = 0xffffffff00000000ull;  // the part used in single precision
constexpr const int      BIAS     = 128;
constexpr const int      GUARD    = 3;
constexpr const uint64_t NORMAL   = HIDDEN << GUARD;  // hidden bit of a guarded fraction
constexpr const uint64_t CARRY    = NORMAL << 1;

inline int      exponent(const uint64_t v) { return (v >> EXP_POS) & 0377; }
inline uint64_t fraction(const uint64_t v) { return (v & FRACTION) | HIDDEN; }

// returns true when the exception does not interrupt
bool no_trap(fp11_state_t & f, const uint16_t code)
{
	if ((code == FEC_ICVT  && !(f.fps & FPS_IC)) ||
	    (code == FEC_OVFLO && !(f.fps & FPS_IV)) ||
	    (code == FEC_UNFLO && !(f.fps & FPS_IU)) ||
	    (code == FEC_UNDFV && !(f.fps & FPS_IUV)))
		return true;

	f.fps |= FPS_ER;
	f.fec  = code;
	f.fea  = f.instruction_address;
	if (!(f.fps & FPS_ID))
		f.trap_pending = true;

	return false;
}

void set_cc(fp11_state_t & f, const uint64_t result, const uint16_t v)
{
	f.fps = (f.fps & ~FPS_CC) | v;
	if (result & SIGN)
		f.fps |= FPS_N;
	if (exponent(result) == 0)
		f.fps |= FPS_Z;
}

// round a double precision number to single precision
uint16_t round_to_single(fp11_state_t & f, uint64_t & v)
{
	uint64_t out = v + (1ull << 31);
	if ((out ^ v) & SIGN) {
		out ^= SIGN;
		v = no_trap(f, FEC_OVFLO) ? 0 : out;
		return FPS_V;
	}

	v = out;
	return 0;
}

// 'frac' has guard bits; the sign is taken from 'dst'
uint16_t round_and_pack(fp11_state_t & f, uint64_t & dst, int exp, uint64_t frac, const bool round)
{
	if (round && !(f.fps & FPS_T)) {
		frac += f.fps & FPS_D ? 1ull << (GUARD - 1) : 1ull << (32 + GUARD - 1);
		if (frac & CARRY) {
			frac >>= 1;
			exp++;
		}
	}
	frac >>= GUARD;

	dst = (dst & SIGN) | (uint64_t(exp & 0377) << EXP_POS) | (frac & FRACTION);

	if (exp > 0377) {
		if (no_trap(f, FEC_OVFLO))
			dst = 0;
		return FPS_V;
	}

	if (exp <= 0 && no_trap(f, FEC_UNFLO))
		dst = 0;

	return 0;
}

// shift left until the hidden bit is in place, 'frac' must not be 0
void normalize(uint64_t & frac, int & exp)
{
	int shift = __builtin_clzll(frac) - __builtin_clzll(NORMAL);
	frac <<= shift;
	exp   -= shift;
}

uint16_t add(fp11_state_t & f, uint64_t & dst, uint64_t src)
{
	if ((dst & ~SIGN) < (src & ~SIGN)) {
		uint64_t temp = dst;
		dst = src;
		src = temp;
	}

	int dst_exp = exponent(dst);
	int src_exp = exponent(src);
	if (dst_exp == 0) {
		dst = src_exp ? src : 0;
		return 0;
	}
	int diff = dst_exp - src_exp;
	if (src_exp == 0 || diff >= 60)
		return 0;

	uint64_t dst_frac = fraction(dst) << GUARD;
	uint64_t src_frac = (fraction(src) << GUARD) >> diff;

	if ((dst ^ src) & SIGN) {
		dst_frac -= src_frac;
		if (dst_frac == 0) {
			dst = 0;
			return 0;
		}
		normalize(dst_frac, dst_exp);
	}
	else {
		dst_frac += src_frac;
		if (dst_frac & CARRY) {
			dst_frac >>= 1;
			dst_exp++;
		}
	}

	return round_and_pack(f, dst, dst_exp, dst_frac, true);
}

// (a * b) >> 56, without a 128 bit type
uint64_t multiply_fractions(const uint64_t a, const uint64_t b)
{
	const uint32_t al = a, ah = a >> 32, bl = b, bh = b >> 32;

	const uint64_t ll = uint64_t(al) * bl;
	const uint64_t lh = uint64_t(al) * bh;
	const uint64_t hl = uint64_t(ah) * bl;
	const uint64_t hh = uint64_t(ah) * bh;

	const uint64_t middle = (ll >> 32) + uint32_t(lh) + uint32_t(hl);
	const uint64_t high   = hh + (lh >> 32) + (hl >> 32) + (middle >> 32);

	return (high << 8) | (uint32_t(middle) >> 24);
}

// guarded and normalized product of two numbers which are not 0
uint64_t product(const uint64_t a, const uint64_t b, int & exp)
{
	exp = exponent(a) + exponent(b) - BIAS;

	uint64_t frac = multiply_fractions(fraction(a), fraction(b) << GUARD);
	if (!(frac & NORMAL)) {
		frac <<= 1;
		exp--;
	}

	return frac;
}

uint16_t multiply(fp11_state_t & f, uint64_t & dst, const uint64_t src)
{
	if (exponent(dst) == 0 || exponent(src) == 0) {
		dst = 0;
		return 0;
	}

	int      exp  = 0;
	uint64_t frac = product(dst, src, exp);
	dst ^= src;  // sign

	return round_and_pack(f, dst, exp, frac, true);
}

// MODf: splits the product in an integer and a fraction part
uint16_t modulo(fp11_state_t & f, uint64_t & integer, const uint64_t src, uint64_t & remainder)
{
	if (exponent(integer) == 0 || exponent(src) == 0) {
		integer = remainder = 0;
		return 0;
	}

	int      exp  = 0;
	uint64_t frac = product(integer, src, exp);
	integer = remainder = integer ^ src;  // sign

	if (exp <= BIAS) {  // it is all fraction
		integer = 0;
		return round_and_pack(f, remainder, exp, frac, true);
	}

	if (exp > BIAS + (f.fps & FPS_D ? 56 : 24)) {  // it is all integer
		remainder = 0;
		return round_and_pack(f, integer, exp, frac, false);
	}

	const uint64_t mask = (CARRY - 1) >> (exp - BIAS);
	uint64_t       low  = frac & mask;
	if (low == 0)
		remainder = 0;
	else {
		low <<= exp - BIAS;
		int low_exp = BIAS;
		normalize(low, low_exp);
		round_and_pack(f, remainder, low_exp, low, true);
	}

	return round_and_pack(f, integer, exp, frac & ~mask, false);
}

// the caller must check that 'src' is not 0
uint16_t divide(fp11_state_t & f, uint64_t & dst, const uint64_t src)
{
	if (exponent(dst) == 0) {
		dst = 0;
		return 0;
	}

	uint64_t       dividend = fraction(dst) << GUARD;
	const uint64_t divisor  = fraction(src) << GUARD;
	int            exp      = exponent(dst) - exponent(src) + BIAS + 1;
	dst ^= src;  // sign

	const bool     is_double = f.fps & FPS_D;
	const uint64_t one       = is_double ? 1 : 1ull << 32;
	uint64_t       quotient  = 0;
	int            i         = is_double ? 59 : 27;

	for(; i > 0 && dividend; i--) {
		quotient <<= 1;
		if (dividend >= divisor) {
			dividend -= divisor;
			quotient |= one;
		}
		dividend <<= 1;
	}
	quotient <<= i;

	if (!(quotient & NORMAL)) {
		quotient <<= 1;
		exp--;
	}

	return round_and_pack(f, dst, exp, quotient, true);
}

}  // namespace

// Effective address of a memory operand of 'length' bytes. A change of a register
// is only applied when the instruction completes, so that it can be restarted
// after a page fault.
cpu::fp_operand_t cpu::fp_address(const uint8_t spec, const int length)
{
	const int         mode     = spec >> 3;
	const int         reg      = spec & 7;
	const int         run_mode = getPSW_runmode();
	const d_i_space_t space    = reg == 7 ? i_space : d_space;

	fp_operand_t o { 0, space, -1, 0 };

	switch(mode) {
		case 2:  // (Rn)+
		case 3:  // @(Rn)+
			o.addr = get_register(reg);
			if (reg == 7)
				add_register(7, 2);
			else {
				o.reg   = reg;
				o.delta = mode == 2 ? length : 2;
			}
			break;
		case 4:  // -(Rn)
		case 5:  // @-(Rn)
		{
			const int delta = mode == 4 ? -length : -2;
			o.addr = get_register(reg) + delta;
			if (reg == 7)
				set_register(7, o.addr);
			else {
				o.reg   = reg;
				o.delta = delta;
			}
			break;
		}
		case 6:  // x(Rn)
		case 7:  // @x(Rn)
		{
			const uint16_t next_word = b->read(getPC(), wm_word, run_mode, i_space);
			add_register(7, 2);
			o.addr  = get_register(reg) + next_word;
			o.space = d_space;
			break;
		}
		default:  // (Rn)
			o.addr = get_register(reg);
			break;
	}

	if (mode == 3 || mode == 5 || mode == 7) {
		o.addr  = b->read(o.addr, wm_word, run_mode, o.space);
		o.space = d_space;
	}

	return o;
}

uint16_t cpu::fp_read_word(const fp_operand_t & o, const int offset)
{
	return b->read(uint16_t(o.addr + offset), wm_word, getPSW_runmode(), o.space);
}

// Words are written from the highest address down: after a page fault, the
// restarted instruction then finds an unchanged sign word.
void cpu::fp_write_words(const fp_operand_t & o, const uint64_t value, const int n)
{
	for(int i=n - 1; i >= 0; i--)
		b->write(uint16_t(o.addr + i * 2), wm_word, uint16_t(value >> (48 - i * 16)), getPSW_runmode(), o.space);
}

void cpu::fp_commit(const fp_operand_t & o)
{
	if (o.reg >= 0)
		add_register(o.reg, o.delta);
}

// 16 bit operand, mode 0 is a general register
uint16_t cpu::fp_load_word(const uint8_t spec)
{
	if (spec < 8)
		return get_register(spec);

	auto           o = fp_address(spec, 2);
	const uint16_t v = fp_read_word(o, 0);
	fp_commit(o);
	return v;
}

void cpu::fp_store_word(const uint8_t spec, const uint16_t v)
{
	if (spec < 8) {
		set_register(spec, v);
		return;
	}

	auto o = fp_address(spec, 2);
	b->write(o.addr, wm_word, v, getPSW_runmode(), o.space);
	fp_commit(o);
}

// Mode 0 is an accumulator, of which only 0...5 exist.
bool cpu::fp_operand(const uint8_t spec, const int length, fp_operand_t *const o)
{
	if (spec >= 8) {
		*o = fp_address(spec, length);
		return true;
	}

	*o = { 0, d_space, -1, 0 };

	if (spec >= 6) {
		no_trap(fp, FEC_OP);
		return false;
	}

	return true;
}

// returns false when the instruction must not be executed
bool cpu::fp_load(const uint8_t spec, const fp_operand_t & o, const int length, uint64_t *const v)
{
	if (spec < 8) {
		*v = length == 8 ? fp.ac[spec] : fp.ac[spec] & SINGLE;
		return true;
	}

	if (spec == 027)  // immediate: one word
		*v = uint64_t(fp_read_word(o, 0)) << 48;
	else {
		*v = 0;
		for(int i=0; i<length / 2; i++)
			*v |= uint64_t(fp_read_word(o, i * 2)) << (48 - i * 16);
	}

	if ((*v & SIGN) && exponent(*v) == 0)  // undefined variable
		return no_trap(fp, FEC_UNDFV);

	return true;
}

void cpu::fp_set_ac(const int nr, const uint64_t v)
{
	if (fp.fps & FPS_D)
		fp.ac[nr] = v;
	else
		fp.ac[nr] = (v & SINGLE) | (fp.ac[nr] & ~SINGLE);
}

void cpu::fp_store(const uint8_t spec, const fp_operand_t & o, const int length, const uint64_t v)
{
	if (spec < 8)
		fp.ac[spec] = length == 8 ? v : (v & SINGLE) | (fp.ac[spec] & ~SINGLE);
	else
		fp_write_words(o, v, spec == 027 ? 1 : length / 2);
}

void cpu::floating_point_instruction(const uint16_t instr)
{
	const int     opcode    = (instr >> 8) & 15;
	const int     ac        = (instr >> 6) & 3;
	const uint8_t spec      = instr & 63;
	const bool    is_double = fp.fps & FPS_D;
	const int     length    = is_double ? 8 : 4;
	const uint64_t current  = is_double ? fp.ac[ac] : fp.ac[ac] & SINGLE;

	fp.instruction_address = getPC() - 2;

	fp_operand_t o { 0, d_space, -1, 0 };
	uint64_t     src = 0;
	uint64_t     dst = current;

	switch(opcode) {
		case 000:
			switch(ac) {
				case 0:
					if (instr == 0170000) {  // CFCC
						setPSW_n(fp.fps & FPS_N);
						setPSW_z(fp.fps & FPS_Z);
						setPSW_v(fp.fps & FPS_V);
						setPSW_c(fp.fps & FPS_C);
					}
					else if (instr == 0170001)  // SETF
						fp.fps &= ~FPS_D;
					else if (instr == 0170002)  // SETI
						fp.fps &= ~FPS_L;
					else if (instr == 0170011)  // SETD
						fp.fps |= FPS_D;
					else if (instr == 0170012)  // SETL
						fp.fps |= FPS_L;
					else
						no_trap(fp, FEC_OP);
					break;

				case 1:  // LDFPS
					fp.fps = fp_load_word(spec) & FPS_RW;
					break;

				case 2:  // STFPS
					fp.fps &= FPS_RW;
					fp_store_word(spec, fp.fps);
					break;

				case 3:  // STST
					if (spec < 8)
						set_register(spec, fp.fec);
					else {
						o = fp_address(spec, 4);
						fp_write_words(o, (uint64_t(fp.fec) << 48) | (uint64_t(fp.fea) << 32), spec == 027 ? 1 : 2);
					}
					break;
			}
			break;

		case 001:
			if (!fp_operand(spec, length, &o))
				break;

			if (ac == 0) {  // CLRf
				fp_store(spec, o, length, 0);
				fp.fps = (fp.fps & ~FPS_CC) | FPS_Z;
			}
			else if (fp_load(spec, o, length, &src)) {
				if (ac == 1)  // TSTf
					set_cc(fp, src, 0);
				else {  // ABSf, NEGf
					if (exponent(src) == 0)
						src = 0;
					else if (ac == 2)
						src &= ~SIGN;
					else
						src ^= SIGN;
					fp_store(spec, o, length, src);
					set_cc(fp, src, 0);
				}
			}
			break;

		case 002:  // MULf
		case 003:  // MODf
		case 004:  // ADDf
		case 005:  // LDf
		case 006:  // SUBf
		case 007:  // CMPf
		case 011:  // DIVf
			if (!fp_operand(spec, length, &o) || !fp_load(spec, o, length, &src))
				break;

			if (opcode == 002) {
				const uint16_t v = multiply(fp, dst, src);
				fp_set_ac(ac, dst);
				set_cc(fp, dst, v);
			}
			else if (opcode == 003) {
				uint64_t       remainder = 0;
				const uint16_t v         = modulo(fp, dst, src, remainder);
				fp_set_ac(ac | 1, dst);
				fp_set_ac(ac, remainder);
				set_cc(fp, remainder, v);
			}
			else if (opcode == 004 || opcode == 006) {
				if (opcode == 006 && exponent(src) != 0)
					src ^= SIGN;
				const uint16_t v = add(fp, dst, src);
				fp_set_ac(ac, dst);
				set_cc(fp, dst, v);
			}
			else if (opcode == 005) {
				fp_set_ac(ac, src);
				set_cc(fp, src, 0);
			}
			else if (opcode == 007) {
				if (exponent(src) == 0)
					src = 0;
				if (exponent(dst) == 0)
					dst = 0;
				fp.fps &= ~FPS_CC;
				if (src == dst) {
					fp.fps |= FPS_Z;
					if (src == 0)
						fp_set_ac(ac, 0);
				}
				else {
					if (src & SIGN)
						fp.fps |= FPS_N;
					if (!((src ^ dst) & SIGN) && (dst >> 32) != 0 && src < dst)
						fp.fps ^= FPS_N;
				}
			}
			else if (exponent(src) == 0)
				no_trap(fp, FEC_DZRO);
			else {
				const uint16_t v = divide(fp, dst, src);
				fp_set_ac(ac, dst);
				set_cc(fp, dst, v);
			}
			break;

		case 010:  // STf
			if (fp_operand(spec, length, &o))
				fp_store(spec, o, length, current);
			break;

		case 012:  // STEXP
		{
			const uint16_t v = exponent(fp.ac[ac]) - BIAS;
			setPSW_n(v & 0x8000);
			setPSW_z(v == 0);
			setPSW_v(false);
			setPSW_c(false);
			fp.fps = (fp.fps & ~FPS_CC) | (v & 0x8000 ? FPS_N : 0) | (v == 0 ? FPS_Z : 0);
			fp_store_word(spec, v);
			break;
		}

		case 013:  // STCfi: convert to integer
		{
			const bool is_long = fp.fps & FPS_L;
			const bool sign    = fp.ac[ac] & SIGN;
			const int  exp     = exponent(fp.ac[ac]);
			const int  top     = BIAS + (is_long ? 32 : 16);
			bool       error   = false;
			uint32_t   result  = 0;

			if (exp > top)
				error = true;
			else if (exp > BIAS) {
				uint32_t v = fraction(current) >> (24 + top - exp);
				if (!is_long)
					v &= 0xffff0000;
				const uint32_t limit = !sign ? 0x80000000 : (is_long ? 0x80000001 : 0x80010000);
				if (v >= limit)
					error = true;
				else
					result = sign ? 0 - v : v;
			}

			setPSW_n(result & 0x80000000);
			setPSW_z(result == 0);
			setPSW_v(false);
			setPSW_c(error);
			if (error)
				no_trap(fp, FEC_ICVT);
			fp.fps = (fp.fps & ~FPS_CC) | (result & 0x80000000 ? FPS_N : 0) | (result == 0 ? FPS_Z : 0) | (error ? FPS_C : 0);

			if (spec < 8)
				set_register(spec, result >> 16);
			else {
				o = fp_address(spec, is_long ? 4 : 2);
				fp_write_words(o, uint64_t(result) << 32, is_long && spec != 027 ? 2 : 1);
			}
			break;
		}

		case 014:  // STCff': store in the other precision
		{
			uint64_t v = exponent(current) ? current : 0;
			uint16_t overflow = 0;
			if ((fp.fps & (FPS_D | FPS_T)) == FPS_D)
				overflow = round_to_single(fp, v);
			if (fp_operand(spec, 12 - length, &o)) {
				fp_store(spec, o, 12 - length, v);
				set_cc(fp, v, overflow);
			}
			break;
		}

		case 015:  // LDEXP
		{
			const uint16_t e = fp_load_word(spec);
			uint16_t       v = 0;
			dst = (current & ~(uint64_t(0377) << EXP_POS)) | (uint64_t((e + BIAS) & 0377) << EXP_POS);
			if (e > 0177 && e <= 0177600) {
				if (e < 0100000) {
					if (no_trap(fp, FEC_OVFLO))
						dst = 0;
					v = FPS_V;
				}
				else if (no_trap(fp, FEC_UNFLO))
					dst = 0;
			}
			fp_set_ac(ac, dst);
			set_cc(fp, dst, v);
			break;
		}

		case 016:  // LDCif: convert from integer
		{
			const bool is_long = fp.fps & FPS_L;
			uint32_t   v       = 0;

			if (spec < 8)
				v = uint32_t(get_register(spec)) << 16;
			else {
				o = fp_address(spec, is_long ? 4 : 2);
				v = uint32_t(fp_read_word(o, 0)) << 16;
				if (is_long && spec != 027)
					v |= fp_read_word(o, 2);
			}

			dst = 0;
			if (v) {
				const bool sign = v & 0x80000000;
				if (sign)
					v = 0 - v;
				const int shift = __builtin_clz(v);
				v <<= shift;
				const int exp = BIAS + (is_long ? 32 : 16) - shift;
				// the leading 1 of 'v' lands in the hidden bit, which the exponent covers
				dst = (sign ? SIGN : 0) | (uint64_t(exp) << EXP_POS) | ((uint64_t(v) << 24) & FRACTION);
				if (!(fp.fps & (FPS_D | FPS_T)))
					round_to_single(fp, dst);
			}
			fp_set_ac(ac, dst);
			set_cc(fp, dst, 0);
			break;
		}

		case 017:  // LDCff': load from the other precision
		{
			if (!fp_operand(spec, 12 - length, &o) || !fp_load(spec, o, 12 - length, &src))
				break;
			if (exponent(src) == 0)
				src = 0;
			uint16_t v = 0;
			if (!(fp.fps & (FPS_D | FPS_T)))
				v = round_to_single(fp, src);
			fp_set_ac(ac, src);
			set_cc(fp, src, v);
			break;
		}
	}

	fp_commit(o);

	if (fp.trap_pending)
		any_queued_interrupts = true;
}
