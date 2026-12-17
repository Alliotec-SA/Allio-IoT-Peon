#ifndef CYCLE_ANALYZER_H
#define CYCLE_ANALYZER_H

#include <Arduino.h>
#include <Adafruit_ADS1X15.h>
#include "Settings.h"

class CycleAnalyzer {
public:
  struct Result {
    uint8_t readSecuence;
    unsigned long periodMs;
    int16_t minAdc;
    int16_t maxAdc;
    float vMin;
    float vMax;
    bool timeout;
    bool ready;
    /** Diagnostics only: 0 on success, else 1 = no first falling edge, 2 = no rising edge,
     *  3 = no second falling edge. */
    uint8_t timeoutStage;
    /** Diagnostics only: ADC samples dropped during this attempt. */
    uint16_t adcFailures;
    /** Diagnostics only, from the interrupt counter that runs alongside the polled measurement:
     *  raw falling edges, edges at least SIGNAL_ISR_MIN_PULSE_SPACING_US apart (one per fence
     *  pulse), and the interval between the last two such pulses (0 if fewer than two). */
    uint32_t isrEdges;
    uint32_t isrPulses;
    uint32_t isrIntervalMs;
    /** True if the interrupt was turned off mid-attempt because noise flooded it. */
    bool isrSaturated;
    /** Diagnostics only: how often the polled loop actually looked at the pin. */
    uint32_t samples;
    uint32_t lowSamples;
    uint32_t durationMs;
    /** Diagnostics only, accuracy: the longest pause between two loop samples, the worst delay
     *  between a pulse (interrupt time) and the loop's next sample, how many pulses were noticed
     *  later than SIGNAL_LATE_PULSE_US, and the interrupt-timed interval between the first two
     *  pulses in microseconds (0 if fewer than two), to compare with the polled period. */
    uint32_t maxSampleGapUs;
    uint32_t maxPulseLatenessUs;
    uint16_t latePulses;
    uint32_t isrFirstIntervalUs;
    /** True when the ADC ran in continuous mode for this attempt. */
    bool adcContinuous;
  };

  CycleAnalyzer(uint8_t signalPin, uint8_t adsChannel, unsigned long timeoutMs, Adafruit_ADS1115& adsRef);

  void begin();
  void start();
  void update();
  void cancel();
  bool isReady() const;
  bool isAnalyzerRunning();

  /** Diagnostics-only pulse train probe: listens for durationMs and records every pulse with its
   *  interrupt time and its own ADC peak. It is not a reading: isAnalyzerRunning() stays false,
   *  nothing is sent, and start() aborts it at once so business logic always wins. */
  struct ProbeResult {
    uint8_t count;
    uint32_t pulseUs[SIGNAL_PROBE_MAX_PULSES];
    int16_t peakAdc[SIGNAL_PROBE_MAX_PULSES];
    bool peakSampled[SIGNAL_PROBE_MAX_PULSES];
    uint32_t rawEdges;
    uint32_t samples;
    uint32_t lowSamples;
    uint32_t durationMs;
    uint16_t adcFailures;
    bool aborted;
  };
  void startProbe(unsigned long durationMs);
  bool isProbeRunning() const;
  /** True once, when a probe has finished or been aborted; the result is then in getProbeResult(). */
  bool consumeProbeDone();
  const ProbeResult& getProbeResult() const;
  Result getResult();

private:
  enum State {
    WAITING_FIRST_FALLING,
    WAITING_RISING,
    WAITING_SECOND_FALLING
  };

  uint8_t signalPin;
  uint8_t channel;
  unsigned long timeout;
  Adafruit_ADS1115& ads;

  bool isRunning;
  unsigned long t0;
  unsigned long waitingStart;
  int16_t minVal;
  int16_t maxVal;
  int prevSignalState;

  Result result;
  State state;
  uint16_t adcFailures;

  static constexpr unsigned long debounceDelayMs = 3;
  unsigned long fallingDebounceStart;
  unsigned long risingDebounceStart;

  // Polling statistics for the current attempt.
  unsigned long attemptStartMs;
  uint32_t sampleCount;
  uint32_t lowSampleCount;
  uint32_t prevSampleUs;
  uint32_t maxSampleGapUs;
  uint32_t maxPulseLatenessUs;
  uint16_t latePulses;
  uint32_t lastSeenIsrPulses;

  // Pulse train probe state.
  bool probeActive;
  bool probeDone;
  unsigned long probeStartMs;
  unsigned long probeDurationMs;
  uint32_t probeSeenPulses;
  int8_t probeWindowIdx;
  ProbeResult probe;
  void updateProbe();
  void endProbe(bool aborted);

  // Continuous ADC mode state.
  bool adcContinuousActive;
  uint32_t adcContinuousStartUs;
  void startContinuousAdc();
  void stopContinuousAdc();
  bool readContinuousCounts(int16_t& out);

  // Interrupt-side counters. Static because an ISR cannot be bound to an instance; there is only
  // one analyzer on the board.
  static volatile uint32_t isrEdges;
  static volatile uint32_t isrPulses;
  static volatile uint32_t isrLastPulseUs;
  static volatile uint32_t isrLastIntervalUs;
  static volatile uint32_t isrFirstIntervalUs;
  bool isrAttached;
  bool isrSaturated;
  static void IRAM_ATTR onSignalFalling();
  void attachSignalInterrupt();
  void detachSignalInterrupt();
  void resetInterruptCounters();

  void reset();
  void finalize(unsigned long period, bool isTimeout);
  void readAdcValue();
  bool readAdcCounts(int16_t& out);
  void changeStateToWaitingFirstFalling();
  void changeStateToWaitingRising();
  void changeStateToWaitingSecondFalling();
  bool detectEdge(int prev, int curr, int from, int to, unsigned long now, unsigned long& lastTriggerTime);
};

#endif
