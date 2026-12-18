#ifndef SETTINGS_H
#define SETTINGS_H

#define LORAWAN_RESPONSE_BUFFER 128
#define LORAWAN_POST_TX_RX_MS 2500
#define LORAWAN_UPLINK_TIMEOUT_MS 5000
/** Longest wait for the rest of an error line once "AT_"/"ERROR" showed up (a full line takes ~2 ms). */
#define LORAWAN_ERROR_LINE_MS 100
#define LORAWAN_HANDSHAKE_TRIES 2
#define LORAWAN_HANDSHAKE_MS 300
#define LORAWAN_RX_QUEUE_DEPTH 2
/** Commands in a row that get no byte back before the module is treated as hung. One silent
 *  command can be a glitch; three in a row (about 45 s of heartbeats) means it stopped answering. */
#define LORAWAN_NO_RESPONSE_THRESHOLD 3
/** First wait between recovery resets; doubles after each reset that does not bring the module
 *  back, up to the maximum, so a module that stays dead does not stall the loop every minute. */
#define LORAWAN_RECOVERY_BASE_INTERVAL_MS 60000UL
#define LORAWAN_RECOVERY_MAX_INTERVAL_MS 900000UL
/** Time the module needs after a hardware reset before it accepts AT commands. */
#define LORAWAN_RESET_BOOT_MS 1500
#define LORAWAN_PING_TRIES 3
#define LORAWAN_MAX_RX_LINE_LEN 160
#define LORAWAN_DOWNLOAD_LINK_COMMANDS_FPORT 1
/** Telemetry up to 1.4.4: 13 bytes, more than US915 DR0 carries (11). Still decoded server side. */
#define LORAWAN_TELEMETRY_FPORT 12
/** Telemetry from 1.4.5: 11 bytes, fits DR0. The server picks the layout from this port. */
#define LORAWAN_TELEMETRY_COMPACT_FPORT 13
#define LORAWAN_UPLOAD_LINK_ACK_FPORT 222
#define LORAWAN_MAX_CMDS 5
#define LORAWAN_MAX_DATA_LEN 2
#define LORAWAN_RX_COMMANDS_VERSION 0x01
#define LORAWAN_TX_ACK_VERSION 0x01
#define LORAWAN_ATOMIC_EXECUTION_FLAG 0x01
#define LORAWAN_COMMANDS_CHECK_ELECTRIFIER_ON_STATE 0x00
#define LORAWAN_COMMANDS_TURN_ON_ELECTRIFIER 0x01
#define LORAWAN_COMMANDS_TURN_OFF_ELECTRIFIER 0x02
#define LORAWAN_COMMANDS_READ_ELECTRIFIER 0x03
#define LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_A_IN_SECONDS 15 // 15
#define LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_C_IN_SECONDS 1800  // 30 minutos

#define LORAWAN_DEFAULT_BAND 5
#define LORAWAN_DEFAULT_SUB_BAND 2
#define LORAWAN_DEFAULT_DATA_RATE 3
#define LORAWAN_DEFAULT_RX2_DR 8
#define LORAWAN_DEFAULT_RX2_FREQ_HZ 923300000UL
#define LORAWAN_DEFAULT_ADR true
#define LORAWAN_DEFAULT_CONFIRM_MODE false
#define LORAWAN_DEFAULT_USE_OTAA false
#define LORAWAN_DEFAULT_CLASS_MODE "A"

#define RTC_ADDR 65  // safe address range is 64–127

#define READING_TRIES 3
/** Cooldown after an accepted manual/remote read request. Must exceed the worst-case read cycle
 *  (READING_TRIES attempts of up to 2 x SIGNAL_TIMEOUT each) so a client that keeps re-issuing the
 *  command cannot abort the cycle before it settles, which would leave the device never
 *  transmitting. */
#define MANUAL_READ_MIN_INTERVAL_MS 60000UL
/** Spacing between retries of the same transport. A LoRaWAN uplink blocks for seconds and the
 *  band has duty cycle limits, so retries are few and well separated rather than tight. */
#define SEND_RETRY_INTERVAL_MS 60000UL
/** Absolute cap on how long a reading may wait for its transports. Past this the pending channels
 *  are abandoned so the cycle closes and the next reading starts from a clean state. */
#define SEND_GIVE_UP_MS 300000UL
#define MAX_TIME_TO_START_SETUP_IN_SECONDS 120 
#define UPDATE_TIME_IN_HOURS 1
#define INTERNAL_WAKEUP_TO_CHECK_UPDATE_TIME_IN_MINUTES 30

