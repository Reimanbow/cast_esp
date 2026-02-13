#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "sdcard_driver.h"
#include "cast_transport_espnow.h"
#include "cast_protocol.h"

#if CONFIG_DEVICE_ROLE_SENDER
#include "camera_driver.h"
#endif

static const char *TAG = "main";

/* ---------- MAC アドレス文字列パース ---------- */

static void parse_mac(const char *str, uint8_t mac[6])
{
    unsigned int m[6];
    sscanf(str, "%x:%x:%x:%x:%x:%x",
           &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]);
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)m[i];
    }
}

/* ---------- SD カード保存ユーティリティ ---------- */

static int s_seq;

static int find_next_seq(const char *ext)
{
    int max_seq = -1;
    DIR *dir = opendir("/sdcard");
    if (!dir) {
        return 0;
    }

    char fmt[32];
    snprintf(fmt, sizeof(fmt), "img_%%d%s", ext);

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        int n;
        if (sscanf(ent->d_name, fmt, &n) == 1 && n > max_seq) {
            max_seq = n;
        }
    }
    closedir(dir);

    return max_seq + 1;
}

/* ========== 送信側 ========== */
#if CONFIG_DEVICE_ROLE_SENDER

static void swap_bytes_16(uint8_t *data, size_t size)
{
    for (size_t i = 0; i + 1 < size; i += 2) {
        uint8_t tmp = data[i];
        data[i] = data[i + 1];
        data[i + 1] = tmp;
    }
}

static esp_err_t save_image(const char *path, uint8_t *data, size_t data_size)
{
    char header[128];
    size_t header_size = camera_get_file_header(header, sizeof(header));

    if (header_size == 0) {
        return sdcard_write(path, data, data_size);
    }

    if (camera_get_file_ext()[1] == 'b') {
        swap_bytes_16(data, data_size);
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open file: %s", path);
        return ESP_FAIL;
    }
    size_t written = fwrite(header, 1, header_size, f);
    written += fwrite(data, 1, data_size, f);
    fclose(f);

    if (written != header_size + data_size) {
        ESP_LOGE(TAG, "Write incomplete: %s", path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void sender_loop(cast_transport_interface_t *tp)
{
    size_t buf_size = camera_get_buf_size();
    ESP_LOGI(TAG, "Image buffer size: %u bytes", buf_size);
    uint8_t *img_buf = malloc(buf_size);
    if (!img_buf) {
        ESP_LOGE(TAG, "Failed to allocate image buffer");
        return;
    }

    s_seq = find_next_seq(camera_get_file_ext());
    ESP_LOGI(TAG, "Starting from seq %d", s_seq);

    while (1) {
        size_t img_size = 0;
        esp_err_t ret = camera_get_image(img_buf, buf_size, &img_size);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to capture image");
            vTaskDelay(pdMS_TO_TICKS(CONFIG_CAPTURE_INTERVAL_MS));
            continue;
        }

        /* SD に保存 */
        char path[48];
        snprintf(path, sizeof(path), "/sdcard/img_%04d%s", s_seq, camera_get_file_ext());
        ret = save_image(path, img_buf, img_size);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "[%04d] Saved %u bytes -> %s", s_seq, img_size, path);
        }

        /* ESP-NOW で送信 */
        ret = cast_send_frame(img_buf, img_size, CAST_FMT_JPEG, tp);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "[%04d] Sent %u bytes", s_seq, img_size);
        } else {
            ESP_LOGE(TAG, "[%04d] Send failed", s_seq);
        }

        s_seq++;
        vTaskDelay(pdMS_TO_TICKS(CONFIG_CAPTURE_INTERVAL_MS));
    }
}

#endif /* CONFIG_DEVICE_ROLE_SENDER */

/* ========== 受信側 ========== */
#if CONFIG_DEVICE_ROLE_RECEIVER

static void on_frame_received(const uint8_t *data, size_t len, cast_image_format_t fmt)
{
    const char *ext = (fmt == CAST_FMT_JPEG) ? ".jpg" : ".bin";
    char path[48];
    snprintf(path, sizeof(path), "/sdcard/img_%04d%s", s_seq, ext);

    esp_err_t ret = sdcard_write(path, data, len);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "[%04d] Received %u bytes -> %s", s_seq, len, path);
        s_seq++;
    } else {
        ESP_LOGE(TAG, "Failed to write %s", path);
    }
}

#endif /* CONFIG_DEVICE_ROLE_RECEIVER */

/* ========== エントリポイント ========== */

void app_main(void)
{
    /* SD カード初期化 */
    sdcard_spi_config_t sd_cfg = {
        .mosi = GPIO_NUM_9,
        .miso = GPIO_NUM_8,
        .clk  = GPIO_NUM_7,
        .cs   = GPIO_NUM_21,
    };
    esp_err_t ret = sdcard_init_spi(&sd_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD init failed: %s", esp_err_to_name(ret));
        return;
    }

    ESP_LOGI(TAG, "=== BOOT ===");

    /* WiFi + ESP-NOW 初期化 */
    cast_espnow_wifi_init();

    uint8_t peer_mac[6];
    parse_mac(CONFIG_ESPNOW_PEER_MAC, peer_mac);
    cast_transport_interface_t *tp = cast_transport_espnow_init(peer_mac);
    if (!tp) {
        ESP_LOGE(TAG, "ESP-NOW init failed");
        return;
    }

#if CONFIG_DEVICE_ROLE_SENDER
    ESP_LOGI(TAG, "Role: SENDER");
    ret = camera_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(ret));
        return;
    }
    sender_loop(tp);
#else
    ESP_LOGI(TAG, "Role: RECEIVER");
    s_seq = find_next_seq(".jpg");
    cast_init_receiver(tp, on_frame_received);
    /* 受信はコールバック駆動なのでメインタスクは待機 */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#endif
}
