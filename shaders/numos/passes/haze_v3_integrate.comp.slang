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
  vec3 tauBefore = vec3(0.0f);
  float residual = 0.0f;
  float startKm = 0.0f;
  for (uint slice = 0u; slice < slices; ++slice) {
    const float endKm = apFroxelSliceToDepth(float(slice + 1u) / float(slices), args) * kmPerForward;
    const vec4 lit = litMedium.Load(int4(column, slice, 0));
    residual += lit.a * (endKm - startKm);
    const vec3 tauEnd = max(hazeTauMean(dirYUp, endKm, args) + residual, tauBefore);
    const vec3 sliceTau = tauEnd - tauBefore;
    const vec3 add = exp(-tauBefore) * hazeSliceInScatter(lit.rgb, sliceTau, endKm - startKm);
    if (all(isfinite(add))) {
      inScatter += add;
    }
    integratedOutput[uint3(column, slice)] = vec4(inScatter, residual);
    tauBefore = tauEnd;
    startKm = endKm;
  }
}
