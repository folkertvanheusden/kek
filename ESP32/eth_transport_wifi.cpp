// Released under MIT license

#include "gen.h"
#include <cstring>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <esp_private/wifi.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include "eth_transport_wifi.h"
#include "log.h"

struct wifi_frame {
	uint8_t *data;
	size_t   n;
};

constexpr const size_t max_frame = 1514;

// the receive callback of the Wi-Fi driver has no user pointer
static QueueHandle_t  frames        { nullptr };
static esp_netif_t   *station_netif { nullptr };
static mac_nat        nat;
static portMUX_TYPE   nat_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool  active { false };

static esp_err_t receive_callback(void *buffer, uint16_t len, void *eb)
{
	mac_nat::target_t target = mac_nat::for_host;

	if (active && len <= max_frame) {
		portENTER_CRITICAL(&nat_lock);
		target = nat.classify(reinterpret_cast<const uint8_t *>(buffer), len);
		portEXIT_CRITICAL(&nat_lock);

		if (target & mac_nat::for_guest) {
			wifi_frame f { reinterpret_cast<uint8_t *>(new (std::nothrow) uint8_t[len]), len };
			if (f.data) {
				memcpy(f.data, buffer, len);
				portENTER_CRITICAL(&nat_lock);
				nat.inbound(f.data, len);
				portEXIT_CRITICAL(&nat_lock);
				if (xQueueSend(frames, &f, 0) != pdTRUE)
					delete [] f.data;
			}
		}
	}

	if (target & mac_nat::for_host)
		return esp_netif_receive(station_netif, buffer, len, eb);  // takes ownership of eb

	esp_wifi_internal_free_rx_buffer(eb);
	return ESP_OK;
}

// the network stack installs its own callback at each (re-)connect
static void connected_handler(void *, esp_event_base_t, int32_t, void *)
{
	esp_wifi_internal_reg_rxcb(WIFI_IF_STA, receive_callback);
}

eth_transport_wifi::eth_transport_wifi()
{
}

eth_transport_wifi::~eth_transport_wifi()
{
	active = false;  // the callback then passes everything on to the board
}

bool eth_transport_wifi::begin()
{
	uint8_t mac[6] { };

	station_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	if (!station_netif || esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK) {
		DOLOG(log_ss::LS_ETH, "Wi-Fi is not available");
		return false;
	}

	if (!frames) {
		frames = xQueueCreate(16, sizeof(wifi_frame));
		if (!frames)
			return false;
		if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, connected_handler, nullptr) != ESP_OK)
			return false;
	}

	portENTER_CRITICAL(&nat_lock);
	nat = mac_nat();
	nat.set_station_mac(mac);
	portEXIT_CRITICAL(&nat_lock);

	active = true;

	return esp_wifi_internal_reg_rxcb(WIFI_IF_STA, receive_callback) == ESP_OK;
}

std::string eth_transport_wifi::identifier() const
{
	return "wifi";
}

bool eth_transport_wifi::transmit(const uint8_t *const data, const size_t n_bytes)
{
	if (n_bytes < 14 || n_bytes > max_frame)
		return false;

	uint8_t copy[max_frame];
	memcpy(copy, data, n_bytes);

	portENTER_CRITICAL(&nat_lock);
	nat.outbound(copy, n_bytes);
	portEXIT_CRITICAL(&nat_lock);

	pkt_cnt_tx++;

	return esp_wifi_internal_tx(WIFI_IF_STA, copy, n_bytes) == ESP_OK;
}

std::pair<uint8_t *, size_t> eth_transport_wifi::get(const int timeout)
{
	wifi_frame f { nullptr, 0 };

	if (xQueueReceive(frames, &f, pdMS_TO_TICKS(timeout)) != pdTRUE)
		return { nullptr, 0 };

	pkt_cnt_rx++;

	return { f.data, f.n };
}
