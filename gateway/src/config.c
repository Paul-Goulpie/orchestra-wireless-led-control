/*
 * config.c — JSON configuration loader.
 *
 * The built-in default configuration is embedded via the xxd-generated header
 * default_config_data.h (created by `make` from resources/default_config.json).
 */

#include "config.h"
#include "log.h"

#define SACN_DEFAULT_PORT 5568
#include "default_config_data.h"

#include <cjson/cJSON.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>


/* -----------------------------------------------------------------------
 * Issue collection
 * --------------------------------------------------------------------- */

static void issue(config_issues_t *iss, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void issue(config_issues_t *iss, const char *fmt, ...)
{
    if (!iss) return;
    if (iss->count < CONFIG_MAX_ISSUES) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(iss->msg[iss->count], sizeof(iss->msg[0]), fmt, ap);
        va_end(ap);
    }
    iss->count++;
}

/*
 * Typed getters. A missing key keeps the default silently; a key of the
 * wrong type or out of range is reported and keeps the default.
 * `where` names the enclosing object in messages ("radio", "node 'x'").
 * Return 1 when *out was set.
 */
static int get_num(const cJSON *obj, const char *key, double min, double max,
                   double *out, const char *where, config_issues_t *iss)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it) return 0;
    if (!cJSON_IsNumber(it)) {
        issue(iss, "%s: '%s' must be a number", where, key);
        return 0;
    }
    double v = it->valuedouble;
    if (v != (double)(long long)v) {
        issue(iss, "%s: '%s' must be an integer (got %g)", where, key, v);
        return 0;
    }
    if (v < min || v > max) {
        issue(iss, "%s: '%s' = %g out of range %g-%g", where, key, v, min, max);
        return 0;
    }
    *out = v;
    return 1;
}

static int get_str(const cJSON *obj, const char *key, char *dst, size_t dst_size,
                   const char *where, config_issues_t *iss)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it) return 0;
    if (!cJSON_IsString(it)) {
        issue(iss, "%s: '%s' must be a string", where, key);
        return 0;
    }
    if (strlen(it->valuestring) >= dst_size) {
        issue(iss, "%s: '%s' longer than %zu characters", where, key, dst_size - 1);
        return 0;
    }
    strcpy(dst, it->valuestring);
    return 1;
}

/* Map a string to an index in `names` (NULL-terminated); -1 if absent */
static int get_enum(const cJSON *obj, const char *key, const char *const *names,
                    const char *where, config_issues_t *iss)
{
    char buf[32];
    if (!get_str(obj, key, buf, sizeof(buf), where, iss))
        return -1;
    for (int i = 0; names[i]; i++)
        if (strcmp(buf, names[i]) == 0)
            return i;
    char list[96] = "";
    for (int i = 0; names[i]; i++) {
        strncat(list, i ? ", " : "", sizeof(list) - strlen(list) - 1);
        strncat(list, names[i], sizeof(list) - strlen(list) - 1);
    }
    issue(iss, "%s: '%s' = \"%s\" is not one of: %s", where, key, buf, list);
    return -1;
}

/* -----------------------------------------------------------------------
 * Defaults
 * --------------------------------------------------------------------- */

static void set_defaults(app_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strncpy(cfg->radio.spi_device, "/dev/spidev0.0",
            sizeof(cfg->radio.spi_device) - 1);
    cfg->radio.spi_speed_hz     = 10000000;
    cfg->radio.ce_pin           = 25;
    cfg->radio.channel          = 76;
    cfg->radio.data_rate        = RADIO_RATE_1MBPS;
    cfg->radio.pa_level         = RADIO_PA_MAX;
    cfg->radio.repeat_count     = 1;
    cfg->radio.irq_pin          = -1;
    cfg->radio.sync_count       = 3;
    cfg->radio.poll_interval_ms = 0;
    cfg->radio.poll_window_us   = 2500;
    cfg->radio.poll_idle_ms     = 300;
    cfg->radio.home_channel     = 76;
    cfg->radio.home_data_rate   = RADIO_RATE_1MBPS;
    cfg->radio.beacon_interval_ms = 1000;
    cfg->sacn_timeout_ms        = 2000;
    cfg->refresh_interval_ms    = 1000;
    cfg->coalesce_ms            = 2;
}

/* -----------------------------------------------------------------------
 * JSON parsing
 * --------------------------------------------------------------------- */

