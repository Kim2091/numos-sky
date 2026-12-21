// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant haze_v3_lit_medium.comp
//!variant haze_v3_lit_medium_table.comp
//!>       HAZE_FOG_LIGHT_TABLE
//!variant haze_v3_lit_medium_roll.comp
//!>       HAZE_ROLL_NOISE_TEXTURE
//!variant haze_v3_lit_medium_table_roll.comp
//!>       HAZE_FOG_LIGHT_TABLE
//!>       HAZE_ROLL_NOISE_TEXTURE
//!end-variants

// Haze v3, lit medium: per froxel, medium() and its light, every frame and without history.
// It lights the medium with the sun, the isotropic sky light and the local lights of the froxel's
// cluster, each integrated in closed form over the froxel's view segment (lib/haze_v3_lights.slangh).
// The sun takes the scene's visibility of it at the froxel (sunVisibility) while Scene Shadows traces
// it, the sky the froxel's sky visibility (localVisibility R) while Scene Shadows traces that too, and
// the local lights the froxel's local-light visibility (localVisibility B) while Local Light Shadows
// traces it.
// A light the per-pixel glow takes over (the tile's glow list) is weighted 1 - w at the column's centre ray.
//
// One sample per froxel, at the centre of its slice along the column's centre ray. Its depth follows
// the sampling rule of the plan's section 2.3 with the depth of the column's centre pixel:
//   * the surface lies beyond the froxel: the sample stays;
//   * the surface lies inside the froxel, in front of the sample: the sample moves in front of it;
//   * the surface lies in front of the froxel: the sample stays at its true position, where it stands
//     for the air the tile's other pixels see.

#include "numos/lib/haze_v3_binding_indices.h"
#ifdef HAZE_ROLL_NOISE_TEXTURE
// The rolling fog's noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3_roll_noise.h) and its linear,
// repeating sampler, read instead of the hashed noise. Only the _roll variants have it; the others compile exactly as
// before the volume.
layout(binding = HAZE_LIT_ROLL_NOISE)
Texture3D<float> hazeRollNoiseVolume;
layout(binding = HAZE_LIT_ROLL_NOISE_SAMPLER)
SamplerState hazeRollNoiseSampler;
#define HAZE_ROLL_NOISE_VOLUME hazeRollNoiseVolume
#define HAZE_ROLL_NOISE_SAMPLER hazeRollNoiseSampler
#endif
#include "numos/lib/haze_v3_lights.slangh"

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

layout(binding = HAZE_LIT_SKY_VIEW_INPUT)
Texture2D<float4> skyViewLutInput;

// The cloud sky-light LUT (cloud_sky_transmittance_lut.comp.slang): the clouds' own light and their
// transmittance per sky direction, for the haze's sky light under cloud (hazeSkyRadiance).
layout(binding = HAZE_LIT_CLOUD_SKY_INPUT)
Texture2D<float4> cloudSkyLutInput;

layout(binding = HAZE_LIT_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_LIT_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_LIT_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_LIT_OUTPUT, rgba16f)
RWTexture3D<float4> litMediumOutput;

layout(binding = HAZE_LIT_LIGHTS)
StructuredBuffer<AerialPerspectiveLight> lights;

layout(binding = HAZE_LIT_LIGHT_CLUSTERS)
StructuredBuffer<uint> lightClusters;

layout(binding = HAZE_LIT_SHAPING_ATLAS)
Texture2DArray<float4> shapingAtlas;

layout(binding = HAZE_LIT_SHAPING_SAMPLER)
SamplerState shapingSampler;

layout(binding = HAZE_LIT_VOLUMES)
StructuredBuffer<HazeFogVolume> hazeVolumes;

// The scene's visibility of the sun per froxel, in A: the traced froxel lighting volume of this frame
// (aerial_perspective_froxel_lighting, run sun-only under v3), on the same grid. Read only while
// args.apSceneShadow is set, which the host clears when it did not trace this frame.
layout(binding = HAZE_LIT_SUN_VISIBILITY)
Texture3D<float4> sunVisibility;

