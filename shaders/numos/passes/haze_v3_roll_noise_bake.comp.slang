// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the rolling fog's noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3_roll_noise.h), baked once
// when the setting turns on. Texel i holds the rolling fog's gradient noise at lattice point i / texels per cell, with
// the volume's period (hazeNoise3Period), times the gain that gives the trilinear read the hashed noise's spread, stored
// in 8 bits over +-HAZE_ROLL_NOISE_RANGE / 2.
// A fixed pattern with no inputs.
//
// Dispatch: 8x8x8 threads, (HAZE_ROLL_NOISE_SIZE / 8)^3 groups.

#include "numos/lib/haze_v3.slangh"

layout(binding = HAZE_ROLL_NOISE_BAKE_OUTPUT, r8)
RWTexture3D<float> rollNoiseOutput;

[shader("compute")]
[numthreads(8, 8, 8)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id >= uint3(HAZE_ROLL_NOISE_SIZE))) {
    return;
  }
  const vec3 p = vec3(id) * (1.0f / float(HAZE_ROLL_NOISE_TEXELS_PER_CELL));
  const float n = HAZE_ROLL_NOISE_GAIN * hazeNoise3Period(p, HAZE_ROLL_NOISE_PERIOD_CELLS);
  rollNoiseOutput[id] = saturate(n / HAZE_ROLL_NOISE_RANGE + 0.5f);
}
