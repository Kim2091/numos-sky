// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the fog light table against the full model (rtx.atmosphere.hazeFogLightTableCheck; a test, off by default).
//
// One thread per point of a fixed set around the camera: 64 azimuths x 32 elevations (even in solid angle) x 16
// distances from 1 m to 20 km, in the haze's own kilometres. Each point takes its medium, its sun (cloud shadow
// included) and its sun's fog column as the lit medium does, and a sky visibility of 1 or 0.43; with layers (rolling
// fog) a column scale between 1/8 and 8. It evaluates, from the table and from the full model:
//   0: hazeSource and hazeSourceWithoutSunLobe (the lit medium), viewed along the point's ray and its mirror image;
//   1: hazeFogSourcePerExtinction (the far fog's, the ground level's and the secondary segments' nodes);
//   2: hazeFarFog from the froxel range and from the camera to the end of the fog (distance indices 0 and 1);
//   3: hazeSegment with its air, from the camera and from a point 200 m out, 3 km and to the sky (indices 2 to 5);
//   4: hazeGroundLevelFogFar for rays below the horizon (index 6).
// and counts the relative difference per category (lib/haze_v3_fog_light_table.h, HAZE_FLT_CHECK_*).

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_FLT_CHECK_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_FLT_CHECK_TABLE)
Texture2D<float4> fogLightTable;

layout(binding = HAZE_FLT_CHECK_TRANSMITTANCE)
Texture2D<float4> transmittanceLut;

layout(binding = HAZE_FLT_CHECK_SKY_VIEW)
Texture2D<float4> skyViewLut;

layout(binding = HAZE_FLT_CHECK_CLOUD_SKY)
Texture2D<float4> cloudSkyLut;

layout(binding = HAZE_FLT_CHECK_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_FLT_CHECK_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_FLT_CHECK_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_FLT_CHECK_FAR_SCATTER)
Texture3D<float4> farScatter;

layout(binding = HAZE_FLT_CHECK_FAR_TRANSMITTANCE)
Texture3D<float4> farTransmittance;

layout(binding = HAZE_FLT_CHECK_STATS)
RWStructuredBuffer<uint> stats;

