/*
 * Radio survey (see survey.h).
 *
 * One point = channel x data rate x PA level:
 *   1. on the working channel, announce a probe (PROBE_COPIES copies, each
 *      giving the time left), with the dwell the point needs;
 *   2. move to the probed setting, send `packets` TEST packets carrying a
 *      fresh test id, then poll every node (up to POLL_ROUNDS rounds) for
 *      its counters of that test;
 *   3. once the dwell is over the nodes are back on the working channel by
 *      themselves: so is the gateway, and the next point starts.
 * A node that missed the announcement stays on the working channel and
 * hears nothing for one dwell (kept under the 4 s that makes it hunt).
 */

#include "survey.h"
#include "radio.h"
#include "node.h"
#include "log.h"

#include <cjson/cJSON.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PROBE_COPIES    4
#define PROBE_STEP_MS   40
#define POLL_ROUNDS     3
#define DWELL_MIN_MS    200
#define DWELL_MAX_MS    3500    /* nodes that missed the probe hunt after 4 s */
#define RETURN_GUARD_MS 30      /* after the dwell: the nodes are back first */
#define SCAN_MS         1500
#define FRAME_LOSS_GOAL 1e-3    /* repeats: frame loss aimed at */

static const char *const RATE_NAMES[] = { "250kbps", "1mbps", "2mbps" };
static const char *const PA_NAMES[]   = { "min", "low", "high", "max" };

/* On-air time of one 32-byte packet with the PLL re-locks (microseconds) */
static const int AIR_US[] = { 1290, 362, 190 };

/* -----------------------------------------------------------------------
 * Parameters
 * --------------------------------------------------------------------- */

static int name_index(const char *s, const char *const *names, int n)
{
    for (int i = 0; i < n; i++)
        if (strcmp(s, names[i]) == 0) return i;
    return -1;
}

static int parse_mask(const cJSON *arr, const char *const *names, int n,
                      uint8_t *mask, const char *key, char *msg, size_t msg_len)
{
    if (!arr) return 0;
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0) {
        snprintf(msg, msg_len, "'%s' must be a non-empty array", key);
        return -1;
    }
    uint8_t m = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        int k = cJSON_IsString(it) ? name_index(it->valuestring, names, n) : -1;
        if (k < 0) {
            snprintf(msg, msg_len, "'%s': unknown value", key);
            return -1;
        }
        m |= (uint8_t)(1u << k);
    }
    *mask = m;
    return 0;
}