// The scene's visibility of the froxel's local lights, in B: the share of the cluster's unshadowed light
// (weighted by each light's brightness at the froxel) that its shadow rays found unblocked, one ray a frame
// over the froxel's history (aerial_perspective_froxel_lighting), after the local-light visibility filter.
// The composite's per-pixel glow reads the same volume. Read only while args.apLocalLightShadows is set,
// which the host clears when it did not trace this frame.
// In R the share of the sky the froxel sees (a cosine-weighted kilometer ray on its sky turns, over its
// history), after the edge-aware sky filter. Read only while args.hazeSkyShadow is set, which the host
// sets when it traced it this frame.
layout(binding = HAZE_LIT_LOCAL_VISIBILITY)
Texture3D<float4> localVisibility;

// Past this forward depth no pixel, aux read or filter tap of the column reaches (aerial_perspective_tile_depth_dilate).
// Read only while args.hazeSkipHidden is set.
layout(binding = HAZE_LIT_HIDDEN_DEPTH)
Texture2D<float> hiddenDepth;

#ifdef HAZE_FOG_LIGHT_TABLE
// The fog light table (haze_v3_fog_light_table): the sky and diffusion part of the fog's light per fog height, read
// instead of the full model while args.hazeFogLightTable is set (rtx.atmosphere.hazeFogLightTable). Only the
// haze_v3_lit_medium_table variant has it; the plain one compiles exactly as before the table.
layout(binding = HAZE_LIT_FOG_LIGHT_TABLE)
Texture2D<float4> fogLightTable;
#endif

// The local volumes' mean over the froxel's depth along the centre ray, up to the surface when it lies inside.
// One sample at the slice's middle flipped the whole slice between inside and outside a volume in one frame
// whenever a volume's edge crossed that middle, and walking carries the slices through the edges: a volume's
// boundary popped forward slice by slice. Each slice now fades in as the edge crosses it. A froxel no volume's
// bounding sphere reaches takes no volume at all, at one test per volume; inside one volume (no edge in the
// slice) the mean is the point's value.
static const uint kHazeVolumeDepthTaps = 4u;

HazeVolumeMix hazeFroxelVolumeMix(vec3 rayVector, float zNear, float zFar, float surface, AtmosphereArgs args) {
  if (args.hazeVolumeCount == 0u) {
    return hazeVolumeMixNone();
  }
  const float zEnd = (surface > zNear && surface < zFar) ? surface : zFar;
  const float len = length(rayVector);
  if (!hazeVolumesNearSegment(args.cameraPosition, rayVector / max(len, 1e-6f), zNear * len, zEnd * len, hazeVolumes,
                              args)) {
    return hazeVolumeMixNone();
  }
  HazeVolumeMix sum = hazeVolumeMixScale(hazeVolumeMixNone(), 0.0f);
  for (uint i = 0u; i < kHazeVolumeDepthTaps; ++i) {
    const float z = lerp(zNear, zEnd, (float(i) + 0.5f) / float(kHazeVolumeDepthTaps));
    sum = hazeVolumeMixAdd(sum, hazeVolumeMixAt(args.cameraPosition + rayVector * z, hazeVolumes, args));
  }
  return hazeVolumeMixScale(sum, 1.0f / float(kHazeVolumeDepthTaps));
}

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
  // A froxel behind the surfaces of every column its readers reach (indoors most of the grid past the first
  // walls) is not lit: the integration carries the last visible slice past it (haze_v3_integrate), so a read past
  // a surface (a reflection's or a transmission's virtual depth) still finds the air in front of that surface.
  if (args.hazeSkipHidden != 0u && zNear > hiddenDepth.Load(int3(froxel.xy, 0))) {
    return;
  }
  const float zFar = apFroxelSliceToDepth(float(froxel.z + 1u) / n, args);
  float z = apFroxelSliceToDepth((float(froxel.z) + 0.5f) / n, args);
  const float surface = apSurfaceForward(sceneLinearViewZ, surfaceArgs, uv);
  if (surface > zNear && surface < z) {
    z = max(apSurfaceSampleLimit(surface, args), zNear);
  }

  const vec3 worldPos = args.cameraPosition + rayVector * z;
  // The full medium: the rolling fog's mean over the whole slice, and the local volumes.
  float excess;
  const float roll = hazeRollFroxelFactor(rayVector, zNear, zFar, hazeFroxelWidthAt(z * length(rayVector), args), args);
  const HazeMedium m = hazeMediumMixed(worldPos, roll, hazeFroxelVolumeMix(rayVector, zNear, zFar, surface, args), args, excess);
  // Under a bank of rolling fog the light crosses a denser column.
  const vec2 rollLight = hazeRollLight(worldPos, m.fogAltitudeKm, hazeFroxelWidthAt(z * length(rayVector), args), z, args);
  s_hazeSunColumnScale = rollLight.x;
  s_hazeLayerColumnScale = rollLight.y;
  const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
  HazeSun sun = hazeSunLightAt(m, args, transmittanceLutInput, lutSampler, cloudT);
  // Scene shadow (Scene Shadows): trees, cliffs and roofs between the froxel and the sun take its beam
  // and the light the fog has diffused from it, as the legacy near field does (apIntegrateSegment).
  // Without it the forward lobe toward a low sun lit the air in deep shade like open air.
  if (args.apSceneShadow != 0u) {
    // A half-float history blended toward 1 at the slowest weight can stop just short of it (about
    // 0.992 at 1/32), so the top percent is stretched to 1: fully lit air stays exactly as unshadowed.
    const float visible = saturate(sunVisibility.Load(int4(froxel, 0)).a * (1.0f / 0.99f));
    sun.beam *= visible;
    sun.diffuse *= visible;
  }
