#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "../maxwell/kirby_shadow_receivers.h"

// Position sums are signed fixed-point world coordinates, not averaged perspective depth.
// Maximum radiance is independent of screen coverage and confidence.
typedef struct {
    uint64_t weight, x, y, depth, red, green, blue, energy, spread, maximum;
} KirbyEmitterMoments;

typedef struct {
    float position[4];  // xyz in world space, w is the emitter's radius
    float color_energy[4];
    float stability[4]; // xyz: per-source fire compensation, w: confidence (0: immediate/unfiltered).
} KirbyLocalLight;

typedef struct {
    KirbyLocalLight light;
    uint64_t family;
} KirbyLightObservation;

bool kirby_light_observation(const KirbyEmitterMoments *samples, const float unused[16],
                             uint64_t family, KirbyLightObservation *out);
