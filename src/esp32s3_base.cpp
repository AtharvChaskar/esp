#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include "protocol.h"

  #include <HTTPClient.h>
  #include <Update.h>

  // --- AP Credentials ---
  const char* AP_SSID = "ESP_Dashboard";
  const char* UPDATE_URL = "https://github.com/AtharvChaskar/intern_project/releases/latest/download/firmware.bin"; 

  AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
Preferences prefs;

// --- Device Management ---
struct DeviceNode {
  char macStr[18];
  uint8_t mac[6];
  char name[16];
  bool isPaired;
  float val1;
  float val2;
  unsigned long lastSeen;
};

DeviceNode devices[10];
int deviceCount = 0;

String macToStr(const uint8_t* mac) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

void hexStrToMac(const char* macStr, uint8_t* mac) {
  sscanf(macStr, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]);
}

int findDevice(const char* macStr) {
  for(int i=0; i<deviceCount; i++) {
    if(strcmp(devices[i].macStr, macStr) == 0) return i;
  }
  return -1;
}

// Save paired devices to memory
void savePairings() {
  prefs.begin("host", false);
  prefs.clear(); // clear old
  int pairedCount = 0;
  for(int i=0; i<deviceCount; i++) {
    if(devices[i].isPaired) {
      String key = "mac" + String(pairedCount);
      String val = String(devices[i].macStr) + "|" + String(devices[i].name);
      prefs.putString(key.c_str(), val);
      pairedCount++;
    }
  }
  prefs.putInt("count", pairedCount);
  prefs.end();
}

// Load paired devices on startup
void loadPairings() {
  prefs.begin("host", false);
  int count = prefs.getInt("count", 0);
  for(int i=0; i<count; i++) {
    String key = "mac" + String(i);
    String val = prefs.getString(key.c_str(), "");
    if(val.length() > 0 && deviceCount < 10) {
      int split = val.indexOf('|');
      String macStr = val.substring(0, split);
      String name = val.substring(split + 1);
      
      strcpy(devices[deviceCount].macStr, macStr.c_str());
      hexStrToMac(macStr.c_str(), devices[deviceCount].mac);
      strcpy(devices[deviceCount].name, name.c_str());
      devices[deviceCount].isPaired = true;
      devices[deviceCount].val1 = 0;
      devices[deviceCount].val2 = 0;
      
      // Register ESP-NOW peer
      esp_now_peer_info_t peerInfo = {};
      memcpy(peerInfo.peer_addr, devices[deviceCount].mac, 6);
      peerInfo.channel = 0;  
      peerInfo.encrypt = false;
      if (!esp_now_is_peer_exist(devices[deviceCount].mac)) {
        esp_now_add_peer(&peerInfo);
      }
      
      deviceCount++;
    }
  }
  prefs.end();
}

// --- WebSocket Broadcast ---
void broadcastUpdate() {
  JsonDocument doc;
  doc["type"] = "update";
  JsonObject devs = doc["devices"].to<JsonObject>();
  
  unsigned long now = millis();
  for(int i=0; i<deviceCount; i++) {
    // Only send if seen recently (e.g., last 30 seconds) or if paired
    if(devices[i].isPaired || (now - devices[i].lastSeen < 30000)) {
      JsonObject d = devs[devices[i].macStr].to<JsonObject>();
      d["name"] = devices[i].name;
      d["isPaired"] = devices[i].isPaired;
      d["val1"] = devices[i].val1;
      d["val2"] = devices[i].val2;
      d["lastSeen"] = devices[i].lastSeen;
      d["now"] = now; // Send current host time for sync
    }
  }
  
  String output;
  serializeJson(doc, output);
  ws.textAll(output);
}

// --- ESP-NOW Receive Callback ---
void OnDataRecv(const uint8_t * mac, const uint8_t *incomingData, int len) {
  if (len != sizeof(struct_message)) return;
  struct_message msg;
  memcpy(&msg, incomingData, sizeof(msg));
  
  String macStr = macToStr(mac);
  int idx = findDevice(macStr.c_str());
  
  if(idx == -1 && deviceCount < 10) {
    // New device discovered
    idx = deviceCount++;
    strcpy(devices[idx].macStr, macStr.c_str());
    memcpy(devices[idx].mac, mac, 6);
    devices[idx].isPaired = false;
    devices[idx].val1 = 0;
    devices[idx].val2 = 0;
  }
  
  if(idx != -1) {
    strcpy(devices[idx].name, msg.deviceName);
    devices[idx].lastSeen = millis();
    
    if(msg.msgType == MSG_DATA && devices[idx].isPaired) {
      devices[idx].val1 = msg.value1;
      devices[idx].val2 = msg.value2;
    }
    else if(msg.msgType == MSG_PAIR_ACK) {
      devices[idx].isPaired = true;
      savePairings();
    }
  }
  // We trigger update in loop to avoid crashing in callback
}

