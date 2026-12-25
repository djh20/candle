#pragma once

#include <Arduino.h>
#include <stdint.h>
#include "lightshow_types.h"

class LightShowManager
{
  public:
    void begin();
    void loop();

    bool isModeEnabled() const { return modeEnabled; }
    bool isSupported();

    bool setModeEnabled(bool enabled);
    const char *getLastError() const { return errorBuffer; }

    // Streaming FSEQ upload (raw binary body or multipart file upload).
    void processUploadChunk(const uint8_t *data, size_t len, size_t index, size_t total);
    int finishUpload();

    // Schedule / playback control.
    int scheduleAtEpochMs(uint64_t epochMs);
    int scheduleInMs(uint32_t delayMs);
    void stop();

    bool isShowLoaded() const { return showLoaded; }
    uint32_t getFrameCount() const { return showLoaded ? showFrameCount : 0; }
    uint16_t getStepTimeMs() const { return showLoaded ? showStepTimeMs : 0; }
    uint32_t getDurationMs() const { return showLoaded ? showDurationMs : 0; }
    const char *getStateString() const;
    uint8_t getCurrentOutputs() const { return currentOutputs; }
    uint32_t getCurrentFrame() const { return currentFrameIndex; }
    uint32_t getScheduledRemainingMs() const;
    bool isScheduled() const { return state == State::Scheduled; }
    bool isPlaying() const { return state == State::Playing; }

  private:
    enum class State
    {
      Idle,
      Scheduled,
      Playing
    };

    struct MappedChannel
    {
      uint8_t xlightsChannel; // 1-based channel number in xLights
      uint8_t outputMask;
      int32_t dataIndex; // byte index within an uncompressed FSEQ frame, or -1 if absent
    };

    void setError(int httpStatus, const char *message);
    void clearError();

    // Upload helpers.
    void resetPendingUpload();
    void cleanupPendingUpload();
    void setUploadError(int httpStatus, const char *message);
    void beginPendingUpload();
    void processUploadByte(uint8_t value);
    bool parseUploadHeader();
    void handleFrameByte(uint8_t value);

    // Playback helpers.
    void stopInternal();
    void startPlayback(uint32_t now);
    void finishPlayback();

    bool modeEnabled = false;
    State state = State::Idle;
    char errorBuffer[128] = {};

    // Loaded lightshow.
    bool pendingDisable = false;
    bool showLoaded = false;
    uint8_t *showFrames = nullptr;
    uint32_t showFrameCount = 0;
    uint16_t showStepTimeMs = 0;
    uint32_t showDurationMs = 0;

    // Playback state.
    uint32_t scheduledStartMillis = 0;
    uint32_t showStartMillis = 0;
    uint32_t currentFrameIndex = 0;
    uint8_t currentOutputs = 0;

    // Pending upload state (kept separate so a bad upload cannot corrupt the loaded show).
    bool uploadActive = false;
    bool uploadFailed = false;
    int uploadErrorStatus = 400;
    size_t uploadBytesProcessed = 0;
    size_t uploadTotalSize = 0;

    uint8_t headerPrefix[8] = {};
    uint8_t headerPrefixLen = 0;

    uint8_t *pendingHeader = nullptr;
    uint32_t pendingHeaderSize = 0;
    uint32_t pendingHeaderFilled = 0;
    bool headerComplete = false;
    bool headerParsed = false;

    uint8_t *pendingFrames = nullptr;
    uint32_t pendingFrameCount = 0;
    uint32_t pendingChannelCount = 0;
    uint16_t pendingStepTimeMs = 0;
    uint64_t pendingExpectedFrameBytes = 0;
    uint64_t pendingFrameBytesReceived = 0;
    uint32_t pendingFrameIndex = 0;
    uint32_t pendingChannelIndex = 0;
    uint8_t pendingFrameMask = 0;

    MappedChannel mappedChannels[LIGHTSHOW_MAPPED_CHANNEL_COUNT] = {};
};

extern LightShowManager GlobalLightShowManager;
