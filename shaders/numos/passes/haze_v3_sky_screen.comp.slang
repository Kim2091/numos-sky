// SPDX-License-Identifier: Apache-2.0

// Haze v3, sky screen volume: the colour of the fog past the froxel range for the camera's own rays that reach the
// sky or a cloud, per froxel column (host/numos_host.slangh, numosHazeSkyScreen). The colour changes slowly over the
// screen, so it is lit here once per column and read bilinearly by every pixel. The fog's opacity, which has a sharp
// horizon and must match the near field's, stays exact per pixel.
//
// Slice k holds the mean colour (in-scatter / opacity) of the fog from the range out to where it has reached
// (k + 1) / HAZE_SKY_SCREEN_SLICES of its whole opacity, so that a cloud in the fog reads the fog in front of it. The
// last slice is the whole fog, the level stretch of a ray below the horizon included. Alpha is 1: a host that binds no
// volume reads 0 there, and lights the fog per pixel.

#include "numos/lib/haze_v3_lights.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_SKY_SCREEN_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_SKY_SCREEN_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_SKY_SCREEN_OUTPUT, rgba16f)
RWTexture3D<float4> skyScreenOutput;

layout(binding = HAZE_SKY_SCREEN_TRANSMITTANCE_INPUT)
Texture2D<float4> transmittanceLutInput;

layout(binding = HAZE_SKY_SCREEN_SKY_VIEW_INPUT)
Texture2D<float4> skyViewLutInput;

layout(binding = HAZE_SKY_SCREEN_CLOUD_SKY_INPUT)
Texture2D<float4> cloudSkyLutInput;

layout(binding = HAZE_SKY_SCREEN_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_SKY_SCREEN_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_SKY_SCREEN_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_SKY_SCREEN_FAR_SCATTER)
Texture3D<float4> farScatterInput;

layout(binding = HAZE_SKY_SCREEN_FAR_TRANSMITTANCE)
Texture3D<float4> farTransmittanceInput;

layout(binding = HAZE_SKY_SCREEN_FAR_SAMPLER)
SamplerState farSampler;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  const uint2 grid = uint2(max(args.apFroxelSizeX, 1u), max(args.apFroxelSizeY, 1u));
  if (any(id.xy >= grid) || id.z >= HAZE_SKY_SCREEN_SLICES) {
    return;
  }
  const vec2 screenUV = (vec2(id.xy) + 0.5f) / vec2(grid);
  const CameraDirections ray = cameraScreenUVToDirection(atmosphereCamera, screenUV, false);
  const vec3 dirYUp = normalize(worldToAtmosphereYUp(ray.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0u));
  const float rangeDistance = args.apFroxelRange / max(abs(ray.viewDirection.z), 1e-6f);
  const float groundKm = hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args);
  const bool toGround = groundKm < kHazeInfiniteKm;
  const float groundWorld = numosAirKmToWorld(groundKm, args);
  // As numosHazeSkyNearDistance: a ray below the horizon is read to the fog's ground level only.
  const float startWorld = min(rangeDistance, groundWorld);
  const bool whole = id.z + 1u == HAZE_SKY_SCREEN_SLICES;

  float endWorld = toGround ? groundWorld : 1e30f;
  if (!whole) {
    const float opacity = 1.0f - exp(-min(hazeFogOpticalDepth(dirYUp, startWorld, endWorld, args), 80.0f));
    const float part = opacity * float(id.z + 1u) / float(HAZE_SKY_SCREEN_SLICES);
    const float startKm = numosWorldToAirKm(startWorld, args);
    const float lengthKm = max(min(numosWorldToAirKm(endWorld, args), kHazeInfiniteKm) - startKm, 0.0f);
    const float km = hazeFogInvertColumn(-log(max(1.0f - part, 1e-30f)), args.apCameraAltitudeKm + dirYUp.y * startKm,
                                         dirYUp.y, lengthKm, args);
    endWorld = numosAirKmToWorld(startKm + km, args);
  }
  float fogT;
  vec3 fog = hazeFarFog(dirYUp, startWorld, endWorld, args, transmittanceLutInput, skyViewLutInput, cloudSkyLutInput,
                        lutSampler, cloudShadowMap, cloudSampler, farScatterInput, farTransmittanceInput, farSampler,
                        fogT);
  if (whole && toGround) {
    float levelT;
    fog += fogT * hazeGroundLevelFogFar(dirYUp, groundKm, args, transmittanceLutInput, skyViewLutInput,
                                        cloudSkyLutInput, lutSampler, farScatterInput, farTransmittanceInput,
                                        farSampler, levelT);
    fogT *= levelT;
  }
  const float opacity = 1.0f - fogT;
  skyScreenOutput[id] = vec4(opacity > 1e-7f ? max(fog, vec3(0.0f)) / opacity : vec3(0.0f), 1.0f);
}
