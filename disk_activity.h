// Which drive was read or written, for boards with a single status LED.
// Released under MIT license

#pragma once

#include <cstdint>

enum disk_kind_t { DISK_RK05 = 0, DISK_RL02 = 1, DISK_RP06 = 2 };

#if defined(DISK_LED_PIN)
#include <atomic>

// one bit per drive: kind * 8 + unit
inline std::atomic<uint32_t> disk_activity_read  { 0 };
inline std::atomic<uint32_t> disk_activity_write { 0 };

inline void note_disk_activity(const disk_kind_t kind, const int unit, const bool is_write)
{
	(is_write ? disk_activity_write : disk_activity_read).fetch_or(1u << (kind * 8 + (unit & 7)), std::memory_order_relaxed);
}
#else
inline void note_disk_activity(const disk_kind_t, const int, const bool)
{
}
#endif
