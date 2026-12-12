#ifndef NODE_H
#define NODE_H

#include <stdint.h>
#include <stdbool.h>

#define NODE_MAX_ADDR    63
#define NODE_MAX_LEDS    10
#define NODE_CHANNELS    30   /* 10 LEDs × 3 bytes RGB */
#define NODE_PACKET_SIZE 32

/* Must match firmware struct node_packet_v1 */
typedef struct __attribute__((packed)) {
    uint8_t dst_addr;
    uint8_t frame_id;
    uint8_t rgb[NODE_CHANNELS];
} node_packet_v1_t;

#ifdef __cplusplus
static_assert(sizeof(node_packet_v1_t) == NODE_PACKET_SIZE,
              "node_packet_v1_t size must be 32 bytes");
#else
_Static_assert(sizeof(node_packet_v1_t) == NODE_PACKET_SIZE,
               "node_packet_v1_t size must be 32 bytes");
#endif

/*
 * Display sync packet (broadcast): nodes keep a received frame pending and
 * show it when the SYNC that ends the burst arrives, so that every node
 * changes at the same time. Layout: dst_addr = NODE_SYNC_ADDR,
 * frame_id = wrapping sync sequence, rgb[0..3] = "SYNC", rest zero.
 */
#define NODE_SYNC_ADDR   0xFF
#define NODE_SYNC_MAGIC  "SYNC"
/* Poll request in a SYNC (firmware >= 2.6): rgb[4] = address of the node
 * that must reply (0 = none), rgb[5] = token echoed in the reply */
#define NODE_SYNC_POLL_ADDR  4
#define NODE_SYNC_POLL_TOKEN 5
/* rgb[6]: kind of reply asked (firmware >= 2.8): 0 = node_reply_v1,
 * NODE_POLL_KIND_TEST = node_test_reply_t (radio survey) */
#define NODE_SYNC_POLL_KIND  6
#define NODE_POLL_KIND_TEST  'T'

/* Uplink reply (node -> gateway), must match firmware struct node_reply_v1 */
typedef struct __attribute__((packed)) {
    uint8_t  magic;       /* 'R' */
    uint8_t  addr;
    uint8_t  token;
    uint8_t  fw;          /* firmware version, major << 4 | minor */
    uint16_t rx_frames;   /* frames accepted since boot (wrapping) */
    uint16_t lost_frames; /* frames missed since boot (wrapping) */
    uint16_t react_us;    /* node: poll read -> reply loaded */
} node_reply_v1_t;
#define NODE_REPLY_SIZE  10
#define NODE_REPLY_MAGIC 'R'

/* Survey reply (firmware >= 2.8), same size: counters of the last test */
typedef struct __attribute__((packed)) {
    uint8_t  magic;       /* 'T' */
    uint8_t  addr;
    uint8_t  token;
    uint8_t  fw;
    uint8_t  test_id;     /* test the counters belong to */
    uint8_t  pad;
    uint16_t test_rx;     /* TEST packets received */
    uint16_t test_rpd;    /* ... of which above -64 dBm (RPD) */
} node_test_reply_t;
#define NODE_TEST_REPLY_MAGIC 'T'

/* Survey test packet (broadcast): [ 0xFF | seq | 'T' 'E' 'S' 'T' | id | 0... ] */
#define NODE_TEST_MAGIC  "TEST"
void node_build_test_packet(node_packet_v1_t *pkt, uint8_t test_id);

/* Uplink state of a node, from its replies */
typedef struct {
    uint32_t polls;          /* requests sent */
    uint32_t replies;        /* valid replies */
    int64_t  last_reply_ns;  /* 0 = never */
    uint8_t  fw;
    uint16_t rx_frames, lost_frames;   /* last reported counters */
    uint16_t prev_rx, prev_lost;       /* counters at the previous reply */
    float    loss_pct;       /* frame loss between the last two replies, -1 = unknown */
    uint16_t react_us;
    uint32_t rtt_us;         /* end of poll TX -> reply received */
    uint32_t miss_streak;    /* consecutive polls without a reply */
} node_uplink_t;

