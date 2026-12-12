/*
 * dbus.c — D-Bus control interface (sd-bus), see dbus.h.
 *
 * The bus connection is used by this thread only (sd-bus is not thread
 * safe). Method handlers call the control API (control.c); ApplyConfig and
 * Reload block this thread until the main thread has applied the change.
 */

#include "dbus.h"
#include "version.h"
#include "radio.h"
#include "log.h"

#include <systemd/sd-bus.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define BUS_NAME    "org.orchestra.Gateway1"
#define OBJECT_PATH "/org/orchestra/Gateway1"
#define INTERFACE   "org.orchestra.Gateway1"

/* sd_bus_wait() timeout: bounds shutdown and ConfigChanged latency */
#define WAIT_US 250000

static sd_bus      *g_bus;
static pthread_t    g_tid;
static int          g_started;
static atomic_int   g_stop;
static uint32_t     g_signalled_gen;

/* -----------------------------------------------------------------------
 * Helpers
 * --------------------------------------------------------------------- */

static int reply_json(sd_bus_message *m, char *json)
{
    if (!json)
        return -ENOMEM;
    int r = sd_bus_reply_method_return(m, "s", json);
    free(json);
    return r;
}

/* Reply (b, as) with the problems, or the outcome message when there are none */
static int reply_result(sd_bus_message *m, int ok, const config_issues_t *iss,
                        const char *msg)
{
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    if ((r = sd_bus_message_append(reply, "b", ok)) < 0 ||
        (r = sd_bus_message_open_container(reply, 'a', "s")) < 0)
        goto out;
    for (int i = 0; i < iss->count && i < CONFIG_MAX_ISSUES; i++)
        if ((r = sd_bus_message_append(reply, "s", iss->msg[i])) < 0)
            goto out;
    if (iss->count > CONFIG_MAX_ISSUES) {
        char more[64];
        snprintf(more, sizeof(more), "... %d more problem(s)", iss->count - CONFIG_MAX_ISSUES);
        if ((r = sd_bus_message_append(reply, "s", more)) < 0)
            goto out;
    }
    if (msg && msg[0] && (r = sd_bus_message_append(reply, "s", msg)) < 0)
        goto out;
    if ((r = sd_bus_message_close_container(reply)) < 0)
        goto out;
    r = sd_bus_send(NULL, reply, NULL);
out:
    sd_bus_message_unref(reply);
    return r;
}

/* -----------------------------------------------------------------------
 * Methods
 * --------------------------------------------------------------------- */

static int m_get_config(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    return reply_json(m, gw_config_json((gw_ctx_t *)ud));
}

static int m_get_status(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    return reply_json(m, gw_status_json((gw_ctx_t *)ud));
}

static int m_get_nodes(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    return reply_json(m, gw_nodes_json((gw_ctx_t *)ud));
}

static int m_validate(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)ud; (void)e;
    const char *json;
    int r = sd_bus_message_read(m, "s", &json);
    if (r < 0) return r;

    static config_issues_t iss;   /* large: keep it off the thread stack */
    static app_config_t    cfg;
    config_parse(json, &cfg, &iss);

    sd_bus_message *reply = NULL;
    if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) return r;
    if ((r = sd_bus_message_open_container(reply, 'a', "s")) >= 0) {
        for (int i = 0; i < iss.count && i < CONFIG_MAX_ISSUES && r >= 0; i++)
            r = sd_bus_message_append(reply, "s", iss.msg[i]);
        if (r >= 0) r = sd_bus_message_close_container(reply);
        if (r >= 0) r = sd_bus_send(NULL, reply, NULL);
    }
    sd_bus_message_unref(reply);
    return r;
}

static int m_apply(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    const char *json;
    int r = sd_bus_message_read(m, "s", &json);
    if (r < 0) return r;

    static config_issues_t iss;
    char msg[256];
    int rc = gw_apply_json((gw_ctx_t *)ud, json, 1, &iss, msg, sizeof(msg));
    return reply_result(m, rc == 0, &iss, msg);
}

static int m_reload(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    static config_issues_t iss;
    char msg[256];
    int rc = gw_reload((gw_ctx_t *)ud, &iss, msg, sizeof(msg));
    return reply_result(m, rc == 0, &iss, msg);
}

static int m_confirm_radio(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    char msg[256];
    int rc = gw_confirm_radio((gw_ctx_t *)ud, msg, sizeof(msg));
    return sd_bus_reply_method_return(m, "bs", rc == 0, msg);
}

