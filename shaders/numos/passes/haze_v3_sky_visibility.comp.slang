// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the sky's visibility on its own coarse grid (rtx.atmosphere.hazeSkyVisibilityCellPixels and
// hazeSkyVisibilitySlices; docs/aerial-perspective-v2.md, "Fewer froxel rays").
//
// The sky part of the froxel lighting pass (aerial_perspective_froxel_lighting.comp.slang), one thread per cell
// of a grid coarser than the froxel grid. The cell grid covers the same screen and the same slice distribution:
// the AtmosphereArgs bound here are the frame's with apFroxelSizeX/Y and apFroxelSlices set to the cell grid
// (and apHistoryReset set when this grid's own history is unusable), so every froxel helper works on cells.
// Per cell and frame: one jittered sample in front of the visible surface (apTakeSample, with its guard ray),
// history reprojection, on the cell's sky turns one cosine-distributed 1 km ray (kSkyFreshRays when fresh),
// the contradiction check, and the hidden-cell skip. The froxel filter's upsampling variant
// (aerial_perspective_froxel_filter_sky_upsample) spreads the result over the froxel grid.
//
// The rules are the lighting pass's, with the sun's turns gone: the sky still traces on every other frame
// per cell (hashed phase), every frame in a penumbra, and blends at the alternate rate.
//
// Output RG16F: R sky visibility, G age / 255.

#include "numos/lib/aerial_perspective.slangh"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/util/instance_definitions.h"   // OBJECT_MASK_OPAQUE

layout(binding = HAZE_SKY_VIS_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_SKY_VIS_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_SKY_VIS_ACCELERATION_STRUCTURE)
RaytracingAccelerationStructure sceneTlas;

// The previous frame's cells (R visibility, G age / 255), read through the sampler at the reprojected point.
layout(binding = HAZE_SKY_VIS_HISTORY)
Texture3D<float2> history;

layout(binding = HAZE_SKY_VIS_SAMPLER)
SamplerState linearSampler;

layout(binding = HAZE_SKY_VIS_OUTPUT, rg16f)
RWTexture3D<float2> output;

layout(binding = HAZE_SKY_VIS_LINEAR_VIEW_Z)
Texture2D<float> sceneLinearViewZ;

layout(binding = HAZE_SKY_VIS_SURFACE_ARGS)
ConstantBuffer<ApSurfaceArgs> surfaceArgs;

// The deepest (R) and nearest (G) surface of each cell column's screen tile (aerial_perspective_tile_depth run on
// the cell grid), this frame and the frame the history was written in.
layout(binding = HAZE_SKY_VIS_TILE_DEPTH)
Texture2D<float2> tileDepth;

layout(binding = HAZE_SKY_VIS_HISTORY_TILE_DEPTH)
Texture2D<float2> historyTileDepth;

// Renderer::Impl::dispatchHazeSkyVisibility: the lighting pass's switches that apply to the sky.
struct HazeSkyVisibilityParams {
  uint  penumbraEveryFrame;  // aerialPerspectivePenumbraEveryFrame
  float disagreementWeight;  // aerialPerspectiveDisagreementWeight
  float edgeMargin;          // aerialPerspectiveEdgeHistoryMargin
  float revealAge;           // aerialPerspectiveRevealHistoryFrames
  uint  revealUncovered;     // aerialPerspectiveFastReveal
  uint  holdMovedSamples;    // aerialPerspectiveSilhouetteFix
  uint  skipHidden;          // aerialPerspectiveSkipHiddenFroxels
  uint  hashedTurnPhase;     // aerialPerspectiveHashedTurnPhase
};

layout(binding = HAZE_SKY_VIS_PARAMS)
ConstantBuffer<HazeSkyVisibilityParams> params;

static const float kSkyPenumbraLow = 0.05f;
static const float kSkyPenumbraHigh = 0.95f;
static const uint kSkyConfirmRays = 2u;
static const uint kSkyFreshRays = 4u;
static const vec3 kSkyR3 = vec3(0.8191725134f, 0.6710436067f, 0.5497004779f);

