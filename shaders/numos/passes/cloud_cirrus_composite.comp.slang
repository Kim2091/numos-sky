// Copyright 2026 Kim2091 (Sparkles)
// Copyright 2026 Veitaserum4
// SPDX-License-Identifier: Apache-2.0

// Layers the cloud sheets, cirrus (lib/cloud_cirrus.slangh) and altocumulus (lib/cloud_altocumulus.slangh),
// with the frame's cloud render, into the texture the host composites. This comes after the temporal and
// spatial filters and outside their history: the sheets hold no march noise to filter, and the filters
// would only soften them.
//
// Scene pixels pass through, unless the eye is above a sheet and the surface is beyond it. Output RGBA16F,
// the cloud render's format (premultiplied radiance, view-ray transmittance).

#include "numos/util/shader_types.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/util/camera.slangh"
#include "numos/lib/cloud_screen_tiles.slangh"

layout(binding = 0)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = 1)
ConstantBuffer<Camera> camera;

layout(binding = 2)
SamplerState cirrusMapSampler;

layout(binding = 3)
SamplerState lutSampler;

layout(binding = 4)
Texture2D<float2> cirrusMap;

layout(binding = 5)
Texture2D<float4> transmittanceLut;

layout(binding = 6)
Texture2D<float4> skyViewLut;

layout(binding = 7)
Texture2D<float4> multiscatteringLut;

layout(binding = 8)
Texture2D<float4> cloudInput;

layout(binding = 9)
Texture2D<float4> cloudDepth;

layout(binding = 10, rgba16f)
RWTexture2D<float4> cloudOutput;

layout(binding = 11)
Texture2D<float> linearViewZ;

layout(binding = 12)
Texture2D<float4> altocumulusMap;

// The tiles without cloud, in use while kCloudScreenTilesBit is set (cloud_screen_tiles.slangh).
layout(binding = 13)
Texture2D<uint> cloudScreenTiles;

struct CirrusCompositePush {
  float missLinearViewZ;  // FrameInputs: texels at or beyond this are sky
};
layout(push_constant)
ConstantBuffer<CirrusCompositePush> push;

#include "numos/lib/aerial_perspective.slangh"
#include "numos/lib/cloud_sheet_layers.slangh"

// numosApplyCloudComposite lays the height fog over a cloud it has a depth for. Where only a sheet
// shows it has none, so the fog in front is applied here, from the near field's edge likewise.
// Under the v3 haze (hazeV3Active) the host composite fogs such a pixel itself, with the v3 far fog.
vec3 sheetThroughFog(vec4 sheet, float distanceKm, vec3 viewDirYUp, float viewDirectionZ, AtmosphereArgs args) {
  const float distanceWorld = numosKmToWorld(distanceKm, args);
  const float nearEdgeWorld = min(args.apFroxelRange / max(abs(viewDirectionZ), 1e-6f), distanceWorld);
  const float fogT = exp(-apFogOpticalDepth(viewDirYUp, nearEdgeWorld, distanceWorld, args));
  const vec3 fogLight = apFarFogRadiance(viewDirYUp, args, transmittanceLut, multiscatteringLut, lutSampler);
  return sheet.rgb * fogT + fogLight * ((1.0f - fogT) * sheet.a);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID) {
  uint2 size;
  cloudOutput.GetDimensions(size.x, size.y);
  if (any(pixel >= size)) {
    return;
  }
  // Below the sheets only surfaces show here, and no cloud within the denoise's reach (cloud_denoise reads 3 pixels
  // around its groups of 8x8): the output holds the same empty values already.
  const int2 group = int2(pixel / 8u) * 8;
  if ((atmosphereArgs.cloudScreenInterleave & kCloudScreenTilesBit) != 0u
      && cloudScreenTilesIdle(cloudScreenTiles, group - 3, group + 10, size)) {
    return;
  }
  const vec4 cloud = cloudInput.Load(int3(pixel, 0));
  const vec4 depth = cloudDepth.Load(int3(pixel, 0));
  // From the host's depth, not cloudDepth.z: the march's clear-sky path writes that as sky everywhere.
  const AtmosphereArgs args = atmosphereArgs;
  const float viewZ = abs(linearViewZ.Load(int3(pixel, 0)));
  const bool miss = viewZ >= push.missLinearViewZ;
  if (!miss && !cirrusEyeAbove(args) && !altocumulusEyeAbove(args)) {
    cloudOutput[pixel] = cloud;
    return;
  }
  // The ray through this pixel, jittered as the host's sample was.
  const vec2 screenUV = cameraPixelCoordinateToScreenUV(camera, ivec2(pixel));
  const CameraDirections ray = cameraScreenUVToDirection(camera, screenUV, true);
  const vec3 viewDirYUp = normalize(worldToAtmosphereYUp(ray.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0u));
  const CameraDirections nextRay = cameraScreenUVToDirection(camera, cameraPixelCoordinateToScreenUV(camera, ivec2(pixel) + ivec2(1, 0)), true);
  const float pixelAngle = length(nextRay.worldDirection - ray.worldDirection);

  float cirrusKm, altocumulusKm;
  vec4 cirrus = cirrusEvaluate(viewDirYUp, args, pixelAngle, cirrusMap, cirrusMapSampler, transmittanceLut, skyViewLut,
                               lutSampler, cirrusKm);
  vec4 altocumulus = altocumulusEvaluate(viewDirYUp, args, pixelAngle, altocumulusMap, cirrusMapSampler, transmittanceLut,
                                         skyViewLut, lutSampler, altocumulusKm);
  if (!miss) {
    // Only a sheet between the eye and the surface shows.
    const float forwardPerDistance = max(abs(cameraScreenUVToDirection(camera, screenUV, false).viewDirection.z), 1e-6f);
    const float surfaceKm = numosWorldToKm(viewZ / forwardPerDistance, args);
    if (!cirrusEyeAbove(args) || cirrusKm >= surfaceKm) {
      cirrus = vec4(0.0f);
    }
    if (!altocumulusEyeAbove(args) || altocumulusKm >= surfaceKm) {
      altocumulus = vec4(0.0f);
    }
  }
  const bool hazeV3 = args.apHazeMode != 0u && args.apFroxelSizeX != 0u;
  if (!hazeV3 && args.fogExtinctionPerKm > 0.0f && depth.y <= 0.0f) {
    if (cirrus.a > 0.0f) {
      cirrus.rgb = sheetThroughFog(cirrus, cirrusKm, viewDirYUp, ray.viewDirection.z, args);
    }
    if (altocumulus.a > 0.0f) {
      altocumulus.rgb = sheetThroughFog(altocumulus, altocumulusKm, viewDirYUp, ray.viewDirection.z, args);
    }
  }
  cloudOutput[pixel] = cloudSheetsWithCloud(cloud, cirrus, cirrusKm, altocumulus, altocumulusKm, args);
}
