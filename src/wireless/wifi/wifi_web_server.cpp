#include "wifi_web_server.h"
#include "../../vehicle/vehicle_manager.h"
#include "../../metric/metric_manager.h"
#include "../../lightshow/lightshow_manager.h"
#include "../../lightshow/lightshow_types.h"
#include <console.h>
#include <errno.h>

JsonDocument WiFiWebServer::doc;

static bool parseBoolParam(const String &value, bool &out)
{
  String v = value;
  v.trim();
  v.toLowerCase();

  if (v == "1" || v == "true" || v == "on" || v == "yes")
  {
    out = true;
    return true;
  }
  if (v == "0" || v == "false" || v == "off" || v == "no")
  {
    out = false;
    return true;
  }
  return false;
}

static bool parseUint64Param(const String &value, uint64_t &out)
{
  const char *str = value.c_str();
  char *end = nullptr;
  errno = 0;
  unsigned long long parsed = strtoull(str, &end, 10);

  if (errno != 0 || end == str || *end != '\0')
  {
    return false;
  }

  out = (uint64_t)parsed;
  return true;
}

void WiFiWebServer::begin()
{
  server.on("/api/version", HTTP_GET, onVersionRequest);
  server.on("/api/metrics", HTTP_GET, onMetricsRequest);
  server.on("/api/console", HTTP_POST, onConsoleRequest);
  server.on("/api/vehicle/task", HTTP_POST, onTaskRequest);
  server.on("/api/vehicle/can", HTTP_GET | HTTP_POST, onCanRequest);

  server.on("/api/lightshow/status", HTTP_GET, onLightShowStatusRequest);
  server.on("/api/lightshow/mode", HTTP_POST, onLightShowModeRequest);
  server.on("/api/lightshow/enable", HTTP_POST, onLightShowEnableRequest);
  server.on("/api/lightshow/disable", HTTP_POST, onLightShowDisableRequest);
  server.on(
    "/api/lightshow/upload", HTTP_POST, onLightShowUploadRequest,
    onLightShowUpload, onLightShowUploadBody
  );
  server.on("/api/lightshow/schedule", HTTP_POST, onLightShowScheduleRequest);
  server.on("/api/lightshow/stop", HTTP_POST, onLightShowStopRequest);

  updateServer.setup(&server);
  
  server.begin();
}

void WiFiWebServer::onVersionRequest(AsyncWebServerRequest *request)
{
  AsyncResponseStream *response = request->beginResponseStream("application/json");

  doc["firmware"] = FIRMWARE_VERSION;
  doc["hardware"] = HARDWARE_MODEL;

  serializeJson(doc, *response);
  request->send(response);
  doc.clear();
}

void WiFiWebServer::onMetricsRequest(AsyncWebServerRequest *request)
{
  AsyncResponseStream *response = request->beginResponseStream("application/json");

  for (uint8_t i = 0; i < GlobalMetricManager.totalMetrics; i++)
  {
    Metric *metric = GlobalMetricManager.metrics[i];
    metric->getState(doc);
  }

  serializeJson(doc, *response);
  request->send(response);
  doc.clear();
}

void WiFiWebServer::onConsoleRequest(AsyncWebServerRequest *request)
{
  if (request->hasParam("command"))
  {
    const char* command = request->getParam("command")->value().c_str();
    GlobalConsole.processString(command);
    request->send(200, "text/plain", "OK");
  }
  else
  {
    request->send(400, "text/plain", "ERROR: Missing command parameter");
  }
}

void WiFiWebServer::onTaskRequest(AsyncWebServerRequest *request)
{
  if (request->hasParam("id"))
  {
    const char* taskId = request->getParam("id")->value().c_str();
    Vehicle *vehicle = GlobalVehicleManager.getVehicle();

    if (vehicle)
    {
      Task *task = vehicle->getTask(taskId);
      if (task)
      {
        vehicle->runTask(task);
        request->send(200, "text/plain", "OK");
      }
      else
      {
        request->send(400, "text/plain", "ERROR: Failed to find task");
      }
    }
    else
    {
      request->send(500, "text/plain", "ERROR: Failed to find vehicle");
    }
  }
  else
  {
    request->send(400, "text/plain", "ERROR: Missing id parameter");
  }
}

