# ntrip-pico — Pico W NTRIP v1 Source Server

u-blox F9P 基準局の RTCM3 データを WiFi 経由で ntripcaster に送るメディアコンバータ。

## アーキテクチャ

```mermaid
flowchart TD

subgraph group_firmware["Firmware"]
  node_sketch["Pico W app<br/>Arduino sketch<br/>[ntrip_server.ino]"]
  node_buf["Ring buffer<br/>4 KB buffer"]
  node_tcp["TCP client<br/>socket egress"]
  node_handshake["NTRIP v1<br/>source handshake"]
end

subgraph group_hardware["Hardware I/O"]
  node_uart["Serial1<br/>UART ingest"]
  node_wifi["Wi-Fi<br/>network connect"]
end

subgraph group_external["External services"]
  node_f9p(("F9P<br/>GNSS receiver"))
  node_caster[("ntripcaster<br/>NTRIP caster")]
end

subgraph group_ops["Ops & config"]
  node_cfg["Config<br/>settings header<br/>[config.h]"]
  node_status{{"Status<br/>logs and LEDs"}}
end

node_f9p -->|"RTCM3 bytes"| node_uart
node_uart -->|"ingest"| node_buf
node_buf -->|"forward"| node_tcp
node_sketch -->|"controls"| node_uart
node_sketch -->|"connects"| node_wifi
node_wifi -->|"enables"| node_tcp
node_tcp -->|"starts"| node_handshake
node_handshake -->|"SOURCE / ICY"| node_caster
node_cfg -.->|"SSID / password"| node_wifi
node_cfg -.->|"host / port / mount"| node_handshake
node_cfg -.->|"password match"| node_caster
node_sketch -->|"reports"| node_status
node_sketch -->|"sizes"| node_buf
node_sketch -->|"streams"| node_tcp

click node_sketch "https://github.com/yasunorioi/ntrip-pico/blob/master/ntrip_server/ntrip_server.ino"
click node_cfg "https://github.com/yasunorioi/ntrip-pico/blob/master/ntrip_server/config.h"

classDef toneNeutral fill:#f8fafc,stroke:#334155,stroke-width:1.5px,color:#0f172a
classDef toneBlue fill:#dbeafe,stroke:#2563eb,stroke-width:1.5px,color:#172554
classDef toneAmber fill:#fef3c7,stroke:#d97706,stroke-width:1.5px,color:#78350f
classDef toneMint fill:#dcfce7,stroke:#16a34a,stroke-width:1.5px,color:#14532d
classDef toneRose fill:#ffe4e6,stroke:#e11d48,stroke-width:1.5px,color:#881337
classDef toneIndigo fill:#e0e7ff,stroke:#4f46e5,stroke-width:1.5px,color:#312e81
classDef toneTeal fill:#ccfbf1,stroke:#0f766e,stroke-width:1.5px,color:#134e4a
class node_sketch,node_buf,node_tcp,node_handshake toneBlue
class node_uart,node_wifi toneAmber
class node_f9p,node_caster toneMint
class node_cfg,node_status toneRose
```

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
