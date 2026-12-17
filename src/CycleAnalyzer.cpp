#include "CycleAnalyzer.h"
#include "Settings.h"
#include <Wire.h>

volatile uint32_t CycleAnalyzer::isrEdges = 0;
volatile uint32_t CycleAnalyzer::isrPulses = 0;
volatile uint32_t CycleAnalyzer::isrLastPulseUs = 0;
volatile uint32_t CycleAnalyzer::isrLastIntervalUs = 0;
volatile uint32_t CycleAnalyzer::isrFirstIntervalUs = 0;

CycleAnalyzer::CycleAnalyzer(uint8_t signalPin, uint8_t adsChannel, unsigned long timeoutMs, Adafruit_ADS1115& adsRef)
  : signalPin(signalPin), channel(adsChannel), timeout(timeoutMs), ads(adsRef),
    attemptStartMs(0), sampleCount(0), lowSampleCount(0), prevSampleUs(0), maxSampleGapUs(0),
    maxPulseLatenessUs(0), latePulses(0), lastSeenIsrPulses(0), adcContinuousActive(false),
    adcContinuousStartUs(0), probeActive(false), probeDone(false), probeStartMs(0), probeDurationMs(0),
    probeSeenPulses(0), probeWindowIdx(-1), probe(), isrAttached(false), isrSaturated(false) {}

void CycleAnalyzer::startProbe(unsigned long durationMs) {
  if (isRunning || probeActive) {
    return;
  }
  probe = ProbeResult();
  probeSeenPulses = 0;
  probeWindowIdx = -1;
  probeDurationMs = durationMs;
  probeDone = false;
  adcFailures = 0;
  resetInterruptCounters();
  attachSignalInterrupt();
  startContinuousAdc();
  probeStartMs = millis();
  probeActive = true;
}

bool CycleAnalyzer::isProbeRunning() const {
  return probeActive;
}

bool CycleAnalyzer::consumeProbeDone() {
  const bool done = probeDone;
  probeDone = false;
  return done;
}

const CycleAnalyzer::ProbeResult& CycleAnalyzer::getProbeResult() const {
  return probe;
}

void CycleAnalyzer::endProbe(bool aborted) {
  if (!probeActive) {
    return;
  }
  probeActive = false;
  stopContinuousAdc();
  detachSignalInterrupt();
  noInterrupts();
  probe.rawEdges = isrEdges;
  interrupts();
  probe.durationMs = millis() - probeStartMs;
  probe.adcFailures = adcFailures;
  probe.aborted = aborted;
  probeDone = true;
}

/** Each pulse is timed by the interrupt; its peak is the highest ADC sample in the
 *  SIGNAL_PROBE_PEAK_WINDOW_US after that time, so pulses that are real fence discharges show a
 *  high peak and any edge without a discharge behind it shows a low one. */
void CycleAnalyzer::updateProbe() {
  const int pin = digitalRead(signalPin);
  probe.samples++;
  if (pin == LOW) {
    probe.lowSamples++;
  }
  if (isrAttached && isrEdges > SIGNAL_ISR_MAX_EDGES_PER_ATTEMPT) {
    detachSignalInterrupt();
  }

  noInterrupts();
  const uint32_t pulsesNow = isrPulses;
  const uint32_t lastPulseUs = isrLastPulseUs;
  interrupts();
  if (pulsesNow != probeSeenPulses) {
    probeSeenPulses = pulsesNow;
    if (probe.count < SIGNAL_PROBE_MAX_PULSES) {
      probeWindowIdx = probe.count;
      probe.pulseUs[probe.count] = lastPulseUs;
      probe.peakAdc[probe.count] = INT16_MIN;
      probe.peakSampled[probe.count] = false;
      probe.count++;
    } else {
      probeWindowIdx = -1;
    }
  }

  int16_t val;
  bool sampled = false;
  if ((micros() - adcContinuousStartUs) >= SIGNAL_ADC_SETTLE_US) {
    if (readContinuousCounts(val)) {
      sampled = true;
    } else {
      adcFailures++;
    }
  }
  if (sampled && probeWindowIdx >= 0) {
    if ((micros() - probe.pulseUs[probeWindowIdx]) <= SIGNAL_PROBE_PEAK_WINDOW_US) {
      if (val > probe.peakAdc[probeWindowIdx]) {
        probe.peakAdc[probeWindowIdx] = val;
      }
      probe.peakSampled[probeWindowIdx] = true;
    } else {
      probeWindowIdx = -1;
    }
  }

  if (millis() - probeStartMs >= probeDurationMs) {
    endProbe(false);
  }
}

