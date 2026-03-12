#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <Arduino.h>

// Message types for state machine
enum MessageType {
  MSG_DISCOVER = 0, // Node broadcasts existence to find Host
  MSG_PAIR_REQ,     // Host tells Node: "I am your host, pair with me"
  MSG_PAIR_ACK,     // Node tells Host: "Paired successfully"
  MSG_DATA,         // Node sends sensor reading to Host
  MSG_UNPAIR        // Host tells Node: "Forget me"
};

// Fixed-size data structure sent over ESP-NOW
typedef struct struct_message {
  uint8_t msgType;         // See MessageType enum
  char deviceName[16];     // "DHT11", "LDR", "SOUND"
  float value1;            // Primary reading (Temp, Lux, dB)
  float value2;            // Secondary reading (Humidity, N/A, N/A)
} struct_message;

#endif
