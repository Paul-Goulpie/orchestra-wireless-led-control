/*
 * override.c — identify, blackout and test patterns (see override.h).
 */

#include "override.h"

#include <string.h>

#define IDENTIFY_HALF_PERIOD_NS 250000000LL   /* 2 Hz blink */
#define CHASE_STEP_NS           200000000LL   /* 5 nodes/s */
#define RAINBOW_PERIOD_NS      8000000000LL   /* one hue turn */

static const char *const NAMES[PATTERN_COUNT] = {
    "off", "white", "red", "green", "blue", "rainbow", "chase", "address"
};

int pattern_from_name(const char *name)
{
    if (!name || !name[0]) return PATTERN_NONE;
    for (int i = 0; i < PATTERN_COUNT; i++)
        if (strcmp(name, NAMES[i]) == 0) return i;
    return -1;
}

const char *pattern_name(pattern_t p)
{
    return (p >= 0 && p < PATTERN_COUNT) ? NAMES[p] : "off";
}

int override_update(override_t *ov, int64_t now)
{
    if (ov->identify_addr && now >= ov->identify_until_ns)
        ov->identify_addr = 0;
    if (ov->pattern != PATTERN_NONE && ov->pattern_until_ns && now >= ov->pattern_until_ns)
        ov->pattern = PATTERN_NONE;
    return ov->identify_addr || ov->blackout || ov->pattern != PATTERN_NONE;
}

int override_animated(const override_t *ov)
{
    return ov->identify_addr || ov->pattern == PATTERN_RAINBOW || ov->pattern == PATTERN_CHASE;
}

/* Hue (0..1535) to full-saturation RGB */
static void hue_rgb(uint32_t h, uint8_t *c)
{
    h %= 1536;
    uint8_t x = (uint8_t)(h & 255);
    switch (h >> 8) {
    case 0:  c[0] = 255;     c[1] = x;       c[2] = 0;       break;
    case 1:  c[0] = 255 - x; c[1] = 255;     c[2] = 0;       break;
    case 2:  c[0] = 0;       c[1] = 255;     c[2] = x;       break;
    case 3:  c[0] = 0;       c[1] = 255 - x; c[2] = 255;     break;
    case 4:  c[0] = x;       c[1] = 0;       c[2] = 255;     break;
    default: c[0] = 255;     c[1] = 0;       c[2] = 255 - x; break;
    }
}

static void fill(uint8_t *rgb, int leds, uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < leds; i++) {
        rgb[3 * i] = r; rgb[3 * i + 1] = g; rgb[3 * i + 2] = b;
    }
}

int override_rgb(const override_t *ov, const node_state_t *node, int index,
                 int count, int64_t now, uint8_t *rgb)
{
    int     leds = node->num_leds;
    int64_t t    = now - ov->epoch_ns;
    memset(rgb, 0, NODE_CHANNELS);

    if (ov->identify_addr && ov->identify_addr == node->address) {
        if ((t / IDENTIFY_HALF_PERIOD_NS) % 2 == 0)
            fill(rgb, leds, 255, 255, 255);
        return 1;
    }
    if (ov->blackout)
        return 1;

    switch (ov->pattern) {
    case PATTERN_NONE:    return 0;
    case PATTERN_WHITE:   fill(rgb, leds, 255, 255, 255); break;
    case PATTERN_RED:     fill(rgb, leds, 255, 0, 0);     break;
    case PATTERN_GREEN:   fill(rgb, leds, 0, 255, 0);     break;
    case PATTERN_BLUE:    fill(rgb, leds, 0, 0, 255);     break;
    case PATTERN_RAINBOW: {
        uint32_t base = (uint32_t)((t % RAINBOW_PERIOD_NS) * 1536 / RAINBOW_PERIOD_NS);
        uint32_t step = count > 0 ? 1536u / (uint32_t)count : 0;
        uint8_t  c[3];
        hue_rgb(base + step * (uint32_t)index, c);
        fill(rgb, leds, c[0], c[1], c[2]);
        break;
    }
    case PATTERN_CHASE:
        if (count > 0 && (t / CHASE_STEP_NS) % count == index)
            fill(rgb, leds, 255, 255, 255);
        break;
    case PATTERN_ADDRESS:
        /* LED k shows bit k of the address: easy check of the jumpers */
        for (int k = 0; k < leds; k++) {
            if (k < 6 && (node->address >> k) & 1) { rgb[3 * k + 1] = 255; }
            else if (k < 6)                         { rgb[3 * k] = 40; }
        }
        break;
    default:
        return 0;
    }
    return 1;
}
