#ifndef SERVICE_ACCESS_H
#define SERVICE_ACCESS_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <SecurityManager.h>

#if !defined(SERVICE_SECRET_K1) || !defined(SERVICE_SECRET_K2)
#error "Service secrets missing: copy service_secrets.ini.example to service_secrets.ini and set them."
#endif

#define SERVICE_ACCESS_PATH "/rest/service"
#define SERVICE_TOKEN_HEADER "X-Service-Token"
/** How long a successful unlock keeps Diagnostics open for that browser. */
#define SERVICE_UNLOCK_MS (30UL * 60UL * 1000UL)
/** Wrong answers in a row before unlocking is refused for SERVICE_LOCKOUT_MS. */
#define SERVICE_MAX_FAILURES 5
#define SERVICE_LOCKOUT_MS (5UL * 60UL * 1000UL)
#define SERVICE_KEY_COUNT 2

/**
 * Technician-only access on top of the normal login, because customers also hold the admin
 * account. Challenge-response, so nothing reusable is ever shown:
 *
 *   challenge = "K<n>-<firmware version>-<MAC without colons>-<8 hex random>"
 *   response  = first 4 bytes of HMAC-SHA256(secret K<n>, challenge), big-endian, mod 10^8,
 *               as 8 digits (tools/service_code.py computes it).
 *
 * Each challenge accepts one answer, right or wrong, then a new one is drawn. A correct answer
 * returns a random session token, sent back in the X-Service-Token header.
 */
class ServiceAccess {
 public:
  void begin(AsyncWebServer* server, SecurityManager* securityManager);
  /** True if the request carries a valid, unexpired service token. */
  bool isAuthorized(AsyncWebServerRequest* request);

 private:
  char _challenge[64] = {0};
  bool _hasChallenge = false;
  char _token[33] = {0};
  unsigned long _tokenIssuedMs = 0;
  bool _hasToken = false;
  uint8_t _failures = 0;
  unsigned long _lockedAtMs = 0;
  bool _locked = false;

  void handleChallenge(AsyncWebServerRequest* request);
  void handleUnlock(AsyncWebServerRequest* request, JsonVariant& json);
  void newChallenge(uint8_t keyId);
  bool isLockedOut();
  static uint32_t expectedCode(uint8_t keyId, const char* challenge);
  static uint32_t randomWord();
};

extern ServiceAccess serviceAccess;

#endif
