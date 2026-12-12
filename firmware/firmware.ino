/**
 * Orchestra Wireless LED Control — Node Firmware
 * Version 2.8.0
 *
 * Hardware : RF-Nano (ATmega328P + NRF24L01+)
 * LEDs     : WS2812B x10 per node
 *
 * Protocol : node_packet_v1  —  32-byte unicast radio frame
 *   [ dst_addr(1) | frame_id(1) | rgb[30] ]
 * Display sync : broadcast packet ending each gateway burst
 *   [ 0xFF | seq(1) | 'S' 'Y' 'N' 'C' | 0... ]
 *   While SYNC packets are being received, a new frame is kept pending and
 *   shown on the next SYNC, so that all nodes change at the same time.
 *
 * Radio channel (firmware >= 2.7): the node boots on the channel stored in
 * EEPROM (home channel if none) and follows the gateway announcements:
 *   SWITCH  [ 0xFF | seq | 'C' 'H' 'A' 'N' | 'S' | ch | rate | 0 | delay(2) | check ]
 *           change channel in `delay` ms, with every other node
 *   BEACON  [ 0xFF | seq | 'C' 'H' 'A' 'N' | 'B' | ch | rate | flags | 0 0 | check ]
 *           the working channel, every second on it and on the home channel;
 *           flags bit 0 = confirmed by the operator → stored in EEPROM
 * A node that hears nothing for LOST_MS alternates between the home channel
 * and its stored channel until it hears the gateway again: whatever the
 * gateway did meanwhile, the beacon on the home channel brings it back.
 *
 * Radio survey (firmware >= 2.8): the gateway measures the link on other
 * channels / data rates / power levels:
 *   PROBE   [ 0xFF | seq | 'C' 'H' 'A' 'N' | 'P' | ch | rate | 0 | delay(2) | check
 *             | dwell(2) | check2 ]
 *           move to ch/rate in `delay` ms for `dwell` ms, then come back on
 *           the channel in use (whatever was heard meanwhile: no hunting)
 *   TEST    [ 0xFF | seq | 'T' 'E' 'S' 'T' | test_id | 0... ]
 *           counted per test_id (and how many came above -64 dBm, RPD)
 *   A SYNC poll with rgb[6] = 'T' asks for the counters of the last test
 *   instead of the usual reply (same 10-byte size).
 *
 * Radio CRC handles integrity — no software CRC needed.
 *
 * Libraries (arduino-cli lib install):
 *   FastLED
 *   RF24
 */

#include <Arduino.h>
#include <SPI.h>
#include <RF24.h>
#include <FastLED.h>
#include <EEPROM.h>

// ============================================================
//  Identity
// ============================================================
#define APP_NAME    "Orchestra-Node"
#define APP_VERSION "2.8.0"
#define APP_VERSION_BYTE 0x28   // reported in uplink replies (major << 4 | minor)

// ============================================================
//  Pin assignments  (RF-Nano: CE=D10, CSN=D9, SPI=D11-13)
// ============================================================
#define PIN_LED_DATA    A0  // WS2812B data — isolated on analog side

#define PIN_TEST_MODE   2   // jumper to GND → test mode

#define PIN_ADDR_BIT0   3   // address jumpers, active LOW + pull-up
#define PIN_ADDR_BIT1   4
#define PIN_ADDR_BIT2   5
#define PIN_ADDR_BIT3   6
#define PIN_ADDR_BIT4   7
#define PIN_ADDR_BIT5   8   // MSB — gives addresses 0-63

#define RF_CE_PIN       10
#define RF_CSN_PIN      9

// ============================================================
//  LED
// ============================================================
#define NUM_LEDS        10
#define LED_TYPE        WS2812B
#define COLOR_ORDER     GRB

// ============================================================
//  Radio
// ============================================================
static const uint64_t PIPE_ADDR      = 0xE8E8F0F0E1LL;
// Home channel: where the node looks for the gateway beacon when it is lost.
// Fixed at build time with the data rate below; the gateway radio.home_channel
// / radio.home_data_rate must match.
#ifndef RADIO_CHANNEL
#define RADIO_CHANNEL                  76
#endif
#define RADIO_PAYLOAD_SIZE             32   // == sizeof(node_packet_v1)

