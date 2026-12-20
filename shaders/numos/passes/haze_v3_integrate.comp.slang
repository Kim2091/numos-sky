// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3, integration: one thread per froxel column, front to back. Slice k's far edge gets the
// cumulative in-scatter S_k and the optical-depth residual dtau_k = tau_k - tauMean(z_k), both finite
// for any density (lib/haze_v3.slangh). Each slice adds its source, seen through the optical depth
// in front of it, with the escape factor of its own depth.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_INTEGRATE_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_INTEGRATE_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_INTEGRATE_LIT_MEDIUM)
Texture3D<float4> litMedium;

layout(binding = HAZE_INTEGRATE_OUTPUT, rgba16f)
RWTexture3D<float4> integratedOutput;

// See haze_v3_lit_medium: the slices past it were not lit this frame. Read only while args.hazeSkipHidden is set.
layout(binding = HAZE_INTEGRATE_HIDDEN_DEPTH)
Texture2D<float> hiddenDepth;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 column : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  if (any(column >= uint2(args.apFroxelSizeX, args.apFroxelSizeY))) {
    return;
  }
  const uint slices = max(args.apFroxelSlices, 1u);
  const vec2 uv = (vec2(column) + 0.5f) / vec2(args.apFroxelSizeX, args.apFroxelSizeY);
  const vec3 rayVector = apFroxelRayVector(uv, atmosphereCamera);
  const float kmPerForward = numosWorldToAirKm(length(rayVector), args);
  const vec3 dirYUp = normalize(worldToAtmosphereYUp(normalize(rayVector), args.isZUp != 0u, args.flipUpAxis != 0u));

  vec3 inScatter = vec3(0.0f);
  // args.hazeSunLobe: the sun's lobes in the second half (haze_v3_lit_medium), integrated alike: rgb as the
  // source, A (the Mie part's grey) through the slice's grey factors.
  const bool sunLobe = args.hazeSunLobe != 0u;
  vec4 lobeInScatter = vec4(0.0f);
  vec3 tauBefore = vec3(0.0f);
  float residual = 0.0f;
  float startKm = 0.0f;
  const float n = float(slices);
  const float hidden = args.hazeSkipHidden != 0u ? hiddenDepth.Load(int3(column, 0)) : kApNoSurface;
  for (uint slice = 0u; slice < slices; ++slice) {
    // Past hiddenDepth, haze_v3_lit_medium skipped this slice. Carry the last visible cumulative in-scatter and
    // residual straight through without integrating extra fog behind walls.
    if (apFroxelSliceToDepth(float(slice) / n, args) > hidden) {
      integratedOutput[uint3(column, slice)] = vec4(inScatter, residual);
      if (sunLobe) {
        integratedOutput[uint3(column, slice + slices)] = lobeInScatter;
      }
      continue;
    }
    const float endKm = apFroxelSliceToDepth(float(slice + 1u) / n, args) * kmPerForward;
    const vec4 lit = litMedium.Load(int4(column, slice, 0));
    residual += lit.a * (endKm - startKm);
    const vec3 tauMeanEnd = hazeTauMean(dirYUp, endKm, args);
    const vec3 tauEnd = max(tauMeanEnd + residual, tauBefore);
    // Optical depth never falls along a ray. Where a gap of the rolling fog or a clearing volume took more than
    // the mean profile holds (its excess is read at one point, the profile is integrated exactly), tauEnd stops
    // at tauBefore, and the residual stops with it: no lower than the smallest amount any channel needs to
    // reach tauBefore, so this slice's tauEnd is unchanged. Before, the deficit stayed in the residual. The
    // slices behind the gap then lost that much of their own fog (the front of the next bank was missing),
    // and the composite's lookup, which reads the residual without this clamp, found tau below 0, a
    // transmittance above 1 that brightened the scene behind the gap.
    const vec3 need = tauBefore - tauMeanEnd;
    residual = max(residual, min(need.x, min(need.y, need.z)));
    const vec3 sliceTau = tauEnd - tauBefore;
    const vec3 add = exp(-tauBefore) * hazeSliceInScatter(lit.rgb, sliceTau, endKm - startKm);
    if (all(isfinite(add))) {
      inScatter += add;
    }
    integratedOutput[uint3(column, slice)] = vec4(inScatter, residual);
    if (sunLobe) {
      const vec4 lobe = litMedium.Load(int4(column, slice + slices, 0));
      const vec3 lobeAdd = exp(-tauBefore) * hazeSliceInScatter(lobe.rgb, sliceTau, endKm - startKm);
      const float shareAdd = hazeGrey(exp(-tauBefore) * hazeSliceInScatter(vec3(lobe.a), sliceTau, endKm - startKm));
      if (all(isfinite(lobeAdd)) && isfinite(shareAdd)) {
        lobeInScatter += vec4(lobeAdd, shareAdd);
      }
      integratedOutput[uint3(column, slice + slices)] = lobeInScatter;
    }
    tauBefore = tauEnd;
    startKm = endKm;
  }
}
