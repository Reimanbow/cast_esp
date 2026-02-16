#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "sdcard_driver.h"
#include "cast_transport_tcp.h"
#include "cast_protocol.h"

#if CONFIG_DEVICE_ROLE_SENDER
#include "camera_driver.h"
#else
#include "driver/gpio.h"
#define LED_GPIO GPIO_NUM_1
#endif

static const char *TAG = "main";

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

        /* TCP で送信 */
#if defined(CONFIG_CAMERA_PIXEL_FORMAT_JPEG)
        cast_image_format_t fmt = CAST_FMT_JPEG;
#elif defined(CONFIG_CAMERA_PIXEL_FORMAT_RGB565)
        cast_image_format_t fmt = CAST_FMT_RGB565;
#elif defined(CONFIG_CAMERA_PIXEL_FORMAT_GRAYSCALE)
        cast_image_format_t fmt = CAST_FMT_GRAYSCALE;
#endif

#if defined(CONFIG_CAMERA_FRAME_SIZE_96X96)
        uint16_t w = 96,  h = 96;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_QVGA)
        uint16_t w = 320, h = 240;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_VGA)
        uint16_t w = 640, h = 480;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_SVGA)
        uint16_t w = 800, h = 600;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_XGA)
        uint16_t w = 1024, h = 768;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_SXGA)
        uint16_t w = 1280, h = 1024;
#elif defined(CONFIG_CAMERA_FRAME_SIZE_UXGA)
        uint16_t w = 1600, h = 1200;
#endif
        ret = cast_send_frame(img_buf, img_size, fmt, w, h, tp);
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

static TimerHandle_t s_led_timer;

static void led_off_callback(TimerHandle_t timer)
{
    gpio_set_level(LED_GPIO, 0);
}

static void led_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(LED_GPIO, 0);

    s_led_timer = xTimerCreate("led_off", pdMS_TO_TICKS(3000), pdFALSE, NULL, led_off_callback);
}

static void led_blink_3s(void)
{
    gpio_set_level(LED_GPIO, 1);
    xTimerReset(s_led_timer, 0);
}

static void on_frame_received(const uint8_t *data, size_t len, cast_image_format_t fmt, uint16_t width, uint16_t height)
{
    const char *ext;
    switch (fmt) {
    case CAST_FMT_JPEG:      ext = ".jpg"; break;
    case CAST_FMT_RGB565:    ext = ".bmp"; break;
    case CAST_FMT_GRAYSCALE: ext = ".pgm"; break;
    default:                 ext = ".bin"; break;
    }
    char path[48];
    snprintf(path, sizeof(path), "/sdcard/img_%04d%s", s_seq, ext);

    ESP_LOGI(TAG, "[%04d] fmt=%d %ux%u %u bytes", s_seq, fmt, width, height, len);

    esp_err_t ret = sdcard_write(path, data, len);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "[%04d] Saved -> %s", s_seq, path);
        s_seq++;
        led_blink_3s();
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

#if CONFIG_DEVICE_ROLE_SENDER
    ESP_LOGI(TAG, "Role: SENDER");

    /* WiFi AP + TCP server */
    cast_tcp_wifi_init_ap();
    cast_transport_interface_t *tp = cast_transport_tcp_init_server();
    if (!tp) {
        ESP_LOGE(TAG, "TCP server init failed");
        return;
    }

    /* カメラ初期化 */
    ret = camera_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Camera init failed: %s", esp_err_to_name(ret));
        return;
    }

    sender_loop(tp);

#else
    ESP_LOGI(TAG, "Role: RECEIVER");

    /* WiFi STA + TCP client */
    cast_tcp_wifi_init_sta();
    cast_transport_interface_t *tp = cast_transport_tcp_init_client("192.168.4.1");
    if (!tp) {
        ESP_LOGE(TAG, "TCP client init failed");
        return;
    }

    led_init();
    s_seq = find_next_seq(".jpg");
    cast_init_receiver(tp, on_frame_received);

    /* 受信はコールバック駆動 (recv_task) なのでメインタスクは待機 */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#endif
}