// --- WebSocket Events (Commands from UI) ---
void handleWebSocketMessage(void *arg, uint8_t *data, size_t len) {
  AwsFrameInfo *info = (AwsFrameInfo*)arg;
  if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
    data[len] = 0;
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, (char*)data);
    if (!error) {
      const char* cmd = doc["cmd"];
      
      if(strcmp(cmd, "get_wifi_status") == 0) {
        JsonDocument res;
        res["type"] = "wifi_status";
        res["connected"] = (WiFi.status() == WL_CONNECTED);
        res["ssid"] = WiFi.SSID();
        String out;
        serializeJson(res, out);
        ws.textAll(out);
        return;
      }
      
      if(strcmp(cmd, "wifi_connect") == 0) {
        WiFi.begin(doc["ssid"].as<const char*>(), doc["pass"].as<const char*>());
        return; 
      }

      if(strcmp(cmd, "start_ota") == 0) {
        if (WiFi.status() == WL_CONNECTED) {
          HTTPClient http;
          http.begin(UPDATE_URL);
          int httpCode = http.GET();
          if (httpCode == HTTP_CODE_OK) {
            int contentLength = http.getSize();
            if (Update.begin(contentLength)) {
              WiFiClient * client = http.getStreamPtr();
              size_t written = Update.writeStream(*client);
              if (written == contentLength) {
                if (Update.end()) ESP.restart();
              }
            }
          }
          http.end();
        }
        return;
      }
      
      const char* macStr = doc["mac"];
      int idx = findDevice(macStr);
      
      if(idx != -1) {
        if(strcmp(cmd, "pair") == 0) {
          struct_message pReq;
          memset(&pReq, 0, sizeof(pReq));
          pReq.msgType = MSG_PAIR_REQ;
          strcpy(pReq.deviceName, "Hub");
          
          esp_now_peer_info_t peerInfo = {};
          memcpy(peerInfo.peer_addr, devices[idx].mac, 6);
          peerInfo.channel = 0;
          peerInfo.encrypt = false;
          peerInfo.ifidx = WIFI_IF_STA;
          
          if (!esp_now_is_peer_exist(devices[idx].mac)) {
            esp_now_add_peer(&peerInfo);
          }
          
          esp_now_send(devices[idx].mac, (uint8_t *) &pReq, sizeof(pReq));
        }
        else if(strcmp(cmd, "unpair") == 0) {
          struct_message uReq;
          memset(&uReq, 0, sizeof(uReq));
          uReq.msgType = MSG_UNPAIR;
          esp_now_send(devices[idx].mac, (uint8_t *) &uReq, sizeof(uReq));
          
          devices[idx].isPaired = false;
          savePairings();
          esp_now_del_peer(devices[idx].mac);
        }
      }
    }
  }
}

void onEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type,
             void *arg, uint8_t *data, size_t len) {
  if(type == WS_EVT_DATA) handleWebSocketMessage(arg, data, len);
}