// Data rate, set at build time (make RADIO_RATE_KBPS=250|1000|2000); must
// match the gateway "data_rate". 250 kbps gives more range but every packet
// takes ~1.3 ms on air instead of ~0.33 ms.
#ifndef RADIO_RATE_KBPS
#define RADIO_RATE_KBPS 1000
#endif
// Rate codes used on air and in EEPROM (same as the gateway radio_rate_t)
#define RATE_250K 0
#define RATE_1M   1
#define RATE_2M   2
#if RADIO_RATE_KBPS == 250
  #define HOME_RATE  RATE_250K
#elif RADIO_RATE_KBPS == 2000
  #define HOME_RATE  RATE_2M
#elif RADIO_RATE_KBPS == 1000
  #define HOME_RATE  RATE_1M
#else
  #error "RADIO_RATE_KBPS must be 250, 1000 or 2000"
#endif

// ============================================================
//  Packet structure  (must be exactly RADIO_PAYLOAD_SIZE bytes)
// ============================================================
struct __attribute__((packed)) node_packet_v1 {
    uint8_t dst_addr;   /* 1-63, 0 forbidden */
    uint8_t frame_id;   /* wrapping counter incremented by gateway */
    uint8_t rgb[30];    /* 10 LED × 3 bytes (R, G, B) */
};

static_assert(sizeof(node_packet_v1) == RADIO_PAYLOAD_SIZE,
              "node_packet_v1 must be exactly 32 bytes");

#define SYNC_ADDR       0xFF
static const uint8_t SYNC_MAGIC[4] = { 'S', 'Y', 'N', 'C' };
// SYNC payload after the magic: poll request (gateway >= 1.9). The gateway
// puts it in the last SYNC of a burst, then listens for the reply.
#define SYNC_POLL_ADDR  4       // rgb[4]: address of the node asked to reply (0 = none)
#define SYNC_POLL_TOKEN 5       // rgb[5]: request number, echoed in the reply

// Channel announcements (gateway >= 1.12), same broadcast address as SYNC
static const uint8_t CHAN_MAGIC[4] = { 'C', 'H', 'A', 'N' };
#define CHAN_TYPE       4       // 'S' switch | 'B' beacon
#define CHAN_CHANNEL    5
#define CHAN_RATE       6       // RATE_*
#define CHAN_FLAGS      7
#define CHAN_DELAY      8       // switch: ms until the change (uint16 LE)
#define CHAN_CHECK      10      // ~(sum of bytes 4..9)
#define CHAN_CONFIRMED  0x01    // beacon flag: store the channel in EEPROM
#define CHAN_DWELL      11      // probe: ms on the probed channel (uint16 LE)
#define CHAN_CHECK2     13      // probe: ~(byte 11 + byte 12)
#define SYNC_POLL_KIND  6       // rgb[6]: 'T' = reply with the test counters

// Survey test packets (gateway >= 1.13), same broadcast address as SYNC
static const uint8_t TEST_MAGIC[4] = { 'T', 'E', 'S', 'T' };
#define TEST_ID         4       // rgb[4]: test number, counters restart on a new one
#define CHAN_MAX        83      // top of the 2.4 GHz ISM band (2483 MHz)

// Channel record in EEPROM: two 5-byte records (addresses 0 and 8); the
// newest valid one wins, a write always goes to the other slot: a power cut
// while writing leaves the previous record intact.
#define CHAN_REC_MAGIC  0xC7
struct ChanRec { uint8_t magic, seq, ch, rate, check; };

// ============================================================
//  Uplink reply  (node -> gateway, only when polled)
// ============================================================
static const uint64_t REPLY_ADDR = 0xE8E8F0F0D2LL;   // gateway listens here
struct __attribute__((packed)) node_reply_v1 {
    uint8_t  magic;       /* 'R' */
    uint8_t  addr;        /* replying node */
    uint8_t  token;       /* SYNC_POLL_TOKEN of the request */
    uint8_t  fw;          /* APP_VERSION_BYTE */
    uint16_t rx_frames;   /* frames accepted since boot (wrapping) */
    uint16_t lost_frames; /* frames missed since boot, from frame_id gaps (wrapping) */
    uint16_t react_us;    /* SYNC read -> reply loaded, for the latency budget */
};
#define REPLY_SIZE  sizeof(node_reply_v1)
// Survey reply: counters of the last test (same size as node_reply_v1)
struct __attribute__((packed)) node_test_reply {
    uint8_t  magic;       /* 'T' */
    uint8_t  addr;
    uint8_t  token;
    uint8_t  fw;
    uint8_t  test_id;     /* test the counters belong to */
    uint8_t  pad;
    uint16_t test_rx;     /* TEST packets received */
    uint16_t test_rpd;    /* ... of which above -64 dBm (RPD) */
};
static_assert(sizeof(node_test_reply) == sizeof(node_reply_v1),
              "both replies must have the same size");