#ifdef HAZE_FOG_LIGHT_TABLE
  // With the sun's phase per pixel (args.hazeSunLobe) the sun's Mie and fog lobes go into the second half
  // without their phase (hazeSunLobeSource), and this half holds the rest.
  const bool sunLobe = args.hazeSunLobe != 0u;
  vec3 source;
  // The fog's sky and diffusion light from the table (rtx.atmosphere.hazeFogLightTable), where it holds this
  // froxel's rolling-fog column scale; otherwise the full model, as in the plain variant below.
  HazeFogLight tabled;
  HazeFogLightTableTexture table;
  table.table = fogLightTable;
  if (hazeFogLightTableOn(table, args)
      && hazeFogLightFromTable(table, m, sun.diffuse,
                               args.hazeSkyShadow != 0u
                                 ? saturate(localVisibility.Load(int4(froxel, 0)).r * (1.0f / 0.99f)) : 1.0f,
                               s_hazeLayerColumnScale, args, tabled)) {
    source = sunLobe ? hazeSourceWithoutSunLobeFrom(m, dirYUp, sun, hazeSunFogTau(m, args), tabled, args)
                     : hazeSourceFrom(m, dirYUp, sun, hazeSunFogTau(m, args), tabled, args);
  } else {
    HazeSkyLight sky = hazeSkyLightAt(m, args, skyViewLutInput, cloudSkyLutInput, lutSampler);
    if (args.hazeSkyShadow != 0u) {
      sky = hazeScaleSky(sky, saturate(localVisibility.Load(int4(froxel, 0)).r * (1.0f / 0.99f)));
    }
    source = sunLobe ? hazeSourceWithoutSunLobe(m, dirYUp, sun, hazeSunFogTau(m, args), sky, args)
                     : hazeSource(m, dirYUp, sun, hazeSunFogTau(m, args), sky, args);
  }
