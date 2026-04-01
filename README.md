# ntrip-pico — Pico W NTRIP v1 Source Server

u-blox F9P 基準局の RTCM3 データを WiFi 経由で ntripcaster に送るメディアコンバータ。

## 構成

```
F9P (UART 115200bps, RTCM3バイナリ)
    ↓ Serial1 (GP1=RX, GP0=TX)
Pico W — ring buffer (4KB)
    ↓ WiFi TCP / NTRIP v1 SOURCE
ntripcaster (VPS:2101)
```

## NTRIP v1 SOURCE ハンドシェイク

```
Pico W → caster:
  SOURCE <password> <mountpoint>\r\n
  Source-Agent: NTRIP PicoW/1.0\r\n
  \r\n

caster → Pico W:
  ICY 200 OK\r\n
  （以降 RTCM3 バイト列を送信し続ける）
```

## 配線

| F9P ピン | Pico W ピン |
|----------|------------|
| TX (RTCM3 out) | GP1 (Serial1 RX) |
| GND | GND |
| 3.3V または 5V | 3V3 OUT または VBUS |

F9P の UART2 を RTCM3 出力専用に設定すること (u-center で設定)。

## セットアップ

### 1. config.h を編集

```cpp
#define WIFI_SSID        "your_ssid"
#define WIFI_PASSWORD    "your_password"
#define NTRIP_HOST       "vps.example.com"
#define NTRIP_PORT       2101
#define NTRIP_MOUNTPOINT "/YOUR_MOUNT"
#define NTRIP_PASSWORD   "source_password"
```

### 2. ビルド

```bash
# arduino-pico コア インストール（初回のみ）
arduino-cli core install rp2040:rp2040

# コンパイル
arduino-cli compile --fqbn rp2040:rp2040:rpipicow ntrip_server/

# 書き込み（Pico W を BOOTSEL モードで接続後）
arduino-cli upload --fqbn rp2040:rp2040:rpipicow -p /dev/ttyACM0 ntrip_server/
```

### 3. シリアルモニタで確認

```
[boot] ntrip_server starting
[UART] Serial1 ready at 115200 bps
[WiFi] connecting to your_ssid
[WiFi] connected, IP=192.168.1.xxx
[TCP] connecting to vps.example.com:2101
[TCP] connected
[NTRIP] handshake OK
[stream] started
[stat] sent=12345 B, buf=0 B
```

## LED ステータス

| 状態 | LED |
|------|-----|
| WiFi 接続待ち | 500ms 点滅 |
| NTRIP 接続待ち | 100ms 点滅 |
| ストリーミング中 | 点灯（10秒ごとに短く消灯） |
| エラー | 500ms 点滅 |

## リングバッファ

RING_BUF_SIZE = 4096 バイト（config.h で変更可）。
バッファ溢れ時は古いデータを破棄（RTCM3 メッセージ単位での整合性は持たない）。
F9P の RTCM3 出力レートを下げるか RING_BUF_SIZE を増やして対処。

## 依存ライブラリ

- [arduino-pico](https://github.com/earlephilhower/arduino-pico) — rp2040:rp2040 コア
- WiFi.h — arduino-pico 組み込み

外部ライブラリ不要。

## ntripcaster 設定（VPS 側）

ntripcaster.conf にマウントポイントを追加:

```
# encoder_password は SOURCE ハンドシェイクで使うパスワード（全ソース共通）
encoder_password source_password

# マウントポイント行（認証不要なら末尾のユーザ列なし）
/RTCM32_F9P
```

config.h の `NTRIP_PASSWORD` を ntripcaster.conf の `encoder_password` に合わせること。

## 制限事項

- RTCM3 メッセージのパースなし（バイトパススルー）
- NTRIP v1 のみ対応（v2 なし）
- TCP 送信エラー時にリングバッファ内のデータは破棄される
