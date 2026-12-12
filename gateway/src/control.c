/*
 * control.c — control API of the running gateway: configuration change
 * requests (handed to the main thread) and JSON status documents.
 * Used by the D-Bus interface and the SIGHUP handler.
 */

#include "gateway.h"
#include "version.h"
#include "sacn.h"
#include "radio.h"
#include "stats.h"
#include "log.h"
#include "survey.h"

#include <cjson/cJSON.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long a requester waits for the main thread (a 250 kbps burst takes
 * ~175 ms, a radio re-initialization a few hundred ms) */
#define REQ_TIMEOUT_NS (5LL * 1000000000LL)

int64_t gw_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void gw_apply_overrides(const gw_ctx_t *gw, app_config_t *cfg)
{
    if (gw->ov_channel >= 0 && gw->ov_channel <= RADIO_CHANNEL_MAX) cfg->radio.channel      = (uint8_t)gw->ov_channel;
    if (gw->ov_repeat  >= 0)                          cfg->radio.repeat_count = gw->ov_repeat;
    if (gw->ov_timeout >= 0)                          cfg->sacn_timeout_ms    = (uint32_t)gw->ov_timeout;
    if (gw->ov_rate) {
        if      (strcmp(gw->ov_rate, "250kbps") == 0) cfg->radio.data_rate = RADIO_RATE_250KBPS;
        else if (strcmp(gw->ov_rate, "2mbps")   == 0) cfg->radio.data_rate = RADIO_RATE_2MBPS;
        else                                          cfg->radio.data_rate = RADIO_RATE_1MBPS;
    }
}

/* -----------------------------------------------------------------------
 * Configuration change requests
 * --------------------------------------------------------------------- */

static int hand_over(gw_ctx_t *gw, app_config_t *cfg, char *json,
                     char *msg, size_t msg_len)
{
    pthread_mutex_lock(&gw->mutex);
    gw->req_cfg    = cfg;
    gw->req_json   = json;
    gw->req_state  = REQ_WAITING;
    gw->req_result = -1;
    gw->req_msg[0] = '\0';
    pthread_cond_signal(&gw->cond);

    int64_t deadline = gw_now_ns() + REQ_TIMEOUT_NS;
    struct timespec ts = { .tv_sec  = (time_t)(deadline / 1000000000LL),
                           .tv_nsec = (long)(deadline % 1000000000LL) };
    int rc = 0;
    while (gw->req_state != REQ_DONE && rc != ETIMEDOUT)
        rc = pthread_cond_timedwait(&gw->req_cond, &gw->mutex, &ts);

    int result;
    if (gw->req_state == REQ_DONE) {
        result = gw->req_result;
        snprintf(msg, msg_len, "%s", gw->req_msg);
        gw->req_state = REQ_IDLE;
    } else {
        /* Still waiting (main thread stuck?): withdraw the request if it
         * has not been picked up yet */
        if (gw->req_cfg == cfg) {
            gw->req_cfg   = NULL;
            gw->req_json  = NULL;
            gw->req_state = REQ_IDLE;
            free(cfg);
            free(json);
        }
        snprintf(msg, msg_len, "timeout: the main thread did not apply the configuration");
        result = -2;
    }
    pthread_mutex_unlock(&gw->mutex);
    return result;
}