int survey_parse_params(const char *json, survey_params_t *p, char *msg, size_t msg_len)
{
    memset(p, 0, sizeof(*p));
    p->auto_channels = 4;
    p->rates_mask    = 0x7;
    p->levels_mask   = 0xF;
    p->packets       = 200;
    p->target_pct    = 99.0;
    p->margin_db     = 12;
    msg[0] = '\0';
    if (!json || !json[0])
        return 0;

    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        snprintf(msg, msg_len, "parameters must be a JSON object");
        return -1;
    }
    int rc = 0;
    const cJSON *it;
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "channels"))) {
        if (!cJSON_IsArray(it) || cJSON_GetArraySize(it) > SURVEY_MAX_CHANNELS) {
            snprintf(msg, msg_len, "'channels' must be an array of at most %d channels",
                     SURVEY_MAX_CHANNELS);
            rc = -1;
        } else {
            const cJSON *c;
            cJSON_ArrayForEach(c, it) {
                if (!cJSON_IsNumber(c) || c->valuedouble < 0 ||
                    c->valuedouble > RADIO_CHANNEL_MAX) {
                    snprintf(msg, msg_len, "'channels': 0-%d", RADIO_CHANNEL_MAX);
                    rc = -1;
                    break;
                }
                p->channels[p->num_channels++] = (uint8_t)c->valuedouble;
            }
        }
    }
    if (rc == 0 && (it = cJSON_GetObjectItemCaseSensitive(root, "auto_channels"))) {
        if (!cJSON_IsNumber(it) || it->valuedouble < 1 || it->valuedouble > SURVEY_MAX_CHANNELS) {
            snprintf(msg, msg_len, "'auto_channels': 1-%d", SURVEY_MAX_CHANNELS);
            rc = -1;
        } else {
            p->auto_channels = (int)it->valuedouble;
        }
    }
    if (rc == 0)
        rc = parse_mask(cJSON_GetObjectItemCaseSensitive(root, "data_rates"), RATE_NAMES, 3,
                        &p->rates_mask, "data_rates", msg, msg_len);
    if (rc == 0)
        rc = parse_mask(cJSON_GetObjectItemCaseSensitive(root, "pa_levels"), PA_NAMES, 4,
                        &p->levels_mask, "pa_levels", msg, msg_len);
    if (rc == 0 && (it = cJSON_GetObjectItemCaseSensitive(root, "packets"))) {
        if (!cJSON_IsNumber(it) || it->valuedouble < 20 || it->valuedouble > 1000) {
            snprintf(msg, msg_len, "'packets': 20-1000");
            rc = -1;
        } else {
            p->packets = (int)it->valuedouble;
        }
    }
    if (rc == 0 && (it = cJSON_GetObjectItemCaseSensitive(root, "target_pct"))) {
        if (!cJSON_IsNumber(it) || it->valuedouble < 50 || it->valuedouble > 100) {
            snprintf(msg, msg_len, "'target_pct': 50-100");
            rc = -1;
        } else {
            p->target_pct = it->valuedouble;
        }
    }
    if (rc == 0 && (it = cJSON_GetObjectItemCaseSensitive(root, "margin_db"))) {
        if (!cJSON_IsNumber(it) || it->valuedouble < 0 || it->valuedouble > 18) {
            snprintf(msg, msg_len, "'margin_db': 0-18");
            rc = -1;
        } else {
            p->margin_db = (int)it->valuedouble;
        }
    }
    cJSON_Delete(root);
    return rc;
}

/* -----------------------------------------------------------------------
 * State of a run
 * --------------------------------------------------------------------- */

typedef struct {
    uint8_t  address;
    uint8_t  fw;            /* from the presence polls, 0 = unknown */
} sv_node_t;

typedef struct {
    uint16_t rx, rpd;
    uint8_t  replied;
} sv_res_t;

typedef struct {
    uint8_t  channel;
    uint8_t  rate;
    uint8_t  level;
    uint8_t  measured;      /* 0: skipped (cancel) */
    uint16_t sent;
    uint16_t dwell_ms;
    sv_res_t res[CONFIG_MAX_NODES];
    double   worst_pct, mean_pct, strong_pct;
    int      replied;
} sv_point_t;

typedef struct {
    survey_params_t p;
    radio_config_t  base;
    int             sync_count;
    int             num_cfg_nodes;
    sv_node_t       nodes[CONFIG_MAX_NODES];
    int             num_nodes;
    uint8_t         absent[CONFIG_MAX_NODES];   /* not answering before: left out */
    int             num_absent;
    uint16_t        hits[RADIO_CHANNELS];
    int             sweeps;
    uint8_t         channels[SURVEY_MAX_CHANNELS];
    int             num_channels;
    sv_point_t     *points;
    int             num_points, done;
    int64_t         t0_ns;
    const char     *state;
    char            message[160];
} sv_run_t;

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void sleep_until(int64_t t_ns)
{
    int64_t d = t_ns - mono_ns();
    if (d <= 0) return;
    struct timespec ts = { .tv_sec = (time_t)(d / 1000000000LL), .tv_nsec = (long)(d % 1000000000LL) };
    nanosleep(&ts, NULL);
}

static int noise(const sv_run_t *r, int ch)
{
    if (r->sweeps <= 0) return 0;
    int n = 2 * r->hits[ch];
    if (ch > 0)                   n += r->hits[ch - 1];
    if (ch + 1 < RADIO_CHANNELS)  n += r->hits[ch + 1];
    return n;
}

