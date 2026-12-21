// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Haze v3: the fog light table (rtx.atmosphere.hazeFogLightTable; lib/haze_v3_fog_light_table.h, lib/haze_v3.slangh
// "Fog light table").
//
// One thread per column (fog height) and layer (rolling-fog column scale): the sky light through the fog columns
// above and below the height (hazeSkyLightAt), split by the clouds' share of the sky, the ground's sky keep, the
// coefficients of the ground's reflection (hazeAddGroundLight), the diffused sky's response and the diffused sun
// before their clamp (hazeSkyDiffuseResponse, hazeSunDiffuse) and the diffusion gain. Layer 0's first threads also
// write the header: the sky's flux at the fog's top and off the ground, and the mean phases around the horizon.
// Runs once a frame after the sky-view and cloud sky-light LUTs; every reader of the frame reads it.

#include "numos/lib/haze_v3.slangh"
#include "numos/lib/haze_v3_binding_indices.h"

layout(binding = HAZE_FLT_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_FLT_SKY_VIEW_INPUT)
Texture2D<float4> skyViewLutInput;

layout(binding = HAZE_FLT_CLOUD_SKY_INPUT)
Texture2D<float4> cloudSkyLutInput;

layout(binding = HAZE_FLT_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_FLT_OUTPUT, rgba32f)
RWTexture2D<float4> tableOutput;

// hazeDiffuseInScatter before its clamp: (mean, g x first moment).
vec2 hazeFltMoments(vec2 fluxes, float g) {
  return vec2((fluxes.x + fluxes.y) / (2.0f * kPi), g * 3.0f * (fluxes.y - fluxes.x) / (4.0f * kPi));
}

