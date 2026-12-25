#include "lightshow_manager.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../vehicle/vehicle_manager.h"
#include "../vehicle/vehicle.h"
#include "../wireless/wireless_manager.h"

// FSEQ header limits.
#define LIGHTSHOW_MAX_HEADER_SIZE 65535
#define LIGHTSHOW_MAX_FRAMES 2000000

static uint16_t readUInt16LE(const uint8_t *data)
{
  return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t readUInt24LE(const uint8_t *data)
{
  return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16);
}

static uint32_t readUInt32LE(const uint8_t *data)
{
  return (uint32_t)data[0] |
         ((uint32_t)data[1] << 8) |
         ((uint32_t)data[2] << 16) |
         ((uint32_t)data[3] << 24);
}

static void *allocateFrameBuffer(size_t size)
{
  if (size == 0) return nullptr;

  void *buffer = nullptr;

  // Prefer PSRAM when it is available, otherwise fall back to internal RAM.
  if (psramFound())
  {
    buffer = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }

  if (!buffer)
  {
    buffer = heap_caps_malloc(size, MALLOC_CAP_8BIT);
  }

  return buffer;
}

void LightShowManager::begin()
{
  mappedChannels[0] = {LIGHTSHOW_XLIGHTS_CHANNEL_HEADLIGHTS, LIGHTSHOW_OUTPUT_HEADLIGHTS, -1};
  mappedChannels[1] = {LIGHTSHOW_XLIGHTS_CHANNEL_PARKING_LIGHTS, LIGHTSHOW_OUTPUT_PARKING_LIGHTS, -1};
  mappedChannels[2] = {LIGHTSHOW_XLIGHTS_CHANNEL_WIPERS, LIGHTSHOW_OUTPUT_WIPERS, -1};
  mappedChannels[3] = {LIGHTSHOW_XLIGHTS_CHANNEL_HIGH_BEAM, LIGHTSHOW_OUTPUT_HIGH_BEAM, -1};
  mappedChannels[4] = {LIGHTSHOW_XLIGHTS_CHANNEL_RIGHT_INDICATOR, LIGHTSHOW_OUTPUT_RIGHT_INDICATOR, -1};
  mappedChannels[5] = {LIGHTSHOW_XLIGHTS_CHANNEL_LEFT_INDICATOR, LIGHTSHOW_OUTPUT_LEFT_INDICATOR, -1};
}

bool LightShowManager::isSupported()
{
  Vehicle *vehicle = GlobalVehicleManager.getVehicle();
  return vehicle != nullptr && vehicle->supportsLightShow();
}

const char *LightShowManager::getStateString() const
{
  switch (state)
  {
    case State::Scheduled:
      return "scheduled";
    case State::Playing:
      return "playing";
    default:
      return "idle";
  }
}

void LightShowManager::clearError()
{
  errorBuffer[0] = '\0';
}

void LightShowManager::setError(int httpStatus, const char *message)
{
  (void)httpStatus;
  snprintf(errorBuffer, sizeof(errorBuffer), "%s", message ? message : "Unknown error");
}

bool LightShowManager::setModeEnabled(bool enabled)
{
  if (enabled == modeEnabled)
  {
    if (enabled) pendingDisable = false;
    clearError();
    return true;
  }

  if (enabled)
  {
    if (!isSupported())
    {
      setError(501, "Lightshow mode is not supported by this vehicle");
      return false;
    }

    modeEnabled = true;
    pendingDisable = false;
    state = State::Idle;
    currentOutputs = 0;
    currentFrameIndex = 0;

    // Stay on WiFi even when the car is powered on.
    GlobalWirelessManager.setForcedProtocol(WirelessProtocol::WiFi);

    // Diagnostic mode is started from the main loop on the next iteration.
    clearError();
    log_i("Lightshow mode enabled");
    return true;
  }

  // Defer CAN operations to the main loop so they never run concurrently
  // with normal vehicle CAN processing.
  pendingDisable = true;
  clearError();
  return true;
}