/* -----------------------------------------------------------------------
 * Ranking
 * --------------------------------------------------------------------- */

typedef struct {
    uint8_t channel, rate;
    int     usable;          /* at least one PA level reaches every node */
    int     lo, hi;          /* passing run of PA levels */
    int     level;           /* recommended PA level */
    int     margin_db, margin_at_least;
    int     overload;        /* a higher level fails above a passing one */
    int     meets;           /* margin >= the one asked */
    int     repeat_count;
    double  worst_pct, mean_pct, latency_ms;
} sv_sum_t;

static const sv_point_t *find_point(const sv_run_t *r, int ch, int rate, int level)
{
    for (int i = 0; i < r->num_points; i++) {
        const sv_point_t *pt = &r->points[i];
        if (pt->channel == ch && pt->rate == rate && pt->level == level)
            return pt->measured ? pt : NULL;
    }
    return NULL;
}

static int point_pass(const sv_run_t *r, const sv_point_t *pt)
{
    return pt && pt->replied == r->num_nodes && pt->worst_pct >= r->p.target_pct;
}

static void summarize(const sv_run_t *r, int ch, int rate, sv_sum_t *s)
{
    memset(s, 0, sizeof(*s));
    s->channel = (uint8_t)ch;
    s->rate    = (uint8_t)rate;
    s->lo = s->hi = s->level = -1;

    /* Longest run of consecutive passing levels (the highest on a tie) */
    int best_len = 0;
    for (int l = 0; l < 4; l++) {
        if (!point_pass(r, find_point(r, ch, rate, l))) continue;
        int h = l;
        while (h + 1 < 4 && point_pass(r, find_point(r, ch, rate, h + 1))) h++;
        if (h - l + 1 >= best_len) {
            best_len = h - l + 1;
            s->lo = l;
            s->hi = h;
        }
        l = h;
    }
    if (s->lo < 0) {
        /* Not usable: report the best level seen */
        for (int l = 0; l < 4; l++) {
            const sv_point_t *pt = find_point(r, ch, rate, l);
            if (pt && (s->level < 0 || pt->worst_pct > s->worst_pct)) {
                s->level     = l;
                s->worst_pct = pt->worst_pct;
                s->mean_pct  = pt->mean_pct;
            }
        }
        return;
    }
    s->usable = 1;
    int steps = (r->p.margin_db + 5) / 6;
    s->level  = s->lo + steps < s->hi ? s->lo + steps : s->hi;
    s->margin_db       = (s->level - s->lo) * 6;
    s->margin_at_least = s->lo == 0;   /* nothing below "min" to try */
    s->meets           = s->margin_db >= r->p.margin_db;
    for (int l = s->hi + 1; l < 4; l++) {
        const sv_point_t *pt = find_point(r, ch, rate, l);
        if (pt && !point_pass(r, pt)) s->overload = 1;
    }

    const sv_point_t *pt = find_point(r, ch, rate, s->level);
    s->worst_pct = pt->worst_pct;
    s->mean_pct  = pt->mean_pct;

    /* Repeats for a frame loss under FRAME_LOSS_GOAL with the worst node's
     * packet loss (at least one packet per run, a perfect run proves little) */
    double loss = 1.0 - s->worst_pct / 100.0;
    double floor_loss = 1.0 / (pt->sent > 0 ? pt->sent : 1);
    if (loss < floor_loss) loss = floor_loss;
    s->repeat_count = 0;
    while (s->repeat_count < 3 && pow(loss, 1 + s->repeat_count) > FRAME_LOSS_GOAL)
        s->repeat_count++;
    /* A full update of the rig: every node (with repeats), then the SYNC */
    s->latency_ms = ((double)r->num_cfg_nodes * (1 + s->repeat_count) + r->sync_count) *
                    AIR_US[rate] / 1000.0;
}

