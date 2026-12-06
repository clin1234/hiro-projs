#include <Arduino.h>
#include <FreeRTOS.h>
#include <task.h>
#include <WiFi.h>
#include <BLE.h>
#include <Wire.h>
#include <LittleFS.h>
#include <ArduinoHttpClient.h>
#include <ArduinoJson.h>
#include <HIRO.h>
#include <HIRO_RealTime.h>
#include <ESP8266mDNS.h>
#include <atomic>
#include <sys/time.h>
#include <bearssl/bearssl.h>
#include "Settings.h"
#include "Hardware.h"
#include "ModelTransport.h"
#include "Conversation.h"
#include "panel.h"
#include "Control.h"
#include "PanelServer.h"

// Arduino-Pico's default FreeRTOS loop task has a 4 KiB stack. Run the
// controller with room for JSON, authenticated packets and filesystem calls.
void controllerTask(void *) {
    bootID = randomID();
    unhex(pairingKey, 16, appKey);
    setupPins();
    loadSettings();
    BLE.setSecurity(BLESecurityJustWorks);
    BLE.begin("Cortex");
    BLE.server()->addService(&uart);
    uart.begin();
    BLE.startAdvertising(true);
    startNetwork();
    if (xTaskCreate(modelTask, "Model", 6144, nullptr, 4, nullptr) != pdPASS ||
        xTaskCreate(panelTask, "HTTPS", 6144, nullptr, 5, nullptr) != pdPASS) {
        Serial.println("Unable to start network tasks.");
        quietPins();
        vTaskDelete(nullptr);
    }
    uint32_t timing = millis();
    for (;;) {
        controlTick();
        if (modelIO.state == Exchange::Finished && !turn.stopping)
            lastProvider = modelIO.error.length() ? "Connection error" : "Connected";
        turnTick();
        networkTick(!turn.active);
        if (millis() - timing > 10000) {
            Serial.printf("Free heap %d bytes, controller stack margin %u words\n",
                          rp2040.getFreeHeap(), unsigned(uxTaskGetStackHighWaterMark(nullptr)));
            timing = millis();
        }
        delay(2);
    }
}

void setup() {
    Serial.begin(115200);
    if (xTaskCreate(controllerTask, "Cortex", 6144, nullptr, 6, nullptr) != pdPASS)
        Serial.println("Unable to start Cortex.");
}

void loop() { delay(1000); }
