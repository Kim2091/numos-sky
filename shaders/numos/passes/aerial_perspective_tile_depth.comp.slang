// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Aerial perspective near field, tile depth (docs/aerial-perspective-v2.md, section 4.2.2).
//
// One thread per froxel column. Writes the deepest visible surface over the column's screen tile
// (apTileSurfaceForward: kApNoSurface if any of its pixels sees the sky, or without depth), so the
// integration, its sky filter and the composite read one texel per column instead of the tile's
// pixels.

#include "numos/lib/aerial_perspective.slangh"
#include "numos/lib/aerial_perspective_binding_indices.h"

layout(binding = AP_TILE_DEPTH_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = AP_TILE_DEPTH_SURFACE_ARGS)
ConstantBuffer<ApSurfaceArgs> surfaceArgs;

layout(binding = AP_TILE_DEPTH_LINEAR_VIEW_Z)
Texture2D<float> sceneLinearViewZ;

layout(binding = AP_TILE_DEPTH_OUTPUT, r32f)
RWTexture2D<float> tileDepthOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 column : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  if (any(column >= uint2(args.apFroxelSizeX, args.apFroxelSizeY))) {
    return;
  }
  tileDepthOutput[column] = apTileSurfaceForward(sceneLinearViewZ, surfaceArgs, column, args);
}
