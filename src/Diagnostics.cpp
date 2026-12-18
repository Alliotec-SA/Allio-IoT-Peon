#include "Diagnostics.h"
#include "ServiceAccess.h"
#include "Settings.h"
#include <time.h>
#ifdef ESP32
#include <WiFi.h>
#else
#include <ESP8266WiFi.h>
#endif

#define DIAGNOSTICS_HEARTBEAT_FPORT 223
/** Anything earlier means NTP has not synced yet and time() is just seconds since boot. */
#define DIAGNOSTICS_MIN_VALID_EPOCH 1600000000UL
/** RTC user memory block for the boot trail; RTC_ADDR (65) belongs to the wakeup cycle flag. */
#define DIAGNOSTICS_RTC_BLOCK 96
#define DIAGNOSTICS_RTC_MAGIC 0xD1A6B007UL
/** RTC user memory block for the last firmware upload, right after the 16-byte boot trail. The core's
 *  eboot command, which installs an uploaded image, lives at block 128. */
#define DIAGNOSTICS_UPLOAD_RTC_BLOCK 100
#define DIAGNOSTICS_UPLOAD_RTC_MAGIC 0xF1A60A7EUL
/** An operation this long is logged as a STALL event, not just counted. */
#define DIAGNOSTICS_STALL_EVENT_MS 10000UL
#define DIAGNOSTICS_SLOW_LOOP_MS 1000UL
#define DIAGNOSTICS_HEAP_SAMPLE_MS 1000UL

extern "C" {
#include "user_interface.h"
}

/** Survives watchdog/exception resets and deep sleep, not power loss (hence the magic word). */
struct BootTrail {
  uint32_t magic;
  uint32_t op;
  uint32_t opUptimeS;
  uint32_t bootCount;
};

struct UploadRecord {
  uint32_t magic;
  uint8_t event;
  uint8_t error;
  uint16_t bootCount;
  uint32_t received;
  uint32_t expected;
};

// Mirrors FirmwareUploadEvent in the framework's UploadFirmwareService.h.
enum : uint8_t { UPLOAD_STARTED, UPLOAD_PROGRESS, UPLOAD_SUCCEEDED, UPLOAD_FAILED, UPLOAD_ABORTED, UPLOAD_STALLED };

static const char* uploadResultName(uint8_t event) {
  switch (event) {
    case UPLOAD_STARTED:
    case UPLOAD_PROGRESS: return "interrupted";  // no outcome recorded: the board restarted mid-upload
    case UPLOAD_SUCCEEDED: return "ok";
    case UPLOAD_FAILED: return "failed";
    case UPLOAD_ABORTED: return "client_disconnected";
    case UPLOAD_STALLED: return "stalled";
  }
  return "unknown";
}

/** Updater UPDATE_ERROR_* codes of the ESP8266 core. */
static const char* updateErrorName(uint8_t error) {
  switch (error) {
    case 0: return "";
    case 1: return "flash write failed";
    case 2: return "flash erase failed";
    case 3: return "flash read failed";
    case 4: return "not enough space";
    case 5: return "size mismatch";
    case 6: return "stream read timeout";
    case 7: return "MD5 check failed";
    case 8: return "flash config mismatch";
    case 9: return "new flash config mismatch";
    case 10: return "not a firmware image (magic byte)";
    case 11: return "bootstrap";
    case 12: return "signature check failed";
    case 13: return "no data";
    case 14: return "out of memory";
  }
  return "unknown error";
}

Diagnostics diagnostics;

/** Copies at most dstLen-1 chars and flattens CR/LF so a raw AT response fits on one line. */
static void copyFlat(char* dst, size_t dstLen, const char* src) {
  size_t j = 0;
  if (src) {
    for (size_t i = 0; src[i] != '\0' && j < dstLen - 1; i++) {
      char c = src[i];
      if (c == '\r') {
        continue;
      }
      if (c == '\n') {
        if (j > 0 && dst[j - 1] != ' ') {
          dst[j++] = ' ';
        }
        continue;
      }
      dst[j++] = c;
    }
  }
  while (j > 0 && dst[j - 1] == ' ') {
    j--;
  }
  dst[j] = '\0';
}

void Diagnostics::begin(AsyncWebServer* server, SecurityManager* securityManager) {
  server->on(DIAGNOSTICS_SERVICE_PATH,
             HTTP_GET,
             securityManager->wrapRequest(std::bind(&Diagnostics::handleRequest, this, std::placeholders::_1),
                                          AuthenticationPredicates::IS_AUTHENTICATED));
  // Only raises a flag: the loop starts the probe when no reading is running, so the web server
  // never touches the analyzer itself.
  server->on(DIAGNOSTICS_SERVICE_PATH "/pulse-probe",
             HTTP_POST,
             securityManager->wrapRequest(
                 [this](AsyncWebServerRequest* request) {
                   if (!serviceAccess.isAuthorized(request)) {
                     request->send(403, "application/json", "{\"service_locked\":true}");
                     return;
                   }
                   _probeRequested = true;
                   request->send(202, "application/json", "{\"requested\":true}");
                 },
                 AuthenticationPredicates::IS_AUTHENTICATED));
}

bool Diagnostics::consumePulseProbeRequest() {
  const bool requested = _probeRequested;
  _probeRequested = false;
  return requested;
}

void Diagnostics::setPulseProbeRunning(bool running) {
  if (running) {
    _probeStartedAtS = uptimeSeconds();
  }
  _probeRunning = running;
}

