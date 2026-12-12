/*
 * orchgateway — Orchestra Wireless LED Gateway
 *
 * Receives sACN (E1.31) DMX frames from QLC+ via the ETC Labs sACN library
 * and forwards them as NRF24L01+ radio packets to up to 60 wearable LED nodes.
 *
 * Threading model:
 *   - sACN library thread  : receives UDP, calls on_universe_data / on_source_lost
 *   - main thread          : waits on pthread_cond_t, transmits radio packets,
 *                            applies configuration changes between bursts
 *   - signal thread        : SIGINT/SIGTERM (stop), SIGHUP (reload the file)
 *   - D-Bus thread         : control interface (dbus.h), normal priority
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
 *
 * Live configuration: a new configuration (D-Bus ApplyConfig/Reload, SIGHUP)
 * is validated by the requesting thread and applied by the main thread
 * between two bursts: radio settings rewritten (or radio re-initialized if
 * SPI/GPIO changed), node state carried over by address, sACN receivers
 * added/removed. Nodes whose mapping changed or that were removed get a
 * blackout; the controller's next frame lights them again.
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
#include <errno.h>

#include "config.h"
#include "gateway.h"
#include "dbus.h"
#include "override.h"
#include "version.h"
#include "sacn.h"
#include "radio.h"
#include "node.h"
#include "stats.h"
#include "log.h"
#include "survey.h"

#define DEFAULT_CFG "/etc/orchgateway.json"

/* Max radio silence before a keepalive SYNC (nodes leave sync mode after 3 s) */
#define SYNC_KEEPALIVE_NS 1000000000LL

/* Frame period of animated overrides (identify blink, rainbow, chase); a
 * burst longer than this simply lowers the frame rate */
#define OVERRIDE_FRAME_NS 40000000LL

#define now_ns gw_now_ns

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
 * SIGINT/SIGTERM/SIGHUP are blocked in every thread and consumed by a
 * dedicated thread with sigwait(): it runs in normal thread context, so it
 * may lock the mutex and signal the condition variable (neither is
 * async-signal-safe and must not be used from a signal handler).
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
    sigaddset(&set, SIGHUP);

    for (;;) {
        if (sigwait(&set, &sig) != 0)
            continue;
        if (sig == SIGHUP) {
            static config_issues_t iss;
            char msg[256];
            LOG_INFO("SIGHUP received — reloading configuration");
            gw_reload(gw, &iss, msg, sizeof(msg));
            continue;
        }
        LOG_INFO("Signal %d received", sig);
        pthread_mutex_lock(&gw->mutex);
        atomic_store(&g_running, 0);
        pthread_cond_signal(&gw->cond);   /* wake the main thread */
        pthread_mutex_unlock(&gw->mutex);
        return NULL;
    }
}

/* -----------------------------------------------------------------------
 * Live configuration change (main thread, between bursts)
 * --------------------------------------------------------------------- */

static int same_mapping(const node_state_t *a, const node_state_t *b)
{
    return a->universe_id == b->universe_id && a->dmx_start == b->dmx_start &&
           a->num_leds == b->num_leds;
}

/* Announced channel switch: SWITCH_COPIES copies, SWITCH_STEP_MS apart,
 * each giving the time left; nodes and gateway change together */
#define SWITCH_COPIES   6
#define SWITCH_STEP_MS  50

