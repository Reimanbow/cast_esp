/**
 * @file cast_transport_tcp.h
 * @brief WiFi AP/STA + TCP トランスポート層
 */
#ifndef CAST_TRANSPORT_TCP_H
#define CAST_TRANSPORT_TCP_H

#include "cast_itransport.h"

/**
 * @brief 送信側: WiFi を AP モードで起動する
 */
esp_err_t cast_tcp_wifi_init_ap(void);

/**
 * @brief 受信側: WiFi を STA モードで起動し AP に接続する
 *        IP 取得まで待機する
 */
esp_err_t cast_tcp_wifi_init_sta(void);

/**
 * @brief 送信側: TCP サーバを起動しクライアント接続を待つ
 *        接続があるまでブロックする
 * @return cast_transport_interface_t* 成功時はインタフェース、失敗時は NULL
 */
cast_transport_interface_t *cast_transport_tcp_init_server(void);

/**
 * @brief 受信側: TCP クライアントとしてサーバに接続する
 * @param server_ip サーバの IP アドレス文字列 (通常 "192.168.4.1")
 * @return cast_transport_interface_t* 成功時はインタフェース、失敗時は NULL
 */
cast_transport_interface_t *cast_transport_tcp_init_client(const char *server_ip);

#endif /* CAST_TRANSPORT_TCP_H */