void Diagnostics::recordPulseProbe(const CycleAnalyzer::ProbeResult& probe) {
  _probe = probe;
  _hasProbe = true;
  _probeRunning = false;
  _probeDoneAtS = uptimeSeconds();
  char detail[DIAGNOSTICS_DETAIL_LEN];
  snprintf(detail, sizeof(detail), "%u pulses %lu edges %lums%s", probe.count, (unsigned long)probe.rawEdges,
           (unsigned long)probe.durationMs, probe.aborted ? " ABORTED" : "");
  addEvent(EV_PULSE_PROBE, detail);
}

void Diagnostics::setCycleReporter(CycleReporter reporter) {
  _cycleReporter = reporter;
}

void Diagnostics::setBusyCheck(bool (*isBusy)()) {
  _isBusy = isBusy;
}

uint32_t Diagnostics::uptimeSeconds() {
  return millis() / 1000;
}

uint32_t Diagnostics::epochNow() {
  time_t now = time(nullptr);
  return (uint32_t)now >= DIAGNOSTICS_MIN_VALID_EPOCH ? (uint32_t)now : 0;
}

void Diagnostics::addEvent(EventType type, const char* detail) {
  if (_eventCount == DIAGNOSTICS_MAX_EVENTS) {
    _eventsDropped++;
  } else {
    _eventCount++;
  }
  Event& ev = _events[_eventHead];
  ev.uptimeS = uptimeSeconds();
  ev.epoch = epochNow();
  ev.type = type;
  copyFlat(ev.detail, sizeof(ev.detail), detail);
  _eventHead = (_eventHead + 1) % DIAGNOSTICS_MAX_EVENTS;
}

void Diagnostics::recordBoot(const char* resetReason) {
  copyFlat(_resetReason, sizeof(_resetReason), resetReason);
  addEvent(EV_BOOT, resetReason);
  // Only a crash or a watchdog says something about the operation that was running.
  if (_prevTrailValid && _prevOp != OP_NONE &&
      (_resetCode == REASON_WDT_RST || _resetCode == REASON_EXCEPTION_RST || _resetCode == REASON_SOFT_WDT_RST)) {
    char detail[DIAGNOSTICS_DETAIL_LEN];
    snprintf(detail, sizeof(detail), "previous boot died in %s at %lus", opName(_prevOp),
             (unsigned long)_prevOpUptimeS);
    addEvent(EV_STALL, detail);
  }
}

void Diagnostics::captureBootTrail() {
  BootTrail trail = {};
  system_rtc_mem_read(DIAGNOSTICS_RTC_BLOCK, &trail, sizeof(trail));
  _prevTrailValid = trail.magic == DIAGNOSTICS_RTC_MAGIC && trail.op < OP_COUNT;
  if (_prevTrailValid) {
    _prevOp = static_cast<uint8_t>(trail.op);
    _prevOpUptimeS = trail.opUptimeS;
    _bootCount = trail.bootCount + 1;
  } else {
    _bootCount = 1;
  }
  const rst_info* info = ESP.getResetInfoPtr();
  if (info) {
    _resetCode = info->reason;
    _excCause = info->exccause;
    _excEpc1 = info->epc1;
    _excVaddr = info->excvaddr;
  }
  writeTrail(OP_NONE);

  UploadRecord upload = {};
  system_rtc_mem_read(DIAGNOSTICS_UPLOAD_RTC_BLOCK, &upload, sizeof(upload));
  _uploadValid = upload.magic == DIAGNOSTICS_UPLOAD_RTC_MAGIC && upload.event <= UPLOAD_STALLED;
  if (_uploadValid) {
    _uploadEvent = upload.event;
    _uploadError = upload.error;
    _uploadBootCount = upload.bootCount;
    _uploadReceived = upload.received;
    _uploadExpected = upload.expected;
  }
}

void Diagnostics::recordFirmwareUpload(uint8_t event, uint32_t received, uint32_t expected, uint8_t error) {
  _uploadValid = true;
  _uploadEvent = event;
  _uploadError = error;
  _uploadBootCount = static_cast<uint16_t>(_bootCount);
  _uploadReceived = received;
  _uploadExpected = expected;
  UploadRecord upload = {DIAGNOSTICS_UPLOAD_RTC_MAGIC, event, error, _uploadBootCount, received, expected};
  system_rtc_mem_write(DIAGNOSTICS_UPLOAD_RTC_BLOCK, &upload, sizeof(upload));
  if (event == UPLOAD_PROGRESS) {
    return;
  }
  char detail[DIAGNOSTICS_DETAIL_LEN];
  if (event == UPLOAD_STARTED) {
    snprintf(detail, sizeof(detail), "started, %lu bytes", (unsigned long)expected);
  } else if (event == UPLOAD_FAILED) {
    snprintf(detail, sizeof(detail), "failed at %lu/%lu: %s", (unsigned long)received, (unsigned long)expected,
             updateErrorName(error));
  } else {
    snprintf(detail, sizeof(detail), "%s at %lu/%lu", uploadResultName(event), (unsigned long)received,
             (unsigned long)expected);
  }
  addEvent(EV_FIRMWARE_UPLOAD, detail);
}

void Diagnostics::writeTrail(uint8_t op) {
  BootTrail trail = {DIAGNOSTICS_RTC_MAGIC, op, uptimeSeconds(), _bootCount};
  system_rtc_mem_write(DIAGNOSTICS_RTC_BLOCK, &trail, sizeof(trail));
}

void Diagnostics::recordBootRak(uint8_t tries, bool responded, int firstByte) {
  _bootRakTries = tries;
  _bootRakResponded = responded;
  _bootRakFirstByte = firstByte;
}

