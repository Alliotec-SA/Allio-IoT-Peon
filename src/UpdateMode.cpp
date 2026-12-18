#include "UpdateMode.h"
#include <AsyncJson.h>
#include <RestartService.h>
#include <UploadFirmwareService.h>

extern "C" {
#include "user_interface.h"
}

/** RTC user memory block for the request, after the diagnostics boot trail (96) and upload record
 *  (100), and clear of the core's eboot command at 128. */
#define UPDATE_MODE_RTC_BLOCK 104
#define UPDATE_MODE_RTC_MAGIC 0x0A7AFE01UL

UpdateMode updateMode;

bool UpdateMode::consumeRequest() {
  uint32_t flag = 0;
  system_rtc_mem_read(UPDATE_MODE_RTC_BLOCK, &flag, sizeof(flag));
  if (flag != UPDATE_MODE_RTC_MAGIC) {
    return false;
  }
  flag = 0;
  system_rtc_mem_write(UPDATE_MODE_RTC_BLOCK, &flag, sizeof(flag));
  return true;
}

void UpdateMode::begin(AsyncWebServer* server, SecurityManager* securityManager, bool active) {
  _active = active;
  _lastActivityMs = millis();
  server->on(UPDATE_MODE_PATH,
             HTTP_GET,
             securityManager->wrapRequest(std::bind(&UpdateMode::handleStatus, this, std::placeholders::_1),
                                          AuthenticationPredicates::IS_AUTHENTICATED));
  // Same privilege as uploading firmware.
  server->on(UPDATE_MODE_PATH,
             HTTP_POST,
             securityManager->wrapRequest(std::bind(&UpdateMode::handleEnter, this, std::placeholders::_1),
                                          AuthenticationPredicates::IS_ADMIN));
  server->on(UPDATE_MODE_PATH,
             HTTP_DELETE,
             securityManager->wrapRequest(std::bind(&UpdateMode::handleExit, this, std::placeholders::_1),
                                          AuthenticationPredicates::IS_ADMIN));
}

bool UpdateMode::isActive() const {
  return _active;
}

void UpdateMode::loop() {
  if (UploadFirmwareService::isUploading()) {
    _lastActivityMs = millis();
    return;
  }
  if (millis() - _lastActivityMs > UPDATE_MODE_IDLE_MS) {
    RestartService::restartNow();
  }
}

void UpdateMode::handleStatus(AsyncWebServerRequest* request) {
  // Room for both members and their copied keys; at 64 bytes remaining_s was silently dropped.
  AsyncJsonResponse* response = new AsyncJsonResponse(false, 128);
  JsonObject root = response->getRoot();
  root[F("active")] = _active;
  if (_active) {
    const unsigned long idle = millis() - _lastActivityMs;
    root[F("remaining_s")] = idle >= UPDATE_MODE_IDLE_MS ? 0 : (UPDATE_MODE_IDLE_MS - idle) / 1000;
  }
  response->setLength();
  request->send(response);
}

void UpdateMode::handleEnter(AsyncWebServerRequest* request) {
  if (_active) {
    request->send(200);
    return;
  }
  uint32_t flag = UPDATE_MODE_RTC_MAGIC;
  system_rtc_mem_write(UPDATE_MODE_RTC_BLOCK, &flag, sizeof(flag));
  request->onDisconnect(RestartService::restartNow);
  request->send(200);
}

void UpdateMode::handleExit(AsyncWebServerRequest* request) {
  if (!_active) {
    request->send(200);
    return;
  }
  // The flag was consumed at boot, so a plain restart comes back in normal mode.
  request->onDisconnect(RestartService::restartNow);
  request->send(200);
}