// Wait after reading the poll before transmitting, so that the gateway has
// switched to receive mode (make REPLY_DELAY_US=...)
#ifndef REPLY_DELAY_US
#define REPLY_DELAY_US 300
#endif

// ============================================================
//  Timing
// ============================================================
#define RX_TIMEOUT_MS   2000UL
#define STATS_INTERVAL  10000UL
#ifndef STATS_ENABLED
#define STATS_ENABLED   1       // periodic statistics report (make STATS=0 to disable)
#endif
#define TEST_CHASE_MS   100UL
#define TEST_HUE_STEP   32      // hue increment per lap (256 = full wheel)
#define TEST_TAIL_FADE  160     // tail fade per step (255 = no tail, lower = longer)
#define SYNC_MODE_MS    3000UL  // sync mode stays on this long after the last SYNC
                                // (the gateway sends a keepalive SYNC every second)
// Show a pending frame anyway if no SYNC comes. Must exceed the longest
// gateway burst: 60 nodes x 2 copies + 3 SYNC = 123 packets, i.e. ~44 ms at
// 1 Mbps and ~175 ms at 250 kbps (follows the data rate in use).
#define SYNC_FALLBACK_250K_MS 400UL
#define SYNC_FALLBACK_MS      150UL
// Lost gateway: silence before hunting (the gateway sends at least a
// keepalive SYNC every second), then time spent on each candidate channel
// (the beacon comes every second)
#define LOST_MS         4000UL
#define HUNT_DWELL_MS   2500UL

// ============================================================
//  Globals
// ============================================================
RF24  radio(RF_CE_PIN, RF_CSN_PIN);
CRGB  leds[NUM_LEDS];

uint8_t  my_address  = 0;
bool     test_mode   = false;
bool     leds_on     = false;

unsigned long last_valid_rx  = 0;
unsigned long last_stats_ts  = 0;

// frame_id dedup state
uint8_t  last_frame_id = 0;
bool     first_frame   = true;

// A frame_id at most this far behind the last one is a late packet; further
// back means the gateway restarted (counter reset) and we resynchronise.
// Packets are never reordered on a single radio link, so the window is small.
#define LATE_WINDOW     4

// Display sync state
uint8_t       pending_rgb[30];
bool          pending        = false;   // frame received, waiting for SYNC
unsigned long pending_since  = 0;
bool          sync_seen      = false;
unsigned long last_sync_ms   = 0;

// Radio channel state
uint8_t       cur_ch, cur_rate;            // tuned now
uint8_t       st_ch, st_rate;              // stored in EEPROM (home if none)
uint8_t       st_seq  = 0;                 // A/B record sequence
uint8_t       st_slot = 1;                 // slot of the newest record
unsigned long last_any_rx  = 0;            // any packet, whoever it is for
bool          hunting      = false;
bool          sw_pending   = false;        // announced switch
unsigned long sw_at;
uint8_t       sw_ch, sw_rate;
unsigned long sync_fallback_ms = SYNC_FALLBACK_MS;
bool          probing      = false;        // survey probe on another channel
unsigned long probe_until;
uint32_t      probe_dwell;
uint8_t       probe_ret_ch, probe_ret_rate;
bool          pr_pending   = false;        // probe announced, not started yet
unsigned long pr_at;
uint8_t       pr_ch, pr_rate;
uint8_t       t_id = 0;                    // survey test counters
uint16_t      t_rx = 0, t_rpd = 0;

bool sync_mode() {
    return sync_seen && (millis() - last_sync_ms < SYNC_MODE_MS);
}

const __FlashStringHelper *rate_str(uint8_t r) {
    return r == RATE_250K ? F("250 kbps") : r == RATE_2M ? F("2 Mbps") : F("1 Mbps");
}

