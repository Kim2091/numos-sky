// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant aerial_perspective_froxel_filter.comp
//!variant aerial_perspective_froxel_filter_sky_upsample.comp
//!>       AP_FILTER_SKY_UPSAMPLE
//!end-variants

// Aerial perspective near field, filter (docs/aerial-perspective-v2.md, section 4.2).
//
// One thread per froxel. Copies this frame's aux volume into the spare one with the sky visibility (R)
// and the local-light visibility (B) averaged over the neighboring froxels of the same slice, each under
// its own tent: rtx.atmosphere.aerialPerspectiveSkyFilterRadius froxels for R (when the sky was traced
// this frame), rtx.atmosphere.aerialPerspectiveLocalLightFilterRadius for B. Radius 0 copies the channel.
// The per-pixel lamp glow and the v3 lit medium read their shadowing from that copy. Each froxel's
// visibility is a running average of one 0/1 ray a frame, so in a dark scene lit by lamps or a room lit
// by a window it stays grainy at froxel scale. The lighting pass keeps the unfiltered volume as its
// history, so the filter never feeds back into itself. The other channels are copied unchanged.
//
// Edge-aware: a neighbor whose column, or the column between it and this one, has a surface nearer than
// this froxel's slice is left out. Its froxel at this depth lies behind that surface for part of its tile,
// on the other side of a wall or a door frame, and took its sample in front of the surface, in different
// air: a dark room's air blended into a lit doorway, or a lit street's into the room behind its wall
// (the thin-wall leak). The nearest surface of each column is the tile depth's G
// (aerial_perspective_tile_depth). This froxel itself is always kept.
//
// Under haze v3 the sun visibility (A) can be averaged too (rtx.atmosphere.aerialPerspectiveSunFilterRadius,
// off by default): with large froxels a shaft's edge is a 0/1 step per froxel, which shows as stair steps along
// a diagonal shaft. The lit medium then reads A from this copy. The tent softens the shafts.
//
// Pinholes (haze v3, rtx.atmosphere.hazeSkyVisibilityPinholes): in a closed room or cave one sky ray in thousands
// finds a crack between two meshes. It leaves a small visibility in a single froxel or cell for half a second, and in
// a picture exposed for the room the daylight sky makes that a pale square. So a filtered visibility under the
// setting fades to none. The history keeps the unfiltered value.
//
// AP_FILTER_SKY_UPSAMPLE (haze v3 with its sky visibility on the coarse cell grid of haze_v3_sky_visibility): R
// comes from that grid instead, read trilinearly at the froxel's centre, leaving out the cell columns whose
// deepest surface lies in front of the froxel (the one-sided rule of hazeColumnTaps): such a cell at this depth
// took its sample in front of a nearer surface, in other air. The host passes skyRadius 0, and runs this variant
// every frame the cells were traced, also when nothing else is filtered.

#include "numos/lib/aerial_perspective.slangh"
#include "numos/lib/aerial_perspective_binding_indices.h"

struct ApFilterArgs {
  uint radius;     // B (local-light visibility); 0 copies it
  uint gridX;
  uint gridY;
  uint gridZ;
  uint skyRadius;  // R (sky visibility); 0 copies it
  uint edgeAware;  // 1: the edge test above; 0: every neighbor in the tent
  uint sunRadius;  // A (sun visibility, haze v3); 0 copies it
  float pinholes;  // R under this share fades to 0 (haze v3, hazeSkyVisibilityPinholes); 0 keeps it
};

layout(binding = AP_FILTER_ARGS)
ConstantBuffer<ApFilterArgs> filterArgs;

layout(binding = AP_FILTER_INPUT)
Texture3D<float4> auxInput;

layout(binding = AP_FILTER_OUTPUT, rgba16f)
RWTexture3D<float4> auxOutput;