void LightShowManager::loop()
{
  if (!modeEnabled) return;

  Vehicle *vehicle = GlobalVehicleManager.getVehicle();
  if (!vehicle) return;

  if (pendingDisable)
  {
    pendingDisable = false;
    stopInternal();

    vehicle->lightShowEnd();

    modeEnabled = false;
    state = State::Idle;
    currentOutputs = 0;
    currentFrameIndex = 0;

    GlobalWirelessManager.setForcedProtocol(WirelessProtocol::None);

    log_i("Lightshow mode disabled");
    return;
  }

  // Keep the CAN controller drained while normal vehicle processing is paused.
  CanBus *bus = vehicle->getPrimaryBus();
  if (bus)
  {
    for (uint8_t i = 0; i < 16; i++)
    {
      bus->readIncomingFrame();
      if (!bus->receivedFrame) break;
      vehicle->lightShowProcessFrame(bus->frame.can_id, bus->frame.data);
    }
  }

  uint32_t now = millis();

  if (state == State::Scheduled)
  {
    if ((int32_t)(now - scheduledStartMillis) >= 0)
    {
      startPlayback(now);
    }
  }

  if (state == State::Playing)
  {
    uint32_t elapsed = now - showStartMillis;
    uint32_t frameIndex = (showStepTimeMs > 0) ? (elapsed / showStepTimeMs) : 0;

    if (frameIndex >= showFrameCount)
    {
      finishPlayback();
    }
    else
    {
      currentFrameIndex = frameIndex;
      currentOutputs = showFrames[frameIndex];
    }
  }

  vehicle->lightShowUpdate(currentOutputs);
}

uint32_t LightShowManager::getScheduledRemainingMs() const
{
  if (state != State::Scheduled) return 0;

  uint32_t now = millis();
  int32_t remaining = (int32_t)(scheduledStartMillis - now);
  return remaining > 0 ? (uint32_t)remaining : 0;
}

void LightShowManager::startPlayback(uint32_t now)
{
  state = State::Playing;
  showStartMillis = scheduledStartMillis;
  currentFrameIndex = 0;
  currentOutputs = showLoaded && showFrameCount > 0 ? showFrames[0] : 0;

  // Catch up if we woke up slightly late.
  uint32_t elapsed = now - showStartMillis;
  if (showStepTimeMs > 0 && elapsed >= showStepTimeMs)
  {
    currentFrameIndex = elapsed / showStepTimeMs;
    if (currentFrameIndex < showFrameCount)
    {
      currentOutputs = showFrames[currentFrameIndex];
    }
    else
    {
      finishPlayback();
      return;
    }
  }

  log_i("Lightshow started (%u frames, %u ms step)", showFrameCount, showStepTimeMs);
}

void LightShowManager::finishPlayback()
{
  state = State::Idle;
  currentOutputs = 0;
  currentFrameIndex = 0;
  log_i("Lightshow finished");
}

void LightShowManager::stopInternal()
{
  state = State::Idle;
  currentOutputs = 0;
  currentFrameIndex = 0;
  scheduledStartMillis = 0;
}

void LightShowManager::stop()
{
  stopInternal();
  clearError();
}

int LightShowManager::scheduleInMs(uint32_t delayMs)
{
  clearError();

  if (!modeEnabled)
  {
    setError(409, "Lightshow mode is not enabled");
    return 409;
  }

  if (!showLoaded || showFrameCount == 0)
  {
    setError(400, "No lightshow is loaded");
    return 400;
  }

  stopInternal();
  scheduledStartMillis = millis() + delayMs;
  state = State::Scheduled;

  log_i("Lightshow scheduled in %u ms", delayMs);
  return 200;
}

int LightShowManager::scheduleAtEpochMs(uint64_t epochMs)
{
  clearError();

  struct timeval tv;
  gettimeofday(&tv, nullptr);
  uint64_t nowEpochMs = (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);

  // Sanity check that NTP has set the clock.
  if (nowEpochMs < 1700000000000ULL)
  {
    setError(503, "System time is not synchronized (wait for NTP)");
    return 503;
  }

  if (epochMs <= nowEpochMs)
  {
    if (nowEpochMs - epochMs > 2000ULL)
    {
      setError(400, "Scheduled time is in the past");
      return 400;
    }
    return scheduleInMs(0);
  }

  uint64_t delayMs = epochMs - nowEpochMs;
  if (delayMs > 0x7FFFFFFFULL)
  {
    setError(400, "Scheduled time is too far in the future");
    return 400;
  }

  return scheduleInMs((uint32_t)delayMs);
}

