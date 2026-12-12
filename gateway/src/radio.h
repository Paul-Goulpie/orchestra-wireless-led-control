#ifndef RADIO_H
#define RADIO_H

#include <stdint.h>

/* nRF24 output power before the external PA of PA+LNA modules
 * (nRF24L01+: -18 / -12 / -6 / 0 dBm) */
typedef enum {
    RADIO_PA_MIN = 0,
    RADIO_PA_LOW,
    RADIO_PA_HIGH,
    RADIO_PA_MAX
} radio_pa_t;

/* Highest legal RF channel: 2400 + 83 = 2483 MHz, the top of the 2.4 GHz ISM
 * band (2400-2483.5 MHz, EU and US). At 2 Mbps the signal is 2 MHz wide, so
 * the top channel is RADIO_CHANNEL_MAX - 1. */
#define RADIO_CHANNEL_MAX 83

/* Data rates supported by NRF24L01+ */
typedef enum {
    RADIO_RATE_250KBPS = 0,
    RADIO_RATE_1MBPS,
    RADIO_RATE_2MBPS
} radio_rate_t;

typedef struct {
    char         spi_device[64]; /* e.g. "/dev/spidev0.0" */
    uint32_t     spi_speed_hz;   /* SPI clock speed, e.g. 10000000 */
    uint8_t      ce_pin;         /* CE line offset on the GPIO chip (BCM number on RPi) */
    int          irq_pin;        /* IRQ line offset on the GPIO chip (-1 = disabled, blocking TX) */
    uint8_t      channel;        /* RF channel 0-RADIO_CHANNEL_MAX */
    radio_rate_t data_rate;
    radio_pa_t   pa_level;
    int          repeat_count;   /* extra TX repetitions (0 = send once total) */
    int          sync_count;     /* SYNC copies after each burst (0 = no display sync) */
    uint32_t     poll_interval_ms; /* uplink: one node polled at most this often (0 = off) */
    uint32_t     poll_window_us;   /* uplink: how long to listen for the reply */
    uint32_t     poll_idle_ms;     /* uplink: poll only once no DMX change went out for this
                                    * long (free radio: no added latency); 0 = any time */
    uint8_t      poll_only;        /* uplink: poll only this address (0 = every node; bench tests) */
    uint8_t      home_channel;     /* where lost nodes look for the beacon (firmware build) */
    radio_rate_t home_data_rate;
    uint32_t     beacon_interval_ms; /* channel beacon period (0 = off: channel changes
                                      * are not announced and nodes do not follow) */
} radio_config_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the radio. Returns 0 on success, -1 on failure. */
int radio_init(const radio_config_t *cfg);

/*
 * Transmit `count` packets of `len` bytes stored contiguously at `pkts`,
 * streamed through the radio TX FIFO. The whole sequence is sent
 * (1 + repeat_count) times (repetitions interleaved, not back-to-back),
 * then `trailer` (may be NULL) is sent `trailer_count` times.
 * `count` may be 0 to send the trailer alone.
 * Returns 0 once every packet has left the radio, -1 on failure.
 */
int radio_send_burst(const void *pkts, int count, uint8_t len,
                     const void *trailer, int trailer_count);

/* Transmit a single packet (see radio_send_burst). */
int radio_send(const void *data, uint8_t len);

/*
 * Apply a new radio configuration between bursts. RF settings (channel,
 * data rate, PA, repeats) are rewritten in place; a change of SPI device,
 * SPI speed, CE or IRQ line re-initializes the radio.
 * Returns 0 on success, -1 on failure (radio unusable: re-apply old_cfg).
 */
int radio_reconfigure(const radio_config_t *old_cfg, const radio_config_t *cfg);

#define RADIO_CHANNELS 126

/*
 * Spectrum scan: sweep the 126 channels in receive mode for `duration_ms`
 * and count, per channel, the sweeps where a carrier above -64 dBm was
 * present (nRF24L01+ Received Power Detector). Nothing is transmitted
 * meanwhile; the scan runs at 1 Mbps (no RPD at 250 kbps), the data rate is
 * restored afterwards. Must be called between bursts. The radio is back in TX mode
 * on its channel afterwards.
 * Returns the number of sweeps, or -1 if the radio is not initialized.
 */
int radio_scan(uint32_t duration_ms, uint16_t *hits /* RADIO_CHANNELS */);

/*
 * Uplink poll: transmit `poll_pkt` (a SYNC carrying a poll request), then
 * listen on the reply address for up to `window_us` for a `reply_len`-byte
 * reply. Returns 1 with the reply and its round trip (end of the poll TX
 * -> reply read, microseconds), 0 on timeout, -1 on radio error. The radio
 * is back in TX mode afterwards.
 */
int radio_poll(const void *poll_pkt, uint8_t len, uint32_t window_us,
               void *reply, uint8_t reply_len, uint32_t *rtt_us);

/*
 * Send `pkt` `copies` times on another channel / data rate (the home
 * channel beacon), then come back to the current ones. Between bursts.
 */
int radio_send_on(uint8_t channel, radio_rate_t rate, const void *pkt, uint8_t len,
                  int copies);

/*
 * Retune channel / data rate / PA level in place (radio survey), without
 * logging. Between bursts. radio_reconfigure() or another call restores.
 */
int radio_set_rf(uint8_t channel, radio_rate_t rate, radio_pa_t pa);

/* Release radio resources. */
void radio_close(void);

/* Return a human-readable chip model string. */
const char *radio_chip_model(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIO_H */
