#ifndef DIAGNOSTICS_H
#define DIAGNOSTICS_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <SecurityManager.h>
#include "CycleAnalyzer.h"

#define DIAGNOSTICS_SERVICE_PATH "/rest/diagnostics"
/** Sized for a full event ring plus every counter with margin (1.4.3 measured 8373 bytes with the
 *  boot and ops sections before trimming). Allocated only while a request is answered. If it ever
 *  falls short, ArduinoJson drops the trailing members silently; the "complete" flag is written last
 *  so the UI can tell. */
#define DIAGNOSTICS_JSON_SIZE 9216
#define DIAGNOSTICS_MAX_EVENTS 20
#define DIAGNOSTICS_DETAIL_LEN 52
#define DIAGNOSTICS_RESPONSE_LEN 48

/** Read-only record of what the read and transmit paths did, kept in RAM only.
 *
 *  Everything here is passive bookkeeping: recording costs a few assignments and a bounded copy,
 *  never touches Serial, the LoRaWAN module, the filesystem or the network, and the REST handler
 *  only reads what the loop already stored. Nothing survives a reboot or deep sleep on purpose, so
 *  the flash is never written. The one exception is a 16-byte trail in RTC memory (not flash) naming
 *  the operation in flight, which with the reset reason tells where a crash or watchdog hit. */
class Diagnostics {
 public:
  enum EventType : uint8_t {
    EV_BOOT,
    EV_READ_START,
    EV_READ_OK,
    EV_READ_TIMEOUT,
    EV_READ_MANUAL_BLOCKED,
    EV_LORA_UPLINK_OK,
    EV_LORA_UPLINK_FAIL,
    EV_LORA_JOIN,
    EV_LORA_GIVE_UP,
    EV_HTTP_OK,
    EV_HTTP_FAIL,
    EV_HTTP_GIVE_UP,
    EV_CYCLE_DONE,
    EV_LORA_MODULE_RESET,
    EV_LORA_DOWNLINK,
    EV_ELECTRIFIER,
    EV_PULSE_PROBE,
    EV_STALL,
    EV_FIRMWARE_UPLOAD,
  };

  /** Operations setup() and loop() can block in for seconds. The one in flight is mirrored into RTC
   *  memory, which survives watchdog and exception resets, so the next boot reports where it stopped. */
  enum Op : uint8_t {
    OP_NONE,
    OP_SETUP_RAK_WAKE,
    OP_SETUP_FRAMEWORK,
    OP_SETUP_OUTPUTS,
    OP_SETUP_ADC,
    OP_SETUP_LORA_SYNC,
    OP_SETUP_HEARTBEAT,
    OP_SETTINGS_SYNC,
    OP_ELECTRIFIER,
    OP_LORA_RECOVERY,
    OP_HEARTBEAT,
    OP_HTTP_COMMANDS,
    OP_READ_VOLTAGES,
    OP_LORA_SEND,
    OP_HTTP_SEND,
    OP_LORA_RX,
    OP_COUNT,
  };

  /** Fills the live state of the read/send cycle; supplied by main.cpp, which owns those globals. */
  typedef void (*CycleReporter)(JsonObject& cycle, JsonObject& config);

  void begin(AsyncWebServer* server, SecurityManager* securityManager);
  void setCycleReporter(CycleReporter reporter);
  /** While it returns true the endpoint answers 503 at once instead of building the report, so a
   *  request never steals loop time from a signal measurement in progress. */
  void setBusyCheck(bool (*isBusy)());

