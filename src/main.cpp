#include "Settings.h"
#include <ESP8266React.h>
#include <Adafruit_ADS1X15.h>
#include "Functions.h"
#include <DeviceSettingsService.h>
#include <DeviceStateService.h>
#include <DeviceLoRaWanSettingsService.h>
#include "CycleAnalyzer.h"
#include "LoraWan.h"
#include <UploadFirmwareService.h>
#include "UpdateMode.h"
#include "ReadSecuenceService.h"
#include "SoftTimer.h"
#include "Diagnostics.h"
#include "ServiceAccess.h"





AsyncWebServer server(80);
ESP8266React esp8266React(&server);
DeviceSettingsService deviceSettingsService =
    DeviceSettingsService(&server, esp8266React.getFS(), esp8266React.getSecurityManager());
DeviceStateService deviceStateService =
    DeviceStateService(&server, esp8266React.getFS(), esp8266React.getSecurityManager());
DeviceLoRaWanSettingsService deviceLoRaWanSettingsService = DeviceLoRaWanSettingsService(&server, esp8266React.getFS(), esp8266React.getSecurityManager());

Adafruit_ADS1115 ads;
CycleAnalyzer analyzer(PIN_SIGNAL, CHANNEL_SIGNAL, SIGNAL_TIMEOUT, ads);
LastResult lastResult;

unsigned long t0 = 0;
unsigned long tlastAnalyzerRun = 0;
bool bootReadPending = true;
bool hasGotValue = false; 
uint8_t readingTries = 0;
bool loraSent = false;
bool jsonSent = false;
unsigned long wifiWaitStart = 0;
bool waitingForWiFi = false;
unsigned long tLastManualRead = 0;
unsigned long tSendCycleStart = 0;
unsigned long tLoraLastAttempt = 0;
unsigned long tJsonLastAttempt = 0;
boolean isElectrifierTurnedOn = false;
unsigned long runAnalyzerIntervalMs = UPDATE_TIME_IN_HOURS * 3600000;
SoftTimer timerRequestCommandsHTTP(5000);
SoftTimer timerLoraWanHeartbeat(LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_C_IN_SECONDS * 1000);

RTCData rtcData;
LoraWan lorawan(Serial);
bool loraRecoveryAttempted = false;
unsigned long tLastLoraRecovery = 0;
uint8_t loraRecoveryFailures = 0;
uint32_t uplinkOkAtLastRecovery = 0;

/** Backoff between module resets: doubles after every reset that leaves the module silent. */
static unsigned long loraRecoveryIntervalMs() {
  unsigned long interval = LORAWAN_RECOVERY_BASE_INTERVAL_MS;
  for (uint8_t i = 0; i < loraRecoveryFailures && interval < LORAWAN_RECOVERY_MAX_INTERVAL_MS; i++) {
    interval *= 2;
  }
  return interval < LORAWAN_RECOVERY_MAX_INTERVAL_MS ? interval : LORAWAN_RECOVERY_MAX_INTERVAL_MS;
}

/** Starts a fresh read cycle, abandoning anything the previous one left pending. A new reading
 *  supersedes the old one, so holding on to a reading nobody managed to transmit only risks
 *  sending stale data later. Retries within a cycle must NOT come through here: they have to keep
 *  readingTries so the attempt limit still applies. */
static void beginReadCycle(const char* reason) {
  SerialDebug.print("Start read cycle: ");
  SerialDebug.println(reason);
  diagnostics.recordReadStart(reason);
  readingTries = 0;
  hasGotValue = false;
  loraSent = false;
  jsonSent = false;
  analyzer.start();
}

/** Snapshot of the live cycle for GET /rest/diagnostics. Only reads globals the loop owns; on the
 *  ESP8266 the web server callbacks never run concurrently with loop(), so no locking is needed. */
