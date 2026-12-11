#ifndef OVERRIDE_H
#define OVERRIDE_H

/*
 * Output overrides, set from the control interface, applied by the main
 * thread on top of the DMX data (which keeps being received and is sent
 * again as soon as an override ends). Priority, highest first:
 *
 *   identify   one node blinks white (find a node / a musician), even
 *              during a blackout
 *   blackout   every node off
 *   pattern    test pattern on every node (no controller needed)
 *   DMX        normal operation
 */

#include <stdint.h>
#include "node.h"

typedef enum {
    PATTERN_NONE = 0,
    PATTERN_WHITE,
    PATTERN_RED,
    PATTERN_GREEN,
    PATTERN_BLUE,
    PATTERN_RAINBOW,   /* hue spread across nodes, rotating */
    PATTERN_CHASE,     /* one node lit at a time, moving */
    PATTERN_ADDRESS,   /* node address in binary: LED k = bit k (green 1, dim red 0) */
    PATTERN_COUNT
} pattern_t;

typedef struct {
    int       blackout;
    pattern_t pattern;
    int64_t   pattern_until_ns;    /* 0 = until stopped */
    uint8_t   identify_addr;       /* 0 = none */
    int64_t   identify_until_ns;
    int64_t   epoch_ns;            /* animation time origin */
} override_t;

/* Pattern name <-> id ("off"/"" = PATTERN_NONE); -1 if unknown */
int         pattern_from_name(const char *name);
const char *pattern_name(pattern_t p);

/* Drop expired entries. Returns 1 if any override is still active. */
int override_update(override_t *ov, int64_t now_ns);

/* Animated overrides need frames even when nothing else changes */
int override_animated(const override_t *ov);

/*
 * Fill `rgb` (NODE_CHANNELS bytes) with the override output of node
 * `index` of `count` at `now_ns`. Returns 0 if no override applies to it
 * (the node follows DMX).
 */
int override_rgb(const override_t *ov, const node_state_t *node, int index,
                 int count, int64_t now_ns, uint8_t *rgb);

#endif /* OVERRIDE_H */
