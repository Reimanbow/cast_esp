/**
 * @file cast_transport_tcp.c
 * @brief WiFi AP/STA + TCP トランスポート層の実装
 */
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "cast_transport_tcp.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "nvs_flash.h"

static const char *TAG = "tcp_tp";

#define TCP_PORT        3333
#define TCP_MTU         1460

/* ---------- 内部状態 ---------- */
static int  s_sock = -1;           /* 通信用ソケット */
static void (*s_recv_cb)(const uint8_t *data, size_t len);
static int16_t s_last_rssi = -127;

/* WiFi STA 接続待ち用 */
static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT  BIT0

/* ---------- ユーティリティ ---------- */

/** ソケットから exactly n バイト読む */
static int recv_exact(int sock, void *buf, size_t n)
{
    size_t received = 0;
    while (received < n) {
        int r = recv(sock, (uint8_t *)buf + received, n - received, 0);
        if (r <= 0) return -1;
        received += r;
    }
    return 0;
}

/* ---------- 受信タスク ---------- */

static void tcp_recv_task(void *arg)
{
    uint8_t *pkt_buf = malloc(TCP_MTU + 64);
    if (!pkt_buf) {
        ESP_LOGE(TAG, "recv buf alloc failed");
        vTaskDelete(NULL);
        return;
    }

    while (1) {
        /* 4B 長さプレフィックス */
        uint32_t net_len;
        if (recv_exact(s_sock, &net_len, 4) != 0) {
            ESP_LOGW(TAG, "connection lost");
            break;
        }
        uint32_t pkt_len = ntohl(net_len);
        if (pkt_len == 0 || pkt_len > TCP_MTU + 64) {
            ESP_LOGW(TAG, "bad packet len: %lu", (unsigned long)pkt_len);
            break;
        }

        /* パケット本体 */
        if (recv_exact(s_sock, pkt_buf, pkt_len) != 0) {
            ESP_LOGW(TAG, "connection lost during payload");
            break;
        }

        if (s_recv_cb) {
            s_recv_cb(pkt_buf, pkt_len);
        }
    }

    free(pkt_buf);
    close(s_sock);
    s_sock = -1;
    ESP_LOGI(TAG, "recv task ended");
    vTaskDelete(NULL);
}

/* ---------- interface 実装 ---------- */

static esp_err_t tp_send(const uint8_t *data, size_t len)
{
    if (s_sock < 0) return ESP_FAIL;

    /* 長さプレフィックス (4B big-endian) */
    uint32_t net_len = htonl((uint32_t)len);
    if (send(s_sock, &net_len, 4, 0) != 4) return ESP_FAIL;
    if (send(s_sock, data, len, 0) != (ssize_t)len) return ESP_FAIL;

    return ESP_OK;
}

static size_t tp_get_mtu(void)
{
    return TCP_MTU;
}

static int16_t tp_get_rssi(void)
{
    return s_last_rssi;
}

static bool tp_is_connected(void)
{
    return s_sock >= 0;
}

static bool tp_is_ready(void)
{
    return s_sock >= 0;
}

static esp_err_t tp_set_recv_callback(void (*cb)(const uint8_t *data, size_t len))
{
    s_recv_cb = cb;
    return ESP_OK;
}

static cast_transport_interface_t s_iface = {
    .send              = tp_send,
    .get_mtu           = tp_get_mtu,
    .get_rssi          = tp_get_rssi,
    .is_connected      = tp_is_connected,
    .is_ready          = tp_is_ready,
    .set_recv_callback = tp_set_recv_callback,
};

/* ---------- WiFi イベントハンドラ ---------- */

static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_AP_STACONNECTED: {
            wifi_event_ap_staconnected_t *e = data;
            ESP_LOGI(TAG, "STA connected: " MACSTR, MAC2STR(e->mac));
            break;
        }
        case WIFI_EVENT_AP_STADISCONNECTED: {
            wifi_event_ap_stadisconnected_t *e = data;
            ESP_LOGI(TAG, "STA disconnected: " MACSTR, MAC2STR(e->mac));
            break;
        }
        case WIFI_EVENT_STA_START:
            ESP_LOGI(TAG, "STA started, connecting...");
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected, reconnecting...");
            esp_wifi_connect();
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

/* ---------- WiFi 初期化 ---------- */

static esp_err_t wifi_common_init(void)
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
    return ESP_OK;
}

esp_err_t cast_tcp_wifi_init_ap(void)
{
    wifi_common_init();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {
        .ap = {
            .ssid           = CONFIG_CAST_WIFI_SSID,
            .password       = CONFIG_CAST_WIFI_PASSWORD,
            .ssid_len       = strlen(CONFIG_CAST_WIFI_SSID),
            .channel        = 1,
            .max_connection = 1,
            .authmode       = WIFI_AUTH_WPA2_PSK,
        },
    };
    if (strlen(CONFIG_CAST_WIFI_PASSWORD) < 8) {
        wifi_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi AP started  SSID=%s", CONFIG_CAST_WIFI_SSID);
    return ESP_OK;
}

esp_err_t cast_tcp_wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();

    wifi_common_init();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {
        .sta = {
            .ssid     = CONFIG_CAST_WIFI_SSID,
            .password = CONFIG_CAST_WIFI_PASSWORD,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* esp_wifi_connect() は WIFI_EVENT_STA_START ハンドラから呼ばれる */

    ESP_LOGI(TAG, "WiFi STA connecting to %s ...", CONFIG_CAST_WIFI_SSID);

    /* IP 取得まで待機 */
    xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT,
                        pdFALSE, pdTRUE, portMAX_DELAY);

    /* RSSI 取得 */
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        s_last_rssi = ap_info.rssi;
    }

    return ESP_OK;
}

/* ---------- TCP サーバ (送信側) ---------- */

cast_transport_interface_t *cast_transport_tcp_init_server(void)
{
    int listen_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_sock < 0) {
        ESP_LOGE(TAG, "socket() failed");
        return NULL;
    }

    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(TCP_PORT),
        .sin_addr.s_addr = INADDR_ANY,
    };

    if (bind(listen_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind() failed");
        close(listen_sock);
        return NULL;
    }

    if (listen(listen_sock, 1) != 0) {
        ESP_LOGE(TAG, "listen() failed");
        close(listen_sock);
        return NULL;
    }

    ESP_LOGI(TAG, "TCP server listening on port %d ...", TCP_PORT);

    /* クライアント接続を待つ (ブロック) */
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    s_sock = accept(listen_sock, (struct sockaddr *)&client_addr, &client_len);
    close(listen_sock);

    if (s_sock < 0) {
        ESP_LOGE(TAG, "accept() failed");
        return NULL;
    }

    ESP_LOGI(TAG, "Client connected from " IPSTR,
             IP2STR((esp_ip4_addr_t *)&client_addr.sin_addr));

    return &s_iface;
}

/* ---------- TCP クライアント (受信側) ---------- */

cast_transport_interface_t *cast_transport_tcp_init_client(const char *server_ip)
{
    s_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "socket() failed");
        return NULL;
    }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port   = htons(TCP_PORT),
    };
    inet_pton(AF_INET, server_ip, &addr.sin_addr);

    ESP_LOGI(TAG, "Connecting to %s:%d ...", server_ip, TCP_PORT);

    if (connect(s_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "connect() failed");
        close(s_sock);
        s_sock = -1;
        return NULL;
    }

    ESP_LOGI(TAG, "Connected to server");

    /* 受信タスク起動 */
    xTaskCreate(tcp_recv_task, "tcp_recv", 4096, NULL, 5, NULL);

    return &s_iface;
}
