/*
 * orchgateway — Orchestra Wireless LED Gateway
 *
 * Receives sACN (E1.31) DMX frames from QLC+ via the ETC Labs sACN library
 * and forwards them as NRF24L01+ radio packets to up to 60 wearable LED nodes.
 *
 * Threading model:
 *   - sACN library thread  : receives UDP, calls on_universe_data / on_source_lost
 *   - main thread          : waits on pthread_cond_t, transmits radio packets
 *
 * The condition variable is signalled by the sACN callbacks only when a node
 * actually changed (QLC+ resends unchanged universes at ~50 Hz), so the main
 * thread wakes up immediately on new data — no polling, no fixed sleep.
 *
 * Each node is re-sent unchanged once every refresh_interval_ms (tracked per
 * node with last_tx_ns), so that a node that missed a packet catches up.
 *
 * Display sync: every burst ends with cfg.radio.sync_count copies of a
 * broadcast SYNC packet. Nodes that have seen a SYNC recently keep the frame
 * they received pending and show it on the SYNC, so that all nodes of a
 * burst change at the same time. A lone SYNC is sent as a keepalive when
 * the radio has been idle for SYNC_KEEPALIVE_NS, so that nodes stay in sync
 * mode. Nodes that never see a SYNC (old gateway) show frames immediately.
 *
 * Frame coalescing: a controller sends its universes one after the other
 * (QLC+: 4 universes within ~0.5 ms). After the first change, the main thread
 * waits coalesce_ms before building the burst, so that a whole frame (e.g. a
 * global flash) leaves in one burst instead of being split across two.
 *
 * Source-loss timeout is delegated entirely to the sACN library via
 * sacn_receiver_set_expired_wait(); on_source_lost() handles the blackout.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>

#include "config.h"
#include "sacn.h"
#include "radio.h"
#include "node.h"
#include "stats.h"
#include "log.h"

#define APP_NAME    "orchgateway"
#define APP_VERSION "1.3.0"
#define DEFAULT_CFG "/etc/orchgateway.json"

/* Max radio silence before a keepalive SYNC (nodes leave sync mode after 3 s) */
#define SYNC_KEEPALIVE_NS 1000000000LL

/* -----------------------------------------------------------------------
 * Shared state between sACN callback thread and main thread
 * --------------------------------------------------------------------- */

typedef struct {
    app_config_t   *cfg;
    pthread_mutex_t mutex;
    pthread_cond_t  cond;     /* signalled on new data or source loss */
    int             pending;  /* a node is dirty or has a blackout to send */
    int64_t         pending_since_ns; /* when pending last went 0 -> 1 */
} gw_ctx_t;

