#include "bsp/wifi.h"

#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "bsp/settings.h"

static const char *TAG = "bsp_wifi";

#define BSP_WIFI_STORE_PATH "wifi_networks.bin"
#define BSP_WIFI_STORE_MAGIC 0x42575031u
#define BSP_WIFI_STORE_VERSION 1u
#define BSP_WIFI_CONNECTED_BIT BIT0
#define BSP_WIFI_CONNECT_FAILED_BIT BIT1

typedef struct {
    char ssid[BSP_WIFI_SSID_MAX_LEN + 1];
    char password[BSP_WIFI_PASSWORD_MAX_LEN + 1];
} stored_wifi_network_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    stored_wifi_network_t networks[BSP_WIFI_MAX_SAVED_NETWORKS];
} wifi_store_t;

static EventGroupHandle_t s_wifi_events;
static SemaphoreHandle_t s_api_mutex;
static esp_netif_t *s_sta_netif;
static esp_event_handler_instance_t s_wifi_event_instance;
static esp_event_handler_instance_t s_ip_event_instance;
static bool s_initialized;
static volatile bool s_connecting;

static esp_err_t lock_api(void)
{
    if (s_api_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return xSemaphoreTake(s_api_mutex, portMAX_DELAY) == pdTRUE
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

static void unlock_api(void)
{
    xSemaphoreGive(s_api_mutex);
}

static esp_err_t load_store(wifi_store_t *store)
{
    if (store == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(store, 0, sizeof(*store));
    store->magic = BSP_WIFI_STORE_MAGIC;
    store->version = BSP_WIFI_STORE_VERSION;

    ESP_RETURN_ON_ERROR(bsp_settings_mount(), TAG, "Mount settings for Wi-Fi credentials failed");

    uint8_t serialized[sizeof(*store) + 1];
    size_t length = 0;
    esp_err_t ret = bsp_settings_read_file(BSP_WIFI_STORE_PATH,
                                           (char *)serialized,
                                           sizeof(serialized), &length);
    if (ret == ESP_ERR_NOT_FOUND) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "Read saved Wi-Fi networks failed");
    if (length != sizeof(*store)) {
        ESP_LOGE(TAG, "Saved Wi-Fi network data has invalid size");
        return ESP_ERR_INVALID_RESPONSE;
    }

    memcpy(store, serialized, sizeof(*store));
    if (store->magic != BSP_WIFI_STORE_MAGIC ||
        store->version != BSP_WIFI_STORE_VERSION ||
        store->count > BSP_WIFI_MAX_SAVED_NETWORKS) {
        ESP_LOGE(TAG, "Saved Wi-Fi network data has invalid header");
        return ESP_ERR_INVALID_RESPONSE;
    }
    for (size_t i = 0; i < store->count; ++i) {
        if (store->networks[i].ssid[0] == '\0' ||
            memchr(store->networks[i].ssid, '\0', sizeof(store->networks[i].ssid)) == NULL ||
            memchr(store->networks[i].password, '\0',
                   sizeof(store->networks[i].password)) == NULL) {
            ESP_LOGE(TAG, "Saved Wi-Fi network entry %u is invalid", (unsigned)i);
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    return ESP_OK;
}

static esp_err_t save_store(const wifi_store_t *store)
{
    if (store == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return bsp_settings_write_atomic(BSP_WIFI_STORE_PATH, store, sizeof(*store));
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_events, BSP_WIFI_CONNECTED_BIT);
        if (s_connecting) {
            xEventGroupSetBits(s_wifi_events, BSP_WIFI_CONNECT_FAILED_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_connecting = false;
        xEventGroupClearBits(s_wifi_events, BSP_WIFI_CONNECT_FAILED_BIT);
        xEventGroupSetBits(s_wifi_events, BSP_WIFI_CONNECTED_BIT);
    }
}

esp_err_t bsp_wifi_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    if (s_api_mutex == NULL) {
        s_api_mutex = xSemaphoreCreateMutex();
        if (s_api_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_wifi_events == NULL) {
        s_wifi_events = xEventGroupCreate();
        if (s_wifi_events == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL) {
        ESP_LOGE(TAG, "Could not create default Wi-Fi station interface");
        return ESP_ERR_INVALID_STATE;
    }

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&wifi_config);
    if (ret != ESP_OK) {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
        return ret;
    }

    ret = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               wifi_event_handler, NULL,
                                               &s_wifi_event_instance);
    if (ret == ESP_OK) {
        ret = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                   wifi_event_handler, NULL,
                                                   &s_ip_event_instance);
    }
    if (ret == ESP_OK) {
        ret = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (ret == ESP_OK) {
        ret = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (ret == ESP_OK) {
        ret = esp_wifi_start();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Initialize Wi-Fi station failed: %s", esp_err_to_name(ret));
        if (s_ip_event_instance != NULL) {
            esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                   s_ip_event_instance);
            s_ip_event_instance = NULL;
        }
        if (s_wifi_event_instance != NULL) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                   s_wifi_event_instance);
            s_wifi_event_instance = NULL;
        }
        esp_wifi_deinit();
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
        return ret;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi station manager initialized");
    return ESP_OK;
}

static esp_err_t connect_locked(const char *ssid, const char *password, uint32_t timeout_ms)
{
    if (ssid == NULL || password == NULL || timeout_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t ssid_len = strnlen(ssid, BSP_WIFI_SSID_MAX_LEN + 1);
    size_t password_len = strnlen(password, BSP_WIFI_PASSWORD_MAX_LEN + 1);
    if (ssid_len == 0 || ssid_len > BSP_WIFI_SSID_MAX_LEN ||
        password_len > BSP_WIFI_PASSWORD_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_config_t config = {0};
    memcpy(config.sta.ssid, ssid, ssid_len);
    memcpy(config.sta.password, password, password_len);
    config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    config.sta.pmf_cfg.required = false;

    s_connecting = false;
    esp_err_t disconnect_ret = esp_wifi_disconnect();
    if (disconnect_ret != ESP_OK && disconnect_ret != ESP_ERR_WIFI_NOT_CONNECT) {
        return disconnect_ret;
    }
    xEventGroupClearBits(s_wifi_events,
                         BSP_WIFI_CONNECTED_BIT | BSP_WIFI_CONNECT_FAILED_BIT);

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &config),
                        TAG, "Set Wi-Fi station credentials failed");
    s_connecting = true;
    esp_err_t ret = esp_wifi_connect();
    if (ret != ESP_OK) {
        s_connecting = false;
        return ret;
    }

    EventBits_t bits = xEventGroupWaitBits(s_wifi_events,
                                           BSP_WIFI_CONNECTED_BIT |
                                               BSP_WIFI_CONNECT_FAILED_BIT,
                                           pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));
    s_connecting = false;
    if ((bits & BSP_WIFI_CONNECTED_BIT) == 0) {
        (void)esp_wifi_disconnect();
        return (bits & BSP_WIFI_CONNECT_FAILED_BIT) != 0
                   ? ESP_FAIL
                   : ESP_ERR_TIMEOUT;
    }

    ret = bsp_settings_mount();
    if (ret == ESP_OK) {
        wifi_store_t store;
        ret = load_store(&store);
        if (ret == ESP_OK) {
            size_t previous_count = store.count;
            size_t previous_index = previous_count;
            for (size_t i = 0; i < previous_count; ++i) {
                if (strcmp(store.networks[i].ssid, ssid) == 0) {
                    previous_index = i;
                    break;
                }
            }
            if (previous_index == previous_count && store.count < BSP_WIFI_MAX_SAVED_NETWORKS) {
                ++store.count;
            }
            if (previous_index >= BSP_WIFI_MAX_SAVED_NETWORKS) {
                previous_index = BSP_WIFI_MAX_SAVED_NETWORKS - 1;
            }
            for (size_t i = previous_index; i > 0; --i) {
                store.networks[i] = store.networks[i - 1];
            }
            memset(&store.networks[0], 0, sizeof(store.networks[0]));
            memcpy(store.networks[0].ssid, ssid, ssid_len);
            memcpy(store.networks[0].password, password, password_len);
            ret = save_store(&store);
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Connected to %s but could not save Wi-Fi credentials: %s",
                 ssid, esp_err_to_name(ret));
        esp_err_t disconnect_ret = esp_wifi_disconnect();
        if (disconnect_ret != ESP_OK && disconnect_ret != ESP_ERR_WIFI_NOT_CONNECT) {
            ESP_LOGE(TAG, "Disconnect after credential-save failure failed: %s",
                     esp_err_to_name(disconnect_ret));
        }
    }
    return ret;
}

esp_err_t bsp_wifi_scan(bsp_wifi_scan_result_t *results, size_t capacity,
                        size_t *out_count)
{
    if (results == NULL || capacity == 0 || out_count == NULL || capacity > UINT16_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before scan failed");
    ESP_RETURN_ON_ERROR(lock_api(), TAG, "Lock Wi-Fi manager failed");

    esp_err_t ret = esp_wifi_scan_start(NULL, true);
    if (ret == ESP_OK) {
        uint16_t found = 0;
        ret = esp_wifi_scan_get_ap_num(&found);
        if (ret == ESP_OK && found > 0) {
            size_t fetch_count = found < capacity ? found : capacity;
            wifi_ap_record_t *records = calloc(fetch_count, sizeof(*records));
            if (records == NULL) {
                ret = ESP_ERR_NO_MEM;
            } else {
                uint16_t fetched = (uint16_t)fetch_count;
                ret = esp_wifi_scan_get_ap_records(&fetched, records);
                if (ret == ESP_OK) {
                    for (size_t i = 0; i < fetched; ++i) {
                        memcpy(results[i].ssid, records[i].ssid,
                               sizeof(records[i].ssid));
                        results[i].ssid[BSP_WIFI_SSID_MAX_LEN] = '\0';
                        results[i].rssi = records[i].rssi;
                        results[i].channel = records[i].primary;
                        results[i].authmode = records[i].authmode;
                    }
                    *out_count = fetched;
                }
                free(records);
            }
        }
    }
    unlock_api();
    return ret;
}

esp_err_t bsp_wifi_connect(const char *ssid, const char *password, uint32_t timeout_ms)
{
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before connect failed");
    ESP_RETURN_ON_ERROR(lock_api(), TAG, "Lock Wi-Fi manager failed");
    esp_err_t ret = connect_locked(ssid, password, timeout_ms);
    unlock_api();
    return ret;
}

esp_err_t bsp_wifi_connect_saved(size_t index, uint32_t timeout_ms)
{
    if (timeout_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before connect failed");
    ESP_RETURN_ON_ERROR(lock_api(), TAG, "Lock Wi-Fi manager failed");

    wifi_store_t store;
    esp_err_t ret = load_store(&store);
    if (ret == ESP_OK && index >= store.count) {
        ret = ESP_ERR_INVALID_ARG;
    }
    if (ret == ESP_OK) {
        ret = connect_locked(store.networks[index].ssid,
                             store.networks[index].password, timeout_ms);
    }
    unlock_api();
    return ret;
}

esp_err_t bsp_wifi_disconnect(void)
{
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before disconnect failed");
    s_connecting = false;
    xEventGroupClearBits(s_wifi_events, BSP_WIFI_CONNECTED_BIT);
    xEventGroupSetBits(s_wifi_events, BSP_WIFI_CONNECT_FAILED_BIT);
    esp_err_t ret = esp_wifi_disconnect();
    return ret == ESP_ERR_WIFI_NOT_CONNECT ? ESP_OK : ret;
}

esp_err_t bsp_wifi_get_status(bsp_wifi_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(status, 0, sizeof(*status));
    if (!s_initialized) {
        return ESP_OK;
    }
    if ((xEventGroupGetBits(s_wifi_events) & BSP_WIFI_CONNECTED_BIT) == 0) {
        return ESP_OK;
    }

    wifi_ap_record_t ap_info = {0};
    ESP_RETURN_ON_ERROR(esp_wifi_sta_get_ap_info(&ap_info),
                        TAG, "Read connected Wi-Fi access point failed");
    esp_netif_ip_info_t ip_info = {0};
    ESP_RETURN_ON_ERROR(esp_netif_get_ip_info(s_sta_netif, &ip_info),
                        TAG, "Read Wi-Fi station IP information failed");
    status->connected = true;
    memcpy(status->ssid, ap_info.ssid, sizeof(ap_info.ssid));
    status->ssid[BSP_WIFI_SSID_MAX_LEN] = '\0';
    status->rssi = ap_info.rssi;
    status->ipv4_addr = ip_info.ip.addr;
    return ESP_OK;
}

esp_err_t bsp_wifi_get_saved_networks(bsp_wifi_saved_network_t *networks,
                                      size_t capacity, size_t *out_count)
{
    if (networks == NULL || out_count == NULL || capacity == 0 ||
        capacity > BSP_WIFI_MAX_SAVED_NETWORKS) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before listing saved networks failed");
    ESP_RETURN_ON_ERROR(lock_api(), TAG, "Lock Wi-Fi manager failed");

    wifi_store_t store;
    esp_err_t ret = load_store(&store);
    if (ret == ESP_OK) {
        size_t count = store.count < capacity ? store.count : capacity;
        for (size_t i = 0; i < count; ++i) {
            memcpy(networks[i].ssid, store.networks[i].ssid,
                   sizeof(networks[i].ssid));
            networks[i].ssid[BSP_WIFI_SSID_MAX_LEN] = '\0';
        }
        *out_count = count;
    }
    unlock_api();
    return ret;
}

esp_err_t bsp_wifi_forget_network(const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(bsp_wifi_init(), TAG, "Initialize Wi-Fi before forgetting a network failed");
    ESP_RETURN_ON_ERROR(lock_api(), TAG, "Lock Wi-Fi manager failed");

    wifi_store_t store;
    esp_err_t ret = load_store(&store);
    if (ret == ESP_OK) {
        size_t index = 0;
        while (index < store.count && strcmp(store.networks[index].ssid, ssid) != 0) {
            ++index;
        }
        if (index == store.count) {
            ret = ESP_ERR_NOT_FOUND;
        } else {
            for (size_t i = index; i + 1 < store.count; ++i) {
                store.networks[i] = store.networks[i + 1];
            }
            --store.count;
            memset(&store.networks[store.count], 0, sizeof(store.networks[store.count]));
            ret = save_store(&store);
        }
    }
    unlock_api();
    return ret;
}