void Diagnostics::recordBootAdc(bool ok) {
  _bootAdcOk = ok;
}

void Diagnostics::recordBootLoRaSync(bool ok, const char* failedField, const char* failedResponse,
                                     const char* mismatches) {
  _bootSyncDone = true;
  _bootSyncOk = ok;
  copyFlat(_bootSyncFailedField, sizeof(_bootSyncFailedField), failedField);
  copyFlat(_bootSyncFailedResponse, sizeof(_bootSyncFailedResponse), failedResponse);
  copyFlat(_bootSyncMismatches, sizeof(_bootSyncMismatches), mismatches);
}

void Diagnostics::recordBootHeartbeat(int8_t result) {
  _bootHeartbeat = result;
}

void Diagnostics::recordSetupDone() {
  _setupMs = millis();
}

void Diagnostics::opBegin(Op op) {
  if (_op != OP_NONE) {
    opEnd();
  }
  _op = op;
  _opStartMs = millis();
  writeTrail(op);
}

void Diagnostics::opEnd() {
  if (_op == OP_NONE) {
    return;
  }
  const uint32_t now = millis();
  const uint32_t duration = now - _opStartMs;
  OpStats& stats = _ops[_op];
  stats.count++;
  stats.totalMs += duration;
  if (duration > stats.maxMs) {
    stats.maxMs = duration;
  }
  if (duration > _tickLongestMs) {
    _tickLongestMs = duration;
    _tickLongestOp = _op;
  }
  if (duration >= DIAGNOSTICS_STALL_EVENT_MS) {
    char detail[DIAGNOSTICS_DETAIL_LEN];
    snprintf(detail, sizeof(detail), "%s took %lums", opName(_op), (unsigned long)duration);
    addEvent(EV_STALL, detail);
  }
  _op = OP_NONE;
  writeTrail(OP_NONE);
}

void Diagnostics::loopTick(bool busy) {
  const uint32_t now = millis();
  if (_lastTickMs != 0) {
    const uint32_t duration = now - _lastTickMs;
    if (duration > _maxLoopMs) {
      _maxLoopMs = duration;
      _maxLoopOp = _tickLongestOp;
      _maxLoopAtS = now / 1000;
    }
    if (duration >= DIAGNOSTICS_SLOW_LOOP_MS) {
      _slowLoops++;
    }
  }
  _lastTickMs = now;
  _tickLongestOp = OP_NONE;
  _tickLongestMs = 0;
  if (!busy && now - _lastHeapSampleMs >= DIAGNOSTICS_HEAP_SAMPLE_MS) {
    _lastHeapSampleMs = now;
    const uint32_t freeHeap = ESP.getFreeHeap();
    const uint32_t maxBlock = ESP.getMaxFreeBlockSize();
    if (!_heapSampled || freeHeap < _minFreeHeap) {
      _minFreeHeap = freeHeap;
    }
    if (!_heapSampled || maxBlock < _minMaxBlock) {
      _minMaxBlock = maxBlock;
    }
    _heapSampled = true;
  }
}

void Diagnostics::recordUplinkTiming(uint8_t port, uint32_t okMs, uint32_t doneMs, bool rxBeforeDone,
                                     uint32_t postWaitBytes, bool rxInPostWait, uint32_t rxAfterDoneMs) {
  _timingSamples++;
  _timingLastOkMs = okMs;
  _timingLastDoneMs = doneMs;
  if (doneMs > _timingMaxDoneMs) {
    _timingMaxDoneMs = doneMs;
  }
  if (rxBeforeDone) {
    _timingRxBeforeDone++;
  }
  _timingPostWaitBytes += postWaitBytes;
  if (rxInPostWait) {
    _timingRxInPostWait++;
    if (rxAfterDoneMs > _timingMaxRxAfterDoneMs) {
      _timingMaxRxAfterDoneMs = rxAfterDoneMs;
    }
    // Rare and decisive: a downlink that only the fixed wait caught.
    char detail[DIAGNOSTICS_DETAIL_LEN];
    snprintf(detail, sizeof(detail), "port %u downlink %lums after TX_DONE", port, (unsigned long)rxAfterDoneMs);
    addEvent(EV_LORA_DOWNLINK, detail);
  }
}

void Diagnostics::recordTelemetryRejected(const char* dataRateResponse, uint8_t payloadBytes) {
  _telemetryRejected++;
  _rejectedPayloadBytes = payloadBytes;
  copyFlat(_rejectedDr, sizeof(_rejectedDr),
           dataRateResponse && dataRateResponse[0] ? dataRateResponse : "(no reply)");
}

void Diagnostics::recordReadStart(const char* reason) {
  _readCycles++;
  addEvent(EV_READ_START, reason);
}

void Diagnostics::recordManualReadBlocked() {
  _readManualBlocked++;
  addEvent(EV_READ_MANUAL_BLOCKED, "cooldown active");
}

