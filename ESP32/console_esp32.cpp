// (C) 2018-2026 by Folkert van Heusden
// Released under MIT license

#if defined(NEOPIXELS_PIN)
#include <Adafruit_NeoPixel.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "blinkenlights.h"
#include "bus.h"
#include "console_esp32.h"
#include "cpu.h"
#include "disk_activity.h"
#if defined(BUILD_FOR_PICO2W)
#include "pico2w.h"
#elif defined(TEENSY4_1)
#include "teensy4_1.h"
#else
#include "esp32.h"
#endif
#include "ddp.h"
#include "error.h"
#include "utils.h"


console_esp32::console_esp32(kek_event_t *const stop_event, comm *const io_port, const int t_width, const int t_height) :
	console_comm(stop_event, io_port, t_width, t_height)
{
#if defined(WAVESHARE_S3_ETH)
	rgb_led.begin();
	rgb_led.setBrightness(50);
#endif
}

console_esp32::~console_esp32()
{
	stop_thread();
}

int console_esp32::wait_for_char_ll(const int timeout)
{
	for(int i=0; i<timeout / 10; i++) {
		if (io_port->has_data())
			return io_port->get_byte();

		vTaskDelay(10 / portTICK_PERIOD_MS);
	}

	return -1;
}

void console_esp32::put_char_ll(const char c)
{
	io_port->send_data(reinterpret_cast<const uint8_t *>(&c), 1);
}

void console_esp32::put_string_lf(const std::string & what)
{
	put_string(what);
	put_string("\r\n");
}

void console_esp32::resize_terminal()
{
}

void console_esp32::refresh_virtual_terminal()
{
}

#if defined(NEOPIXELS_PIN)
void test_leds(Adafruit_NeoPixel *const pixels, const int n_leds, const uint8_t brightness)
{
	// initial animation
	for(int i=0; i<n_leds; i++) {
		pixels->setPixelColor(i, brightness, brightness, brightness);
		int p = i - 10;
		if (p < 0)
			p += n_leds;
		pixels->setPixelColor(p, 0, 0, 0);
		pixels->show();

		delay(10);
	}
}
#endif

#if defined(NEOPIXELS_PIN)
Adafruit_NeoPixel *pixels = nullptr;
#endif

#if defined(DISK_LED_PIN)
// colour per drive: red, green, blue as parts of 8
static const uint8_t drive_colours[3][4][3] {
	{ { 0, 8, 8 }, { 8, 3, 0 }, { 4, 0, 8 }, { 8, 8, 8 } },  // RK0 cyan,  RK1 orange, RK2 purple,  RK3 white
	{ { 0, 8, 0 }, { 0, 0, 8 }, { 8, 6, 0 }, { 8, 0, 8 } },  // RL0 green, RL1 blue,   RL2 yellow,  RL3 magenta
	{ { 8, 0, 0 }, { 8, 2, 4 }, { 2, 8, 4 }, { 8, 8, 8 } },  // RP0 red
};

constexpr const int led_read_level  = 1;   // times 8: dim
constexpr const int led_write_level = 16;  // times 8: bright

static void show_drive(const int bit, const bool is_write)
{
	const uint8_t *const colour = drive_colours[bit / 8][(bit & 7) % 4];
	const int            level  = is_write ? led_write_level : led_read_level;

	rgbLedWrite(DISK_LED_PIN, colour[0] * level, colour[1] * level, colour[2] * level);
}
#endif