void hazeFltRecord(uint category, vec3 direct, vec3 tabled) {
  const float value = max(max(abs(direct.x), abs(direct.y)), abs(direct.z));
  const vec3 d = abs(direct - tabled);
  float err = max(max(d.x, d.y), d.z);
  if (!(value > 0.0f) && !(err > 0.0f) && all(isfinite(tabled))) {
    return;  // no light either way
  }
  float rel = err / max(value, 1e-30f);
  if (!isfinite(rel) || !all(isfinite(tabled))) {
    rel = 1e30f;
    err = 1e30f;
  }
  const uint base = category * HAZE_FLT_CHECK_STRIDE;
  InterlockedAdd(stats[base + 0u], 1u);
  InterlockedMax(stats[base + 1u], asuint(min(rel, 1e30f)));  // non-negative floats order as their bits
  if (rel > 1e-3f) InterlockedAdd(stats[base + 2u], 1u);
  if (rel > 2.5e-3f) InterlockedAdd(stats[base + 3u], 1u);
  if (rel > 5e-3f) InterlockedAdd(stats[base + 4u], 1u);
  if (rel > 1e-2f) InterlockedAdd(stats[base + 5u], 1u);
  InterlockedMax(stats[base + 6u], asuint(min(err, 1e30f)));
  InterlockedMax(stats[base + 7u], asuint(min(value, 1e30f)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  if (any(id >= uint3(64u, 32u, 16u)) || !hazeV3Active(args) || args.hazeFogLightTable == 0.0f) {
    return;
  }
  HazeFogLightTableTexture table;
  table.table = fogLightTable;
  const float azimuth = 2.0f * kPi * (float(id.x) + 0.5f) / 64.0f;
  const float y = lerp(-0.98f, 0.98f, (float(id.y) + 0.5f) / 32.0f);
  const float flat = sqrt(max(1.0f - y * y, 0.0f));
  const vec3 dirYUp = vec3(flat * cos(azimuth), y, flat * sin(azimuth));
  const vec3 dirWorld = normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
  const float distanceKm = 0.001f * pow(2.0e4f, (float(id.z) + 0.5f) / 16.0f);
  const vec3 worldPos = args.cameraPosition + dirWorld * numosAirKmToWorld(distanceKm, args);
  const float skyVisibility = ((id.x + id.y + id.z) & 1u) != 0u ? 1.0f : 0.43f;

  // The lit medium's source, with a rolling-fog column scale while the table has layers.
  {
    const uint hash = (id.x * 73856093u) ^ (id.y * 19349663u) ^ (id.z * 83492791u);
    const float scale = args.hazeFogLightTable > 1.0f
      ? exp2(lerp(HAZE_FLT_SCALE_MIN_LOG2, HAZE_FLT_SCALE_MAX_LOG2, float(hash & 1023u) / 1023.0f)) : 1.0f;
    s_hazeLayerColumnScale = scale;
    const HazeMedium m = hazeMediumAtRel(dirYUp * distanceKm, args);
    // Not past 80 fog scale heights above the ground level: there the full model's column down to the ground
    // (apExponentialColumn, exp(h / H) over 87 overflows a float) reads 0 or NaN, and the table, built below
    // 69 scale heights, holds the right value. The air's source there differs by a few percent.
    const bool reference = !(m.fogAltitudeKm > 80.0f * args.fogScaleHeightKm);
    const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
    const HazeSun sun = hazeSunLightAt(m, args, transmittanceLut, lutSampler, cloudT);
    const float sunFogTau = hazeSunFogTau(m, args);
    const HazeSkyLight sky = hazeScaleSky(hazeSkyLightAt(m, args, skyViewLut, cloudSkyLut, lutSampler), skyVisibility);
    HazeFogLight light;
    const bool ok = hazeFogLightFromTable(table, m, sun.diffuse, skyVisibility, scale, args, light);
    [unroll]
    for (uint v = 0u; v < 2u; ++v) {
      const vec3 view = v == 0u ? dirYUp : vec3(dirYUp.x, -dirYUp.y, -dirYUp.z);
      const vec3 direct = hazeSource(m, view, sun, sunFogTau, sky, args);
      const vec3 directNoLobe = hazeSourceWithoutSunLobe(m, view, sun, sunFogTau, sky, args);
      const vec3 directFog = hazeFogSourcePerExtinction(m, view, sun, sunFogTau, sky, args);
      if (ok && reference) {
        hazeFltRecord(0u, direct, hazeSourceFrom(m, view, sun, sunFogTau, light, args));
        hazeFltRecord(0u, directNoLobe, hazeSourceWithoutSunLobeFrom(m, view, sun, sunFogTau, light, args));
        hazeFltRecord(1u, directFog, hazeFogSourcePerExtinctionFrom(m, view, sun, sunFogTau, light, args));
      }
    }
    s_hazeLayerColumnScale = 1.0f;
  }

  const HazeNoFogLightTable none;
  if (id.z < 2u) {
    // The far fog: from the froxel range (the composite's) or from the camera, to the end of the fog.
    const float start = id.z == 0u ? args.apFroxelRange : 0.0f;
    const float groundKm = hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args);
    const float end = groundKm < kHazeInfiniteKm ? numosAirKmToWorld(groundKm, args) : 1e30f;
    float tA;
    float tB;
    const vec3 direct = hazeFarFogWith(none, dirYUp, start, end, args, transmittanceLut, skyViewLut, cloudSkyLut, lutSampler,
                                       cloudShadowMap, cloudSampler, farScatter, farTransmittance, lutSampler, 1.0f, tA);
    const vec3 tabled = hazeFarFogWith(table, dirYUp, start, end, args, transmittanceLut, skyViewLut, cloudSkyLut, lutSampler,
                                       cloudShadowMap, cloudSampler, farScatter, farTransmittance, lutSampler, 1.0f, tB);
    hazeFltRecord(2u, direct, tabled);
  } else if (id.z < 6u) {
    // A secondary segment with its air: from the camera or 200 m out along the mirror image of the ray.
    const bool fromCamera = (id.z & 1u) == 0u;
    const vec3 originRel = fromCamera ? vec3(0.0f) : vec3(dirYUp.x, -dirYUp.y, dirYUp.z) * 0.2f;
    const vec3 originWorld = args.cameraPosition
      + atmosphereYUpToWorld(originRel, args.isZUp != 0u, args.flipUpAxis != 0u) * numosAirKmToWorld(1.0f, args);
    const float lengthKm = id.z < 4u ? 3.0f : kHazeInfiniteKm;
    vec3 tA;
    vec3 tB;
    const vec3 direct = hazeSegmentWith(none, originRel, originWorld, dirYUp, dirWorld, lengthKm, 2u, true, args,
                                        transmittanceLut, skyViewLut, cloudSkyLut, lutSampler, cloudShadowMap, cloudSampler, tA);
    const vec3 tabled = hazeSegmentWith(table, originRel, originWorld, dirYUp, dirWorld, lengthKm, 2u, true, args,
                                        transmittanceLut, skyViewLut, cloudSkyLut, lutSampler, cloudShadowMap, cloudSampler, tB);
    hazeFltRecord(3u, direct, tabled);
  } else if (id.z == 6u && dirYUp.y < 0.0f) {
    const float groundKm = hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args);
    if (groundKm < kHazeInfiniteKm) {
      float tA;
      float tB;
      const vec3 direct = hazeGroundLevelFogFarWith(none, dirYUp, groundKm, args, transmittanceLut, skyViewLut, cloudSkyLut,
                                                    lutSampler, farScatter, farTransmittance, lutSampler, tA);
      const vec3 tabled = hazeGroundLevelFogFarWith(table, dirYUp, groundKm, args, transmittanceLut, skyViewLut, cloudSkyLut,
                                                    lutSampler, farScatter, farTransmittance, lutSampler, tB);
      hazeFltRecord(4u, direct, tabled);
    }
  }
}
