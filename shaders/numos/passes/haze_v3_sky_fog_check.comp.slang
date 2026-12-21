// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the sky fog LUT and the cloud fog shortcut against the full far fog (rtx.atmosphere.hazeSkyFogLutCheck; a
// test, off by default).
//
// One thread per sample of a HAZE_SKY_FOG_CHECK_SAMPLES_X x _Y grid over this frame's screen (the composite's ray,
// unjittered), the directions a composite reads. Each evaluates the sky's fog as numosHazeSkyFog works it out with the
// fog light table off (hazeFarFog from the near field's end, and hazeGroundLevelFogFar below the horizon) and compares:
// the LUT's in-scatter (hazeSkyFogLutRead with the closed-form transmittance), and for a climbing ray and clouds at
// HAZE_SKY_FOG_CHECK_CLOUD_STEPS depths of the cloud layer past the range that pass the shortcut's
//   test (numosHazeFogCloudTakesSkyFog: under 1e-4 of the fog's optical depth past the cloud), the fog to the cloud
//   (hazeFarFog from the range to the cloud) against the sky's fog the shortcut takes instead.
// The categories are listed in lib/haze_v3_sky_fog_lut.h.
// Counts the relative difference per category and screen cell (lib/haze_v3_sky_fog_lut.h, HAZE_SKY_FOG_CHECK_*).

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/lib/haze_v3_sky_fog_lut.slangh"

layout(binding = HAZE_SKY_FOG_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_SKY_FOG_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_SKY_FOG_TRANSMITTANCE)
Texture2D<float4> transmittanceLut;

layout(binding = HAZE_SKY_FOG_SKY_VIEW)
Texture2D<float4> skyViewLut;

layout(binding = HAZE_SKY_FOG_CLOUD_SKY)
Texture2D<float4> cloudSkyLut;

layout(binding = HAZE_SKY_FOG_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_SKY_FOG_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_SKY_FOG_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_SKY_FOG_FAR_SCATTER)
Texture3D<float4> farScatter;

layout(binding = HAZE_SKY_FOG_FAR_TRANSMITTANCE)
Texture3D<float4> farTransmittance;

layout(binding = HAZE_SKY_FOG_CHECK_LUT)
Texture2D<float4> skyFogLut;

layout(binding = HAZE_SKY_FOG_CHECK_STATS)
RWStructuredBuffer<uint> stats;

// The error |error| against the size `reference` (max over channels).
void hazeSkyFogRecordError(uint category, uint cell, vec3 reference, vec3 error, bool finite) {
  const float value = max(max(abs(reference.x), abs(reference.y)), abs(reference.z));
  const vec3 d = abs(error);
  float err = max(max(d.x, d.y), d.z);
  const vec3 other = finite ? vec3(0.0f) : vec3(1e30f);
  if (!(value > 0.0f) && !(err > 0.0f) && all(isfinite(other))) {
    return;  // no light either way
  }
  float rel = err / max(value, 1e-30f);
  if (!isfinite(rel) || !all(isfinite(other))) {
    rel = 1e30f;
    err = 1e30f;
  }
  const uint base = category * HAZE_SKY_FOG_CHECK_STRIDE;
  InterlockedAdd(stats[base + 0u], 1u);
  InterlockedMax(stats[base + 1u], asuint(min(rel, 1e30f)));  // non-negative floats order as their bits
  if (rel > 1e-3f) InterlockedAdd(stats[base + 2u], 1u);
  if (rel > 2.5e-3f) InterlockedAdd(stats[base + 3u], 1u);
  if (rel > 5e-3f) InterlockedAdd(stats[base + 4u], 1u);
  if (rel > 1e-2f) InterlockedAdd(stats[base + 5u], 1u);
  InterlockedMax(stats[base + 6u], asuint(min(err, 1e30f)));
  InterlockedMax(stats[base + 7u], asuint(min(value, 1e30f)));
  InterlockedMax(stats[base + HAZE_SKY_FOG_CHECK_HEADER + cell], asuint(min(rel, 1e30f)));
}

void hazeSkyFogRecord(uint category, uint cell, vec3 direct, vec3 other) {
  hazeSkyFogRecordError(category, cell, direct, other - direct, all(isfinite(other)));
}

