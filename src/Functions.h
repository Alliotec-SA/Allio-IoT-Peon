#ifndef Fuctions_H
#define Fuctions_H
#include "Settings.h"
#include "LoraWan.h"
#include <ESP8266React.h>
#include <DeviceLoRaWanSettingsService.h>
#include <DeviceStateService.h>
#include <DeviceSettingsService.h>


extern LoraWan lorawan; 
extern ESP8266React esp8266React;
extern DeviceLoRaWanSettingsService deviceLoRaWanSettingsService;
extern DeviceSettingsService deviceSettingsService;

extern DeviceStateService deviceStateService;
extern boolean isElectrifierTurnedOn;

float getVoltage(uint8_t channel);

float getSignalVp(float voltage);

float getOwnBatteryVoltage();
float getBatteryVoltage();
uint8_t getBatteryPercent(float volts);
float getSolarPannelVoltage();
bool hasClientConnected();
void testBoardVoltageElement(Stream &port);
void sendLoRaWanCommandACK(uint8_t command, boolean executionCommandDone);
void ackCommandOnActiveChannels(const String &httpAction, uint8_t loraCmd, boolean executionCommandDone, const String &httpResponse);
/** @return true only if the module reported the uplink as sent, so the caller can retry. */
bool sendLoRaWan(float battery_voltage, float battery_percentage, float panel_voltage, float pulse_voltage, unsigned long pulse_time, float battery_alliotec, uint8_t readSecuence);
/** False when the module is not answering, so the caller skips the uplink instead of blocking on
 *  it. Joins only in OTAA; ABP has nothing to join. */
bool ensureLoRaWanReadyToSend();
/** Hardware-resets the LoRaWAN module and restores its configuration. @return true if it answers. */
bool recoverLoRaWanModule();
/** Reads the module firmware version (AT+VER=?) into the diagnostics. */
void captureLoRaModuleVersion();
uint16_t calcCRC(const uint8_t *buf, uint8_t len);
void bytesToHexString(const uint8_t* data, size_t len, char* outHex, size_t outLen);
void goToSleep(unsigned long t0);
void resetWifiSettings();
void setupLoRaWan();
void applyLoRaWanFlashConfig();
bool syncLoRaWanFromFlash();
/** Copies what the last syncLoRaWanFromFlash() found (first unreadable field, its reply, rewritten
 *  parameters) and clears it for the next one. */
void takeLoRaSyncReport(char *failedField, size_t fieldLen, char *failedResponse, size_t responseLen,
                        char *mismatches, size_t mismatchesLen);
struct ElectrifierAckContext {
  const char *httpAction;
  uint8_t loraCmd;
  boolean success;
  const char *response;
};

void turnOnElectrifier(boolean state, boolean *isTurnedOn, DeviceStateService *deviceStateService, const ElectrifierAckContext *ack = nullptr);

/** @return true only on HTTP 200, so the caller can retry. */
bool sendHttpPostJson(String tag, String host, String path, String token, String devEUI, String json);
bool sendDeviceDataByHttp(String host, String path, String token, String devEUI, float battery_voltage, float battery_percentage, float panel_voltage, float pulse_voltage, unsigned long pulse_time, float battery_alliotec, uint8_t readSecuence, boolean isElectrifierTurnedOn);
void ackCommandPost(String host, String path, String token, String devEUI, String command, boolean executionCommandDone, String response);
bool getCommandsByHTTP(String host, String path, String token, String devEUI, void (*callback)(const String&));
void requestCommandsOverHTTP();
void callbackForHttpCommands(const String& command);
void LoRaWanExecuteDownloadedCommands(LoRaWanDownlinkContext* ctx);
bool LoRaWanValidateAllDownloadedCommands(const LoRaWanDownlinkContext* ctx);
bool LoRaWanParseDownlink(const String& payloadHex, LoRaWanDownlinkContext* ctx);
uint8_t hexToU8(const String& hex);
void processReceivedLoRaWanCommand(const String &line);


#endif