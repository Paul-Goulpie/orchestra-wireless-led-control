/*
 * radio.cpp — C++ wrapper around the RF24 Linux library.
 *
 * Bursts are streamed through the 3-level TX FIFO: CE stays HIGH and new
 * payloads are loaded while previous ones are on air, so packets leave
 * back-to-back instead of waiting for each TX_DS before loading the next.
 * Repetitions are interleaved (all packets, then all packets again) for time
 * diversity against short interference bursts.
 *
 * TX modes:
 *   IRQ-driven (irq_pin >= 0): when the FIFO is full, poll() on a falling-edge
 *     event from the GPIO character device (Linux GPIO uAPI v2, /dev/gpiochipN).
 *     The IRQ pin (active LOW) is asserted by the NRF24L01+ when TX_DS fires,
 *     i.e. after a packet has been sent over the air.
 *     MAX_RT and RX_DR are masked on the IRQ pin (auto-ACK disabled → MAX_RT
 *     never fires; we are TX-only → RX_DR irrelevant).
 *
 *   Blocking fallback (irq_pin = -1): RF24::writeFast() / txStandBy() poll the
 *     STATUS register over SPI.
 *
 * GPIO numbering: irq_pin and ce_pin are line offsets on the GPIO chip
 * RF24_LINUX_GPIO_CHIP (default /dev/gpiochip0) — e.g. BCM numbers on a
 * Raspberry Pi. The legacy sysfs interface (/sys/class/gpio) is not used:
 * its global numbering depends on the kernel (base 512 on recent kernels).
 *
 * Library: https://github.com/nRF24/RF24
 * Install: see gateway/docs/INSTALL.md
 */

#include "radio.h"
#include "node.h"
#include "log.h"

#include <RF24/RF24.h>

#include <linux/gpio.h>
#include <sys/ioctl.h>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

/* Broadcast pipe address — must match firmware (pipe address 0xE8E8F0F0E1,
 * stored LSByte-first as required by the library). */
static const uint8_t PIPE_ADDR[5] = { 0xE1, 0xF0, 0xF0, 0xE8, 0xE8 };
/* Uplink replies (firmware REPLY_ADDR 0xE8E8F0F0D2, LSB first) */
static const uint8_t REPLY_ADDR[5] = { 0xD2, 0xF0, 0xF0, 0xE8, 0xE8 };

/* IRQ TX timeout: at 1 Mbps a 32-byte packet takes ~350 µs.
 * 5 ms is very conservative but keeps us responsive. */
#define IRQ_TX_TIMEOUT_MS 5

/* GPIO chip shared with the RF24 library (CE line), so that irq_pin and
 * ce_pin use the same numbering. Overridable at build time. */
#ifndef RF24_LINUX_GPIO_CHIP
#define RF24_LINUX_GPIO_CHIP "/dev/gpiochip0"
#endif

static RF24 *g_radio   = nullptr;
static int   g_repeats = 1;
static int   g_stream_max = 0;  /* max packets per continuous TX stretch (~4 ms) */
static int   g_stream_n   = 0;  /* packets sent since CE was last raised */
static int   g_irq_fd  = -1;   /* GPIO line request fd, -1 = IRQ not used */

/* -----------------------------------------------------------------------
 * GPIO character device helpers (Linux GPIO uAPI v2)
 * --------------------------------------------------------------------- */

/* Request `line` on `chip` as an input with falling-edge detection.
 * Returns the line request fd (readable / pollable for edge events),
 * or -1 on error. */