// ============================================================
//  Radio statistics
// ============================================================
struct RadioStats {
    uint32_t rx_total;       // all payloads pulled from radio FIFO
    uint32_t rx_accepted;    // new frames applied to LEDs
    uint32_t rx_duplicate;   // same frame_id as previous
    uint32_t rx_late;        // frame_id older than previous
    uint32_t rx_wrong_addr;  // dst_addr != my_address
    uint32_t frames_lost;    // estimated missed frames (frame_id gaps)
    uint32_t sync_rx;        // SYNC packets received
    uint32_t sync_fallback;  // pending frames shown without SYNC (timeout)
    uint32_t rx_fifo_full;   // RX FIFO found full (3 payloads): packets may have been dropped
    uint32_t replies;        // uplink replies sent
    uint16_t beacons;        // channel beacons received
    uint16_t switches;       // announced channel switches received
    uint16_t hunts;          // channel changes while looking for the gateway
    uint16_t stores;         // channel stored in EEPROM
    uint16_t probes;         // survey probes (other channel / data rate)
};

static RadioStats stats;

// Cumulative counters for the uplink (never reset by the statistics report)
static uint16_t up_rx_frames   = 0;
static uint16_t up_lost_frames = 0;

void stats_reset() {
    memset(&stats, 0, sizeof(stats));
}

static void print_uptime(uint32_t ms) {
    uint32_t s  = ms / 1000UL;
    uint32_t m  = s / 60; s %= 60;
    uint32_t h  = m / 60; m %= 60;
    if (h < 10) Serial.print('0'); Serial.print(h); Serial.print(':');
    if (m < 10) Serial.print('0'); Serial.print(m); Serial.print(':');
    if (s < 10) Serial.print('0'); Serial.print(s);
}

// Statistics are printed one line per loop() pass, and only when the serial
// TX buffer has room for the whole line: printing never blocks. A blocking
// print of the ~450-character report stalled the loop for ~12 ms, long
// enough for the 3-payload radio RX FIFO to overflow (rx_fifo_full).
#define STATS_LINE_MAX  64      // longest report line, with margin
#define STATS_IDLE      0xFF

static RadioStats stats_snap;             // values frozen at report start
static uint32_t   stats_snap_ms;
static bool       stats_snap_sync;
static uint8_t    stats_line = STATS_IDLE;

void stats_begin() {
    stats_snap      = stats;
    stats_snap_ms   = millis();
    stats_snap_sync = sync_mode();
    stats_line      = 0;
}

void stats_step() {
    if (stats_line == STATS_IDLE || Serial.availableForWrite() < STATS_LINE_MAX)
        return;
    const RadioStats &st = stats_snap;
    switch (stats_line++) {
    case 0:  Serial.println(F("============================")); break;
    case 1:  Serial.print(F("  " APP_NAME " v" APP_VERSION "  uptime: "));
             print_uptime(stats_snap_ms); Serial.println(); break;
    case 2:  Serial.print(F("  addr: "));    Serial.print(my_address);
             Serial.print(F("  mode: "));    Serial.print(test_mode ? F("TEST") : F("normal"));
             Serial.print(F("  ch: "));      Serial.print(cur_ch);
             Serial.print(F("  rate: "));    Serial.println(rate_str(cur_rate)); break;
    case 3:  Serial.println(F("----------------------------")); break;
    case 4:  Serial.print(F("  rx_total       : ")); Serial.println(st.rx_total); break;
    case 5:  Serial.print(F("  rx_wrong_addr  : ")); Serial.println(st.rx_wrong_addr); break;
    case 6:  Serial.print(F("  rx_for_us      : "));
             Serial.println(st.rx_accepted + st.rx_duplicate + st.rx_late); break;
    case 7:  Serial.print(F("    accepted      : ")); Serial.println(st.rx_accepted); break;
    case 8:  Serial.print(F("    duplicate     : ")); Serial.println(st.rx_duplicate); break;
    case 9:  Serial.print(F("    late          : ")); Serial.println(st.rx_late); break;
    case 10: Serial.print(F("  frames_lost    : ")); Serial.println(st.frames_lost); break;
    case 11: Serial.print(F("  sync_rx        : ")); Serial.print(st.sync_rx);
             Serial.println(stats_snap_sync ? F("  (sync mode)") : F("  (immediate)")); break;
    case 12: Serial.print(F("  sync_fallback  : ")); Serial.println(st.sync_fallback); break;
    case 13: Serial.print(F("  rx_fifo_full   : ")); Serial.println(st.rx_fifo_full); break;
    case 14: Serial.print(F("  replies        : ")); Serial.println(st.replies); break;
    case 15: Serial.print(F("  home ch "));       Serial.print(RADIO_CHANNEL);
             Serial.print(F(" / stored ch "));   Serial.print(st_ch);
             Serial.print(F(" ")); Serial.print(rate_str(st_rate));
             Serial.println(hunting ? F("  (hunting)") : F("")); break;
    case 16: Serial.print(F("  beacons "));      Serial.print(st.beacons);
             Serial.print(F(" switches "));      Serial.print(st.switches);
             Serial.print(F(" hunts "));         Serial.print(st.hunts);
             Serial.print(F(" stores "));        Serial.println(st.stores); break;
    case 17: Serial.print(F("  probes "));       Serial.print(st.probes);
             Serial.print(F(" last test "));     Serial.print(t_id);
             Serial.print(F(": rx "));           Serial.print(t_rx);
             Serial.print(F(" rpd "));           Serial.println(t_rpd); break;
    case 18: Serial.println(F("============================")); break;
    default: stats_line = STATS_IDLE; break;
    }
}

