// Copyright 2026 Kim2091 (Sparkles)
// Copyright 2026 Veitaserum4
// SPDX-License-Identifier: Apache-2.0

// The cloud sheets' shadows: fills the cloud shadow map's last layer (cloudSheetShadowMapSunOpticalDepth
// in lib/cloud_shadow_map.slangh) with the optical depth the sun's beam crosses at each point of a window
// of each sheet, x the cirrus and y the altocumulus. Hosts already read this texture for the clouds'
// shadow, so they need no new binding. Runs every frame a sheet casts a shadow: the wind moves it, and it
// is a single layer.

#include "numos/util/shader_types.h"
#include "numos/lib/atmosphere_args.h"

layout(binding = 0)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = 1, rg16f)
RWTexture3D<float2> cloudShadowMapOutput;

layout(binding = 2)
SamplerState cirrusMapSampler;

layout(binding = 3)
Texture2D<float2> cirrusMap;

layout(binding = 4)
Texture2D<float4> altocumulusMap;

#include "numos/lib/cloud_altocumulus.slangh"
#include "numos/lib/cloud_cirrus.slangh"

// The sun's cosine with a sheet's up at a world position. The planet's centre lies under the camera
// (getCloudPlanetCenter).
float sheetSunCos(vec2 world, float altitudeKm, AtmosphereArgs args) {
  const vec2 outward = (world - args.cameraWorldPosYUpKm.xz) / (args.planetRadius + altitudeKm);
  const vec3 up = vec3(outward.x, sqrt(max(1.0f - dot(outward, outward), 0.0f)), outward.y);
  return abs(dot(vec3(args.cloudCirrusShadowDirX, args.cloudCirrusShadowDirY, args.cloudCirrusShadowDirZ), up));
}

float altocumulusShadowDepth(vec2 d, AtmosphereArgs args) {
  if (args.cloudAltocumulusShadowLive == 0u) {
    return 0.0f;
  }
  const vec2 world = vec2(args.cloudAltocumulusShadowCenterX, args.cloudAltocumulusShadowCenterZ) + d * args.cloudAltocumulusShadowHalfKm;
  const float sunCos = max(sheetSunCos(world, args.cloudAltocumulusAltitude, args), kAltocumulusMinSlantCos);
  // The mip that blurs the cloudlets as the sun's disc does on the ground below, a texel of the window at least.
  const float penumbraKm = 2.0f * args.sunAngularRadius * args.cloudAltocumulusAltitude / sunCos;
  const float footprintKm = max(2.0f * args.cloudAltocumulusShadowHalfKm / float(kCloudShadowMapSize), penumbraKm);
  const float column = altocumulusColumnShare(world, footprintKm, args, altocumulusMap, cirrusMapSampler);
  return kAltocumulusBeamDepthScale * args.cloudAltocumulusOpticalDepth * column / sunCos;
}

float cirrusShadowDepth(vec2 d, AtmosphereArgs args) {
  if (args.cloudCirrusShadowLive == 0u) {
    return 0.0f;
  }
  const vec2 world = vec2(args.cloudCirrusShadowCenterX, args.cloudCirrusShadowCenterZ) + d * args.cloudCirrusShadowHalfKm;
  // One texel of the window is one of the map's at mip 0 (Renderer::Impl::kCloudCirrusShadowHalfKm).
  const float column = cirrusColumnShare(world, 0.0f, args, cirrusMap, cirrusMapSampler);
  return kCirrusBeamDepthScale * args.cloudCirrusOpticalDepth * column
       / max(sheetSunCos(world, args.cloudCirrusAltitude, args), kCloudSheetMinSlantCos);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 texel : SV_DispatchThreadID) {
  if (any(texel >= uint2(kCloudShadowMapSize))) {
    return;
  }
  const AtmosphereArgs args = atmosphereArgs;
  const vec2 d = (vec2(texel) + 0.5f) / float(kCloudShadowMapSize) * 2.0f - 1.0f;
  cloudShadowMapOutput[uint3(texel, kCloudShadowMapCirrusLayer)] = vec2(cirrusShadowDepth(d, args), altocumulusShadowDepth(d, args));
}
