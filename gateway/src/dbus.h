#ifndef DBUS_H
#define DBUS_H

#include "gateway.h"

/*
 * D-Bus control interface on the system bus, served by its own thread.
 *
 *   bus name   org.orchestra.Gateway1
 *   object     /org/orchestra/Gateway1
 *   interface  org.orchestra.Gateway1
 *
 *   GetConfig()          -> s       active configuration (JSON text)
 *   GetStatus()          -> s       version, counters, universes (JSON)
 *   GetNodes()           -> s       node mapping and current RGB (JSON)
 *   ValidateConfig(s)    -> as      problems found (empty = valid)
 *   ApplyConfig(s)       -> b, as   validate, save, apply; b = applied,
 *                                   as = problems or outcome message
 *   Reload()             -> b, as   re-read the configuration file
 *   Identify(y address, u seconds)    blink a node white (0 s = stop)
 *   SetBlackout(b on)                  every node off, DMX ignored
 *   SetTestPattern(s name, u seconds)  off, white, red, green, blue, rainbow,
 *                                      chase, address (0 s = until stopped)
 *   ScanChannels(u duration_ms) -> u sweeps, aq hits
 *                                   spectrum scan (100-1500 ms, TX paused);
 *                                   hits[ch] = sweeps with a carrier on ch
 *   property Version     s
 *   property ConfigGeneration u     changes at each applied configuration
 *   signal ConfigChanged(u generation)
 *
 * Access is granted by the D-Bus policy (root and the orchgateway group).
 */

/* Start the D-Bus thread. Returns 0, or -1 if the bus is unavailable (the
 * gateway keeps running without it). */
int  dbus_start(gw_ctx_t *gw);

/* Stop the D-Bus thread (no-op if not started). */
void dbus_stop(void);

#endif /* DBUS_H */