int gw_apply_json(gw_ctx_t *gw, const char *json, int persist,
                  config_issues_t *iss, char *msg, size_t msg_len)
{
    iss->count = 0;
    msg[0]     = '\0';

    app_config_t *cfg = (app_config_t *)malloc(sizeof(*cfg));
    char         *dup = strdup(json);
    if (!cfg || !dup) {
        free(cfg); free(dup);
        snprintf(msg, msg_len, "out of memory");
        return -2;
    }
    if (config_parse(json, cfg, iss) != 0 || iss->count > 0) {
        free(cfg); free(dup);
        snprintf(msg, msg_len, "invalid configuration (%d problem(s))", iss->count);
        LOG_WARN("Configuration rejected: %s", msg);
        return -1;
    }
    gw_apply_overrides(gw, cfg);

    pthread_mutex_lock(&gw->req_serial);

    /* A channel / data rate change asked by an operator goes on trial: the
     * nodes follow it, the file keeps the previous configuration until the
     * change is confirmed (else it is reverted) */
    pthread_mutex_lock(&gw->mutex);
    if (gw->trial || gw->survey_state) {
        int survey = gw->survey_state;
        pthread_mutex_unlock(&gw->mutex);
        pthread_mutex_unlock(&gw->req_serial);
        free(cfg); free(dup);
        snprintf(msg, msg_len, survey ? "a radio survey is running: wait for it or cancel it" :
                 "a radio channel change is awaiting confirmation: keep or revert it first");
        LOG_WARN("Configuration not applied: %s", msg);
        return -2;
    }
    const radio_config_t *cur = &gw->cfg->radio;
    int trial = persist && !gw->dry_run && cfg->radio.beacon_interval_ms > 0 &&
                (cfg->radio.channel != cur->channel || cfg->radio.data_rate != cur->data_rate);
    if (trial) {
        gw->trial_prev_json    = strdup(gw->cfg_json ? gw->cfg_json : "");
        gw->trial_from_channel = cur->channel;
        gw->trial_from_rate    = cur->data_rate;
        gw->trial_deadline_ns  = gw_now_ns() + (GW_RADIO_TRIAL_S + 1) * 1000000000LL;
        gw->trial_revert       = 0;
        gw->trial              = gw->trial_prev_json != NULL;
        persist                = 0;   /* written on confirmation */
    }
    pthread_mutex_unlock(&gw->mutex);

    char *old_json = NULL;
    if (persist) {
        pthread_mutex_lock(&gw->mutex);
        old_json = strdup(gw->cfg_json ? gw->cfg_json : "");
        pthread_mutex_unlock(&gw->mutex);
        if (!old_json || config_write_file(gw->cfg_path, json) != 0) {
            snprintf(msg, msg_len, "cannot write %s: %s", gw->cfg_path, strerror(errno));
            pthread_mutex_unlock(&gw->req_serial);
            free(old_json); free(cfg); free(dup);
            return -2;
        }
    }

    int rc = hand_over(gw, cfg, dup, msg, msg_len);   /* takes cfg and dup */

    if (rc != 0 && persist) {
        /* Not applied: the file must keep describing what is running */
        if (old_json[0] && config_write_file(gw->cfg_path, old_json) != 0)
            LOG_ERROR("Cannot restore %s: %s", gw->cfg_path, strerror(errno));
    }
    if (trial) {
        pthread_mutex_lock(&gw->mutex);
        if (rc != 0) {
            gw->trial = 0;
            free(gw->trial_prev_json);
            gw->trial_prev_json = NULL;
        } else {
            gw->trial_deadline_ns = gw_now_ns() + GW_RADIO_TRIAL_S * 1000000000LL;
            size_t l = strlen(msg);
            snprintf(msg + l, msg_len - l, " — radio change on trial: keep it within %d s "
                     "or it is reverted", GW_RADIO_TRIAL_S);
        }
        pthread_mutex_unlock(&gw->mutex);
    }
    pthread_mutex_unlock(&gw->req_serial);
    free(old_json);

    if (rc == 0)
        LOG_INFO("Configuration applied%s: %s", persist ? " and saved" : "", msg);
    else
        LOG_WARN("Configuration not applied: %s", msg);
    return rc;
}

int gw_confirm_radio(gw_ctx_t *gw, char *msg, size_t msg_len)
{
    pthread_mutex_lock(&gw->req_serial);
    pthread_mutex_lock(&gw->mutex);
    if (!gw->trial || gw->trial_revert) {
        pthread_mutex_unlock(&gw->mutex);
        pthread_mutex_unlock(&gw->req_serial);
        snprintf(msg, msg_len, "no radio change awaiting confirmation");
        return -1;
    }
    char *json = strdup(gw->cfg_json ? gw->cfg_json : "");
    pthread_mutex_unlock(&gw->mutex);

    int rc = 0;
    if (!json || config_write_file(gw->cfg_path, json) != 0) {
        snprintf(msg, msg_len, "cannot write %s: %s", gw->cfg_path, strerror(errno));
        rc = -2;
    } else {
        pthread_mutex_lock(&gw->mutex);
        if (gw->trial) {   /* the deadline may have passed meanwhile */
            gw->trial = 0;
            free(gw->trial_prev_json);
            gw->trial_prev_json = NULL;
            gw->beacon_now = 1;   /* nodes store the channel right away */
            pthread_cond_signal(&gw->cond);
            snprintf(msg, msg_len, "radio change kept and saved");
        } else {
            snprintf(msg, msg_len, "too late: the radio change was reverted");
            rc = -1;
        }
        pthread_mutex_unlock(&gw->mutex);
    }
    pthread_mutex_unlock(&gw->req_serial);
    free(json);
    if (rc == 0) LOG_INFO("Radio: %s", msg);
    else         LOG_WARN("Radio: confirmation failed: %s", msg);
    return rc;
}