void WiFiWebServer::onCanRequest(AsyncWebServerRequest *request)
{
  if (!request->hasParam("id"))
  {
    request->send(400, "text/plain", "ERROR: Missing id parameter");
    return;
  }

  Vehicle *vehicle = GlobalVehicleManager.getVehicle();
  if (!vehicle)
  {
    request->send(500, "text/plain", "ERROR: Failed to find vehicle");
    return;
  }

  const uint32_t busId = strtoul(request->getParam("id")->value().c_str(), nullptr, 0);
  if (busId >= vehicle->totalBuses)
  {
    request->send(400, "text/plain", "ERROR: Invalid bus id");
    return;
  }
  
  CanBus *bus = vehicle->buses[busId];

  switch (request->method()) 
  {
    case HTTP_POST: 
    {
      if (request->hasParam("filter"))
      {
        uint32_t filter = strtoul(request->getParam("filter")->value().c_str(), nullptr, 0);
        bus->setFilter(filter);
      }

      if (request->hasParam("mask"))
      {
        uint32_t mask = strtoul(request->getParam("mask")->value().c_str(), nullptr, 0);
        bus->setFilterMask(mask);
      }

      request->send(200, "text/plain", "OK");
      break;
    }
    case HTTP_GET:
    {
      AsyncResponseStream *response = request->beginResponseStream("application/json");

      doc["lastFrame"]["id"] = bus->frame.can_id;
      doc["lastFrame"]["dlc"] = bus->frame.can_dlc;

      JsonArray jsonDataArray = doc["lastFrame"]["data"].to<JsonArray>();
      for (uint8_t i = 0; i < bus->frame.can_dlc; i++)
      {
        jsonDataArray.add(bus->frame.data[i]);
      }

      serializeJson(doc, *response);
      request->send(response);
      doc.clear();
      break;
    }
  }
}

void WiFiWebServer::onLightShowStatusRequest(AsyncWebServerRequest *request)
{
  AsyncResponseStream *response = request->beginResponseStream("application/json");

  uint8_t outputs = GlobalLightShowManager.getCurrentOutputs();

  doc["mode"] = GlobalLightShowManager.isModeEnabled();
  doc["supported"] = GlobalLightShowManager.isSupported();
  doc["state"] = GlobalLightShowManager.getStateString();
  doc["showLoaded"] = GlobalLightShowManager.isShowLoaded();
  doc["frames"] = GlobalLightShowManager.getFrameCount();
  doc["stepTimeMs"] = GlobalLightShowManager.getStepTimeMs();
  doc["durationMs"] = GlobalLightShowManager.getDurationMs();
  doc["currentFrame"] = GlobalLightShowManager.getCurrentFrame();
  doc["scheduledInMs"] = GlobalLightShowManager.getScheduledRemainingMs();

  JsonObject outputsJson = doc["outputs"].to<JsonObject>();
  outputsJson["headlights"] = (outputs & LIGHTSHOW_OUTPUT_HEADLIGHTS) != 0;
  outputsJson["highBeam"] = (outputs & LIGHTSHOW_OUTPUT_HIGH_BEAM) != 0;
  outputsJson["parkingLights"] = (outputs & LIGHTSHOW_OUTPUT_PARKING_LIGHTS) != 0;
  outputsJson["wipers"] = (outputs & LIGHTSHOW_OUTPUT_WIPERS) != 0;
  outputsJson["rightIndicator"] = (outputs & LIGHTSHOW_OUTPUT_RIGHT_INDICATOR) != 0;
  outputsJson["leftIndicator"] = (outputs & LIGHTSHOW_OUTPUT_LEFT_INDICATOR) != 0;

  serializeJson(doc, *response);
  request->send(response);
  doc.clear();
}