// ============================================================
//  Jumper helpers
// ============================================================
uint8_t read_address() {
    uint8_t a = 0;
    if (!digitalRead(PIN_ADDR_BIT0)) a |= (1 << 0);
    if (!digitalRead(PIN_ADDR_BIT1)) a |= (1 << 1);
    if (!digitalRead(PIN_ADDR_BIT2)) a |= (1 << 2);
    if (!digitalRead(PIN_ADDR_BIT3)) a |= (1 << 3);
    if (!digitalRead(PIN_ADDR_BIT4)) a |= (1 << 4);
    if (!digitalRead(PIN_ADDR_BIT5)) a |= (1 << 5);
    return a;
}

bool read_test_mode() { return !digitalRead(PIN_TEST_MODE); }

// ============================================================
//  LED helpers
// ============================================================
void leds_blank() {
    fill_solid(leds, NUM_LEDS, CRGB::Black);
    FastLED.show();
    leds_on = false;
}

void leds_apply(const uint8_t *rgb) {
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        leds[i].r = rgb[i * 3];
        leds[i].g = rgb[i * 3 + 1];
        leds[i].b = rgb[i * 3 + 2];
    }
    FastLED.show();
    leds_on = true;
}

// Chase with a fading tail; the hue shifts by TEST_HUE_STEP at each lap
// so every pass shows a new color (full rainbow cycle in ~8 laps).
void do_test_chase() {
    static uint8_t        pos = 0;
    static uint8_t        hue = HUE_BLUE;
    static unsigned long  ts  = 0;
    if (millis() - ts < TEST_CHASE_MS) return;
    fadeToBlackBy(leds, NUM_LEDS, TEST_TAIL_FADE);
    leds[pos] = CHSV(hue, 255, 255);
    FastLED.show();
    if (++pos >= NUM_LEDS) {
        pos  = 0;
        hue += TEST_HUE_STEP;
    }
    ts = millis();
}

// ============================================================
//  Uplink reply
// ============================================================
void send_reply(uint8_t token, uint8_t kind, unsigned long t0) {
    node_reply_v1 r;
    r.magic       = 'R';
    r.addr        = my_address;
    r.token       = token;
    r.fw          = APP_VERSION_BYTE;
    r.rx_frames   = up_rx_frames;
    r.lost_frames = up_lost_frames;
    if (kind == 'T') {
        node_test_reply *t = (node_test_reply *)&r;
        t->magic    = 'T';
        t->test_id  = t_id;
        t->pad      = 0;
        t->test_rx  = t_rx;
        t->test_rpd = t_rpd;
    }

    long wait = (long)REPLY_DELAY_US - (long)(micros() - t0);
    if (wait > 0) delayMicroseconds((unsigned int)wait);
    if (kind != 'T') r.react_us = (uint16_t)(micros() - t0);

    radio.stopListening();
    radio.setPayloadSize(REPLY_SIZE);
    radio.openWritingPipe(REPLY_ADDR);
    radio.write(&r, REPLY_SIZE);              // no auto-ACK: returns once sent
    radio.setPayloadSize(RADIO_PAYLOAD_SIZE);
    radio.startListening();
    stats.replies++;
}