static int m_revert_radio(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    char msg[256];
    int rc = gw_revert_radio((gw_ctx_t *)ud, msg, sizeof(msg));
    return sd_bus_reply_method_return(m, "bs", rc == 0, msg);
}

static int m_identify(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    uint8_t  addr;
    uint32_t seconds;
    int r = sd_bus_message_read(m, "yu", &addr, &seconds);
    if (r < 0) return r;
    if (gw_identify((gw_ctx_t *)ud, addr, seconds) != 0)
        return sd_bus_error_setf(e, INTERFACE ".Error.UnknownNode", "no node with address %u", addr);
    return sd_bus_reply_method_return(m, "");
}

static int m_blackout(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    int on;
    int r = sd_bus_message_read(m, "b", &on);
    if (r < 0) return r;
    gw_set_blackout((gw_ctx_t *)ud, on);
    return sd_bus_reply_method_return(m, "");
}

static int m_pattern(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *name;
    uint32_t    seconds;
    int r = sd_bus_message_read(m, "su", &name, &seconds);
    if (r < 0) return r;
    if (gw_set_pattern((gw_ctx_t *)ud, name, seconds) != 0)
        return sd_bus_error_setf(e, INTERFACE ".Error.UnknownPattern",
                                 "unknown pattern '%s' (off, white, red, green, blue, rainbow, chase, address)",
                                 name);
    return sd_bus_reply_method_return(m, "");
}

static int m_scan(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    uint32_t ms;
    int r = sd_bus_message_read(m, "u", &ms);
    if (r < 0) return r;
    uint16_t hits[RADIO_CHANNELS];
    char     msg[128];
    int sweeps = gw_scan((gw_ctx_t *)ud, ms, hits, msg, sizeof(msg));
    if (sweeps < 0)
        return sd_bus_error_setf(e, INTERFACE ".Error.ScanFailed", "%s", msg);

    sd_bus_message *reply = NULL;
    if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) return r;
    if ((r = sd_bus_message_append(reply, "u", (uint32_t)sweeps)) >= 0 &&
        (r = sd_bus_message_append_array(reply, 'q', hits, sizeof(hits))) >= 0)
        r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int m_survey_start(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    const char *json;
    int r = sd_bus_message_read(m, "s", &json);
    if (r < 0) return r;
    char msg[256];
    int rc = gw_survey_start((gw_ctx_t *)ud, json, msg, sizeof(msg));
    return sd_bus_reply_method_return(m, "bs", rc == 0, msg);
}

static int m_survey_get(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    return reply_json(m, gw_survey_json((gw_ctx_t *)ud));
}

static int m_survey_cancel(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    (void)e;
    return sd_bus_reply_method_return(m, "b", gw_survey_cancel((gw_ctx_t *)ud) == 0);
}

static int p_version(sd_bus *bus, const char *path, const char *iface,
                     const char *prop, sd_bus_message *reply, void *ud,
                     sd_bus_error *e)
{
    (void)bus; (void)path; (void)iface; (void)prop; (void)ud; (void)e;
    return sd_bus_message_append(reply, "s", APP_VERSION);
}

static int p_generation(sd_bus *bus, const char *path, const char *iface,
                        const char *prop, sd_bus_message *reply, void *ud,
                        sd_bus_error *e)
{
    (void)bus; (void)path; (void)iface; (void)prop; (void)e;
    return sd_bus_message_append(reply, "u", gw_config_generation((gw_ctx_t *)ud));
}

