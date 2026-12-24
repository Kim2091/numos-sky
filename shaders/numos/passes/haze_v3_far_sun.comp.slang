// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant haze_v3_far_sun.comp
//!variant haze_v3_far_sun_interval.comp
//!>       HAZE_FAR_SUN_INTERVAL
//!end-variants

// Haze v3: the sun's visibility of the air past the froxel range (lib/haze_v3.slangh, "The sun's
// visibility past the froxel range"; docs/aerial-perspective-v2.md, Haze v3).
//
// One thread per froxel column. Along the ray of the column's deepest pixel, kHazeFarSunSamples sun rays
// from points spread evenly in log forward distance between the froxel range and kHazeFarSunSpan times
// it, each kept in front of that pixel's surface. Every point lies in air the camera sees: nothing opaque
// stands between the camera and that pixel's surface. A column whose deepest surface lies within the
// range has no far air and traces nothing.
//
// No history: the points are fixed in the column, so a still view gives the same answer every frame, and
// the far air is smooth enough at the froxel grid's resolution.
//
// HAZE_FAR_SUN_INTERVAL (rtx.atmosphere.hazeFarSunInterval above 1): the rays are spread over interval x interval
// frames. Each frame only the columns of one phase of an interval x interval pattern trace; the others keep what
// they wrote last (the volume persists, and its readers are unchanged). A column traces at once, whatever its
// phase, when the host says the volume holds nothing usable (a new volume, a camera cut, a frame without this
// pass), and when its deepest surface moved by more than the readers' depth tolerance: new air in the column.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/util/instance_definitions.h"   // OBJECT_MASK_OPAQUE