static void reportCycleState(JsonObject& cycle, JsonObject& config) {
  const unsigned long now = millis();
  cycle[F("analyzer_running")] = analyzer.isAnalyzerRunning();
  cycle[F("reading_tries")] = readingTries;
  cycle[F("has_value")] = hasGotValue;
  cycle[F("lora_sent")] = loraSent;
  cycle[F("http_sent")] = jsonSent;
  cycle[F("read_secuence")] = lastResult.readSecuence;
  cycle[F("read_secuence_counter")] = readSecuenceService.get();
  cycle[F("electrifier_on")] = isElectrifierTurnedOn;
  // Cached from the last reading: the HTTP handler never touches the ADC.
  if (lastResult.lastChecked > 0) {
    cycle[F("battery_v")] = lastResult.batteryVoltage;
    cycle[F("battery_percent")] = lastResult.batteryPercent;
    cycle[F("solar_v")] = lastResult.solarVoltage;
    cycle[F("own_battery_v")] = lastResult.battery;
    cycle[F("battery_low")] = lastResult.batteryVoltage < DIAGNOSTICS_LOW_BATTERY_V;
    cycle[F("voltages_age_s")] = (now - lastResult.lastChecked) / 1000;
  }
  cycle[F("lora_no_response_streak")] = lorawan.consecutiveNoResponse();
  cycle[F("lora_unresponsive")] = lorawan.isUnresponsive();
  if (lorawan.isUnresponsive() && loraRecoveryAttempted) {
    const unsigned long sinceRecovery = now - tLastLoraRecovery;
    const unsigned long interval = loraRecoveryIntervalMs();
    cycle[F("lora_next_reset_in_s")] = sinceRecovery >= interval ? 0 : (interval - sinceRecovery) / 1000;
  }
  if (hasGotValue) {
    cycle[F("send_cycle_age_s")] = (now - tSendCycleStart) / 1000;
  }
  const unsigned long sinceLastRun = now - tlastAnalyzerRun;
  cycle[F("next_interval_read_in_s")] = sinceLastRun >= runAnalyzerIntervalMs ? 0 : (runAnalyzerIntervalMs - sinceLastRun) / 1000;

  config[F("lorawan_enabled")] = deviceLoRaWanSettingsService.isEnabled();
  config[F("http_enabled")] = deviceSettingsService.isEnabled();
  config[F("ultra_energy_saving")] = deviceStateService.isUltraEnergySavingMode();
  config[F("lorawan_class")] = deviceLoRaWanSettingsService.getClassMode();
  config[F("lorawan_band")] = deviceLoRaWanSettingsService.getBand();
  config[F("lorawan_sub_band")] = deviceLoRaWanSettingsService.getSubBand();
  config[F("lorawan_otaa")] = deviceLoRaWanSettingsService.shouldUseOtaa();
  config[F("lorawan_adr")] = deviceLoRaWanSettingsService.getAdr();
  // Configured value, not the module's current one: querying the module from here could collide
  // with an uplink in flight on the same UART.
  config[F("lorawan_data_rate_configured")] = deviceLoRaWanSettingsService.getDataRate();
  config[F("lorawan_confirm_mode")] = deviceLoRaWanSettingsService.getConfirmMode();
}

static void onFirmwareUpload(FirmwareUploadEvent event, uint32_t received, uint32_t expected, uint8_t error) {
  diagnostics.recordFirmwareUpload(static_cast<uint8_t>(event), received, expected, error);
}

/** Update mode boot (see UpdateMode.h): the web framework and the electrifier output, nothing else. */
static void setupUpdateMode() {
  SerialDebug.println("Update mode: web framework only");
  esp8266React.begin();
  // A restart must never change the fence: restore the output to its saved state, as a normal boot does.
  deviceStateService.begin();
  isElectrifierTurnedOn = deviceStateService.isElectrifierTurnedOn();
  turnOnElectrifier(isElectrifierTurnedOn, &isElectrifierTurnedOn, &deviceStateService, nullptr);
  updateMode.begin(&server, esp8266React.getSecurityManager(), true);
  UploadFirmwareService::setObserver(onFirmwareUpload);
  server.begin();
}

