#include "LoraWan.h"
#include "Diagnostics.h"

/** True once a reply holds its closing line: "OK" on a line of its own, or an error line that
 *  has ended. Values queried are decimal or hex, so they never contain "OK"; an event such as
 *  "+EVT:SEND CONFIRMED OK" does not count because "OK" must start its line. */
static bool hasFinalReply(const char *response) {
  for (const char *ok = strstr(response, "OK"); ok; ok = strstr(ok + 2, "OK")) {
    const bool startsLine = ok == response || ok[-1] == '\n';
    if (startsLine && (ok[2] == '\r' || ok[2] == '\n')) {
      return true;
    }
  }
  const char *err = strstr(response, "AT_");
  if (!err) {
    err = strstr(response, "ERROR");
  }
  return err && strchr(err, '\n');
}

/** Port of an "AT+SEND=<port>:<payload>" command, for diagnostics only. */
static uint8_t uplinkPort(const char *cmd) {
  const char *eq = strchr(cmd, '=');
  return eq ? static_cast<uint8_t>(atoi(eq + 1)) : 0;
}

LoraWan::LoraWan(HardwareSerial &serial) {
  _serial = &serial;
  _rxHandler = nullptr;
  _processingRx = false;
  _rxQueueCount = 0;
  _consecutiveNoResponse = 0;
  _uplinkOkCount = 0;
}

uint32_t LoraWan::uplinkOkCount() const {
  return _uplinkOkCount;
}

void LoraWan::noteResponse(size_t bytesReceived) {
  if (bytesReceived > 0) {
    _consecutiveNoResponse = 0;
  } else if (_consecutiveNoResponse < 255) {
    _consecutiveNoResponse++;
  }
}

bool LoraWan::isUnresponsive() const {
  return _consecutiveNoResponse >= LORAWAN_NO_RESPONSE_THRESHOLD;
}

uint8_t LoraWan::consecutiveNoResponse() const {
  return _consecutiveNoResponse;
}

void LoraWan::hardReset() {
  pinMode(PIN_RAK_RESET, OUTPUT);
  digitalWrite(PIN_RAK_RESET, LOW);
  delay(100);
  digitalWrite(PIN_RAK_RESET, HIGH);
  _lineBuffer = "";
}

bool LoraWan::ping() {
  return sendCommand("AT", "OK", 1000);
}

void LoraWan::setRxLineHandler(LoraWanRxLineHandler handler) {
  _rxHandler = handler;
}

void LoraWan::enqueueRxLine(const String &line) {
  if (_rxQueueCount >= LORAWAN_RX_QUEUE_DEPTH) {
    SerialDebug.println("LoRaWAN RX queue full, dropping oldest");
    for (uint8_t i = 0; i < LORAWAN_RX_QUEUE_DEPTH - 1; i++) {
      _rxQueue[i] = _rxQueue[i + 1];
    }
    _rxQueueCount = LORAWAN_RX_QUEUE_DEPTH - 1;
  }
  _rxQueue[_rxQueueCount++] = line;
}

void LoraWan::ingestSerialByte(char c) {
  _ingestedBytes++;
  if (c == '\r') {
    return;
  }
  if (c == '\n') {
    if (_lineBuffer.length() > 0) {
      _lineBuffer.trim();
      // Matched anywhere in the line, not only at its start: a reply that arrived without its own
      // line ending would otherwise hide the event. RUI3 prints the event in several writes and
      // was reported (4.2.4) to drop its leading '+', so it is matched without it and restored.
      const int rxAt = _lineBuffer.indexOf("EVT:RX_");
      if (rxAt >= 0) {
        _lineBuffer = "+" + _lineBuffer.substring(rxAt);
        SerialDebug.print("LoRaWAN RX queued: ");
        SerialDebug.println(_lineBuffer);
        enqueueRxLine(_lineBuffer);
        _rxEvents++;
        _lastRxEventMs = millis();
      }
      _lineBuffer = "";
    }
    return;
  }
  if (_lineBuffer.length() < LORAWAN_MAX_RX_LINE_LEN) {
    _lineBuffer += c;
  }
}