/* CLOCK_MONOTONIC time in nanoseconds */
static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* -----------------------------------------------------------------------
 * sACN callbacks  (called from the sACN library's internal thread)
 * --------------------------------------------------------------------- */

static void on_universe_data(uint16_t        universe_id,
                             const uint8_t  *dmx,
                             uint16_t        slot_start,
                             uint16_t        slot_count,
                             void           *ctx)
{
    gw_ctx_t *gw = (gw_ctx_t *)ctx;

    pthread_mutex_lock(&gw->mutex);

    g_stats.sacn_rx++;
    int matched = 0;
    int changed = 0;

    for (int i = 0; i < gw->cfg->num_nodes; i++) {
        node_state_t *nd = &gw->cfg->nodes[i];
        if (nd->universe_id != universe_id) continue;
        matched++;
        if (node_apply_dmx(nd, dmx, slot_start, slot_count)) {
            if (!nd->dirty)
                nd->dirty_since_ns = now_ns();
            nd->dirty       = true;
            nd->off_pending = false;
            changed         = 1;
        }
    }
    if (!matched)
        g_stats.sacn_skipped++;

    /* Wake the main thread only if there is something new to transmit */
    if (changed) {
        if (!gw->pending)
            gw->pending_since_ns = now_ns();
        gw->pending = 1;
        pthread_cond_signal(&gw->cond);
    }
    pthread_mutex_unlock(&gw->mutex);
}

static void on_source_lost(uint16_t universe_id, void *ctx)
{
    gw_ctx_t *gw = (gw_ctx_t *)ctx;

    pthread_mutex_lock(&gw->mutex);

    LOG_WARN("Source lost on universe %u — blackout", universe_id);
    g_stats.net_timeout_count++;

    for (int i = 0; i < gw->cfg->num_nodes; i++) {
        node_state_t *nd = &gw->cfg->nodes[i];
        if (nd->universe_id != universe_id) continue;
        memset(nd->rgb, 0, NODE_CHANNELS);
        nd->initialized = false;
        nd->dirty       = false;
        nd->off_pending = true;   /* only this universe's nodes go dark */
    }
    if (!gw->pending)
        gw->pending_since_ns = now_ns();
    gw->pending = 1;

    pthread_cond_signal(&gw->cond);
    pthread_mutex_unlock(&gw->mutex);
}

/* -----------------------------------------------------------------------
 * Signal handling
 * --------------------------------------------------------------------- */

/*
 * SIGINT/SIGTERM are blocked in every thread and consumed by a dedicated
 * thread with sigwait(): it runs in normal thread context, so it may lock the
 * mutex and signal the condition variable (neither is async-signal-safe and
 * must not be used from a signal handler).
 */

static atomic_int g_running = 1;

static void *signal_thread(void *arg)
{
    gw_ctx_t *gw = (gw_ctx_t *)arg;
    sigset_t  set;
    int       sig = 0;

    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    sigwait(&set, &sig);

    LOG_INFO("Signal %d received", sig);
    pthread_mutex_lock(&gw->mutex);
    atomic_store(&g_running, 0);
    pthread_cond_signal(&gw->cond);   /* wake the main thread */
    pthread_mutex_unlock(&gw->mutex);
    return NULL;
}

/* -----------------------------------------------------------------------
 * Help
 * --------------------------------------------------------------------- */

static void print_help(const char *prog)
{
    printf(
        "Usage: %s [OPTIONS]\n"
        "\n"
        "Orchestra Wireless LED Gateway v" APP_VERSION "\n"
        "Converts sACN (E1.31) DMX frames to NRF24L01+ radio packets.\n"
        "\n"
        "Options:\n"
        "  %-32s %s\n"
        "  %-32s %s\n"
        "  %-32s %s\n"
        "  %-32s %s\n"
        "  %-32s %s (default: " DEFAULT_CFG ")\n"
        "  %-32s %s (default: 76)\n"
        "  %-32s %s (default: 1mbps)\n"
        "  %-32s %s (default: 1)\n"
        "  %-32s %s (default: 2000)\n"
        "  %-32s %s (default: 30)\n"
        "\n"
        "Data rates: 250kbps | 1mbps | 2mbps\n"
        "\n"
        "Configuration file: JSON (created with built-in defaults if absent).\n"
        "\n"
        "Examples:\n"
        "  %s -v -f /tmp/myconf.json\n"
        "  %s --dry-run -v            # validate sACN reception without radio\n"
        "  %s --channel 100 --repeat-count 2\n",
        prog,
        "-h, --help",            "Show this help and exit",
        "-V, --version",         "Show version and exit",
        "-v, --verbose",         "Enable debug output",
        "-n, --dry-run",         "Disable radio — log TX instead (sACN validation)",
        "-f, --config FILE",     "Configuration file",
        "-c, --channel N",       "RF channel override (0-125)",
        "-R, --data-rate RATE",  "RF data rate override",
        "-r, --repeat-count N",  "Extra TX repetitions per packet",
        "-t, --sacn-timeout MS", "sACN source-loss timeout in ms",
        "-s, --stats-interval S","Statistics print interval (seconds)",
        prog, prog, prog);
}

/* -----------------------------------------------------------------------
 * Transmit a burst of packets (or log them in dry-run mode)
 * --------------------------------------------------------------------- */

/* `sync` (may be NULL) is sent `sync_count` times after the node packets */
static void send_burst(const node_packet_v1_t *pkts, int count,
                       const node_packet_v1_t *sync, int sync_count, int dry_run)
{
    if (!sync) sync_count = 0;
    g_stats.radio_tx_total   += (uint64_t)count;
    g_stats.radio_sync_total += (uint64_t)(sync_count > 0 ? 1 : 0);
    if (dry_run) {
        for (int i = 0; i < count; i++)
            LOG_INFO("[dry-run] TX node %-2u  R=%3u G=%3u B=%3u  frame=%u",
                     pkts[i].dst_addr, pkts[i].rgb[0], pkts[i].rgb[1],
                     pkts[i].rgb[2], pkts[i].frame_id);
        if (sync_count > 0)
            LOG_INFO("[dry-run] TX SYNC seq=%u x%d", sync->frame_id, sync_count);
        return;
    }
    if (radio_send_burst(pkts, count, sizeof(node_packet_v1_t), sync, sync_count) != 0) {
        g_stats.radio_tx_failed++;
        LOG_WARN("TX burst failed (%d packet(s))", count);
    } else {
        LOG_DEBUG("TX burst of %d packet(s) + %d SYNC", count, sync_count);
    }
}

/* -----------------------------------------------------------------------
 * main
 * --------------------------------------------------------------------- */

int main(int argc, char *argv[])
{
    const char *config_path = DEFAULT_CFG;
    int         verbose     = 0;
    int         dry_run     = 0;
    int         stats_ivl   = 30;
    int         ov_channel  = -1;
    int         ov_repeat   = -1;
    int         ov_timeout  = -1;
    const char *ov_rate     = NULL;

    static const struct option long_opts[] = {
        { "help",           no_argument,       NULL, 'h' },
        { "version",        no_argument,       NULL, 'V' },
        { "verbose",        no_argument,       NULL, 'v' },
        { "dry-run",        no_argument,       NULL, 'n' },
        { "config",         required_argument, NULL, 'f' },
        { "channel",        required_argument, NULL, 'c' },
        { "data-rate",      required_argument, NULL, 'R' },
        { "repeat-count",   required_argument, NULL, 'r' },
        { "sacn-timeout",   required_argument, NULL, 't' },
        { "stats-interval", required_argument, NULL, 's' },
        { NULL, 0, NULL, 0 }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "hVvnf:c:R:r:t:s:", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'h': print_help(argv[0]); return 0;
        case 'V': printf("%s %s\n", APP_NAME, APP_VERSION); return 0;
        case 'v': verbose     = 1;            break;
        case 'n': dry_run     = 1;            break;
        case 'f': config_path = optarg;       break;
        case 'c': ov_channel  = atoi(optarg); break;
        case 'R': ov_rate     = optarg;       break;
        case 'r': ov_repeat   = atoi(optarg); break;
        case 't': ov_timeout  = atoi(optarg); break;
        case 's': stats_ivl   = atoi(optarg); break;
        default:  print_help(argv[0]); return 1;
        }
    }

    log_init(verbose);
    stats_init();
    LOG_INFO("%s v%s starting", APP_NAME, APP_VERSION);

    /* ---- Load configuration ---- */
    app_config_t cfg;
    if (config_load(config_path, &cfg) != 0) {
        LOG_ERROR("Failed to load config from '%s'", config_path);
        return 1;
    }

    if (ov_channel >= 0 && ov_channel <= 125) cfg.radio.channel      = (uint8_t)ov_channel;
    if (ov_repeat  >= 0)                       cfg.radio.repeat_count = ov_repeat;
    if (ov_timeout >= 0)                       cfg.sacn_timeout_ms    = (uint32_t)ov_timeout;
    if (ov_rate) {
        if      (strcmp(ov_rate, "250kbps") == 0) cfg.radio.data_rate = RADIO_RATE_250KBPS;
        else if (strcmp(ov_rate, "2mbps")   == 0) cfg.radio.data_rate = RADIO_RATE_2MBPS;
        else                                       cfg.radio.data_rate = RADIO_RATE_1MBPS;
    }

    config_print(&cfg);

    if (cfg.num_universes == 0) { LOG_ERROR("No universes configured"); return 1; }
    if (cfg.num_nodes     == 0) { LOG_WARN("No nodes configured"); }

    /* ---- Gateway context ---- */
    gw_ctx_t gw = {0};
    gw.cfg = &cfg;

    pthread_mutex_init(&gw.mutex, NULL);

    /* Use CLOCK_MONOTONIC for the condition variable */
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&gw.cond, &cattr);
    pthread_condattr_destroy(&cattr);

    /* Block SIGINT/SIGTERM before any thread is created (the sACN library
     * threads inherit the mask) and hand them to the signal thread. */
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &sigs, NULL);

    pthread_t sig_tid;
    if (pthread_create(&sig_tid, NULL, signal_thread, &gw) != 0) {
        LOG_ERROR("Failed to create signal thread");
        return 1;
    }
    pthread_detach(sig_tid);

    /* ---- Initialize sACN library ---- */
    if (sacn_recv_init(cfg.sacn_timeout_ms) != 0) {
        LOG_ERROR("sACN initialization failed");
        return 1;
    }

    for (int i = 0; i < cfg.num_universes; i++) {
        if (sacn_recv_add_universe(cfg.universes[i].id,
                                   on_universe_data,
                                   on_source_lost,
                                   &gw) != 0) {
            LOG_ERROR("Failed to create receiver for universe %u",
                      cfg.universes[i].id);
        }
    }

    /* ---- Initialize radio ---- */
    if (dry_run) {
        LOG_INFO("*** DRY-RUN mode — radio disabled, TX will be logged only ***");
    } else if (radio_init(&cfg.radio) != 0) {
        LOG_ERROR("Radio initialization failed");
        sacn_recv_deinit();
        return 1;
    }

    LOG_INFO("Gateway running — %d node(s), %d universe(s). Ctrl-C to stop.",
             cfg.num_nodes, cfg.num_universes);

    /* ---- Main loop ---- */
    /*
     * The main thread blocks on pthread_cond_timedwait() until:
     *   - on_universe_data() signals changed DMX for at least one node
     *   - on_source_lost() signals a blackout for a universe
     *   - the earliest per-node refresh deadline is reached
     *   - signal_thread() requests shutdown
     * The TX queue is built under the lock and transmitted outside it.
     */

    node_packet_v1_t tx_queue[CONFIG_MAX_NODES];
    int64_t          tx_since[CONFIG_MAX_NODES];  /* dirty_since_ns, 0 = refresh/off */
    const int64_t    refresh_ns   = (int64_t)cfg.refresh_interval_ms * 1000000LL;
    const int64_t    coalesce_ns  = (int64_t)cfg.coalesce_ms * 1000000LL;
    const int64_t    stats_ivl_ns = (int64_t)stats_ivl * 1000000000LL;
    int64_t          stats_ref    = now_ns();

    const int        sync_count   = cfg.radio.sync_count > 0 ? cfg.radio.sync_count : 0;
    node_packet_v1_t sync_pkt;
    uint8_t          sync_seq     = 0;
    int64_t          last_sync_ns = 0;   /* 0: send a keepalive right away */

    while (g_running) {

        pthread_mutex_lock(&gw.mutex);

        if (!gw.pending && g_running) {
            /* Sleep until the next node is due for a refresh (at most one
             * refresh interval, which also paces the statistics output). */
            int64_t now      = now_ns();
            int64_t deadline = now + refresh_ns;
            for (int i = 0; i < cfg.num_nodes; i++) {
                const node_state_t *nd = &cfg.nodes[i];
                if (nd->initialized && nd->last_tx_ns + refresh_ns < deadline)
                    deadline = nd->last_tx_ns + refresh_ns;
            }
            if (sync_count && last_sync_ns + SYNC_KEEPALIVE_NS < deadline)
                deadline = last_sync_ns + SYNC_KEEPALIVE_NS;
            if (deadline > now) {
                struct timespec abs_ts = {
                    .tv_sec  = (time_t)(deadline / 1000000000LL),
                    .tv_nsec = (long)(deadline % 1000000000LL),
                };
                /* Spurious wake-ups are harmless: the state is re-evaluated */
                pthread_cond_timedwait(&gw.cond, &gw.mutex, &abs_ts);
            }
        }

        /* Frame coalescing: let the rest of the controller frame arrive.
         * Changes that waited during the previous burst are already older
         * than the window and go out at once. */
        while (gw.pending && g_running && coalesce_ns > 0) {
            int64_t until = gw.pending_since_ns + coalesce_ns;
            if (now_ns() >= until)
                break;
            struct timespec abs_ts = {
                .tv_sec  = (time_t)(until / 1000000000LL),
                .tv_nsec = (long)(until % 1000000000LL),
            };
            pthread_cond_timedwait(&gw.cond, &gw.mutex, &abs_ts);
        }

        if (!g_running) {
            pthread_mutex_unlock(&gw.mutex);
            break;
        }

        /* Snapshot what has to be sent: blackouts, changes, due refreshes */
        gw.pending = 0;
        int     tx_count = 0;
        int64_t now      = now_ns();

        for (int i = 0; i < cfg.num_nodes; i++) {
            node_state_t *nd = &cfg.nodes[i];
            tx_since[tx_count] = 0;
            if (nd->off_pending) {
                node_build_off_packet(nd, &tx_queue[tx_count++]);
                nd->off_pending = false;
            } else if (nd->dirty) {
                tx_since[tx_count] = nd->dirty_since_ns;
                node_build_packet(nd, &tx_queue[tx_count++]);
                nd->dirty = false;
            } else if (nd->initialized && now - nd->last_tx_ns >= refresh_ns) {
                node_build_packet(nd, &tx_queue[tx_count++]);
                g_stats.radio_refresh_total++;
            } else {
                continue;
            }
            nd->last_tx_ns = now;
        }

        pthread_mutex_unlock(&gw.mutex);

        /* --- Transmit (outside lock — radio TX can take several ms) --- */
        /* Every burst ends with SYNC; an idle radio gets a keepalive SYNC */
        int with_sync = sync_count &&
                        (tx_count > 0 || now - last_sync_ns >= SYNC_KEEPALIVE_NS);
        if (with_sync)
            node_build_sync_packet(++sync_seq, &sync_pkt);

        int64_t burst_start = now_ns();
        if (tx_count > 0 || with_sync) {
            send_burst(tx_queue, tx_count, with_sync ? &sync_pkt : NULL,
                       sync_count, dry_run);
            if (with_sync)
                last_sync_ns = now_ns();
        }
        now = now_ns();

        /* --- Statistics --- */
        if (tx_count > 0) {
            int repeats = (cfg.radio.repeat_count > 0) ? cfg.radio.repeat_count : 0;
            stats_burst((uint64_t)tx_count * (uint64_t)(1 + repeats) +
                        (uint64_t)(with_sync ? sync_count : 0), now - burst_start);
            for (int i = 0; i < tx_count; i++)
                if (tx_since[i])
                    stats_latency(now - tx_since[i]);
        }
        if (now - stats_ref >= stats_ivl_ns) {
            stats_ref = now;
            stats_print();
        }
    }

    /* ---- Graceful shutdown ---- */
    LOG_INFO("Shutting down...");
    if (!dry_run) {
        LOG_INFO("Sending blackout...");
        node_packet_v1_t off[CONFIG_MAX_NODES];
        for (int i = 0; i < cfg.num_nodes; i++)
            node_build_off_packet(&cfg.nodes[i], &off[i]);
        node_packet_v1_t sync;
        node_build_sync_packet(++sync_seq, &sync);
        radio_send_burst(off, cfg.num_nodes, sizeof(off[0]), &sync, sync_count);
    }

    sacn_recv_deinit();
    if (!dry_run) radio_close();
    pthread_cond_destroy(&gw.cond);
    pthread_mutex_destroy(&gw.mutex);

    stats_print();
    LOG_INFO("Goodbye.");
    return 0;
}