void Diagnostics::recordReadAttempt(const CycleAnalyzer::Result& r,
                                    uint8_t attempt,
                                    unsigned long periodMs,
                                    float signalVoltage,
                                    float peakVolts) {
  char detail[DIAGNOSTICS_DETAIL_LEN];
  _adcFailuresTotal += r.adcFailures;
  _hasLastRead = true;
  _lastReadAtS = uptimeSeconds();
  _lastReadTimeout = r.timeout;
  _lastPeriodMs = periodMs;
  _lastSignalVoltage = signalVoltage;
  _lastAttempt = r;
  _lastAttemptNumber = attempt;
  _lastAttemptPeakVolts = peakVolts;
  _isrPulsesTotal += r.isrPulses;
  if (r.isrSaturated) {
    _isrSaturatedAttempts++;
  }
  _latePulsesTotal += r.latePulses;
  if (r.maxSampleGapUs > _worstSampleGapUs) {
    _worstSampleGapUs = r.maxSampleGapUs;
  }
  if (r.maxPulseLatenessUs > _worstPulseLatenessUs) {
    _worstPulseLatenessUs = r.maxPulseLatenessUs;
  }

  // Average time between two looks at the pin, in tenths of a millisecond, for the event text.
  const uint32_t sampleTenthsMs = r.samples > 0 ? (r.durationMs * 10) / r.samples : 0;
  if (r.timeout) {
    _readTimeouts++;
    if (r.timeoutStage >= 1 && r.timeoutStage <= 3) {
      _readTimeoutsByStage[r.timeoutStage - 1]++;
    }
    // The interrupt saw pulses that the polled measurement did not: it missed the edges.
    if (r.isrPulses > 0) {
      _timeoutsWithIsrPulses++;
    }
    static const char* const stageNames[] = {"?", "no1stFall", "noRise", "no2ndFall"};
    snprintf(detail, sizeof(detail), "try%u %s isr %lup/%lue pk %dV smp %lu.%lums", attempt,
             stageNames[r.timeoutStage <= 3 ? r.timeoutStage : 0], (unsigned long)r.isrPulses,
             (unsigned long)r.isrEdges, (int)peakVolts, (unsigned long)(sampleTenthsMs / 10),
             (unsigned long)(sampleTenthsMs % 10));
    addEvent(EV_READ_TIMEOUT, detail);
  } else {
    _readOk++;
    // Polled period, voltage, interrupt-timed period (us precision) and the worst loop pause.
    snprintf(detail, sizeof(detail), "try%u %lums %dV isr %lu.%03lums gap %lu.%lums late %u", attempt, periodMs,
             (int)signalVoltage, (unsigned long)(r.isrFirstIntervalUs / 1000),
             (unsigned long)(r.isrFirstIntervalUs % 1000), (unsigned long)(r.maxSampleGapUs / 1000),
             (unsigned long)((r.maxSampleGapUs % 1000) / 100), r.latePulses);
    (void)sampleTenthsMs;
    addEvent(EV_READ_OK, detail);
  }
}

void Diagnostics::recordAnalyzerSerialCancel() {
  // Counter only: if this fires often it would flush every other event out of the ring.
  _analyzerSerialCancels++;
  _lastAnalyzerSerialCancelS = uptimeSeconds();
}

Diagnostics::UplinkStats& Diagnostics::statsForPort(uint8_t port) {
  switch (port) {
    case LORAWAN_TELEMETRY_FPORT:
    case LORAWAN_TELEMETRY_COMPACT_FPORT:
      return _telemetry;
    case DIAGNOSTICS_HEARTBEAT_FPORT:
      return _heartbeat;
    case LORAWAN_UPLOAD_LINK_ACK_FPORT:
      return _ack;
    default:
      return _otherUplink;
  }
}

void Diagnostics::recordUplink(uint8_t port, bool success, bool timedOut, const char* response) {
  UplinkStats& stats = statsForPort(port);
  const bool stateChanged = !stats.hasLast || stats.lastOk != success;
  if (success) {
    stats.ok++;
  } else {
    stats.fail++;
    if (timedOut) {
      _uplinkTimeouts++;
    }
  }
  stats.hasLast = true;
  stats.lastOk = success;
  stats.lastAtS = uptimeSeconds();
  if (timedOut && (!response || response[0] == '\0')) {
    copyFlat(stats.lastResponse, sizeof(stats.lastResponse), "(timeout, no response)");
  } else {
    copyFlat(stats.lastResponse, sizeof(stats.lastResponse), response);
  }

  // Heartbeats go out every few seconds in class A: logging each one, failures included, would
  // flush every read and telemetry event out of the ring. Log only when they flip between OK and
  // failing; the counters and last response above still track every attempt.
  if (port == DIAGNOSTICS_HEARTBEAT_FPORT && !stateChanged) {
    return;
  }
  char detail[DIAGNOSTICS_DETAIL_LEN];
  snprintf(detail, sizeof(detail), "port %u %s%s", port, timedOut ? "timeout " : "", stats.lastResponse);
  addEvent(success ? EV_LORA_UPLINK_OK : EV_LORA_UPLINK_FAIL, detail);
}

void Diagnostics::recordJoin(bool success) {
  _joinAttempts++;
  if (!success) {
    _joinFailures++;
  }
  _hasLastJoin = true;
  _lastJoinOk = success;
  addEvent(EV_LORA_JOIN, success ? "joined" : "join failed");
}

void Diagnostics::recordLoRaGiveUp() {
  _loraGiveUps++;
  addEvent(EV_LORA_GIVE_UP, "reading not delivered by LoRa");
}

void Diagnostics::recordHttpPost(const char* tag, int httpCode) {
  const bool ok = httpCode == 200;
  const bool isAck = tag && strcmp(tag, "AckCommand") == 0;
  if (isAck) {
    ok ? _httpAckOk++ : _httpAckFail++;
    _httpAckLastCode = httpCode;
  } else {
    ok ? _httpDataOk++ : _httpDataFail++;
    _httpDataLastCode = httpCode;
  }
  char detail[DIAGNOSTICS_DETAIL_LEN];
  snprintf(detail, sizeof(detail), "%s code %d", tag ? tag : "?", httpCode);
  addEvent(ok ? EV_HTTP_OK : EV_HTTP_FAIL, detail);
}