static void sleep_ms(int ms)
{
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static int radio_moves(const radio_config_t *a, const radio_config_t *b)
{
    return a->channel != b->channel || a->data_rate != b->data_rate;
}

static void announce_switch(const radio_config_t *from, const radio_config_t *to)
{
    node_packet_v1_t p;
    LOG_INFO("Radio: nodes told to move from channel %u to %u (in %d ms)",
             from->channel, to->channel, SWITCH_COPIES * SWITCH_STEP_MS);
    for (int k = SWITCH_COPIES; k >= 1; k--) {
        node_build_chan_packet(&p, NODE_CHAN_SWITCH, to->channel, (uint8_t)to->data_rate,
                               0, (uint16_t)(k * SWITCH_STEP_MS));
        radio_send(&p, sizeof(p));
        sleep_ms(SWITCH_STEP_MS);
    }
    sleep_ms(5);   /* the nodes are listening on the new channel first */
}

/*
 * Apply a configuration: radio first (the only step that can fail), then
 * swap the configuration under the lock, then update the sACN receivers
 * outside it (destroying a receiver waits for its callbacks, which take the
 * lock). Takes ncfg and njson. Returns 0 or -2 (radio failure).
 */
static int apply_config(gw_ctx_t *gw, app_config_t *ncfg, char *njson,
                        char *msg, size_t msg_len)
{
    app_config_t *ocfg = gw->cfg;   /* only this thread swaps gw->cfg */
    int  result = 0;
    snprintf(msg, msg_len, "%d node(s), %d universe(s)",
             ncfg->num_nodes, ncfg->num_universes);
    const int moved = radio_moves(&ocfg->radio, &ncfg->radio);

    if (!gw->dry_run && memcmp(&ocfg->radio, &ncfg->radio, sizeof(ncfg->radio)) != 0) {
        /* Nodes follow a channel change when the beacon is on (firmware >= 2.7) */
        if (moved && ocfg->radio.beacon_interval_ms && ncfg->radio.beacon_interval_ms)
            announce_switch(&ocfg->radio, &ncfg->radio);
        if (radio_reconfigure(&ocfg->radio, &ncfg->radio) != 0) {
            LOG_ERROR("New radio settings failed — restoring the previous ones");
            if (radio_reconfigure(NULL, &ocfg->radio) != 0)
                LOG_ERROR("Radio restore failed: no transmission until the next "
                          "successful configuration or restart");
            snprintf(msg, msg_len, "radio initialization failed with the new settings "
                     "(previous configuration kept)");
            result = -2;
        }
    }

    if (result == 0) {
        pthread_mutex_lock(&gw->mutex);

        /* Carry the runtime state over, by node address */
        for (int i = 0; i < ncfg->num_nodes; i++) {
            node_state_t *n = &ncfg->nodes[i];
            for (int j = 0; j < ocfg->num_nodes; j++) {
                const node_state_t *o = &ocfg->nodes[j];
                if (o->address != n->address) continue;
                n->frame_id   = o->frame_id;   /* keeps the node's frame filter in step */
                n->last_tx_ns = o->last_tx_ns;
                if (!n->no_poll && !moved)
                    n->uplink = o->uplink;     /* same node; presence redone on a new channel */
                if (same_mapping(o, n)) {
                    memcpy(n->rgb, o->rgb, sizeof(n->rgb));
                    memcpy(n->sent_rgb, o->sent_rgb, sizeof(n->sent_rgb));
                    n->overridden     = o->overridden;
                    n->initialized    = o->initialized;
                    n->dirty          = o->dirty;
                    n->dirty_since_ns = o->dirty_since_ns;
                    n->off_pending    = o->off_pending;
                } else {
                    n->off_pending = true;   /* new channels: dark until the next frame */
                }
                break;
            }
        }
        /* Removed nodes: one blackout, then forgotten */
        for (int j = 0; j < ocfg->num_nodes; j++) {
            int kept = 0;
            for (int i = 0; i < ncfg->num_nodes && !kept; i++)
                kept = ncfg->nodes[i].address == ocfg->nodes[j].address;
            if (!kept && gw->num_retired < CONFIG_MAX_NODES) {
                gw->retired[gw->num_retired] = ocfg->nodes[j];
                gw->retired[gw->num_retired].off_pending = true;
                gw->num_retired++;
            }
        }

        gw->cfg = ncfg;
        free(gw->cfg_json);
        gw->cfg_json = njson;
        njson = NULL;
        gw->cfg_generation++;
        if (!gw->pending)
            gw->pending_since_ns = now_ns();
        gw->pending = 1;   /* send blackouts and pending changes right away */
        pthread_mutex_unlock(&gw->mutex);

        /* sACN receivers */
        for (int u = 0; u < ocfg->num_universes; u++)
            if (!config_find_universe(ncfg, ocfg->universes[u].id))
                sacn_recv_remove_universe(ocfg->universes[u].id);
        for (int u = 0; u < ncfg->num_universes; u++)
            if (!sacn_recv_has_universe(ncfg->universes[u].id) &&
                sacn_recv_add_universe(ncfg->universes[u].id, on_universe_data,
                                       on_source_lost, gw) != 0)
                LOG_ERROR("Failed to create receiver for universe %u",
                          ncfg->universes[u].id);
        if (ncfg->sacn_timeout_ms != ocfg->sacn_timeout_ms)
            sacn_recv_set_timeout(ncfg->sacn_timeout_ms);

        config_print(ncfg);
        free(ocfg);
    } else {
        free(ncfg);
        free(njson);
    }
    return result;
}

/* Radio change not confirmed in time (or revert asked): back to the saved
 * configuration, which the file still holds */
static void revert_trial(gw_ctx_t *gw, char *json)
{
    if (!json) return;
    config_issues_t iss;
    app_config_t   *cfg = (app_config_t *)malloc(sizeof(*cfg));
    if (!cfg || config_parse(json, cfg, &iss) != 0) {
        LOG_ERROR("Radio: cannot parse the configuration to revert to");
        free(cfg);
        free(json);
        return;
    }
    gw_apply_overrides(gw, cfg);
    char msg[256];
    LOG_WARN("Radio: change not confirmed — back to channel %u", cfg->radio.channel);
    if (apply_config(gw, cfg, json, msg, sizeof(msg)) != 0)
        LOG_ERROR("Radio: revert failed: %s", msg);
}

/* Poll period: faster while a radio change is on trial (presence check) */
static int64_t poll_ivl_ns(const app_config_t *cfg, int trial)
{
    uint32_t ms = cfg->radio.poll_interval_ms;
    if (trial && ms > 100) ms = 100;
    return (int64_t)ms * 1000000LL;
}

/* Apply gw->req_cfg (D-Bus / SIGHUP request) and report to the requester */
static void apply_pending_config(gw_ctx_t *gw)
{
    pthread_mutex_lock(&gw->mutex);
    app_config_t *ncfg  = gw->req_cfg;
    char         *njson = gw->req_json;
    gw->req_cfg  = NULL;
    gw->req_json = NULL;
    pthread_mutex_unlock(&gw->mutex);
    if (!ncfg) return;

    char msg[256];
    int  result = apply_config(gw, ncfg, njson, msg, sizeof(msg));

    pthread_mutex_lock(&gw->mutex);
    gw->req_result = result;
    snprintf(gw->req_msg, sizeof(gw->req_msg), "%s", msg);
    gw->req_state = REQ_DONE;
    pthread_cond_broadcast(&gw->req_cond);
    pthread_mutex_unlock(&gw->mutex);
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
        "  %-32s %s\n"
        "\n"
        "Data rates: 250kbps | 1mbps | 2mbps\n"
        "\n"
        "Configuration file: JSON (created with built-in defaults if absent).\n"
        "Reload it without restarting: SIGHUP, or D-Bus (busctl call\n"
        "org.orchestra.Gateway1 /org/orchestra/Gateway1 org.orchestra.Gateway1 Reload).\n"
        "\n"
        "Examples:\n"
        "  %s -v -f /tmp/myconf.json\n"
        "  %s --dry-run -v            # validate sACN reception without radio\n"
        "  %s --channel 40 --repeat-count 2\n",
        prog,
        "-h, --help",            "Show this help and exit",
        "-V, --version",         "Show version and exit",
        "-v, --verbose",         "Enable debug output",
        "-n, --dry-run",         "Disable radio — log TX instead (sACN validation)",
        "-f, --config FILE",     "Configuration file",
        "-c, --channel N",       "RF channel override (0-83, ISM band)",
        "-R, --data-rate RATE",  "RF data rate override",
        "-r, --repeat-count N",  "Extra TX repetitions per packet",
        "-t, --sacn-timeout MS", "sACN source-loss timeout in ms",
        "-s, --stats-interval S","Statistics print interval (seconds)",
        "-C, --check-config FILE","Validate a configuration file and exit (0 = valid)",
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

/* Validate a configuration file strictly, print the problems */
static int check_config(const char *path)
{
    char *json = config_read_file(path);
    if (!json) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return 2;
    }
    static app_config_t    cfg;
    static config_issues_t iss;
    config_parse(json, &cfg, &iss);
    free(json);
    for (int i = 0; i < iss.count && i < CONFIG_MAX_ISSUES; i++)
        printf("%s: %s\n", path, iss.msg[i]);
    if (iss.count > CONFIG_MAX_ISSUES)
        printf("%s: ... %d more problem(s)\n", path, iss.count - CONFIG_MAX_ISSUES);
    if (iss.count == 0)
        printf("%s: OK — %d node(s), %d universe(s)\n", path, cfg.num_nodes, cfg.num_universes);
    return iss.count ? 1 : 0;
}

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
        { "check-config",   required_argument, NULL, 'C' },
        { NULL, 0, NULL, 0 }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "hVvnf:c:R:r:t:s:C:", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'h': print_help(argv[0]); return 0;
        case 'V': printf("%s %s\n", APP_NAME, APP_VERSION); return 0;
        case 'C': return check_config(optarg);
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

    /* ---- Gateway context ---- */
    static gw_ctx_t gw;   /* large (retired nodes): not on the stack */
    gw.cfg_path   = config_path;
    gw.dry_run    = dry_run;
    gw.start_ns   = now_ns();
    gw.ov_channel = ov_channel;
    gw.ov_repeat  = ov_repeat;
    gw.ov_timeout = ov_timeout;
    gw.ov_rate    = ov_rate;

    /* ---- Load configuration (lenient at startup: problems are warnings) ---- */
    gw.cfg = (app_config_t *)malloc(sizeof(app_config_t));
    if (!gw.cfg || config_load(config_path, gw.cfg, &gw.cfg_json) != 0) {
        LOG_ERROR("Failed to load config from '%s'", config_path);
        return 1;
    }
    gw_apply_overrides(&gw, gw.cfg);
    config_print(gw.cfg);

    if (gw.cfg->num_universes == 0) { LOG_ERROR("No universes configured"); return 1; }
    if (gw.cfg->num_nodes     == 0) { LOG_WARN("No nodes configured"); }

    pthread_mutex_init(&gw.mutex, NULL);
    pthread_mutex_init(&gw.req_serial, NULL);

    /* Use CLOCK_MONOTONIC for the condition variables */
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&gw.cond, &cattr);
    pthread_cond_init(&gw.req_cond, &cattr);
    pthread_condattr_destroy(&cattr);

    /* Block SIGINT/SIGTERM/SIGHUP before any thread is created (the sACN
     * library threads inherit the mask) and hand them to the signal thread. */
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    sigaddset(&sigs, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &sigs, NULL);

    /* ---- Initialize sACN library ---- */
    if (sacn_recv_init(gw.cfg->sacn_timeout_ms) != 0) {
        LOG_ERROR("sACN initialization failed");
        return 1;
    }

    for (int i = 0; i < gw.cfg->num_universes; i++) {
        if (sacn_recv_add_universe(gw.cfg->universes[i].id,
                                   on_universe_data,
                                   on_source_lost,
                                   &gw) != 0) {
            LOG_ERROR("Failed to create receiver for universe %u",
                      gw.cfg->universes[i].id);
        }
    }

    /* ---- Initialize radio ---- */
    if (dry_run) {
        LOG_INFO("*** DRY-RUN mode — radio disabled, TX will be logged only ***");
    } else if (radio_init(&gw.cfg->radio) != 0) {
        LOG_ERROR("Radio initialization failed");
        sacn_recv_deinit();
        return 1;
    }

    /* ---- Control: signals, D-Bus (started once the radio is up) ---- */
    pthread_t sig_tid;
    if (pthread_create(&sig_tid, NULL, signal_thread, &gw) != 0) {
        LOG_ERROR("Failed to create signal thread");
        return 1;
    }
    pthread_detach(sig_tid);
    dbus_start(&gw);

    LOG_INFO("Gateway running — %d node(s), %d universe(s). Ctrl-C to stop.",
             gw.cfg->num_nodes, gw.cfg->num_universes);

    /* ---- Main loop ---- */
    /*
     * The main thread blocks on pthread_cond_timedwait() until:
     *   - on_universe_data() signals changed DMX for at least one node
     *   - on_source_lost() signals a blackout for a universe
     *   - the earliest per-node refresh deadline is reached
     *   - a configuration change is requested (applied between bursts)
     *   - signal_thread() requests shutdown
     * The TX queue is built under the lock and transmitted outside it.
     */

    node_packet_v1_t tx_queue[2 * CONFIG_MAX_NODES];   /* nodes + retired nodes */
    int64_t          tx_since[2 * CONFIG_MAX_NODES];   /* dirty_since_ns, 0 = refresh/off */
    const int64_t    stats_ivl_ns = (int64_t)stats_ivl * 1000000000LL;
    int64_t          stats_ref    = now_ns();

    node_packet_v1_t sync_pkt;
    uint8_t          sync_seq     = 0;
    int64_t          last_sync_ns = 0;   /* 0: send a keepalive right away */
    node_packet_v1_t poll_pkt;
    int64_t          last_poll_ns = 0;
    int              poll_idx     = 0;   /* round robin over the nodes */
    uint8_t          poll_token   = 0;
    int64_t          last_change_ns = 0;   /* last DMX change / override / off sent */
    int64_t          last_beacon_ns = 0;

    while (g_running) {

        pthread_mutex_lock(&gw.mutex);

        if (gw.req_state == REQ_WAITING && gw.req_cfg) {
            pthread_mutex_unlock(&gw.mutex);
            apply_pending_config(&gw);
            continue;
        }
        if (gw.scan_state == REQ_WAITING) {
            uint32_t ms = gw.scan_ms;
            pthread_mutex_unlock(&gw.mutex);
            uint16_t hits[RADIO_CHANNELS];
            int sweeps = radio_scan(ms, hits);   /* between bursts: TX FIFO empty */
            pthread_mutex_lock(&gw.mutex);
            memcpy(gw.scan_hits, hits, sizeof(hits));
            gw.scan_sweeps = sweeps;
            gw.scan_state  = REQ_DONE;
            pthread_cond_broadcast(&gw.req_cond);
            pthread_mutex_unlock(&gw.mutex);
            continue;
        }

        if (gw.survey_state == 1) {
            gw.survey_state = 2;
            pthread_mutex_unlock(&gw.mutex);
            survey_run(&gw);   /* blocking: the show output waits */
            last_beacon_ns = 0;
            continue;
        }

        /* Radio change on trial: deadline passed or revert asked */
        if (gw.trial && (gw.trial_revert || now_ns() >= gw.trial_deadline_ns)) {
            char *json = gw.trial_prev_json;
            gw.trial_prev_json = NULL;
            gw.trial           = 0;
            gw.trial_revert    = 0;
            pthread_mutex_unlock(&gw.mutex);
            revert_trial(&gw, json);
            continue;
        }

        /* Settings of the active configuration (only this thread swaps it) */
        app_config_t *cfg = gw.cfg;
        const int64_t refresh_ns  = (int64_t)cfg->refresh_interval_ms * 1000000LL;
        const int64_t coalesce_ns = (int64_t)cfg->coalesce_ms * 1000000LL;
        const int     sync_count  = cfg->radio.sync_count > 0 ? cfg->radio.sync_count : 0;

        if (!gw.pending && g_running) {
            /* Sleep until the next node is due for a refresh (at most one
             * refresh interval, which also paces the statistics output). */
            int64_t now      = now_ns();
            int64_t deadline = now + refresh_ns;
            for (int i = 0; i < cfg->num_nodes; i++) {
                const node_state_t *nd = &cfg->nodes[i];
                if (nd->initialized && nd->last_tx_ns + refresh_ns < deadline)
                    deadline = nd->last_tx_ns + refresh_ns;
            }
            if (sync_count && last_sync_ns + SYNC_KEEPALIVE_NS < deadline)
                deadline = last_sync_ns + SYNC_KEEPALIVE_NS;
            if (sync_count && cfg->radio.poll_interval_ms && cfg->num_polled) {
                int64_t next_poll = last_poll_ns + poll_ivl_ns(cfg, gw.trial);
                int64_t idle_end  = gw.trial ? 0 :
                                    last_change_ns + (int64_t)cfg->radio.poll_idle_ms * 1000000LL;
                if (idle_end > next_poll)
                    next_poll = idle_end;
                if (next_poll < deadline)
                    deadline = next_poll;
            }
            if (cfg->radio.beacon_interval_ms && !dry_run) {
                int64_t next_beacon = gw.beacon_now ? now :
                    last_beacon_ns + (int64_t)cfg->radio.beacon_interval_ms * 1000000LL;
                if (next_beacon < deadline)
                    deadline = next_beacon;
            }
            if (gw.trial && gw.trial_deadline_ns < deadline)
                deadline = gw.trial_deadline_ns;
            if (override_update(&gw.ov, now)) {
                if (override_animated(&gw.ov) && now + OVERRIDE_FRAME_NS < deadline)
                    deadline = now + OVERRIDE_FRAME_NS;
                /* expiry of a timed override */
                if (gw.ov.identify_addr && gw.ov.identify_until_ns < deadline)
                    deadline = gw.ov.identify_until_ns;
                if (gw.ov.pattern && gw.ov.pattern_until_ns && gw.ov.pattern_until_ns < deadline)
                    deadline = gw.ov.pattern_until_ns;
            }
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
        while (gw.pending && g_running && coalesce_ns > 0 && gw.req_state != REQ_WAITING &&
               gw.scan_state != REQ_WAITING && gw.survey_state != 1) {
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
        if ((gw.req_state == REQ_WAITING && gw.req_cfg) || gw.scan_state == REQ_WAITING ||
            gw.survey_state == 1 || (gw.trial && (gw.trial_revert || now_ns() >= gw.trial_deadline_ns))) {
            pthread_mutex_unlock(&gw.mutex);
            continue;   /* configuration change / scan / revert first */
        }
        const int trial       = gw.trial;
        const int beacon_now  = gw.beacon_now;
        gw.beacon_now = 0;

        /* Snapshot what has to be sent: blackouts, changes, due refreshes */
        gw.pending = 0;
        int     tx_count = 0;
        int64_t now      = now_ns();
        int     changes  = gw.num_retired;   /* packets that are not plain refreshes */

        for (int i = 0; i < gw.num_retired; i++) {
            tx_since[tx_count] = 0;
            node_build_off_packet(&gw.retired[i], &tx_queue[tx_count++]);
        }
        gw.num_retired = 0;

        int ov_on = override_update(&gw.ov, now);

        for (int i = 0; i < cfg->num_nodes; i++) {
            node_state_t *nd = &cfg->nodes[i];
            tx_since[tx_count] = 0;

            /* Overrides: sent when their content changes, refreshed like
             * DMX; the DMX buffer and flags are kept for later */
            uint8_t orgb[NODE_CHANNELS];
            if (ov_on && override_rgb(&gw.ov, nd, i, cfg->num_nodes, now, orgb)) {
                int changed = !nd->overridden || memcmp(orgb, nd->sent_rgb, NODE_CHANNELS) != 0;
                if (changed || now - nd->last_tx_ns >= refresh_ns) {
                    node_build_packet_rgb(nd, orgb, &tx_queue[tx_count++]);
                    changes += changed;
                    nd->overridden = true;
                    nd->last_tx_ns = now;
                }
                continue;
            }
            if (nd->overridden) {
                /* Override over: back to the DMX state */
                nd->overridden = false;
                if (nd->initialized) {
                    nd->dirty          = true;
                    nd->dirty_since_ns = 0;   /* not a DMX change: no latency sample */
                } else {
                    nd->off_pending = true;
                }
            }

            if (nd->off_pending) {
                node_build_off_packet(nd, &tx_queue[tx_count++]);
                nd->off_pending = false;
                changes++;
            } else if (nd->dirty) {
                changes++;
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
        /* Uplink: the last SYNC of the burst asks one node to reply (a
         * SYNC-only burst when nothing else is due). Free radio only: no
         * poll while DMX changes are flowing, so a show never waits for one */
        if (changes)
            last_change_ns = now;
        int want_poll = sync_count && !dry_run && cfg->radio.poll_interval_ms &&
                        cfg->num_polled > 0 &&
                        now - last_poll_ns >= poll_ivl_ns(cfg, trial) &&
                        (trial || ((changes == 0 || cfg->radio.poll_idle_ms == 0) &&
                                   now - last_change_ns >= (int64_t)cfg->radio.poll_idle_ms * 1000000LL));
        int with_sync = sync_count &&
                        (tx_count > 0 || want_poll || now - last_sync_ns >= SYNC_KEEPALIVE_NS);
        if (with_sync)
            node_build_sync_packet(++sync_seq, &sync_pkt, 0, 0);

        int64_t burst_start = now_ns();
        if (tx_count > 0 || with_sync) {
            send_burst(tx_queue, tx_count, with_sync ? &sync_pkt : NULL,
                       want_poll ? sync_count - 1 : sync_count, dry_run);
            if (want_poll) {
                /* next node in turn, skipping "poll": false (num_polled > 0) */
                node_state_t *pn;
                do {
                    poll_idx %= cfg->num_nodes;
                    pn = &cfg->nodes[poll_idx++];
                } while (pn->no_poll);
                if (cfg->radio.poll_only)
                    for (int k = 0; k < cfg->num_nodes; k++)
                        if (cfg->nodes[k].address == cfg->radio.poll_only) pn = &cfg->nodes[k];
                node_build_sync_packet(sync_seq, &poll_pkt, pn->address, ++poll_token);
                node_reply_v1_t reply;
                uint32_t rtt = 0;
                int64_t  p0  = now_ns();
                int r = radio_poll(&poll_pkt, sizeof(poll_pkt), cfg->radio.poll_window_us,
                                   &reply, NODE_REPLY_SIZE, &rtt);
                int64_t  p1  = now_ns();
                int ok = r == 1 && reply.magic == NODE_REPLY_MAGIC &&
                         reply.addr == pn->address && reply.token == poll_token;
                stats_poll(p1 - p0, ok, ok ? rtt : 0);
                pthread_mutex_lock(&gw.mutex);
                pn->uplink.polls++;
                if (ok) node_uplink_reply(pn, &reply, rtt, p1);
                else    pn->uplink.miss_streak++;
                pthread_mutex_unlock(&gw.mutex);
                if (r == 1 && !ok)
                    LOG_DEBUG("Uplink: unexpected reply (magic %02x addr %u token %u)",
                              reply.magic, reply.addr, reply.token);
                last_poll_ns = p1;
            }
            if (with_sync)
                last_sync_ns = now_ns();
        }

        /* Channel beacon: the working channel, on it and on the home channel
         * (lost nodes look there). Not while DMX changes flow, unless it is
         * long overdue. */
        const int64_t beacon_ns = (int64_t)cfg->radio.beacon_interval_ms * 1000000LL;
        if (!dry_run && beacon_ns &&
            (beacon_now || (now - last_beacon_ns >= beacon_ns &&
                            (changes == 0 || now - last_beacon_ns >= 3 * beacon_ns)))) {
            node_packet_v1_t bc;
            node_build_chan_packet(&bc, NODE_CHAN_BEACON, cfg->radio.channel,
                                   (uint8_t)cfg->radio.data_rate,
                                   trial ? 0 : NODE_CHAN_CONFIRMED, 0);
            radio_send(&bc, sizeof(bc));
            if (cfg->radio.home_channel != cfg->radio.channel ||
                cfg->radio.home_data_rate != cfg->radio.data_rate)
                radio_send_on(cfg->radio.home_channel, cfg->radio.home_data_rate,
                              &bc, sizeof(bc), 2);
            last_beacon_ns = now_ns();
            g_stats.radio_beacons++;
        }
        now = now_ns();

        /* --- Statistics --- */
        if (tx_count > 0) {
            int repeats = (cfg->radio.repeat_count > 0) ? cfg->radio.repeat_count : 0;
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
    dbus_stop();

    /* A request that arrived meanwhile is answered, not left hanging */
    pthread_mutex_lock(&gw.mutex);
    if (gw.req_state == REQ_WAITING) {
        free(gw.req_cfg);
        free(gw.req_json);
        gw.req_cfg    = NULL;
        gw.req_json   = NULL;
        gw.req_result = -2;
        snprintf(gw.req_msg, sizeof(gw.req_msg), "gateway shutting down");
        gw.req_state  = REQ_DONE;
        pthread_cond_broadcast(&gw.req_cond);
    }
    pthread_mutex_unlock(&gw.mutex);

    if (!dry_run) {
        LOG_INFO("Sending blackout...");
        app_config_t *cfg = gw.cfg;
        node_packet_v1_t off[CONFIG_MAX_NODES];
        for (int i = 0; i < cfg->num_nodes; i++)
            node_build_off_packet(&cfg->nodes[i], &off[i]);
        node_packet_v1_t sync;
        node_build_sync_packet(++sync_seq, &sync, 0, 0);
        radio_send_burst(off, cfg->num_nodes, sizeof(off[0]), &sync,
                         cfg->radio.sync_count > 0 ? cfg->radio.sync_count : 0);
    }

    sacn_recv_deinit();
    if (!dry_run) radio_close();

    stats_print();
    LOG_INFO("Goodbye.");
    return 0;
}