/* Is a better than b for the recommendation? */
static int better(const sv_run_t *r, const sv_sum_t *a, const sv_sum_t *b)
{
    if (a->meets != b->meets)        return a->meets;
    if (a->meets) {
        if (a->rate != b->rate)          return a->rate > b->rate;   /* faster */
        if (a->margin_db != b->margin_db) return a->margin_db > b->margin_db;
    } else {
        /* Same proven headroom: nothing says the slower rate holds better */
        if (a->margin_db != b->margin_db) return a->margin_db > b->margin_db;
        if (a->rate != b->rate)          return a->rate > b->rate;
    }
    int na = noise(r, a->channel), nb = noise(r, b->channel);
    if (na != nb)                    return na < nb;
    if (a->channel == r->base.channel) return 1;                    /* no move needed */
    if (b->channel == r->base.channel) return 0;
    return a->mean_pct > b->mean_pct;
}

/* -----------------------------------------------------------------------
 * JSON
 * --------------------------------------------------------------------- */

static cJSON *sum_json(const sv_sum_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "channel", s->channel);
    cJSON_AddStringToObject(o, "data_rate", RATE_NAMES[s->rate]);
    cJSON_AddBoolToObject(o, "usable", s->usable);
    if (s->level >= 0) cJSON_AddStringToObject(o, "pa_level", PA_NAMES[s->level]);
    else               cJSON_AddNullToObject(o, "pa_level");
    if (s->usable) {
        cJSON_AddStringToObject(o, "lowest_level", PA_NAMES[s->lo]);
        cJSON_AddStringToObject(o, "highest_level", PA_NAMES[s->hi]);
        cJSON_AddNumberToObject(o, "margin_db", s->margin_db);
        cJSON_AddBoolToObject(o, "margin_at_least", s->margin_at_least);
        cJSON_AddBoolToObject(o, "meets_margin", s->meets);
        cJSON_AddBoolToObject(o, "overload", s->overload);
        cJSON_AddNumberToObject(o, "repeat_count", s->repeat_count);
        cJSON_AddNumberToObject(o, "full_update_ms", round(s->latency_ms * 10) / 10);
    }
    cJSON_AddNumberToObject(o, "worst_pct", round(s->worst_pct * 10) / 10);
    cJSON_AddNumberToObject(o, "mean_pct", round(s->mean_pct * 10) / 10);
    return o;
}