static const char *const RATE_NAMES[] = { "250kbps", "1mbps", "2mbps", NULL };
static const char *const PA_NAMES[]   = { "min", "low", "high", "max", NULL };

static void parse_radio(const cJSON *radio, radio_config_t *r, config_issues_t *iss)
{
    const char *w = "radio";
    double v;
    int    e;

    get_str(radio, "spi_device", r->spi_device, sizeof(r->spi_device), w, iss);
    if (get_num(radio, "spi_speed_hz", 100000, 50000000, &v, w, iss)) r->spi_speed_hz = (uint32_t)v;
    if (get_num(radio, "ce_pin",       0, 255,  &v, w, iss)) r->ce_pin       = (uint8_t)v;
    if (get_num(radio, "irq_pin",     -1, 1023, &v, w, iss)) r->irq_pin      = (int)v;
    if (get_num(radio, "channel",      0, RADIO_CHANNEL_MAX,  &v, w, iss)) r->channel      = (uint8_t)v;
    if (get_num(radio, "repeat_count", 0, 5,    &v, w, iss)) r->repeat_count = (int)v;
    if (get_num(radio, "sync_count",   0, 10,   &v, w, iss)) r->sync_count   = (int)v;
    if (get_num(radio, "poll_interval_ms", 0, 60000, &v, w, iss)) r->poll_interval_ms = (uint32_t)v;
    if (get_num(radio, "poll_window_us", 300, 20000, &v, w, iss)) r->poll_window_us   = (uint32_t)v;
    if (get_num(radio, "poll_idle_ms", 0, 60000, &v, w, iss))     r->poll_idle_ms     = (uint32_t)v;
    if (get_num(radio, "poll_only", 0, NODE_MAX_ADDR, &v, w, iss)) r->poll_only       = (uint8_t)v;
    if ((e = get_enum(radio, "data_rate", RATE_NAMES, w, iss)) >= 0)
        r->data_rate = (radio_rate_t)e;   /* RATE_NAMES follows radio_rate_t */
    if (get_num(radio, "home_channel", 0, RADIO_CHANNEL_MAX, &v, w, iss)) r->home_channel = (uint8_t)v;
    if ((e = get_enum(radio, "home_data_rate", RATE_NAMES, w, iss)) >= 0)
        r->home_data_rate = (radio_rate_t)e;
    if (get_num(radio, "beacon_interval_ms", 0, 10000, &v, w, iss)) {
        r->beacon_interval_ms = (uint32_t)v;
        if (v > 0 && v < 200) {
            issue(iss, "%s: 'beacon_interval_ms' below 200 ms (0 = off)", w);
        }
    }
    if ((e = get_enum(radio, "pa_level", PA_NAMES, w, iss)) >= 0)
        r->pa_level = (radio_pa_t)e;      /* PA_NAMES follows radio_pa_t */

    /* 2 Mbps is 2 MHz wide: the top channel would spill past 2483.5 MHz */
    if (r->data_rate == RADIO_RATE_2MBPS && r->channel >= RADIO_CHANNEL_MAX) {
        issue(iss, "%s: channel %u at 2mbps leaves the ISM band — using %u",
              w, r->channel, RADIO_CHANNEL_MAX - 1);
        r->channel = RADIO_CHANNEL_MAX - 1;
    }
    if (r->home_data_rate == RADIO_RATE_2MBPS && r->home_channel >= RADIO_CHANNEL_MAX) {
        issue(iss, "%s: home_channel %u at 2mbps leaves the ISM band — using %u",
              w, r->home_channel, RADIO_CHANNEL_MAX - 1);
        r->home_channel = RADIO_CHANNEL_MAX - 1;
    }
}

static void parse_network(const cJSON *net, app_config_t *cfg, config_issues_t *iss)
{
    const char *w = "network";
    double v;
    if (get_num(net, "sacn_timeout_ms",     100, 60000, &v, w, iss)) cfg->sacn_timeout_ms     = (uint32_t)v;
    if (get_num(net, "refresh_interval_ms", 50,  60000, &v, w, iss)) cfg->refresh_interval_ms = (uint32_t)v;
    if (get_num(net, "coalesce_ms",         0,   50,    &v, w, iss)) cfg->coalesce_ms         = (uint32_t)v;
}

