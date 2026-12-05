// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3, lit medium: per froxel, medium() and its light, every frame and without history.
// Phase 1 lights the medium with the unshadowed sun and the isotropic sky light.
//
// One sample per froxel, at the centre of its slice along the column's centre ray. Its depth follows
// the sampling rule of the plan's section 2.3 with the depth of the column's centre pixel:
//   * the surface lies beyond the froxel: the sample stays;
//   * the surface lies inside the froxel, in front of the sample: the sample moves in front of it;
//   * the surface lies in front of the froxel: the sample stays at its true position, where it stands
//     for the air the tile's other pixels see.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_LIT_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_LIT_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_LIT_LINEAR_VIEW_Z)
Texture2D<float> sceneLinearViewZ;

layout(binding = HAZE_LIT_SURFACE_ARGS)
ConstantBuffer<ApSurfaceArgs> surfaceArgs;

layout(binding = HAZE_LIT_TRANSMITTANCE_INPUT)
Texture2D<float4> transmittanceLutInput;

layout(binding = HAZE_LIT_MULTISCATTERING_INPUT)
Texture2D<float4> multiscatteringLutInput;

layout(binding = HAZE_LIT_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_LIT_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_LIT_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_LIT_OUTPUT, rgba16f)
RWTexture3D<float4> litMediumOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 froxel : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  if (any(froxel >= uint3(args.apFroxelSizeX, args.apFroxelSizeY, args.apFroxelSlices))) {
    return;
  }
  const float n = float(max(args.apFroxelSlices, 1u));
  const vec2 uv = (vec2(froxel.xy) + 0.5f) / vec2(args.apFroxelSizeX, args.apFroxelSizeY);
  const vec3 rayVector = apFroxelRayVector(uv, atmosphereCamera);
  const vec3 dirWorld = normalize(rayVector);
  const vec3 dirYUp = normalize(worldToAtmosphereYUp(dirWorld, args.isZUp != 0u, args.flipUpAxis != 0u));

  const float zNear = apFroxelSliceToDepth(float(froxel.z) / n, args);
  const float zFar = apFroxelSliceToDepth(float(froxel.z + 1u) / n, args);
  float z = apFroxelSliceToDepth((float(froxel.z) + 0.5f) / n, args);
  const float surface = apSurfaceForward(sceneLinearViewZ, surfaceArgs, uv);
  if (surface > zNear && surface < z) {
    z = max(apSurfaceSampleLimit(surface, args), zNear);
  }

  const vec3 worldPos = args.cameraPosition + rayVector * z;
  const HazeMedium m = hazeMedium(worldPos, args);
  const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
  const vec3 sun = hazeSunAt(m, args, transmittanceLutInput, lutSampler, cloudT);
  const vec3 sky = hazeSkyAt(m, args, multiscatteringLutInput, lutSampler);
  vec3 encoded = hazeEncodeSource(hazeSource(m, dirYUp, sun, sky, args), m);
  if (!all(isfinite(encoded))) {
    encoded = vec3(0.0f);
  }
  // The medium is the mean profile in this phase, so no extinction lies outside the closed form.
  litMediumOutput[froxel] = vec4(encoded, 0.0f);
}
