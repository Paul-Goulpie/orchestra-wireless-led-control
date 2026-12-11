/*
 * sacn.c — sACN receiver using the ETC Labs sACN library (libsACN v4).
 *
 * The library spawns its own receiver thread and calls our callbacks
 * when data arrives or sources are lost.
 *
 * https://github.com/ETCLabs/sACN
 */

#include "sacn.h"
#include "log.h"

#include <sacn/receiver.h>
#include <sacn/common.h>
#include <etcpal/error.h>

#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

#define MAX_RECEIVERS 32

/*
 * Per-receiver context. Slots never move (the library keeps a pointer to
 * the entry as callback context): a removed receiver frees its slot.
 */
typedef struct {
    int             used;
    sacn_receiver_t handle;
    uint16_t        universe_id;
    sacn_data_cb_t  data_cb;
    sacn_lost_cb_t  lost_cb;
    void           *ctx;
    /* Reception state, protected by g_info_lock */
    int             active;
    char            source_name[64];
    char            source_ip[48];
    uint64_t        packets;
    int64_t         last_rx_ns;
} recv_entry_t;

static recv_entry_t    g_entries[MAX_RECEIVERS];
static pthread_mutex_t g_info_lock = PTHREAD_MUTEX_INITIALIZER;

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static recv_entry_t *find_entry(uint16_t universe_id)
{
    for (int i = 0; i < MAX_RECEIVERS; i++)
        if (g_entries[i].used && g_entries[i].universe_id == universe_id)
            return &g_entries[i];
    return NULL;
}

/* -----------------------------------------------------------------------
 * Internal sACN callbacks (called from the library's receiver thread)
 * --------------------------------------------------------------------- */

static void on_universe_data(sacn_receiver_t            handle,
                             const EtcPalSockAddr       *src_addr,
                             const SacnRemoteSource     *src_info,
                             const SacnRecvUniverseData *data,
                             void                       *ctx)
{
    (void)handle;

    /* Only process null-start-code DMX frames */
    if (data->start_code != kSacnStartcodeDmx)
        return;

    /* Skip packets received during the sampling period */
    if (data->is_sampling)
        return;

    recv_entry_t *e = (recv_entry_t *)ctx;

    pthread_mutex_lock(&g_info_lock);
    e->active = 1;
    e->packets++;
    e->last_rx_ns = mono_ns();
    if (src_info && strcmp(e->source_name, src_info->name) != 0)
        snprintf(e->source_name, sizeof(e->source_name), "%s", src_info->name);
    if (src_addr)
        etcpal_ip_to_string(&src_addr->ip, e->source_ip);
    pthread_mutex_unlock(&g_info_lock);

    if (e->data_cb)
        e->data_cb(data->universe_id,
                   data->values,
                   (uint16_t)data->slot_range.start_address,
                   (uint16_t)data->slot_range.address_count,
                   e->ctx);
}

static void on_sampling_period_ended(sacn_receiver_t handle, uint16_t universe, void *ctx)
{
    (void)handle; (void)universe; (void)ctx;
    /* sampling period end — no action needed */
}