#define SERIAL_BAUD_RATE 115200
#define PIN_SIGNAL 14
#define PIN_DRST 12
#define PIN_WKP 16
#define PIN_SETTINGS_MODE 13
#define PIN_RAK_RESET 15
#define PIN_TURN_ON_OFF_ELECTRIFIER 0
/** Bound on how long to wait for one ADS1115 conversion. A conversion takes ~2.1ms at 475SPS, so
 *  this is never reached in normal operation: it exists because the driver's own wait loop has no
 *  timeout and spins forever if the I2C bus locks up, which the electrifier's EMI can cause.
 *  Deliberately polled without yield() so the sampling period stays tight and predictable. */
#define ADC_READ_TIMEOUT_MS 50UL
/** Retries for one-off voltage readings, which run outside the edge-detection loop and can afford
 *  another attempt rather than reporting a bogus zero. */
#define ADC_READ_ATTEMPTS 3
/** Faster bus means each transaction spends less time exposed to the electrifier's noise, but also
 *  less margin against it. Watch the dropped-sample count reported per attempt: if it climbs, this
 *  is the first value to walk back (200000 keeps half the gain with more margin). */
#define I2C_CLOCK_HZ 400000UL
#define SIGNAL_FACTOR 2801
#define SIGNAL_TIMEOUT 6000
/** Falling edges closer than this are counted as the same fence pulse (ringing, bounce). Real
 *  energizers pulse about once a second, so 50 ms cannot merge two genuine pulses. */
#define SIGNAL_ISR_MIN_PULSE_SPACING_US 50000UL
/** Raw edges per attempt above which the diagnostic interrupt is switched off for the rest of the
 *  attempt, so electrical noise cannot flood the CPU with interrupts. */
#define SIGNAL_ISR_MAX_EDGES_PER_ATTEMPT 20000UL
/** 1: the signal channel runs the ADS1115 in continuous mode during a reading, so the ADC
 *  integrates the input without the blind time between single-shot conversions and each sample is
 *  a single 2-byte I2C read. 0: previous single-shot sampling, kept to revert with a rebuild. */
#define SIGNAL_ADC_CONTINUOUS 1
/** Samples are ignored this long after switching to continuous mode, so the conversion register
 *  cannot still hold a battery or panel reading (about two conversions at 860 SPS). */
#define SIGNAL_ADC_SETTLE_US 2500UL
/** Diagnostics: a pulse first noticed by the loop later than this after the interrupt saw it may
 *  have had its ADC result overwritten (one conversion at 860 SPS is about 1.16 ms). */
#define SIGNAL_LATE_PULSE_US 1200UL
/** Diagnostics pulse train probe: how long it listens, how many pulses it keeps, and how long after
 *  each pulse its own ADC peak is collected. */
#define SIGNAL_PROBE_DURATION_MS 12000UL
#define SIGNAL_PROBE_MAX_PULSES 12
#define SIGNAL_PROBE_PEAK_WINDOW_US 40000UL
/** Diagnostics: battery voltage below which the export shows a low-battery warning. */
#define DIAGNOSTICS_LOW_BATTERY_V 11.5f
/** First automatic reading after boot: late enough for the boot heartbeat and ACK to go out. */
#define BOOT_READ_DELAY_MS 30000UL
#define CHANNEL_SIGNAL 3
#define CHANNEL_BATTERY 1
#define CHANNEL_PANEL 2
#define CHANNEL_OWN_BATTERY 0
#define OWN_BATTERY_FACTOR 11.11 //(1)/(10/110)
#define BATTERY_FACTOR 11.11 //(1)/(10/110)
#define SOLAR_FACTOR 11.11 //(1)/(10/110)
#define UPDATE_TIME 60000



#include <Arduino.h>

struct RTCData {
  uint8_t wakeup_cycle;  // 0 or 1
};

struct LastResult {
    unsigned long signalPeriod;
    bool timeout;
    bool ready;
    unsigned long lastChecked;
    uint8_t batteryPercent;
    uint8_t readSecuence;
    float batteryVoltage;
    float solarVoltage;
    float signalVoltage;
    float battery;
  };


typedef struct {
  uint8_t cmd;
  uint8_t len;
  uint8_t data[LORAWAN_MAX_DATA_LEN];

  bool valid;
  bool executed;
  bool success;
} LoRaWanRxCommand;

typedef struct {
  uint8_t version;
  bool atomicExecution;
} LoRaWanRxFlags;

typedef struct {
  LoRaWanRxFlags   flags;
  LoRaWanRxCommand cmds[LORAWAN_MAX_CMDS];
  uint8_t   cmdCount;
} LoRaWanDownlinkContext;


#endif