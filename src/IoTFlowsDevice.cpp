#include "IoTFlowsDevice.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_random.h>
#include <math.h>

static const char* DEFAULT_API_URL = "https://api.iotflows.com";
static const char* DEFAULT_MQTT_URI = "mqtts://mqtts.connections.iotflows.com:443";
// IoTFlows sets every asset to STOPPED when the device connects, so each asset's last state is re-sent after this delay
static const uint64_t RESTORE_DELAY_US = 2000000;

static String normalizeName(const String& name) {
  String out;
  bool space = false;
  for (size_t i = 0; i < name.length(); i++) {
    char c = name[i];
    if (isspace((unsigned char)c)) {
      space = out.length() > 0;
      continue;
    }
    if (space) out += ' ';
    space = false;
    out += (char)tolower((unsigned char)c);
  }
  return out;
}

static bool isBlank(const char* s) {
  return s == nullptr || normalizeName(s).length() == 0;
}

// ---------------------------------------------------------------- IoTFlowsDevice

IoTFlowsDevice::IoTFlowsDevice(const char* username, const char* password)
    : _username(username), _password(password), _apiUrl(DEFAULT_API_URL), _mqttUri(DEFAULT_MQTT_URI) {}

IoTFlowsDevice::~IoTFlowsDevice() {
  disconnect();
}

bool IoTFlowsDevice::fail(const String& error) {
  _lastError = error;
  log_e("%s", error.c_str());
  return false;
}

bool IoTFlowsDevice::connect(uint32_t timeoutMs) {
  if (_client) return fail("Already connected. Call disconnect() first.");
  if (_username.isEmpty() || _password.isEmpty()) return fail("A device username and password are required");
  if (!fetchDevice()) return false;

  char suffix[13];
  snprintf(suffix, sizeof(suffix), "%08lx%04lx", (unsigned long)esp_random(), (unsigned long)(esp_random() & 0xffff));
  _clientId = _username + "_" + suffix;

  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.uri = _mqttUri.c_str();
  cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.credentials.username = _username.c_str();
  cfg.credentials.client_id = _clientId.c_str();
  cfg.credentials.authentication.password = _password.c_str();
  cfg.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
  cfg.session.disable_clean_session = false;
  cfg.session.keepalive = 60;
  cfg.network.reconnect_timeout_ms = 5000;

  esp_timer_create_args_t timerArgs = {};
  timerArgs.callback = restoreExecution;
  timerArgs.arg = this;
  timerArgs.name = "iotflows_restore";
  if (esp_timer_create(&timerArgs, &_restoreTimer) != ESP_OK) return fail("Failed to create a timer (out of memory?)");

  _connected = false;
  _refused = false;
  _client = esp_mqtt_client_init(&cfg);
  if (!_client) {
    disconnect();
    return fail("Failed to create the MQTT client (out of memory?)");
  }
  esp_mqtt_client_register_event(_client, MQTT_EVENT_ANY, onMqttEvent, this);
  if (esp_mqtt_client_start(_client) != ESP_OK) {
    disconnect();
    return fail("Failed to start the MQTT client");
  }

  uint32_t start = millis();
  while (!_connected && !_refused && millis() - start < timeoutMs) delay(50);
  if (_connected) {
    _lastError = "";
    return true;
  }

  bool refused = _refused;
  disconnect();
  if (refused) return fail("Broker refused the connection: wrong device username or password");
  return fail("Timed out connecting to " + _mqttUri + " after " + String(timeoutMs) + " ms");
}

void IoTFlowsDevice::disconnect() {
  if (_restoreTimer) {
    esp_timer_stop(_restoreTimer);
    esp_timer_delete(_restoreTimer);
    _restoreTimer = nullptr;
  }
  if (!_client) return;
  if (_connected) esp_mqtt_client_disconnect(_client);
  esp_mqtt_client_stop(_client);
  esp_mqtt_client_destroy(_client);
  _client = nullptr;
  _connected = false;
}