static const sd_bus_vtable g_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_ARGS("GetConfig", SD_BUS_NO_ARGS, SD_BUS_RESULT("s", json),
                            m_get_config, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("GetStatus", SD_BUS_NO_ARGS, SD_BUS_RESULT("s", json),
                            m_get_status, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("GetNodes", SD_BUS_NO_ARGS, SD_BUS_RESULT("s", json),
                            m_get_nodes, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("ValidateConfig", SD_BUS_ARGS("s", json),
                            SD_BUS_RESULT("as", problems),
                            m_validate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("ApplyConfig", SD_BUS_ARGS("s", json),
                            SD_BUS_RESULT("b", applied, "as", messages),
                            m_apply, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Reload", SD_BUS_NO_ARGS,
                            SD_BUS_RESULT("b", applied, "as", messages),
                            m_reload, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("ConfirmRadio", SD_BUS_NO_ARGS, SD_BUS_RESULT("b", ok, "s", message),
                            m_confirm_radio, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("RevertRadio", SD_BUS_NO_ARGS, SD_BUS_RESULT("b", ok, "s", message),
                            m_revert_radio, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Identify", SD_BUS_ARGS("y", address, "u", seconds), SD_BUS_NO_RESULT,
                            m_identify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetBlackout", SD_BUS_ARGS("b", on), SD_BUS_NO_RESULT,
                            m_blackout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetTestPattern", SD_BUS_ARGS("s", name, "u", seconds), SD_BUS_NO_RESULT,
                            m_pattern, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("ScanChannels", SD_BUS_ARGS("u", duration_ms),
                            SD_BUS_RESULT("u", sweeps, "aq", hits),
                            m_scan, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("StartSurvey", SD_BUS_ARGS("s", params),
                            SD_BUS_RESULT("b", started, "s", message),
                            m_survey_start, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("GetSurvey", SD_BUS_NO_ARGS, SD_BUS_RESULT("s", json),
                            m_survey_get, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("CancelSurvey", SD_BUS_NO_ARGS, SD_BUS_RESULT("b", cancelled),
                            m_survey_cancel, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Version", "s", p_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ConfigGeneration", "u", p_generation, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_SIGNAL_WITH_ARGS("ConfigChanged", SD_BUS_ARGS("u", generation), 0),
    SD_BUS_VTABLE_END
};

/* -----------------------------------------------------------------------
 * Thread
 * --------------------------------------------------------------------- */

static void emit_config_changed(gw_ctx_t *gw)
{
    uint32_t gen = gw_config_generation(gw);
    if (gen == g_signalled_gen)
        return;
    g_signalled_gen = gen;
    sd_bus_emit_signal(g_bus, OBJECT_PATH, INTERFACE, "ConfigChanged", "u", gen);
    sd_bus_emit_properties_changed(g_bus, OBJECT_PATH, INTERFACE, "ConfigGeneration", NULL);
}

static void *dbus_thread(void *arg)
{
    gw_ctx_t *gw = (gw_ctx_t *)arg;
    while (!atomic_load(&g_stop)) {
        int r = sd_bus_process(g_bus, NULL);
        if (r < 0) {
            LOG_ERROR("D-Bus: processing failed: %s — interface stopped", strerror(-r));
            break;
        }
        emit_config_changed(gw);   /* also covers SIGHUP reloads */
        if (r > 0)
            continue;              /* more to process */
        r = sd_bus_wait(g_bus, WAIT_US);
        if (r < 0 && r != -EINTR) {
            LOG_ERROR("D-Bus: wait failed: %s — interface stopped", strerror(-r));
            break;
        }
    }
    return NULL;
}

int dbus_start(gw_ctx_t *gw)
{
    int r = sd_bus_open_system(&g_bus);
    if (r < 0) {
        LOG_WARN("D-Bus: cannot connect to the system bus (%s) — control interface disabled",
                 strerror(-r));
        return -1;
    }
    r = sd_bus_add_object_vtable(g_bus, NULL, OBJECT_PATH, INTERFACE, g_vtable, gw);
    if (r >= 0)
        r = sd_bus_request_name(g_bus, BUS_NAME, 0);
    if (r < 0) {
        LOG_WARN("D-Bus: cannot register %s (%s) — control interface disabled "
                 "(another instance running, or D-Bus policy not installed?)",
                 BUS_NAME, strerror(-r));
        g_bus = sd_bus_flush_close_unref(g_bus);
        return -1;
    }
    g_signalled_gen = gw_config_generation(gw);
    atomic_store(&g_stop, 0);

    /* Inherit a normal (non real-time) policy: control requests must never
     * delay the radio */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
    struct sched_param sp = { .sched_priority = 0 };
    pthread_attr_setschedparam(&attr, &sp);
    r = pthread_create(&g_tid, &attr, dbus_thread, gw);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        LOG_WARN("D-Bus: cannot create thread — control interface disabled");
        g_bus = sd_bus_flush_close_unref(g_bus);
        return -1;
    }
    g_started = 1;
    LOG_INFO("D-Bus: control interface on %s %s", BUS_NAME, OBJECT_PATH);
    return 0;
}

void dbus_stop(void)
{
    if (!g_started) return;
    atomic_store(&g_stop, 1);
    pthread_join(g_tid, NULL);
    g_bus = sd_bus_flush_close_unref(g_bus);
    g_started = 0;
}