void setup() {
  // Before anything else: read what the previous boot left in RTC memory, then start this one's trail.
  diagnostics.captureBootTrail();
  //Wake Up Settings
  pinMode(PIN_DRST, OUTPUT);
  digitalWrite(PIN_DRST, LOW);
  pinMode(PIN_WKP, WAKEUP_PULLUP);
  pinMode(PIN_TURN_ON_OFF_ELECTRIFIER, OUTPUT);
  digitalWrite(PIN_TURN_ON_OFF_ELECTRIFIER, LOW);
   


  // start serial and filesystem
  Serial.begin(SERIAL_BAUD_RATE);
  SerialDebug.begin(SERIAL_BAUD_RATE);
  SerialDebug.println("Working wakeup");

  #ifdef FACTORY_DEVICE_MODEL
    SerialDebug.print("Device Model: ");
    SerialDebug.println(FACTORY_DEVICE_MODEL);
  #endif
  #ifdef FACTORY_DEVICE_HARDWARE_VERSION
    SerialDebug.print("Device Hardware Version: ");
    SerialDebug.println(FACTORY_DEVICE_HARDWARE_VERSION);
  #endif
  #ifdef FACTORY_DEVICE_FIRMWARE_VERSION
    SerialDebug.print("Device Firmware Version: ");
    SerialDebug.println(FACTORY_DEVICE_FIRMWARE_VERSION);
  #endif
  #ifdef FACTORY_DEVICE_MANUFACTURER
    SerialDebug.print("Device Manufacturer: ");
    SerialDebug.println(FACTORY_DEVICE_MANUFACTURER);
  #endif

  if (updateMode.consumeRequest()) {
    setupUpdateMode();
    return;
  }

  SerialDebug.println("Sending initial AT commands to wake up  LoRaWAN module from invalid state if necessary");
  diagnostics.opBegin(Diagnostics::OP_SETUP_RAK_WAKE);
  pinMode(PIN_RAK_RESET, OUTPUT);
  digitalWrite(PIN_RAK_RESET, LOW);
  delay(100);
  digitalWrite(PIN_RAK_RESET, HIGH);
  delay(100);
  //Add un while to wait for response to avoid sending AT commands too fast before the module is ready
  // Once we get a response, we can break the loop and continue with the setup
  uint8_t atCommandTries = 0;
  bool atCommandSuccess = false;
  int atFirstByte = -1;
  while(atCommandTries < 5 && !atCommandSuccess) {
    Serial.println("AT");
        
    uint32_t startTime = millis();
    while(!Serial.available()) {
      if(millis() - startTime > 3000) { // Wait for 3 seconds for a response
        SerialDebug.println("No response, retrying...");
        atCommandTries++;
        break;
      }
    }

    if(Serial.available()) {
      SerialDebug.print("Received response: ");
      atFirstByte = Serial.read();
      SerialDebug.println(atFirstByte);
      atCommandSuccess = true;
    }
  }

  while(Serial.available()) {
    SerialDebug.print(Serial.read());
  }

  if(atCommandSuccess) {
    SerialDebug.println("LoRaWAN module is responsive");
  } else {
    SerialDebug.println("Failed to wake up LoRaWAN module after multiple attempts");
  }

  SerialDebug.flush();
  diagnostics.opEnd();


  // start the framework and demo project
  diagnostics.opBegin(Diagnostics::OP_SETUP_FRAMEWORK);
  esp8266React.begin();
  serviceAccess.begin(&server, esp8266React.getSecurityManager());
  diagnostics.begin(&server, esp8266React.getSecurityManager());
  diagnostics.setCycleReporter(reportCycleState);
  // While a firmware upload runs the report is refused too: it needs about 9 KB of RAM at once.
  diagnostics.setBusyCheck([]() { return analyzer.isAnalyzerRunning() || UploadFirmwareService::uploadInProgress(); });
  UploadFirmwareService::setObserver(onFirmwareUpload);
  updateMode.begin(&server, esp8266React.getSecurityManager(), false);
  diagnostics.recordBoot(ESP.getResetReason().c_str());
  diagnostics.recordBootRak(atCommandTries, atCommandSuccess, atFirstByte);
  

  // load the initial light settings
  //lightStateService.begin();

  // start the device settings service
  deviceSettingsService.begin();
  deviceLoRaWanSettingsService.begin();
  deviceStateService.begin();
  readSecuenceService.begin(esp8266React.getFS());
  diagnostics.opEnd();

  // Set base for ultra energy saving mode
  
  system_rtc_mem_read(RTC_ADDR, &rtcData, sizeof(rtcData));
  // Default to 0 if uninitialized
  if (rtcData.wakeup_cycle != 0 && rtcData.wakeup_cycle != 1) {
    rtcData.wakeup_cycle = 0;
  }

  if(rtcData.wakeup_cycle == 1){
    rtcData.wakeup_cycle = 0;
    system_rtc_mem_write(RTC_ADDR, &rtcData, sizeof(rtcData));
    SerialDebug.println("This is not the cycle");
    if(deviceStateService.isUltraEnergySavingMode())
      goToSleep(millis());
  }else{
    rtcData.wakeup_cycle = 1;
    system_rtc_mem_write(RTC_ADDR, &rtcData, sizeof(rtcData));
  }
  //end base ultra energy saving mode

  // Sync pin/state on boot without ACK (no command origin)
  diagnostics.opBegin(Diagnostics::OP_SETUP_OUTPUTS);
  isElectrifierTurnedOn = deviceStateService.isElectrifierTurnedOn();
  turnOnElectrifier(isElectrifierTurnedOn, &isElectrifierTurnedOn, &deviceStateService, nullptr);

  // start the server
  server.begin();

  delay(200);
  diagnostics.opEnd();


  // Sample as fast as the parts allow: the firmware detects the signal peak by taking the maximum
  // over samples, with no hardware peak hold, so the odds of landing inside a pulse scale directly
  // with the sampling rate. 860SPS is noisier per sample than 475SPS, but at this divider ratio
  // that noise is under 0.1% of the measured value.
  diagnostics.opBegin(Diagnostics::OP_SETUP_ADC);
  const bool adsOk = ads.begin();
  if (!adsOk) {
    SerialDebug.println("ADS1115 not responding on I2C");
  }
  diagnostics.recordBootAdc(adsOk);
  ads.setDataRate(RATE_ADS1115_860SPS);
  Wire.setClock(I2C_CLOCK_HZ);
  
  analyzer.begin();
  diagnostics.opEnd();
  t0 = millis();
  // Backdate so the first interval reading (and its send) happens BOOT_READ_DELAY_MS after boot,
  // once the boot heartbeat and ACK are out, instead of a whole interval later. Later readings
  // follow every runAnalyzerIntervalMs counted from that one.
  tlastAnalyzerRun = t0 - runAnalyzerIntervalMs + BOOT_READ_DELAY_MS;
  // Backdate so the first manual read after boot is never rejected by the rate limit.
  tLastManualRead = t0 - MANUAL_READ_MIN_INTERVAL_MS;
  hasGotValue = false; 
  readingTries = 0;
  loraSent = false;
  jsonSent = false;
  diagnostics.opBegin(Diagnostics::OP_SETUP_LORA_SYNC);
  lorawan.enableATMode();
  lorawan.setRxLineHandler(processReceivedLoRaWanCommand);
  lorawan.setLowPowerMode(false);
  captureLoRaModuleVersion();
  const bool bootSyncOk = syncLoRaWanFromFlash();
  {
    char failedField[16];
    char failedResponse[40];
    char mismatches[64];
    takeLoRaSyncReport(failedField, sizeof(failedField), failedResponse, sizeof(failedResponse), mismatches,
                       sizeof(mismatches));
    diagnostics.recordBootLoRaSync(bootSyncOk, failedField, failedResponse, mismatches);
  }
  diagnostics.opEnd();
  deviceLoRaWanSettingsService.hasNewData(); // FS load marks isNewData; boot sync already done

  timerRequestCommandsHTTP.start();
  timerLoraWanHeartbeat.start();
  timerLoraWanHeartbeat.setInterval(deviceLoRaWanSettingsService.getClassMode() == "C" ? LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_C_IN_SECONDS * 1000 : LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_A_IN_SECONDS * 1000);
  if (deviceLoRaWanSettingsService.isEnabled()) {
    diagnostics.opBegin(Diagnostics::OP_SETUP_HEARTBEAT);
    diagnostics.recordBootHeartbeat(lorawan.sendHeartbeat() ? 1 : 0);
    diagnostics.opEnd();
  }
  diagnostics.recordSetupDone();
}

