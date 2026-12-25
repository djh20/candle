#pragma once

#include <stdint.h>

// Output state bits used by the lightshow implementation.
#define LIGHTSHOW_OUTPUT_HEADLIGHTS 0x01
#define LIGHTSHOW_OUTPUT_PARKING_LIGHTS 0x02
#define LIGHTSHOW_OUTPUT_WIPERS 0x04

// xLights channel mapping (xLights channels are 1-based).
// Add or change these when more outputs are supported.
#define LIGHTSHOW_XLIGHTS_CHANNEL_HEADLIGHTS 1
#define LIGHTSHOW_XLIGHTS_CHANNEL_PARKING_LIGHTS 2
#define LIGHTSHOW_XLIGHTS_CHANNEL_WIPERS 3

// A channel is considered "on" at or above this intensity (0-255).
#define LIGHTSHOW_INTENSITY_THRESHOLD 128