  /** First thing in setup(), before any opBegin() overwrites what the previous boot left in RTC memory. */
  void captureBootTrail();
  void recordBoot(const char* resetReason);
  /** @param tries AT probes sent before the first byte came back; @param firstByte -1 if none. */
  void recordBootRak(uint8_t tries, bool responded, int firstByte);
  void recordBootAdc(bool ok);
  void recordBootLoRaSync(bool ok, const char* failedField, const char* failedResponse, const char* mismatches);
  /** @param result 1 sent, 0 failed, -1 skipped (LoRaWAN disabled). */
  void recordBootHeartbeat(int8_t result);
  void recordSetupDone();
  /** Firmware upload outcome, kept in RTC memory so it survives the restart into the new firmware
   *  and a crash in the middle of the upload. Called from the network context: no allocation.
   *  @param event a FirmwareUploadEvent value; @param error an Updater UPDATE_ERROR_* code. */
  void recordFirmwareUpload(uint8_t event, uint32_t received, uint32_t expected, uint8_t error);
  void opBegin(Op op);
  void opEnd();
  /** Once per loop() pass. @param busy a reading is running, so the heap is not sampled then. */
  void loopTick(bool busy);
  /** Telemetry refused by a module that did answer: the data rate it was on and the frame size. */
  void recordTelemetryRejected(const char* dataRateResponse, uint8_t payloadBytes);
  /** Phases of a confirmed-sent uplink, from AT+SEND: first OK, TX_DONE (or the confirmation),
   *  and what arrived in the fixed receive wait that follows it. */
  void recordUplinkTiming(uint8_t port, uint32_t okMs, uint32_t doneMs, bool rxBeforeDone, uint32_t postWaitBytes,
                          bool rxInPostWait, uint32_t rxAfterDoneMs);
  void recordReadStart(const char* reason);
  void recordManualReadBlocked();
  /** @param periodMs/signalVoltage what the reading reports (0 on timeout).
   *  @param peakVolts the ADC peak scaled to fence volts, kept even on timeout so a missed edge
   *  can be told apart from no pulse at all. */
  void recordReadAttempt(const CycleAnalyzer::Result& result, uint8_t attempt, unsigned long periodMs,
                         float signalVoltage, float peakVolts);
  void recordAnalyzerSerialCancel();
  void recordUplink(uint8_t port, bool success, bool timedOut, const char* response);
  void recordJoin(bool success);
  void recordLoRaGiveUp();
  void recordHttpPost(const char* tag, int httpCode);
  void recordHttpCommandsPoll(int httpCode);
  void recordHttpGiveUp();
  void recordCycleDone();
  /** @param responding the module answered OK to AT after the reset.
   *  @param verified the whole post-reset verification completed.
   *  @param failedStep/failedResponse the first command that failed and what the module returned.
   *  @param mismatches comma-separated parameters that differed from flash and were rewritten. */
  void recordLoRaModuleReset(bool responding, bool verified, const char* failedStep, const char* failedResponse,
                             const char* mismatches);
  void recordDownlink(uint8_t port, int rssi, int snr, const char* payloadHex);
  /** @param retries handshakes that got no OK before one did (or all tries when ok is false). */
  void recordHandshake(uint8_t retries, bool ok);
  /** Firmware version the LoRaWAN module reported (AT+VER=?). */
  void setLoRaModuleVersion(const char* version);
  /** @param origin the command that caused it, or "boot sync". */
  void recordElectrifier(bool on, const char* origin);
  /** True once per POST /rest/diagnostics/pulse-probe; the loop decides when it may start. */
  bool consumePulseProbeRequest();
  void setPulseProbeRunning(bool running);
  void recordPulseProbe(const CycleAnalyzer::ProbeResult& probe);

 private:
  struct Event {
    uint32_t uptimeS;
    uint32_t epoch;
    EventType type;
    char detail[DIAGNOSTICS_DETAIL_LEN];
  };

  struct UplinkStats {
    uint32_t ok;
    uint32_t fail;
    uint32_t lastAtS;
    bool hasLast;
    bool lastOk;
    char lastResponse[DIAGNOSTICS_RESPONSE_LEN];
  };

  Event _events[DIAGNOSTICS_MAX_EVENTS];
  uint8_t _eventHead = 0;
  uint8_t _eventCount = 0;
  uint32_t _eventsDropped = 0;

  char _resetReason[DIAGNOSTICS_DETAIL_LEN] = {0};
  CycleReporter _cycleReporter = nullptr;
  bool (*_isBusy)() = nullptr;

  // Reading
  uint32_t _readCycles = 0;
  uint32_t _readOk = 0;
  uint32_t _readTimeouts = 0;
  uint32_t _readTimeoutsByStage[3] = {0, 0, 0};
  uint32_t _readManualBlocked = 0;
  uint32_t _adcFailuresTotal = 0;
  uint32_t _analyzerSerialCancels = 0;
  uint32_t _lastAnalyzerSerialCancelS = 0;
  uint32_t _lastReadAtS = 0;
  bool _hasLastRead = false;
  volatile bool _probeRequested = false;
  bool _probeRunning = false;
  bool _hasProbe = false;
  uint32_t _probeStartedAtS = 0;
  uint32_t _probeDoneAtS = 0;
  CycleAnalyzer::ProbeResult _probe = {};
  bool _lastReadTimeout = false;
  unsigned long _lastPeriodMs = 0;
  float _lastSignalVoltage = 0;
  CycleAnalyzer::Result _lastAttempt = {};
  uint8_t _lastAttemptNumber = 0;
  float _lastAttemptPeakVolts = 0;
  uint32_t _isrPulsesTotal = 0;
  uint32_t _timeoutsWithIsrPulses = 0;
  uint32_t _isrSaturatedAttempts = 0;
  uint32_t _latePulsesTotal = 0;
  uint32_t _worstSampleGapUs = 0;
  uint32_t _worstPulseLatenessUs = 0;