int gw_revert_radio(gw_ctx_t *gw, char *msg, size_t msg_len)
{
    pthread_mutex_lock(&gw->mutex);
    int rc = -1;
    if (gw->trial) {
        gw->trial_revert = 1;
        pthread_cond_signal(&gw->cond);
        snprintf(msg, msg_len, "reverting the radio change");
        rc = 0;
    } else {
        snprintf(msg, msg_len, "no radio change awaiting confirmation");
    }
    pthread_mutex_unlock(&gw->mutex);
    return rc;
}

int gw_reload(gw_ctx_t *gw, config_issues_t *iss, char *msg, size_t msg_len)
{
    iss->count = 0;
    char *json = config_read_file(gw->cfg_path);
    if (!json) {
        snprintf(msg, msg_len, "cannot read %s: %s", gw->cfg_path, strerror(errno));
        LOG_WARN("Reload: %s", msg);
        return -2;
    }
    LOG_INFO("Reloading %s", gw->cfg_path);
    int rc = gw_apply_json(gw, json, 0, iss, msg, msg_len);
    for (int i = 0; i < iss->count && i < CONFIG_MAX_ISSUES; i++)
        LOG_WARN("Reload: %s", iss->msg[i]);
    free(json);
    return rc;
}

/* -----------------------------------------------------------------------
 * Overrides
 * --------------------------------------------------------------------- */

#define OVERRIDE_MAX_S 3600

static void wake_main(gw_ctx_t *gw)
{
    if (!gw->pending)
        gw->pending_since_ns = gw_now_ns();
    gw->pending = 1;
    pthread_cond_signal(&gw->cond);
}

int gw_identify(gw_ctx_t *gw, int address, uint32_t seconds)
{
    if (seconds > OVERRIDE_MAX_S) seconds = OVERRIDE_MAX_S;
    pthread_mutex_lock(&gw->mutex);
    int found = 0;
    for (int i = 0; i < gw->cfg->num_nodes; i++)
        if (gw->cfg->nodes[i].address == address) found = 1;
    if (found || seconds == 0) {
        int64_t now = gw_now_ns();
        if (seconds) {
            gw->ov.identify_addr     = (uint8_t)address;
            gw->ov.identify_until_ns = now + (int64_t)seconds * 1000000000LL;
            gw->ov.epoch_ns          = now;   /* blink starts lit */
        } else if (gw->ov.identify_addr == address || address == 0) {
            gw->ov.identify_addr = 0;
        }
        wake_main(gw);
    }
    pthread_mutex_unlock(&gw->mutex);
    if (!found && seconds) return -1;
    if (seconds)
        LOG_INFO("Identify node %d for %u s", address, seconds);
    else
        LOG_INFO("Identify stopped");
    return 0;
}

void gw_set_blackout(gw_ctx_t *gw, int on)
{
    pthread_mutex_lock(&gw->mutex);
    int changed = gw->ov.blackout != !!on;
    gw->ov.blackout = !!on;
    wake_main(gw);
    pthread_mutex_unlock(&gw->mutex);
    if (changed)
        LOG_WARN("Blackout %s", on ? "ON — DMX output suspended" : "off — DMX output restored");
}

int gw_set_pattern(gw_ctx_t *gw, const char *name, uint32_t seconds)
{
    int p = pattern_from_name(name);
    if (p < 0) return -1;
    if (seconds > OVERRIDE_MAX_S) seconds = OVERRIDE_MAX_S;
    pthread_mutex_lock(&gw->mutex);
    int64_t now = gw_now_ns();
    gw->ov.pattern          = (pattern_t)p;
    gw->ov.pattern_until_ns = (p && seconds) ? now + (int64_t)seconds * 1000000000LL : 0;
    gw->ov.epoch_ns         = now;
    wake_main(gw);
    pthread_mutex_unlock(&gw->mutex);
    if (p)
        LOG_WARN("Test pattern '%s'%s — DMX output suspended", pattern_name((pattern_t)p),
                 seconds ? "" : " until stopped");
    else
        LOG_WARN("Test pattern off — DMX output restored");
    return 0;
}

