#include "ServiceAccess.h"
#include <AsyncJson.h>
#include <Crypto.h>
#ifdef ESP8266
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif

ServiceAccess serviceAccess;

namespace {
const char* const kSecrets[SERVICE_KEY_COUNT] = {SERVICE_SECRET_K1, SERVICE_SECRET_K2};

/** Constant-time comparison so response timing reveals nothing about the token. */
bool equalsConstantTime(const char* a, const char* b, size_t len) {
  uint8_t diff = 0;
  for (size_t i = 0; i < len; i++) {
    diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}
}  // namespace

void ServiceAccess::begin(AsyncWebServer* server, SecurityManager* securityManager) {
  // Both still require the normal login; the challenge adds the technician-only layer on top.
  server->on(SERVICE_ACCESS_PATH "/challenge",
             HTTP_GET,
             securityManager->wrapRequest(std::bind(&ServiceAccess::handleChallenge, this, std::placeholders::_1),
                                          AuthenticationPredicates::IS_AUTHENTICATED));
  AsyncCallbackJsonWebHandler* unlock = new AsyncCallbackJsonWebHandler(
      SERVICE_ACCESS_PATH "/unlock",
      securityManager->wrapCallback(
          std::bind(&ServiceAccess::handleUnlock, this, std::placeholders::_1, std::placeholders::_2),
          AuthenticationPredicates::IS_AUTHENTICATED));
  unlock->setMethod(HTTP_POST);
  unlock->setMaxContentLength(256);
  server->addHandler(unlock);
}

/** Hardware random generator, mixed with the microsecond counter as an extra source. */
uint32_t ServiceAccess::randomWord() {
  return ESP.random() ^ micros();
}

void ServiceAccess::newChallenge(uint8_t keyId) {
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  snprintf(_challenge, sizeof(_challenge), "K%u-%s-%s-%08lX", keyId, FACTORY_DEVICE_FIRMWARE_VERSION, mac.c_str(),
           (unsigned long)randomWord());
  _hasChallenge = true;
}

uint32_t ServiceAccess::expectedCode(uint8_t keyId, const char* challenge) {
  const char* secret = kSecrets[keyId - 1];
  uint8_t mac[32];
  experimental::crypto::SHA256::hmac(challenge, strlen(challenge), secret, strlen(secret), mac, sizeof(mac));
  const uint32_t word = (static_cast<uint32_t>(mac[0]) << 24) | (static_cast<uint32_t>(mac[1]) << 16) |
                        (static_cast<uint32_t>(mac[2]) << 8) | static_cast<uint32_t>(mac[3]);
  return word % 100000000UL;
}

bool ServiceAccess::isLockedOut() {
  if (_locked && millis() - _lockedAtMs >= SERVICE_LOCKOUT_MS) {
    _locked = false;
    _failures = 0;
  }
  return _locked;
}

void ServiceAccess::handleChallenge(AsyncWebServerRequest* request) {
  uint8_t keyId = 1;
  if (request->hasParam("key")) {
    const long requested = request->getParam("key")->value().toInt();
    if (requested >= 1 && requested <= SERVICE_KEY_COUNT) {
      keyId = static_cast<uint8_t>(requested);
    }
  }
  newChallenge(keyId);
  AsyncJsonResponse* response = new AsyncJsonResponse(false, 256);
  JsonObject root = response->getRoot();
  root["challenge"] = _challenge;
  root["locked"] = isLockedOut();
  if (_locked) {
    root["retry_in_s"] = (SERVICE_LOCKOUT_MS - (millis() - _lockedAtMs)) / 1000;
  }
  response->setLength();
  request->send(response);
}

void ServiceAccess::handleUnlock(AsyncWebServerRequest* request, JsonVariant& json) {
  if (isLockedOut()) {
    request->send(429, "application/json", "{\"error\":\"locked\"}");
    return;
  }
  const char* challenge = json["challenge"] | "";
  const char* answer = json["response"] | "";
  // One answer per challenge: whatever happens next, this challenge is spent.
  const bool challengeMatches = _hasChallenge && strcmp(challenge, _challenge) == 0;
  _hasChallenge = false;
  const uint8_t keyId = challengeMatches ? static_cast<uint8_t>(_challenge[1] - '0') : 0;

  bool ok = false;
  if (challengeMatches && keyId >= 1 && keyId <= SERVICE_KEY_COUNT && strlen(answer) == 8) {
    char expected[9];
    snprintf(expected, sizeof(expected), "%08lu", (unsigned long)expectedCode(keyId, _challenge));
    ok = equalsConstantTime(expected, answer, 8);
  }
  _challenge[0] = '\0';

  if (!ok) {
    if (++_failures >= SERVICE_MAX_FAILURES) {
      _locked = true;
      _lockedAtMs = millis();
    }
    request->send(403, "application/json", "{\"error\":\"invalid\"}");
    return;
  }

  _failures = 0;
  for (uint8_t i = 0; i < 4; i++) {
    snprintf(_token + i * 8, 9, "%08lx", (unsigned long)randomWord());
  }
  _tokenIssuedMs = millis();
  _hasToken = true;
  AsyncJsonResponse* response = new AsyncJsonResponse(false, 128);
  JsonObject root = response->getRoot();
  root["token"] = _token;
  root["expires_in_s"] = SERVICE_UNLOCK_MS / 1000;
  response->setLength();
  request->send(response);
}

bool ServiceAccess::isAuthorized(AsyncWebServerRequest* request) {
  if (!_hasToken) {
    return false;
  }
  if (millis() - _tokenIssuedMs >= SERVICE_UNLOCK_MS) {
    _hasToken = false;
    return false;
  }
  if (!request->hasHeader(SERVICE_TOKEN_HEADER)) {
    return false;
  }
  const String& sent = request->header(SERVICE_TOKEN_HEADER);
  return sent.length() == 32 && equalsConstantTime(sent.c_str(), _token, 32);
}