void LoraWan::feedSerial() {
  while (_serial->available()) {
    ingestSerialByte(static_cast<char>(_serial->read()));
  }
}

void LoraWan::drainPendingSerial() {
  feedSerial();
}

bool LoraWan::handshake() {
  char reply[48];
  for (uint8_t attempt = 0; attempt < LORAWAN_HANDSHAKE_TRIES; attempt++) {
    drainPendingSerial();
    _serial->println("AT");
    size_t n = 0;
    reply[0] = '\0';
    const unsigned long start = millis();
    while (millis() - start < LORAWAN_HANDSHAKE_MS) {
      while (_serial->available()) {
        const char c = static_cast<char>(_serial->read());
        ingestSerialByte(c);
        if (n < sizeof(reply) - 1) {
          reply[n++] = c;
          reply[n] = '\0';
        }
      }
      if (hasFinalReply(reply)) {
        break;
      }
      yield();
    }
    if (strstr(reply, "OK")) {
      diagnostics.recordHandshake(attempt, true);
      return true;
    }
  }
  diagnostics.recordHandshake(LORAWAN_HANDSHAKE_TRIES, false);
  return false;
}

void LoraWan::writeCommand(const char *cmd) {
  // RUI3 4.0.6 was seen dropping the start of the first command after an uplink: the module went
  // silent (the line no longer began with "AT") or answered AT_COMMAND_NOT_FOUND. A plain "AT"
  // answered with OK first means the module is awake and its parser is at the start of a line.
  if (strcmp(cmd, "AT") != 0) {
    handshake();
  }
  drainPendingSerial();
  _serial->println(cmd);
}

void LoraWan::processRxQueue() {
  if (_processingRx || !_rxHandler) {
    return;
  }
  _processingRx = true;
  while (_rxQueueCount > 0) {
    String line = _rxQueue[0];
    for (uint8_t i = 0; i < _rxQueueCount - 1; i++) {
      _rxQueue[i] = _rxQueue[i + 1];
    }
    _rxQueueCount--;
    _rxHandler(line);
  }
  _processingRx = false;
}

bool LoraWan::poll() {
  if (!_serial->available() && _rxQueueCount == 0) {
    return false;
  }
  feedSerial();
  bool hadRx = _rxQueueCount > 0;
  processRxQueue();
  feedSerial();
  if (_rxQueueCount > 0) {
    hadRx = true;
    processRxQueue();
  }
  return hadRx;
}

void LoraWan::begin(unsigned long baud) {
  _serial->begin(baud);
  flushInput();
}

void LoraWan::enableATMode() {
  sendCommand("AT+ATM"); // Enable AT mode for LoRaWAN
}

void LoraWan::flushInput() {
  while (_serial->available()) {
    _serial->read();
  }
  _lineBuffer = "";
}

bool LoraWan::sendCommand(const char *cmd) {
  return sendCommand(cmd, "OK", 2000);
}

bool LoraWan::sendCommand(const char *cmd, const char *expected) {
  return sendCommand(cmd, expected, 2000);
}

bool LoraWan::sendCommand(const char *cmd, const char *expected, uint16_t timeout) {
  SerialDebug.print("LoRaWAN send command: ");
  SerialDebug.println(cmd);
  writeCommand(cmd);
  char response[LORAWAN_RESPONSE_BUFFER] = {0};
  size_t i = 0;
  unsigned long start = millis();
  bool success = false;
  while (millis() - start < timeout && i < sizeof(response) - 1) {
    while (_serial->available() && i < sizeof(response) - 1) {
      char c = static_cast<char>(_serial->read());
      response[i++] = c;
      ingestSerialByte(c);
    }
    response[i] = '\0';
    if (strstr(response, expected)) {
      success = true;
      break;
    }
    if (strstr(response, "ERROR") || strstr(response, "AT_")) {
      completeErrorLine(response, i, sizeof(response));
      SerialDebug.print("LoRaWAN command error response: ");
      SerialDebug.println(response);
      noteResponse(i);
      drainPendingSerial();
      processRxQueue();
      return false;
    }
  }
  if (!success) {
    SerialDebug.print("LoRaWAN command timeout response: ");
    SerialDebug.println(response);
  }
  noteResponse(i);
  drainPendingSerial();
  processRxQueue();
  return success;
}

