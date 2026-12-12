#ifndef GATEWAY_H
#define GATEWAY_H

/*
 * Gateway context shared by the main thread, the sACN callbacks, the signal
 * thread and the D-Bus thread, and the control API used to inspect and
 * change the running configuration.
 *
 * Configuration changes are requested from any thread but applied by the
 * main thread between two radio bursts (it owns the radio): the requester
 * validates the new configuration, hands it over and waits for the result.
 */

#include <pthread.h>
#include <stdint.h>

#include "config.h"
#include "override.h"

typedef enum {
    REQ_IDLE = 0,
    REQ_WAITING,      /* req_cfg is waiting for the main thread */
    REQ_DONE,         /* the main thread stored req_result / req_msg */
} gw_req_state_t;

typedef struct {
    pthread_mutex_t mutex;          /* protects every field below unless noted */
    pthread_cond_t  cond;           /* wakes the main thread */

    app_config_t   *cfg;            /* active configuration (swapped by the main thread) */
    char           *cfg_json;       /* its JSON source text */
    uint32_t        cfg_generation; /* incremented at each applied configuration */

    int             pending;          /* a node is dirty or has a blackout to send */
    int64_t         pending_since_ns; /* when pending last went 0 -> 1 */

    override_t      ov;             /* identify / blackout / test pattern */

    /* Nodes removed by a configuration change: blacked out once, then dropped */
    node_state_t    retired[CONFIG_MAX_NODES];
    int             num_retired;

    /* Configuration change request */
    pthread_mutex_t req_serial;     /* one request at a time (not under mutex) */
    pthread_cond_t  req_cond;       /* signalled when req_state becomes REQ_DONE */
    gw_req_state_t  req_state;
    app_config_t   *req_cfg;        /* owned by the main thread once handed over */
    char           *req_json;
    int             req_result;     /* 0 = applied */
    char            req_msg[256];

    /* Radio spectrum scan, run by the main thread (serialized by req_serial,
     * completion on req_cond) */
    gw_req_state_t  scan_state;
    uint32_t        scan_ms;
    int             scan_sweeps;     /* -1 = failed */
    uint16_t        scan_hits[126];

    /* Radio channel / data rate change on trial: applied (nodes told to
     * follow) but not saved; reverted by the main thread at the deadline
     * unless confirmed. The beacon does not tell the nodes to store it. */
    int             trial;
    int64_t         trial_deadline_ns;
    int             trial_revert;     /* revert now (operator) */
    char           *trial_prev_json;  /* confirmed configuration to go back to */
    uint8_t         trial_from_channel;
    int             trial_from_rate;
    int             beacon_now;       /* send a beacon right away (confirmation) */

    /* Radio survey (survey.h), run by the main thread: 1 = requested,
     * 2 = running. survey_json: progress / last result (NULL = none) */
    int             survey_state;
    int             survey_cancel;
    void           *survey_params;    /* survey_params_t */
    char           *survey_json;

    /* Constant after startup */
    const char     *cfg_path;
    int             dry_run;
    int64_t         start_ns;
    int             ov_channel;     /* command-line overrides, -1 / NULL = none */
    int             ov_repeat;
    int             ov_timeout;
    const char     *ov_rate;
} gw_ctx_t;

/* CLOCK_MONOTONIC time in nanoseconds */
int64_t gw_now_ns(void);

/* Apply the command-line overrides to a freshly parsed configuration. */
void gw_apply_overrides(const gw_ctx_t *gw, app_config_t *cfg);

/*
 * Apply a new configuration given as JSON text. It is validated strictly
 * (any problem rejects it, listed in `iss`), written to the configuration
 * file when `persist` is set, then applied by the main thread. A failure
 * while applying (radio) restores the previous configuration and file.
 * `msg` receives a one-line outcome.
 * Returns 0 if applied, -1 if invalid, -2 if it could not be applied.
 */
int gw_apply_json(gw_ctx_t *gw, const char *json, int persist,
                  config_issues_t *iss, char *msg, size_t msg_len);

/* Seconds to confirm a radio channel / data rate change */
#define GW_RADIO_TRIAL_S 30

/*
 * Radio change on trial: keep it (written to the configuration file, nodes
 * told to store the channel) or go back to the previous configuration now.
 * Return 0 on success, -1 if no change is on trial, -2 on a write error.
 */
int gw_confirm_radio(gw_ctx_t *gw, char *msg, size_t msg_len);
int gw_revert_radio(gw_ctx_t *gw, char *msg, size_t msg_len);

/* Re-read the configuration file and apply it (see gw_apply_json). */
int gw_reload(gw_ctx_t *gw, config_issues_t *iss, char *msg, size_t msg_len);

/*
 * Output overrides (applied by the main thread on top of DMX).
 * gw_identify: blink node `address` for `seconds` (0 = stop); -1 if no
 * such node. gw_set_pattern: `name` from override.h ("off" stops), for
 * `seconds` (0 = until stopped); -1 if unknown.
 */
int  gw_identify(gw_ctx_t *gw, int address, uint32_t seconds);
void gw_set_blackout(gw_ctx_t *gw, int on);
int  gw_set_pattern(gw_ctx_t *gw, const char *name, uint32_t seconds);

/*
 * Radio spectrum scan (radio_scan) for `duration_ms` (100..1500: nodes
 * switch their LEDs off after 2 s without packets). Transmission pauses
 * meanwhile. Returns the number of sweeps and fills hits[126], or -1
 * (dry-run, radio failure, timeout) with `msg` set.
 */
int  gw_scan(gw_ctx_t *gw, uint32_t duration_ms, uint16_t *hits, char *msg, size_t msg_len);

/*
 * Radio survey (survey.h): start it with JSON parameters ("" = defaults),
 * returns 0, or -1 with `msg` (invalid parameters, busy, trial, dry-run).
 * The show output stops while it runs. gw_survey_cancel: -1 if none runs.
 * gw_survey_json: malloc'ed progress / last result ({"state":"idle"} if none).
 */
int   gw_survey_start(gw_ctx_t *gw, const char *json, char *msg, size_t msg_len);
int   gw_survey_cancel(gw_ctx_t *gw);
char *gw_survey_json(gw_ctx_t *gw);

/* malloc'ed JSON documents for the control interface (NULL on error) */
char *gw_config_json(gw_ctx_t *gw);   /* active configuration source text */
char *gw_status_json(gw_ctx_t *gw);   /* version, counters, universes */
char *gw_nodes_json(gw_ctx_t *gw);    /* per-node mapping and current RGB */

/* Configuration generation (changes when a new configuration is applied) */
uint32_t gw_config_generation(gw_ctx_t *gw);

#endif /* GATEWAY_H */
