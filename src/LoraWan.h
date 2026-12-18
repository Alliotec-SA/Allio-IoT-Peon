#ifndef LORA_WAN_H
#define LORA_WAN_H

#include <Arduino.h>
#include "Settings.h"  // define LORAWAN_RESPONSE_BUFFER aquí

//Doc for commands https://docs.rakwireless.com/product-categories/software-apis-and-libraries/rui3/at-command-manual/#lorawan-joining-and-sending

typedef void (*LoraWanRxLineHandler)(const String &line);

class LoraWan {
  public:
    LoraWan(HardwareSerial &serial);
    void begin(unsigned long baud = 9600);
    void enableATMode();

    void setRxLineHandler(LoraWanRxLineHandler handler);
    /** Lee serial, encola +EVT:RX_* y despacha cola. true si procesó al menos un RX. */
    bool poll();
    void processRxQueue();

    bool setATM();

    // Bajo consumo
    bool sleep(unsigned long ms);
    bool setLowPowerMode(bool enabled);
    bool setLowPowerLevel(uint8_t level); // 1 o 2

    //TX
    bool setClassMode(char mode); // 'A', 'B' o 'C'

    // OTAA
    bool setDevEUI(const char *eui);
    bool setAppEUI(const char *eui);
    bool setAppKey(const char *key);

    // ABP
    bool setDevAddr(const char *addr);
    bool setNwkSKey(const char *key);
    bool setAppSKey(const char *key);
    bool setNetID(const char *id);

    // Join y modo
    bool setJoinMode(bool otaa);
    bool join(uint8_t attempts = 8, uint8_t interval = 10, bool autoJoin = false);
    bool isJoined();

    // Perfil radio
    bool setBand(uint8_t band);
    bool setChannelMask(const char *maskHex);
    bool setDataRate(uint8_t dr);
    bool setRx2Dr(uint8_t dr);
    bool setRx2Freq(uint32_t freqHz);
    bool setAdr(bool enabled);
    bool setConfirmMode(bool enabled);

    // Salud del módulo
    /** Pulses the hardware reset line. The caller must wait for the module to boot. */
    void hardReset();
    /** Sends a bare "AT"; true if the module answered OK. */
    bool ping();
    /** True once LORAWAN_NO_RESPONSE_THRESHOLD commands in a row got no byte back at all: the
     *  module is hung or its UART is dead, as opposed to busy or rejecting (which still answer). */
    bool isUnresponsive() const;
    uint8_t consecutiveNoResponse() const;
    /** Uplinks the module confirmed (TX_DONE / OK) since boot. */
    uint32_t uplinkOkCount() const;

    // Envío y recepción
    bool sendHeartbeat();
    bool send(uint8_t port, const char *hexPayload, bool confirmed = false);
    int getLastConfirmStatus();
    bool getLastReceived(char *output, size_t maxLen);

    // Getters
    bool getDevEUI(char *out, size_t len);
    bool getAppEUI(char *out, size_t len);
    bool getAppKey(char *out, size_t len);
    bool getDevAddr(char *out, size_t len);
    bool getAppSKey(char *out, size_t len);
    bool getNwkSKey(char *out, size_t len);
    bool getNetID(char *out, size_t len);
    bool getJoinMode(char *out, size_t len);
    bool getJoinStatus(char *out, size_t len);
    bool getConfirmStatus(char *out, size_t len);
    bool getLowPowerMode(char *out, size_t len);
    bool getLowPowerLevel(char *out, size_t len);
    bool getClassMode(char *out, size_t len);
    bool getBand(char *out, size_t len);
    bool getChannelMask(char *out, size_t len);
    bool getDataRate(char *out, size_t len);
    /** Raw reply to AT+VER=?, e.g. "AT+VER=RUI_4.1.0_RAK3172-E" followed by OK. */
    bool getVersion(char *out, size_t len);
    bool getRx2Dr(char *out, size_t len);
    bool getRx2Freq(char *out, size_t len);
    bool getAdr(char *out, size_t len);
    bool getConfirmMode(char *out, size_t len);

  private:
    HardwareSerial *_serial;
    LoraWanRxLineHandler _rxHandler;
    bool _processingRx;
    uint8_t _rxQueueCount;
    String _rxQueue[LORAWAN_RX_QUEUE_DEPTH];
    String _lineBuffer;
    uint8_t _consecutiveNoResponse;
    uint32_t _uplinkOkCount;
    /** Every byte read from the module and every +EVT:RX_ line, for uplink timing diagnostics. */
    uint32_t _ingestedBytes = 0;
    uint32_t _rxEvents = 0;
    unsigned long _lastRxEventMs = 0;

    /** Tracks whether the module said anything back to the last command. */
    void noteResponse(size_t bytesReceived);
    /** "AT_" is matched before the rest of the error arrives: reads on to the end of that line
     *  (bounded by LORAWAN_ERROR_LINE_MS) so diagnostics see which error it was. */
    void completeErrorLine(char *response, size_t &length, size_t capacity);

    bool sendCommand(const char *cmd);
    bool sendCommand(const char *cmd, const char *expected);
    bool sendCommand(const char *cmd, const char *expected, uint16_t timeout);
    bool sendUplink(const char *cmd, bool confirmed, uint16_t timeout);
    bool getResponse(const char *cmd, char *response, size_t maxLen, uint16_t timeout = 1000);
    void flushInput();
    void drainPendingSerial();
    /** "AT" until the module answers OK, up to LORAWAN_HANDSHAKE_TRIES; records the outcome. */
    bool handshake();
    /** Handshake (except for "AT" itself), then sends cmd. */
    void writeCommand(const char *cmd);
    bool _lastUplinkNotFound = false;
    void feedSerial();
    void ingestSerialByte(char c);
    void enqueueRxLine(const String &line);
};

#endif
