// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant aerial_perspective_far.comp
//!variant aerial_perspective_far_interval.comp
//!>       AP_FAR_INTERVAL
//!end-variants

// Aerial perspective far field (docs/aerial-perspective-v2.md, section 4.3).
//
// Hillaire 2020's aerial perspective volume, re-indexed around the camera instead of fitted to its
// frustum: X/Y are the sky-view LUT's azimuth and latitude, Z is distance out to 400 km. Every
// direction is covered, so the clouds, reflections and anything else off-screen can read it, and
// the composite reads it for every surface past the froxel range. Atmosphere only: planet shadow,
// sun transmittance, Psi_ms and the cloud-shadow hook. The scene, the fog and local lights belong
// to the near field.
//
// Haze v3 also keeps, in the two alpha channels, the cloud shadow's mean over the fog from each slice's
// near edge on, as the fog's diffused light and its beam weigh it (haze_v3.slangh,
// hazeFarCloudFrom). Legacy writes what it always wrote there.
//
// One group per direction, its slices integrated front to back by a parallel scan
// (aerial_perspective_scan.slangh) so slice k+1 is exactly slice k plus the segment between them; the
// composite subtracts two slices of one column to get a segment, and that difference is only
// meaningful if they come from one integration.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/aerial_perspective_binding_indices.h"
// 48 slices: one per lane.
#define AP_SCAN_LANES 64u
#define AP_SCAN_MAX_CHUNK 1u  // the cloud means below count on one slice per lane
#include "numos/lib/aerial_perspective_scan.slangh"

layout(binding = AP_FAR_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = AP_FAR_TRANSMITTANCE_INPUT)
Texture2D<float4> transmittanceLutInput;

layout(binding = AP_FAR_MULTISCATTERING_INPUT)
Texture2D<float4> multiscatteringLutInput;

layout(binding = AP_FAR_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = AP_FAR_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = AP_FAR_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = AP_FAR_SCATTER_OUTPUT, rgba16f)
RWTexture3D<float4> farScatterOutput;

layout(binding = AP_FAR_TRANSMITTANCE_OUTPUT, rgba16f)
RWTexture3D<float4> farTransmittanceOutput;

#ifdef AP_FAR_INTERVAL
// rtx.atmosphere.aerialPerspectiveFarLutInterval above 1: the host dispatches every rowStride-th row of directions,
// from rowOffset; the other rows keep what earlier frames wrote.
struct ApFarIntervalParams {
  uint rowStride;
  uint rowOffset;
  uint pad0;
  uint pad1;
};

layout(binding = AP_FAR_INTERVAL_PARAMS)
ConstantBuffer<ApFarIntervalParams> farInterval;
#endif

// Sub-steps per slice. Slices are ~15 % deeper than their predecessor, so two midpoint steps keep
// every step within ~8 % of its own distance - finer than the scale heights it resolves past 10 km.
static const uint kStepsPerSlice = 2u;
static const uint kStepsPerSliceV3 = 6u;

// Haze v3, per lane (one slice each): the slice's mean cloud shadow (x: the beam's, y: the diffused light's), and the
// fog's optical depth from the camera at its near and far edge.
groupshared vec4 gs_apFarCloud[AP_SCAN_LANES];

