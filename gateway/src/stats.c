#include "stats.h"
#include "log.h"
#include <string.h>
#include <inttypes.h>

stats_t g_stats;

static void stats_reset_timing(void)
{
    g_stats.burst_count  = 0;
    g_stats.burst_pkts   = 0;
    g_stats.burst_ns_sum = 0;
    g_stats.burst_ns_max = 0;
    g_stats.lat_count    = 0;
    g_stats.lat_ns_sum   = 0;
    g_stats.lat_ns_min   = INT64_MAX;
    g_stats.lat_ns_max   = 0;
}

void stats_init(void)
{
    memset(&g_stats, 0, sizeof(g_stats));
    stats_reset_timing();
    g_stats.start_time = time(NULL);
}

void stats_burst(uint64_t pkts, int64_t dur_ns)
{
    g_stats.bursts_total++;
    g_stats.burst_pkts_total += pkts;
    g_stats.burst_ns_total   += dur_ns;
    g_stats.burst_count++;
    g_stats.burst_pkts   += pkts;
    g_stats.burst_ns_sum += dur_ns;
    if (dur_ns > g_stats.burst_ns_max) g_stats.burst_ns_max = dur_ns;
}

void stats_latency(int64_t lat_ns)
{
    g_stats.lat_count_total++;
    g_stats.lat_ns_total += lat_ns;
    g_stats.lat_count++;
    g_stats.lat_ns_sum += lat_ns;
    if (lat_ns < g_stats.lat_ns_min) g_stats.lat_ns_min = lat_ns;
    if (lat_ns > g_stats.lat_ns_max) g_stats.lat_ns_max = lat_ns;
}

void stats_poll(int64_t cost_ns, int ok, uint32_t rtt_us)
{
    g_stats.poll_sent++;
    g_stats.poll_cost_ns_total += (uint64_t)cost_ns;
    if (ok) {
        g_stats.poll_ok++;
        g_stats.poll_rtt_us_total += rtt_us;
        if (rtt_us > g_stats.poll_rtt_us_max) g_stats.poll_rtt_us_max = rtt_us;
    }
}

void stats_print(void)
{
    time_t uptime = time(NULL) - g_stats.start_time;
    int h = (int)(uptime / 3600);
    int m = (int)((uptime % 3600) / 60);
    int s = (int)(uptime % 60);

    LOG_INFO("=== Statistics (uptime %02d:%02d:%02d) ===", h, m, s);
    LOG_INFO("  sACN rx            : %" PRIu64, atomic_load(&g_stats.sacn_rx));
    LOG_INFO("  sACN skipped       : %" PRIu64, atomic_load(&g_stats.sacn_skipped));
    LOG_INFO("  Network timeouts   : %" PRIu64, atomic_load(&g_stats.net_timeout_count));
    LOG_INFO("  Radio TX total     : %" PRIu64, g_stats.radio_tx_total);
    LOG_INFO("  Radio TX bursts KO : %" PRIu64, g_stats.radio_tx_failed);
    LOG_INFO("  Radio refresh sent : %" PRIu64, g_stats.radio_refresh_total);
    LOG_INFO("  Radio SYNC sent    : %" PRIu64, g_stats.radio_sync_total);
    LOG_INFO("  Channel beacons    : %" PRIu64, g_stats.radio_beacons);

    /* Timing since the previous print */
    if (g_stats.burst_count && g_stats.burst_pkts) {
        LOG_INFO("  TX bursts          : %" PRIu64 " (avg %.1f pkt, avg %.2f ms, max %.2f ms)",
                 g_stats.burst_count,
                 (double)g_stats.burst_pkts / (double)g_stats.burst_count,
                 (double)g_stats.burst_ns_sum / (double)g_stats.burst_count / 1e6,
                 (double)g_stats.burst_ns_max / 1e6);
        LOG_INFO("  Time per radio pkt : %.0f us",
                 (double)g_stats.burst_ns_sum / (double)g_stats.burst_pkts / 1e3);
    }
    if (g_stats.lat_count) {
        LOG_INFO("  Latency DMX->air   : min %.2f / avg %.2f / max %.2f ms (%" PRIu64 " updates)",
                 (double)g_stats.lat_ns_min / 1e6,
                 (double)g_stats.lat_ns_sum / (double)g_stats.lat_count / 1e6,
                 (double)g_stats.lat_ns_max / 1e6,
                 g_stats.lat_count);
    }
    if (g_stats.poll_sent) {
        LOG_INFO("  Uplink polls       : %" PRIu64 " sent, %" PRIu64 " replies (%.1f %%), "
                 "rtt avg %.0f / max %u us, cost avg %.0f us",
                 g_stats.poll_sent, g_stats.poll_ok,
                 100.0 * (double)g_stats.poll_ok / (double)g_stats.poll_sent,
                 g_stats.poll_ok ? (double)g_stats.poll_rtt_us_total / (double)g_stats.poll_ok : 0.0,
                 g_stats.poll_rtt_us_max,
                 (double)g_stats.poll_cost_ns_total / (double)g_stats.poll_sent / 1e3);
    }
    LOG_INFO("=========================================");
    stats_reset_timing();
}