static char *run_json(const sv_run_t *r, int final)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "state", r->state);
    cJSON_AddStringToObject(root, "message", r->message);
    cJSON_AddNumberToObject(root, "elapsed_ms", (double)((mono_ns() - r->t0_ns) / 1000000));
    cJSON *pg = cJSON_AddObjectToObject(root, "progress");
    cJSON_AddNumberToObject(pg, "done", r->done);
    cJSON_AddNumberToObject(pg, "total", r->num_points);

    cJSON *pa = cJSON_AddObjectToObject(root, "params");
    cJSON_AddNumberToObject(pa, "packets", r->p.packets);
    cJSON_AddNumberToObject(pa, "target_pct", r->p.target_pct);
    cJSON_AddNumberToObject(pa, "margin_db", r->p.margin_db);

    cJSON *b = cJSON_AddObjectToObject(root, "base");
    cJSON_AddNumberToObject(b, "channel", r->base.channel);
    cJSON_AddStringToObject(b, "data_rate", RATE_NAMES[r->base.data_rate % 3]);
    cJSON_AddStringToObject(b, "pa_level", PA_NAMES[r->base.pa_level & 3]);
    cJSON_AddNumberToObject(b, "repeat_count", r->base.repeat_count);

    cJSON *nd = cJSON_AddArrayToObject(root, "nodes");
    cJSON *old = cJSON_AddArrayToObject(root, "old_firmware");
    for (int i = 0; i < r->num_nodes; i++) {
        cJSON_AddItemToArray(nd, cJSON_CreateNumber(r->nodes[i].address));
        if (r->nodes[i].fw && r->nodes[i].fw < 0x28)
            cJSON_AddItemToArray(old, cJSON_CreateNumber(r->nodes[i].address));
    }
    cJSON *ab = cJSON_AddArrayToObject(root, "absent");
    for (int i = 0; i < r->num_absent; i++)
        cJSON_AddItemToArray(ab, cJSON_CreateNumber(r->absent[i]));
    cJSON *ch = cJSON_AddArrayToObject(root, "channels");
    for (int i = 0; i < r->num_channels; i++)
        cJSON_AddItemToArray(ch, cJSON_CreateNumber(r->channels[i]));

    cJSON *sc = cJSON_AddObjectToObject(root, "scan");
    cJSON_AddNumberToObject(sc, "sweeps", r->sweeps > 0 ? r->sweeps : 0);
    cJSON *hits = cJSON_AddArrayToObject(sc, "hits");
    for (int c = 0; c <= RADIO_CHANNEL_MAX; c++)
        cJSON_AddItemToArray(hits, cJSON_CreateNumber(r->sweeps > 0 ? r->hits[c] : 0));

    cJSON *pts = cJSON_AddArrayToObject(root, "points");
    for (int i = 0; i < r->num_points; i++) {
        const sv_point_t *pt = &r->points[i];
        if (!pt->measured) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "channel", pt->channel);
        cJSON_AddStringToObject(o, "data_rate", RATE_NAMES[pt->rate]);
        cJSON_AddStringToObject(o, "pa_level", PA_NAMES[pt->level]);
        cJSON_AddNumberToObject(o, "sent", pt->sent);
        cJSON_AddNumberToObject(o, "worst_pct", round(pt->worst_pct * 10) / 10);
        cJSON_AddNumberToObject(o, "mean_pct", round(pt->mean_pct * 10) / 10);
        cJSON_AddNumberToObject(o, "strong_pct", round(pt->strong_pct * 10) / 10);
        cJSON_AddNumberToObject(o, "replied", pt->replied);
        cJSON_AddBoolToObject(o, "pass", point_pass(r, pt));
        cJSON *res = cJSON_AddArrayToObject(o, "nodes");
        for (int k = 0; k < r->num_nodes; k++) {
            cJSON *n = cJSON_CreateObject();
            cJSON_AddNumberToObject(n, "address", r->nodes[k].address);
            if (pt->res[k].replied) {
                cJSON_AddNumberToObject(n, "rx", pt->res[k].rx);
                cJSON_AddNumberToObject(n, "rpd", pt->res[k].rpd);
            } else {
                cJSON_AddNullToObject(n, "rx");
            }
            cJSON_AddItemToArray(res, n);
        }
        cJSON_AddItemToArray(pts, o);
    }

    if (final) {
        cJSON *sum = cJSON_AddArrayToObject(root, "summary");
        sv_sum_t best;
        int have = 0;
        for (int i = 0; i < r->num_channels; i++)
            for (int rate = 0; rate < 3; rate++) {
                if (!(r->p.rates_mask & (1u << rate))) continue;
                int any = 0;
                for (int l = 0; l < 4; l++) any |= find_point(r, r->channels[i], rate, l) != NULL;
                if (!any) continue;
                sv_sum_t s;
                summarize(r, r->channels[i], rate, &s);
                cJSON_AddItemToArray(sum, sum_json(&s));
                if (s.usable && (!have || better(r, &s, &best))) {
                    best = s;
                    have = 1;
                }
            }
        if (have) {
            cJSON *rec = sum_json(&best);
            char why[200];
            if (best.meets)
                snprintf(why, sizeof(why), "fastest data rate keeping %d dB of margin on the "
                         "weakest node", r->p.margin_db);
            else if (best.margin_at_least)
                snprintf(why, sizeof(why), "headroom only provable to %d dB: every node already "
                         "hears the lowest PA level%s", best.margin_db,
                         best.overload ? " and higher levels overload them (too close)" : "");
            else
                snprintf(why, sizeof(why), "no setting keeps %d dB of margin: the one with "
                         "the most headroom (%d dB)", r->p.margin_db, best.margin_db);
            cJSON_AddStringToObject(rec, "reason", why);
            cJSON_AddItemToObject(root, "recommendation", rec);
        } else {
            cJSON_AddNullToObject(root, "recommendation");
        }
    }

    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