#else
  HazeSkyLight sky = hazeSkyLightAt(m, args, skyViewLutInput, cloudSkyLutInput, lutSampler);
  // Sky shadow (Scene Shadows): roofs, walls and canopies take the sky light, and the light the fog has
  // diffused from it, as the legacy near field does. Without it a room filled with the sky-lit fog of the
  // open air outside. Stretched as the sun's visibility is, so open air stays exactly as unshadowed.
  if (args.hazeSkyShadow != 0u) {
    sky = hazeScaleSky(sky, saturate(localVisibility.Load(int4(froxel, 0)).r * (1.0f / 0.99f)));
  }
  // With the sun's phase per pixel (args.hazeSunLobe) the sun's Mie and fog lobes go into the second half
  // without their phase (hazeSunLobeSource), and this half holds the rest.
  const bool sunLobe = args.hazeSunLobe != 0u;
  vec3 source = sunLobe ? hazeSourceWithoutSunLobe(m, dirYUp, sun, hazeSunFogTau(m, args), sky, args)
                        : hazeSource(m, dirYUp, sun, hazeSunFogTau(m, args), sky, args);
#endif

  // Local lights over the froxel's segment along the centre ray, up to the surface when it lies inside.
  if (args.apLocalLightCount != 0u) {
    const float forwardPerDistance = 1.0f / max(length(rayVector), 1e-6f);
    const float a = zNear / forwardPerDistance;
    const float b = max(min(zFar, surface > zNear ? surface : zFar), zNear + 1e-3f) / forwardPerDistance;
    const uint2 tile = froxel.xy / AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE;
    const uint clusterOffset = aerialPerspectiveLightClusterOffset(tile, froxel.z, args);
    const uint tileOffset = apLightTileOffset(tile, args);
    const uint count = min(lightClusters[clusterOffset], AERIAL_PERSPECTIVE_MAX_LIGHTS_PER_CLUSTER);
    const float footprint = hazeFroxelWidthAt(0.5f * (a + b), args);
    vec3 local = vec3(0.0f);
    for (uint slot = 0u; slot < count; ++slot) {
      const uint index = lightClusters[clusterOffset + 1u + slot];
      const AerialPerspectiveLight light = lights[index];
      float weight = 1.0f;
      if (args.hazeGlowTileCap != 0u) {
        float t0, h;
        hazeClosestApproach(light, args.cameraPosition, dirWorld, t0, h);
        const float w = hazeGlowWeight(light, h, length(light.position - args.cameraPosition), args);
        if (w > 0.0f && hazeGlowListed(lightClusters, tileOffset, index, args)) {
          weight = 1.0f - w;
        }
      }
      if (weight > 0.0f) {
        local += weight * hazeLightSegment(light, args.cameraPosition, dirWorld, a, b, m, args.hazeLightTaps, footprint,
                                           shapingAtlas, shapingSampler, args);
      }
    }
    // Local Light Shadows: walls, floors and furniture between the froxel and its lamps take their light, as
    // in the legacy near field. One visibility for the cluster, weighted by the lights' brightness, so the
    // sum stays exact when the lights' shares match the weights the lighting pass picked them by.
    if (args.apLocalLightShadows != 0u) {
      local *= saturate(localVisibility.Load(int4(froxel, 0)).b);
    }
    // The slice's mean source: what the integration multiplies by the slice's optical depth.
    source += local / max(numosWorldToAirKm(b - a, args), 1e-9f);
  }
  vec3 encoded = hazeEncodeSource(source, m);
  if (!all(isfinite(encoded))) {
    encoded = vec3(0.0f);
  }
  // Alpha: the extinction the closed form (the mean profile) does not hold.
  litMediumOutput[froxel] = vec4(encoded, isfinite(excess) ? excess : 0.0f);
  if (sunLobe) {
    // The lobes' light, encoded as the source, and its Mie part's grey in A, encoded alike.
    const vec4 lobe = hazeSunLobeSource(m, sun, hazeSunFogTau(m, args), args);
    vec4 lobeEncoded = vec4(hazeEncodeSource(lobe.rgb, m), lobe.a / max(hazeGrey(m.extinction), kHazeSigmaFloorPerKm));
    if (!all(isfinite(lobeEncoded))) {
      lobeEncoded = vec4(0.0f);
    }
    litMediumOutput[uint3(froxel.xy, froxel.z + args.apFroxelSlices)] = lobeEncoded;
  }
}