void loop() {
  if (updateMode.isActive()) {
    esp8266React.loop();
    updateMode.loop();
    return;
  }
  diagnostics.loopTick(analyzer.isAnalyzerRunning());
  esp8266React.loop();

  // Firmware upload in progress: pause everything else (readings, LoRaWAN, HTTP polling and sends,
  // settings sync, deep sleep) so the upload has the RAM and the network to itself. An HTTPS poll
  // alone takes 10-12 KB, and a deep sleep would cut the upload. Resumes on its own when the
  // upload fails, the client hangs up or nothing arrives for FIRMWARE_UPLOAD_STALL_MS; a reading
  // caught in the middle just times out and is retried.
  if (UploadFirmwareService::isUploading()) {
    return;
  }
  if(deviceLoRaWanSettingsService.hasNewData()){
    SerialDebug.println("LoRaWAN settings changed, syncing module");
    diagnostics.opBegin(Diagnostics::OP_SETTINGS_SYNC);
    timerLoraWanHeartbeat.setInterval(deviceLoRaWanSettingsService.getClassMode() == "C" ? LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_C_IN_SECONDS * 1000 : LORAWAN_HEART_BEAT_INTERVAL_FOR_CLASS_A_IN_SECONDS * 1000);
    syncLoRaWanFromFlash();
    diagnostics.opEnd();
  }

  if (deviceStateService.consumeElectrifierAckPending() ||
      isElectrifierTurnedOn != deviceStateService.isElectrifierTurnedOn()) {
    const boolean on = deviceStateService.isElectrifierTurnedOn();
    const ElectrifierAckContext ack = {
        on ? "turnOnDevice" : "turnOffDevice",
        on ? LORAWAN_COMMANDS_TURN_ON_ELECTRIFIER : LORAWAN_COMMANDS_TURN_OFF_ELECTRIFIER,
        true,
        on ? "ON" : "OFF"};
    diagnostics.opBegin(Diagnostics::OP_ELECTRIFIER);
    turnOnElectrifier(on, &isElectrifierTurnedOn, &deviceStateService, &ack);
    diagnostics.opEnd();
  }

  analyzer.update();
  deviceStateService.updateIsRunningAnalyzingProcess(analyzer.isAnalyzerRunning());

  // Diagnostics pulse train probe: starts only while no reading runs and none is waiting to be
  // handled; any real reading aborts it (CycleAnalyzer::start), so it never delays business logic.
  if (analyzer.consumeProbeDone()) {
    diagnostics.recordPulseProbe(analyzer.getProbeResult());
  }
  if (!analyzer.isAnalyzerRunning() && !analyzer.isProbeRunning() && !analyzer.isReady() &&
      diagnostics.consumePulseProbeRequest()) {
    analyzer.startProbe(SIGNAL_PROBE_DURATION_MS);
    diagnostics.setPulseProbeRunning(true);
  }

  // A hung module never comes back on its own; before this it stayed silent until someone
  // restarted the board. Reset it from here, between measurements, with a growing backoff so a
  // module that stays dead does not stall the loop over and over.
  // Only a confirmed uplink proves the module is healthy again: a reset that verifies fine but is
  // followed by silence must not restart the cycle at the base interval.
  if (loraRecoveryFailures > 0 && lorawan.uplinkOkCount() != uplinkOkAtLastRecovery) {
    loraRecoveryFailures = 0;
  }
  if(!analyzer.isAnalyzerRunning() && deviceLoRaWanSettingsService.isEnabled() && lorawan.isUnresponsive() &&
     (!loraRecoveryAttempted || (millis() - tLastLoraRecovery) >= loraRecoveryIntervalMs())){
    loraRecoveryAttempted = true;
    diagnostics.opBegin(Diagnostics::OP_LORA_RECOVERY);
    recoverLoRaWanModule();
    diagnostics.opEnd();
    tLastLoraRecovery = millis();
    uplinkOkAtLastRecovery = lorawan.uplinkOkCount();
    if(loraRecoveryFailures < 255){
      loraRecoveryFailures++;
    }
  }

  if(!analyzer.isAnalyzerRunning() && !deviceStateService.isUltraEnergySavingMode() && deviceLoRaWanSettingsService.isEnabled() && timerLoraWanHeartbeat.elapsed()){
    SerialDebug.println("Sending LoRaWAN Heartbeat");
    diagnostics.opBegin(Diagnostics::OP_HEARTBEAT);
    lorawan.sendHeartbeat();
    diagnostics.opEnd();
    timerLoraWanHeartbeat.reset();
  }

  if(!analyzer.isAnalyzerRunning() && deviceSettingsService.isEnabled() && timerRequestCommandsHTTP.elapsed()){
    SerialDebug.println("Requesting commands over HTTP");
    diagnostics.opBegin(Diagnostics::OP_HTTP_COMMANDS);
    requestCommandsOverHTTP();
    diagnostics.opEnd();
    timerRequestCommandsHTTP.reset();
  }

  // Manual or remote read request. Restarts the cycle from scratch so the manual reading gets its
  // own full set of retries instead of inheriting a partially spent counter, and so it is not
  // blocked by send flags left over from a previous cycle. Any reading still pending transmission
  // is discarded in favour of the fresh one.
  //
  // Rate limited on purpose: each analyzer.start() resets the signal timeout window, so a server
  // that keeps re-issuing the command every HTTP poll would restart the measurement forever and the
  // device would never converge on a reading nor transmit one. Accepting one request per cooldown
  // leaves the cycle enough room to run its retries and send before another restart is allowed.
  if(deviceStateService.startAnalyzingProcess()){
    if((millis() - tLastManualRead) < MANUAL_READ_MIN_INTERVAL_MS){
      SerialDebug.println("Manual read blocked: cooldown active");
      diagnostics.recordManualReadBlocked();
    }else{
      tLastManualRead = millis();
      beginReadCycle("manual/remote request");
    }
  }

  //Check if we should start analyzing process from interval for non ultra energy saving mode or in full wakeup for ultra energy saving mode
  if(!deviceStateService.isUltraEnergySavingMode()){
    if(!analyzer.isAnalyzerRunning() && (millis() - tlastAnalyzerRun) >= runAnalyzerIntervalMs){
      tlastAnalyzerRun = millis();
      beginReadCycle(bootReadPending ? "boot" : "interval");
      bootReadPending = false;
    }else if(!analyzer.isAnalyzerRunning() && !analyzer.isReady() && readingTries > 0 && readingTries < READING_TRIES && !hasGotValue){
      // Retry a timed-out read within the same cycle, same as ultra energy saving mode does below
      SerialDebug.println("Retrying signal read after timeout");
      analyzer.start();
    }
  }else if(!analyzer.isAnalyzerRunning() && !analyzer.isReady() && readingTries < READING_TRIES && !hasGotValue){
    SerialDebug.println("Start analyzing in ultra energy saving mode due to max time without client connection");
    analyzer.start();
  }
  
  if (analyzer.isReady()) {
    SerialDebug.println("Anlyzer is Ready ");
    readingTries++;
    auto result = analyzer.getResult();
    diagnostics.opBegin(Diagnostics::OP_READ_VOLTAGES);
    lastResult.batteryVoltage = getBatteryVoltage();
    lastResult.batteryPercent = getBatteryPercent(lastResult.batteryVoltage);
    lastResult.solarVoltage = getSolarPannelVoltage();
    lastResult.battery = getOwnBatteryVoltage();
    diagnostics.opEnd();
    lastResult.ready = result.ready;
    lastResult.timeout = result.timeout;
    lastResult.lastChecked = millis();
    // Only settle the cycle (and burn a sequence number) on a real read or once retries are exhausted;
    // otherwise let the retry branches above start another attempt.
    if(!result.timeout || readingTries >= READING_TRIES){
      lastResult.readSecuence = readSecuenceService.increment();
      hasGotValue = true;
      tSendCycleStart = millis();
      // Backdate both channels so the first attempt goes out immediately instead of waiting a
      // whole retry interval.
      tLoraLastAttempt = tSendCycleStart - SEND_RETRY_INTERVAL_MS;
      tJsonLastAttempt = tLoraLastAttempt;
    }
    // updateLastValue moved below: it ran before signalPeriod/signalVoltage were filled in, so the
    // web UI showed the previous reading's values (0 after boot or after a timeout).


    #ifndef DEBUG_SENT_DATA_EVEN_IF_TIMEOUT
      if(result.timeout){
        SerialDebug.println("Timeout: "); SerialDebug.println(result.periodMs);
      }
    #endif
    #ifdef DEBUG_SENT_DATA_EVEN_IF_TIMEOUT
      result.timeout = false; // For debug purposes, ignore timeout and send data anyway
      result.ready = true;
      result.periodMs = 3000;
      result.vMin = 0.01;
      result.vMax = 5.0;
      lastResult.ready = true;
      lastResult.batteryVoltage = 12.5;
      lastResult.batteryPercent = 100;
      lastResult.solarVoltage = 15.5;
      lastResult.battery = 12.5;
    #endif

    if(readingTries >= READING_TRIES){
      SerialDebug.println("Max reading attempts reached.");
    }

    if(result.timeout){
      SerialDebug.println("Signal timeout detected.");
    }

         
      
    lastResult.signalPeriod = !result.timeout ? result.periodMs : 0;
    lastResult.signalVoltage = !result.timeout ? (int) getSignalVp(result.vMax) : 0;
    diagnostics.recordReadAttempt(result, readingTries, lastResult.signalPeriod, lastResult.signalVoltage,
                                  getSignalVp(result.vMax));
    deviceStateService.updateLastValue(lastResult);


    SerialDebug.print("Read secuence: "); SerialDebug.println(lastResult.readSecuence);
    SerialDebug.print("Periodo: "); SerialDebug.println(lastResult.signalPeriod);
    SerialDebug.print("Vmin: "); SerialDebug.println(result.vMin, 3);
    SerialDebug.print("Vmax: "); SerialDebug.println(result.vMax, 3);
    SerialDebug.print("Vp: "); SerialDebug.println(lastResult.signalVoltage);
    SerialDebug.print("Baterry: "); SerialDebug.println(lastResult.batteryVoltage, 4);
    SerialDebug.print("Pannel: ");  SerialDebug.println(lastResult.solarVoltage, 4);
    SerialDebug.flush();

  }

  // Each transport resolves on its own: sent, skipped because it is disabled, or retried on its
  // own schedule. Neither one's bookkeeping depends on the other, so a channel that cannot deliver
  // can no longer keep the other from ever being attempted again.
  if(hasGotValue && !loraSent){
    if(!deviceLoRaWanSettingsService.isEnabled()){
      loraSent = true; // nothing to do on this channel
    }else if((millis() - tLoraLastAttempt) >= SEND_RETRY_INTERVAL_MS){
      tLoraLastAttempt = millis();
      SerialDebug.println("Sending By LoRa");
      diagnostics.opBegin(Diagnostics::OP_LORA_SEND);
      loraSent = sendLoRaWan(lastResult.batteryVoltage, lastResult.batteryPercent, lastResult.solarVoltage, lastResult.signalVoltage, lastResult.signalPeriod, lastResult.battery, lastResult.readSecuence);
      diagnostics.opEnd();
      if(!loraSent){
        SerialDebug.println("LoRa send failed, will retry");
      }
    }
  }

  if(hasGotValue && !jsonSent){
    if(!deviceSettingsService.isEnabled()){
      jsonSent = true; // nothing to do on this channel
    }else if(WiFi.isConnected() && (millis() - tJsonLastAttempt) >= SEND_RETRY_INTERVAL_MS){
      tJsonLastAttempt = millis();
      SerialDebug.println("Sending By Wifi");
      diagnostics.opBegin(Diagnostics::OP_HTTP_SEND);
      jsonSent = sendDeviceDataByHttp(deviceSettingsService.getServer(), deviceSettingsService.getPath(), deviceSettingsService.getToken(), deviceSettingsService.getDevEUI(), lastResult.batteryVoltage, lastResult.batteryPercent, lastResult.solarVoltage, lastResult.signalVoltage, lastResult.signalPeriod, lastResult.battery, lastResult.readSecuence, isElectrifierTurnedOn);
      diagnostics.opEnd();
      if(!jsonSent){
        SerialDebug.println("HTTP send failed, will retry");
      }
    }
  }

  // Absolute cap. Without it a transport that never recovers (HTTP enabled while the station never
  // associates, for instance) would hold the cycle open forever and silence the other channel.
  if(hasGotValue && (!loraSent || !jsonSent) && (millis() - tSendCycleStart) >= SEND_GIVE_UP_MS){
    if(!loraSent){
      SerialDebug.println("Giving up LoRa send for this reading");
      diagnostics.recordLoRaGiveUp();
    }
    if(!jsonSent){
      SerialDebug.println("Giving up HTTP send for this reading");
      diagnostics.recordHttpGiveUp();
    }
    loraSent = true;
    jsonSent = true;
  }

  // If we got value and sent by LoRaWAN and HTTP, we can reset state for next cycle
  if(hasGotValue && loraSent && jsonSent && !deviceStateService.isUltraEnergySavingMode()){
      jsonSent = false;
      loraSent = false;
      readingTries = 0; // reset tries for next cycle
      hasGotValue = false; // reset value for next cycle
      SerialDebug.println("Cycle completed, reset state for next cycle");
      diagnostics.recordCycleDone();
  }

  
  if(deviceStateService.isUltraEnergySavingMode() && !analyzer.isAnalyzerRunning() && !hasClientConnected() && millis()-t0 > MAX_TIME_TO_START_SETUP_IN_SECONDS*1000){
        goToSleep(t0);
  }

 
  // Downlink +EVT:RX_* (también tras AT+SEND vía lorawan.poll)
  if (Serial.available()) {
    bool wasRunningAnalizer = analyzer.isAnalyzerRunning();
    if (wasRunningAnalizer) {
      analyzer.cancel();
      diagnostics.recordAnalyzerSerialCancel();
      SerialDebug.println("Analyzer stopped to process LoRaWAN command");
    }

    diagnostics.opBegin(Diagnostics::OP_LORA_RX);
    const bool hadRx = lorawan.poll();
    diagnostics.opEnd();
    if (hadRx) {
      SerialDebug.println("LoRaWAN downlink processed");
    }

    if (wasRunningAnalizer) {
      analyzer.start();
      SerialDebug.println("Analyzer restarted after processing LoRaWAN command");
    }
  }
}