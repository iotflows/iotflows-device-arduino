#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_timer.h>
#include <mqtt_client.h>
#include <initializer_list>
#include <type_traits>
#include <vector>

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR < 3
#error "IoTFlowsDevice requires the esp32 Arduino core 3.0 or newer (Boards Manager: 'esp32' by Espressif)"
#endif

/** Asset execution states. */
enum class Execution {
  RUNNING,
  STOPPED,
  UNKNOWN,  // offline, disconnected or unknown
};

/**
 * Optional fields for IoTFlowsAsset::count(). Use designated initializers, in this order:
 *   asset.count(1, {.partName = "Bracket A", .operationName = "Stamping"});
 */
struct IoTFlowsCountOptions {
  const char* partName = nullptr;
  const char* operationName = nullptr;
  const char* operationUuid = nullptr;
  time_t timestamp = 0;  // UTC epoch seconds, 0 = time the message arrives
};

/** One metric key/value. Numbers, booleans and strings are supported. */
class IoTFlowsMetric {
 public:
  template <typename T>
  IoTFlowsMetric(const char* key, T value) : _key(key) {
    if constexpr (std::is_same_v<T, bool>) {
      _type = Bool;
      _bool = value;
    } else if constexpr (std::is_integral_v<T>) {
      _type = Int;
      _int = static_cast<long long>(value);
    } else if constexpr (std::is_floating_point_v<T>) {
      _type = Float;
      _float = static_cast<double>(value);
    } else {
      _type = Text;
      _text = String(value);
    }
  }

 private:
  friend class IoTFlowsAsset;
  enum Type { Int, Float, Bool, Text };
  const char* _key;
  Type _type;
  long long _int = 0;
  double _float = 0;
  bool _bool = false;
  String _text;
};

class IoTFlowsDevice;

/** A machine this device publishes data for. Returned by IoTFlowsDevice::asset(). */
class IoTFlowsAsset {
 public:
  String uuid;
  String customIdentifier;
  String customName;
  String machineName;
  String machineIdentifier;

  /** False if the asset() lookup found nothing; publishing then fails with lastError() explaining why. */
  bool valid() const { return uuid.length() > 0; }

  /** Publish the execution state. `timestamp` is UTC epoch seconds (0 = time the message arrives). */
  bool execution(Execution state, time_t timestamp = 0);

  /** Add to the production count (incremental, not a total). */
  bool count(int count, const IoTFlowsCountOptions& options = {});

  /** Publish one metric: asset.metric("temperature", 72.5); */
  template <typename T>
  bool metric(const char* key, T value, time_t timestamp = 0) {
    return metric({IoTFlowsMetric(key, value)}, timestamp);
  }

  /** Publish several metrics: asset.metric({{"temperature", 72.5}, {"rpm", 1200}}); */
  bool metric(std::initializer_list<IoTFlowsMetric> data, time_t timestamp = 0);

 private:
  friend class IoTFlowsDevice;
  IoTFlowsDevice* _device = nullptr;
  String _lookupError;
  int8_t _execution = -1;  // the last state set (on the device's own list), re-sent after a reconnect
  bool check();
  bool publish(const char* action, JsonDocument& payload, time_t timestamp);
};

class IoTFlowsDevice {
 public:
  IoTFlowsDevice(const char* username, const char* password);
  ~IoTFlowsDevice();
  IoTFlowsDevice(const IoTFlowsDevice&) = delete;
  IoTFlowsDevice& operator=(const IoTFlowsDevice&) = delete;

  /**
   * Fetch the device's info (organization, topic, assets) and connect to the broker.
   * Needs a network connection (e.g. WiFi) first. Blocks until connected or `timeoutMs` passes.
   * After that the connection is kept alive and re-established automatically in the background.
   * Returns false on failure; lastError() says why.
   */
  bool connect(uint32_t timeoutMs = 30000);

  /**
   * Close the connection. IoTFlows then sets the device's assets to UNKNOWN.
   * (After every connect and reconnect, IoTFlows sets the assets to STOPPED, and each asset's last execution
   * state is re-sent 2 seconds later, so a running machine shows RUNNING again after a network drop.)
   */
  void disconnect();

  bool connected() const { return _connected; }

  /**
   * Find an asset by asset_uuid, custom identifier or custom name.
   * Exact matches win; otherwise matching ignores case and extra whitespace.
   * If nothing matches, the returned asset is not valid() and publishing on it fails.
   */
  IoTFlowsAsset asset(const char* key);

  /** Every asset this device can publish to (filled by connect()). */
  const std::vector<IoTFlowsAsset>& assets() const { return _assets; }

  /** Why the last failed call failed. */
  const String& lastError() const { return _lastError; }

  const String& uuid() const { return _username; }
  const String& organizationUuid() const { return _organizationUuid; }

  /** Override the defaults (https://api.iotflows.com, mqtts://mqtts.connections.iotflows.com:443). */
  void setApiUrl(const char* url) { _apiUrl = url; }
  void setMqttUri(const char* uri) { _mqttUri = uri; }

 private:
  friend class IoTFlowsAsset;

  String _username;
  String _password;
  String _apiUrl;
  String _mqttUri;
  String _clientId;
  String _organizationUuid;
  String _baseTopic;
  std::vector<IoTFlowsAsset> _assets;
  String _lastError;

  esp_mqtt_client_handle_t _client = nullptr;
  esp_timer_handle_t _restoreTimer = nullptr;
  volatile bool _connected = false;
  volatile bool _refused = false;

  bool fetchDevice();
  bool publish(const IoTFlowsAsset& asset, const char* action, JsonDocument& payload);
  bool fail(const String& error);
  void rememberExecution(const String& assetUuid, Execution state);
  static void onMqttEvent(void* self, esp_event_base_t base, int32_t id, void* data);
  static void restoreExecution(void* self);
};