/* -----------------------------------------------------------------------
 * Spectrum scan
 * --------------------------------------------------------------------- */

#define SCAN_MIN_MS 100
#define SCAN_MAX_MS 1500

int gw_scan(gw_ctx_t *gw, uint32_t duration_ms, uint16_t *hits, char *msg, size_t msg_len)
{
    msg[0] = '\0';
    if (gw->dry_run) {
        snprintf(msg, msg_len, "no radio in dry-run mode");
        return -1;
    }
    if (duration_ms < SCAN_MIN_MS) duration_ms = SCAN_MIN_MS;
    if (duration_ms > SCAN_MAX_MS) duration_ms = SCAN_MAX_MS;

    pthread_mutex_lock(&gw->req_serial);
    pthread_mutex_lock(&gw->mutex);
    if (gw->survey_state) {
        pthread_mutex_unlock(&gw->mutex);
        pthread_mutex_unlock(&gw->req_serial);
        snprintf(msg, msg_len, "a radio survey is running");
        return -1;
    }
    gw->scan_ms     = duration_ms;
    gw->scan_sweeps = -1;
    gw->scan_state  = REQ_WAITING;
    pthread_cond_signal(&gw->cond);

    int64_t deadline = gw_now_ns() + REQ_TIMEOUT_NS;
    struct timespec ts = { .tv_sec  = (time_t)(deadline / 1000000000LL),
                           .tv_nsec = (long)(deadline % 1000000000LL) };
    int rc = 0;
    while (gw->scan_state != REQ_DONE && rc != ETIMEDOUT)
        rc = pthread_cond_timedwait(&gw->req_cond, &gw->mutex, &ts);

    int sweeps = -1;
    if (gw->scan_state == REQ_DONE) {
        sweeps = gw->scan_sweeps;
        memcpy(hits, gw->scan_hits, sizeof(gw->scan_hits));
        if (sweeps < 0) snprintf(msg, msg_len, "radio not available");
    } else {
        snprintf(msg, msg_len, "timeout: the main thread did not run the scan");
    }
    gw->scan_state = REQ_IDLE;
    pthread_mutex_unlock(&gw->mutex);
    pthread_mutex_unlock(&gw->req_serial);
    if (sweeps >= 0)
        LOG_INFO("Radio scan: %u ms, %d sweep(s)", duration_ms, sweeps);
    return sweeps;
}

/* -----------------------------------------------------------------------
 * Radio survey
 * --------------------------------------------------------------------- */

int gw_survey_start(gw_ctx_t *gw, const char *json, char *msg, size_t msg_len)
{
    if (gw->dry_run) {
        snprintf(msg, msg_len, "no radio in dry-run mode");
        return -1;
    }
    survey_params_t *p = (survey_params_t *)malloc(sizeof(*p));
    if (!p) {
        snprintf(msg, msg_len, "out of memory");
        return -1;
    }
    if (survey_parse_params(json, p, msg, msg_len) != 0) {
        free(p);
        return -1;
    }
    pthread_mutex_lock(&gw->req_serial);
    pthread_mutex_lock(&gw->mutex);
    int rc = -1;
    if (gw->survey_state)
        snprintf(msg, msg_len, "a radio survey is already running");
    else if (gw->trial)
        snprintf(msg, msg_len, "a radio channel change is awaiting confirmation: "
                 "keep or revert it first");
    else {
        free(gw->survey_params);
        gw->survey_params = p;
        p = NULL;
        free(gw->survey_json);
        gw->survey_json   = strdup("{\"state\":\"starting\",\"message\":\"starting\"}");
        gw->survey_cancel = 0;
        gw->survey_state  = 1;
        pthread_cond_signal(&gw->cond);
        snprintf(msg, msg_len, "radio survey started");
        rc = 0;
    }
    pthread_mutex_unlock(&gw->mutex);
    pthread_mutex_unlock(&gw->req_serial);
    free(p);
    if (rc == 0) LOG_INFO("Radio survey requested");
    return rc;
}

