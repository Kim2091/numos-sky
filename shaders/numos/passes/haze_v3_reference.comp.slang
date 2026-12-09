// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant haze_v3_reference.comp
//!variant haze_v3_reference_traced.comp
//!>       HAZE_TRACE_SCENE
//!end-variants

// Haze v3, reference mode (rtx.atmosphere.hazeMode 2): per pixel, a jittered march along the view
// ray to the visible surface or the froxel range, accumulated over frames while the camera stands
// still. At every step:
//   * the sun, through a shadow ray (hazeReferenceShadows) and the medium's closed-form column;
//   * the sky, through one uniformly sampled direction with its own shadow ray and fog column;
//   * every local light whose reach covers the point, each through its own shadow ray, with the host's
//     shaping at the finest mip;
//   * the light scattered more than once in the fog: a random walk (delta tracking against the fog's
//     majorant) with the same two estimates at every scattering event, up to hazeReferenceMaxBounces
//     events, with Russian roulette from the fifth.
// The camera's transmittance to each step is the mean profile's closed form times the excess optical
// depth (volumes, rolling fog) of the steps before it. Light the walk carries back from a surface is not counted.
// Without HAZE_TRACE_SCENE (no host TLAS) nothing is occluded.
//
// The probe grid (HAZE_REF_PROBES_*) records, per probe pixel, the reference, the v3 froxel lookup
// for the same span and, for the test slab, the closed-form single scattering, for the renderer to
// read back and log.

#include "numos/lib/haze_v3_lights.slangh"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/util/instance_definitions.h"   // OBJECT_MASK_OPAQUE

layout(binding = HAZE_REF_ATMOSPHERE_ARGS)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = HAZE_REF_CAMERA)
ConstantBuffer<Camera> atmosphereCamera;

layout(binding = HAZE_REF_LINEAR_VIEW_Z)
Texture2D<float> sceneLinearViewZ;

layout(binding = HAZE_REF_SURFACE_ARGS)
ConstantBuffer<ApSurfaceArgs> surfaceArgs;

layout(binding = HAZE_REF_TRANSMITTANCE_INPUT)
Texture2D<float4> transmittanceLutInput;

layout(binding = HAZE_REF_MULTISCATTERING_INPUT)
Texture2D<float4> multiscatteringLutInput;

layout(binding = HAZE_REF_SKY_VIEW_INPUT)
Texture2D<float4> skyViewLutInput;

layout(binding = HAZE_REF_CLOUD_SKY_INPUT)
Texture2D<float4> cloudSkyLutInput;

layout(binding = HAZE_REF_LUT_SAMPLER)
SamplerState lutSampler;

layout(binding = HAZE_REF_CLOUD_SHADOW_MAP)
Texture3D<float2> cloudShadowMap;

layout(binding = HAZE_REF_CLOUD_SAMPLER)
SamplerState cloudSampler;

layout(binding = HAZE_REF_INTEGRATED)
Texture3D<float4> integrated;

layout(binding = HAZE_REF_ACCUMULATION, rgba32f)
RWTexture2D<float4> accumulation;

layout(binding = HAZE_REF_PROBES)
RWStructuredBuffer<float> probes;

layout(binding = HAZE_REF_LIGHTS)
StructuredBuffer<AerialPerspectiveLight> lights;

layout(binding = HAZE_REF_SHAPING_ATLAS)
Texture2DArray<float4> shapingAtlas;

layout(binding = HAZE_REF_SHAPING_SAMPLER)
SamplerState shapingSampler;

layout(binding = HAZE_REF_VOLUMES)
StructuredBuffer<HazeFogVolume> hazeVolumes;

#if defined(HAZE_TRACE_SCENE)
layout(binding = HAZE_REF_ACCELERATION_STRUCTURE)
RaytracingAccelerationStructure sceneTlas;
#endif

// The walk's longest free flight, in haze km. A short cap ends the walks that carry the sun down from the
// thin top of the fog, where a free flight is many km long: at 4 km the light read 0.5 x a Monte Carlo
// without a cap under a fog 2 km deep, and 0.83 x in the Haze preset under a low sun. At 64 km the same
// Monte Carlo is within 0.3 % of no cap, and the walk's flat fog stays close to the atmosphere's sphere.
static const float kHazeRefMaxFlightKm = 64.0f;
static const uint kHazeRefRouletteFrom = 4u;

