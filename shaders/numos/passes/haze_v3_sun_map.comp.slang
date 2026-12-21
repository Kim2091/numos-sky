// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the sun shadow map (rtx.atmosphere.hazeSunShadowMap; docs/aerial-perspective-v2.md, "Fewer froxel rays").
//
// One thread per texel of one interleave phase: the map being built is traced over hazeSunShadowMapFrames frames,
// each frame the texels (x gx + px, y gy + py) of every cascade. Each texel traces two rays from its point on the
// reference plane (lib/haze_v3_sun_map.h), both within a few kilometres of the camera:
//   1. any hit toward the sun, as far as the froxels' own sun ray reaches: a hit shadows the whole column (-1);
//   2. otherwise the closest hit down the column over depthRange: its distance, or HAZE_SUN_MAP_NO_HIT.
// A single closest-hit ray from far upstream would do the same in one ray, but its cost grows with the origin's
// distance from the scene (about 370 ns a texel from 64 froxel ranges away on an RTX 5080, against 1-2.5 ns for
// this pair). Same geometry and flags as the froxels' sun ray: opaque mask, FORCE_OPAQUE (alpha cut-outs and
// clip-planed instances occlude), no procedural primitives.

#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/lib/haze_v3_sun_map.h"
#include "numos/util/instance_definitions.h"   // OBJECT_MASK_OPAQUE

layout(binding = HAZE_SUN_MAP_ARGS)
ConstantBuffer<HazeSunMapArgs> mapArgs;

layout(binding = HAZE_SUN_MAP_ACCELERATION_STRUCTURE)
RaytracingAccelerationStructure sceneTlas;

layout(binding = HAZE_SUN_MAP_OUTPUT, r32f)
RWTexture2DArray<float> mapOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const HazeSunMapArgs a = mapArgs;
  const uint n = uint(a.resolution);
  const uint2 texel = id.xy * a.build.zw + a.build.xy;
  const uint cascadeIndex = id.z;
  if (any(texel >= uint2(n)) || cascadeIndex >= min(uint(a.cascadeCount), HAZE_SUN_MAP_MAX_CASCADES)) {
    return;
  }
  const vec4 cascade = a.cascade[cascadeIndex];
  const vec2 planar = cascade.xy + (vec2(texel) + 0.5f - 0.5f * float(n)) * cascade.z;
  const vec3 origin = a.anchor + a.basisU * planar.x + a.basisV * planar.y + a.sunDirection * a.planeOffset;

  static const uint kAnyHitFlags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
    | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
  RayDesc up;
  up.Origin = origin;
  up.Direction = a.sunDirection;
  up.TMin = 0.0f;
  up.TMax = 1e9f;
  RayQuery<kAnyHitFlags> upQuery;
  upQuery.TraceRayInline(sceneTlas, kAnyHitFlags, OBJECT_MASK_OPAQUE, up);
  upQuery.Proceed();
  float value;
  if (upQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    value = -1.0f;
  } else {
    static const uint kClosestFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayDesc down;
    down.Origin = origin;
    down.Direction = -a.sunDirection;
    down.TMin = 0.0f;
    down.TMax = a.depthRange;
    RayQuery<kClosestFlags> downQuery;
    downQuery.TraceRayInline(sceneTlas, kClosestFlags, OBJECT_MASK_OPAQUE, down);
    while (downQuery.Proceed()) {
    }
    value = downQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? downQuery.CommittedRayT() : HAZE_SUN_MAP_NO_HIT;
  }
  mapOutput[uint3(texel, cascadeIndex)] = value;
}
