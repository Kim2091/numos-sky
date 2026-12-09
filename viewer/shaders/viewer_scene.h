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

// ---- TEST ONLY: the synthetic world of tests/ground_world.h (groundworld::World), the same formulas ----
static const float kWorldTownLevel = 6.0f;
static const float kWorldTownHalf = 240.0f;
static const float kWorldLot = 40.0f;
static const float kWorldLotHalf = 13.0f;

float viewerWorldHash(int a, int b) {
  uint h = uint(a) * 0x9E3779B1u ^ (uint(b) * 0x85EBCA77u + 0x165667B1u);
  h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
  return float(h & 0xFFFFFFu) / 16777216.0f;
}
float viewerWorldSmooth(float a, float b, float x) {
  const float t = saturate((x - a) / (b - a));
  return t * t * (3.0f - 2.0f * t);
}
float viewerWorldTerrain(vec2 p) {
  const float rolling = 22.0f * sin(p.x / 900.0f + 0.3f) * cos(p.y / 700.0f - 0.2f)
                      + 7.0f * sin(p.x / 230.0f + 1.0f) * sin(p.y / 310.0f + 2.0f);
  const vec2 dh = p - vec2(700.0f, 100.0f);
  const float hill = 90.0f * exp(-dot(dh, dh) / (2.0f * 140.0f * 140.0f));
  float r = (p.x + 520.0f) / 45.0f;
  r *= r;
  const float river = -12.0f * exp(-r * r);
  const float mountains = 350.0f * viewerWorldSmooth(2600.0f, 4200.0f, p.x) * (0.6f + 0.4f * sin(p.y / 800.0f));
  const vec2 dl = (p - vec2(-2500.0f, -2500.0f)) / 350.0f;
  const float l2 = dot(dl, dl);
  const float lake = l2 < 9.0f ? -30.0f * exp(-l2 * l2) : 0.0f;
  const float town = 1.0f - viewerWorldSmooth(kWorldTownHalf + 10.0f, kWorldTownHalf + 90.0f, max(abs(p.x), abs(p.y)));
  return (rolling + river + mountains + lake) * (1.0f - town) + kWorldTownLevel * town + hill;
}
bool viewerWorldLot(int ix, int iz, out float top) {
  top = 0.0f;
  if (ix < -6 || ix > 5 || iz < -6 || iz > 5) {
    return false;
  }
  if (!(ix == 0 && iz == 0) && viewerWorldHash(ix + 100, iz) < 0.15f) {
    return false;
  }
  const float h = viewerWorldHash(ix, iz);
  top = kWorldTownLevel + (ix == 0 && iz == 0 ? 80.0f : 8.0f + 37.0f * h * h);
  return true;
}
void viewerWorldBox(vec3 o, vec3 inv, vec3 safe, vec3 lo, vec3 hi, vec3 albedo, inout ViewerHit hit) {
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
    hit.albedo = albedo;
  }
}
ViewerHit viewerTraceWorld(vec3 o, vec3 d) {
  ViewerHit hit;
  hit.t = -1.0f;
  hit.normal = vec3(0.0f, 1.0f, 0.0f);
  hit.albedo = vec3(0.0f);
  // The land: a height field, stepped by its clearance and no slower than 1.5 % of the distance.
  float t = 0.05f;
  float previousT = 0.0f;
  for (uint i = 0u; i < 640u && t < 12000.0f; ++i) {
    const vec3 p = o + d * t;
    if (dot(p.xz, p.xz) > 4500.0f * 4500.0f && dot(p.xz, d.xz) > 0.0f) {
      break;  // past the edge of the world, going away
    }
    const float clearance = p.y - viewerWorldTerrain(p.xz);
    if (clearance < 0.0f) {
      float a = previousT, b = t;
      for (uint k = 0u; k < 10u; ++k) {
        const float m = 0.5f * (a + b);
        const vec3 q = o + d * m;
        if (q.y < viewerWorldTerrain(q.xz)) { b = m; } else { a = m; }
      }
      hit.t = b;
      const vec3 q = o + d * b;
      const float e = 0.5f;
      hit.normal = normalize(vec3(viewerWorldTerrain(q.xz - vec2(e, 0.0f)) - viewerWorldTerrain(q.xz + vec2(e, 0.0f)), 2.0f * e,
                                  viewerWorldTerrain(q.xz - vec2(0.0f, e)) - viewerWorldTerrain(q.xz + vec2(0.0f, e))));
      // Grass, darker in the river bed, paving in the town.
      const float town = 1.0f - viewerWorldSmooth(kWorldTownHalf + 10.0f, kWorldTownHalf + 90.0f, max(abs(q.x), abs(q.z)));
      hit.albedo = lerp(vec3(0.13f, 0.17f, 0.08f), vec3(0.2f, 0.19f, 0.18f), town);
      break;
    }
    if (d.y > 0.0f && p.y > 500.0f) {
      break;
    }
    previousT = t;
    t += max(max(0.45f * clearance, 0.015f * t), 0.05f);
  }
  const vec3 safe = vec3(abs(d.x) < 1e-8f ? 1e-8f : d.x, abs(d.y) < 1e-8f ? 1e-8f : d.y, abs(d.z) < 1e-8f ? 1e-8f : d.z);
  const vec3 inv = 1.0f / safe;
  for (int iz = -6; iz <= 5; ++iz) {
    for (int ix = -6; ix <= 5; ++ix) {
      float top;
      if (viewerWorldLot(ix, iz, top)) {
        const vec2 c = (vec2(float(ix), float(iz)) + 0.5f) * kWorldLot;
        const float shade = 0.3f + 0.3f * viewerWorldHash(ix + 7, iz + 13);
        viewerWorldBox(o, inv, safe, vec3(c.x - kWorldLotHalf, kWorldTownLevel - 1.0f, c.y - kWorldLotHalf),
                       vec3(c.x + kWorldLotHalf, top, c.y + kWorldLotHalf), vec3(shade, shade * 0.97f, shade * 0.92f), hit);
      }
    }
  }
  viewerWorldBox(o, inv, safe, vec3(-800.0f, 18.5f, -328.0f), vec3(800.0f, 20.0f, -312.0f), vec3(0.22f), hit);
  // The lake's water (level 6 over a square around the basin; it also runs on under the land there).
  const float tWater = (6.0f - o.y) / safe.y;
  if (tWater > 0.0f && (hit.t < 0.0f || tWater < hit.t)) {
    const vec2 w = abs((o + d * tWater).xz - vec2(-2500.0f, -2500.0f));
    if (max(w.x, w.y) <= 800.0f) {
      hit.t = tWater;
      hit.normal = vec3(0.0f, -sign(safe.y), 0.0f);
      hit.albedo = vec3(0.03f, 0.06f, 0.08f);
    }
  }
  return hit;
}

ViewerHit viewerTraceScene(ViewerArgs v, vec3 worldOrigin, vec3 worldDirection) {
  const vec3 o = viewerSceneAxes(v, worldOrigin);
  const vec3 d = viewerSceneAxes(v, worldDirection);
  if (v.world != 0u) {
    ViewerHit world = viewerTraceWorld(o, d);
    world.normal = viewerSceneAxes(v, world.normal);
    return world;
  }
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