// Distance to the first opaque hit within tMax (world units), or -1. No face culling: a one-sided
// shell blocks from both sides.
float hazeRefFirstHit(vec3 origin, vec3 direction, float tMax) {
#if defined(HAZE_TRACE_SCENE)
  if (atmosphereArgs.hazeRefShadows == 0u) {
    return -1.0f;
  }
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0f;
  ray.TMax = tMax;
  static const uint kRayFlags = RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
    | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
  RayQuery<kRayFlags> query;
  query.TraceRayInline(sceneTlas, kRayFlags, OBJECT_MASK_OPAQUE, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : -1.0f;
#else
  return -1.0f;
#endif
}

bool hazeRefVisible(vec3 origin, vec3 direction) {
  return hazeRefFirstHit(origin, direction, 1e30f) < 0.0f;
}

vec3 toWorld(vec3 dirYUp, AtmosphereArgs args) {
  return normalize(atmosphereYUpToWorld(dirYUp, args.isZUp != 0u, args.flipUpAxis != 0u));
}

// Light toward `viewDirYUp` (the direction the light leaves in, reversed) at a medium point, per unit
// of the components' scattering: sun and one sky sample, each shadowed. `fogOnly` restricts the
// scattering to the fog (scattering events of the walk).
vec3 hazeRefDirect(HazeMedium m, vec3 worldPos, vec3 viewDirYUp, bool fogOnly, AtmosphereArgs args, inout uint rng) {
  HazeMedium s = m;
  if (fogOnly) {
    s.rayleighScattering = vec3(0.0f);
    s.mieScattering = vec3(0.0f);
  }
  const vec3 sunDir = normalize(args.sunDirection);
  const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
  vec3 result = vec3(0.0f);
  if (sunDir.y > -0.2f && hazeRefVisible(worldPos, toWorld(sunDir, args))) {
    result += hazeSunAt(m, args, transmittanceLutInput, lutSampler, cloudT)
            * hazePhaseScattering(s, viewDirYUp, sunDir, args);
  }
  if (args.hazeTestMedium == kHazeTestOff && args.hazeInterior == 0u && args.hazeRefLights != kHazeLightsSun) {
    const vec3 skyDir = hazeUniformSphere(rng);
    if (hazeRefVisible(worldPos, toWorld(skyDir, args))) {
      const vec3 sky = hazeSkyRadiance(skyDir, m.altitudeKm, args, skyViewLutInput, cloudSkyLutInput, lutSampler)
                     * hazeFogSkyTransmittance(m.fogAltitudeKm, skyDir, args);
      result += sky * hazePhaseScattering(s, viewDirYUp, skyDir, args) * (4.0f * kPi);
    }
  }
  const vec3 viewDirWorld = toWorld(viewDirYUp, args);
  for (uint i = 0u; i < args.apLocalLightCount; ++i) {
    const AerialPerspectiveLight light = lights[i];
    vec3 toLightDir;
    const vec3 incident = hazeLightIncident(light, worldPos, 0.0f, shapingAtlas, shapingSampler, args, toLightDir);
    if (all(incident == vec3(0.0f))) {
      continue;
    }
    const float distance = length(light.position - worldPos);
    if (hazeRefFirstHit(worldPos, toLightDir, max(distance - light.equivalentRadius, 0.0f)) >= 0.0f) {
      continue;
    }
    // Through the mean fog between the light and the point; the walk adds the higher orders.
    result += incident * hazePhaseScatteringCos(s, dot(viewDirWorld, toLightDir), args) * args.apLocalLightIntensity
            * exp(-hazeLightFogTau(m, toLightDir, distance, args));
  }
  // Isotropic ambient light at a scattering event of the walk (the view ray takes m.ambientSource).
  if (fogOnly) {
    result += s.fogScattering * hazeAmbient(args);
  }
  return result;
}

// Fog extinction bound over a flight of lengthKm from fog height y0 climbing mu per km.
float hazeRefMajorant(float y0, float mu, float lengthKm, AtmosphereArgs args) {
  if (args.hazeTestMedium != kHazeTestOff) {
    return args.hazeTestMedium == kHazeTestEmission ? 0.0f : hazeTestSlabExtinction(args);
  }
  return apFogExtinctionAt(min(y0, y0 + mu * lengthKm), args);
}

// The radiance the ground at `worldPos` (fog height 0) reflects per unit of its albedo: the sun through the
// fog, and one sky sample over the cosine lobe.
vec3 hazeRefGroundDirect(vec3 worldPos, AtmosphereArgs args, inout uint rng) {
  const HazeMedium m = hazeMedium(worldPos, args);
  const vec3 sunDir = normalize(args.sunDirection);
  vec3 result = vec3(0.0f);
  if (sunDir.y > 0.0f && hazeRefVisible(worldPos, toWorld(sunDir, args))) {
    const float cloudT = apCloudSunTransmittance(worldPos, args, cloudShadowMap, cloudSampler);
    result += hazeSunAt(m, args, transmittanceLutInput, lutSampler, cloudT) * (sunDir.y / kPi);
  }
  if (args.hazeRefLights != kHazeLightsSun) {
    const float u = hazeRandom(rng);
    const float phi = 2.0f * kPi * hazeRandom(rng);
    const vec3 skyDir = vec3(sqrt(u) * cos(phi), sqrt(max(1.0f - u, 1e-6f)), sqrt(u) * sin(phi));
    if (hazeRefVisible(worldPos, toWorld(skyDir, args))) {
      result += hazeSkyRadiance(skyDir, m.altitudeKm, args, skyViewLutInput, cloudSkyLutInput, lutSampler)
              * hazeFogSkyTransmittance(m.fogAltitudeKm, skyDir, args);
    }
  }
  return result;
}

// Radiance the fog scatters into `dirYUp` at worldPos from light scattered two or more times, per
// unit of fog scattering at worldPos: a random walk through the fog along sampled directions, and off the
// ground under it.
vec3 hazeRefWalk(vec3 worldPos, vec3 viewDirYUp, AtmosphereArgs args, inout uint rng) {
  vec3 result = vec3(0.0f);
  vec3 throughput = vec3(1.0f);
  vec3 position = worldPos;
  vec3 axis = viewDirYUp;
  bool fromGround = false;
  const float groundAlbedo = hazeGroundAlbedo(args);
  const float worldPerKm = numosAirKmToWorld(1.0f, args);
  for (uint bounce = 1u; bounce < args.hazeRefMaxBounces; ++bounce) {
    vec3 dir;
    if (fromGround) {
      // Off the ground: Lambertian, the cosine lobe about the vertical.
      const float u = hazeRandom(rng);
      const float phi = 2.0f * kPi * hazeRandom(rng);
      dir = vec3(sqrt(u) * cos(phi), sqrt(max(1.0f - u, 1e-6f)), sqrt(u) * sin(phi));
    } else {
      // HG importance sampling; the droplet fit's own phase over the HG lobe's density as the weight.
      const float gSample = args.hazeDropletWeight >= 0.0f ? args.hazeDropletGHg : args.fogAnisotropy;
      dir = hazeSampleHg(axis, gSample, rng);
      const float cosScatter = dot(dir, axis);
      throughput *= hazeFogPhase(cosScatter, 1.0f, args) / max(hgPhase(cosScatter, gSample), 1e-12f);
    }
    const vec3 dirWorld = toWorld(dir, args);
    const HazeMedium start = hazeMedium(position, args);
    const float hitWorld = hazeRefFirstHit(position, dirWorld, kHazeRefMaxFlightKm * worldPerKm);
    float flightKm = hitWorld >= 0.0f ? hitWorld / worldPerKm : kHazeRefMaxFlightKm;
    float t = 0.0f;
    bool collided = false;
    bool toGround = false;
    HazeMedium m;
    if (args.hazeTestMedium != kHazeTestOff) {
      // Delta tracking against the test medium's constant majorant: a tentative collision is real with
      // probability sigma / majorant.
      const float majorant = hazeRefMajorant(start.fogAltitudeKm, dir.y, flightKm, args);
      if (!(majorant > 0.0f)) {
        break;
      }
      for (uint step = 0u; step < 256u; ++step) {
        t -= log(max(1.0f - hazeRandom(rng), 1e-7f)) / majorant;
        if (t >= flightKm) {
          break;
        }
        m = hazeMedium(position + dirWorld * (t * worldPerKm), args);
        if (hazeRandom(rng) * majorant < hazeGrey(m.extinction)) {
          collided = true;
          break;
        }
      }
    } else {
      // The ground (fog height 0) ends the flight and reflects with Ground Albedo, as v3's layer has it
      // (hazeGroundBounce). The exponential fog's column inverts in closed form, so the free flight is
      // sampled exactly.
      if (dir.y < 0.0f) {
        const float groundKm = max(start.fogAltitudeKm, 0.0f) / -dir.y;
        toGround = groundKm <= flightKm && groundAlbedo > 0.0f;
        flightKm = min(flightKm, groundKm);
      }
      const float tau = -log(max(1.0f - hazeRandom(rng), 1e-7f));
      t = hazeFogInvertColumn(tau, start.fogAltitudeKm, dir.y, flightKm, args);
      collided = t < flightKm * (1.0f - 1e-5f);
      if (collided) {
        m = hazeMedium(position + dirWorld * (t * worldPerKm), args);
      }
    }
    if (!collided && !toGround) {
      break;
    }
    if (collided) {
      position += dirWorld * (t * worldPerKm);
      // The real collision scatters with the fog's albedo. The direct estimate carries the fog's
      // scattering coefficient, which the collision's probability already accounts for.
      throughput *= apFogAlbedo(args);
      result += throughput * hazeRefDirect(m, position, dir, true, args, rng) / max(m.fogScattering, vec3(1e-9f));
    } else {
      position += dirWorld * (flightKm * worldPerKm);
      throughput *= groundAlbedo;
      result += throughput * hazeRefGroundDirect(position, args, rng);
    }
    fromGround = !collided;
    if (bounce >= kHazeRefRouletteFrom) {
      const float survive = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05f, 1.0f);
      if (hazeRandom(rng) >= survive) {
        break;
      }
      throughput /= survive;
    }
    axis = dir;
  }
  return result;
}