// ============================================================
//  Radio channel: tuning, EEPROM (A/B records), announcements
// ============================================================
void radio_tune(uint8_t ch, uint8_t rate) {
    radio.stopListening();
    radio.setChannel(ch);
    radio.setDataRate(rate == RATE_250K ? RF24_250KBPS :
                      rate == RATE_2M   ? RF24_2MBPS   : RF24_1MBPS);
    radio.flush_rx();
    radio.startListening();
    cur_ch           = ch;
    cur_rate         = rate;
    sync_fallback_ms = rate == RATE_250K ? SYNC_FALLBACK_250K_MS : SYNC_FALLBACK_MS;
    last_any_rx      = millis();
}

static uint8_t rec_check(const ChanRec &r) {
    return (uint8_t)~(r.magic + r.seq + r.ch + r.rate);
}
static bool rec_valid(const ChanRec &r) {
    return r.magic == CHAN_REC_MAGIC && r.ch <= CHAN_MAX && r.rate <= RATE_2M &&
           r.check == rec_check(r);
}

void chan_load() {
    ChanRec a, b;
    EEPROM.get(0, a);
    EEPROM.get(8, b);
    bool va = rec_valid(a), vb = rec_valid(b);
    st_ch   = RADIO_CHANNEL;
    st_rate = HOME_RATE;
    if (!va && !vb) return;
    bool use_b = vb && (!va || (int8_t)(b.seq - a.seq) > 0);
    const ChanRec &r = use_b ? b : a;
    st_ch   = r.ch;
    st_rate = r.rate;
    st_seq  = r.seq;
    st_slot = use_b ? 1 : 0;
}

void chan_store(uint8_t ch, uint8_t rate) {
    if (ch == st_ch && rate == st_rate) return;   // EEPROM wear: only on change
    ChanRec r;
    r.magic = CHAN_REC_MAGIC;
    r.seq   = st_seq + 1;
    r.ch    = ch;
    r.rate  = rate;
    r.check = rec_check(r);
    st_slot ^= 1;
    EEPROM.put(st_slot * 8, r);                    // ~17 ms, once per change
    st_ch   = ch;
    st_rate = rate;
    st_seq  = r.seq;
    stats.stores++;
    Serial.print(F("[INFO] Channel stored: ")); Serial.println(ch);
}

void handle_chan(const uint8_t *p) {
    uint8_t sum = 0;
    for (uint8_t i = CHAN_TYPE; i < CHAN_CHECK; i++) sum += p[i];
    uint8_t ch = p[CHAN_CHANNEL], rate = p[CHAN_RATE];
    if (p[CHAN_CHECK] != (uint8_t)~sum || ch > CHAN_MAX || rate > RATE_2M)
        return;
    if (p[CHAN_TYPE] == 'P') {
        // Survey probe: go and come back on our own, whatever happens there
        if (p[CHAN_CHECK2] != (uint8_t)~(uint8_t)(p[CHAN_DWELL] + p[CHAN_DWELL + 1]) ||
            probing)
            return;
        uint16_t delay_ms = p[CHAN_DELAY] | (uint16_t)p[CHAN_DELAY + 1] << 8;
        pr_pending  = true;
        pr_at       = millis() + delay_ms;
        pr_ch       = ch;
        pr_rate     = rate;
        probe_dwell = p[CHAN_DWELL] | (uint16_t)p[CHAN_DWELL + 1] << 8;
        return;
    }
    if (probing)
        return;   // the gateway is surveying: back to the normal channel later
    if (p[CHAN_TYPE] == 'S') {
        // Every copy restates the remaining time: the last one heard wins
        uint16_t delay_ms = p[CHAN_DELAY] | (uint16_t)p[CHAN_DELAY + 1] << 8;
        sw_pending = true;
        sw_at      = millis() + delay_ms;
        sw_ch      = ch;
        sw_rate    = rate;
        stats.switches++;
    } else if (p[CHAN_TYPE] == 'B') {
        stats.beacons++;
        if (ch != cur_ch || rate != cur_rate) {   // switch missed, or found on home
            radio_tune(ch, rate);
            Serial.print(F("[INFO] Beacon: channel ")); Serial.println(ch);
        }
        if (p[CHAN_FLAGS] & CHAN_CONFIRMED)
            chan_store(ch, rate);
    }
}