// hazeSkyHemisphere's E2, lobe and rings for a column tau, split by the clouds' share.
HazeSkyRingsSplit hazeFltHemisphere(float tau, float sign, AtmosphereArgs args, out float lobe) {
  tau = min(tau, 80.0f);
  const float e2 = hazeE2(tau);
  lobe = e2 > 1e-30f ? hazeE3(tau) / e2 : 1.0f;
  const float second = e2 > 1e-30f ? hazeE4(tau) / e2 : 1.0f;
  const float spread = sqrt(max(second - lobe * lobe, 0.0f));
  HazeSkyRingsSplit r = hazeSkyRingsSplit(lobe, spread, sign, skyViewLutInput, cloudSkyLutInput, lutSampler, args);
  r.clear *= 2.0f * kPi * e2;
  r.cloud *= 2.0f * kPi * e2;
  return r;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint2 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  const uint layers = max(uint(args.hazeFogLightTable), 1u);
  if (id.x >= HAZE_FLT_WIDTH || id.y >= layers) {
    return;
  }
  // hazeSkyLightAt's early out: no sky light in a test medium, a sealed space, or under Reference Lights = sun.
  const bool skyLit = args.hazeTestMedium == kHazeTestOff && args.hazeSealed == 0u && args.hazeRefLights != kHazeLightsSun;
  const bool diffuses = hazeFogDiffuses(args);

  if (id.y == 0u && id.x < HAZE_FLT_HEADER_TEXELS) {
    vec4 h = vec4(0.0f, 0.0f, 0.0f, 1.0f);
    if (id.x < 3u) {
      // hazeSkyLightAt's fluxTop (texels 0, 1) and fluxGround (texel 2, without the keeps).
      if (skyLit && diffuses) {
        static const float kFluxSpread = 0.2357023f;  // sqrt(1/2 - 4/9)
        const HazeSkyRingsSplit r = hazeSkyRingsSplit(2.0f / 3.0f, kFluxSpread, id.x == 2u ? -1.0f : 1.0f, skyViewLutInput,
                                                      cloudSkyLutInput, lutSampler, args);
        h.rgb = kPi * (id.x == 1u ? r.cloud : r.clear);
      }
    } else {
      // hazeGroundLevelFog's 16 azimuths: the mean of the fog's phase at each scattering order's anisotropy scale.
      const float sunFlat = length(normalize(args.sunDirection).xz);
      float g = 1.0f;
      [unroll]
      for (uint n = 0u; n < 4u; ++n) {
        float mean = 0.0f;
        for (uint i = 0u; i < 16u; ++i) {
          mean += hazeFogPhase(sunFlat * cos(2.0f * kPi * (float(i) + 0.5f) / 16.0f), g, args);
        }
        h[n] = mean / 16.0f;
        g *= args.hazeOctaveAnisotropy;
      }
    }
    tableOutput[int2(id.x, 0)] = h;
  }

  const float scale = hazeFogLightTableLayerScale(id.y, layers);
  s_hazeLayerColumnScale = scale;
  const float alt = hazeFogLightTableHeight(id.x, args);

  // The sky light as hazeSkyLightAt takes it.
  const bool fog = args.fogExtinctionPerKm > 0.0f && args.hazeInterior == 0u;
  const float tauUp = fog ? scale * hazeFogColumn(alt, 1.0f, kHazeInfiniteKm, args) : 0.0f;
  const float tauDown = fog && alt > 0.0f ? scale * hazeFogColumn(alt, -1.0f, alt, args) : 0.0f;
  const float keep = fog ? hazeGroundSkyKeep(args) : 1.0f;
  vec4 r0 = vec4(0.0f, 0.0f, 0.0f, 1.0f);
  vec4 r1 = vec4(0.0f, 0.0f, 0.0f, 1.0f);
  vec4 r2 = vec4(0.0f);
  vec4 r3 = vec4(0.0f);
  vec4 r4 = vec4(0.0f);
  vec4 r5 = vec4(0.0f, keep, 0.0f, 0.0f);
  if (skyLit) {
    float lobeUp;
    float lobeDown;
    const HazeSkyRingsSplit up = hazeFltHemisphere(tauUp, 1.0f, args, lobeUp);
    const HazeSkyRingsSplit down = hazeFltHemisphere(tauDown, -1.0f, args, lobeDown);
    r0 = vec4(up.clear, lobeUp);
    r1 = vec4(up.cloud, lobeDown);
    r2.rgb = keep * down.clear;
  } else if (hazeGroundAlbedo(args) > 0.0f) {
    // No sky light, but the ground's reflection of the sun still comes from below over hazeAddGroundLight's lobe.
    const float t = min(tauDown, 80.0f);
    const float e2 = hazeE2(t);
    r1.a = e2 > 1e-30f ? hazeE3(t) / e2 : 1.0f;
  }

  // The ground's reflection (hazeAddGroundLight), the diffused sky and sun, the diffusion gain.
  const HazeFogLayer l = hazeFogLayerAt(alt, args);
  r2.a = 2.0f * hazeE2(min(l.tauDown, 80.0f));
  if (diffuses) {
    const float t = l.scale * l.tauUp;
    const float tStar = l.scale * (l.tauUp + l.tauDown);
    const vec2 fromTop = hazeTwoStream(t, tStar, l.omegaScaled, l.gScaled, 1.0f, 0.0f, 1.0f, 0.0f)
                       - hazeTwoStream(l.tauUp, l.tauUp + l.tauDown, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
    const vec2 fromGround = hazeTwoStream(t, tStar, l.omegaScaled, l.gScaled, 1.0f, 0.0f, 0.0f, 1.0f)
                          - hazeTwoStream(l.tauUp, l.tauUp + l.tauDown, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
    r3 = vec4(hazeFltMoments(fromTop, l.g), hazeFltMoments(fromGround, l.g));
    const float mu0 = normalize(args.sunDirection).y;
    if (mu0 > 0.0f) {
      const vec2 fluxes = hazeTwoStream(l.scale * l.tauUp, l.scale * (l.tauUp + l.tauDown), l.omegaScaled, l.gScaled,
                                        max(mu0, 0.05f), 1.0f, 0.0f, 0.0f);
      r4.xy = hazeFltMoments(fluxes, l.g);
    }
    r4.z = hazeFogDiffusionGain(alt, args);
  }
  const vec2 bounce = hazeGroundBounce(l, args);
  r4.w = bounce.x;
  r5.x = bounce.y;

  // Rows 0-2's sky light over exp(-tau) of its column (hazeFogLightFromTable puts the point's own back): smooth in the
  // column where the light itself falls steeply.
  const float keepUp = exp(min(tauUp, 80.0f));
  const float keepDown = exp(min(tauDown, 80.0f));
  r0.rgb *= keepUp;
  r1.rgb *= keepUp;
  r2 *= keepDown;
  // The diffused light from the top over exp(-rate x column above) (hazeFogLightTableDiffuseRate).
  const float keepDiffuse = exp(min(hazeFogLightTableDiffuseRate(args) * tauUp, 80.0f));
  r3.xy *= keepDiffuse;
  r4.xy *= keepDiffuse;
  // The ground's bounce as its log (read back with exp): below the ground level it falls as the diffuse light through
  // the whole column above, at a rate of its own.
  r4.w = log(max(r4.w, 1e-30f));
  r5.x = log(max(r5.x, 1e-30f));

  const uint row = 1u + id.y * HAZE_FLT_ROWS;
  tableOutput[int2(id.x, row + 0u)] = r0;
  tableOutput[int2(id.x, row + 1u)] = r1;
  tableOutput[int2(id.x, row + 2u)] = r2;
  tableOutput[int2(id.x, row + 3u)] = r3;
  tableOutput[int2(id.x, row + 4u)] = r4;
  tableOutput[int2(id.x, row + 5u)] = r5;
}
