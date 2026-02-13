/**
 * @file cast_transport_espnow.h
 * @brief ESP-NOW トランスポート層
 */
#ifndef CAST_TRANSPORT_ESPNOW_H
#define CAST_TRANSPORT_ESPNOW_H

#include "cast_itransport.h"
#include <stdint.h>

/**
 * @brief ESP-NOW 用に WiFi を STA モードで初期化する
 *
 * NVS → netif → event loop → WiFi (STA) → start をまとめて行う。
 * cast_transport_espnow_init() の前に呼ぶこと。
 */
esp_err_t cast_espnow_wifi_init(void);

/**
 * @brief ESP-NOW トランスポートを初期化し、インタフェースを返す
 * @param peer_mac 通信相手の MAC アドレス (6 bytes)
 * @return cast_transport_interface_t* 成功時はインタフェースポインタ、失敗時は NULL
 */
cast_transport_interface_t *cast_transport_espnow_init(const uint8_t *peer_mac);

#endif /* CAST_TRANSPORT_ESPNOW_H */