static void publish(gw_ctx_t *gw, const sv_run_t *r, int final)
{
    char *json = run_json(r, final);
    if (!json) return;
    pthread_mutex_lock(&gw->mutex);
    free(gw->survey_json);
    gw->survey_json = json;
    pthread_mutex_unlock(&gw->mutex);
}

/* -----------------------------------------------------------------------
 * Measurement
 * --------------------------------------------------------------------- */

static void pick_channels(sv_run_t *r)
{
    if (r->p.num_channels) {
        memcpy(r->channels, r->p.channels, (size_t)r->p.num_channels);
        r->num_channels = r->p.num_channels;
        return;
    }
    r->channels[r->num_channels++] = r->base.channel;
    /* Quietest first; then away from the main lobe of Wi-Fi channels 1 / 6 /
     * 11 (2412 / 2437 / 2462 MHz, busy even when idle during the scan); then
     * spread over the band (interference is often local in frequency) */
    while (r->num_channels < r->p.auto_channels) {
        int best = -1, best_key[3] = { 0, 0, 0 };
        for (int c = 0; c < RADIO_CHANNEL_MAX; c++) {   /* 0-82: 2 Mbps too */
            int dist = 1000;
            for (int i = 0; i < r->num_channels; i++)
                if (abs(c - r->channels[i]) < dist) dist = abs(c - r->channels[i]);
            if (dist < 5) continue;
            int wifi = abs(c - 12) <= 8 || abs(c - 37) <= 8 || abs(c - 62) <= 8;
            int key[3] = { noise(r, c), wifi, -dist };
            if (best < 0 || key[0] < best_key[0] ||
                (key[0] == best_key[0] && (key[1] < best_key[1] ||
                 (key[1] == best_key[1] && key[2] < best_key[2])))) {
                best = c;
                memcpy(best_key, key, sizeof(key));
            }
        }
        if (best < 0) break;
        r->channels[r->num_channels++] = (uint8_t)best;
    }
}

static uint8_t g_test_id;
static uint8_t g_token;

