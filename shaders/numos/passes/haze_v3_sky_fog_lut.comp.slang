// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the sky fog LUT (rtx.atmosphere.hazeSkyFogLut; lib/haze_v3_sky_fog_lut.h).
//
// One thread per azimuth column and elevation row: the fog past the froxel range along the texel's direction to the
// end of the fog (or down to the ground level and along it), as numos_host's numosHazeSkyFog works it out per pixel
// with the fog light table off, split by the phase toward the sun (lib/haze_v3_sky_fog_split.slangh) and divided by
// the fog's opacity. The fog starts where the composite's does: the froxel range over the direction's cosine to this
// frame's camera axis (|viewDirection.z| of cameraScreenUVToDirection), or the ground level where it comes first.
// Runs once a frame after the far field and the cloud sky-light LUT; the host's composite reads it.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/lib/haze_v3_sky_fog_lut.slangh"
#include "numos/lib/haze_v3_sky_fog_split.slangh"

layout(binding = HAZE_SKY_FOG_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_SKY_FOG_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_SKY_FOG_TRANSMITTANCE)
Texture2D<float4> transmittanceLut;

layout(binding = HAZE_SKY_FOG_SKY_VIEW)
Texture2D<float4> skyViewLut;

layout(binding = HAZE_SKY_FOG_CLOUD_SKY)
Texture2D<float4> cloudSkyLut;

layout(binding = HAZE_SKY_FOG_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_SKY_FOG_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_SKY_FOG_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_SKY_FOG_FAR_SCATTER)
Texture3D<float4> farScatter;

layout(binding = HAZE_SKY_FOG_FAR_TRANSMITTANCE)
Texture3D<float4> farTransmittance;

layout(binding = HAZE_SKY_FOG_OUTPUT, rgba32f)
RWTexture2D<float4> lutOutput;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  uint width;
  uint height;
  lutOutput.GetDimensions(width, height);
  const uint2 size = hazeSkyFogLutSize(width, height);
  if (id.x >= width || id.y >= size.y) {
    return;
  }
  const vec3 dirYUp = hazeSkyFogLutDirection(id, size);
  const vec3 dirWorld = normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
  // The camera's axis in world space: view direction (0, 0, +-1) through viewToWorld, as cameraScreenUVToDirection.
  const vec3 axisWorld = normalize(mul(mat3(atmosphereCamera.viewToWorld), vec3(0.0f, 0.0f, 1.0f)));
  const float forwardPerDistance = max(abs(dot(dirWorld, axisWorld)), 1e-6f);
  const float rangeDistance = args.apFroxelRange / forwardPerDistance;
  const float start = min(rangeDistance, numosAirKmToWorld(hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args), args));
  const HazeSkyFogSplit s = hazeSkyFogSplit(dirYUp, start, args, transmittanceLut, skyViewLut, cloudSkyLut, lutSampler,
                                            cloudShadowMap, cloudSampler, farScatter, farTransmittance, lutSampler);
  const float opacity = 1.0f - s.fogT;
  const float scale = opacity > 1e-7f ? 1.0f / opacity : 0.0f;
  lutOutput[id] = vec4(s.sun * scale, 1.0f);
  lutOutput[uint2(id.x, id.y + size.y)] = vec4(s.rest * scale, 1.0f);
  lutOutput[uint2(id.x, id.y + 2u * size.y)] = vec4(s.level * scale, 1.0f);
}
