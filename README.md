# IoTFlows Device for Arduino (ESP32)

Connect an ESP32 to [IoTFlows](https://iotflows.com) and publish machine data: execution state, production counts and metrics.

## Install

In the Arduino IDE:
1. Install the **esp32** boards package by Espressif, version 3.0 or newer (Boards Manager).
2. Install **IoTFlows Device** (Library Manager). This also installs its dependency, ArduinoJson.

With PlatformIO, use the Arduino framework with the esp32 core 3.x, and add `iotflows/IoTFlows Device` to `lib_deps`.

Works on every ESP32 variant (ESP32, S2, S3, C3, C6, …).

## Quick start

```cpp
#include <WiFi.h>
#include <IoTFlowsDevice.h>

IoTFlowsDevice device("dev_xxxxxxxx", "xxxxxxxx");  // your device username and password

void setup() {
  Serial.begin(115200);
  WiFi.begin("your-wifi", "your-wifi-password");
  while (WiFi.status() != WL_CONNECTED) delay(500);

  if (!device.connect()) {
    Serial.println(device.lastError());
    return;
  }

  IoTFlowsAsset line = device.asset("Line 10");  // by name, custom identifier or asset_uuid

  line.execution(Execution::RUNNING);
  line.count(1);                      // add 1 to the production count
  line.metric("temperature", 72.5);
}

void loop() {}
```

You connect the network yourself (WiFi, Ethernet, …). The library handles everything after that.

## Assets

`device.asset(key)` finds an asset by `asset_uuid`, custom identifier or custom name. Name matching ignores case and extra spaces, so `"line 10"` finds `Line 10`. If nothing matches, the returned asset isn't `valid()`, publishing on it returns `false`, and `device.lastError()` lists the available assets.

```cpp
for (const IoTFlowsAsset& asset : device.assets()) {
  Serial.println(asset.customName + " " + asset.uuid);
}
```

## Publishing

Every call returns `true` once the message has been sent, or `false` with the reason in `device.lastError()`.

### Execution state

```cpp
line.execution(Execution::RUNNING);
line.execution(Execution::STOPPED);
line.execution(Execution::UNKNOWN);  // offline / disconnected / unknown
```

`Execution` is an enum, so a typo like `Execution::RUNING` won't compile.

When the device connects, IoTFlows sets all of its assets to `STOPPED`. When it disconnects, they're set to `UNKNOWN`. You don't need to publish either one yourself.

After every connect and reconnect, the library re-sends each asset's last execution state (2 seconds later, once IoTFlows has reset it to `STOPPED`). So a machine that was running shows `RUNNING` again after a network drop. A state set while offline fails to publish, but it's remembered and sent once the connection is back.

### Production count

`count` is **incremental**: it adds to the asset's count. It doesn't set a total.

```cpp
line.count(1);
line.count(5, {.partName = "Bracket A", .operationName = "Stamping"});
line.count(1, {.operationUuid = "op_xxxxxxxx"});
```

Options are `partName`, `operationName`, `operationUuid` and `timestamp`. List them in that order. IoTFlows picks the operation in this order:
1. `operationUuid`, if given.
2. Otherwise `partName` and/or `operationName`, if given. An operation with those names is looked up, or created.
3. Otherwise the operation currently selected for the asset.
4. Otherwise a new unnamed part operation is created.

### Metrics

```cpp
line.metric("temperature", 72.5);
line.metric({{"temperature", 72.5}, {"rpm", 1200}, {"door_open", false}, {"status", "idle"}});
```

Values can be numbers, booleans or strings.

### Timestamps

By default IoTFlows uses the time a message arrives. To send your own, pass UTC epoch seconds. This needs the clock set, for example through NTP:

```cpp
configTime(0, 0, "pool.ntp.org");  // once, after WiFi connects

line.execution(Execution::RUNNING, time(nullptr));
line.metric("temperature", 72.5, time(nullptr));
line.count(1, {.timestamp = time(nullptr)});
```

## Connection

`connect()` blocks until it's connected, or until it gives up (`device.connect(timeoutMs)`, default 30 s). After that, the connection is kept alive and re-established automatically in a background task, so nothing needs to run in `loop()`.

While the connection is down, publishing returns `false`. Messages aren't queued. Check `device.connected()` if you need to.

```cpp
device.connected();   // bool
device.disconnect();  // IoTFlows sets the assets to UNKNOWN
```

TLS certificates are verified with the root CA bundle built into the ESP32 core, so there are no certificates to manage.

## See also

- [IoTFlows MTConnect](https://github.com/iotflows/iotflows-mtconnect-arduino): read execution state and part counts from an MTConnect agent and publish them with this library.

## Protocol

This library implements the [IoTFlows device protocol](https://github.com/iotflows/iotflows-device-js/blob/main/PROTOCOL.md). It uses MQTT 3.1.1, because the MQTT client built into the ESP32 core doesn't support MQTT 5.
