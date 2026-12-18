#ifndef UploadFirmwareService_h
#define UploadFirmwareService_h

#include <Arduino.h>

#ifdef ESP32
#include <Update.h>
#include <WiFi.h>
#include <AsyncTCP.h>
#elif defined(ESP8266)
#include <ESP8266WiFi.h>
#include <ESPAsyncTCP.h>
#endif

#include <ESPAsyncWebServer.h>
#include <SecurityManager.h>
#include <RestartService.h>

#define UPLOAD_FIRMWARE_PATH "/rest/uploadFirmware"
/** An upload that receives nothing for this long is treated as dead, so the device resumes its work. */
#define FIRMWARE_UPLOAD_STALL_MS 120000UL
/** How often an upload in progress reports how much it received. */
#define FIRMWARE_UPLOAD_PROGRESS_BYTES 65536UL

enum class FirmwareUploadEvent : uint8_t { STARTED, PROGRESS, SUCCEEDED, FAILED, ABORTED, STALLED };
/** Called from the network context: keep it short and do not allocate. @param error an Updater
 *  UPDATE_ERROR_* code, meaningful for FAILED only. */
typedef void (*FirmwareUploadObserver)(FirmwareUploadEvent event, uint32_t received, uint32_t expected, uint8_t error);

class UploadFirmwareService {
 public:
  UploadFirmwareService(AsyncWebServer* server, SecurityManager* securityManager);

  /** True while an authorized upload is being received. The application pauses its own work
   *  meanwhile so the upload gets the RAM and the network to itself. Only from loop(): it also ends a
   *  stalled upload, which may restart the device. */
  static bool isUploading();
  /** Same state without side effects, safe from request handlers (network context). */
  static bool uploadInProgress();
  static void setObserver(FirmwareUploadObserver observer);

 private:
  SecurityManager* _securityManager;
  void handleUpload(AsyncWebServerRequest* request,
                    const String& filename,
                    size_t index,
                    uint8_t* data,
                    size_t len,
                    bool final);
  void uploadComplete(AsyncWebServerRequest* request);
  void handleError(AsyncWebServerRequest* request, int code);
  static void handleEarlyDisconnect();
  static void notify(FirmwareUploadEvent event, uint8_t error);
  static void finish(FirmwareUploadEvent event, uint8_t error);

  static bool _uploading;
  static bool _succeeded;
  static unsigned long _lastChunkMs;
  static uint32_t _received;
  static uint32_t _expected;
  static uint32_t _nextProgress;
  static FirmwareUploadObserver _observer;
};

#endif  // end UploadFirmwareService_h