static int irq_gpio_setup(const char *chip, int line)
{
    int chip_fd = open(chip, O_RDONLY | O_CLOEXEC);
    if (chip_fd < 0) {
        LOG_ERROR("IRQ: open %s: %s", chip, strerror(errno));
        return -1;
    }

    struct gpio_v2_line_request req;
    memset(&req, 0, sizeof(req));
    req.offsets[0]   = (uint32_t)line;
    req.num_lines    = 1;
    /* IRQ is active LOW → interrupt asserted on the falling edge.
     * Pull-up keeps the line defined if the module is unplugged. */
    req.config.flags = GPIO_V2_LINE_FLAG_INPUT |
                       GPIO_V2_LINE_FLAG_EDGE_FALLING |
                       GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
    req.event_buffer_size = 16;
    snprintf(req.consumer, sizeof(req.consumer), "orchgateway-irq");

    int ret = ioctl(chip_fd, GPIO_V2_GET_LINE_IOCTL, &req);
    int err = errno;
    close(chip_fd);   /* the line request fd stays valid on its own */

    if (ret < 0) {
        LOG_ERROR("IRQ: request line %d on %s: %s", line, chip, strerror(err));
        return -1;
    }

    /* Non-blocking reads so that draining stale events never blocks */
    int fl = fcntl(req.fd, F_GETFL);
    fcntl(req.fd, F_SETFL, fl | O_NONBLOCK);
    return req.fd;
}

/* Discard any queued edge event (must be called before loading a packet). */
static void irq_drain_events(void)
{
    struct gpio_v2_line_event ev[4];
    while (read(g_irq_fd, ev, sizeof(ev)) > 0)
        ;
}

/* -----------------------------------------------------------------------
 * IRQ-driven FIFO wait
 *
 * Waits until the TX FIFO is no longer full (until_empty = false) or is
 * empty (until_empty = true). Each loop iteration:
 *   1. drains queued edge events,
 *   2. clears TX_DS (whatHappened) so that IRQ goes back HIGH and the next
 *      completed packet produces a new falling edge,
 *   3. checks the FIFO state (completions before step 2 are visible here),
 *   4. otherwise sleeps in poll() until the next edge.
 * A completion between steps 1 and 2 may leave a stale event: poll() then
 * returns early and the loop simply re-checks the FIFO.
 * --------------------------------------------------------------------- */

static bool wait_tx_fifo(bool until_empty)
{
    for (;;) {
        irq_drain_events();

        bool tx_ok, tx_fail, rx_ready;
        g_radio->whatHappened(tx_ok, tx_fail, rx_ready);

        bool done = until_empty ? g_radio->isFifo(true, true)     /* empty */
                                : !g_radio->isFifo(true, false);  /* not full */
        if (done)
            return true;

        struct pollfd pfd = { .fd = g_irq_fd, .events = POLLIN, .revents = 0 };
        if (poll(&pfd, 1, IRQ_TX_TIMEOUT_MS) <= 0) {
            LOG_WARN("Radio: IRQ TX timeout (%d ms) — flushing TX FIFO",
                     IRQ_TX_TIMEOUT_MS);
            g_radio->flush_tx();
            g_radio->whatHappened(tx_ok, tx_fail, rx_ready);
            return false;
        }
    }
}

/* -----------------------------------------------------------------------
 * RF settings (channel, data rate, PA, repeats), shared by init/reconfigure
 * --------------------------------------------------------------------- */

static void set_rate(radio_rate_t rate)
{
    switch (rate) {
    case RADIO_RATE_250KBPS: g_radio->setDataRate(RF24_250KBPS); break;
    case RADIO_RATE_2MBPS:   g_radio->setDataRate(RF24_2MBPS);   break;
    default:
    case RADIO_RATE_1MBPS:   g_radio->setDataRate(RF24_1MBPS);   break;
    }
}

/* Packets per TX stretch so that one stretch stays under ~4 ms
 * (on-air time ~1.29 ms / 325 us / 165 us at 250k / 1M / 2M) */
static int stream_max(radio_rate_t rate)
{
    return rate == RADIO_RATE_250KBPS ? 3 : rate == RADIO_RATE_2MBPS ? 24 : 12;
}