/** Diagnostic only: counts falling edges no matter how short the pulse, which the polled
 *  measurement can miss when a pulse ends between two loop iterations. It never feeds the reading
 *  itself, so the measurement behaves exactly as before. Kept to a few instructions. */
void IRAM_ATTR CycleAnalyzer::onSignalFalling() {
  const uint32_t now = micros();
  isrEdges++;
  if (isrPulses == 0 || (now - isrLastPulseUs) >= SIGNAL_ISR_MIN_PULSE_SPACING_US) {
    if (isrPulses > 0) {
      isrLastIntervalUs = now - isrLastPulseUs;
      if (isrPulses == 1) {
        isrFirstIntervalUs = isrLastIntervalUs;
      }
    }
    isrLastPulseUs = now;
    isrPulses++;
  }
}

/** Live only while an attempt runs: outside measurements (uplinks, flash writes, web requests) the
 *  counters are not needed and an unguarded interrupt next to the fence would only add risk. */
void CycleAnalyzer::attachSignalInterrupt() {
  if (!isrAttached) {
    attachInterrupt(digitalPinToInterrupt(signalPin), onSignalFalling, FALLING);
    isrAttached = true;
  }
}

void CycleAnalyzer::detachSignalInterrupt() {
  if (isrAttached) {
    detachInterrupt(digitalPinToInterrupt(signalPin));
    isrAttached = false;
  }
}

void CycleAnalyzer::resetInterruptCounters() {
  noInterrupts();
  isrEdges = 0;
  isrPulses = 0;
  isrLastPulseUs = 0;
  isrLastIntervalUs = 0;
  isrFirstIntervalUs = 0;
  interrupts();
  isrSaturated = false;
}

void CycleAnalyzer::begin() {
  pinMode(signalPin, INPUT);
  prevSignalState = HIGH;
  reset();
  isRunning = false;
  result.readSecuence = 0;
}

void CycleAnalyzer::start() {
  endProbe(true);  // a real reading always takes priority over the diagnostic probe
  reset();
  resetInterruptCounters();
  attachSignalInterrupt();
  attemptStartMs = millis();
  sampleCount = 0;
  lowSampleCount = 0;
  prevSampleUs = 0;
  maxSampleGapUs = 0;
  maxPulseLatenessUs = 0;
  latePulses = 0;
  lastSeenIsrPulses = 0;
#if SIGNAL_ADC_CONTINUOUS
  startContinuousAdc();
#endif
  prevSignalState = digitalRead(signalPin);
  isRunning = true;
  changeStateToWaitingFirstFalling();
}

void CycleAnalyzer::cancel() {
  endProbe(true);
  detachSignalInterrupt();
  stopContinuousAdc();
  reset();
  isRunning = false;
}

/** The signal channel converts back to back, so no part of the input goes unmeasured between
 *  samples; the loop only reads the latest result. */
void CycleAnalyzer::startContinuousAdc() {
  ads.startADCReading(MUX_BY_CHANNEL[channel], /*continuous=*/true);
  adcContinuousActive = true;
  adcContinuousStartUs = micros();
}

/** Leaves the ADS1115 exactly as the single-shot readers expect it (battery, panel and own battery
 *  are read right after a reading and go into the payload): one bounded single-shot conversion
 *  puts the chip back in single-shot, powered-down mode. */