int gw_survey_cancel(gw_ctx_t *gw)
{
    pthread_mutex_lock(&gw->mutex);
    int rc = gw->survey_state ? 0 : -1;
    if (rc == 0) gw->survey_cancel = 1;
    pthread_mutex_unlock(&gw->mutex);
    return rc;
}

char *gw_survey_json(gw_ctx_t *gw)
{
    pthread_mutex_lock(&gw->mutex);
    char *s = strdup(gw->survey_json ? gw->survey_json : "{\"state\":\"idle\"}");
    pthread_mutex_unlock(&gw->mutex);
    return s;
}

uint32_t gw_config_generation(gw_ctx_t *gw)
{
    pthread_mutex_lock(&gw->mutex);
    uint32_t g = gw->cfg_generation;
    pthread_mutex_unlock(&gw->mutex);
    return g;
}

/* -----------------------------------------------------------------------
 * JSON documents
 * --------------------------------------------------------------------- */

static char *print_and_free(cJSON *root)
{
    char *s = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return s;
}

char *gw_config_json(gw_ctx_t *gw)
{
    pthread_mutex_lock(&gw->mutex);
    char *s = strdup(gw->cfg_json ? gw->cfg_json : "{}");
    pthread_mutex_unlock(&gw->mutex);
    return s;
}