layout(binding = AP_FILTER_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

// The deepest (R) and nearest (G) surface of each froxel column's screen tile, this frame.
layout(binding = AP_FILTER_TILE_DEPTH)
Texture2D<float2> tileDepth;

#if defined(AP_FILTER_SKY_UPSAMPLE)
// RG16F cells: R sky visibility, G age.
layout(binding = AP_FILTER_SKY_VISIBILITY)
Texture3D<float2> skyVisibility;

// The deepest (R) and nearest (G) surface of each cell column's screen tile.
layout(binding = AP_FILTER_SKY_TILE_DEPTH)
Texture2D<float2> skyTileDepth;

float apFilterSkyUpsample(uint3 froxel, ApFilterArgs a) {
  uint cx, cy, cz;
  skyVisibility.GetDimensions(cx, cy, cz);
  const vec3 cells = vec3(max(cx, 1u), max(cy, 1u), max(cz, 1u));
  const vec3 uvw = (vec3(froxel) + 0.5f) / vec3(max(a.gridX, 1u), max(a.gridY, 1u), max(a.gridZ, 1u));
  const vec3 g = clamp(uvw * cells - 0.5f, vec3(0.0f), cells - 1.0f);
  const vec3 base = clamp(floor(g), vec3(0.0f), max(cells - 2.0f, vec3(0.0f)));
  const vec3 f = saturate(g - base);
  const float forward = apFroxelSliceToDepth(uvw.z, atmosphereArgs);
  float kept = 0.0f;
  float keptWeight = 0.0f;
  float all = 0.0f;
  float allWeight = 0.0f;
  for (uint k = 0u; k < 4u; ++k) {
    const vec2 offset = vec2(float(k & 1u), float(k >> 1u));
    const int2 column = int2(min(base.xy + offset, cells.xy - 1.0f));
    const vec2 bilinear = lerp(1.0f - f.xy, f.xy, offset);
    const bool front = a.edgeAware != 0u && skyTileDepth.Load(int3(column, 0)).x < forward;
    for (uint z = 0u; z < 2u; ++z) {
      const int slice = int(min(base.z + float(z), cells.z - 1.0f));
      const float w = bilinear.x * bilinear.y * (z == 0u ? 1.0f - f.z : f.z);
      const float v = skyVisibility.Load(int4(column, slice, 0)).x;
      all += w * v;
      allWeight += w;
      if (!front) {
        kept += w * v;
        keptWeight += w;
      }
    }
  }
  // Every column in front (a froxel no pixel sees past a nearer surface): the plain trilinear read.
  return keptWeight > 1e-6f ? kept / keptWeight : all / max(allWeight, 1e-6f);
}
#endif

float apWithoutPinholes(float visibility, float pinholes) {
  if (visibility >= pinholes) {
    return visibility;
  }
  const float x = visibility / pinholes;
  return visibility * x * x * (3.0f - 2.0f * x);
}

static const int kApLocalFilterMaxRadius = 2;
static const int kApFilterSide = 2 * kApLocalFilterMaxRadius + 1;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 froxel : SV_DispatchThreadID) {
  const ApFilterArgs a = filterArgs;
  if (any(froxel >= uint3(a.gridX, a.gridY, a.gridZ))) {
    return;
  }
  float4 center = auxInput.Load(int4(froxel, 0));
  const int localRadius = int(min(a.radius, uint(kApLocalFilterMaxRadius)));
  const int skyRadius = int(min(a.skyRadius, uint(kApLocalFilterMaxRadius)));
  const int sunRadius = int(min(a.sunRadius, uint(kApLocalFilterMaxRadius)));
  const int radius = max(max(localRadius, skyRadius), sunRadius);
  if (radius == 0) {
#if defined(AP_FILTER_SKY_UPSAMPLE)
    center.r = apFilterSkyUpsample(froxel, a);
#endif
    center.r = apWithoutPinholes(center.r, a.pinholes);
    auxOutput[froxel] = center;
    return;
  }
  // The columns whose nearest surface lies in front of this froxel's slice.
  const float nearFace = apFroxelSliceToDepth(float(froxel.z) / float(max(a.gridZ, 1u)), atmosphereArgs);
  bool blocked[kApFilterSide][kApFilterSide];
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int2 column = clamp(int2(froxel.xy) + int2(dx, dy), int2(0), int2(a.gridX, a.gridY) - 1);
      blocked[dy + kApLocalFilterMaxRadius][dx + kApLocalFilterMaxRadius] =
        a.edgeAware != 0u && tileDepth.Load(int3(column, 0)).y < nearFace;
    }
  }
  float3 sum = float3(0.0f);
  float3 weightSum = float3(0.0f);
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int2 neighbor = int2(froxel.xy) + int2(dx, dy);
      if (any(neighbor < 0) || neighbor.x >= int(a.gridX) || neighbor.y >= int(a.gridY)) {
        continue;
      }
      // This froxel is always kept. A neighbor two columns away is also left out when the column halfway
      // to it is blocked: the wall may lie between them.
      if (dx != 0 || dy != 0) {
        const int2 half = int2(dx, dy) / 2;
        if (blocked[dy + kApLocalFilterMaxRadius][dx + kApLocalFilterMaxRadius]
            || ((half.x != 0 || half.y != 0)
                && blocked[half.y + kApLocalFilterMaxRadius][half.x + kApLocalFilterMaxRadius])) {
          continue;
        }
      }
      const float4 v = auxInput.Load(int4(neighbor, froxel.z, 0));
      if (abs(dx) <= skyRadius && abs(dy) <= skyRadius) {
        const float w = float((skyRadius + 1 - abs(dx)) * (skyRadius + 1 - abs(dy)));
        sum.x += v.r * w;
        weightSum.x += w;
      }
      if (abs(dx) <= localRadius && abs(dy) <= localRadius) {
        const float w = float((localRadius + 1 - abs(dx)) * (localRadius + 1 - abs(dy)));
        sum.y += v.b * w;
        weightSum.y += w;
      }
      if (abs(dx) <= sunRadius && abs(dy) <= sunRadius) {
        const float w = float((sunRadius + 1 - abs(dx)) * (sunRadius + 1 - abs(dy)));
        sum.z += v.a * w;
        weightSum.z += w;
      }
    }
  }
  center.r = weightSum.x > 0.0f ? sum.x / weightSum.x : center.r;
  center.b = weightSum.y > 0.0f ? sum.y / weightSum.y : center.b;
  center.a = weightSum.z > 0.0f ? sum.z / weightSum.z : center.a;
#if defined(AP_FILTER_SKY_UPSAMPLE)
  center.r = apFilterSkyUpsample(froxel, a);
#endif
  center.r = apWithoutPinholes(center.r, a.pinholes);
  auxOutput[froxel] = center;
}
