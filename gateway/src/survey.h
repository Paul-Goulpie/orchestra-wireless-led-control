#ifndef SURVEY_H
#define SURVEY_H

/*
 * Radio survey: find the best channel / data rate / PA level for the rig.
 *
 * For every candidate channel and data rate, and every PA level, the nodes
 * are sent on a short "probe" (firmware >= 2.8: they come back on their own
 * after a fixed dwell, whatever they heard), receive a run of numbered TEST
 * packets, then are polled for how many they got. The nRF24 has no RSSI:
 * the link margin is measured by stepping the PA down (6 dB per level): a
 * setting that still reaches every node two levels lower has ~12 dB to
 * spare. The result ranks the settings and recommends the fastest data rate
 * (shortest bursts, lowest latency) that keeps the requested margin.
 *
 * Only the nodes answering the presence polls take part (an absent node
 * would fail every point); the others are listed in "absent".
 *
 * The survey runs on the main thread (it owns the radio); the show output
 * stops meanwhile (the nodes switch their LEDs off after 2 s).
 */

#include <stddef.h>
#include <stdint.h>

#include "gateway.h"

#define SURVEY_MAX_CHANNELS 8

typedef struct {
    uint8_t channels[SURVEY_MAX_CHANNELS]; /* explicit list, else picked by a scan */
    int     num_channels;
    int     auto_channels;   /* channels to pick when none given (current included) */
    uint8_t rates_mask;      /* bit = radio_rate_t */
    uint8_t levels_mask;     /* bit = radio_pa_t */
    int     packets;         /* TEST packets per point */
    double  target_pct;      /* worst node must receive at least this */
    int     margin_db;       /* PA headroom wanted (6 dB per level) */
} survey_params_t;

/* Parse the StartSurvey JSON ("" or "{}" = defaults). 0 or -1 with msg. */
int survey_parse_params(const char *json, survey_params_t *p, char *msg, size_t msg_len);

/* Run the survey requested in gw (main thread only), publishing progress
 * and results in gw->survey_json. */
void survey_run(gw_ctx_t *gw);

#endif /* SURVEY_H */
