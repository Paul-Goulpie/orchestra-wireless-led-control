#ifndef STATS_H
#define STATS_H

#include <stdint.h>
#include <time.h>
#include <stdatomic.h>

typedef struct {
    /* sACN / network — written by the sACN thread, read by the main thread */
    _Atomic uint64_t sacn_rx;           /* sACN packets received */
    _Atomic uint64_t sacn_skipped;      /* sACN packets skipped (no matching node) */
    _Atomic uint64_t net_timeout_count; /* number of sACN timeout events */

    /* Everything below is only touched by the main thread */

    /* Radio TX */
    uint64_t radio_tx_total;      /* node packets transmitted (repeats excluded) */
    uint64_t radio_tx_failed;     /* failed TX bursts */
    uint64_t radio_refresh_total; /* refresh packets sent */
    uint64_t radio_sync_total;    /* display SYNC sent (bursts + keepalives) */
    uint64_t radio_beacons;       /* channel beacons sent */

    /* Timing, reset at each stats_print() (main thread only) */
    uint64_t burst_count;         /* TX bursts (one per main loop wake-up) */
    uint64_t burst_pkts;          /* radio packets in those bursts (repeats included) */
    int64_t  burst_ns_sum;
    int64_t  burst_ns_max;
    uint64_t lat_count;           /* node updates measured */
    int64_t  lat_ns_sum;          /* DMX change received -> burst on air */
    int64_t  lat_ns_min;
    int64_t  lat_ns_max;

    /* Cumulative timing totals, never reset (main thread writes; readers
     * such as the D-Bus status compute rates from deltas) */
    uint64_t bursts_total;
    uint64_t burst_pkts_total;
    int64_t  burst_ns_total;
    uint64_t lat_count_total;
    int64_t  lat_ns_total;

    /* Uplink polls, cumulative (main thread) */
    uint64_t poll_sent;
    uint64_t poll_ok;
    uint64_t poll_rtt_us_total;   /* over the replies */
    uint64_t poll_cost_ns_total;  /* radio time spent polling (TX + listen + turnaround) */
    uint32_t poll_rtt_us_max;

    time_t start_time;
} stats_t;

extern stats_t g_stats;

void stats_init(void);
void stats_print(void);

/* Record a TX burst of `pkts` radio packets that took `dur_ns`. */
void stats_burst(uint64_t pkts, int64_t dur_ns);

/* Record a poll: total radio time it took, reply round trip (0 = none). */
void stats_poll(int64_t cost_ns, int ok, uint32_t rtt_us);

/* Record the latency between a DMX change and the end of its TX burst. */
void stats_latency(int64_t lat_ns);

#endif /* STATS_H */
