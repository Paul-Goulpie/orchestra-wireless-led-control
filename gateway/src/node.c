#include "node.h"
#include <string.h>

bool node_apply_dmx(node_state_t  *node,
                    const uint8_t *dmx,
                    uint16_t       slot_start,
                    uint16_t       slot_count)
{
    uint8_t channels = node->num_leds * 3;

    /* Node occupies slots [dmx_start .. dmx_start + channels - 1] (1-indexed).
     * The received buffer covers  [slot_start .. slot_start + slot_count - 1].
     * Check for overlap. */
    uint16_t node_end = node->dmx_start + channels - 1;
    uint16_t slot_end = slot_start + slot_count - 1;

    if (node->dmx_start > slot_end || node_end < slot_start)
        return false; /* no overlap */

    /* Offset of the node's first channel within the dmx[] buffer */
    uint16_t buf_offset = node->dmx_start - slot_start;

    /* Number of channels we can actually copy */
    uint16_t available = slot_count - buf_offset;
    if (available > channels)
        available = channels;

    uint8_t new_rgb[NODE_CHANNELS] = {0};
    memcpy(new_rgb, dmx + buf_offset, available);

    if (memcmp(node->rgb, new_rgb, channels) == 0)
        return false; /* no change */

    memcpy(node->rgb, new_rgb, channels);
    node->initialized = true;
    return true;
}

void node_build_packet(node_state_t *node, node_packet_v1_t *pkt)
{
    node->frame_id++;
    pkt->dst_addr = node->address;
    pkt->frame_id = node->frame_id;
    memcpy(pkt->rgb, node->rgb, NODE_CHANNELS);
    memcpy(node->sent_rgb, node->rgb, NODE_CHANNELS);
}

void node_build_packet_rgb(node_state_t *node, const uint8_t *rgb,
                           node_packet_v1_t *pkt)
{
    node->frame_id++;
    pkt->dst_addr = node->address;
    pkt->frame_id = node->frame_id;
    memcpy(pkt->rgb, rgb, NODE_CHANNELS);
    memcpy(node->sent_rgb, rgb, NODE_CHANNELS);
}

void node_build_off_packet(node_state_t *node, node_packet_v1_t *pkt)
{
    node->frame_id++;
    pkt->dst_addr = node->address;
    pkt->frame_id = node->frame_id;
    memset(pkt->rgb, 0, NODE_CHANNELS);
    memset(node->sent_rgb, 0, NODE_CHANNELS);
}

void node_build_sync_packet(uint8_t seq, node_packet_v1_t *pkt,
                            uint8_t poll_addr, uint8_t token)
{
    memset(pkt, 0, sizeof(*pkt));
    pkt->dst_addr = NODE_SYNC_ADDR;
    pkt->frame_id = seq;
    memcpy(pkt->rgb, NODE_SYNC_MAGIC, 4);
    pkt->rgb[NODE_SYNC_POLL_ADDR]  = poll_addr;
    pkt->rgb[NODE_SYNC_POLL_TOKEN] = token;
}

void node_build_chan_packet(node_packet_v1_t *pkt, char type, uint8_t channel,
                            uint8_t rate, uint8_t flags, uint16_t delay_ms)
{
    memset(pkt, 0, sizeof(*pkt));
    pkt->dst_addr = NODE_SYNC_ADDR;
    memcpy(pkt->rgb, NODE_CHAN_MAGIC, 4);
    uint8_t *p = pkt->rgb;
    p[4] = (uint8_t)type;
    p[5] = channel;
    p[6] = rate;
    p[7] = flags;
    p[8] = (uint8_t)(delay_ms & 0xFF);
    p[9] = (uint8_t)(delay_ms >> 8);
    uint8_t sum = 0;
    for (int i = 4; i < 10; i++) sum += p[i];
    p[10] = (uint8_t)~sum;
}

void node_build_probe_packet(node_packet_v1_t *pkt, uint8_t channel, uint8_t rate,
                             uint16_t delay_ms, uint16_t dwell_ms)
{
    node_build_chan_packet(pkt, NODE_CHAN_PROBE, channel, rate, 0, delay_ms);
    uint8_t *p = pkt->rgb;
    p[11] = (uint8_t)(dwell_ms & 0xFF);
    p[12] = (uint8_t)(dwell_ms >> 8);
    p[13] = (uint8_t)~(uint8_t)(p[11] + p[12]);
}

void node_build_test_packet(node_packet_v1_t *pkt, uint8_t test_id)
{
    memset(pkt, 0, sizeof(*pkt));
    pkt->dst_addr = NODE_SYNC_ADDR;
    memcpy(pkt->rgb, NODE_TEST_MAGIC, 4);
    pkt->rgb[4] = test_id;
}

void node_uplink_reply(node_state_t *node, const node_reply_v1_t *r,
                       uint32_t rtt_us, int64_t now_ns)
{
    node_uplink_t *u = &node->uplink;
    if (u->replies) {
        uint16_t rx   = (uint16_t)(r->rx_frames - u->rx_frames);
        uint16_t lost = (uint16_t)(r->lost_frames - u->lost_frames);
        /* a node reboot resets its counters: the deltas are then garbage */
        if (rx + lost > 0 && rx < 30000 && lost < 30000)
            u->loss_pct = 100.0f * (float)lost / (float)(rx + lost);
    } else {
        u->loss_pct = -1.0f;
    }
    u->prev_rx       = u->rx_frames;
    u->prev_lost     = u->lost_frames;
    u->rx_frames     = r->rx_frames;
    u->lost_frames   = r->lost_frames;
    u->fw            = r->fw;
    u->react_us      = r->react_us;
    u->rtt_us        = rtt_us;
    u->last_reply_ns = now_ns;
    u->replies++;
    u->miss_streak   = 0;
}