static void on_sources_lost(sacn_receiver_t    handle,
                            uint16_t           universe,
                            const SacnLostSource *lost_sources,
                            size_t              num_lost_sources,
                            void               *ctx)
{
    (void)handle;

    for (size_t i = 0; i < num_lost_sources; i++) {
        LOG_WARN("sACN: source '%s' lost on universe %u (%s)",
                 lost_sources[i].name,
                 universe,
                 lost_sources[i].terminated ? "terminated" : "timeout");
    }

    recv_entry_t *e = (recv_entry_t *)ctx;
    pthread_mutex_lock(&g_info_lock);
    e->active = 0;
    pthread_mutex_unlock(&g_info_lock);
    if (e->lost_cb)
        e->lost_cb(universe, e->ctx);
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

int sacn_recv_init(uint32_t source_timeout_ms)
{
    etcpal_error_t err = sacn_init(NULL, NULL);
    if (err != kEtcPalErrOk) {
        LOG_ERROR("sacn_init: %s", etcpal_strerror(err));
        return -1;
    }
    sacn_receiver_set_expired_wait(source_timeout_ms);
    LOG_INFO("sACN library initialized (source timeout: %u ms)", source_timeout_ms);
    return 0;
}

int sacn_recv_add_universe(uint16_t       universe_id,
                           sacn_data_cb_t data_cb,
                           sacn_lost_cb_t lost_cb,
                           void          *ctx)
{
    if (find_entry(universe_id)) {
        LOG_WARN("sACN receiver for universe %u already exists", universe_id);
        return 0;
    }
    recv_entry_t *e = NULL;
    for (int i = 0; i < MAX_RECEIVERS && !e; i++)
        if (!g_entries[i].used)
            e = &g_entries[i];
    if (!e) {
        LOG_ERROR("sacn_recv_add_universe: max receivers (%d) reached", MAX_RECEIVERS);
        return -1;
    }

    pthread_mutex_lock(&g_info_lock);
    memset(e, 0, sizeof(*e));
    e->universe_id = universe_id;
    e->data_cb     = data_cb;
    e->lost_cb     = lost_cb;
    e->ctx         = ctx;
    pthread_mutex_unlock(&g_info_lock);

    SacnReceiverConfig cfg;
    sacn_receiver_config_init(&cfg);
    cfg.universe_id                   = universe_id;
    cfg.callbacks.universe_data        = on_universe_data;
    cfg.callbacks.sources_lost         = on_sources_lost;
    cfg.callbacks.sampling_period_ended = on_sampling_period_ended;
    cfg.callbacks.context              = e;
    cfg.flags                         = kSacnReceiverOptsFilterPreviewData;
    cfg.ip_supported                  = kSacnIpV4Only;

    etcpal_error_t err = sacn_receiver_create(&cfg, &e->handle, NULL);
    if (err != kEtcPalErrOk) {
        LOG_ERROR("sacn_receiver_create(universe=%u): %s",
                  universe_id, etcpal_strerror(err));
        return -1;
    }

    e->used = 1;
    LOG_INFO("sACN receiver created for universe %u", universe_id);
    return 0;
}

int sacn_recv_remove_universe(uint16_t universe_id)
{
    recv_entry_t *e = find_entry(universe_id);
    if (!e) return -1;
    /* Returns once no callback for this receiver is running */
    sacn_receiver_destroy(e->handle);
    pthread_mutex_lock(&g_info_lock);
    e->used = 0;
    pthread_mutex_unlock(&g_info_lock);
    LOG_INFO("sACN receiver removed for universe %u", universe_id);
    return 0;
}

int sacn_recv_has_universe(uint16_t universe_id)
{
    return find_entry(universe_id) != NULL;
}

void sacn_recv_set_timeout(uint32_t source_timeout_ms)
{
    sacn_receiver_set_expired_wait(source_timeout_ms);
    LOG_INFO("sACN source timeout: %u ms", source_timeout_ms);
}

int sacn_recv_get_info(sacn_universe_info_t *out, int max)
{
    int n = 0;
    pthread_mutex_lock(&g_info_lock);
    for (int i = 0; i < MAX_RECEIVERS && n < max; i++) {
        const recv_entry_t *e = &g_entries[i];
        if (!e->used) continue;
        sacn_universe_info_t *o = &out[n++];
        o->universe_id = e->universe_id;
        o->active      = e->active;
        o->packets     = e->packets;
        o->last_rx_ns  = e->last_rx_ns;
        memcpy(o->source_name, e->source_name, sizeof(o->source_name));
        memcpy(o->source_ip,   e->source_ip,   sizeof(o->source_ip));
    }
    pthread_mutex_unlock(&g_info_lock);
    return n;
}

void sacn_recv_deinit(void)
{
    for (int i = 0; i < MAX_RECEIVERS; i++)
        if (g_entries[i].used) {
            sacn_receiver_destroy(g_entries[i].handle);
            g_entries[i].used = 0;
        }
    sacn_deinit();
    LOG_INFO("sACN library deinitialized");
}