[shader("compute")]
[numthreads(AP_SCAN_LANES, 1, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThread : SV_GroupThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
#ifdef AP_FAR_INTERVAL
  const uint2 threadId = uint2(groupId.x, groupId.y * farInterval.rowStride + farInterval.rowOffset);
#else
  const uint2 threadId = groupId.xy;  // the direction; uniform over the group
#endif
  const uint lane = groupThread.x;
  if (any(threadId >= uint2(args.apFarSizeX, args.apFarSizeY))) {
    return;
  }

  const vec2 uv = (vec2(threadId) + 0.5f) / vec2(args.apFarSizeX, args.apFarSizeY);
  const vec3 dirYUp = apFarUvToDirection(uv, args);
  const vec3 dirWorld = normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));

  // Past the top of the atmosphere there is nothing left to integrate; below the datum the march
  // keeps going through ground-level air, standing in for terrain the atmosphere knows nothing about.
  float exitKm = 1e9f;
  {
    float t0, t1;
    if (intersectSphere(vec3(0.0f), dirYUp, getAirPlanetCenter(args), args.atmosphereRadius, t0, t1)) {
      exitKm = max(t1, 0.0f);
    }
  }

  // This lane's chunk of slices, from an empty segment; localI/T[c] is the chunk up to slice c.
  const uint slices = min(max(args.apFarSlices, 1u), AP_SCAN_LANES * AP_SCAN_MAX_CHUNK);
  const uint chunk = apScanChunk(slices);
  vec3 localI[AP_SCAN_MAX_CHUNK];
  vec3 localT[AP_SCAN_MAX_CHUNK];
  vec3 inScatter = vec3(0.0f);
  vec3 transmittance = vec3(1.0f);
  // Haze v3: this slice's cloud shadow summed over the fog's weight (hazeFarCloudShare against the slice's near edge;
  // x: the beam's, y: the diffused light's), and the fog's optical depth at its edges. The last slice stands for all the
  // fog past it.
  const bool cloudMeans = args.apHazeMode != 0u;
  const float beamRate = hazeFarBeamRate(dirYUp, args);
  vec2 cloudSum = vec2(0.0f);
  vec2 cloudShare = vec2(0.0f);
  float cloudPlain = 0.0f;  // unweighted: the mean where the slice holds no fog
  vec2 cloudTau = vec2(0.0f);
  // The fog's shadow is read over the direction's whole texel, each step along the ray at the next of four
  // points of it: a shaft of shadow is often narrower than a texel, and one ray per texel would turn the
  // shafts into blotches.
  static const vec2 kCloudTexelOffsets[4] = { vec2(-0.125f, -0.375f), vec2(0.375f, -0.125f),
                                              vec2(-0.375f, 0.125f), vec2(0.125f, 0.375f) };
  vec3 cloudDirWorld[4];
  [unroll]
  for (uint k = 0u; k < 4u; ++k) {
    const vec2 texelUv = (vec2(threadId) + 0.5f + kCloudTexelOffsets[k]) / vec2(args.apFarSizeX, args.apFarSizeY);
    cloudDirWorld[k] = normalize(atmosphereYUpToWorld(apFarUvToDirection(texelUv, args), args.isZUp != 0u,
                                                      args.flipUpAxis != 0u));
  }
  [unroll]
  for (uint c = 0u; c < AP_SCAN_MAX_CHUNK; ++c) {
    const uint slice = lane * chunk + c;
    if (c < chunk && slice < slices) {
      const float startKm = slice == 0u ? 0.0f : apFarSliceToKm(float(slice) / float(slices), args);
      const float endKm = apFarSliceToKm(float(slice + 1u) / float(slices), args);
      // Haze v3 reads the column out to infinity against the sky (the full-identity check), so
      // its long far slices take more steps.
      const uint steps = args.apHazeMode != 0u ? kStepsPerSliceV3 : kStepsPerSlice;
      const float stepKm = (min(endKm, exitKm) - startKm) / float(steps);
      if (cloudMeans) {
        cloudTau = vec2(hazeFogColumn(args.apCameraAltitudeKm, dirYUp.y, startKm, args),
                        hazeFogColumn(args.apCameraAltitudeKm, dirYUp.y,
                                      slice + 1u < slices ? endKm : kHazeInfiniteKm, args));
        cloudPlain = stepKm > 0.0f ? 0.0f : 1.0f;
      }
      if (stepKm > 0.0f) {
        for (uint i = 0u; i < steps; ++i) {
          const float midKm = startKm + (float(i) + 0.5f) * stepKm;
          const vec3 worldPos = args.cameraPosition + dirWorld * numosAirKmToWorld(midKm, args);
          const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
          apIntegrateSegment(worldPos, dirYUp, numosAirKmToWorld(stepKm, args), /*includeNearMedia=*/false,
                             1.0f, 1.0f, cloudT, vec3(0.0f), args,
                             transmittanceLutInput, multiscatteringLutInput, lutSampler,
                             inScatter, transmittance);
          if (cloudMeans) {
            const vec2 next = hazeFarCloudShare(beamRate, hazeFogColumn(args.apCameraAltitudeKm, dirYUp.y,
                                                                        startKm + float(i + 1u) * stepKm, args) - cloudTau.x);
            const float texelCloudT = apCloudSunTransmittance(
              args.cameraPosition + cloudDirWorld[(slice * steps + i) & 3u] * numosAirKmToWorld(midKm, args), args,
              cloudShadowMap, cloudSampler);
            cloudSum += texelCloudT * max(next - cloudShare, vec2(0.0f));
            cloudShare = next;
            cloudPlain += texelCloudT / float(steps);
          }
        }
      }
    }
    localI[c] = inScatter;
    localT[c] = transmittance;
  }

  vec3 prefixI, prefixT;
  apScanExclusive(lane, inScatter, transmittance, prefixI, prefixT);
  vec2 cloudMean = vec2(1.0f);
  if (cloudMeans) {  // uniform over the group
    gs_apFarCloud[lane] = vec4(cloudShare.x > 1e-30f ? saturate(cloudSum.x / cloudShare.x) : cloudPlain,
                               cloudShare.y > 1e-30f ? saturate(cloudSum.y / cloudShare.y) : cloudPlain, cloudTau);
    GroupMemoryBarrierWithGroupSync();
    // The mean from this slice on, each slice weighed against the fog at this slice's near edge. Summed directly, not
    // as a difference of sums from the camera, which would lose the fog behind dense fog to rounding.
    vec2 sum = vec2(0.0f);
    vec2 share = vec2(0.0f);
    for (uint k = lane; k < slices; ++k) {
      const vec4 cloud = gs_apFarCloud[k];
      const vec2 next = hazeFarCloudShare(beamRate, cloud.w - cloudTau.x);
      sum += cloud.xy * max(next - share, vec2(0.0f));
      share = max(next, share);
    }
    cloudMean = vec2(share.x > 1e-30f ? saturate(sum.x / share.x) : cloudPlain,
                     share.y > 1e-30f ? saturate(sum.y / share.y) : cloudPlain);
  }
  [unroll]
  for (uint c = 0u; c < AP_SCAN_MAX_CHUNK; ++c) {
    const uint slice = lane * chunk + c;
    if (c < chunk && slice < slices) {
      const vec3 t = prefixT * localT[c];
      vec2 extra = vec2(1.0f, dot(t, vec3(1.0f / 3.0f)));  // (transmittance alpha, scatter alpha)
      if (cloudMeans) {
        extra = cloudMean;
      }
      farScatterOutput[uint3(threadId, slice)] = vec4(prefixI + prefixT * localI[c], extra.y);
      farTransmittanceOutput[uint3(threadId, slice)] = vec4(t, extra.x);
    }
  }
}
