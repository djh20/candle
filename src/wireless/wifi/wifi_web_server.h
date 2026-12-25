#pragma once

#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ESPAsyncHTTPUpdateServer.h>
#include <ArduinoJson.h>

class WiFiWebServer
{
  public:
    void begin();

  private:
    static void onVersionRequest(AsyncWebServerRequest *request);
    static void onMetricsRequest(AsyncWebServerRequest *request);
    static void onConsoleRequest(AsyncWebServerRequest *request);
    static void onTaskRequest(AsyncWebServerRequest *request);
    static void onCanRequest(AsyncWebServerRequest *request);

    static void onLightShowStatusRequest(AsyncWebServerRequest *request);
    static void onLightShowModeRequest(AsyncWebServerRequest *request);
    static void onLightShowEnableRequest(AsyncWebServerRequest *request);
    static void onLightShowDisableRequest(AsyncWebServerRequest *request);
    static void onLightShowUploadRequest(AsyncWebServerRequest *request);
    static void onLightShowUpload(AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final);
    static void onLightShowUploadBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total);
    static void onLightShowScheduleRequest(AsyncWebServerRequest *request);
    static void onLightShowStopRequest(AsyncWebServerRequest *request);

    AsyncWebServer server = AsyncWebServer(80);
    ESPAsyncHTTPUpdateServer updateServer;
    static JsonDocument doc;
};

extern WiFiWebServer GlobalWiFiWebServer;