void LightShowManager::resetPendingUpload()
{
  cleanupPendingUpload();

  uploadActive = false;
  uploadFailed = false;
  uploadErrorStatus = 400;
  uploadBytesProcessed = 0;
  uploadTotalSize = 0;

  headerPrefixLen = 0;
  memset(headerPrefix, 0, sizeof(headerPrefix));

  pendingHeader = nullptr;
  pendingHeaderSize = 0;
  pendingHeaderFilled = 0;
  headerComplete = false;
  headerParsed = false;

  pendingFrames = nullptr;
  pendingFrameCount = 0;
  pendingChannelCount = 0;
  pendingStepTimeMs = 0;
  pendingExpectedFrameBytes = 0;
  pendingFrameBytesReceived = 0;
  pendingFrameIndex = 0;
  pendingChannelIndex = 0;
  pendingFrameMask = 0;

  for (uint8_t i = 0; i < LIGHTSHOW_MAPPED_CHANNEL_COUNT; i++)
  {
    mappedChannels[i].dataIndex = -1;
  }
}

void LightShowManager::cleanupPendingUpload()
{
  if (pendingHeader)
  {
    free(pendingHeader);
    pendingHeader = nullptr;
  }

  if (pendingFrames)
  {
    free(pendingFrames);
    pendingFrames = nullptr;
  }
}

void LightShowManager::setUploadError(int httpStatus, const char *message)
{
  uploadErrorStatus = httpStatus;
  uploadFailed = true;
  snprintf(errorBuffer, sizeof(errorBuffer), "%s", message ? message : "Unknown upload error");
}

void LightShowManager::beginPendingUpload()
{
  resetPendingUpload();
  uploadActive = true;
}

void LightShowManager::processUploadChunk(const uint8_t *data, size_t len, size_t index, size_t total)
{
  if (index == 0)
  {
    beginPendingUpload();
    uploadTotalSize = total;

    if (modeEnabled && state == State::Playing)
    {
      setUploadError(409, "Lightshow is currently playing");
      return;
    }
  }

  if (!uploadActive)
  {
    uploadActive = true;
    setUploadError(400, "Invalid upload");
    return;
  }

  if (uploadFailed)
  {
    return;
  }

  if (index != uploadBytesProcessed)
  {
    setUploadError(400, "Upload data is out of order");
    return;
  }

  for (size_t i = 0; i < len; i++)
  {
    processUploadByte(data[i]);
    if (uploadFailed) return;
  }

  uploadBytesProcessed += len;
}

void LightShowManager::processUploadByte(uint8_t value)
{
  if (!headerComplete)
  {
    if (headerPrefixLen < sizeof(headerPrefix))
    {
      headerPrefix[headerPrefixLen++] = value;
      if (headerPrefixLen == sizeof(headerPrefix))
      {
        pendingHeaderSize = readUInt16LE(&headerPrefix[4]);

        if (pendingHeaderSize < 8 || pendingHeaderSize > LIGHTSHOW_MAX_HEADER_SIZE)
        {
          setUploadError(400, "Invalid FSEQ header size");
          return;
        }

        pendingHeader = (uint8_t *)allocateFrameBuffer(pendingHeaderSize);
        if (!pendingHeader)
        {
          setUploadError(413, "Not enough memory for FSEQ header");
          return;
        }

        memcpy(pendingHeader, headerPrefix, sizeof(headerPrefix));
        pendingHeaderFilled = sizeof(headerPrefix);

        if (pendingHeaderSize == sizeof(headerPrefix))
        {
          headerComplete = true;
          if (!parseUploadHeader()) return;
        }
      }
      return;
    }

    if (pendingHeaderFilled < pendingHeaderSize)
    {
      pendingHeader[pendingHeaderFilled++] = value;

      if (pendingHeaderFilled == pendingHeaderSize)
      {
        headerComplete = true;
        if (!parseUploadHeader()) return;
      }
    }

    return;
  }

  handleFrameByte(value);
}