static void parse_universes(const cJSON *univs, app_config_t *cfg, config_issues_t *iss)
{
    int n = cJSON_GetArraySize(univs);
    if (n > CONFIG_MAX_UNIVERSES)
        issue(iss, "universes: %d entries, only the first %d are used", n, CONFIG_MAX_UNIVERSES);

    for (int i = 0; i < n && cfg->num_universes < CONFIG_MAX_UNIVERSES; i++) {
        const cJSON *u = cJSON_GetArrayItem(univs, i);
        char where[48];
        snprintf(where, sizeof(where), "universe #%d", i + 1);
        if (!cJSON_IsObject(u)) {
            issue(iss, "%s: must be an object — skipped", where);
            continue;
        }

        universe_cfg_t uc = { .port = SACN_DEFAULT_PORT };
        double v;
        get_str(u, "name", uc.name, sizeof(uc.name), where, iss);
        get_str(u, "multicast", uc.multicast, sizeof(uc.multicast), where, iss);
        if (get_num(u, "port", 1, 65535, &v, where, iss)) uc.port = (uint16_t)v;
        if (!get_num(u, "id", 1, 63999, &v, where, iss)) {
            if (!cJSON_GetObjectItemCaseSensitive(u, "id"))
                issue(iss, "%s: 'id' is missing — skipped", where);
            continue;
        }
        uc.id = (uint16_t)v;

        if (config_find_universe(cfg, uc.id)) {
            issue(iss, "%s: id %u already used — skipped", where, uc.id);
            continue;
        }
        cfg->universes[cfg->num_universes++] = uc;
    }
}

static void parse_nodes(const cJSON *nodes, app_config_t *cfg, config_issues_t *iss)
{
    int n = cJSON_GetArraySize(nodes);
    if (n > CONFIG_MAX_NODES)
        issue(iss, "nodes: %d entries, only the first %d are used", n, CONFIG_MAX_NODES);

    for (int i = 0; i < n && cfg->num_nodes < CONFIG_MAX_NODES; i++) {
        const cJSON *nd = cJSON_GetArrayItem(nodes, i);
        char where[96];
        snprintf(where, sizeof(where), "node #%d", i + 1);
        if (!cJSON_IsObject(nd)) {
            issue(iss, "%s: must be an object — skipped", where);
            continue;
        }

        node_state_t ns;
        memset(&ns, 0, sizeof(ns));
        ns.num_leds  = NODE_MAX_LEDS;
        ns.dmx_start = 1;
        get_str(nd, "name", ns.name, sizeof(ns.name), where, iss);
        if (ns.name[0])
            snprintf(where, sizeof(where), "node #%d '%s'", i + 1, ns.name);

        double v;
        /* The radio packet carries NODE_MAX_LEDS LEDs: a larger value
         * would overflow the node RGB buffers. */
        if (get_num(nd, "num_leds",  1, NODE_MAX_LEDS, &v, where, iss)) ns.num_leds  = (uint8_t)v;
        if (get_num(nd, "dmx_start", 1, 512,           &v, where, iss)) ns.dmx_start = (uint16_t)v;

        /* "poll": false — no presence poll for this address (no hardware
         * behind it yet, or a node that must stay silent) */
        const cJSON *poll = cJSON_GetObjectItemCaseSensitive(nd, "poll");
        if (poll && !cJSON_IsBool(poll))
            issue(iss, "%s: 'poll' must be true or false — ignored", where);
        else if (poll)
            ns.no_poll = cJSON_IsFalse(poll);

        if (!get_num(nd, "address", 1, NODE_MAX_ADDR, &v, where, iss)) {
            if (!cJSON_GetObjectItemCaseSensitive(nd, "address"))
                issue(iss, "%s: 'address' is missing — skipped", where);
            else
                issue(iss, "%s: skipped (invalid address)", where);
            continue;
        }
        ns.address = (uint8_t)v;

        if (!get_num(nd, "universe_id", 1, 63999, &v, where, iss)) {
            issue(iss, "%s: 'universe_id' missing or invalid — skipped", where);
            continue;
        }
        ns.universe_id = (uint16_t)v;

        int dup = 0;
        for (int j = 0; j < cfg->num_nodes; j++)
            if (cfg->nodes[j].address == ns.address) dup = 1;
        if (dup) {
            issue(iss, "%s: address %u already used — skipped", where, ns.address);
            continue;
        }
        if (ns.dmx_start + ns.num_leds * 3 - 1 > 512)
            issue(iss, "%s: channels %u-%u exceed the 512-slot universe",
                  where, ns.dmx_start, ns.dmx_start + ns.num_leds * 3 - 1);

        cfg->nodes[cfg->num_nodes++] = ns;
        if (!ns.no_poll)
            cfg->num_polled++;
    }

    /* Universe references, checked once all universes are known */
    for (int i = 0; i < cfg->num_nodes; i++)
        if (!config_find_universe(cfg, cfg->nodes[i].universe_id))
            issue(iss, "node '%s' (address %u): universe %u is not in 'universes'",
                  cfg->nodes[i].name, cfg->nodes[i].address, cfg->nodes[i].universe_id);
}