static void measure(sv_run_t *r, sv_point_t *pt, uint8_t *sync_seq)
{
    const radio_config_t *b = &r->base;
    const int n = r->num_nodes;
    const uint32_t window = b->poll_window_us > 2000 ? b->poll_window_us : 2000;

    /* Dwell: the TEST run, then up to POLL_ROUNDS polls per node */
    int64_t need_us = (int64_t)r->p.packets * AIR_US[pt->rate] * 5 / 4 +
                      (int64_t)n * POLL_ROUNDS * (window + AIR_US[pt->rate] + 300) + 60000;
    int dwell = (int)(need_us / 1000);
    if (dwell < DWELL_MIN_MS) dwell = DWELL_MIN_MS;
    if (dwell > DWELL_MAX_MS) dwell = DWELL_MAX_MS;
    pt->dwell_ms = (uint16_t)dwell;

    /* 1. Announce on the working channel */
    node_packet_v1_t pkt;
    for (int k = PROBE_COPIES; k >= 1; k--) {
        node_build_probe_packet(&pkt, pt->channel, pt->rate,
                                (uint16_t)(k * PROBE_STEP_MS), (uint16_t)dwell);
        radio_send(&pkt, sizeof(pkt));
        if (k > 1) sleep_until(mono_ns() + PROBE_STEP_MS * 1000000LL);
    }
    int64_t t_switch = mono_ns() + PROBE_STEP_MS * 1000000LL;
    int64_t t_back   = t_switch + (int64_t)dwell * 1000000LL;
    sleep_until(t_switch + 5000000LL);   /* the nodes listen there first */

    /* 2. Probed setting: TEST run, then the counters */
    radio_set_rf(pt->channel, (radio_rate_t)pt->rate, (radio_pa_t)pt->level);
    if (++g_test_id == 0) g_test_id = 1;
    node_build_test_packet(&pkt, g_test_id);
    radio_send_burst(NULL, 0, sizeof(pkt), &pkt, r->p.packets);
    pt->sent = (uint16_t)r->p.packets;
    sleep_until(mono_ns() + 2000000LL);

    const int64_t poll_end = t_back - 20000000LL;
    for (int round = 0; round < POLL_ROUNDS; round++) {
        for (int k = 0; k < n && mono_ns() < poll_end; k++) {
            if (pt->res[k].replied) continue;
            node_build_sync_packet(++*sync_seq, &pkt, r->nodes[k].address, ++g_token);
            pkt.rgb[NODE_SYNC_POLL_KIND] = NODE_POLL_KIND_TEST;
            node_reply_v1_t rep;
            uint32_t rtt;
            int got = radio_poll(&pkt, sizeof(pkt), window, &rep, NODE_REPLY_SIZE, &rtt);
            const node_test_reply_t *t = (const node_test_reply_t *)&rep;
            if (got == 1 && t->magic == NODE_TEST_REPLY_MAGIC &&
                t->addr == r->nodes[k].address && t->token == g_token) {
                pt->res[k].replied = 1;
                pt->res[k].rx  = t->test_id == g_test_id ? t->test_rx  : 0;
                pt->res[k].rpd = t->test_id == g_test_id ? t->test_rpd : 0;
                if (r->nodes[k].fw == 0) r->nodes[k].fw = t->fw;
            }
        }
    }

    /* 3. Back on the working channel once the nodes are */
    sleep_until(t_back + RETURN_GUARD_MS * 1000000LL);
    radio_set_rf(b->channel, b->data_rate, b->pa_level);

    double worst = 100.0, sum = 0, strong = 0;
    int replied = 0;
    for (int k = 0; k < n; k++) {
        double pct = pt->res[k].replied ? 100.0 * pt->res[k].rx / pt->sent : 0.0;
        if (pct > 100.0) pct = 100.0;
        if (pct < worst) worst = pct;
        sum += pct;
        if (pt->res[k].replied) {
            replied++;
            if (pt->res[k].rx) strong += 100.0 * pt->res[k].rpd / pt->res[k].rx;
        }
    }
    pt->worst_pct  = n ? worst : 0;
    pt->mean_pct   = n ? sum / n : 0;
    pt->strong_pct = replied ? strong / replied : 0;
    pt->replied    = replied;
    pt->measured   = 1;
}

