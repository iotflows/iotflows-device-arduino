#include <WiFi.h>
#include <IoTFlowsDevice.h>

IoTFlowsDevice device("dev_xxxxxxxx", "xxxxxxxx");
IoTFlowsAsset asset_OD1;

void setup() {
  Serial.begin(115200);
  
  // WiFi
  WiFi.begin("your-wifi", "your-wifi-password");
  while (WiFi.status() != WL_CONNECTED) delay(500);    
  Serial.println("Connected to WiFi.");
  
  // Cloud
  if (!device.connect()) {
    Serial.println(device.lastError());
    return;
  }
  Serial.println("Connected to cloud.");

  // Find Asset
  asset_OD1 = device.asset("OD-1");  

  // Disconnect (Auto UNKNOWN state will be set to assets)
  // device.disconnect();
}

void loop() {

  // Set asset to running
  asset_OD1.execution(Execution::RUNNING);
  Serial.println("Set asset to Running.");
  delay(30000);

  // Set asset to stopped
  asset_OD1.execution(Execution::STOPPED);
  Serial.println("Set asset to Stopped.");
  delay(30000);

  // Increment production count by 3
  // asset_OD1.count(3);

  // // Publish some data points
  // asset_OD1.metric("temperature", 72.5);      
}