bool LightShowManager::parseUploadHeader()
{
  if (!pendingHeader || pendingHeaderSize < 20)
  {
    setUploadError(400, "FSEQ header is truncated");
    return false;
  }

  if (!((pendingHeader[0] == 'P' || pendingHeader[0] == 'F') &&
        pendingHeader[1] == 'S' &&
        pendingHeader[2] == 'E' &&
        pendingHeader[3] == 'Q'))
  {
    setUploadError(400, "Not an FSEQ file");
    return false;
  }

  uint8_t majorVersion = pendingHeader[7];
  uint8_t minorVersion = pendingHeader[6];

  if (majorVersion != 1 && majorVersion != 2)
  {
    setUploadError(415, "Unsupported FSEQ version (use xLights FSEQ V2 Uncompressed)");
    return false;
  }

  pendingChannelCount = readUInt32LE(&pendingHeader[10]);
  pendingFrameCount = readUInt32LE(&pendingHeader[14]);
  pendingStepTimeMs = pendingHeader[18];

  if (pendingChannelCount == 0 || pendingFrameCount == 0 || pendingStepTimeMs == 0)
  {
    setUploadError(400, "Invalid FSEQ frame/channel/step information");
    return false;
  }

  if (pendingFrameCount > LIGHTSHOW_MAX_FRAMES)
  {
    setUploadError(413, "Lightshow has too many frames");
    return false;
  }

  uint32_t sparseRangeCount = 0;
  uint32_t sparseRangeOffset = 0;

  if (majorVersion == 2)
  {
    if (pendingHeaderSize < 32)
    {
      setUploadError(400, "FSEQ v2 header is truncated");
      return false;
    }

    uint8_t compressionType = pendingHeader[20] & 0x0F;
    if (compressionType != 0)
    {
      setUploadError(415, "Compressed FSEQ is not supported (export V2 Uncompressed from xLights)");
      return false;
    }

    uint32_t compressionBlocks = ((uint32_t)(pendingHeader[20] >> 4) << 8) | pendingHeader[21];
    sparseRangeCount = pendingHeader[22];

    uint64_t rangeOffset64 = 32ULL + (uint64_t)compressionBlocks * 8ULL;
    uint64_t rangeEnd64 = rangeOffset64 + (uint64_t)sparseRangeCount * 6ULL;

    if (rangeEnd64 > pendingHeaderSize)
    {
      setUploadError(400, "FSEQ sparse range table is truncated");
      return false;
    }

    sparseRangeOffset = (uint32_t)rangeOffset64;
  }

  uint64_t expectedDataSize = (uint64_t)pendingChannelCount * (uint64_t)pendingFrameCount;
  uint64_t expectedTotalSize = (uint64_t)pendingHeaderSize + expectedDataSize;

  if (uploadTotalSize > 0 && (uint64_t)uploadTotalSize != expectedTotalSize)
  {
    setUploadError(400, "FSEQ size does not match header");
    return false;
  }

  if (pendingFrameCount > 0)
  {
    pendingFrames = (uint8_t *)allocateFrameBuffer(pendingFrameCount);
    if (!pendingFrames)
    {
      setUploadError(413, "Not enough memory for lightshow frames");
      return false;
    }
    memset(pendingFrames, 0, pendingFrameCount);
  }

  pendingExpectedFrameBytes = expectedDataSize;

  for (uint8_t i = 0; i < LIGHTSHOW_MAPPED_CHANNEL_COUNT; i++)
  {
    mappedChannels[i].dataIndex = -1;
  }

  if (majorVersion == 2 && sparseRangeCount > 0)
  {
    uint64_t cumulativeOffset = 0;

    for (uint32_t i = 0; i < sparseRangeCount; i++)
    {
      const uint8_t *range = &pendingHeader[sparseRangeOffset + i * 6];
      uint32_t rangeStart = readUInt24LE(&range[0]);
      uint32_t rangeLength = readUInt24LE(&range[3]);

      for (uint8_t m = 0; m < LIGHTSHOW_MAPPED_CHANNEL_COUNT; m++)
      {
        uint8_t xlightsChannel = mappedChannels[m].xlightsChannel;
        if (xlightsChannel == 0) continue;

        uint32_t zeroBasedChannel = xlightsChannel - 1;
        if (zeroBasedChannel >= rangeStart &&
            zeroBasedChannel - rangeStart < rangeLength)
        {
          mappedChannels[m].dataIndex = (int32_t)(cumulativeOffset + (zeroBasedChannel - rangeStart));
        }
      }

      cumulativeOffset += rangeLength;
    }

    if (cumulativeOffset != pendingChannelCount)
    {
      setUploadError(400, "Sparse range length does not match channel count");
      return false;
    }
  }
  else
  {
    for (uint8_t m = 0; m < LIGHTSHOW_MAPPED_CHANNEL_COUNT; m++)
    {
      uint8_t xlightsChannel = mappedChannels[m].xlightsChannel;
      if (xlightsChannel == 0) continue;

      uint32_t zeroBasedChannel = xlightsChannel - 1;
      if (zeroBasedChannel < pendingChannelCount)
      {
        mappedChannels[m].dataIndex = (int32_t)zeroBasedChannel;
      }
    }
  }

  headerParsed = true;
  log_i(
    "FSEQ v%u.%u loaded: %u channels, %u frames, %u ms/frame",
    majorVersion, minorVersion, pendingChannelCount, pendingFrameCount, pendingStepTimeMs
  );

  if (pendingExpectedFrameBytes == 0)
  {
    setUploadError(400, "FSEQ contains no frame data");
    return false;
  }

  return true;
}