void survey_run(gw_ctx_t *gw)
{
    sv_run_t *r = calloc(1, sizeof(*r));
    if (!r) {
        pthread_mutex_lock(&gw->mutex);
        gw->survey_state = 0;
        pthread_mutex_unlock(&gw->mutex);
        return;
    }
    r->t0_ns = mono_ns();
    r->state = "running";

    pthread_mutex_lock(&gw->mutex);
    memcpy(&r->p, gw->survey_params, sizeof(r->p));
    const app_config_t *cfg = gw->cfg;
    r->base          = cfg->radio;
    r->sync_count    = cfg->radio.sync_count > 0 ? cfg->radio.sync_count : 0;
    r->num_cfg_nodes = cfg->num_nodes;
    for (int i = 0; i < cfg->num_nodes; i++) {
        if (cfg->nodes[i].no_poll || cfg->nodes[i].address == 0) continue;
        if (cfg->nodes[i].uplink.miss_streak >= NODE_UPLINK_ABSENT_MISSES) {
            r->absent[r->num_absent++] = cfg->nodes[i].address;
            continue;
        }
        r->nodes[r->num_nodes].address = cfg->nodes[i].address;
        r->nodes[r->num_nodes].fw      = cfg->nodes[i].uplink.fw;
        r->num_nodes++;
    }
    pthread_mutex_unlock(&gw->mutex);

    uint8_t sync_seq = 0x80;
    if (r->num_nodes == 0) {
        r->state = "failed";
        snprintf(r->message, sizeof(r->message), "no node to measure (\"poll\": false, or "
                 "not answering the presence polls)");
        goto out;
    }

    snprintf(r->message, sizeof(r->message), "scanning the band");
    publish(gw, r, 0);
    r->sweeps = radio_scan(SCAN_MS, r->hits);
    pick_channels(r);

    for (int i = 0; i < r->num_channels; i++)
        for (int rate = 0; rate < 3; rate++)
            for (int l = 0; l < 4; l++)
                if ((r->p.rates_mask & (1u << rate)) && (r->p.levels_mask & (1u << l)) &&
                    !(rate == RADIO_RATE_2MBPS && r->channels[i] >= RADIO_CHANNEL_MAX))
                    r->num_points++;
    r->points = calloc((size_t)r->num_points, sizeof(sv_point_t));
    if (!r->points) {
        r->state = "failed";
        snprintf(r->message, sizeof(r->message), "out of memory");
        goto out;
    }
    int k = 0;
    for (int i = 0; i < r->num_channels; i++)
        for (int rate = 0; rate < 3; rate++)
            for (int l = 3; l >= 0; l--)
                if ((r->p.rates_mask & (1u << rate)) && (r->p.levels_mask & (1u << l)) &&
                    !(rate == RADIO_RATE_2MBPS && r->channels[i] >= RADIO_CHANNEL_MAX)) {
                    r->points[k].channel = r->channels[i];
                    r->points[k].rate    = (uint8_t)rate;
                    r->points[k].level   = (uint8_t)l;
                    k++;
                }
    LOG_INFO("Radio survey: %d node(s), %d point(s) on %d channel(s)",
             r->num_nodes, r->num_points, r->num_channels);

    radio_set_rf(r->base.channel, r->base.data_rate, r->base.pa_level);
    for (k = 0; k < r->num_points; k++) {
        pthread_mutex_lock(&gw->mutex);
        int stop = gw->survey_cancel;
        pthread_mutex_unlock(&gw->mutex);
        if (stop) {
            r->state = "cancelled";
            break;
        }
        sv_point_t *pt = &r->points[k];
        snprintf(r->message, sizeof(r->message), "channel %u, %s, PA %s",
                 pt->channel, RATE_NAMES[pt->rate], PA_NAMES[pt->level]);
        publish(gw, r, 0);
        measure(r, pt, &sync_seq);
        r->done = k + 1;
        LOG_DEBUG("Survey: ch %u %s %s: worst %.1f %% mean %.1f %% replied %d/%d",
                  pt->channel, RATE_NAMES[pt->rate], PA_NAMES[pt->level],
                  pt->worst_pct, pt->mean_pct, pt->replied, r->num_nodes);
    }
    if (strcmp(r->state, "running") == 0) {
        r->state = "done";
        snprintf(r->message, sizeof(r->message), "%d point(s) measured in %.1f s",
                 r->done, (double)(mono_ns() - r->t0_ns) / 1e9);
    } else {
        snprintf(r->message, sizeof(r->message), "cancelled after %d of %d point(s)",
                 r->done, r->num_points);
    }

out:
    radio_reconfigure(&r->base, &r->base);   /* exact working settings */
    publish(gw, r, 1);
    LOG_INFO("Radio survey %s: %s", r->state, r->message);
    free(r->points);
    free(r);
    pthread_mutex_lock(&gw->mutex);
    gw->survey_state  = 0;
    gw->survey_cancel = 0;
    gw->beacon_now    = 1;   /* nodes that went hunting come back quickly */
    for (int i = 0; i < gw->cfg->num_nodes; i++) {   /* resend: LEDs went off */
        node_state_t *nd = &gw->cfg->nodes[i];
        if (nd->initialized && !nd->dirty) {
            nd->dirty          = true;
            nd->dirty_since_ns = 0;   /* not a DMX change: no latency sample */
        }
    }
    gw->pending          = 1;   /* the show output resumes at once */
    gw->pending_since_ns = mono_ns();
    pthread_mutex_unlock(&gw->mutex);
}