static void apply_rf(const radio_config_t *cfg)
{
    g_repeats = (cfg->repeat_count >= 0) ? cfg->repeat_count : 0;

    g_radio->setChannel(cfg->channel);

    set_rate(cfg->data_rate);

    static const rf24_pa_dbm_e pa_map[] = {
        RF24_PA_MIN, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX
    };
    g_stream_max = stream_max(cfg->data_rate);

    g_radio->setPALevel(pa_map[cfg->pa_level <= RADIO_PA_MAX ? cfg->pa_level : RADIO_PA_MAX]);
}

static void log_radio(const char *what, const radio_config_t *cfg)
{
    const char *rate_str = (cfg->data_rate == RADIO_RATE_250KBPS) ? "250kbps" :
                           (cfg->data_rate == RADIO_RATE_2MBPS)   ? "2mbps"   : "1mbps";

    static const char *pa_str[] = { "min", "low", "high", "max" };

    LOG_INFO("%s — chip=%s channel=%u rate=%s pa=%s CE=%u IRQ=%s SPI=%s repeat=%d sync=%d stretch=%d",
             what, g_radio->isPVariant() ? "nRF24L01+" : "nRF24L01",
             cfg->channel, rate_str,
             pa_str[cfg->pa_level <= RADIO_PA_MAX ? cfg->pa_level : RADIO_PA_MAX],
             cfg->ce_pin,
             g_irq_fd >= 0 ? "enabled" : "disabled (blocking)",
             cfg->spi_device, g_repeats, cfg->sync_count, g_stream_max);
}

/* -----------------------------------------------------------------------
 * Public C interface
 * --------------------------------------------------------------------- */

