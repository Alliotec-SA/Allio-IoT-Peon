#ifndef UPDATE_MODE_H
#define UPDATE_MODE_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <SecurityManager.h>

#define UPDATE_MODE_PATH "/rest/updateMode"
/** Update mode gives up and restarts normally after this long without an upload in progress. */
#define UPDATE_MODE_IDLE_MS (10UL * 60UL * 1000UL)

/**
 * Update mode: a boot that starts only the web framework, so a firmware upload never competes
 * with the application for RAM, the network or the loop. Requested from the web (admin), it
 * leaves a one-shot flag in RTC memory and restarts; the next boot consumes the flag, so any
 * later reset or power loss is back to normal mode and the board can never stay stuck in it.
 *
 * The application then only restores the electrifier output to its saved state: everything else
 * (LoRaWAN module, ADC, readings, HTTP, heartbeats, deep sleep, diagnostics) stays off. It
 * restarts into normal mode after UPDATE_MODE_IDLE_MS with no upload in progress, or on request.
 */
class UpdateMode {
 public:
  /** Reads and clears the one-shot request. Call early in setup(), before anything is started. */
  bool consumeRequest();
  /** @param active whether this boot runs in update mode. */
  void begin(AsyncWebServer* server, SecurityManager* securityManager, bool active);
  bool isActive() const;
  /** Only in update mode, from loop(): leaves it once idle for UPDATE_MODE_IDLE_MS. */
  void loop();

 private:
  bool _active = false;
  unsigned long _lastActivityMs = 0;

  void handleStatus(AsyncWebServerRequest* request);
  void handleEnter(AsyncWebServerRequest* request);
  void handleExit(AsyncWebServerRequest* request);
};

extern UpdateMode updateMode;

#endif
