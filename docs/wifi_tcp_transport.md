# WiFi + TCP トランスポート構成

## アーキテクチャ

```
Sender (WiFi AP + TCP Server)         Receiver (WiFi STA + TCP Client)
─────────────────────────────         ──────────────────────────────
WiFi AP (SSID: CAST_AP)               WiFi STA → AP に接続
TCP listen :3333 → accept             TCP connect 192.168.4.1:3333
camera → cast_send_frame(tp)          recv_task → cast_init_receiver(tp, cb)
```

## ネットワーク構成

| 項目 | 値 |
|------|-----|
| WiFi SSID | `CAST_AP` (KConfig で変更可) |
| WiFi Password | `cast1234` (KConfig で変更可) |
| WiFi Auth | WPA2-PSK (パスワード8文字未満なら Open) |
| 送信側 (AP) IP | `192.168.4.1` (ESP-IDF DHCP デフォルト) |
| 受信側 (STA) IP | DHCP 自動割当 (192.168.4.x) |
| TCP ポート | `3333` |
| TCP MTU | `1460` |

## TCP フレーミング

ストリームにメッセージ境界がないため、長さプレフィックス方式:
```
[ len (4B, big-endian) ][ cast packet (len bytes) ]
```

## WiFi STA 接続の注意点

- `esp_wifi_connect()` は `WIFI_EVENT_STA_START` イベントハンドラから呼ぶ
- `esp_wifi_start()` の直後に直接呼ぶと失敗する場合がある
- 切断時は `WIFI_EVENT_STA_DISCONNECTED` ハンドラで再接続
- IP 取得完了は `IP_EVENT_STA_GOT_IP` を EventGroup で待機

```c
// 正しいパターン
case WIFI_EVENT_STA_START:
    esp_wifi_connect();  // ここから呼ぶ
    break;
case WIFI_EVENT_STA_DISCONNECTED:
    esp_wifi_connect();  // 再接続
    break;
```

## 接続シーケンス

1. **送信側**: WiFi AP 起動 → TCP server listen → accept でブロック待ち
2. **受信側**: WiFi STA 起動 → AP 接続 → IP 取得待ち → TCP connect
3. TCP 接続確立後、受信側で `tcp_recv_task` が起動
4. 送信側でカメラ撮影ループ開始

## KConfig 設定 (`main/Kconfig.projbuild`)

- `DEVICE_ROLE`: SENDER / RECEIVER (コンパイル時切替)
- `CAPTURE_INTERVAL_MS`: 撮影間隔 (デフォルト 5000ms, SENDER のみ)
- `CAST_WIFI_SSID`: WiFi SSID
- `CAST_WIFI_PASSWORD`: WiFi パスワード
