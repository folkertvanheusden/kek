// FP11 floating point unit of the PDP-11/70

#pragma once

#include <stdint.h>


// floating point status register
constexpr const uint16_t FPS_C   = 0000001;
constexpr const uint16_t FPS_V   = 0000002;
constexpr const uint16_t FPS_Z   = 0000004;
constexpr const uint16_t FPS_N   = 0000010;
constexpr const uint16_t FPS_CC  = FPS_N | FPS_Z | FPS_V | FPS_C;
constexpr const uint16_t FPS_T   = 0000040;  // truncate instead of round
constexpr const uint16_t FPS_L   = 0000100;  // integers are 32 bit
constexpr const uint16_t FPS_D   = 0000200;  // double precision
constexpr const uint16_t FPS_IC  = 0000400;  // interrupt on integer conversion error
constexpr const uint16_t FPS_IV  = 0001000;  // ... overflow
constexpr const uint16_t FPS_IU  = 0002000;  // ... underflow
constexpr const uint16_t FPS_IUV = 0004000;  // ... undefined variable
constexpr const uint16_t FPS_ID  = 0040000;  // interrupts disabled
constexpr const uint16_t FPS_ER  = 0100000;  // error
constexpr const uint16_t FPS_RW  = FPS_ER | FPS_ID | FPS_IUV | FPS_IU | FPS_IV | FPS_IC | FPS_D | FPS_L | FPS_T | FPS_CC;

// floating exception codes
constexpr const uint16_t FEC_OP    =  2;
constexpr const uint16_t FEC_DZRO  =  4;
constexpr const uint16_t FEC_ICVT  =  6;
constexpr const uint16_t FEC_OVFLO =  8;
constexpr const uint16_t FEC_UNFLO = 10;
constexpr const uint16_t FEC_UNDFV = 12;

typedef struct {
	// sign in bit 63, 8 bit exponent (excess 128), 55 bit fraction
	uint64_t ac[6] { };
	uint16_t fps  { 0 };
	uint16_t fec  { 0 };
	uint16_t fea  { 0 };

	uint16_t instruction_address { 0     };
	bool     trap_pending        { false };  // via vector 0244
} fp11_state_t;