void WiFiWebServer::onLightShowModeRequest(AsyncWebServerRequest *request)
{
  const AsyncWebParameter *param = nullptr;

  if (request->hasParam("enabled"))
  {
    param = request->getParam("enabled");
  }
  else if (request->hasParam("mode"))
  {
    param = request->getParam("mode");
  }

  if (!param)
  {
    request->send(400, "text/plain", "ERROR: Missing enabled parameter");
    return;
  }

  bool enabled = false;
  if (!parseBoolParam(param->value(), enabled))
  {
    request->send(400, "text/plain", "ERROR: Invalid enabled value");
    return;
  }

  if (!GlobalLightShowManager.setModeEnabled(enabled))
  {
    int status = (enabled && !GlobalLightShowManager.isSupported()) ? 501 : 400;
    request->send(status, "text/plain", GlobalLightShowManager.getLastError());
    return;
  }

  request->send(200, "text/plain", "OK");
}

void WiFiWebServer::onLightShowEnableRequest(AsyncWebServerRequest *request)
{
  if (!GlobalLightShowManager.setModeEnabled(true))
  {
    int status = !GlobalLightShowManager.isSupported() ? 501 : 400;
    request->send(status, "text/plain", GlobalLightShowManager.getLastError());
    return;
  }

  request->send(200, "text/plain", "OK");
}

void WiFiWebServer::onLightShowDisableRequest(AsyncWebServerRequest *request)
{
  GlobalLightShowManager.setModeEnabled(false);
  request->send(200, "text/plain", "OK");
}

void WiFiWebServer::onLightShowUpload(AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final)
{
  (void)request;
  (void)filename;
  (void)final;
  GlobalLightShowManager.processUploadChunk(data, len, index, 0);
}

void WiFiWebServer::onLightShowUploadBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total)
{
  (void)request;
  GlobalLightShowManager.processUploadChunk(data, len, index, total);
}

void WiFiWebServer::onLightShowUploadRequest(AsyncWebServerRequest *request)
{
  int status = GlobalLightShowManager.finishUpload();

  if (status == 200)
  {
    request->send(200, "text/plain", "OK");
  }
  else
  {
    request->send(status, "text/plain", GlobalLightShowManager.getLastError());
  }
}

void WiFiWebServer::onLightShowScheduleRequest(AsyncWebServerRequest *request)
{
  int status = 400;

  if (request->hasParam("delay"))
  {
    uint64_t delayMs = 0;
    if (!parseUint64Param(request->getParam("delay")->value(), delayMs) || delayMs > 0xFFFFFFFFULL)
    {
      request->send(400, "text/plain", "ERROR: Invalid delay value");
      return;
    }
    status = GlobalLightShowManager.scheduleInMs((uint32_t)delayMs);
  }
  else if (request->hasParam("time") || request->hasParam("at"))
  {
    const AsyncWebParameter *param = request->hasParam("time") ? request->getParam("time") : request->getParam("at");
    uint64_t timestamp = 0;

    if (!parseUint64Param(param->value(), timestamp))
    {
      request->send(400, "text/plain", "ERROR: Invalid time value");
      return;
    }

    // Accept Unix epoch seconds or milliseconds. Values below 1e11 are
    // unambiguously seconds (the threshold is year 5138 in seconds).
    if (timestamp < 100000000000ULL)
    {
      timestamp *= 1000ULL;
    }

    status = GlobalLightShowManager.scheduleAtEpochMs(timestamp);
  }
  else
  {
    request->send(400, "text/plain", "ERROR: Missing time or delay parameter");
    return;
  }

  if (status == 200)
  {
    request->send(200, "text/plain", "OK");
  }
  else
  {
    request->send(status, "text/plain", GlobalLightShowManager.getLastError());
  }
}

void WiFiWebServer::onLightShowStopRequest(AsyncWebServerRequest *request)
{
  GlobalLightShowManager.stop();
  request->send(200, "text/plain", "OK");
}

WiFiWebServer GlobalWiFiWebServer;