char *gw_status_json(gw_ctx_t *gw)
{
    static const char *const RATE[] = { "250kbps", "1mbps", "2mbps" };
    static const char *const PA[]   = { "min", "low", "high", "max" };

    cJSON *root = cJSON_CreateObject();
    int64_t now = gw_now_ns();

    cJSON_AddStringToObject(root, "version", APP_VERSION);
    cJSON_AddNumberToObject(root, "uptime_s", (double)((now - gw->start_ns) / 1000000000LL));
    cJSON_AddBoolToObject(root, "dry_run", gw->dry_run);
    cJSON_AddStringToObject(root, "config_path", gw->cfg_path);

    /* Configuration summary */
    pthread_mutex_lock(&gw->mutex);
    const app_config_t *c = gw->cfg;
    cJSON_AddNumberToObject(root, "config_generation", gw->cfg_generation);
    cJSON *radio = cJSON_AddObjectToObject(root, "radio");
    cJSON_AddStringToObject(radio, "chip", gw->dry_run ? "none (dry-run)" : radio_chip_model());
    cJSON_AddNumberToObject(radio, "channel", c->radio.channel);
    cJSON_AddStringToObject(radio, "data_rate", RATE[c->radio.data_rate % 3]);
    cJSON_AddStringToObject(radio, "pa_level", PA[c->radio.pa_level & 3]);
    cJSON_AddNumberToObject(radio, "repeat_count", c->radio.repeat_count);
    cJSON_AddNumberToObject(radio, "sync_count", c->radio.sync_count);
    cJSON_AddNumberToObject(radio, "poll_interval_ms", c->radio.poll_interval_ms);
    cJSON_AddNumberToObject(radio, "poll_idle_ms", c->radio.poll_idle_ms);
    cJSON_AddNumberToObject(radio, "home_channel", c->radio.home_channel);
    cJSON_AddStringToObject(radio, "home_data_rate", RATE[c->radio.home_data_rate % 3]);
    cJSON_AddNumberToObject(radio, "beacon_interval_ms", c->radio.beacon_interval_ms);
    if (gw->trial) {
        cJSON *t = cJSON_AddObjectToObject(radio, "trial");
        int64_t left = gw->trial_deadline_ns - now;
        cJSON_AddNumberToObject(t, "remaining_ms", (double)(left > 0 ? left / 1000000LL : 0));
        cJSON_AddNumberToObject(t, "from_channel", gw->trial_from_channel);
        cJSON_AddStringToObject(t, "from_data_rate", RATE[gw->trial_from_rate % 3]);
        cJSON_AddBoolToObject(t, "reverting", gw->trial_revert);
    } else {
        cJSON_AddNullToObject(radio, "trial");
    }
    cJSON_AddBoolToObject(radio, "survey_running", gw->survey_state != 0);
    cJSON_AddNumberToObject(root, "num_nodes", c->num_nodes);
    {
        override_t ov = gw->ov;
        override_update(&ov, now);
        cJSON *o = cJSON_AddObjectToObject(root, "override");
        cJSON_AddBoolToObject(o, "blackout", ov.blackout);
        cJSON_AddStringToObject(o, "pattern", pattern_name(ov.pattern));
        if (ov.pattern && ov.pattern_until_ns)
            cJSON_AddNumberToObject(o, "pattern_remaining_s",
                                    (double)((ov.pattern_until_ns - now + 999999999LL) / 1000000000LL));
        else
            cJSON_AddNullToObject(o, "pattern_remaining_s");
        cJSON_AddNumberToObject(o, "identify", ov.identify_addr);
        cJSON_AddNumberToObject(o, "identify_remaining_s", ov.identify_addr ?
                                (double)((ov.identify_until_ns - now + 999999999LL) / 1000000000LL) : 0);
    }
    uint32_t timeout_ms = c->sacn_timeout_ms;
    int      nuniv      = c->num_universes;
    universe_cfg_t univs[CONFIG_MAX_UNIVERSES];
    memcpy(univs, c->universes, sizeof(univs[0]) * (size_t)nuniv);
    int nodes_per_univ[CONFIG_MAX_UNIVERSES] = {0};
    for (int i = 0; i < c->num_nodes; i++)
        for (int u = 0; u < nuniv; u++)
            if (c->nodes[i].universe_id == univs[u].id) nodes_per_univ[u]++;
    pthread_mutex_unlock(&gw->mutex);
    cJSON_AddNumberToObject(root, "sacn_timeout_ms", timeout_ms);

    /* Counters (cumulative; rates are computed by the client) */
    cJSON *cnt = cJSON_AddObjectToObject(root, "counters");
    cJSON_AddNumberToObject(cnt, "sacn_rx",          (double)atomic_load(&g_stats.sacn_rx));
    cJSON_AddNumberToObject(cnt, "sacn_skipped",     (double)atomic_load(&g_stats.sacn_skipped));
    cJSON_AddNumberToObject(cnt, "sacn_timeouts",    (double)atomic_load(&g_stats.net_timeout_count));
    cJSON_AddNumberToObject(cnt, "radio_tx",         (double)g_stats.radio_tx_total);
    cJSON_AddNumberToObject(cnt, "radio_tx_failed",  (double)g_stats.radio_tx_failed);
    cJSON_AddNumberToObject(cnt, "radio_refresh",    (double)g_stats.radio_refresh_total);
    cJSON_AddNumberToObject(cnt, "radio_sync",       (double)g_stats.radio_sync_total);
    cJSON_AddNumberToObject(cnt, "radio_beacons",    (double)g_stats.radio_beacons);
    cJSON_AddNumberToObject(cnt, "bursts",           (double)g_stats.bursts_total);
    cJSON_AddNumberToObject(cnt, "burst_packets",    (double)g_stats.burst_pkts_total);
    cJSON_AddNumberToObject(cnt, "burst_time_us",    (double)(g_stats.burst_ns_total / 1000));
    cJSON_AddNumberToObject(cnt, "latency_samples",  (double)g_stats.lat_count_total);
    cJSON_AddNumberToObject(cnt, "latency_total_us", (double)(g_stats.lat_ns_total / 1000));
    cJSON_AddNumberToObject(cnt, "poll_sent", (double)g_stats.poll_sent);
    cJSON_AddNumberToObject(cnt, "poll_ok", (double)g_stats.poll_ok);
    cJSON_AddNumberToObject(cnt, "poll_rtt_us_total", (double)g_stats.poll_rtt_us_total);
    cJSON_AddNumberToObject(cnt, "poll_cost_us_total", (double)(g_stats.poll_cost_ns_total / 1000));

    /* Universes and their sources */
    sacn_universe_info_t info[CONFIG_MAX_UNIVERSES];
    int ninfo = sacn_recv_get_info(info, CONFIG_MAX_UNIVERSES);
    cJSON *ua = cJSON_AddArrayToObject(root, "universes");
    for (int u = 0; u < nuniv; u++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", univs[u].id);
        cJSON_AddStringToObject(o, "name", univs[u].name);
        cJSON_AddNumberToObject(o, "nodes", nodes_per_univ[u]);
        const sacn_universe_info_t *in = NULL;
        for (int k = 0; k < ninfo; k++)
            if (info[k].universe_id == univs[u].id) in = &info[k];
        cJSON_AddBoolToObject(o, "receiver", in != NULL);
        cJSON_AddBoolToObject(o, "active", in && in->active);
        cJSON_AddStringToObject(o, "source", in ? in->source_name : "");
        cJSON_AddStringToObject(o, "source_ip", in ? in->source_ip : "");
        cJSON_AddNumberToObject(o, "packets", in ? (double)in->packets : 0);
        if (in && in->last_rx_ns)
            cJSON_AddNumberToObject(o, "last_rx_ms_ago", (double)((now - in->last_rx_ns) / 1000000LL));
        else
            cJSON_AddNullToObject(o, "last_rx_ms_ago");
        cJSON_AddItemToArray(ua, o);
    }
    return print_and_free(root);
}

