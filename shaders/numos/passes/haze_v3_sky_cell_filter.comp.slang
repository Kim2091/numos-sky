// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: an edge-aware 3x3 filter over the sky visibility cells (rtx.atmosphere.hazeSkyVisibilityCellFilter;
// docs/aerial-perspective-v2.md, "Fewer froxel rays").
//
// One thread per cell. Runs after haze_v3_sky_visibility and before the froxel filter's upsample
// (aerial_perspective_froxel_filter_sky_upsample), which then reads this pass's output instead of the cells. With
// 12 px cells and no filter the sky light in shaded air shows coarse blotches where the froxel grid's sky was
// filtered over about three 4 px froxels; a tent of 1 2 1 x 1 2 1 cells within the slice evens them out.
//
// The rule is the upsample's: a neighbour cell whose column's deepest surface (cell tile depth R) lies in front of
// this cell's centre depth took its sample in front of a nearer surface, in other air (the far side of a wall or a
// door frame), and is left out. This cell itself is always kept. With rtx.atmosphere.aerialPerspectiveEdgeAwareFilter
// off every neighbour is kept, as in the upsample.
//
// The cell pass keeps the unfiltered cells as its history, so the filter never feeds back into itself. Output RG16F:
// R filtered sky visibility, G this cell's age unchanged.

#include "numos/lib/aerial_perspective.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

// The frame's AtmosphereArgs with the cell grid in apFroxelSizeX/Y and apFroxelSlices (as bound to
// haze_v3_sky_visibility), so apFroxelSliceToDepth gives the cells' depths.
layout(binding = HAZE_SKY_FILTER_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

// This frame's cells (RG16F: R sky visibility, G age / 255).
layout(binding = HAZE_SKY_FILTER_INPUT)
Texture3D<float2> cellInput;

// The deepest (R) and nearest (G) surface of each cell column's screen tile, this frame.
layout(binding = HAZE_SKY_FILTER_TILE_DEPTH)
Texture2D<float2> cellTileDepth;

layout(binding = HAZE_SKY_FILTER_OUTPUT, rg16f)
RWTexture3D<float2> cellOutput;

// Renderer::Impl::dispatchHazeSkyCellFilter.
struct HazeSkyCellFilterParams {
  uint cellsX;
  uint cellsY;
  uint cellsZ;
  uint edgeAware;  // aerialPerspectiveEdgeAwareFilter
};

layout(binding = HAZE_SKY_FILTER_PARAMS)
ConstantBuffer<HazeSkyCellFilterParams> params;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 cell : SV_DispatchThreadID) {
  const HazeSkyCellFilterParams p = params;
  if (any(cell >= uint3(p.cellsX, p.cellsY, p.cellsZ))) {
    return;
  }
  const float2 center = cellInput.Load(int4(cell, 0));
  const float forward = apFroxelSliceToDepth((float(cell.z) + 0.5f) / float(max(p.cellsZ, 1u)), atmosphereArgs);
  float sum = 0.0f;
  float weightSum = 0.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const int2 column = int2(cell.xy) + int2(dx, dy);
      if (any(column < 0) || column.x >= int(p.cellsX) || column.y >= int(p.cellsY)) {
        continue;
      }
      if ((dx != 0 || dy != 0) && p.edgeAware != 0u && cellTileDepth.Load(int3(column, 0)).x < forward) {
        continue;
      }
      const float w = float((2 - abs(dx)) * (2 - abs(dy)));
      sum += w * cellInput.Load(int4(column, cell.z, 0)).x;
      weightSum += w;
    }
  }
  cellOutput[cell] = float2(sum / max(weightSum, 1e-6f), center.y);
}