// ============================================================
//  Packet handler
// ============================================================
void handle_packet(const node_packet_v1 &pkt) {
    stats.rx_total++;

    // Display sync: show the pending frame now (all nodes at once)
    if (pkt.dst_addr == SYNC_ADDR &&
        memcmp(pkt.rgb, SYNC_MAGIC, sizeof(SYNC_MAGIC)) == 0) {
        stats.sync_rx++;
        sync_seen    = true;
        last_sync_ms = millis();
        unsigned long t0 = micros();
        if (pending) {
            pending = false;
            leds_apply(pending_rgb);
        }
        // Address 0 never transmits: it is the discreet way to disable a node
        if (my_address != 0 && pkt.rgb[SYNC_POLL_ADDR] == my_address)
            send_reply(pkt.rgb[SYNC_POLL_TOKEN], pkt.rgb[SYNC_POLL_KIND], t0);
        return;
    }
    if (pkt.dst_addr == SYNC_ADDR &&
        memcmp(pkt.rgb, TEST_MAGIC, sizeof(TEST_MAGIC)) == 0) {
        bool strong = radio.testRPD();   // latched for this packet
        if (pkt.rgb[TEST_ID] != t_id) {
            t_id  = pkt.rgb[TEST_ID];
            t_rx  = 0;
            t_rpd = 0;
        }
        t_rx++;
        if (strong) t_rpd++;
        return;
    }
    if (pkt.dst_addr == SYNC_ADDR &&
        memcmp(pkt.rgb, CHAN_MAGIC, sizeof(CHAN_MAGIC)) == 0) {
        handle_chan(pkt.rgb);
        return;
    }

    if (pkt.dst_addr != my_address || my_address == 0) {
        stats.rx_wrong_addr++;
        return;
    }

    if (!first_frame) {
        int8_t diff = (int8_t)(pkt.frame_id - last_frame_id);

        if (diff == 0) {
            stats.rx_duplicate++;
            return;
        }
        if (diff < 0 && diff >= -LATE_WINDOW) {
            stats.rx_late++;
            return;
        }
        // diff < -LATE_WINDOW → gateway restarted: accept and resync
        // diff > 1 → missed frames
        if (diff > 1 && diff <= 64) {
            stats.frames_lost += (uint32_t)(diff - 1);
            up_lost_frames    += (uint16_t)(diff - 1);
        }
    }

    first_frame   = false;
    last_frame_id = pkt.frame_id;
    stats.rx_accepted++;
    up_rx_frames++;
    last_valid_rx = millis();

    if (sync_mode()) {
        // Keep the latest frame; pending_since keeps the oldest arrival so
        // that the fallback still fires if SYNC packets keep being lost.
        memcpy(pending_rgb, pkt.rgb, sizeof(pending_rgb));
        if (!pending) {
            pending       = true;
            pending_since = millis();
        }
    } else {
        leds_apply(pkt.rgb);
    }
}

// ============================================================
//  Radio init
// ============================================================
bool radio_init() {
    if (!radio.begin()) return false;
    radio.setPALevel(RF24_PA_LOW);
    radio.setAutoAck(false);                  // broadcast, no ACK
    radio.setPayloadSize(RADIO_PAYLOAD_SIZE);
    radio.openReadingPipe(1, PIPE_ADDR);
    chan_load();
    radio_tune(st_ch, st_rate);               // last confirmed channel, else home
    return true;
}

// ============================================================
//  Setup
// ============================================================
void setup() {
    Serial.begin(115200);
    Serial.println();
    Serial.println(F(APP_NAME " v" APP_VERSION));
    Serial.println(F("------------------------------"));

    const uint8_t input_pins[] = {
        PIN_TEST_MODE,
        PIN_ADDR_BIT0, PIN_ADDR_BIT1, PIN_ADDR_BIT2,
        PIN_ADDR_BIT3, PIN_ADDR_BIT4, PIN_ADDR_BIT5,
    };
    for (uint8_t i = 0; i < sizeof(input_pins); i++)
        pinMode(input_pins[i], INPUT_PULLUP);

    my_address = read_address();
    test_mode  = read_test_mode();

    Serial.print(F("Node address : ")); Serial.println(my_address);
    Serial.print(F("Test mode    : ")); Serial.println(test_mode ? F("ON") : F("OFF"));

    FastLED.addLeds<LED_TYPE, PIN_LED_DATA, COLOR_ORDER>(leds, NUM_LEDS);
    leds_blank();

    if (!radio_init()) {
        Serial.println(F("[ERROR] Radio init failed — halting"));
        while (true) {
            fill_solid(leds, NUM_LEDS, CRGB::Red);
            FastLED.show();
            delay(300);
            leds_blank();
            delay(300);
        }
    }

    Serial.print(F("Radio OK — ch "));  Serial.print(cur_ch);
    Serial.print(F(" "));                Serial.print(rate_str(cur_rate));
    Serial.print(F(" (home ch "));       Serial.print(RADIO_CHANNEL);
    Serial.print(F(" "));                Serial.print(rate_str(HOME_RATE));
    Serial.println(F(")"));

    stats_reset();
    last_valid_rx = millis();
    last_stats_ts = millis();
}

