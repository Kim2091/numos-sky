// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Cloud sky-light LUT, ring means.
//
// The cloud sky-light LUT (cloud_sky_transmittance_lut.comp.slang) holds the clouds' light and their
// transmittance per direction in its upper half. The sky ends at the horizon, and its directional readers
// keep off the lower half (sampleSkyAmbientForVolume). This pass fills the lower half with the upper
// half's means around the azimuth, mirrored about the horizon: row (height - 1 - r) is the mean of row r,
// in every column, so one bilinear tap at (any u, 1 - v) reads the clouds over the whole ring at
// elevation v. A row's cells cover equal solid angles, so the mean is a plain one. Without clouds the
// upper half is (0, 1), and so are the means.
//
// For the haze's sky light (haze_v3.slangh, hazeCloudSkyRing): a flat layer's sky light is a sum over
// rings, and a few taps of a patchy cloud field do not stand for a ring.
//
// Runs after cloud_sky_transmittance_lut, on the same texture: one group, a thread per lower cell.

#include "numos/lib/atmosphere_common.slangh"

layout(binding = 0, rgba16f)
RWTexture2D<float4> cloudSkyTransmittanceLut;

// Must match Renderer::Impl::kCloudSkyTransmittanceLutWidth/Height in src/renderer_impl.h.
#define CLOUD_SKY_LUT_WIDTH 32
#define CLOUD_SKY_LUT_UPPER_ROWS 8

[shader("compute")]
[numthreads(CLOUD_SKY_LUT_WIDTH, CLOUD_SKY_LUT_UPPER_ROWS, 1)]
void main(uint2 threadId : SV_DispatchThreadID) {
  const uint width = CLOUD_SKY_LUT_WIDTH;
  const uint height = 2u * CLOUD_SKY_LUT_UPPER_ROWS;
  if (threadId.x >= width || threadId.y >= height / 2u) {
    return;
  }
  // Opacity is averaged, as the cells were reduced: a clear ring sums exact zeros and stores exactly 1.
  const uint row = height - 1u - threadId.y;
  vec4 sum = vec4(0.0f);
  for (uint i = 0u; i < width; ++i) {
    const vec4 cell = cloudSkyTransmittanceLut[uint2(i, row)];
    sum += vec4(cell.rgb, 1.0f - cell.a);
  }
  sum /= float(width);
  cloudSkyTransmittanceLut[threadId] = vec4(max(sum.rgb, vec3(0.0f)), saturate(1.0f - sum.a));
}