void LightShowManager::handleFrameByte(uint8_t value)
{
  if (!headerParsed || !pendingFrames) return;

  if (pendingFrameBytesReceived >= pendingExpectedFrameBytes)
  {
    setUploadError(400, "Unexpected trailing data in FSEQ file");
    return;
  }

  for (uint8_t m = 0; m < LIGHTSHOW_MAPPED_CHANNEL_COUNT; m++)
  {
    if (mappedChannels[m].dataIndex >= 0 &&
        (uint32_t)mappedChannels[m].dataIndex == pendingChannelIndex &&
        value >= LIGHTSHOW_INTENSITY_THRESHOLD)
    {
      pendingFrameMask |= mappedChannels[m].outputMask;
    }
  }

  pendingChannelIndex++;
  pendingFrameBytesReceived++;

  if (pendingChannelIndex >= pendingChannelCount)
  {
    if (pendingFrameIndex >= pendingFrameCount)
    {
      setUploadError(400, "Too many frames in FSEQ file");
      return;
    }

    pendingFrames[pendingFrameIndex++] = pendingFrameMask;
    pendingFrameMask = 0;
    pendingChannelIndex = 0;
  }
}

int LightShowManager::finishUpload()
{
  if (!uploadActive)
  {
    setError(400, "No lightshow data was uploaded");
    cleanupPendingUpload();
    return 400;
  }

  if (uploadFailed)
  {
    int status = uploadErrorStatus;
    cleanupPendingUpload();
    uploadActive = false;
    return status;
  }

  if (!headerComplete || !headerParsed)
  {
    setError(400, "Uploaded FSEQ file is incomplete");
    cleanupPendingUpload();
    uploadActive = false;
    return 400;
  }

  if (pendingFrameBytesReceived != pendingExpectedFrameBytes || pendingFrameIndex != pendingFrameCount)
  {
    setError(400, "Uploaded FSEQ file is incomplete");
    cleanupPendingUpload();
    uploadActive = false;
    return 400;
  }

  // Successful upload: replace the loaded show and cancel any schedule.
  if (showFrames)
  {
    free(showFrames);
  }

  showFrames = pendingFrames;
  pendingFrames = nullptr;
  showFrameCount = pendingFrameCount;
  showStepTimeMs = pendingStepTimeMs;
  showDurationMs = (uint32_t)((uint64_t)showFrameCount * (uint64_t)showStepTimeMs);
  showLoaded = true;

  if (state == State::Scheduled)
  {
    state = State::Idle;
    currentOutputs = 0;
    currentFrameIndex = 0;
  }

  cleanupPendingUpload();
  uploadActive = false;
  clearError();

  log_i("Lightshow uploaded: %u frames, %u ms total", showFrameCount, showDurationMs);
  return 200;
}

LightShowManager GlobalLightShowManager;