void Diagnostics::recordHttpCommandsPoll(int httpCode) {
  // Polled every few seconds: counters only, never the ring.
  httpCode == 200 ? _httpCommandsOk++ : _httpCommandsFail++;
  _httpCommandsLastCode = httpCode;
}

void Diagnostics::recordHttpGiveUp() {
  _httpGiveUps++;
  addEvent(EV_HTTP_GIVE_UP, "reading not delivered by HTTP");
}

void Diagnostics::recordCycleDone() {
  _cyclesDone++;
  addEvent(EV_CYCLE_DONE, "");
}

void Diagnostics::recordHandshake(uint8_t retries, bool ok) {
  _handshakes++;
  _handshakeRetries += retries;
  if (!ok) {
    _handshakeFailures++;
  }
}

void Diagnostics::setLoRaModuleVersion(const char* version) {
  strncpy(_moduleVersion, version, sizeof(_moduleVersion) - 1);
  _moduleVersion[sizeof(_moduleVersion) - 1] = '\0';
}

void Diagnostics::recordLoRaModuleReset(bool responding,
                                       bool verified,
                                       const char* failedStep,
                                       const char* failedResponse,
                                       const char* mismatches) {
  _moduleResets++;
  if (!verified) {
    _moduleResetFailures++;
  }
  _lastModuleResetS = uptimeSeconds();
  _lastResetResponding = responding;
  _lastResetVerified = verified;
  strncpy(_lastResetFailedStep, failedStep ? failedStep : "", sizeof(_lastResetFailedStep) - 1);
  _lastResetFailedStep[sizeof(_lastResetFailedStep) - 1] = '\0';
  strncpy(_lastResetFailedResponse, failedResponse ? failedResponse : "", sizeof(_lastResetFailedResponse) - 1);
  _lastResetFailedResponse[sizeof(_lastResetFailedResponse) - 1] = '\0';
  strncpy(_lastResetMismatches, mismatches ? mismatches : "", sizeof(_lastResetMismatches) - 1);
  _lastResetMismatches[sizeof(_lastResetMismatches) - 1] = '\0';

  char detail[DIAGNOSTICS_DETAIL_LEN];
  if (!responding) {
    snprintf(detail, sizeof(detail), "no OK to AT after reset");
  } else if (!verified) {
    snprintf(detail, sizeof(detail), "OK, verify failed at %s: %s", _lastResetFailedStep, _lastResetFailedResponse);
  } else if (_lastResetMismatches[0] != '\0') {
    snprintf(detail, sizeof(detail), "verified, fixed %s", _lastResetMismatches);
  } else {
    snprintf(detail, sizeof(detail), "verified, config matched");
  }
  addEvent(EV_LORA_MODULE_RESET, detail);
}

void Diagnostics::recordDownlink(uint8_t port, int rssi, int snr, const char* payloadHex) {
  _downlinks++;
  _hasLastDownlink = true;
  _lastDownlinkRssi = rssi;
  _lastDownlinkSnr = snr;
  _lastDownlinkAtS = uptimeSeconds();
  char detail[DIAGNOSTICS_DETAIL_LEN];
  snprintf(detail, sizeof(detail), "port %u rssi %d snr %d %s", port, rssi, snr, payloadHex ? payloadHex : "");
  addEvent(EV_LORA_DOWNLINK, detail);
}

void Diagnostics::recordElectrifier(bool on, const char* origin) {
  _electrifierChanges++;
  char detail[DIAGNOSTICS_DETAIL_LEN];
  snprintf(detail, sizeof(detail), "%s (%s)", on ? "ON" : "OFF", origin ? origin : "?");
  addEvent(EV_ELECTRIFIER, detail);
}

const char* Diagnostics::eventName(EventType type) {
  switch (type) {
    case EV_BOOT: return "BOOT";
    case EV_READ_START: return "READ_START";
    case EV_READ_OK: return "READ_OK";
    case EV_READ_TIMEOUT: return "READ_TIMEOUT";
    case EV_READ_MANUAL_BLOCKED: return "READ_MANUAL_BLOCKED";
    case EV_LORA_UPLINK_OK: return "LORA_UPLINK_OK";
    case EV_LORA_UPLINK_FAIL: return "LORA_UPLINK_FAIL";
    case EV_LORA_JOIN: return "LORA_JOIN";
    case EV_LORA_GIVE_UP: return "LORA_GIVE_UP";
    case EV_HTTP_OK: return "HTTP_OK";
    case EV_HTTP_FAIL: return "HTTP_FAIL";
    case EV_HTTP_GIVE_UP: return "HTTP_GIVE_UP";
    case EV_CYCLE_DONE: return "CYCLE_DONE";
    case EV_LORA_MODULE_RESET: return "LORA_MODULE_RESET";
    case EV_LORA_DOWNLINK: return "LORA_DOWNLINK";
    case EV_ELECTRIFIER: return "ELECTRIFIER";
    case EV_PULSE_PROBE: return "PULSE_PROBE";
    case EV_STALL: return "STALL";
    case EV_FIRMWARE_UPLOAD: return "FIRMWARE_UPLOAD";
  }
  return "UNKNOWN";
}