layout(binding = HAZE_FAR_SUN_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_FAR_SUN_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

// The host's linear view Z of this frame (FrameInputs render resolution).
layout(binding = HAZE_FAR_SUN_LINEAR_VIEW_Z)
Texture2D<float> sceneLinearViewZ;

layout(binding = HAZE_FAR_SUN_SURFACE_ARGS)
ConstantBuffer<ApSurfaceArgs> surfaceArgs;

layout(binding = HAZE_FAR_SUN_ACCELERATION_STRUCTURE)
RaytracingAccelerationStructure sceneTlas;

// RGBA16F, (froxel columns X, Y, kHazeFarSunSamples + 1): see lib/haze_v3.slangh for the channels.
layout(binding = HAZE_FAR_SUN_OUTPUT, rgba16f)
RWTexture3D<float4> farSunOutput;

#if defined(HAZE_FAR_SUN_INTERVAL)
// Renderer::Impl::dispatchHazeFarSun.
struct HazeFarSunParams {
  uint interval;  // 2..4: columns per side of the pattern
  uint phase;     // this frame's phase, 0 .. interval^2 - 1
  uint traceAll;  // 1: the volume holds nothing usable, every column traces
  uint pad;
};

layout(binding = HAZE_FAR_SUN_PARAMS)
ConstantBuffer<HazeFarSunParams> farSunParams;
#endif

// As the froxel lighting pass's sun ray (apOccluded): OBJECT_MASK_OPAQUE takes alpha-tested geometry with the
// solid world, FORCE_OPAQUE keeps clip-planed instances occluding, and the first hit ends the search.
bool hazeFarSunOccluded(vec3 origin, vec3 direction) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0f;
  ray.TMax = 1e9f;
  static const uint kRayFlags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
    | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
  RayQuery<kRayFlags> query;
  query.TraceRayInline(sceneTlas, kRayFlags, OBJECT_MASK_OPAQUE, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  const uint2 grid = uint2(max(args.apFroxelSizeX, 1u), max(args.apFroxelSizeY, 1u));
  if (any(id.xy >= grid)) {
    return;
  }
  const uint2 column = id.xy;

  // The column's deepest pixel, or a pixel that sees the sky (its air runs on without end).
  uint width, height;
  sceneLinearViewZ.GetDimensions(width, height);
  const uint2 size = uint2(max(width, 1u), max(height, 1u));
  const uint2 first = min(column * size / grid, size - 1u);
  const uint2 last = clamp(((column + 1u) * size + grid - 1u) / grid, first + 1u, size);
  vec2 pixel = (vec2(first + last) * 0.5f);
  float deepest = kApNoSurface;
  if (surfaceArgs.params.x > 0.5f) {
    deepest = 0.0f;
    for (uint y = first.y; y < last.y && deepest < kApNoSurface; ++y) {
      for (uint x = first.x; x < last.x; ++x) {
        const float z = abs(sceneLinearViewZ.Load(int3(x, y, 0)));
        const bool sky = !apSurfaceDepthValid(z, surfaceArgs);
        if (sky || z > deepest) {
          deepest = sky ? kApNoSurface : z;
          pixel = vec2(x, y) + 0.5f;
          if (sky) {
            break;
          }
        }
      }
    }
  }
  const float range = args.apFroxelRange;
  const float limit = deepest >= kApNoSurface ? kApNoSurface : apSurfaceSampleLimit(deepest, args);
  const float depthOut = deepest >= kApNoSurface ? kHazeFarSunNoSurface : min(deepest / max(range, 1e-6f), kHazeFarSunNoSurface);

  const vec3 sunDirYUp = normalize(args.sunDirection);
  // A column without far air, or a sun below the horizon (the far field's sun light is nothing then):
  // all visible.
  if (!(limit > range) || !(sunDirYUp.y > -0.1f)) {
    for (uint k = 0u; k <= kHazeFarSunSamples; ++k) {
      farSunOutput[uint3(column, k)] = vec4(1.0f, 1.0f, depthOut, 1.0f);
    }
    return;
  }

#if defined(HAZE_FAR_SUN_INTERVAL)
  {
    const HazeFarSunParams p = farSunParams;
    const uint n = max(p.interval, 1u);
    const bool phaseTurn = (column.x % n) + n * (column.y % n) == p.phase;
    // The deepest surface this column stored when it last traced (b of any slice), against today's.
    const float storedDepth = farSunOutput[uint3(column, 0u)].b;
    const bool moved = abs(log(max(storedDepth, 1e-3f) / max(depthOut, 1e-3f))) > log(kHazeFarSunDepthTolerance);
    if (p.traceAll == 0u && !phaseTurn && !moved) {
      return;
    }
  }
#endif
  const vec3 rayVector = apFroxelRayVector(pixel / vec2(size), atmosphereCamera);
  const vec3 sunDirWorld = normalize(atmosphereYUpToWorld(sunDirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
  float sum = 0.0f;
  float visible = 1.0f;
  bool clamped = false;
  for (uint k = 0u; k < kHazeFarSunSamples; ++k) {
    const float lo = hazeFarSunBoundary(float(k), args);
    const float hi = hazeFarSunBoundary(float(k + 1u), args);
    // Past the surface every point is the one just in front of it: one ray answers for all of them.
    // With hazeFarSunHalfRays one ray answers for each pair of samples, from the pair's middle (log distance).
    const bool halfRays = args.hazeFarSunHalfRays != 0u;
    if (!clamped && (!halfRays || (k & 1u) == 0u)) {
      const float pairHi = halfRays ? hazeFarSunBoundary(float(min(k + 2u, kHazeFarSunSamples)), args) : hi;
      const float forward = min(sqrt(lo * pairHi), limit);
      clamped = forward >= limit;
      visible = hazeFarSunOccluded(args.cameraPosition + rayVector * forward, sunDirWorld) ? 0.0f : 1.0f;
    }
    farSunOutput[uint3(column, k)] = vec4(visible, k == 0u ? 1.0f : sum / (lo - range), depthOut, 1.0f);
    sum += visible * (hi - lo);
  }
  const float end = hazeFarSunBoundary(float(kHazeFarSunSamples), args);
  farSunOutput[uint3(column, kHazeFarSunSamples)] = vec4(visible, sum / (end - range), depthOut, 1.0f);
}