bool LoraWan::sendUplink(const char *cmd, bool confirmed, uint16_t timeout) {
  SerialDebug.print("LoRaWAN send command: ");
  SerialDebug.println(cmd);
  writeCommand(cmd);

  const char *expected = confirmed ? "+EVT:SEND CONFIRMED OK" : "+EVT:TX_DONE";
  char response[LORAWAN_RESPONSE_BUFFER] = {0};
  size_t i = 0;
  unsigned long start = millis();
  bool success = false;
  uint32_t okMs = 0;

  while (millis() - start < timeout && i < sizeof(response) - 1) {
    while (_serial->available() && i < sizeof(response) - 1) {
      char c = static_cast<char>(_serial->read());
      response[i++] = c;
      ingestSerialByte(c);
    }
    response[i] = '\0';
    if (okMs == 0 && strstr(response, "OK")) {
      okMs = millis() - start;
    }
    if (strstr(response, expected)) {
      success = true;
      break;
    }
    if (strstr(response, "ERROR") || strstr(response, "AT_")) {
      completeErrorLine(response, i, sizeof(response));
      SerialDebug.print("LoRaWAN command error response: ");
      SerialDebug.println(response);
      _lastUplinkNotFound = strstr(response, "AT_COMMAND_NOT_FOUND") != nullptr;
      diagnostics.recordUplink(uplinkPort(cmd), false, false, response);
      noteResponse(i);
      drainPendingSerial();
      processRxQueue();
      return false;
    }
  }

  if (!success) {
    SerialDebug.print("LoRaWAN uplink timeout response: ");
    SerialDebug.println(response);
  }
  diagnostics.recordUplink(uplinkPort(cmd), success, !success, response);
  if (success) {
    _uplinkOkCount++;
  }
  noteResponse(i);

  // A module that did not answer at all never transmitted, so there is no receive window to wait
  // for: skipping it keeps a hung module from stalling the loop for nothing.
  if (i > 0) {
    // Measured only: whether a downlink ever shows up after TX_DONE tells if this wait is needed.
    const uint32_t doneMs = millis() - start;
    const bool rxBeforeDone = strstr(response, "+EVT:RX_") != nullptr;
    const uint32_t bytesBefore = _ingestedBytes;
    const uint32_t rxBefore = _rxEvents;
    unsigned long postStart = millis();
    while (millis() - postStart < LORAWAN_POST_TX_RX_MS) {
      feedSerial();
      yield();
    }
    if (success) {
      const bool rxInPostWait = _rxEvents != rxBefore;
      diagnostics.recordUplinkTiming(uplinkPort(cmd), okMs, doneMs, rxBeforeDone, _ingestedBytes - bytesBefore,
                                     rxInPostWait, rxInPostWait ? _lastRxEventMs - postStart : 0);
    }
  }

  drainPendingSerial();
  processRxQueue();
  return success;
}

void LoraWan::completeErrorLine(char *response, size_t &length, size_t capacity) {
  const char *err = strstr(response, "AT_");
  if (!err) {
    err = strstr(response, "ERROR");
  }
  const size_t from = err ? static_cast<size_t>(err - response) : 0;
  const unsigned long start = millis();
  while (!strchr(response + from, '\n') && length < capacity - 1 && millis() - start < LORAWAN_ERROR_LINE_MS) {
    while (_serial->available() && length < capacity - 1) {
      char c = static_cast<char>(_serial->read());
      response[length++] = c;
      ingestSerialByte(c);
    }
    response[length] = '\0';
  }
}