const char* Diagnostics::opName(uint8_t op) {
  switch (op) {
    case OP_NONE: return "none";
    case OP_SETUP_RAK_WAKE: return "setup_rak_wake";
    case OP_SETUP_FRAMEWORK: return "setup_framework";
    case OP_SETUP_OUTPUTS: return "setup_outputs";
    case OP_SETUP_ADC: return "setup_adc";
    case OP_SETUP_LORA_SYNC: return "setup_lora_sync";
    case OP_SETUP_HEARTBEAT: return "setup_heartbeat";
    case OP_SETTINGS_SYNC: return "settings_sync";
    case OP_ELECTRIFIER: return "electrifier";
    case OP_LORA_RECOVERY: return "lora_recovery";
    case OP_HEARTBEAT: return "heartbeat";
    case OP_HTTP_COMMANDS: return "http_commands";
    case OP_READ_VOLTAGES: return "read_voltages";
    case OP_LORA_SEND: return "lora_send";
    case OP_HTTP_SEND: return "http_send";
    case OP_LORA_RX: return "lora_rx";
  }
  return "?";
}

void Diagnostics::writeUplinkStats(JsonObject& parent, const char* key, const UplinkStats& stats) {
  JsonObject obj = parent.createNestedObject(key);
  obj[F("ok")] = stats.ok;
  obj[F("fail")] = stats.fail;
  if (stats.hasLast) {
    obj[F("last_ok")] = stats.lastOk;
    obj[F("last_at_s")] = stats.lastAtS;
    // Non-const pointer makes ArduinoJson copy the text, so it stays valid while the response is sent.
    obj[F("last_response")] = (char*)stats.lastResponse;
  }
}