  // LoRaWAN, split by port so a heartbeat that gets through cannot hide failing telemetry.
  UplinkStats _telemetry = {};
  UplinkStats _heartbeat = {};
  UplinkStats _ack = {};
  UplinkStats _otherUplink = {};
  uint32_t _uplinkTimeouts = 0;
  uint32_t _joinAttempts = 0;
  uint32_t _joinFailures = 0;
  bool _hasLastJoin = false;
  bool _lastJoinOk = false;
  uint32_t _loraGiveUps = 0;
  uint32_t _moduleResets = 0;
  char _moduleVersion[32] = {0};
  uint32_t _handshakes = 0;
  uint32_t _handshakeRetries = 0;
  uint32_t _handshakeFailures = 0;
  uint32_t _moduleResetFailures = 0;
  uint32_t _lastModuleResetS = 0;
  bool _lastResetResponding = false;
  bool _lastResetVerified = false;
  char _lastResetFailedStep[16] = {0};
  char _lastResetFailedResponse[40] = {0};
  char _lastResetMismatches[64] = {0};
  uint32_t _downlinks = 0;
  bool _hasLastDownlink = false;
  int _lastDownlinkRssi = 0;
  int _lastDownlinkSnr = 0;
  uint32_t _lastDownlinkAtS = 0;
  uint32_t _electrifierChanges = 0;

  // HTTP
  uint32_t _httpDataOk = 0;
  uint32_t _httpDataFail = 0;
  int _httpDataLastCode = 0;
  uint32_t _httpAckOk = 0;
  uint32_t _httpAckFail = 0;
  int _httpAckLastCode = 0;
  uint32_t _httpCommandsOk = 0;
  uint32_t _httpCommandsFail = 0;
  int _httpCommandsLastCode = 0;
  uint32_t _httpGiveUps = 0;
  uint32_t _cyclesDone = 0;

  // Boot
  bool _prevTrailValid = false;
  uint8_t _prevOp = 0;
  uint32_t _prevOpUptimeS = 0;
  uint32_t _bootCount = 0;
  uint32_t _resetCode = 0;
  uint32_t _excCause = 0;
  uint32_t _excEpc1 = 0;
  uint32_t _excVaddr = 0;
  uint8_t _bootRakTries = 0;
  bool _bootRakResponded = false;
  int _bootRakFirstByte = -1;
  bool _bootAdcOk = false;
  bool _bootSyncDone = false;
  bool _bootSyncOk = false;
  char _bootSyncFailedField[16] = {0};
  char _bootSyncFailedResponse[40] = {0};
  char _bootSyncMismatches[64] = {0};
  int8_t _bootHeartbeat = -1;
  uint32_t _setupMs = 0;

  // Last firmware upload, from RTC memory
  bool _uploadValid = false;
  uint8_t _uploadEvent = 0;
  uint8_t _uploadError = 0;
  uint16_t _uploadBootCount = 0;
  uint32_t _uploadReceived = 0;
  uint32_t _uploadExpected = 0;

  // Blocking operations and loop timing
  struct OpStats {
    uint32_t count;
    uint32_t maxMs;
    uint32_t totalMs;
  };
  OpStats _ops[OP_COUNT] = {};
  Op _op = OP_NONE;
  uint32_t _opStartMs = 0;
  Op _tickLongestOp = OP_NONE;
  uint32_t _tickLongestMs = 0;
  uint32_t _lastTickMs = 0;
  uint32_t _maxLoopMs = 0;
  uint8_t _maxLoopOp = OP_NONE;
  uint32_t _maxLoopAtS = 0;
  uint32_t _slowLoops = 0;
  uint32_t _lastHeapSampleMs = 0;
  uint32_t _minFreeHeap = 0;
  uint32_t _minMaxBlock = 0;
  bool _heapSampled = false;

  // Uplink timing
  uint32_t _timingSamples = 0;
  uint32_t _timingLastOkMs = 0;
  uint32_t _timingLastDoneMs = 0;
  uint32_t _timingMaxDoneMs = 0;
  uint32_t _timingRxBeforeDone = 0;
  uint32_t _timingRxInPostWait = 0;
  uint32_t _timingPostWaitBytes = 0;
  uint32_t _timingMaxRxAfterDoneMs = 0;

  // Telemetry refused by the module
  uint32_t _telemetryRejected = 0;
  char _rejectedDr[24] = {0};
  uint8_t _rejectedPayloadBytes = 0;

  void addEvent(EventType type, const char* detail);
  UplinkStats& statsForPort(uint8_t port);
  void handleRequest(AsyncWebServerRequest* request);
  static void writeUplinkStats(JsonObject& parent, const char* key, const UplinkStats& stats);
  static const char* eventName(EventType type);
  static const char* opName(uint8_t op);
  void writeTrail(uint8_t op);
  static uint32_t uptimeSeconds();
  static uint32_t epochNow();
};

extern Diagnostics diagnostics;

/** Pseudo HTTP codes for failures that never reach the server, so they stay distinct from real
 *  status codes and from the HTTPClient's own negative error codes (-1..-11). */
#define DIAG_HTTP_NO_WIFI -100
#define DIAG_HTTP_BEGIN_FAILED -101

#endif