char *gw_nodes_json(gw_ctx_t *gw)
{
    static const char HEX[] = "0123456789abcdef";
    cJSON  *arr = cJSON_CreateArray();
    int64_t now = gw_now_ns();

    pthread_mutex_lock(&gw->mutex);
    const app_config_t *c = gw->cfg;
    for (int i = 0; i < c->num_nodes; i++) {
        const node_state_t *n = &c->nodes[i];
        char rgb[NODE_CHANNELS * 2 + 1];
        int  len = n->num_leds * 3;
        for (int k = 0; k < len; k++) {   /* as transmitted (overrides included) */
            rgb[2 * k]     = HEX[n->sent_rgb[k] >> 4];
            rgb[2 * k + 1] = HEX[n->sent_rgb[k] & 15];
        }
        rgb[2 * len] = '\0';

        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "address", n->address);
        cJSON_AddStringToObject(o, "name", n->name);
        cJSON_AddNumberToObject(o, "universe_id", n->universe_id);
        cJSON_AddNumberToObject(o, "dmx_start", n->dmx_start);
        cJSON_AddNumberToObject(o, "num_leds", n->num_leds);
        cJSON_AddBoolToObject(o, "active", n->initialized);
        cJSON_AddBoolToObject(o, "overridden", n->overridden);
        cJSON_AddStringToObject(o, "rgb", rgb);
        if (n->last_tx_ns)
            cJSON_AddNumberToObject(o, "last_tx_ms_ago", (double)((now - n->last_tx_ns) / 1000000LL));
        else
            cJSON_AddNullToObject(o, "last_tx_ms_ago");

        /* Uplink (null until the node was polled at least once) */
        const node_uplink_t *u = &n->uplink;
        cJSON_AddBoolToObject(o, "poll", !n->no_poll);
        if (u->polls) {
            cJSON *up = cJSON_AddObjectToObject(o, "uplink");
            cJSON_AddNumberToObject(up, "polls", u->polls);
            cJSON_AddNumberToObject(up, "replies", u->replies);
            cJSON_AddNumberToObject(up, "miss_streak", u->miss_streak);
            /* present: replied to one of the last polls; absent: the last
             * NODE_UPLINK_ABSENT_MISSES polls went unanswered (node off, out
             * of range, or firmware < 2.6); pending: not enough polls yet */
            cJSON_AddStringToObject(up, "presence",
                u->replies && u->miss_streak < NODE_UPLINK_ABSENT_MISSES ? "present" :
                u->miss_streak >= NODE_UPLINK_ABSENT_MISSES ? "absent" : "pending");
            if (u->replies) {
                char fw[8];
                snprintf(fw, sizeof(fw), "%u.%u", u->fw >> 4, u->fw & 15);
                cJSON_AddStringToObject(up, "firmware", fw);
                cJSON_AddNumberToObject(up, "seen_ms_ago", (double)((now - u->last_reply_ns) / 1000000LL));
                if (u->loss_pct >= 0)
                    cJSON_AddNumberToObject(up, "loss_pct", (double)((int)(u->loss_pct * 10.0f)) / 10.0);
                else
                    cJSON_AddNullToObject(up, "loss_pct");
                cJSON_AddNumberToObject(up, "rx_frames", u->rx_frames);
                cJSON_AddNumberToObject(up, "lost_frames", u->lost_frames);
                cJSON_AddNumberToObject(up, "rtt_us", u->rtt_us);
                cJSON_AddNumberToObject(up, "react_us", u->react_us);
            } else {
                cJSON_AddNullToObject(up, "seen_ms_ago");
            }
        } else {
            cJSON_AddNullToObject(o, "uplink");
        }
        cJSON_AddItemToArray(arr, o);
    }
    pthread_mutex_unlock(&gw->mutex);
    return print_and_free(arr);
}