int config_parse(const char *json, app_config_t *cfg, config_issues_t *iss)
{
    if (iss) iss->count = 0;
    set_defaults(cfg);

    cJSON *root = cJSON_Parse(json);
    if (!root) {
        const char *err = cJSON_GetErrorPtr();
        int line = 1;
        if (err)
            for (const char *p = json; p < err; p++)
                if (*p == '\n') line++;
        char near[41] = "";   /* one line excerpt, control characters as spaces */
        for (int k = 0; err && err[k] && k < 40; k++)
            near[k] = (unsigned char)err[k] < ' ' ? ' ' : err[k];
        issue(iss, "JSON syntax error at line %d near: '%s'", line, near[0] ? near : "end of text");
        return -1;
    }
    if (!cJSON_IsObject(root)) {
        issue(iss, "the configuration must be a JSON object");
        cJSON_Delete(root);
        return -1;
    }

    static const char *const KNOWN[] = { "radio", "network", "universes", "nodes", NULL };
    for (const cJSON *it = root->child; it; it = it->next) {
        int known = 0;
        for (int i = 0; KNOWN[i]; i++)
            if (it->string && strcmp(it->string, KNOWN[i]) == 0) known = 1;
        if (!known)
            issue(iss, "unknown top-level key '%s'", it->string ? it->string : "?");
    }

    const cJSON *radio = cJSON_GetObjectItemCaseSensitive(root, "radio");
    if (cJSON_IsObject(radio))      parse_radio(radio, &cfg->radio, iss);
    else if (radio)                 issue(iss, "'radio' must be an object");

    const cJSON *net = cJSON_GetObjectItemCaseSensitive(root, "network");
    if (cJSON_IsObject(net))        parse_network(net, cfg, iss);
    else if (net)                   issue(iss, "'network' must be an object");

    const cJSON *univs = cJSON_GetObjectItemCaseSensitive(root, "universes");
    if (cJSON_IsArray(univs))       parse_universes(univs, cfg, iss);
    else if (univs)                 issue(iss, "'universes' must be an array");
    if (cfg->num_universes == 0)
        issue(iss, "no universe configured");

    const cJSON *nodes = cJSON_GetObjectItemCaseSensitive(root, "nodes");
    if (cJSON_IsArray(nodes))       parse_nodes(nodes, cfg, iss);
    else if (nodes)                 issue(iss, "'nodes' must be an array");

    cJSON_Delete(root);
    return 0;
}

/* -----------------------------------------------------------------------
 * Files
 * --------------------------------------------------------------------- */

char *config_read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;

    char  *buf = NULL;
    long   sz;
    if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) >= 0 && sz < (1L << 20) &&
        fseek(f, 0, SEEK_SET) == 0 && (buf = (char *)malloc((size_t)sz + 1))) {
        if (fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
            buf[sz] = '\0';
        } else {
            free(buf);
            buf = NULL;
        }
    }
    fclose(f);
    return buf;
}

int config_write_file(const char *path, const char *json)
{
    char tmp[512], bak[512];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp) ||
        snprintf(bak, sizeof(bak), "%s.bak", path) >= (int)sizeof(bak)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    size_t len = strlen(json);
    int ok = fwrite(json, 1, len, f) == len;
    if (ok && len && json[len - 1] != '\n')
        ok = fputc('\n', f) != EOF;
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    int saved = errno;
    if (fclose(f) != 0 && ok) { ok = 0; saved = errno; }
    if (!ok) {
        unlink(tmp);
        errno = saved;
        return -1;
    }
    chmod(tmp, 0644);

    /* Keep the previous version; a missing file is not an error */
    if (link(path, bak) != 0 && errno == EEXIST) {
        unlink(bak);
        if (link(path, bak) != 0)
            LOG_WARN("Cannot keep %s: %s", bak, strerror(errno));
    }
    if (rename(tmp, path) != 0) {
        saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    return 0;
}

