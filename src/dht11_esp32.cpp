#include <Arduino.h>
#include <DHT.h>
#include <WiFi.h>
#include <esp_now.h>
#include <Preferences.h>
#include "protocol.h"

#define DHTPIN 4
#define DHTTYPE DHT11

DHT dht(DHTPIN, DHTTYPE);
const char* DEVICE_NAME = "DHT11 Sensor";

Preferences preferences;
uint8_t hostMac[6];
bool isPaired = false;
uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

void setupEspNowPeer(const uint8_t* mac) {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, mac, 6);
  peerInfo.channel = 0;  
  peerInfo.encrypt = false;
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_add_peer(&peerInfo);
  }
}

void OnDataRecv(const uint8_t * mac, const uint8_t *incomingData, int len) {
  if (len != sizeof(struct_message)) return;
  struct_message msg;
  memcpy(&msg, incomingData, sizeof(msg));

  if (msg.msgType == MSG_PAIR_REQ) {
    Serial.println("Pairing request received!");
    memcpy(hostMac, mac, 6);
    preferences.putBytes("hostMac", hostMac, 6);
    preferences.putBool("isPaired", true);
    isPaired = true;

    setupEspNowPeer(hostMac);

    struct_message ackMsg;
    memset(&ackMsg, 0, sizeof(ackMsg));
    ackMsg.msgType = MSG_PAIR_ACK;
    strcpy(ackMsg.deviceName, DEVICE_NAME);
    esp_now_send(hostMac, (uint8_t *) &ackMsg, sizeof(ackMsg));
    Serial.println("Paired/Re-paired to Host.");
  }
  else if (msg.msgType == MSG_UNPAIR && isPaired) {
    if (memcmp(mac, hostMac, 6) == 0) {
      Serial.println("Unpair request received. Forgetting host.");
      preferences.remove("hostMac");
      preferences.putBool("isPaired", false);
      isPaired = false;
      esp_now_del_peer(hostMac);
    }
  }
}

void setup() {
  Serial.begin(115200);
  dht.begin();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }
  
  esp_now_register_recv_cb(OnDataRecv);

  preferences.begin("espnow", false);
  isPaired = preferences.getBool("isPaired", false);

  setupEspNowPeer(broadcastAddress); 

  if (isPaired) {
    preferences.getBytes("hostMac", hostMac, 6);
    setupEspNowPeer(hostMac);
    Serial.println("Loaded Host MAC from memory. Ready to send data.");
  } else {
    Serial.println("Not paired. Broadcasting discovery...");
  }
}

void loop() {
  struct_message msg;
  strcpy(msg.deviceName, DEVICE_NAME);

  if (!isPaired) {
    msg.msgType = MSG_DISCOVER;
    msg.value1 = 0;
    msg.value2 = 0;
    esp_now_send(broadcastAddress, (uint8_t *) &msg, sizeof(msg));
    Serial.println("Broadcasting DISCOVER...");
    delay(2000);
  } else {
    float h = dht.readHumidity();
    float t = dht.readTemperature(); 

    if (!isnan(h) && !isnan(t)) {
      msg.msgType = MSG_DATA;
      msg.value1 = t; // Temp
      msg.value2 = h; // Humidity
      
      esp_now_send(hostMac, (uint8_t *) &msg, sizeof(msg));
      Serial.print("Sent Data - Temp: ");
      Serial.print(t);
      Serial.print("C, Humidity: ");
      Serial.println(h);
    }
    delay(2000); // DHT11 needs ~2s
  }
}
