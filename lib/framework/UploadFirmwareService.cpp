#include <UploadFirmwareService.h>

bool UploadFirmwareService::_uploading = false;
bool UploadFirmwareService::_succeeded = false;
unsigned long UploadFirmwareService::_lastChunkMs = 0;
uint32_t UploadFirmwareService::_received = 0;
uint32_t UploadFirmwareService::_expected = 0;
uint32_t UploadFirmwareService::_nextProgress = 0;
FirmwareUploadObserver UploadFirmwareService::_observer = nullptr;

UploadFirmwareService::UploadFirmwareService(AsyncWebServer* server, SecurityManager* securityManager) :
    _securityManager(securityManager) {
  server->on(UPLOAD_FIRMWARE_PATH,
             HTTP_POST,
             std::bind(&UploadFirmwareService::uploadComplete, this, std::placeholders::_1),
             std::bind(&UploadFirmwareService::handleUpload,
                       this,
                       std::placeholders::_1,
                       std::placeholders::_2,
                       std::placeholders::_3,
                       std::placeholders::_4,
                       std::placeholders::_5,
                       std::placeholders::_6));
#ifdef ESP8266
  Update.runAsync(true);
#endif
}

void UploadFirmwareService::setObserver(FirmwareUploadObserver observer) {
  _observer = observer;
}

bool UploadFirmwareService::uploadInProgress() {
  return _uploading;
}

bool UploadFirmwareService::isUploading() {
  if (_uploading && millis() - _lastChunkMs > FIRMWARE_UPLOAD_STALL_MS) {
    if (_succeeded) {
      // The new image is complete and verified but the client never hung up to trigger the
      // restart: restarting is what installs it.
      RestartService::restartNow();
    }
    finish(FirmwareUploadEvent::STALLED, 0);
  }
  return _uploading;
}

void UploadFirmwareService::notify(FirmwareUploadEvent event, uint8_t error) {
  if (_observer) {
    _observer(event, _received, _expected, error);
  }
}

void UploadFirmwareService::finish(FirmwareUploadEvent event, uint8_t error) {
  if (!_uploading) {
    return;
  }
  _uploading = false;
  notify(event, error);
}

void UploadFirmwareService::handleUpload(AsyncWebServerRequest* request,
                                         const String& filename,
                                         size_t index,
                                         uint8_t* data,
                                         size_t len,
                                         bool final) {
  if (!index) {
    Authentication authentication = _securityManager->authenticateRequest(request);
    if (AuthenticationPredicates::IS_ADMIN(authentication)) {
      _uploading = true;
      _succeeded = false;
      _lastChunkMs = millis();
      _received = 0;
      _expected = request->contentLength();
      _nextProgress = FIRMWARE_UPLOAD_PROGRESS_BYTES;
      notify(FirmwareUploadEvent::STARTED, 0);
      if (Update.begin(request->contentLength())) {
        // success, let's make sure we end the update if the client hangs up
        request->onDisconnect(UploadFirmwareService::handleEarlyDisconnect);
      } else {
        // failed to begin, send an error response
        Update.printError(SerialDebug);
        finish(FirmwareUploadEvent::FAILED, Update.getError());
        handleError(request, 500);
      }
    } else {
      // send the forbidden response
      handleError(request, 403);
    }
  }

  // if we haven't delt with an error, continue with the update
  if (!request->_tempObject) {
    _lastChunkMs = millis();
    if (Update.write(data, len) != len) {
      Update.printError(SerialDebug);
      finish(FirmwareUploadEvent::FAILED, Update.getError());
      handleError(request, 500);
      return;
    }
    _received += len;
    if (_received >= _nextProgress) {
      _nextProgress += FIRMWARE_UPLOAD_PROGRESS_BYTES;
      notify(FirmwareUploadEvent::PROGRESS, 0);
    }
    if (final) {
      if (!Update.end(true)) {
        Update.printError(SerialDebug);
        finish(FirmwareUploadEvent::FAILED, Update.getError());
        handleError(request, 500);
      } else {
        // Stays "uploading" until the restart, so the application does not resume in between.
        _succeeded = true;
        notify(FirmwareUploadEvent::SUCCEEDED, 0);
      }
    }
  }
}

void UploadFirmwareService::uploadComplete(AsyncWebServerRequest* request) {
  // if no error, send the success response
  if (!request->_tempObject) {
    request->onDisconnect(RestartService::restartNow);
    AsyncWebServerResponse* response = request->beginResponse(200);
    request->send(response);
  }
}

void UploadFirmwareService::handleError(AsyncWebServerRequest* request, int code) {
  // if we have had an error already, do nothing
  if (request->_tempObject) {
    return;
  }
  // send the error code to the client and record the error code in the temp object
  request->_tempObject = new int(code);
  AsyncWebServerResponse* response = request->beginResponse(code);
  request->send(response);
}

void UploadFirmwareService::handleEarlyDisconnect() {
#ifdef ESP32
  Update.abort();
#elif defined(ESP8266)
  Update.end();
#endif
  finish(FirmwareUploadEvent::ABORTED, 0);
}