void Diagnostics::handleRequest(AsyncWebServerRequest* request) {
  // Technician-only: customers also hold the admin account, so the login alone is not enough.
  if (!serviceAccess.isAuthorized(request)) {
    request->send(403, "application/json", "{\"service_locked\":true}");
    return;
  }
  if (_isBusy && _isBusy()) {
    request->send(503, "application/json", "{\"busy\":true}");
    return;
  }
  AsyncJsonResponse* response = new AsyncJsonResponse(false, DIAGNOSTICS_JSON_SIZE);
  JsonObject root = response->getRoot();

  JsonObject system = root.createNestedObject(F("system"));
  system[F("uptime_s")] = uptimeSeconds();
  system[F("epoch")] = epochNow();
  system[F("reset_reason")] = (char*)_resetReason;
  system[F("free_heap")] = ESP.getFreeHeap();
#if defined(ESP8266)
  system[F("max_alloc_heap")] = ESP.getMaxFreeBlockSize();
  system[F("heap_fragmentation")] = ESP.getHeapFragmentation();
#elif defined(ESP32)
  system[F("max_alloc_heap")] = ESP.getMaxAllocHeap();
#endif
#ifdef FACTORY_DEVICE_FIRMWARE_VERSION
  system[F("firmware_version")] = FACTORY_DEVICE_FIRMWARE_VERSION;
#endif
  system[F("wifi_connected")] = WiFi.isConnected();
  if (WiFi.isConnected()) {
    system[F("wifi_rssi")] = WiFi.RSSI();
  }
  if (_heapSampled) {
    system[F("min_free_heap")] = _minFreeHeap;
    system[F("min_max_alloc_heap")] = _minMaxBlock;
  }
  system[F("max_loop_ms")] = _maxLoopMs;
  system[F("max_loop_op")] = opName(_maxLoopOp);
  system[F("max_loop_at_s")] = _maxLoopAtS;
  system[F("slow_loops")] = _slowLoops;

  // How this boot went, and what the previous one was doing when it ended.
  JsonObject boot = root.createNestedObject(F("boot"));
  boot[F("boot_count")] = _bootCount;
  boot[F("reset_code")] = _resetCode;
  if (_resetCode == REASON_EXCEPTION_RST || _resetCode == REASON_WDT_RST || _resetCode == REASON_SOFT_WDT_RST) {
    char hex[12];
    boot[F("exc_cause")] = _excCause;
    snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)_excEpc1);
    boot[F("exc_epc1")] = (char*)hex;
    snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)_excVaddr);
    boot[F("exc_vaddr")] = (char*)hex;
  }
  boot[F("prev_trail_valid")] = _prevTrailValid;
  if (_prevTrailValid) {
    boot[F("prev_op")] = opName(_prevOp);
    boot[F("prev_op_at_s")] = _prevOpUptimeS;
  }
  boot[F("rak_at_tries")] = _bootRakTries;
  boot[F("rak_responded")] = _bootRakResponded;
  boot[F("rak_first_byte")] = _bootRakFirstByte;
  boot[F("adc_ok")] = _bootAdcOk;
  if (_bootSyncDone) {
    boot[F("lora_sync_ok")] = _bootSyncOk;
    if (_bootSyncFailedField[0]) {
      boot[F("lora_sync_failed_field")] = (char*)_bootSyncFailedField;
      boot[F("lora_sync_failed_response")] = (char*)_bootSyncFailedResponse;
    }
    if (_bootSyncMismatches[0]) {
      boot[F("lora_sync_fixed")] = (char*)_bootSyncMismatches;
    }
  }
  boot[F("heartbeat")] = _bootHeartbeat;
  boot[F("setup_ms")] = _setupMs;

  if (_uploadValid) {
    JsonObject upload = root.createNestedObject(F("firmware_upload"));
    upload[F("result")] = uploadResultName(_uploadEvent);
    upload[F("received")] = _uploadReceived;
    upload[F("expected")] = _uploadExpected;
    if (_uploadEvent == UPLOAD_FAILED) {
      upload[F("error")] = updateErrorName(_uploadError);
    }
    upload[F("boots_ago")] = static_cast<uint16_t>(static_cast<uint16_t>(_bootCount) - _uploadBootCount);
  }

  // Operations that block the loop: how often, the longest and the total time spent in each.
  JsonArray ops = root.createNestedArray(F("ops"));
  for (uint8_t i = OP_NONE + 1; i < OP_COUNT; i++) {
    const OpStats& st = _ops[i];
    if (st.count == 0) {
      continue;
    }
    JsonObject o = ops.createNestedObject();
    o[F("op")] = opName(i);
    o[F("n")] = st.count;
    o[F("max_ms")] = st.maxMs;
    o[F("total_ms")] = st.totalMs;
  }

  JsonObject cycle = root.createNestedObject(F("cycle"));
  JsonObject config = root.createNestedObject(F("config"));
  if (_cycleReporter) {
    _cycleReporter(cycle, config);
  }

  JsonObject reading = root.createNestedObject(F("reading"));
  reading[F("cycles")] = _readCycles;
  reading[F("ok")] = _readOk;
  reading[F("timeouts")] = _readTimeouts;
  reading[F("timeouts_no_first_falling")] = _readTimeoutsByStage[0];
  reading[F("timeouts_no_rising")] = _readTimeoutsByStage[1];
  reading[F("timeouts_no_second_falling")] = _readTimeoutsByStage[2];
  reading[F("manual_blocked")] = _readManualBlocked;
  reading[F("adc_failures")] = _adcFailuresTotal;
  reading[F("analyzer_serial_cancels")] = _analyzerSerialCancels;
  if (_analyzerSerialCancels > 0) {
    reading[F("last_analyzer_serial_cancel_at_s")] = _lastAnalyzerSerialCancelS;
  }
  if (_hasLastRead) {
    reading[F("last_at_s")] = _lastReadAtS;
    reading[F("last_timeout")] = _lastReadTimeout;
    reading[F("last_period_ms")] = _lastPeriodMs;
    reading[F("last_signal_voltage")] = _lastSignalVoltage;

    // Everything the last attempt saw, including what a timeout used to throw away.
    JsonObject attempt = reading.createNestedObject(F("last_attempt"));
    attempt[F("attempt")] = _lastAttemptNumber;
    attempt[F("timeout")] = _lastAttempt.timeout;
    attempt[F("timeout_stage")] = _lastAttempt.timeoutStage;
    attempt[F("duration_ms")] = _lastAttempt.durationMs;
    attempt[F("samples")] = _lastAttempt.samples;
    attempt[F("low_samples")] = _lastAttempt.lowSamples;
    attempt[F("adc_min_v")] = _lastAttempt.vMin;
    attempt[F("adc_max_v")] = _lastAttempt.vMax;
    attempt[F("adc_min_fence_v")] = _lastAttempt.vMin * SIGNAL_FACTOR;
    attempt[F("adc_max_fence_v")] = _lastAttempt.vMax * SIGNAL_FACTOR;
    attempt[F("peak_fence_v")] = _lastAttemptPeakVolts;
    attempt[F("adc_continuous")] = _lastAttempt.adcContinuous;
    attempt[F("max_sample_gap_us")] = _lastAttempt.maxSampleGapUs;
    attempt[F("max_pulse_lateness_us")] = _lastAttempt.maxPulseLatenessUs;
    attempt[F("late_pulses")] = _lastAttempt.latePulses;
    attempt[F("isr_first_interval_us")] = _lastAttempt.isrFirstIntervalUs;
    if (!_lastAttempt.timeout && _lastAttempt.isrFirstIntervalUs > 0) {
      // Polled period minus interrupt-timed period: how far off the reported value was.
      attempt[F("period_error_ms")] =
          (static_cast<long>(_lastAttempt.periodMs) * 1000L - static_cast<long>(_lastAttempt.isrFirstIntervalUs)) / 1000.0f;
    }
    attempt[F("adc_failures")] = _lastAttempt.adcFailures;
    attempt[F("isr_edges")] = _lastAttempt.isrEdges;
    attempt[F("isr_pulses")] = _lastAttempt.isrPulses;
    attempt[F("isr_interval_ms")] = _lastAttempt.isrIntervalMs;
    attempt[F("isr_saturated")] = _lastAttempt.isrSaturated;
  }
  reading[F("isr_pulses_total")] = _isrPulsesTotal;
  reading[F("timeouts_with_isr_pulses")] = _timeoutsWithIsrPulses;
  reading[F("isr_saturated_attempts")] = _isrSaturatedAttempts;
  reading[F("late_pulses_total")] = _latePulsesTotal;
  reading[F("worst_sample_gap_us")] = _worstSampleGapUs;
  reading[F("worst_pulse_lateness_us")] = _worstPulseLatenessUs;

  // Pulse train probe: one row per pulse with its interrupt time and its own peak.
  JsonObject probeJson = root.createNestedObject(F("pulse_probe"));
  probeJson[F("running")] = _probeRunning;
  if (_probeRunning) {
    probeJson[F("started_at_s")] = _probeStartedAtS;
  }
  if (_hasProbe) {
    probeJson[F("done_at_s")] = _probeDoneAtS;
    probeJson[F("aborted")] = _probe.aborted;
    probeJson[F("duration_ms")] = _probe.durationMs;
    probeJson[F("raw_edges")] = _probe.rawEdges;
    probeJson[F("samples")] = _probe.samples;
    probeJson[F("low_samples")] = _probe.lowSamples;
    probeJson[F("adc_failures")] = _probe.adcFailures;
    JsonArray pulses = probeJson.createNestedArray(F("pulses"));
    for (uint8_t i = 0; i < _probe.count; i++) {
      JsonObject p = pulses.createNestedObject();
      p[F("t_ms")] = (_probe.pulseUs[i] - _probe.pulseUs[0]) / 1000.0f;
      if (i > 0) {
        p[F("interval_ms")] = (_probe.pulseUs[i] - _probe.pulseUs[i - 1]) / 1000.0f;
      }
      if (_probe.peakSampled[i]) {
        p[F("peak_fence_v")] = static_cast<int32_t>(_probe.peakAdc[i] * 0.0001875f * SIGNAL_FACTOR);
      } else {
        p[F("peak_fence_v")] = nullptr;  // the loop was busy for the whole window after this pulse
      }
    }
  }

  JsonObject lora = root.createNestedObject(F("lorawan"));
  if (_moduleVersion[0]) {
    lora[F("module_version")] = (char*)_moduleVersion;
  }
  writeUplinkStats(lora, "telemetry", _telemetry);
  writeUplinkStats(lora, "heartbeat", _heartbeat);
  writeUplinkStats(lora, "ack", _ack);
  if (_otherUplink.ok + _otherUplink.fail > 0) {
    writeUplinkStats(lora, "other", _otherUplink);
  }
  lora[F("telemetry_rejected")] = _telemetryRejected;
  if (_timingSamples > 0) {
    JsonObject timing = lora.createNestedObject(F("uplink_timing"));
    timing[F("n")] = _timingSamples;
    timing[F("ok_ms")] = _timingLastOkMs;
    timing[F("done_ms")] = _timingLastDoneMs;
    timing[F("done_ms_max")] = _timingMaxDoneMs;
    timing[F("rx_before_done")] = _timingRxBeforeDone;
    timing[F("rx_in_post_wait")] = _timingRxInPostWait;
    timing[F("post_wait_bytes")] = _timingPostWaitBytes;
    timing[F("rx_after_done_ms_max")] = _timingMaxRxAfterDoneMs;
  }
  if (_telemetryRejected > 0) {
    lora[F("rejected_data_rate")] = (char*)_rejectedDr;
    lora[F("rejected_payload_bytes")] = _rejectedPayloadBytes;
  }
  lora[F("uplink_timeouts")] = _uplinkTimeouts;
  lora[F("handshakes")] = _handshakes;
  lora[F("handshake_retries")] = _handshakeRetries;
  lora[F("handshake_failures")] = _handshakeFailures;
  lora[F("join_attempts")] = _joinAttempts;
  lora[F("join_failures")] = _joinFailures;
  if (_hasLastJoin) {
    lora[F("last_join_ok")] = _lastJoinOk;
  }
  lora[F("give_ups")] = _loraGiveUps;
  lora[F("module_resets")] = _moduleResets;
  lora[F("module_reset_failures")] = _moduleResetFailures;
  if (_moduleResets > 0) {
    lora[F("last_module_reset_at_s")] = _lastModuleResetS;
    lora[F("last_reset_responding")] = _lastResetResponding;
    lora[F("last_reset_verified")] = _lastResetVerified;
    lora[F("last_reset_failed_step")] = _lastResetFailedStep;
    lora[F("last_reset_failed_response")] = _lastResetFailedResponse;
    lora[F("last_reset_fixed")] = _lastResetMismatches;
  }
  lora[F("downlinks")] = _downlinks;
  if (_hasLastDownlink) {
    lora[F("last_downlink_at_s")] = _lastDownlinkAtS;
    lora[F("last_downlink_rssi")] = _lastDownlinkRssi;
    lora[F("last_downlink_snr")] = _lastDownlinkSnr;
  }
  root[F("electrifier_changes")] = _electrifierChanges;

  JsonObject http = root.createNestedObject(F("http"));
  http[F("data_ok")] = _httpDataOk;
  http[F("data_fail")] = _httpDataFail;
  http[F("data_last_code")] = _httpDataLastCode;
  http[F("ack_ok")] = _httpAckOk;
  http[F("ack_fail")] = _httpAckFail;
  http[F("ack_last_code")] = _httpAckLastCode;
  http[F("commands_ok")] = _httpCommandsOk;
  http[F("commands_fail")] = _httpCommandsFail;
  http[F("commands_last_code")] = _httpCommandsLastCode;
  http[F("give_ups")] = _httpGiveUps;
  root[F("cycles_done")] = _cyclesDone;

  root[F("events_dropped")] = _eventsDropped;
  JsonArray events = root.createNestedArray(F("events"));
  // Oldest first.
  const uint8_t start = (_eventHead + DIAGNOSTICS_MAX_EVENTS - _eventCount) % DIAGNOSTICS_MAX_EVENTS;
  for (uint8_t i = 0; i < _eventCount; i++) {
    const Event& ev = _events[(start + i) % DIAGNOSTICS_MAX_EVENTS];
    JsonObject obj = events.createNestedObject();
    obj[F("t")] = ev.uptimeS;
    if (ev.epoch) {
      obj[F("epoch")] = ev.epoch;
    }
    obj[F("type")] = eventName(ev.type);
    obj[F("detail")] = (char*)ev.detail;
  }

  // How much of DIAGNOSTICS_JSON_SIZE this report really needs, to size the buffer from data.
  root[F("json_bytes")] = root.memoryUsage();
  root[F("json_capacity")] = DIAGNOSTICS_JSON_SIZE;
  // Written last on purpose: it is missing only if the document ran out of room.
  root[F("complete")] = true;

  response->setLength();
  request->send(response);
}