extern "C" {

int radio_init(const radio_config_t *cfg)
{
    if (!cfg) return -1;

    /* Derive SPI CSN index from device path: "/dev/spidev0.0" → 0 */
    uint8_t csn = 0;
    const char *dot = strrchr(cfg->spi_device, '.');
    if (dot && *(dot + 1) != '\0')
        csn = (uint8_t)(*(dot + 1) - '0');

    g_radio = new RF24(cfg->ce_pin, csn, cfg->spi_speed_hz);

    if (!g_radio->begin()) {
        LOG_ERROR("RF24::begin() failed — check wiring, SPI device %s, CE=%u",
                  cfg->spi_device, cfg->ce_pin);
        delete g_radio;
        g_radio = nullptr;
        return -1;
    }

    apply_rf(cfg);
    g_radio->setAutoAck(false);
    g_radio->setPayloadSize(NODE_PACKET_SIZE);
    g_radio->openWritingPipe(PIPE_ADDR);
    g_radio->stopListening();

    /* ---- IRQ pin setup ---- */
    if (cfg->irq_pin >= 0) {
        /*
         * Mask MAX_RT and RX_DR on the IRQ pin — only TX_DS will assert it.
         * maskIRQ(tx_ok=false, tx_fail=true, rx_ready=true):
         *   false → TX_DS  NOT masked → asserts IRQ on successful TX
         *   true  → MAX_RT masked    → never fires (no auto-ACK)
         *   true  → RX_DR  masked    → we are TX-only
         */
        g_radio->maskIRQ(false, true, true);

        g_irq_fd = irq_gpio_setup(RF24_LINUX_GPIO_CHIP, cfg->irq_pin);
        if (g_irq_fd < 0) {
            LOG_WARN("IRQ line %d setup failed — falling back to blocking TX",
                     cfg->irq_pin);
        } else {
            LOG_INFO("IRQ-driven TX enabled on %s line %d",
                     RF24_LINUX_GPIO_CHIP, cfg->irq_pin);
        }
    }

    log_radio("Radio OK", cfg);
    return 0;
}

int radio_reconfigure(const radio_config_t *old_cfg, const radio_config_t *cfg)
{
    if (!cfg) return -1;
    bool hw_change = !g_radio || !old_cfg ||
                     strcmp(old_cfg->spi_device, cfg->spi_device) != 0 ||
                     old_cfg->spi_speed_hz != cfg->spi_speed_hz ||
                     old_cfg->ce_pin       != cfg->ce_pin ||
                     old_cfg->irq_pin      != cfg->irq_pin;
    if (hw_change) {
        LOG_INFO("Radio: SPI/GPIO settings changed — re-initializing");
        radio_close();
        return radio_init(cfg);
    }
    /* RF registers can be rewritten between bursts (radio in standby) */
    apply_rf(cfg);
    log_radio("Radio reconfigured", cfg);
    return 0;
}

/* Load one payload into the TX FIFO (CE stays HIGH).
 *
 * The nRF24L01+ PLL runs open-loop in TX mode and the datasheet forbids
 * staying in TX mode for more than 4 ms. With the FIFO kept loaded and CE
 * HIGH the chip would chain a whole burst (158 ms at 250 kbps) in one TX
 * stretch, so after g_stream_max packets the FIFO is drained and CE pulsed
 * LOW: the next packet re-locks the PLL (130 us settling). */
static bool load_packet(const void *pkt, uint8_t len)
{
    if (g_stream_max > 0 && g_stream_n >= g_stream_max) {
        if (g_irq_fd >= 0) {
            if (!wait_tx_fifo(true))
                return false;
            g_radio->ce(LOW);
        } else if (!g_radio->txStandBy()) {   /* drains, then CE LOW */
            return false;
        }
        g_stream_n = 0;
    }
    g_stream_n++;

    if (g_irq_fd >= 0) {
        /* Sleep on IRQ until a FIFO slot is free, then load without
         * blocking (writeFast only spins while the FIFO is full). */
        if (!wait_tx_fifo(false))
            return false;
        g_radio->writeFast(pkt, len);
        return true;
    }
    if (!g_radio->writeFast(pkt, len)) {
        g_radio->flush_tx();
        return false;
    }
    return true;
}

int radio_send_burst(const void *pkts, int count, uint8_t len,
                     const void *trailer, int trailer_count)
{
    if (!g_radio || count < 0 || (count > 0 && !pkts)) return -1;
    if (!trailer) trailer_count = 0;
    if (count == 0 && trailer_count <= 0) return 0;
    if (len > 32) len = 32;

    const uint8_t *base = (const uint8_t *)pkts;
    g_stream_n = 0;   /* the previous burst ended with an empty FIFO */

    for (int r = 0; count > 0 && r <= g_repeats; r++)
        for (int i = 0; i < count; i++)
            if (!load_packet(base + (size_t)i * len, len))
                return -1;

    for (int i = 0; i < trailer_count; i++)
        if (!load_packet(trailer, len))
            return -1;

    /* Wait for the last packets to leave the FIFO */
    if (g_irq_fd >= 0)
        return wait_tx_fifo(true) ? 0 : -1;
    return g_radio->txStandBy() ? 0 : -1;
}

int radio_send(const void *data, uint8_t len)
{
    return radio_send_burst(data, 1, len, NULL, 0);
}

static int64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

int radio_scan(uint32_t duration_ms, uint16_t *hits)
{
    if (!g_radio) return -1;
    memset(hits, 0, RADIO_CHANNELS * sizeof(hits[0]));

    const uint8_t           channel = g_radio->getChannel();
    const rf24_datarate_e   rate    = g_radio->getDataRate();

    /* The RPD never fires at 250 kbps on the gateway modules (checked on
     * the bench: 0 hits next to a busy Wi-Fi access point, ~20 % at 1 and
     * 2 Mbps): scan at 1 Mbps */
    g_radio->setDataRate(RF24_1MBPS);
    const int64_t end     = mono_us() + (int64_t)duration_ms * 1000;
    int           sweeps  = 0;

    /* As the RF24 scanner example: listen ~130 us on each channel (PLL
     * settling + the 40 us RPD needs), then read the latched RPD bit */
    while (mono_us() < end && sweeps < 65535) {
        for (uint8_t ch = 0; ch < RADIO_CHANNELS; ch++) {
            g_radio->setChannel(ch);
            g_radio->startListening();
            int64_t t = mono_us() + 140;
            while (mono_us() < t) { }
            g_radio->stopListening();
            if (g_radio->testRPD())
                hits[ch]++;
        }
        sweeps++;
    }

    g_radio->flush_rx();
    g_radio->setDataRate(rate);
    g_radio->setChannel(channel);
    g_radio->openWritingPipe(PIPE_ADDR);
    g_radio->stopListening();
    bool tx_ok, tx_fail, rx_ready;
    g_radio->whatHappened(tx_ok, tx_fail, rx_ready);   /* clear status flags */
    irq_drain_events();
    return sweeps;
}

int radio_poll(const void *poll_pkt, uint8_t len, uint32_t window_us,
               void *reply, uint8_t reply_len, uint32_t *rtt_us)
{
    if (!g_radio) return -1;

    /* Send the poll alone: it must be the last packet before listening */
    g_stream_n = 0;
    if (!load_packet(poll_pkt, len)) return -1;
    if (g_irq_fd >= 0) {
        if (!wait_tx_fifo(true)) return -1;
    } else if (!g_radio->txStandBy()) {
        return -1;
    }
    const int64_t t0 = mono_us();

    g_radio->ce(LOW);
    g_radio->setPayloadSize(reply_len);
    g_radio->openReadingPipe(1, REPLY_ADDR);
    g_radio->startListening();

    int got = 0;
    while (mono_us() - t0 < (int64_t)window_us) {
        if (g_radio->available()) {
            g_radio->read(reply, reply_len);
            if (rtt_us) *rtt_us = (uint32_t)(mono_us() - t0);
            got = 1;
            break;
        }
    }

    g_radio->stopListening();             /* CE LOW, back to TX, pipe 0 restored */
    g_radio->closeReadingPipe(1);
    g_radio->flush_rx();
    g_radio->setPayloadSize(NODE_PACKET_SIZE);
    bool tx_ok, tx_fail, rx_ready;
    g_radio->whatHappened(tx_ok, tx_fail, rx_ready);
    if (g_irq_fd >= 0) irq_drain_events();
    return got;
}

int radio_send_on(uint8_t channel, radio_rate_t rate, const void *pkt, uint8_t len,
                  int copies)
{
    if (!g_radio) return -1;
    const uint8_t         cur_ch   = g_radio->getChannel();
    const rf24_datarate_e cur_rate = g_radio->getDataRate();
    const int             cur_max  = g_stream_max;

    g_radio->ce(LOW);                    /* standby: RF registers may change */
    g_radio->setChannel(channel);
    set_rate(rate);
    g_stream_max = stream_max(rate);
    int rc = radio_send_burst(NULL, 0, len, pkt, copies);

    g_radio->ce(LOW);
    g_radio->setChannel(cur_ch);
    g_radio->setDataRate(cur_rate);
    g_stream_max = cur_max;
    return rc;
}

int radio_set_rf(uint8_t channel, radio_rate_t rate, radio_pa_t pa)
{
    if (!g_radio) return -1;
    static const rf24_pa_dbm_e pa_map[] = {
        RF24_PA_MIN, RF24_PA_LOW, RF24_PA_HIGH, RF24_PA_MAX
    };
    g_radio->ce(LOW);                    /* standby: RF registers may change */
    g_radio->setChannel(channel);
    set_rate(rate);
    g_radio->setPALevel(pa_map[pa <= RADIO_PA_MAX ? pa : RADIO_PA_MAX]);
    g_stream_max = stream_max(rate);
    return 0;
}

void radio_close(void)
{
    if (g_irq_fd >= 0) {
        close(g_irq_fd);   /* releases the GPIO line */
        g_irq_fd = -1;
    }
    delete g_radio;
    g_radio = nullptr;
}

const char *radio_chip_model(void)
{
    if (!g_radio) return "unknown";
    return g_radio->isPVariant() ? "nRF24L01+" : "nRF24L01";
}

} /* extern "C" */