// ============================================================
//  Main loop
// ============================================================
void loop() {
    // --- Re-read jumpers (immediate effect) ---
    uint8_t new_addr = read_address();
    bool    new_test = read_test_mode();

    if (new_addr != my_address) {
        my_address  = new_addr;
        first_frame = true;
        pending     = false;
        stats_reset();
        Serial.print(F("[INFO] Address -> ")); Serial.println(my_address);
        leds_blank();
    }

    if (new_test != test_mode) {
        test_mode = new_test;
        stats_reset();
        Serial.print(F("[INFO] Test mode -> "));
        Serial.println(test_mode ? F("ON") : F("OFF"));
        if (!test_mode) leds_blank();
    }

    // --- Test mode: chenillard, no radio processing ---
    if (test_mode) {
        do_test_chase();
        goto check_stats;
    }

    // --- Drain radio FIFO ---
    // A full RX FIFO means the loop was away long enough for the nRF24 to
    // drop any further packet (3 payloads = ~4 ms at 250 kbps).
    if (radio.rxFifoFull())
        stats.rx_fifo_full++;
    {
        uint8_t pipe;
        while (radio.available(&pipe)) {
            node_packet_v1 pkt;
            radio.read(&pkt, RADIO_PAYLOAD_SIZE);
            last_any_rx = millis();
            if (hunting) {
                hunting = false;
                Serial.print(F("[INFO] Gateway found on channel ")); Serial.println(cur_ch);
            }
            handle_packet(pkt);
        }
    }

    // --- Announced channel switch ---
    if (sw_pending && (long)(millis() - sw_at) >= 0) {
        sw_pending = false;
        if (!probing) radio_tune(sw_ch, sw_rate);
    }

    // --- Survey probe: start, then come back when the dwell is over ---
    if (pr_pending && (long)(millis() - pr_at) >= 0) {
        pr_pending     = false;
        probing        = true;
        probe_ret_ch   = cur_ch;
        probe_ret_rate = cur_rate;
        probe_until    = millis() + probe_dwell;
        sw_pending     = false;
        stats.probes++;
        radio_tune(pr_ch, pr_rate);
    }
    if (probing && (long)(millis() - probe_until) >= 0) {
        probing = false;
        radio_tune(probe_ret_ch, probe_ret_rate);
    }

    // --- Gateway lost: alternate between the home and the stored channel ---
    if (!probing && millis() - last_any_rx > (hunting ? HUNT_DWELL_MS : LOST_MS)) {
        bool on_home = cur_ch == RADIO_CHANNEL && cur_rate == HOME_RATE;
        if (!hunting) Serial.println(F("[INFO] Gateway lost — hunting"));
        hunting = true;
        stats.hunts++;
        if (!on_home)
            radio_tune(RADIO_CHANNEL, HOME_RATE);
        else if (st_ch != RADIO_CHANNEL || st_rate != HOME_RATE)
            radio_tune(st_ch, st_rate);
        else
            last_any_rx = millis();               // nowhere else to look
    }

    // --- Display sync fallback: SYNC lost, show the pending frame anyway ---
    if (pending && (millis() - pending_since > sync_fallback_ms)) {
        pending = false;
        stats.sync_fallback++;
        leds_apply(pending_rgb);
    }

    // --- RX timeout ---
    if (leds_on && (millis() - last_valid_rx > RX_TIMEOUT_MS)) {
        Serial.println(F("[INFO] RX timeout — blanking LEDs"));
        leds_blank();
        first_frame = true;   // accept any frame_id on the next packet
    }

check_stats:
    ;   // label target, the block below may be compiled out (STATS=0)
    // --- Stats every 10 s ---
#if STATS_ENABLED
    if (millis() - last_stats_ts >= STATS_INTERVAL) {
        stats_begin();
        last_stats_ts = millis();
    }
    stats_step();
#endif
}
