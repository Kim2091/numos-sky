// Copyright 2026 Kim2091 (Sparkles)
// Copyright 2026 Veitaserum4
// SPDX-License-Identifier: Apache-2.0

//!variant cloud_cirrus_map_mip.comp
//!variant cloud_altocumulus_map_mip.comp
//!>       ALTOCUMULUS_MAP
//!end-variants

// The cloud sheets' map mip chains. Fills mip N from mip N-1 with a 2x2 box: one linear tap at the destination
// texel's centre lands between four source texels, and the repeat sampler wraps the tiling edges
// (generate_mipmap clamps, which would show the tile's seam at a distance).

#include "numos/util/shader_types.h"

#ifdef ALTOCUMULUS_MAP
typedef float4 MapTexel;
#define MAP_FORMAT rgba8
#else
typedef float2 MapTexel;
#define MAP_FORMAT rg16f
#endif

layout(binding = 0)
Texture2D<MapTexel> cirrusMapSrc;

layout(binding = 1)
SamplerState cirrusMapBoxSampler;

layout(binding = 2, MAP_FORMAT)
RWTexture2D<MapTexel> cirrusMapDst;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID) {
  uint2 size;
  cirrusMapDst.GetDimensions(size.x, size.y);
  if (any(pixel >= size)) {
    return;
  }
  cirrusMapDst[pixel] = cirrusMapSrc.SampleLevel(cirrusMapBoxSampler, (vec2(pixel) + 0.5f) / vec2(size), 0);
}