// --- HTML Dashboard ---
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sensor Hub Pro</title>
<style>
  :root { --bg: #f8fafc; --side: #0f172a; --side-hover: #1e293b; --text: #334155; --accent: #3b82f6; --danger: #ef4444; --success: #22c55e; --warning: #f59e0b; }
  body { font-family: 'Inter', -apple-system, sans-serif; background: var(--bg); margin: 0; display: flex; height: 100vh; color: var(--text); overflow: hidden; }
  
  /* Sidebar */
  #sidebar { width: 320px; background: var(--side); color: white; display: flex; flex-direction: column; box-shadow: 4px 0 24px rgba(0,0,0,0.1); z-index: 10; }
  #sidebar h2 { margin: 0; padding: 30px 20px; font-size: 0.9rem; font-weight: 800; text-transform: uppercase; letter-spacing: 2px; color: #94a3b8; border-bottom: 1px solid rgba(255,255,255,0.05); }
  
  .device-list { flex-grow: 1; overflow-y: auto; padding: 20px; }
  .device-item { background: rgba(255,255,255,0.03); margin-bottom: 12px; padding: 16px; border-radius: 12px; cursor: pointer; transition: all 0.2s cubic-bezier(0.4, 0, 0.2, 1); border: 1px solid rgba(255,255,255,0.05); position: relative; }
  .device-item:hover { background: rgba(255,255,255,0.08); transform: translateY(-2px); }
  .device-item.active { background: rgba(59, 130, 246, 0.1); border-color: var(--accent); box-shadow: 0 0 20px rgba(59, 130, 246, 0.2); }
  .device-item.active::before { content: ''; position: absolute; left: 0; top: 20%; bottom: 20%; width: 4px; background: var(--accent); border-radius: 0 4px 4px 0; }
  
  .device-header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 6px; }
  .device-name { font-weight: 600; font-size: 1rem; color: #f1f5f9; }
  .status-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; margin-right: 6px; }
  .status-online { background: var(--success); box-shadow: 0 0 8px var(--success); }
  .status-offline { background: #64748b; }
  
  .btn { padding: 6px 14px; border: none; border-radius: 8px; cursor: pointer; font-size: 0.75rem; font-weight: 700; transition: 0.2s; }
  .btn-pair { background: var(--accent); color: white; }
  .btn-forget { background: transparent; color: #94a3b8; border: 1px solid rgba(255,255,255,0.1); }
  .btn-forget:hover { color: var(--danger); border-color: var(--danger); }
  .mac-addr { font-size: 0.7rem; color: #64748b; font-family: 'JetBrains Mono', monospace; }

  /* Main Content */
  #main { flex-grow: 1; display: flex; align-items: center; justify-content: center; padding: 40px; position: relative; background-image: radial-gradient(#e2e8f0 1px, transparent 1px); background-size: 32px 32px; }
  
  .dashboard-card { background: white; padding: 60px; border-radius: 32px; box-shadow: 0 25px 50px -12px rgba(0,0,0,0.08); text-align: center; width: 100%; max-width: 600px; transform: translateY(0); transition: all 0.4s cubic-bezier(0.175, 0.885, 0.32, 1.275); border: 1px solid #f1f5f9; }
  .dashboard-card.show { display: block !important; animation: slideUp 0.5s ease; }
  
  @keyframes slideUp { from { opacity: 0; transform: translateY(20px); } to { opacity: 1; transform: translateY(0); } }

  .dash-meta { color: #94a3b8; text-transform: uppercase; font-size: 0.8rem; font-weight: 700; letter-spacing: 1.5px; margin-bottom: 10px; }
  .dashboard-card h1 { margin: 0; color: var(--side); font-size: 2.8rem; font-weight: 800; }
  .reading-container { margin: 40px 0; }
  .reading { font-size: 5rem; font-weight: 900; color: var(--side); line-height: 1; letter-spacing: -2px; }
  .unit { font-size: 1.5rem; color: var(--accent); vertical-align: super; margin-left: 5px; }
  .secondary-reading { font-size: 1.25rem; color: #64748b; font-weight: 500; margin-top: 15px; padding: 10px 20px; background: #f8fafc; border-radius: 12px; display: inline-block; }
  
  .empty-state { text-align: center; color: #94a3b8; }
  .empty-state svg { width: 80px; height: 80px; margin-bottom: 24px; stroke: #e2e8f0; }

  /* Modal Style */
  .modal { display: none; position: fixed; z-index: 1000; left: 0; top: 0; width: 100%; height: 100%; background: rgba(15, 23, 42, 0.8); backdrop-filter: blur(8px); align-items: center; justify-content: center; }
  .modal-content { background: white; padding: 40px; border-radius: 24px; width: 90%; max-width: 450px; text-align: center; box-shadow: 0 25px 50px -12px rgba(0,0,0,0.5); border: 1px solid #f1f5f9; }
  .modal-content h3 { margin-top: 0; font-size: 1.5rem; color: var(--side); }
  .modal-content input { width: 100%; padding: 12px; margin: 10px 0; border: 1px solid #e2e8f0; border-radius: 10px; font-size: 1rem; box-sizing: border-box; }
  .btn-full { width: 100%; padding: 14px; margin-top: 20px; font-size: 1rem; }
  .close-btn { position: absolute; top: 20px; right: 20px; color: white; font-size: 2rem; cursor: pointer; border: none; background: none; }
</style>
</head>
<body>

<div id="sidebar">
  <div style="display:flex; justify-content:space-between; align-items:center; border-bottom: 1px solid rgba(255,255,255,0.05);">
    <h2>Connections</h2>
    <button class="btn btn-pair" style="margin-right:20px; background:var(--warning)" onclick="openUpdateModal()">Update</button>
  </div>
  <div class="device-list" id="deviceList"></div>
</div>

<div id="main">
  <div id="emptyState" class="empty-state">
    <svg fill="none" stroke="currentColor" viewBox="0 0 24 24" xmlns="http://www.w3.org/2000/svg"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="1.5" d="M9.75 17L9 20l-1 1h8l-1-1-.75-3M3 13h18M5 17h14a2 2 0 002-2V5a2 2 0 00-2-2H5a2 2 0 00-2 2v10a2 2 0 002 2z"></path></svg>
    <div style="font-size: 1.1rem; font-weight: 500;">Select a paired device to view data</div>
  </div>
  
  <div id="dashboard" class="dashboard-card" style="display:none">
    <div class="dash-meta" id="dashType">Sensor Node</div>
    <h1 id="dashTitle">--</h1>
    <div class="reading-container">
      <div class="reading"><span id="dashVal1">--</span><span class="unit" id="dashUnit"></span></div>
      <div id="dashVal2Cont" style="display:none">
        <div class="secondary-reading" id="dashVal2">--</div>
      </div>
    </div>
    <div id="dashStatus" style="font-weight:700; font-size:0.8rem;"></div>
  </div>
</div>

<div id="updateModal" class="modal">
  <button class="close-btn" onclick="closeUpdateModal()">×</button>
  <div class="modal-content">
    <div id="wifiSetup" style="display:none">
      <h3>WiFi Connection Required</h3>
      <p style="color:#64748b">Please connect to a local WiFi to check for updates.</p>
      <input type="text" id="wifiSsid" placeholder="WiFi SSID">
      <input type="password" id="wifiPass" placeholder="Password">
      <button class="btn btn-pair btn-full" onclick="connectWifi()">Connect</button>
    </div>
    <div id="updateReady" style="display:none">
      <h3>System Update Available</h3>
      <p style="color:#64748b">Connected to: <b id="connectedSsid">--</b></p>
      <p style="color:#64748b; font-size: 0.8rem;">Update Source: github.com/AtharvChaskar/intern_project</p>
      <button class="btn btn-pair btn-full" onclick="startOta()">Install Update Now</button>
    </div>
    <div id="updateProgress" style="display:none">
      <h3>Updating...</h3>
      <p>Please do not turn off the device.</p>
    </div>
  </div>
</div>

<script>
  let socket;
  let devices = {};
  let activeMac = null;

  function initWebSocket() {
    socket = new WebSocket('ws://' + window.location.hostname + '/ws');
    socket.onmessage = function(event) {
      let data = JSON.parse(event.data);
      if(data.type === "update") {
        devices = data.devices;
        renderSidebar();
        updateDashboard();
      }
      else if(data.type === "wifi_status") {
        const modal = document.getElementById('updateModal');
        const setup = document.getElementById('wifiSetup');
        const ready = document.getElementById('updateReady');
        
        if(data.connected) {
          setup.style.display = 'none';
          ready.style.display = 'block';
          document.getElementById('connectedSsid').innerText = data.ssid;
        } else {
          setup.style.display = 'block';
          ready.style.display = 'none';
        }
      }
    };
    socket.onclose = function() { setTimeout(initWebSocket, 2000); };
  }
  initWebSocket();

  function openUpdateModal() {
    document.getElementById('updateModal').style.display = 'flex';
    socket.send(JSON.stringify({cmd: 'get_wifi_status'}));
  }

  function closeUpdateModal() {
    document.getElementById('updateModal').style.display = 'none';
  }

  function connectWifi() {
    let s = document.getElementById('wifiSsid').value;
    let p = document.getElementById('wifiPass').value;
    socket.send(JSON.stringify({cmd: 'wifi_connect', ssid: s, pass: p}));
  }

  function startOta() {
    document.getElementById('updateReady').style.display = 'none';
    document.getElementById('updateProgress').style.display = 'block';
    socket.send(JSON.stringify({cmd: 'start_ota'}));
  }

  function sendCmd(cmd, mac) {
    socket.send(JSON.stringify({cmd: cmd, mac: mac}));
    if(cmd === 'unpair' && activeMac === mac) activeMac = null;
  }

  function selectDevice(mac) {
    if(devices[mac] && devices[mac].isPaired) {
      activeMac = mac;
      renderSidebar();
      updateDashboard();
    }
  }

  function renderSidebar() {
    let html = '';
    
    // Sort devices: Paired first, then by name
    let sortedKeys = Object.keys(devices).sort((a,b) => {
      if(devices[a].isPaired !== devices[b].isPaired) return devices[b].isPaired - devices[a].isPaired;
      return devices[a].name.localeCompare(devices[b].name);
    });

    for(let mac of sortedKeys) {
      let d = devices[mac];
      // Online if seen in last 12 seconds relative to host time
      let isOnline = (d.lastSeen && (d.now - d.lastSeen < 12000)); 
      let activeClass = (mac === activeMac) ? 'active' : '';
      let statusClass = isOnline ? 'status-online' : 'status-offline';
      
      html += `<div class="device-item ${activeClass}" onclick="selectDevice('${mac}')">
                 <div class="device-header">
                   <span class="device-name">
                     <span class="status-dot ${statusClass}"></span>
                     ${d.name}
                   </span>`;
      
      if(d.isPaired) {
        html += `<button class="btn btn-forget" onclick="event.stopPropagation(); sendCmd('unpair', '${mac}')">Forget</button>`;
      } else {
        html += `<button class="btn btn-pair" onclick="event.stopPropagation(); sendCmd('pair', '${mac}')">Pair</button>`;
      }
      
      html += `</div><div class="mac-addr">${mac}</div></div>`;
    }
    document.getElementById('deviceList').innerHTML = html;
  }

  function updateDashboard() {
    const dash = document.getElementById('dashboard');
    const empty = document.getElementById('emptyState');
    
    if(!activeMac || !devices[activeMac] || !devices[activeMac].isPaired) {
      dash.style.display = 'none';
      dash.classList.remove('show');
      empty.style.display = 'block';
      return;
    }
    
    let d = devices[activeMac];
    let isOnline = (d.lastSeen && (d.now - d.lastSeen < 12000));

    empty.style.display = 'none';
    dash.style.display = 'block';
    dash.classList.add('show');
    
    document.getElementById('dashTitle').innerText = d.name;
    document.getElementById('dashStatus').innerText = isOnline ? "ONLINE" : "OFFLINE";
    document.getElementById('dashStatus').style.color = isOnline ? "var(--success)" : "var(--danger)";
    
    let v1 = d.val1.toFixed(1);
    let v2 = d.val2.toFixed(1);
    
    let v2Cont = document.getElementById('dashVal2Cont');
    let unit = document.getElementById('dashUnit');
    
    if(d.name.includes("DHT")) {
      document.getElementById('dashType').innerText = "Climate Sensor";
      document.getElementById('dashVal1').innerText = v1;
      unit.innerText = "°C";
      v2Cont.style.display = "block";
      document.getElementById('dashVal2').innerText = "Humidity: " + v2 + "%";
    } else if(d.name.includes("LDR")) {
      document.getElementById('dashType').innerText = "Light Sensor";
      document.getElementById('dashVal1').innerText = v1;
      unit.innerText = "%";
      v2Cont.style.display = "block";
      document.getElementById('dashVal2').innerText = "Brightness Level";
    } else if(d.name.includes("Sound")) {
      document.getElementById('dashType').innerText = "Acoustic Sensor";
      document.getElementById('dashVal1').innerText = v1;
      unit.innerText = "dB";
      v2Cont.style.display = "none";
    }
  }
</script>
</body>
</html>
)rawliteral";


unsigned long lastUpdate = 0;

void setup() {
  Serial.begin(115200);

  // Set up Wi-Fi Access Point and Station (required for ESP-NOW)
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID);
  Serial.print("AP IP address: ");
  Serial.println(WiFi.softAPIP());

  // Initialize ESP-NOW
  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }
  esp_now_register_recv_cb(OnDataRecv);

  // Load saved devices
  loadPairings();
  Serial.printf("Loaded %d paired devices.\n", deviceCount);

  // Setup Web Server
  ws.onEvent(onEvent);
  server.addHandler(&ws);

  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send_P(200, "text/html", index_html);
  });

  server.begin();
  Serial.println("Server started.");
}

void loop() {
  ws.cleanupClients();
  
  // Push updates to UI every 1 second
  if (millis() - lastUpdate > 1000) {
    broadcastUpdate();
    lastUpdate = millis();
  }
}