bool LoraWan::getResponse(const char *cmd, char *response, size_t maxLen, uint16_t timeout) {
  writeCommand(cmd);
  size_t i = 0;
  unsigned long start = millis();
  while (millis() - start < timeout && i < maxLen - 1) {
    while (_serial->available() && i < maxLen - 1) {
      char c = static_cast<char>(_serial->read());
      response[i++] = c;
      ingestSerialByte(c);
    }
    response[i] = '\0';
    // Used to wait out the whole timeout even after the reply was complete: about 1 s per query,
    // 12 s for a configuration check.
    if (hasFinalReply(response)) {
      break;
    }
  }
  response[i] = '\0';
  noteResponse(i);
  drainPendingSerial();
  processRxQueue();
  return i > 0;
}

// Sleep y bajo consumo
bool LoraWan::sleep(unsigned long ms) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+SLEEP=%lu", ms);
  return sendCommand(cmd);
}

bool LoraWan::setLowPowerMode(bool enabled) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+LPM=%d", enabled ? 1 : 0);
  return sendCommand(cmd);
}

bool LoraWan::setLowPowerLevel(uint8_t level) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+LPMLVL=%d", level);
  return sendCommand(cmd);
}

bool LoraWan::setClassMode(char mode) {
  if (mode != 'A' && mode != 'B' && mode != 'C') {
    SerialDebug.println("Invalid class mode. Use 'A', 'B', or 'C'.");
    return false;
  }
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+CLASS=%c", mode);
  return sendCommand(cmd);
}

bool LoraWan::setDevEUI(const char *eui) {
  char cmd[40];
  snprintf(cmd, sizeof(cmd), "AT+DEVEUI=%s", eui);
  return sendCommand(cmd);
}

bool LoraWan::setAppEUI(const char *eui) {
  char cmd[40];
  snprintf(cmd, sizeof(cmd), "AT+APPEUI=%s", eui);
  return sendCommand(cmd);
}

bool LoraWan::setAppKey(const char *key) {
  char cmd[64];
  snprintf(cmd, sizeof(cmd), "AT+APPKEY=%s", key);
  return sendCommand(cmd);
}

bool LoraWan::setDevAddr(const char *addr) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+DEVADDR=%s", addr);
  return sendCommand(cmd);
}

bool LoraWan::setAppSKey(const char *key) {
  char cmd[64];
  snprintf(cmd, sizeof(cmd), "AT+APPSKEY=%s", key);
  return sendCommand(cmd);
}

bool LoraWan::setNwkSKey(const char *key) {
  char cmd[64];
  snprintf(cmd, sizeof(cmd), "AT+NWKSKEY=%s", key);
  return sendCommand(cmd);
}

bool LoraWan::setNetID(const char *id) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+NETID=%s", id);
  return sendCommand(cmd);
}

bool LoraWan::setATM() {
  return sendCommand("AT+ATM");
}

bool LoraWan::setJoinMode(bool otaa) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+NJM=%d", otaa ? 1 : 0);
  return sendCommand(cmd);
}

bool LoraWan::setBand(uint8_t band) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+BAND=%u", band);
  return sendCommand(cmd);
}

bool LoraWan::setChannelMask(const char *maskHex) {
  char cmd[24];
  snprintf(cmd, sizeof(cmd), "AT+MASK=%s", maskHex);
  return sendCommand(cmd);
}

bool LoraWan::setDataRate(uint8_t dr) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+DR=%u", dr);
  return sendCommand(cmd);
}

bool LoraWan::setRx2Dr(uint8_t dr) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+RX2DR=%u", dr);
  return sendCommand(cmd);
}

bool LoraWan::setRx2Freq(uint32_t freqHz) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+RX2FQ=%u", freqHz);
  return sendCommand(cmd);
}

bool LoraWan::setAdr(bool enabled) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+ADR=%d", enabled ? 1 : 0);
  return sendCommand(cmd);
}

bool LoraWan::setConfirmMode(bool enabled) {
  char cmd[16];
  snprintf(cmd, sizeof(cmd), "AT+CFM=%d", enabled ? 1 : 0);
  return sendCommand(cmd);
}

bool LoraWan::join(uint8_t attempts, uint8_t interval, bool autoJoin) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "AT+JOIN=1:%d:%d:%d", autoJoin ? 1 : 0, interval, attempts);
  return sendCommand(cmd, "+EVT:JOINED", 8000);
}

