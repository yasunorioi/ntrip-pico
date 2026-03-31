/*
 * ntrip_server.ino — Pico W NTRIP v1 Source Server
 *
 * F9P (Serial1 115200bps) のRTCM3バイナリをリングバッファ経由で
 * ntripcaster に TCP ストリーミング転送するメディアコンバータ。
 *
 * NTRIP v1 SOURCE ハンドシェイク:
 *   Pico → caster: "SOURCE <password> <mountpoint>\r\n"
 *                   "Source-Agent: NTRIP <agent>\r\n"
 *                   "\r\n"
 *   caster → Pico: "ICY 200 OK\r\n"
 *   その後: RTCM3 バイト列を送信し続ける
 *
 * ビルド: arduino-cli compile --fqbn rp2040:rp2040:rpipicow ntrip_server
 *
 * ⚠️ printf/sprintf 禁止。Serial.print / snprintf のみ使用。
 */

#include <Arduino.h>
#include <WiFi.h>
#include "config.h"

// ============================================================
// 状態機械
// ============================================================
enum State {
    S_WIFI_CONNECTING,
    S_TCP_CONNECTING,
    S_NTRIP_HANDSHAKE,
    S_STREAMING,
    S_ERROR
};

static State state = S_WIFI_CONNECTING;

// ============================================================
// リングバッファ（UART受信用）
// ============================================================
static uint8_t  ring_buf[RING_BUF_SIZE];
static uint16_t ring_head = 0;   // 書き込み位置
static uint16_t ring_tail = 0;   // 読み出し位置

static inline uint16_t ring_next(uint16_t idx) {
    return (idx + 1) & (RING_BUF_SIZE - 1);
}

static inline bool ring_empty() {
    return ring_head == ring_tail;
}

static inline bool ring_full() {
    return ring_next(ring_head) == ring_tail;
}

// バイト書き込み。溢れた場合は古いデータを捨てる（tail を進める）
static void ring_push(uint8_t b) {
    if (ring_full()) {
        ring_tail = ring_next(ring_tail);  // 古いデータを捨てる
    }
    ring_buf[ring_head] = b;
    ring_head = ring_next(ring_head);
}

// バイト読み出し。呼び出し前に ring_empty() 確認必須
static uint8_t ring_pop() {
    uint8_t b = ring_buf[ring_tail];
    ring_tail = ring_next(ring_tail);
    return b;
}

// 現在のバイト数（近似）
static uint16_t ring_count() {
    return (ring_head - ring_tail) & (RING_BUF_SIZE - 1);
}

// ============================================================
// WiFiClient
// ============================================================
static WiFiClient client;

// ============================================================
// LED ステータス
// ============================================================
static unsigned long led_last_toggle = 0;
static bool led_state = false;

static void led_blink(unsigned long interval_ms) {
    unsigned long now = millis();
    if (now - led_last_toggle >= interval_ms) {
        led_state = !led_state;
        digitalWrite(LED_BUILTIN, led_state ? HIGH : LOW);
        led_last_toggle = now;
    }
}

static void led_on() {
    led_state = true;
    digitalWrite(LED_BUILTIN, HIGH);
}

static void led_off() {
    led_state = false;
    digitalWrite(LED_BUILTIN, LOW);
}

// ============================================================
// 統計カウンタ
// ============================================================
static unsigned long bytes_sent = 0;
static unsigned long last_stat_ms = 0;

// ============================================================
// NTRIP SOURCE ハンドシェイク送信
// ============================================================
static bool send_ntrip_request() {
    char buf[256];
    int n;

    // "SOURCE password /mountpoint\r\n"
    n = snprintf(buf, sizeof(buf),
                 "SOURCE %s %s\r\n",
                 NTRIP_PASSWORD,
                 NTRIP_MOUNTPOINT);
    if (n <= 0 || n >= (int)sizeof(buf)) return false;
    if (client.write((uint8_t *)buf, n) != (size_t)n) return false;

    // "Source-Agent: NTRIP <agent>\r\n"
    n = snprintf(buf, sizeof(buf),
                 "Source-Agent: NTRIP %s\r\n",
                 NTRIP_AGENT);
    if (n <= 0 || n >= (int)sizeof(buf)) return false;
    if (client.write((uint8_t *)buf, n) != (size_t)n) return false;

    // 空行 "\r\n"
    if (client.write((uint8_t *)"\r\n", 2) != 2) return false;

    return true;
}

// ============================================================
// NTRIP レスポンス読み取り（"ICY 200 OK" 確認）
// ============================================================
// タイムアウト付きで1行読み取り
static bool read_response_line(char *buf, int buf_size, unsigned long timeout_ms) {
    int idx = 0;
    unsigned long start = millis();
    while (millis() - start < timeout_ms) {
        if (client.available()) {
            char c = (char)client.read();
            if (c == '\n') {
                buf[idx] = '\0';
                return true;
            }
            if (c != '\r' && idx < buf_size - 1) {
                buf[idx++] = c;
            }
        }
        delay(1);
    }
    buf[idx] = '\0';
    return false;  // timeout
}