uint skyHash(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

vec2 skyR2(uint n, uint2 seed) {
  const uint2 point = seed + n * uint2(3242174889u, 2447445413u);
  return vec2(point >> 8u) * (1.0f / 16777216.0f);
}

vec3 skyJitter(uint3 cell, uint n) {
  const vec3 seed = vec3(skyHash(cell.x * 73856093u ^ cell.y * 19349663u ^ cell.z * 83492791u) & 0xFFFFu) / 65536.0f;
  return frac(seed + kSkyR3 * float(n % 4096u));
}

// As the lighting pass's apOccluded / apFirstHitDistance.
float skyFirstHit(vec3 origin, vec3 direction, float tMax) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0f;
  ray.TMax = tMax;
  static const uint kRayFlags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
    | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
  RayQuery<kRayFlags> query;
  query.TraceRayInline(sceneTlas, kRayFlags, OBJECT_MASK_OPAQUE, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : -1.0f;
}

// The lighting pass's apTakeSample: in front of the surface its ray meets, and its own camera ray near it.
float skySampleForward(vec3 cellUvw, vec3 rayVector, AtmosphereArgs args, out bool moved) {
  const float surfaceForward = apSurfaceForward(sceneLinearViewZ, surfaceArgs, cellUvw.xy);
  float forward = min(apFroxelSliceToDepth(cellUvw.z, args), apSurfaceSampleLimit(surfaceForward, args));
  moved = false;
  if (forward >= (1.0f - kApSurfaceGuardFraction) * surfaceForward) {
    const float forwardPerDistance = 1.0f / length(rayVector);
    const float hit = skyFirstHit(args.cameraPosition, rayVector * forwardPerDistance, forward / forwardPerDistance);
    if (hit >= 0.0f) {
      const float hitLimit = apSurfaceSampleLimit(hit * forwardPerDistance, args);
      moved = hitLimit < forward;
      forward = min(forward, hitLimit);
    }
  }
  return forward;
}

// 1 when a cosine-distributed upper-hemisphere ray from `origin` escapes within a kilometer.
float skyRay(vec3 origin, vec2 u, uint stratum, uint strata, AtmosphereArgs args) {
  const float u2 = (float(stratum) + u.y) / float(strata);
  const float r = sqrt(u.x);
  const vec3 dirYUp = vec3(r * cos(2.0f * kPi * u2), sqrt(max(1.0f - u.x, 0.0f)), r * sin(2.0f * kPi * u2));
  const vec3 dir = normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
  return skyFirstHit(origin, dir, numosAirKmToWorld(1.0f, args)) >= 0.0f ? 0.0f : 1.0f;
}

bool skyInPenumbra(float v) {
  return v > kSkyPenumbraLow && v < kSkyPenumbraHigh;
}

bool skyContradicts(float history, float value) {
  return (history <= kSkyPenumbraLow && value > 0.5f) || (history >= kSkyPenumbraHigh && value < 0.5f);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 cell : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  const HazeSkyVisibilityParams p = params;
  if (any(cell >= uint3(args.apFroxelSizeX, args.apFroxelSizeY, args.apFroxelSlices))) {
    return;
  }
  const vec3 gridSize = vec3(args.apFroxelSizeX, args.apFroxelSizeY, args.apFroxelSlices);
  const vec3 uvw = (vec3(cell) + skyJitter(cell, args.apFrameIndex)) / gridSize;
  const float nearFace = apFroxelSliceToDepth(float(cell.z) / gridSize.z, args);

  // ---- hidden cells ----
  // The upsampling reads the 2x2 cell columns around a froxel, so a cell past the deepest surface of every cell
  // column within one of it is read by no visible froxel: it copies its history at its clamped sample point.
  if (p.skipHidden != 0u && args.apHistoryReset == 0u) {
    float deepest = 0.0f;
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const int2 column = clamp(int2(cell.xy) + int2(dx, dy), int2(0), int2(gridSize.xy) - 1);
        deepest = max(deepest, tileDepth.Load(int3(column, 0)).x);
      }
    }
    if (nearFace > deepest) {
      const vec3 skipRay = apFroxelRayVector(uvw.xy, atmosphereCamera);
      const float skipForward = min(apFroxelSliceToDepth(uvw.z, args),
        apSurfaceSampleLimit(apSurfaceForward(sceneLinearViewZ, surfaceArgs, uvw.xy), args));
      vec3 skipUvw;
      if (apWorldToPreviousFroxelUvw(args.cameraPosition + skipRay * skipForward, atmosphereCamera, args, skipUvw)) {
        vec2 h = history.SampleLevel(linearSampler, skipUvw, 0);
        const float cap = p.revealAge > 0.0f ? p.revealAge : 255.0f;
        h.y = min(floor(h.y * 255.0f + 0.5f) + 1.0f, cap) / 255.0f;
        output[cell] = h;
        return;
      }
    }
  }

  const vec3 rayVector = apFroxelRayVector(uvw.xy, atmosphereCamera);
  bool guardMoved;
  const float sampleForward = skySampleForward(uvw, rayVector, args, guardMoved);
  const vec3 samplePos = args.cameraPosition + rayVector * sampleForward;

  // ---- history: the cell centre in the previous frame's cell grid ----
  vec3 prevUvw = vec3(0.0f);
  bool historyValid = false;
  bool edgeHistory = false;
  if (args.apHistoryReset == 0u
      && apWorldToFroxelUvwUnbounded(apFroxelCenterWorld(cell, atmosphereCamera, args), atmosphereCamera.prevWorldToView,
                                     atmosphereCamera.prevWorldToProjection, atmosphereCamera, args, prevUvw)
      && prevUvw.z >= 0.0f && prevUvw.z <= 1.0f) {
    historyValid = all(prevUvw.xy >= vec2(0.0f)) && all(prevUvw.xy <= vec2(1.0f));
    if (!historyValid && p.edgeMargin > 0.0f && all(prevUvw.xy >= vec2(-p.edgeMargin))
        && all(prevUvw.xy <= vec2(1.0f + p.edgeMargin))) {
      prevUvw.xy = saturate(prevUvw.xy);
      historyValid = true;
      edgeHistory = true;
    }
  }
  vec2 previous = vec2(1.0f, 0.0f);
  if (historyValid) {
    previous = history.SampleLevel(linearSampler, prevUvw, 0);
  }
  const bool hiddenNow = nearFace > apSurfaceSampleLimit(tileDepth.Load(int3(cell.xy, 0)).x, args);
  bool uncovered = false;
  if (historyValid && !edgeHistory && p.revealUncovered != 0u) {
    const uint2 previousColumn = min(uint2(prevUvw.xy * gridSize.xy), uint2(gridSize.xy) - 1u);
    const float previousLimit = apSurfaceSampleLimit(historyTileDepth.Load(int3(previousColumn, 0)).x, args);
    uncovered = !hiddenNow && apFroxelSliceToDepth(prevUvw.z, args) > previousLimit;
  }
  const float historyAge = historyValid ? floor(previous.y * 255.0f + 0.5f) : 0.0f;
  const float age = (edgeHistory || uncovered) && p.revealAge > 0.0f ? min(historyAge, p.revealAge) : historyAge;
  const float newAge = min(age + 1.0f, 255.0f);
  const bool fresh = age < 1.0f;

  float visibility = fresh ? 1.0f : previous.x;
  // A sample moved in front of its cell's near face while other pixels of the tile see into the cell (a
  // silhouette): it leaves the visibility and the age alone (the lighting pass's holdMovedSamples).
  const bool held = p.holdMovedSamples != 0u && !fresh && sampleForward < nearFace && !hiddenNow;
  const uint turnPhase = p.hashedTurnPhase != 0u
    ? skyHash(cell.x * 1597334677u ^ cell.y * 3812015801u ^ cell.z * 2798796415u) >> 31u
    : cell.x + cell.y + cell.z;
  const bool parity = ((turnPhase + args.apFrameIndex) & 1u) != 0u;  // the lighting pass's sky turns: !sunParity
  const bool everyFrame = !fresh && p.penumbraEveryFrame != 0u && skyInPenumbra(visibility);
  if (!held && (fresh || parity || everyFrame)) {
    const uint rays = fresh ? kSkyFreshRays : 1u;
    const uint hash = skyHash(cell.x * 2654435761u ^ cell.y * 2246822519u ^ cell.z * 3266489917u);
    const uint2 seed = uint2(hash, skyHash(hash));
    const uint turnIndex = everyFrame ? args.apFrameIndex : args.apFrameIndex >> 1u;
    float visibleSum = 0.0f;
    for (uint i = 0u; i < rays; ++i) {
      visibleSum += skyRay(samplePos, skyR2(turnIndex * rays + i, seed), i, rays, args);
    }
    const float alternateWeight = min(max(2.0f / (newAge + 1.0f), 2.0f * args.apSkyHistoryWeightMin), 1.0f);
    float w = fresh ? 1.0f : everyFrame ? max(1.0f / newAge, args.apSkyHistoryWeightMin) : alternateWeight;
    if (!fresh && p.disagreementWeight > w && skyContradicts(visibility, visibleSum)) {
      bool confirmed = true;
      for (uint k = 1u; k <= kSkyConfirmRays && confirmed; ++k) {
        const uint2 confirmSeed = uint2(skyHash(seed.x + k), skyHash(seed.y ^ (k * 0x9e3779b9u)));
        confirmed = skyRay(samplePos, skyR2(turnIndex, confirmSeed), 0u, 1u, args) == visibleSum;
      }
      if (confirmed) {
        w = p.disagreementWeight;
      }
    }
    visibility = lerp(visibility, visibleSum / float(rays), w);
  }
  output[cell] = vec2(saturate(visibility), (held ? age : newAge) / 255.0f);
}