bool LoraWan::isJoined() {
  char response[LORAWAN_RESPONSE_BUFFER];
  if (getResponse("AT+NJS=?", response, sizeof(response))) {
    return strstr(response, "=1") != nullptr;
  }
  return false;
}

bool LoraWan::sendHeartbeat() {
  return send(223, "00", false);
}

bool LoraWan::send(uint8_t port, const char *hexPayload, bool confirmed) {
  char sendCmd[256];
  snprintf(sendCmd, sizeof(sendCmd), "AT+SEND=%d:%s", port, hexPayload);
  _lastUplinkNotFound = false;
  if (sendUplink(sendCmd, confirmed, LORAWAN_UPLINK_TIMEOUT_MS)) {
    return true;
  }
  // The module did not read the command as written (see writeCommand): nothing was sent, so
  // sending it again cannot duplicate the uplink.
  if (_lastUplinkNotFound) {
    return sendUplink(sendCmd, confirmed, LORAWAN_UPLINK_TIMEOUT_MS);
  }
  return false;
}

int LoraWan::getLastConfirmStatus() {
  char response[LORAWAN_RESPONSE_BUFFER];
  if (getResponse("AT+CFS=?", response, sizeof(response))) {
    if (strstr(response, "=1")) return 1;
    if (strstr(response, "=0")) return 0;
  }
  return -1;
}

bool LoraWan::getLastReceived(char *output, size_t maxLen) {
  return getResponse("AT+RECV=?", output, maxLen);
}

bool LoraWan::getDevEUI(char *out, size_t len)        { return getResponse("AT+DEVEUI=?", out, len); }
bool LoraWan::getAppEUI(char *out, size_t len)        { return getResponse("AT+APPEUI=?", out, len); }
bool LoraWan::getAppKey(char *out, size_t len)        { return getResponse("AT+APPKEY=?", out, len); }
bool LoraWan::getDevAddr(char *out, size_t len)       { return getResponse("AT+DEVADDR=?", out, len); }
bool LoraWan::getAppSKey(char *out, size_t len)       { return getResponse("AT+APPSKEY=?", out, len); }
bool LoraWan::getNwkSKey(char *out, size_t len)       { return getResponse("AT+NWKSKEY=?", out, len); }
bool LoraWan::getNetID(char *out, size_t len)         { return getResponse("AT+NETID=?", out, len); }
bool LoraWan::getJoinMode(char *out, size_t len)      { return getResponse("AT+NJM=?", out, len); }
bool LoraWan::getJoinStatus(char *out, size_t len)    { return getResponse("AT+NJS=?", out, len); }
bool LoraWan::getConfirmStatus(char *out, size_t len) { return getResponse("AT+CFS=?", out, len); }
bool LoraWan::getLowPowerMode(char *out, size_t len)  { return getResponse("AT+LPM=?", out, len); }
bool LoraWan::getLowPowerLevel(char *out, size_t len) { return getResponse("AT+LPMLVL=?", out, len); }
bool LoraWan::getClassMode(char *out, size_t len)     { return getResponse("AT+CLASS=?", out, len); }
bool LoraWan::getBand(char *out, size_t len)        { return getResponse("AT+BAND=?", out, len); }
bool LoraWan::getChannelMask(char *out, size_t len)   { return getResponse("AT+MASK=?", out, len); }
bool LoraWan::getDataRate(char *out, size_t len)      { return getResponse("AT+DR=?", out, len); }
bool LoraWan::getVersion(char *out, size_t len)       { return getResponse("AT+VER=?", out, len); }
bool LoraWan::getRx2Dr(char *out, size_t len)         { return getResponse("AT+RX2DR=?", out, len); }
bool LoraWan::getRx2Freq(char *out, size_t len)       { return getResponse("AT+RX2FQ=?", out, len); }
bool LoraWan::getAdr(char *out, size_t len)           { return getResponse("AT+ADR=?", out, len); }
bool LoraWan::getConfirmMode(char *out, size_t len)   { return getResponse("AT+CFM=?", out, len); }