// numosHazeSkyFog with the table off.
vec3 hazeSkyFogFull(vec3 dirYUp, float startWorld, AtmosphereArgs args, out float fogT) {
  const float groundKm = hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args);
  if (groundKm < kHazeInfiniteKm) {
    float t;
    vec3 fog = hazeFarFog(dirYUp, startWorld, numosAirKmToWorld(groundKm, args), args, transmittanceLut, skyViewLut,
                          cloudSkyLut, lutSampler, cloudShadowMap, cloudSampler, farScatter, farTransmittance, lutSampler, t);
    float groundT;
    fog += t * hazeGroundLevelFogFar(dirYUp, groundKm, args, transmittanceLut, skyViewLut, cloudSkyLut, lutSampler,
                                     farScatter, farTransmittance, lutSampler, groundT);
    fogT = t * groundT;  // numosHazeSkyFog's levelT is hazeGroundLevelFogFar's out
    return fog;
  }
  return hazeFarFog(dirYUp, startWorld, 1e30f, args, transmittanceLut, skyViewLut, cloudSkyLut, lutSampler, cloudShadowMap,
                    cloudSampler, farScatter, farTransmittance, lutSampler, fogT);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  if (any(id >= uint2(HAZE_SKY_FOG_CHECK_SAMPLES_X, HAZE_SKY_FOG_CHECK_SAMPLES_Y)) || !hazeV3Active(args)) {
    return;
  }
  const vec2 screenUV = (vec2(id) + 0.5f) / vec2(HAZE_SKY_FOG_CHECK_SAMPLES_X, HAZE_SKY_FOG_CHECK_SAMPLES_Y);
  const uint cell = (id.y * HAZE_SKY_FOG_CHECK_CELLS_Y / HAZE_SKY_FOG_CHECK_SAMPLES_Y) * HAZE_SKY_FOG_CHECK_CELLS_X
                  + id.x * HAZE_SKY_FOG_CHECK_CELLS_X / HAZE_SKY_FOG_CHECK_SAMPLES_X;
  const CameraDirections ray = cameraScreenUVToDirection(atmosphereCamera, screenUV, false);
  const vec3 dirYUp = normalize(worldToAtmosphereYUp(ray.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0u));
  const float rangeDistance = args.apFroxelRange / max(abs(ray.viewDirection.z), 1e-6f);
  const float nearDistance = min(rangeDistance, numosAirKmToWorld(hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args), args));

  uint lutWidth;
  uint lutHeight;
  skyFogLut.GetDimensions(lutWidth, lutHeight);
  const bool lut = lutWidth >= 3u && lutHeight >= 6u;

  float skyT;
  const vec3 sky = hazeSkyFogFull(dirYUp, nearDistance, args, skyT);
  // The clear sky behind the fog (no sun disc): the pixel's size, with the fog over it.
  const vec3 behind = sampleSkyViewLutAboveHorizon(dirYUp, skyHorizonMu(args), skyViewLut, lutSampler);
  const vec3 pixel = sky + skyT * behind;
  if (lut && hazeSkyFogLutCovers(dirYUp, args)) {  // the composite works the sliver under the horizon out itself
    float farT;
    float levelT;
    hazeSkyFogTransmittances(dirYUp, nearDistance, args, farT, levelT);
    const float t = farT * levelT;
    const vec3 fromLut = hazeSkyFogLutRead(skyFogLut, lutSampler, dirYUp, farT, levelT, args);
    hazeSkyFogRecord(0u, cell, sky, fromLut);
    hazeSkyFogRecordError(1u, cell, pixel, fromLut + t * behind - pixel, all(isfinite(fromLut)));
  }

  if (!(dirYUp.y > 0.0f) || args.hazeTestMedium != kHazeTestOff) {
    return;
  }
  // The shortcut's sky fog starts at the range (numosHazeFogCloud), which is the near field's end for a climbing ray.
  const float total = hazeFogOpticalDepth(dirYUp, rangeDistance, 1e30f, args);
  for (uint k = 0u; k < HAZE_SKY_FOG_CHECK_CLOUD_STEPS; ++k) {
    const float altitude = args.cloudAltitude + args.cloudThickness * float(k) / float(HAZE_SKY_FOG_CHECK_CLOUD_STEPS - 1u);
    const float km = (altitude - args.cameraWorldPosYUpKm.y) / dirYUp.y;
    const float cloudWorld = numosKmToWorld(km, args);
    if (!(km > 0.0f) || !(cloudWorld > rangeDistance)) {
      continue;
    }
    const float past = hazeFogOpticalDepth(dirYUp, cloudWorld, 1e30f, args);
    if (!(past <= 1e-4f * total)) {
      continue;  // the shortcut does not apply: the fog to the cloud as before
    }
    float cloudT;
    const vec3 cloudFog = hazeFarFog(dirYUp, rangeDistance, cloudWorld, args, transmittanceLut, skyViewLut, cloudSkyLut,
                                     lutSampler, cloudShadowMap, cloudSampler, farScatter, farTransmittance, lutSampler, cloudT);
    const vec3 cloudPixel = cloudFog + cloudT * behind;
    hazeSkyFogRecord(2u, cell, cloudFog, sky);
    hazeSkyFogRecordError(3u, cell, cloudPixel, sky + skyT * behind - cloudPixel, all(isfinite(sky)));
    hazeSkyFogRecordError(4u, cell, vec3(1.0f), vec3(skyT - cloudT), isfinite(skyT));
    if (lut) {
      float farT;
      float levelT;
      hazeSkyFogTransmittances(dirYUp, rangeDistance, args, farT, levelT);
      const float t = farT * levelT;
      const vec3 fromLut = hazeSkyFogLutRead(skyFogLut, lutSampler, dirYUp, farT, levelT, args);
      hazeSkyFogRecordError(5u, cell, cloudPixel, fromLut + t * behind - cloudPixel, all(isfinite(fromLut)));
    }
  }
}
