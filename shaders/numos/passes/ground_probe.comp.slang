// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Ground probes for the automatic ground datum (docs/DESIGN.md "Ground level"; lib/ground_probe.h).
//
// One thread per probe. Probe n of the session takes point n of the R2 sequence, spread over the
// sector of a disc around the camera that the view covers (the whole disc when the camera looks
// steeply up or down) with a density falling as 1 / r (radius linear in the sequence), so the ground
// near the camera is measured densely and the rest sparsely. Its ray starts startAboveWorld above
// the camera and runs straight down for lengthWorld. It records the first hit, whatever it is: roofs
// and canopies are rejected later by the CPU's low per-cell statistic. A miss (nothing loaded there, or
// the start point is inside a mountain) writes w = 0.
//
// What a probe may land on is groundMask, the host's (FrameInputs::groundSurfaceMask): the opaque
// instances, and whatever the host adds as ground that is not opaque, its water in the first place, so
// the level by a lake is the water's and not the bed's. The surface is the first thing the ray from
// above meets, so the bed under it is never reached. Sight lines (below) are blocked by opaque
// instances only: a point seen through a window or from under the water is seen.
//
// With `validate`, a hit counts only where the camera sees it: inside the view frustum (less a margin)
// and with nothing opaque in the TLAS between the camera and the hit. The host's TLAS holds what the frame
// drew: geometry outside the frustum or hidden behind other geometry may be missing (frustum and
// occlusion culling), and a probe there falls through to whatever lies below (terrain under a street,
// a river bed), which the low quantile then takes for the ground and which changed with every turn of
// the camera. The frustum itself, not a cone around it: the frustum is convex, so the whole sight
// line to a hit inside it lies inside it, where nothing is frustum culled. A cone that holds the
// frustum also holds directions below and above the picture; the ground at the camera's feet is
// culled there, the sight line passes through where it was, and a hit far under the land counts as
// seen. Rejected hits write w = 0.25 (counted as misses).
//
// Dispatched only with a host TLAS (FrameInputs::opaqueTlas).

#include "numos/lib/atmosphere_common.slangh"
#include "numos/lib/ground_probe.h"
#include "numos/util/instance_definitions.h"   // OBJECT_MASK_OPAQUE

layout(binding = GROUND_PROBE_BINDING_ACCELERATION_STRUCTURE)
RaytracingAccelerationStructure sceneTlas;

// xyz the hit (render space), w 1 for a hit and 0 for a miss.
layout(binding = GROUND_PROBE_BINDING_HITS)
RWStructuredBuffer<float4> probeHits;

layout(push_constant)
ConstantBuffer<GroundProbeArgs> probeArgs;

[shader("compute")]
[numthreads(GROUND_PROBE_GROUP_SIZE, 1, 1)]
void main(uint3 threadId : SV_DispatchThreadID) {
  const uint i = threadId.x;
  if (i >= probeArgs.probeCount) {
    return;
  }
  // R2 (Roberts 2018) in 0.32 fixed point, so the sequence index can grow without losing precision.
  const uint n = probeArgs.sequenceBase + i;
  const vec2 u = vec2(float((n * 3242174889u) >> 8u), float((n * 2447445413u) >> 8u)) * (1.0f / 16777216.0f);
  const float r = probeArgs.radiusWorld * u.x;
  const float phi = probeArgs.azimuthCentre + (2.0f * u.y - 1.0f) * probeArgs.azimuthHalfSpan;
  const bool isZUp = probeArgs.isZUp != 0u;
  const bool flip = probeArgs.flipUpAxis != 0u;
  const vec3 origin = probeArgs.originWorld
                    + atmosphereYUpToWorld(vec3(r * cos(phi), probeArgs.startAboveWorld, r * sin(phi)), isZUp, flip);
  const vec3 down = atmosphereYUpToWorld(vec3(0.0f, -1.0f, 0.0f), isZUp, flip);

  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = down;
  ray.TMin = 0.0f;
  ray.TMax = probeArgs.lengthWorld;
  static const uint kRayFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
  RayQuery<kRayFlags> query;
  query.TraceRayInline(sceneTlas, kRayFlags, probeArgs.groundMask, ray);
  query.Proceed();
  const bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
  if (!hit) {
    probeHits[i] = float4(origin, 0.0f);
    return;
  }
  const vec3 point = origin + down * query.CommittedRayT();
  if (probeArgs.validate != 0u) {
    const vec3 toPoint = point - probeArgs.originWorld;
    const float distance = length(toPoint);
    const vec3 direction = toPoint / max(distance, 1e-6f);
    const float ahead = dot(direction, probeArgs.forwardWorld);
    bool seen = ahead > 0.0f
             && abs(dot(direction, probeArgs.rightWorld)) <= probeArgs.tanHalfX * ahead
             && abs(dot(direction, probeArgs.upWorld)) <= probeArgs.tanHalfY * ahead;
    if (seen) {
      RayDesc view;
      view.Origin = probeArgs.originWorld;
      view.Direction = direction;
      view.TMin = 0.0f;
      view.TMax = distance * (1.0f - probeArgs.visibilitySlack);
      static const uint kViewFlags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE
                                   | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
      RayQuery<kViewFlags> viewQuery;
      viewQuery.TraceRayInline(sceneTlas, kViewFlags, OBJECT_MASK_OPAQUE, view);
      viewQuery.Proceed();
      seen = viewQuery.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
    }
    if (!seen) {
      probeHits[i] = float4(point, 0.25f);
      return;
    }
  }
  probeHits[i] = float4(point, 1.0f);
}
