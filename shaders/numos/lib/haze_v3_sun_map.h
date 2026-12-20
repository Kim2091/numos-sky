// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "numos/util/shader_types.h"

NUMOS_SHARED_BEGIN

// Haze v3 sun shadow map (rtx.atmosphere.hazeSunShadowMap; docs/aerial-perspective-v2.md, "Fewer froxel rays"):
// the sun's visibility of the air from a ray-traced depth map along the sun, in camera-centred cascades, instead of
// one sun ray per froxel. Built by haze_v3_sun_map over hazeSunShadowMapFrames frames, read by the lighting pass's
// variant aerial_perspective_froxel_lighting_traced_sunmap (lib/haze_v3_sun_map.slangh). Shared with C++.
//
// Geometry: every cascade lies on one reference plane across the sun, `planeOffset` toward the sun from `anchor`
// (the camera when the map was started). Texel (i, j) of cascade c sits at
//   anchor + basisU (cascade[c].x + (i + 0.5 - N / 2) cascade[c].z) + basisV (cascade[c].y + (j + 0.5 - N / 2) cascade[c].z)
//          + sunDirection planeOffset.
// Its value: -1 when something lies between the plane and the sun (the whole column is shadowed), otherwise the
// distance down the column (along -sunDirection) to the first opaque surface, or HAZE_SUN_MAP_NO_HIT within
// `depthRange`. A point at distance d below the plane sees the sun when d <= value.
#define HAZE_SUN_MAP_MAX_CASCADES 4u
#define HAZE_SUN_MAP_NO_HIT 1e30f
#define HAZE_SUN_MAP_STATS_COUNT 10u

struct HazeSunMapArgs {
  vec3 sunDirection;       // toward the sun, world space, unit length (frozen for the map's generation)
  float planeOffset;       // the reference plane's distance from the anchor along sunDirection, world units
  vec3 basisU;             // the plane's axes, unit length, perpendicular to sunDirection
  float depthRange;        // how far down from the plane the closest-hit ray reaches, world units
  vec3 basisV;
  float resolution;        // N, texels per side
  vec3 anchor;             // world position the cascade offsets are relative to (the camera at the start)
  float cascadeCount;
  vec4 cascade[HAZE_SUN_MAP_MAX_CASCADES];  // x, y: the cascade centre along basisU, basisV from the anchor;
                                            // z: texel size; w: 1 / texel size (world units)
  uvec4 build;             // the map pass: x, y the interleave phase; z, w the interleave steps (gx, gy)
  uvec4 flags;             // x: 1 valid (the lighting pass reads it); y: mode (1 map, 3 compare); z: lookups per
                           // froxel and frame (hazeSunShadowMapSamples); w: 1 count statistics (compare mode)
  vec4 limits;             // x: samples nearer the camera than this keep their ray (hazeSunShadowMapRayMeters, world
                           // units; 0 = none); y, z, w: unused
};

NUMOS_SHARED_END
