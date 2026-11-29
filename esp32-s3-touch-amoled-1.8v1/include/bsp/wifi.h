#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_WIFI_MAX_SAVED_NETWORKS 5
#define BSP_WIFI_SSID_MAX_LEN 32
#define BSP_WIFI_PASSWORD_MAX_LEN 64

typedef struct {
    char ssid[BSP_WIFI_SSID_MAX_LEN + 1];
    int8_t rssi;
    uint8_t channel;
    wifi_auth_mode_t authmode;
} bsp_wifi_scan_result_t;

typedef struct {
    char ssid[BSP_WIFI_SSID_MAX_LEN + 1];
} bsp_wifi_saved_network_t;

typedef struct {
    bool connected;
    char ssid[BSP_WIFI_SSID_MAX_LEN + 1];
    int8_t rssi;
    uint32_t ipv4_addr; /*!< ESP-IDF IPv4 address in network byte order. */
} bsp_wifi_status_t;

/**
 * @brief Initialize and start the BSP-owned Wi-Fi station interface.
 *
 * The default ESP event loop and network interface stack must be initialized
 * only once. This function tolerates an already initialized event loop/netif
 * stack but requires the BSP to own the default station interface.
 */
esp_err_t bsp_wifi_init(void);

/**
 * @brief Scan for nearby access points.
 *
 * This is a synchronous operation and may take several seconds. The output is
 * truncated to capacity, with the strongest scan results returned first.
 */
esp_err_t bsp_wifi_scan(bsp_wifi_scan_result_t *results, size_t capacity,
                        size_t *out_count);

/**
 * @brief Connect to a Wi-Fi network and save credentials after getting an IP.
 *
 * password may be an empty string for an open network. timeout_ms must be
 * nonzero. Successful connections are moved to the front of the five-network
 * most-recently-used saved list.
 */
esp_err_t bsp_wifi_connect(const char *ssid, const char *password, uint32_t timeout_ms);

/**
 * @brief Connect using a saved network by its current MRU index.
 */
esp_err_t bsp_wifi_connect_saved(size_t index, uint32_t timeout_ms);

/**
 * @brief Disconnect the station, cancelling any pending connection attempt.
 */
esp_err_t bsp_wifi_disconnect(void);

/**
 * @brief Get current station connection details.
 */
esp_err_t bsp_wifi_get_status(bsp_wifi_status_t *status);

/**
 * @brief List saved networks in most-recently-connected-first order.
 *
 * Passwords are never returned by this API.
 */
esp_err_t bsp_wifi_get_saved_networks(bsp_wifi_saved_network_t *networks,
                                      size_t capacity, size_t *out_count);

/**
 * @brief Remove a saved network by SSID.
 */
esp_err_t bsp_wifi_forget_network(const char *ssid);

#ifdef __cplusplus
}
#endif
