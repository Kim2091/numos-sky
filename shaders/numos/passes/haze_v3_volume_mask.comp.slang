// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3, volume mask: which local fog volumes may touch each block of the lit pass (lib/haze_v3_volume.h).
//
// One thread per block: AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE^2 froxels by one depth slice, the lit pass's thread
// group, so a group of the lit pass reads one record. The block's cell is bounded by a sphere, as the lamps'
// cull does it (aerial_perspective_light_cull.comp.slang); every sample the lit pass takes in the block lies in
// it (the column's centre ray, between the slice's near and far depth).
//
// Two steps per volume, each able to err only toward "touches":
//   1. the volume's bounding sphere against the block's sphere;
//   2. the volume's own shape: the block's centre taken into the volume's unit space (toUnitX/Y/Z), the unit
//      shape widened by the block's radius times the length of each toUnit row. A point within the block's
//      radius of the centre moves at most that far along each unit axis, so a block with any point inside the
//      shape passes. Box: per axis. Ellipsoid: per axis (it lies inside its box), and its unit sphere widened
//      by the radius times the rows' combined length, a bound on the matrix's stretch for any axes.
// The second step matters for long thin volumes (a corridor, a fog bank along a valley): a sphere around a
// 200 m long, 10 m wide box marks 76 times as many blocks as the box itself does (zones plan, phase 0b).
// A volume's weight is 0 at and past its unit surface (hazeVolumeWeight), so nothing outside is lost.
//
// The cap: volumes are visited from the highest index (the highest priority) down, and bits stop being
// switched on after HAZE_VOLUME_BLOCK_CAP of them. The lit pass walks the bits from the lowest up, so it adds
// the kept volumes up in priority order and never does more than the cap's work per froxel. Blocks where the
// cap left a touching volume out are counted, one atomic per thread group.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/aerial_perspective_light.h"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_MASK_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_MASK_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_MASK_VOLUMES)
ConstantBuffer<HazeFogVolumeList> hazeVolumes;

layout(binding = HAZE_MASK_OUTPUT)
RWStructuredBuffer<uint2> volumeMask;

layout(binding = HAZE_MASK_STATS)
RWStructuredBuffer<uint> maskStats;

groupshared uint s_overCap;

[shader("compute")]
[numthreads(4, 4, 4)]
void main(uint3 threadId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex) {
  const AtmosphereArgs args = atmosphereArgs;
  if (groupIndex == 0u) {
    s_overCap = 0u;
  }
  GroupMemoryBarrierWithGroupSync();

  const bool inGrid = all(threadId.xy < uint2(args.apLocalLightTilesX, args.apLocalLightTilesY))
                   && threadId.z < args.apFroxelSlices;
  if (inGrid) {
    const uint blockIndex = (threadId.z * args.apLocalLightTilesY + threadId.y) * args.apLocalLightTilesX + threadId.x;

    // The block's cell, clamped at the grid's edge, bounded by a sphere around its eight corners.
    const vec2 gridSize = vec2(args.apFroxelSizeX, args.apFroxelSizeY);
    const float tile = float(AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE);
    const vec2 uvMin = vec2(threadId.xy) * tile / gridSize;
    const vec2 uvMax = min((vec2(threadId.xy) + 1.0f) * tile, gridSize) / gridSize;
    const float slices = float(max(args.apFroxelSlices, 1u));
    const float nearForward = apFroxelSliceToDepth(float(threadId.z) / slices, args);
    const float farForward = apFroxelSliceToDepth(float(threadId.z + 1u) / slices, args);
    vec3 corners[8];
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner) {
      const vec2 uv = vec2((corner & 1u) != 0u ? uvMax.x : uvMin.x, (corner & 2u) != 0u ? uvMax.y : uvMin.y);
      corners[corner] = apFroxelRayVector(uv, atmosphereCamera) * ((corner & 4u) != 0u ? farForward : nearForward);
    }
    vec3 center = vec3(0.0f);
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
      center += corners[i];
    }
    center *= 0.125f;
    float radiusSq = 0.0f;
    [unroll]
    for (uint j = 0u; j < 8u; ++j) {
      radiusSq = max(radiusSq, dot(corners[j] - center, corners[j] - center));
    }
    const float radius = sqrt(radiusSq);
    const vec3 centerWorld = args.cameraPosition + center;

    const uint count = min(args.hazeVolumeCount, HAZE_MAX_VOLUMES);
    uint2 mask = uint2(0u);
    uint kept = 0u;
    bool overCap = false;
    for (uint k = 0u; k < count; ++k) {
      const uint index = count - 1u - k;
      const vec3 d = centerWorld - hazeVolumes.volumes[index].center;
      const float reach = radius + hazeVolumes.volumes[index].boundRadius;
      if (dot(d, d) > reach * reach) {
        continue;
      }
      const vec3 rowX = hazeVolumes.volumes[index].toUnitX;
      const vec3 rowY = hazeVolumes.volumes[index].toUnitY;
      const vec3 rowZ = hazeVolumes.volumes[index].toUnitZ;
      const vec3 q = vec3(dot(rowX, d), dot(rowY, d), dot(rowZ, d));
      const vec3 widen = radius * vec3(length(rowX), length(rowY), length(rowZ));
      if (any(abs(q) > 1.0f + widen)) {
        continue;
      }
      if (hazeVolumes.volumes[index].shape != HAZE_VOLUME_SHAPE_BOX && length(q) > 1.0f + length(widen)) {
        continue;
      }
      if (kept >= HAZE_VOLUME_BLOCK_CAP) {
        overCap = true;
        break;
      }
      if (index < 32u) {
        mask.x |= 1u << index;
      } else {
        mask.y |= 1u << (index - 32u);
      }
      ++kept;
    }
    volumeMask[blockIndex] = mask;
    if (overCap) {
      InterlockedAdd(s_overCap, 1u);
    }
  }

  GroupMemoryBarrierWithGroupSync();
  if (groupIndex == 0u && s_overCap != 0u) {
    InterlockedAdd(maskStats[HAZE_VOLUME_MASK_STATS_BLOCKS_OVER_CAP], s_overCap);
  }
}
