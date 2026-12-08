// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// The viewer's scene: the ground plane and, with --markers, eight square pillars standing on it at
// 25, 50, 100, 200, 400, 800, 1600 and 3200 m from the start position, left to right from -24 to +24
// degrees about the start yaw. Each pillar is the same size seen from the start, about 2 degrees wide
// and 8 tall, so only the air between differs: haze and fog can be judged on real surfaces at known
// distances. The upper half is light (albedo 0.8), the lower half dark (0.04). Pillars cast no shadows.
#pragma once

#include "viewer_common.h"

static const uint kViewerMarkerCount = 8u;

float viewerMarkerDistance(uint i) {
  return 25.0f * float(1u << i);
}

struct ViewerHit {
  float t;       // distance along the ray, < 0 on a miss
  vec3  normal;  // world space
  vec3  albedo;
};

// The scene is built Y up; a Z-up world swaps the two axes (the swap is its own inverse).
vec3 viewerSceneAxes(ViewerArgs v, vec3 p) {
  return v.zUp != 0u ? p.xzy : p;
}

void viewerMarkerBox(ViewerArgs v, uint i, out vec3 lo, out vec3 hi) {
  const float d = viewerMarkerDistance(i);
  const float a = v.markerYaw + radians(lerp(-24.0f, 24.0f, float(i) / float(kViewerMarkerCount - 1u)));
  const vec2 c = vec2(sin(a), cos(a)) * d;
  const float halfWidth = d * 0.0175f;
  const float height = d * 0.14f;
  lo = vec3(c.x - halfWidth, v.groundHeight, c.y - halfWidth);
  hi = vec3(c.x + halfWidth, v.groundHeight + height, c.y + halfWidth);
}

ViewerHit viewerTraceScene(ViewerArgs v, vec3 worldOrigin, vec3 worldDirection) {
  const vec3 o = viewerSceneAxes(v, worldOrigin);
  const vec3 d = viewerSceneAxes(v, worldDirection);
  ViewerHit hit;
  hit.t = -1.0f;
  hit.normal = vec3(0.0f, 1.0f, 0.0f);
  hit.albedo = v.groundAlbedo;
  if (d.y < -1e-6f) {
    const float t = (v.groundHeight - o.y) / d.y;
    if (t > 0.0f) {
      hit.t = t;
    }
  }
  if (v.markers != 0u) {
    const vec3 safe = vec3(abs(d.x) < 1e-8f ? 1e-8f : d.x, abs(d.y) < 1e-8f ? 1e-8f : d.y,
                           abs(d.z) < 1e-8f ? 1e-8f : d.z);
    const vec3 inv = 1.0f / safe;
    for (uint i = 0u; i < kViewerMarkerCount; ++i) {
      vec3 lo, hi;
      viewerMarkerBox(v, i, lo, hi);
      const vec3 t0 = (lo - o) * inv;
      const vec3 t1 = (hi - o) * inv;
      const vec3 tn = min(t0, t1);
      const vec3 tf = max(t0, t1);
      const float tNear = max(max(tn.x, tn.y), tn.z);
      const float tFar = min(min(tf.x, tf.y), tf.z);
      if (tNear > 0.0f && tNear <= tFar && (hit.t < 0.0f || tNear < hit.t)) {
        hit.t = tNear;
        hit.normal = tNear == tn.x ? vec3(-sign(safe.x), 0.0f, 0.0f)
                   : tNear == tn.y ? vec3(0.0f, -sign(safe.y), 0.0f)
                                   : vec3(0.0f, 0.0f, -sign(safe.z));
        const float y = o.y + d.y * tNear - lo.y;
        hit.albedo = y > 0.5f * (hi.y - lo.y) ? vec3(0.8f) : vec3(0.04f);
      }
    }
  }
  hit.normal = viewerSceneAxes(v, hit.normal);
  return hit;
}