void CycleAnalyzer::stopContinuousAdc() {
  if (!adcContinuousActive) {
    return;
  }
  adcContinuousActive = false;
  ads.startADCReading(MUX_BY_CHANNEL[channel], /*continuous=*/false);
  const unsigned long start = millis();
  while (!ads.conversionComplete()) {
    if (millis() - start > ADC_READ_TIMEOUT_MS) {
      break;
    }
  }
}

/** Checked read of the conversion register: unlike getLastConversionResults(), a failed I2C
 *  transaction is reported instead of returning stale bytes. */
bool CycleAnalyzer::readContinuousCounts(int16_t& out) {
  Wire.beginTransmission(ADS1X15_ADDRESS);
  Wire.write(ADS1X15_REG_POINTER_CONVERT);
  if (Wire.endTransmission() != 0) {
    return false;
  }
  if (Wire.requestFrom((uint8_t)ADS1X15_ADDRESS, (uint8_t)2) != 2) {
    return false;
  }
  const uint8_t hi = Wire.read();
  const uint8_t lo = Wire.read();
  out = static_cast<int16_t>((static_cast<uint16_t>(hi) << 8) | lo);
  return true;
}

void CycleAnalyzer::update() {
  if (probeActive) {
    updateProbe();
    return;
  }
  if (!isRunning || result.ready) return;

  unsigned long now = millis();
  int currentSignal = digitalRead(signalPin);
  const uint32_t nowUs = micros();
  if (sampleCount > 0 && (nowUs - prevSampleUs) > maxSampleGapUs) {
    maxSampleGapUs = nowUs - prevSampleUs;
  }
  prevSampleUs = nowUs;
  // How late the loop noticed the latest pulse the interrupt timed: past one conversion, the ADC
  // result that covered the pulse may already be overwritten.
  noInterrupts();
  const uint32_t pulsesNow = isrPulses;
  const uint32_t lastPulseUs = isrLastPulseUs;
  interrupts();
  if (pulsesNow != lastSeenIsrPulses) {
    const uint32_t latenessUs = nowUs - lastPulseUs;
    if (latenessUs > maxPulseLatenessUs) {
      maxPulseLatenessUs = latenessUs;
    }
    if (latenessUs > SIGNAL_LATE_PULSE_US && latePulses < UINT16_MAX) {
      latePulses++;
    }
    lastSeenIsrPulses = pulsesNow;
  }
  readAdcValue();
  sampleCount++;
  if (currentSignal == LOW) {
    lowSampleCount++;
  }
  if (isrAttached && isrEdges > SIGNAL_ISR_MAX_EDGES_PER_ATTEMPT) {
    detachSignalInterrupt();
    isrSaturated = true;
  }

  bool fallingEdge = detectEdge(prevSignalState, currentSignal, HIGH, LOW, now, fallingDebounceStart);
  bool risingEdge  = detectEdge(prevSignalState, currentSignal, LOW, HIGH, now, risingDebounceStart);
  prevSignalState = currentSignal;

  switch (state) {
    case WAITING_FIRST_FALLING:
      if (fallingEdge) {
        t0 = now;
        changeStateToWaitingRising();
      } else if ((now - waitingStart) > timeout) {
        finalize(0, true);
      }
      break;

    case WAITING_RISING:
      if (risingEdge) {
        changeStateToWaitingSecondFalling();
      } else if ((now - t0) > timeout) {
        finalize(0, true);
      }
      break;

    case WAITING_SECOND_FALLING: 
      if (fallingEdge) {
        finalize(now - t0, false);
      } else if ((now - t0) > timeout) {
        finalize(0, true);
      }
      break;
  }
}

/** Bounded replacement for readADC_SingleEnded, whose wait loop has no timeout and spins forever
 *  if the I2C bus locks up. Polled without yield() on purpose: this runs inside the edge-detection
 *  loop, and handing control to the SDK here would stretch the sampling period unpredictably. */
