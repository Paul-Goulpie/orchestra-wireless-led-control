#ifndef SACN_H
#define SACN_H

#include <stdint.h>

/*
 * Thin wrapper around the ETC Labs sACN library (libsACN).
 *
 * The library manages its own receiver thread internally.
 * Callbacks are invoked from that thread — protect shared state with a mutex.
 */

/*
 * Called when DMX data is received on a universe.
 *
 *   universe_id : sACN universe number
 *   dmx         : pointer to DMX slot values (dmx[0] = slot `slot_start`)
 *   slot_start  : 1-indexed number of the first slot in dmx[]
 *   slot_count  : number of slots in dmx[]
 *   ctx         : user context pointer
 */
typedef void (*sacn_data_cb_t)(uint16_t        universe_id,
                               const uint8_t  *dmx,
                               uint16_t        slot_start,
                               uint16_t        slot_count,
                               void           *ctx);

/*
 * Called when all known sources for a universe have been lost
 * (timeout or Stream_Terminated).
 * `source_timeout_ms` passed to sacn_recv_init() controls when this fires.
 */
typedef void (*sacn_lost_cb_t)(uint16_t universe_id, void *ctx);

/*
 * Initialize the sACN library.
 * `source_timeout_ms` : how long to wait after the last packet before
 *                       declaring a source lost and calling sacn_lost_cb_t.
 * Returns 0 on success.
 */
int  sacn_recv_init(uint32_t source_timeout_ms);

/*
 * Create a receiver for `universe_id`.
 * Callbacks are called from the library's internal thread.
 * Receivers may be added and removed at any time, but not from a callback,
 * and not while holding a lock that a callback takes.
 * Returns 0 on success, -1 on failure.
 */
int  sacn_recv_add_universe(uint16_t       universe_id,
                            sacn_data_cb_t data_cb,
                            sacn_lost_cb_t lost_cb,
                            void          *ctx);

/* Destroy the receiver of `universe_id`. Returns 0, or -1 if absent. */
int  sacn_recv_remove_universe(uint16_t universe_id);

/* Return 1 if a receiver exists for `universe_id`. */
int  sacn_recv_has_universe(uint16_t universe_id);

/* Change the source-loss timeout of every receiver. */
void sacn_recv_set_timeout(uint32_t source_timeout_ms);

/* Reception state of one universe (see sacn_recv_get_info) */
typedef struct {
    uint16_t universe_id;
    int      active;          /* a source is currently sending */
    char     source_name[64]; /* last source seen ("" if none yet) */
    char     source_ip[48];
    uint64_t packets;         /* DMX packets received */
    int64_t  last_rx_ns;      /* CLOCK_MONOTONIC time of the last packet, 0 = never */
} sacn_universe_info_t;

/* Copy the state of up to `max` receivers into `out`; returns the count. */
int  sacn_recv_get_info(sacn_universe_info_t *out, int max);

/* Destroy all receivers and deinitialize the sACN library. */
void sacn_recv_deinit(void);

#endif /* SACN_H */
