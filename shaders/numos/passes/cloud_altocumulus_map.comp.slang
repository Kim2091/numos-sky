// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Altocumulus map bake (lib/cloud_altocumulus.slangh). Fills mip 0 of the tiling RGBA8 map:
//
//   R: cloudlets in [0, 1]: kCells^2 soft domes, each with its own place, size and height, run together
//      where they touch and frayed by fine noise.
//   G: ripples in [0, 1]: rolls across the map's x axis, bent, and broken along their length.
//   B: patches, spread evenly over [0, 1]; the coverage threshold opens the sky between them at run time.
//   A: fine noise, which frays the edges at a small scale and varies the cloud at a large one.
//
// The lattices wrap, so the map tiles exactly. Baked when the layer is first used and when
// cloudAltocumulusNoiseSeed changes; coverage, size, height and wind are applied where it is read.

#include "numos/util/shader_types.h"
#include "numos/lib/atmosphere_args.h"

layout(binding = 0)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = 1, rgba8)
RWTexture2D<float4> altocumulusMapOutput;

#include "numos/lib/cloud_sheet_noise.slangh"

// Must match kAltocumulusCellsPerTile in lib/cloud_altocumulus.slangh.
static const int kCells = 32;
static const float kRipples = 24.0f;

// A soft union of one dome per cell.
float cloudletDomes(vec2 uv, uint seed) {
  const vec2 p = uv * float(kCells);
  const int2 cell = int2(floor(p));
  const vec2 f = p - floor(p);
  float clear = 1.0f;
  for (int j = -1; j <= 1; ++j) {
    for (int i = -1; i <= 1; ++i) {
      const int2 other = cell + int2(i, j);
      const vec2 place = vec2(cloudSheetHash(other, int2(kCells), seed), cloudSheetHash(other, int2(kCells), seed + 1u)) * 0.8f + 0.1f;
      const float size = cloudSheetHash(other, int2(kCells), seed + 2u);
      const vec2 d = (vec2(i, j) + place - f) / (0.55f + 0.5f * size);
      const float dome = saturate(1.0f - dot(d, d));
      clear *= 1.0f - dome * dome * (0.35f + 0.6f * size);
    }
  }
  return 1.0f - clear;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID) {
  uint2 size;
  altocumulusMapOutput.GetDimensions(size.x, size.y);
  if (any(pixel >= size)) {
    return;
  }
  const uint seed = uint(atmosphereArgs.cloudAltocumulusNoiseSeed);
  const vec2 uv = (vec2(pixel) + 0.5f) / vec2(size);
  // A slow warp bends rows of cloudlets, a fine one frays each of them.
  const vec2 slow = vec2(cloudSheetFbm(uv, int2(12), 4u, seed + 100u), cloudSheetFbm(uv, int2(12), 4u, seed + 200u)) - 0.5f;
  const vec2 fine = vec2(cloudSheetFbm(uv, int2(80), 3u, seed + 300u), cloudSheetFbm(uv, int2(80), 3u, seed + 400u)) - 0.5f;
  const vec2 warped = uv + slow * 0.05f + fine * 0.03f;
  const float cloudlets = cloudletDomes(warped, seed + 500u);

  const float roll = 0.5f + 0.5f * cos(2.0f * 3.14159265f * kRipples * (uv.x + slow.x * 0.16f + fine.x * 0.02f));
  const float ripples = roll * smoothstep(0.30f, 0.66f, cloudSheetFbm(warped, int2(18, 30), 3u, seed + 600u));

  // The noise is close to a normal distribution; the logistic curve is its share below a value.
  const float patchNoise = cloudSheetFbm(uv + slow * 0.05f, int2(4, 5), 5u, seed + 700u);
  const float patches = 1.0f / (1.0f + exp(-1.7f * (patchNoise - 0.5f) / 0.105f));
  const float detail = saturate(0.5f + (cloudSheetFbm(uv, int2(24), 5u, seed + 800u) - 0.5f) * 2.2f);
  altocumulusMapOutput[pixel] = vec4(cloudlets, ripples, patches, detail);
}