void IoTFlowsDevice::onMqttEvent(void* self, esp_event_base_t, int32_t id, void* data) {
  IoTFlowsDevice* device = static_cast<IoTFlowsDevice*>(self);
  esp_mqtt_event_handle_t event = static_cast<esp_mqtt_event_handle_t>(data);
  switch (id) {
    case MQTT_EVENT_CONNECTED:
      device->_connected = true;
      esp_timer_stop(device->_restoreTimer);
      esp_timer_start_once(device->_restoreTimer, RESTORE_DELAY_US);
      break;
    case MQTT_EVENT_DISCONNECTED:
      device->_connected = false;
      esp_timer_stop(device->_restoreTimer);
      break;
    case MQTT_EVENT_ERROR:
      if (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) device->_refused = true;
      break;
    default:
      break;
  }
}

// Runs on the esp_timer task: only reads what connect() set up, and queues the messages for the MQTT task to send
void IoTFlowsDevice::restoreExecution(void* self) {
  IoTFlowsDevice* device = static_cast<IoTFlowsDevice*>(self);
  static const char* names[] = {"RUNNING", "STOPPED", "UNKNOWN"};
  for (const IoTFlowsAsset& a : device->_assets) {
    int8_t state = a._execution;
    if (state < 0 || !device->_connected) continue;
    String topic = device->_baseTopic + "/assets/" + a.uuid + "/execution";
    String message = String("{\"execution\":\"") + names[state] + "\"}";
    if (esp_mqtt_client_enqueue(device->_client, topic.c_str(), message.c_str(), message.length(), 0, 0, true) < 0) {
      log_w("Failed to re-send the execution state of %s", a.customName.c_str());
    }
  }
}

void IoTFlowsDevice::rememberExecution(const String& assetUuid, Execution state) {
  for (IoTFlowsAsset& a : _assets) {
    if (a.uuid == assetUuid) a._execution = static_cast<int8_t>(state);
  }
}

bool IoTFlowsDevice::fetchDevice() {
  String url = _apiUrl + "/v1/devices/" + _username;
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.username = _username.c_str();
  cfg.password = _password.c_str();
  cfg.auth_type = HTTP_AUTH_TYPE_BASIC;
  cfg.timeout_ms = 15000;

  esp_http_client_handle_t http = esp_http_client_init(&cfg);
  if (!http) return fail("Failed to create the HTTP client (out of memory?)");

  String body;
  int status = 0;
  esp_err_t err = esp_http_client_open(http, 0);
  if (err == ESP_OK) {
    esp_http_client_fetch_headers(http);
    status = esp_http_client_get_status_code(http);
    char buf[512];
    int n;
    while ((n = esp_http_client_read(http, buf, sizeof(buf))) > 0) body.concat(buf, n);
  }
  esp_http_client_cleanup(http);

  if (err != ESP_OK) {
    return fail(String("Could not reach ") + _apiUrl + " (" + esp_err_to_name(err) + "). Is the network connected?");
  }
  if (status == 401) return fail("Wrong device username or password");
  if (status != 200) return fail("Failed to fetch device info (HTTP " + String(status) + "): " + body);

  JsonDocument doc;
  DeserializationError jsonErr = deserializeJson(doc, body);
  if (jsonErr) return fail(String("Invalid device info response: ") + jsonErr.c_str());

  JsonObject info = doc["data"];
  _organizationUuid = info["organization_uuid"] | "";
  _baseTopic = info["base_publishing_topic"] | "";
  if (_baseTopic.isEmpty()) return fail("Device info response is missing base_publishing_topic");

  _assets.clear();
  JsonArray list = info["assets"];
  for (JsonObject a : list) {
    IoTFlowsAsset asset;
    asset._device = this;
    asset.uuid = a["asset_uuid"] | "";
    asset.customIdentifier = a["asset_custom_identifier"] | "";
    asset.customName = a["asset_custom_name"] | "";
    asset.machineName = a["machine_name"] | "";
    asset.machineIdentifier = a["machine_identifier"] | "";
    _assets.push_back(asset);
  }
  return true;
}

