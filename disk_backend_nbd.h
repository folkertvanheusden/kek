// (C) 2018-2026 by Folkert van Heusden
// Released under MIT license

#if defined(BUILD_FOR_PICO2W)
#include <Arduino.h>
#include <WiFiClient.h>
#endif
#include <string>
#include <sys/types.h>

#include "disk_backend.h"
#include "gen.h"
#include "utils.h"

// read-ahead cache in PSRAM: over Wi-Fi every request costs a round trip, however small it is
#if defined(ESP32) && defined(BOARD_HAS_PSRAM) && !defined(NBD_CACHE)
#define NBD_CACHE
#endif

class disk_backend_nbd : public disk_backend
{
private:
	const std::string  host;
	const unsigned     port {  0 };
#if defined(BUILD_FOR_PICO2W)
	WiFiClient         handle;
#elif defined(TEENSY4_1)
	qn::EthernetClient handle;
#else
	int                fd   { -1 };
#endif

#if defined(NBD_CACHE)
	static constexpr const size_t cache_line_size = 8192;
	static constexpr const size_t cache_n_lines   = 128;  // 1 MB

	struct cache_line {
		uint64_t nr;         // offset on disk / cache_line_size
		uint32_t last_used;  // 0: not in use
	};

	uint8_t           *cache_data   { nullptr };  // nullptr: no cache
	cache_line         cache_lines[cache_n_lines] { };
	uint32_t           cache_clock  { 0 };
	uint32_t           cache_hits   { 0 };
	uint32_t           cache_misses { 0 };

	void cache_begin     ();
	void cache_clear     ();
	void cache_check_connection();
	int  cache_find      (const uint64_t nr) const;
	bool cache_read      (const uint64_t offset, const size_t n, uint8_t *const target);
	void cache_update    (const uint64_t offset, const size_t n, const uint8_t *const from);
	void cache_invalidate(const uint64_t offset, const size_t n);
#endif

	bool connect(const bool retry);
	bool read_from_server(const off_t offset, const size_t n, uint8_t *const target);

public:
	disk_backend_nbd(const std::string & host, const unsigned port);
	virtual ~disk_backend_nbd();

#if IS_POSIX
	JsonDocument serialize() override;
	static disk_backend_nbd *deserialize(const JsonVariantConst j);
#endif

	std::string get_identifier() const override { return format("NBD:%s:%d", host.c_str(), port); }
	void show_state(console *const cnsl) const override;

	bool begin(const bool snapshots) override;

	bool read(const off_t offset, const size_t n, uint8_t *const target, const size_t sector_size) override;

	bool write(const off_t offset, const size_t n, const uint8_t *const from, const size_t sector_size) override;
};