/* Presence derived from the polls: a single lost reply is tolerated */
#define NODE_UPLINK_ABSENT_MISSES 2
typedef struct {
    char     name[64];
    uint8_t  address;        /* 1-63 */
    uint8_t  num_leds;       /* default 10 */
    uint16_t universe_id;    /* sACN universe carrying this node's data */
    uint16_t dmx_start;      /* 1-indexed DMX start channel in the universe */

    uint8_t  rgb[NODE_CHANNELS];  /* current RGB state (buffer) */
    uint8_t  frame_id;            /* per-node wrapping TX frame counter */
    bool     dirty;               /* has unsent update */
    bool     initialized;         /* received at least one valid sACN packet */
    bool     off_pending;         /* blackout packet to send (source lost) */
    int64_t  last_tx_ns;          /* CLOCK_MONOTONIC time of last transmission */
    int64_t  dirty_since_ns;      /* CLOCK_MONOTONIC time the pending change arrived */

    uint8_t  sent_rgb[NODE_CHANNELS]; /* content of the last transmitted packet */
    bool     overridden;          /* last packet came from an override (override.h) */
    bool     no_poll;             /* config "poll": false — never asked for presence */
    node_uplink_t uplink;         /* poll replies (firmware >= 2.6) */
} node_state_t;

/*
 * Update node RGB from a DMX slot buffer.
 *
 *   dmx        : pointer to slot values, dmx[0] corresponds to slot `slot_start`
 *   slot_start : 1-indexed number of the first slot in dmx[] (from sACN slot_range)
 *   slot_count : number of slots in dmx[]
 *
 * Returns true if the node's RGB content changed.
 */
bool node_apply_dmx(node_state_t  *node,
                    const uint8_t *dmx,
                    uint16_t       slot_start,
                    uint16_t       slot_count);

/* Build a radio packet reflecting current node RGB state. */
void node_build_packet(node_state_t *node, node_packet_v1_t *pkt);

/* Build a packet with the given RGB content instead of the node buffer
 * (overrides), leaving the DMX buffer untouched. */
void node_build_packet_rgb(node_state_t *node, const uint8_t *rgb,
                           node_packet_v1_t *pkt);

/* Build an all-off (blackout) radio packet. */
void node_build_off_packet(node_state_t *node, node_packet_v1_t *pkt);

/* Build a display sync packet with sequence number `seq`; `poll_addr`
 * (0 = none) is asked to reply with `token`. */
/*
 * Channel announcements (firmware >= 2.7), broadcast like SYNC:
 *   [ 0xFF | seq | 'C' 'H' 'A' 'N' | type | ch | rate | flags | delay(2) | check | 0... ]
 * 'S' switch: every node moves to ch/rate in `delay_ms`.
 * 'B' beacon: the working channel, every second on it and on the home
 *     channel (where lost nodes look); NODE_CHAN_CONFIRMED: nodes store it.
 */
#define NODE_CHAN_MAGIC     "CHAN"
#define NODE_CHAN_SWITCH    'S'
#define NODE_CHAN_BEACON    'B'
#define NODE_CHAN_CONFIRMED 0x01
/* 'P' probe (firmware >= 2.8, radio survey): move to ch/rate in `delay_ms`
 * for `dwell_ms`, then come back on the channel in use, whatever happens:
 *   [ ... | 'P' | ch | rate | 0 | delay(2) | check | dwell(2) | ~(dwell bytes) ] */
#define NODE_CHAN_PROBE     'P'
void node_build_probe_packet(node_packet_v1_t *pkt, uint8_t channel, uint8_t rate,
                             uint16_t delay_ms, uint16_t dwell_ms);

void node_build_chan_packet(node_packet_v1_t *pkt, char type, uint8_t channel,
                            uint8_t rate, uint8_t flags, uint16_t delay_ms);

void node_build_sync_packet(uint8_t seq, node_packet_v1_t *pkt,
                            uint8_t poll_addr, uint8_t token);

/* Record a reply for the node (loss rate from the counter deltas). */
void node_uplink_reply(node_state_t *node, const node_reply_v1_t *r,
                       uint32_t rtt_us, int64_t now_ns);

#endif /* NODE_H */
