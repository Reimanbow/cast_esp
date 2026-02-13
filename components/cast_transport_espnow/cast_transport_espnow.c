/**
 * @file cast_transport_espnow.c
 * @brief ESP-NOW トランスポート層の実装
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "cast_transport_espnow.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs_flash.h"

static const char *TAG = "espnow_tp";

/* ---------- 内部状態 ---------- */
static uint8_t  s_target_mac[ESP_NOW_ETH_ALEN];
static void   (*s_protocol_recv_cb)(const uint8_t *data, size_t len);
static volatile bool    s_peer_added;
static SemaphoreHandle_t s_send_sem;
static int16_t  s_last_rssi = -127;

/* ---------- ESP-NOW コールバック ---------- */

static void espnow_recv_cb(const esp_now_recv_info_t *info,
                            const uint8_t *data, int len)
{
    ESP_LOGI(TAG, "recv %d bytes from " MACSTR,
             len, MAC2STR(info->src_addr));
    if (info && info->rx_ctrl) {
        s_last_rssi = info->rx_ctrl->rssi;
    }
    if (s_protocol_recv_cb && len > 0) {
        s_protocol_recv_cb(data, (size_t)len);
    }
}

static void espnow_send_cb(const uint8_t *mac_addr,
                            esp_now_send_status_t status)
{
    xSemaphoreGive(s_send_sem);
    if (status != ESP_NOW_SEND_SUCCESS) {
        ESP_LOGW(TAG, "send failed");
    }
}

/* ---------- interface 実装 ---------- */

static esp_err_t tp_send(const uint8_t *data, size_t len)
{
    /* 前回の送信完了を待つ（最大 1000ms） */
    if (xSemaphoreTake(s_send_sem, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGW(TAG, "send timeout");
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t ret = esp_now_send(s_target_mac, data, len);
    if (ret != ESP_OK) {
        xSemaphoreGive(s_send_sem);
    }
    return ret;
}

static size_t tp_get_mtu(void)
{
    return ESP_NOW_MAX_DATA_LEN;   /* 250 */
}

static int16_t tp_get_rssi(void)
{
    return s_last_rssi;
}

static bool tp_is_connected(void)
{
    return s_peer_added;
}

static bool tp_is_ready(void)
{
    return uxSemaphoreGetCount(s_send_sem) > 0;
}

static esp_err_t tp_set_recv_callback(void (*cb)(const uint8_t *data, size_t len))
{
    s_protocol_recv_cb = cb;
    return ESP_OK;
}

/* ---------- WiFi 初期化ヘルパー ---------- */

esp_err_t cast_espnow_wifi_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));

    /* チャンネル設定を確認 */
    uint8_t primary;
    wifi_second_chan_t second;
    esp_wifi_get_channel(&primary, &second);
    ESP_LOGI(TAG, "Actual channel: %d", primary);

    uint8_t my_mac[6];
    esp_read_mac(my_mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "WiFi STA started  ch=1  MAC=" MACSTR, MAC2STR(my_mac));
    return ESP_OK;
}

/* ---------- 公開 API ---------- */

cast_transport_interface_t *cast_transport_espnow_init(const uint8_t *peer_mac)
{
    /* セマフォ作成（初期値: 送信可能） */
    s_send_sem = xSemaphoreCreateBinary();
    xSemaphoreGive(s_send_sem);

    /* ESP-NOW 初期化 */
    esp_err_t ret = esp_now_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(ret));
        return NULL;
    }

    esp_now_register_recv_cb(espnow_recv_cb);
    esp_now_register_send_cb(espnow_send_cb);

    /* ピア登録 */
    memcpy(s_target_mac, peer_mac, ESP_NOW_ETH_ALEN);

    esp_now_peer_info_t peer = {
        .channel = 1,
        .ifidx   = ESP_IF_WIFI_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, peer_mac, ESP_NOW_ETH_ALEN);

    ret = esp_now_add_peer(&peer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "add_peer failed: %s", esp_err_to_name(ret));
        esp_now_deinit();
        return NULL;
    }
    s_peer_added = true;

    ESP_LOGI(TAG, "ESP-NOW ready  peer=" MACSTR, MAC2STR(peer_mac));

    static cast_transport_interface_t iface = {
        .send              = tp_send,
        .get_mtu           = tp_get_mtu,
        .get_rssi          = tp_get_rssi,
        .is_connected      = tp_is_connected,
        .is_ready          = tp_is_ready,
        .set_recv_callback = tp_set_recv_callback,
    };
    return &iface;
}