bool CycleAnalyzer::readAdcCounts(int16_t& out) {
  ads.startADCReading(MUX_BY_CHANNEL[channel], /*continuous=*/false);
  const unsigned long start = millis();
  while (!ads.conversionComplete()) {
    if (millis() - start > ADC_READ_TIMEOUT_MS) {
      return false;
    }
  }
  out = ads.getLastConversionResults();
  return true;
}

void CycleAnalyzer::readAdcValue() {
  int16_t val;
  bool ok;
  if (adcContinuousActive) {
    if ((micros() - adcContinuousStartUs) < SIGNAL_ADC_SETTLE_US) {
      return;  // the register may still hold another channel's value: not a failure, just skipped
    }
    ok = readContinuousCounts(val);
  } else {
    ok = readAdcCounts(val);
  }
  if (!ok) {
    // Drop the sample instead of feeding min/max: a failed I2C read leaves the driver's buffer
    // untouched, so the value returned would be stale bytes rather than a measurement.
    adcFailures++;
    return;
  }
  if (val < minVal) minVal = val;
  if (val > maxVal) maxVal = val;
}

bool CycleAnalyzer::isReady() const {
  return result.ready;
}

bool CycleAnalyzer::isAnalyzerRunning() {
  return isRunning;
}

CycleAnalyzer::Result CycleAnalyzer::getResult() {
  result.ready = false;
  return result;
}

void CycleAnalyzer::reset() {
  minVal = 32767;
  maxVal = -32768;
  adcFailures = 0;
  result.ready = false;
  result.timeout = false;
}

void CycleAnalyzer::finalize(unsigned long period, bool isTimeout) {
  result.periodMs = period;
  result.minAdc = minVal;
  result.maxAdc = maxVal;
  result.vMin = ads.computeVolts(minVal);
  result.vMax = ads.computeVolts(maxVal);
  result.timeout = isTimeout;
  result.timeoutStage = isTimeout ? static_cast<uint8_t>(state) + 1 : 0;
  result.adcFailures = adcFailures;
  result.adcContinuous = adcContinuousActive;
  stopContinuousAdc();
  detachSignalInterrupt();
  noInterrupts();
  result.isrEdges = isrEdges;
  result.isrPulses = isrPulses;
  const uint32_t intervalUs = isrLastIntervalUs;
  result.isrFirstIntervalUs = isrFirstIntervalUs;
  interrupts();
  result.maxSampleGapUs = maxSampleGapUs;
  result.maxPulseLatenessUs = maxPulseLatenessUs;
  result.latePulses = latePulses;
  result.isrIntervalMs = intervalUs / 1000;
  result.isrSaturated = isrSaturated;
  result.samples = sampleCount;
  result.lowSamples = lowSampleCount;
  result.durationMs = millis() - attemptStartMs;
  result.ready = true;
  result.readSecuence = 0;
  isRunning = false;
  // Reported here rather than inside update(): printing in the sampling loop would stretch the
  // period and cost the very edges this class exists to catch.
  if (adcFailures > 0) {
    SerialDebug.print("ADC samples dropped this attempt: ");
    SerialDebug.println(adcFailures);
  }
}

void CycleAnalyzer::changeStateToWaitingFirstFalling() {
  state = WAITING_FIRST_FALLING;
  waitingStart = millis();
}

void CycleAnalyzer::changeStateToWaitingRising() {
  state = WAITING_RISING;
  waitingStart = millis();
}

void CycleAnalyzer::changeStateToWaitingSecondFalling() {
  state = WAITING_SECOND_FALLING;
}

bool CycleAnalyzer::detectEdge(int prev, int curr, int from, int to,
                               unsigned long now, unsigned long& lastTriggerTime) {
  if (prev == from && curr == to) {
    if ((now - lastTriggerTime) >= debounceDelayMs) {
      lastTriggerTime = now;
      return true;
    }
  }
  return false;
}