static bool check_ntrip_response() {
    char line[128];
    if (!read_response_line(line, sizeof(line), 5000)) {
        Serial.println("[NTRIP] response timeout");
        return false;
    }
    // "ICY 200 OK" を先頭一致で確認
    if (strncmp(line, "ICY 200 OK", 10) == 0) {
        Serial.println("[NTRIP] handshake OK");
        return true;
    }
    Serial.print("[NTRIP] unexpected response: ");
    Serial.println(line);
    return false;
}

// ============================================================
// WiFi 接続
// ============================================================
static bool connect_wifi() {
    Serial.print("[WiFi] connecting to ");
    Serial.println(WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    for (int i = 0; i < WIFI_CONNECT_TIMEOUT_LOOPS; i++) {
        if (WiFi.status() == WL_CONNECTED) {
            Serial.print("[WiFi] connected, IP=");
            Serial.println(WiFi.localIP());
            return true;
        }
        led_blink(LED_BLINK_WIFI_MS);
        delay(500);
    }
    Serial.println("[WiFi] connection timeout");
    return false;
}

// ============================================================
// TCP + NTRIP 接続
// ============================================================
static bool connect_ntrip() {
    Serial.print("[TCP] connecting to ");
    Serial.print(NTRIP_HOST);
    Serial.print(":");
    Serial.println(NTRIP_PORT);

    if (!client.connect(NTRIP_HOST, NTRIP_PORT)) {
        Serial.println("[TCP] connection failed");
        return false;
    }
    Serial.println("[TCP] connected");

    if (!send_ntrip_request()) {
        Serial.println("[NTRIP] failed to send request");
        client.stop();
        return false;
    }

    if (!check_ntrip_response()) {
        client.stop();
        return false;
    }

    return true;
}

// ============================================================
// setup / loop
// ============================================================
void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println("[boot] ntrip_server starting");

    pinMode(LED_BUILTIN, OUTPUT);
    led_off();

    // F9P UART 初期化
    Serial1.begin(F9P_BAUD);
    Serial.print("[UART] Serial1 ready at ");
    Serial.print(F9P_BAUD);
    Serial.println(" bps");
}

void loop() {
    unsigned long now = millis();

    // ── UART → リングバッファ（全状態で実行）──────────────────
    while (Serial1.available()) {
        ring_push((uint8_t)Serial1.read());
    }

    // ── 状態機械 ──────────────────────────────────────────────
    switch (state) {

    case S_WIFI_CONNECTING:
        led_blink(LED_BLINK_WIFI_MS);
        if (WiFi.status() == WL_CONNECTED) {
            Serial.println("[WiFi] already connected");
            state = S_TCP_CONNECTING;
            break;
        }
        if (connect_wifi()) {
            state = S_TCP_CONNECTING;
        } else {
            Serial.print("[WiFi] retry in ");
            Serial.print(WIFI_RETRY_DELAY_MS);
            Serial.println(" ms");
            delay(WIFI_RETRY_DELAY_MS);
        }
        break;

    case S_TCP_CONNECTING:
        led_blink(LED_BLINK_NTRIP_MS);
        if (connect_ntrip()) {
            state = S_STREAMING;
            bytes_sent = 0;
            last_stat_ms = now;
            Serial.println("[stream] started");
            led_on();
        } else {
            delay(RECONNECT_DELAY_MS);
        }
        break;

    case S_NTRIP_HANDSHAKE:
        // connect_ntrip() 内で完結するため通常ここには来ない
        state = S_TCP_CONNECTING;
        break;

    case S_STREAMING:
        // WiFi 断検知
        if (WiFi.status() != WL_CONNECTED) {
            Serial.println("[WiFi] disconnected");
            client.stop();
            state = S_WIFI_CONNECTING;
            led_off();
            break;
        }

        // TCP 断検知
        if (!client.connected()) {
            Serial.println("[TCP] disconnected");
            client.stop();
            state = S_TCP_CONNECTING;
            led_off();
            break;
        }

        // リングバッファ → TCP 送信
        if (!ring_empty()) {
            // チャンクを temp バッファに集めてから write
            uint8_t tmp[TCP_SEND_CHUNK];
            uint16_t n = 0;
            while (n < TCP_SEND_CHUNK && !ring_empty()) {
                tmp[n++] = ring_pop();
            }
            size_t written = client.write(tmp, n);
            bytes_sent += written;

            if (written != n) {
                // 送信失敗 → 切断して再接続
                Serial.println("[TCP] write error, reconnecting");
                client.stop();
                state = S_TCP_CONNECTING;
                led_off();
                break;
            }
        }

        // 定期ステータス表示（10秒ごと）と LED ハートビート
        if (now - last_stat_ms >= 10000) {
            char buf[64];
            snprintf(buf, sizeof(buf),
                     "[stat] sent=%lu B, buf=%u B",
                     bytes_sent, ring_count());
            Serial.println(buf);
            last_stat_ms = now;
            // ハートビート点滅（100ms）
            led_off();
            delay(100);
            led_on();
        }
        break;

    case S_ERROR:
        led_blink(LED_BLINK_WIFI_MS);
        delay(RECONNECT_DELAY_MS);
        state = S_WIFI_CONNECTING;
        break;
    }
}