IoTFlowsAsset IoTFlowsDevice::asset(const char* key) {
  IoTFlowsAsset notFound;
  notFound._device = this;
  if (_baseTopic.isEmpty()) {
    notFound._lookupError = "Call connect() before looking up assets";
    return notFound;
  }

  String k = key ? key : "";
  for (const IoTFlowsAsset& a : _assets) {
    if (a.uuid == k || a.customIdentifier == k || a.customName == k) return a;
  }

  String nk = normalizeName(k);
  const IoTFlowsAsset* match = nullptr;
  int matches = 0;
  for (const IoTFlowsAsset& a : _assets) {
    if (normalizeName(a.customIdentifier) == nk || normalizeName(a.customName) == nk) {
      match = &a;
      matches++;
    }
  }
  if (matches == 1) return *match;

  String names;
  for (const IoTFlowsAsset& a : _assets) {
    if (names.length()) names += ", ";
    names += "\"" + a.customName + "\" (" + a.uuid + ")";
  }
  if (matches > 1) {
    notFound._lookupError = "Asset \"" + k + "\" matches more than one asset: " + names + ". Use its asset_uuid.";
  } else {
    notFound._lookupError = "Asset \"" + k + "\" not found on this device. Available: " + (names.length() ? names : "none");
  }
  fail(notFound._lookupError);
  return notFound;
}

bool IoTFlowsDevice::publish(const IoTFlowsAsset& asset, const char* action, JsonDocument& payload) {
  if (!_client) return fail("Not connected. Call connect() first.");
  if (!_connected) return fail("Not connected to the broker right now (reconnecting in the background)");

  String topic = _baseTopic + "/assets/" + asset.uuid + "/" + action;
  String message;
  serializeJson(payload, message);
  if (esp_mqtt_client_publish(_client, topic.c_str(), message.c_str(), message.length(), 0, 0) < 0) {
    return fail(String("Failed to publish ") + action);
  }
  _lastError = "";
  return true;
}

// ---------------------------------------------------------------- IoTFlowsAsset

bool IoTFlowsAsset::check() {
  if (!_device) {
    log_e("This asset is empty. Get assets with device.asset(...)");
    return false;
  }
  if (!valid()) return _device->fail(_lookupError);
  return true;
}

bool IoTFlowsAsset::publish(const char* action, JsonDocument& payload, time_t timestamp) {
  if (timestamp < 0) return _device->fail("timestamp must be UTC epoch seconds");
  if (timestamp > 0) {
    struct tm t;
    char iso[25];
    gmtime_r(&timestamp, &t);
    strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &t);
    payload["timestamp"] = iso;
  }
  return _device->publish(*this, action, payload);
}

bool IoTFlowsAsset::execution(Execution state, time_t timestamp) {
  if (!check()) return false;
  _device->rememberExecution(uuid, state);  // even if offline now: it's sent once reconnected
  JsonDocument payload;
  switch (state) {
    case Execution::RUNNING: payload["execution"] = "RUNNING"; break;
    case Execution::STOPPED: payload["execution"] = "STOPPED"; break;
    case Execution::UNKNOWN: payload["execution"] = "UNKNOWN"; break;
  }
  return publish("execution", payload, timestamp);
}

bool IoTFlowsAsset::count(int count, const IoTFlowsCountOptions& options) {
  if (!check()) return false;
  JsonDocument payload;
  payload["count"] = count;
  const struct { const char* name; const char* value; } fields[] = {
      {"part_name", options.partName},
      {"operation_name", options.operationName},
      {"operation_uuid", options.operationUuid},
  };
  for (const auto& f : fields) {
    if (f.value == nullptr) continue;
    if (isBlank(f.value)) return _device->fail(String("count() option ") + f.name + " must not be empty");
    payload[f.name] = f.value;
  }
  return publish("count", payload, options.timestamp);
}

bool IoTFlowsAsset::metric(std::initializer_list<IoTFlowsMetric> data, time_t timestamp) {
  if (!check()) return false;
  if (data.size() == 0) return _device->fail("metric() needs at least one value");

  JsonDocument payload;
  JsonObject values = payload["data"].to<JsonObject>();
  for (const IoTFlowsMetric& m : data) {
    if (isBlank(m._key)) return _device->fail("metric keys must not be empty");
    switch (m._type) {
      case IoTFlowsMetric::Int: values[m._key] = m._int; break;
      case IoTFlowsMetric::Bool: values[m._key] = m._bool; break;
      case IoTFlowsMetric::Text: values[m._key] = m._text; break;
      case IoTFlowsMetric::Float:
        if (!isfinite(m._float)) return _device->fail(String("metric \"") + m._key + "\" must be a finite number");
        values[m._key] = m._float;
        break;
    }
  }
  return publish("metric", payload, timestamp);
}