void console_esp32::panel_update_thread()
{
	DOLOG(log_ss::LS_COMM, "panel task started");
	cpu *const c = b->getCpu();

#if defined(DISK_LED_PIN)
	rgbLedWrite(DISK_LED_PIN, 0, 0, 0);

	int      last_bit  = 0;
	uint32_t last_push = 0;

	while(!stop_panel) {
		const uint32_t reads  = disk_activity_read .exchange(0);
		const uint32_t writes = disk_activity_write.exchange(0);
		const uint32_t both   = reads | writes;

		if (both) {  // when more drives are busy, show them in turn
			do
				last_bit = (last_bit + 1) % 24;
			while((both & (1u << last_bit)) == 0);

			show_drive(last_bit, writes & (1u << last_bit));
			vTaskDelay(pdMS_TO_TICKS(40));
			rgbLedWrite(DISK_LED_PIN, 0, 0, 0);
		}
		vTaskDelay(pdMS_TO_TICKS(20));

		if (millis() - last_push >= uint32_t(1000 / refreshrate)) {
			last_push = millis();
			if (p_blinkenlights)
				p_blinkenlights->push(b, running_flag);
			if (p_ddp)
				p_ddp->push(this, b, brightness);
		}

		if (do_test_panel) {
			do_test_panel = false;
			for(int bit=0; bit<24; bit += (bit % 8 == 3) ? 5 : 1) {
				show_drive(bit, true);
				vTaskDelay(pdMS_TO_TICKS(300));
			}
			rgbLedWrite(DISK_LED_PIN, 0, 0, 0);
		}
	}

	rgbLedWrite(DISK_LED_PIN, 0, 0, 0);
#elif defined(NEOPIXELS_PIN)
	constexpr const uint8_t n_leds = 64;
#if defined(GRBW_PIXELS)
	pixels = new Adafruit_NeoPixel(n_leds, NEOPIXELS_PIN, NEO_GRBW + NEO_KHZ800);
#elif defined(RGBW_PIXELS)
	pixels = new Adafruit_NeoPixel(n_leds, NEOPIXELS_PIN, NEO_RGBW + NEO_KHZ800);
#else
	pixels = new Adafruit_NeoPixel(n_leds, NEOPIXELS_PIN, NEO_RGB  + NEO_KHZ800);
#endif
	pixels->begin();
	pixels->clear();
	pixels->show();

#if defined(NEOPIXELS_PIN)
	test_leds(pixels, n_leds, brightness);
#endif

	pixels->clear();
	pixels->show();

	while(!stop_panel) {
		vTaskDelay(1000 / (portTICK_PERIOD_MS * refreshrate));

		if (do_test_panel) {
			do_test_panel = false;
			if (p_blinkenlights)
				p_blinkenlights->test();
			if (p_ddp)
				p_ddp->test();
#if defined(NEOPIXELS_PIN)
			test_leds(pixels, n_leds, brightness);
#endif
		}

		if (p_blinkenlights)
			p_blinkenlights->push(b, running_flag);

		if (p_ddp)
			p_ddp->push(this, b, brightness);

		std::vector<std::tuple<uint8_t, uint8_t, uint8_t> > pixel_vec;
		generate_panel_colors(pixel_vec, n_leds, b, b->getCpu(), brightness);

		for(size_t i=0; i<pixel_vec.size(); i++) {
			auto & pixel = pixel_vec.at(i);
			pixels->setPixelColor(i, std::get<0>(pixel), std::get<1>(pixel), std::get<2>(pixel));
		}
		pixels->show();
	}

	pixels->clear();
	pixels->show();
	delete pixels;
#endif

	DOLOG(log_ss::LS_COMM, "panel task terminating");
}

void console_esp32::set_LED_state(const bool state)
{
	led_pulses = state;
#if 0
#if defined(WAVESHARE_S3_ETH)
	uint8_t intensity = state ? 255 : 0;
	rgb_led.setPixelColor(0, intensity, intensity, intensity);
	rgb_led.show();
#elif !defined(BUILD_FOR_PICO2W)
	my_unique_lock lck(&led_lock);
	digitalWrite(HEARTBEAT_PIN, state);
#endif
#endif
}

void console_esp32::pulse_LED()
{
#if 0
#if defined(WAVESHARE_S3_ETH)
	if (led_pulses <= 5)
		led_pulses++;
	uint8_t intensity = 255 - (led_pulses - 1) * 50;
	rgb_led.setPixelColor(0, 255, intensity, intensity);
	rgb_led.show();
#endif
#endif
}
