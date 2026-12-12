#ifndef CONFIG_H
#define CONFIG_H

#include "node.h"
#include "radio.h"
#include <stdint.h>

#define CONFIG_MAX_NODES     64
#define CONFIG_MAX_UNIVERSES 32

typedef struct {
    char     name[64];
    uint16_t id;
    char     multicast[40]; /* dotted-decimal or empty for unicast */
    uint16_t port;
} universe_cfg_t;

typedef struct {
    radio_config_t radio;

    /* Network */
    uint32_t sacn_timeout_ms;
    uint32_t refresh_interval_ms;
    uint32_t coalesce_ms;        /* wait after the first changed universe so
                                    that a whole controller frame goes out in
                                    one burst (0 = disabled) */

    /* Nodes */
    int          num_nodes;
    int          num_polled;      /* nodes without "poll": false */
    node_state_t nodes[CONFIG_MAX_NODES];

    /* Universes */
    int            num_universes;
    universe_cfg_t universes[CONFIG_MAX_UNIVERSES];
} app_config_t;

/* Problems found while parsing a configuration */
#define CONFIG_MAX_ISSUES 32

typedef struct {
    int  count;                          /* may exceed CONFIG_MAX_ISSUES */
    char msg[CONFIG_MAX_ISSUES][160];
} config_issues_t;

/*
 * Parse a JSON configuration. Invalid values are reported in `iss` (may be
 * NULL) and replaced by a default, clamped or skipped, so that the result
 * is always usable. A strict caller rejects the configuration when
 * iss->count > 0.
 * Returns -1 if the text is not a JSON object (nothing usable), 0 otherwise.
 */
int config_parse(const char *json, app_config_t *cfg, config_issues_t *iss);

/* Read a whole file into a malloc'ed NUL-terminated string (NULL on error). */
char *config_read_file(const char *path);

/*
 * Write `json` to `path` atomically (temporary file + rename). The previous
 * file is kept as <path>.bak. Returns 0 on success, -1 (errno set) on failure.
 */
int config_write_file(const char *path, const char *json);

/*
 * Load configuration from path (lenient: problems are logged as warnings).
 * If the file does not exist, write the built-in default and use it.
 * On success *json_out (may be NULL) receives the malloc'ed source text.
 * Returns 0 on success, -1 on failure.
 */
int config_load(const char *path, app_config_t *cfg, char **json_out);

/* Print a human-readable summary of the loaded configuration. */
void config_print(const app_config_t *cfg);

/* Find a universe by its sACN universe id. Returns NULL if not found. */
universe_cfg_t *config_find_universe(const app_config_t *cfg, uint16_t universe_id);

#endif /* CONFIG_H */