// Closed-form single scattering of the test slab along the camera ray to lengthKm (2.10's check):
// both the camera and the sun see the slab through straight chords, so the integrand is one
// exponential in the distance s.
vec3 hazeRefSlabClosedForm(vec3 dirYUp, float lengthKm, AtmosphereArgs args) {
  const vec3 sunDir = normalize(args.sunDirection);
  const float h = args.apCameraAltitudeKm;
  const float top = hazeTestSlabTopKm(args);
  if (args.hazeTestMedium == kHazeTestEmission || !(sunDir.y > 1e-3f) || h < args.fogBaseAltitudeKm || h > top) {
    return vec3(0.0f);
  }
  const float sigma = hazeTestSlabExtinction(args);
  const float inside = min(lengthKm, hazeSlabChord(h, dirYUp.y, lengthKm, args.fogBaseAltitudeKm, top));
  const float k = sigma * (1.0f - dirYUp.y / sunDir.y);
  const float integral = abs(k * inside) < 1e-4f ? inside : (1.0f - exp(-k * inside)) / k;
  HazeMedium m = hazeMediumAtRel(vec3(0.0f), args);
  const vec3 sun = hazeSunAt(m, args, transmittanceLutInput, lutSampler, 1.0f)
                 / max(hazeFogTransmittanceOut(h, sunDir, args), 1e-30f);
  return sigma * apFogAlbedo(args) * hgPhase(dot(dirYUp, sunDir), args.fogAnisotropy) * sun
       * exp(-sigma * (top - h) / sunDir.y) * integral;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID) {
  const AtmosphereArgs args = atmosphereArgs;
  uint width, height;
  sceneLinearViewZ.GetDimensions(width, height);
  if (any(pixel >= uint2(width, height))) {
    return;
  }
  const Camera camera = atmosphereCamera;
  const vec2 screenUv = (vec2(pixel) + 0.5f) / vec2(width, height);
  const CameraDirections ray = cameraScreenUVToDirection(camera, screenUv, false);
  const float forwardPerDistance = max(abs(ray.viewDirection.z), 1e-6f);
  const vec3 dirWorld = normalize(ray.worldDirection);
  const vec3 dirYUp = normalize(worldToAtmosphereYUp(dirWorld, args.isZUp != 0u, args.flipUpAxis != 0u));

  const float surface = apSurfaceForward(sceneLinearViewZ, surfaceArgs, screenUv);
  const bool sky = surface >= kApNoSurface;
  // A ray that reaches the sky below the horizon ends at the fog's ground level, as the composite reads the
  // near field (numosHazeSkyNearDistance).
  const float skyEndForward = sky
    ? numosAirKmToWorld(hazeGroundLevelKm(args.apCameraAltitudeKm, dirYUp.y, args), args) * forwardPerDistance : surface;
  const float endForward = min(min(surface, skyEndForward), args.apFroxelRange);
  const float endWorld = endForward / forwardPerDistance;
  const float kmPerWorld = numosWorldToAirKm(1.0f, args);
  const float endKm = endWorld * kmPerWorld;

  uint rng = (pixel.x * 1973u + pixel.y * 9277u + args.hazeRefFrame * 26699u) | 1u;
  hazePcg(rng);

  // The froxel warp (linear, then exponential) over [0, endForward], one jittered sample per stratum.
  const uint steps = clamp(args.hazeRefSteps, 1u, 256u);
  const float wEnd = apFroxelDepthToSlice(endForward, args);
  vec3 inScatter = vec3(0.0f);
  float excessTau = 0.0f;  // the full medium's optical depth over the mean profile's, to the last step
  for (uint i = 0u; i < steps; ++i) {
    const float w = wEnd * (float(i) + hazeRandom(rng)) / float(steps);
    const float z = apFroxelSliceToDepth(w, args);
    const float dzdw = (z + args.apFroxelLinearDepth) * args.apFroxelLogScale;
    const float stepKm = dzdw * (wEnd / float(steps)) / forwardPerDistance * kmPerWorld;
    const float distanceWorld = z / forwardPerDistance;
    const vec3 position = args.cameraPosition + dirWorld * distanceWorld;
    // The full medium at the froxels' band limit, so the reference grades the same fog.
    float excess;
    const HazeMedium m = hazeMediumFull(position, hazeFroxelWidthAt(distanceWorld, args), z, hazeVolumes, args, excess);
    const float stepExcess = excess * stepKm;
    const vec3 viewT = exp(-(hazeTauMean(dirYUp, distanceWorld * kmPerWorld, args) + excessTau + 0.5f * stepExcess));
    excessTau += stepExcess;
    vec3 source = hazeRefDirect(m, position, dirYUp, false, args, rng) + m.ambientSource + m.emission;
    if (args.hazeRefMaxBounces > 1u && any(m.fogScattering > vec3(0.0f))) {
      source += m.fogScattering * hazeRefWalk(position, dirYUp, args, rng);
    }
    const vec3 add = viewT * source * stepKm;
    if (all(isfinite(add))) {
      inScatter += add;
    }
  }

  vec4 accumulated = args.hazeRefFrame == 0u ? vec4(0.0f) : accumulation[pixel];
  accumulated += vec4(inScatter, 1.0f);
  accumulation[pixel] = accumulated;

  // Probe pixels: the centre of each cell of the probe grid.
  const uint2 cell = uint2(HAZE_REF_PROBES_X, HAZE_REF_PROBES_Y);
  const uint2 probe = pixel * cell / uint2(width, height);
  const uint2 centre = probe * uint2(width, height) / cell + uint2(width, height) / (2u * cell);
  if (all(pixel == centre)) {
    const uint base = (probe.y * HAZE_REF_PROBES_X + probe.x) * HAZE_REF_PROBE_FLOATS;
    const vec3 reference = accumulated.rgb / max(accumulated.a, 1.0f);
    const HazeNear near = hazeNearLookup(integrated, lutSampler, args, screenUv, dirYUp, forwardPerDistance, endWorld);
    const vec3 closed = args.hazeTestMedium == kHazeTestSlab || args.hazeTestMedium == kHazeTestDense
      ? hazeRefSlabClosedForm(dirYUp, endKm, args) : vec3(0.0f);
    probes[base + 0u] = reference.r;
    probes[base + 1u] = reference.g;
    probes[base + 2u] = reference.b;
    probes[base + 3u] = near.inScatter.r;
    probes[base + 4u] = near.inScatter.g;
    probes[base + 5u] = near.inScatter.b;
    probes[base + 6u] = closed.r;
    probes[base + 7u] = closed.g;
    probes[base + 8u] = closed.b;
    probes[base + 9u] = accumulated.a;
    probes[base + 10u] = all(isfinite(reference)) && all(isfinite(near.inScatter)) ? 0.0f : 1.0f;
    probes[base + 11u] = sky ? 1.0f : 0.0f;
  }
}