/* -----------------------------------------------------------------------
 * Startup load
 * --------------------------------------------------------------------- */

int config_load(const char *path, app_config_t *cfg, char **json_out)
{
    char *buf = config_read_file(path);
    if (!buf) {
        if (errno != ENOENT) {
            LOG_ERROR("Cannot read '%s': %s", path, strerror(errno));
            return -1;
        }
        LOG_WARN("Config '%s' not found — writing built-in default", path);

        buf = (char *)malloc(default_config_data_len + 1);
        if (!buf) return -1;
        memcpy(buf, default_config_data, default_config_data_len);
        buf[default_config_data_len] = '\0';

        if (config_write_file(path, buf) == 0)
            LOG_INFO("Default config written to '%s'", path);
        else
            LOG_WARN("Cannot write default config to '%s': %s", path, strerror(errno));
    }

    config_issues_t iss;
    int ret = config_parse(buf, cfg, &iss);
    for (int i = 0; i < iss.count && i < CONFIG_MAX_ISSUES; i++)
        (ret ? log_msg(LOG_ERROR, "Config: %s", iss.msg[i])
             : log_msg(LOG_WARN,  "Config: %s", iss.msg[i]));
    if (iss.count > CONFIG_MAX_ISSUES)
        LOG_WARN("Config: ... %d more problem(s)", iss.count - CONFIG_MAX_ISSUES);

    if (ret == 0 && json_out)
        *json_out = buf;
    else
        free(buf);
    return ret;
}

/* -----------------------------------------------------------------------
 * Summary
 * --------------------------------------------------------------------- */

void config_print(const app_config_t *cfg)
{
    const char *rate_str =
        (cfg->radio.data_rate == RADIO_RATE_250KBPS) ? "250kbps" :
        (cfg->radio.data_rate == RADIO_RATE_2MBPS)   ? "2mbps"   : "1mbps";

    LOG_INFO("--- Configuration ---");
    static const char *const pa_str[] = { "min", "low", "high", "max" };
    LOG_INFO("  Radio: spi=%s speed=%u ce=%u irq=%d ch=%u rate=%s pa=%s repeat=%d sync=%d poll=%ums idle=%ums",
             cfg->radio.spi_device, cfg->radio.spi_speed_hz,
             cfg->radio.ce_pin, cfg->radio.irq_pin, cfg->radio.channel,
             rate_str, pa_str[cfg->radio.pa_level & 3],
             cfg->radio.repeat_count, cfg->radio.sync_count, cfg->radio.poll_interval_ms,
             cfg->radio.poll_idle_ms);
    LOG_INFO("  Radio home: ch=%u rate=%s beacon=%ums", cfg->radio.home_channel,
             cfg->radio.home_data_rate == RADIO_RATE_250KBPS ? "250kbps" :
             cfg->radio.home_data_rate == RADIO_RATE_2MBPS   ? "2mbps" : "1mbps",
             cfg->radio.beacon_interval_ms);
    LOG_INFO("  Network: sacn_timeout=%ums refresh=%ums coalesce=%ums",
             cfg->sacn_timeout_ms, cfg->refresh_interval_ms, cfg->coalesce_ms);
    LOG_INFO("  Universes (%d):", cfg->num_universes);
    for (int i = 0; i < cfg->num_universes; i++) {
        const universe_cfg_t *u = &cfg->universes[i];
        LOG_INFO("    [%d] id=%-5u  mc=%-16s  port=%u  name=%s",
                 i, u->id, u->multicast[0] ? u->multicast : "-",
                 u->port, u->name);
    }
    LOG_INFO("  Nodes (%d):", cfg->num_nodes);
    for (int i = 0; i < cfg->num_nodes; i++) {
        const node_state_t *n = &cfg->nodes[i];
        LOG_INFO("    [%2d] addr=%-3u leds=%-3u univ=%-2u dmx_start=%-4u name=%s%s",
                 i, n->address, n->num_leds,
                 n->universe_id, n->dmx_start, n->name, n->no_poll ? " (no poll)" : "");
    }
    LOG_INFO("---------------------");
}

universe_cfg_t *config_find_universe(const app_config_t *cfg, uint16_t universe_id)
{
    for (int i = 0; i < cfg->num_universes; i++)
        if (cfg->universes[i].id == universe_id)
            return (universe_cfg_t *)&cfg->universes[i];
    return NULL;
}
