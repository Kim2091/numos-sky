// Copyright 2026 Kim2091 (Sparkles)
// Portions Copyright (c) 2025-2026 CattaRappa (sambow23), softsoundd
// SPDX-License-Identifier: Apache-2.0 AND MIT
// The portions are under the MIT licence (licenses/LICENSE-MIT-contributors.txt);
// see THIRD_PARTY_NOTICES.md.

// NUMOS renderer. GPU work goes through PassRecorder/IGpu, options come from m_settings, and the
// host's scene, camera and lights arrive as FrameInputs.
#include "renderer_impl.h"
#include "bake_turns.h"
#include "blue_noise_128x128x64.h"
#include "celestial.h"
#include "cloud_shadow_schedule.h"
#include "night_gain.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

namespace numos {

Renderer::Impl::Impl() {
  const char* trace = std::getenv("RTX_NUMOS_TRACE_PLACEMENT");
  m_traceCloudPlacement = trace != nullptr && std::string(trace) == "1";
}

namespace {
  float computeCloudNvdfNominalCoverage(const Settings& settings, float cloudCoverageMean) {
    const float pinned = settings.nvdfNominalCoverage;
    const float autoNominal = std::min(std::max(cloudCoverageMean, 0.0f), 1.0f);
    return pinned > 0.0f ? pinned : autoNominal;
  }

  // The cloud type the body bake shapes clouds with, in steps of 0.1 so a weather transition
  // re-bakes only a handful of times. It drives a closed deck's cells and lobes
  // (cloudDeckBodyFieldKm) and a storm cumulus's lumpy sides and base (cloudCumulusBodyFieldKm).
  float cloudNvdfDeckType(float nominalCoverage, float cloudTypeMean) {
    (void)nominalCoverage;
    return std::round(std::min(std::max(cloudTypeMean, 0.0f), 1.0f) * 10.0f) / 10.0f;
  }

  // The body billows the bake shapes with, quantized like the type: weather presets set them, and a
  // transition moving them every frame would otherwise re-bake every frame.
  float cloudNvdfBillowSizeKm(float sizeKm) { return std::round(sizeKm / 0.1f) * 0.1f; }
  float cloudNvdfBillowGain(float gain) { return std::round(gain / 0.05f) * 0.05f; }
}

void Renderer::Impl::initialize(PassRecorder& rec) {
  if (m_initialized) {
    return;
  }

  createLutResources(rec);
  dispatchCloudPlacementMapBake(rec);
  cacheCloudPlacementBakeInputs();
  // One-shot wispy/billowy detail volume (fixed pattern).
  dispatchCloudDetailNoiseBake(rec);
  // Full synchronous NVDF bake at init; runtime re-bakes use the amortized state machine in computeLuts.
  runCloudNvdfBakeFull(rec);
  cacheCloudNvdfBakeInputs();
  m_initialized = true;
  m_lutsNeedRecompute = true;
}

namespace {
  // The cache keys below compare AtmosphereArgs byte for byte up to its last member. Where the members do not fill the
  // C++ struct's 16-byte alignment, C++ does not promise to zero or copy the tail bytes, so comparing all of
  // sizeof(AtmosphereArgs) could see a change in every frame, depending on the compiler's code, and re-bake the sky
  // LUTs (and redo the voxel grid's work) every frame. testSkyLutsStayCached found it.
  constexpr size_t kAtmosphereArgsKeyBytes = offsetof(AtmosphereArgs, hazeNearFadeKm) + sizeof(AtmosphereArgs::hazeNearFadeKm);
  static_assert(kAtmosphereArgsKeyBytes <= sizeof(AtmosphereArgs), "AtmosphereArgs key past the struct");
  bool sameAtmosphereKey(const AtmosphereArgs& a, const AtmosphereArgs& b) {
    return memcmp(&a, &b, kAtmosphereArgsKeyBytes) == 0;
  }

  // Zero per-frame animated fields that never feed any LUT bake, so the memcmp gate only fires on real changes.
  void normalizeForSkyLutCache(AtmosphereArgs& args) {
    args.timeSeconds                 = 0.0f;
    for (uint32_t m = 0; m < 2; ++m) {
      args.cloudShadowDirX[m] = args.cloudShadowDirY[m] = args.cloudShadowDirZ[m] = vec4(0.0f);
      args.cloudShadowCenterU[m] = args.cloudShadowHalfU[m] = vec4(0.0f);
      args.cloudShadowCenterV[m] = args.cloudShadowHalfV[m] = vec4(0.0f);
    }
    args.cloudShadowSlots            = 0u;
    args.cloudShadowLive             = 0u;
    args.cloudShadowBakeTarget       = 0u;
    args.cloudShadowBakeRow0         = 0u;
    args.cloudWindOffset             = vec2(0.0f, 0.0f);
    args.cloudWindStepXKm            = 0.0f;
    args.cloudWindStepZKm            = 0.0f;
    args.cloudLayer2FollowStepKm     = 0.0f;
    // The layer 2 patch-field map re-centres as the camera drifts over the clouds; re-centring does
    // not change the field it holds.
    args.cloudLayer2MapCenterX       = 0.0f;
    args.cloudLayer2MapCenterZ       = 0.0f;
    args.cloudLayer2MapValid         = 0.0f;
    // The sky LUTs do not see the cloud sheets; only the dome, the screen composite and the sun's light read these.
    args.cloudCirrusEnable           = 0u;
    args.cloudCirrusAltitude         = 0.0f;
    args.cloudCirrusCoverageMean     = 0.0f;
    args.cloudCirrusOpticalDepth     = 0.0f;
    args.cloudCirrusWindOffsetX      = 0.0f;
    args.cloudCirrusWindOffsetZ      = 0.0f;
    args.cloudCirrusStreakCos        = 0.0f;
    args.cloudCirrusStreakSin        = 0.0f;
    args.cloudCirrusNoiseSeed        = 0.0f;
    args.cloudCirrusSunMeanDepth     = 0.0f;
    args.cloudCirrusShadowLive       = 0u;
    args.cloudCirrusShadowHalfKm     = 0.0f;
    args.cloudCirrusShadowDirX       = 0.0f;
    args.cloudCirrusShadowDirY       = 0.0f;
    args.cloudCirrusShadowDirZ       = 0.0f;
    args.cloudCirrusShadowCenterX    = 0.0f;
    args.cloudCirrusShadowCenterZ    = 0.0f;
    args.cloudCirrusHaloStrength     = 0.0f;
    args.cloudAltocumulusEnable        = 0u;
    args.cloudAltocumulusAltitude      = 0.0f;
    args.cloudAltocumulusCoverageMean  = 0.0f;
    args.cloudAltocumulusOpticalDepth  = 0.0f;
    args.cloudAltocumulusWindOffsetX   = 0.0f;
    args.cloudAltocumulusWindOffsetZ   = 0.0f;
    args.cloudAltocumulusRippleCos     = 0.0f;
    args.cloudAltocumulusRippleSin     = 0.0f;
    args.cloudAltocumulusCellSizeKm    = 0.0f;
    args.cloudAltocumulusRippleAmount  = 0.0f;
    args.cloudAltocumulusNoiseSeed     = 0.0f;
    args.cloudAltocumulusSunMeanDepth  = 0.0f;
    args.cloudAltocumulusShadowLive    = 0u;
    args.cloudAltocumulusShadowHalfKm  = 0.0f;
    args.cloudAltocumulusShadowCenterX = 0.0f;
    args.cloudAltocumulusShadowCenterZ = 0.0f;
    args.cloudEvolutionOffsetX       = 0.0f;
    args.cloudEvolutionOffsetY       = 0.0f;
    // The detail drift follows the wind direction, so a preset that rotates the wind would
    // otherwise re-bake the whole sky LUT cascade every frame.
    args.cloudWindDirUnitX           = 0.0f;
    args.cloudWindDirUnitZ           = 0.0f;
    args.cloudRenderFrameIdx         = 0u;
    args.cameraWorldPosYUpKm         = vec3(0.0f, 0.0f, 0.0f);
    // The transmittance and multiscattering LUTs are parameterized by altitude internally
    // (uvToTransmittanceLutParams, sampleMultiscatteringLut), so they do not depend on the camera's
    // altitude. The sky-view key re-injects it quantized, since getEyeRadius uses it.
    args.cameraAltitudeKm            = 0.0f;
    // The aerial perspective block (froxel grid, far field, fog, local lights) is camera-fitted or
    // read only by its own passes and the composite; none of it feeds the transmittance,
    // multiscattering or sky-view bakes. Zeroing it here means a camera move or a lamp flicker
    // cannot re-bake the LUT cascade. isZUp is the one field of the block the rest of the frame
    // reads, so it is kept.
    {
      const uint32_t isZUp = args.isZUp;
      std::memset(&args.apFroxelSizeX, 0,
                  offsetof(AtmosphereArgs, apLocalLightTilesY) + sizeof(args.apLocalLightTilesY)
                  - offsetof(AtmosphereArgs, apFroxelSizeX));
      args.isZUp = isZUp;
    }
    // The celestial frame: only the sky-view bake reads it, and its key re-injects it quantized.
    args.celestialToLocalX           = vec3(0.0f, 0.0f, 0.0f);
    args.celestialToLocalY           = vec3(0.0f, 0.0f, 0.0f);
    args.celestialToLocalZ           = vec3(0.0f, 0.0f, 0.0f);
    args.eclipticPoleLocal           = vec3(0.0f, 0.0f, 0.0f);
    args.skyIndirectRadianceScale    = 0.0f;
    args.radianceScaleHistoryRatio   = 0.0f;  // one-frame transient; R itself is in sunIlluminance
    args.lightningStrikePosKm        = vec3(0.0f, 0.0f, 0.0f);
    args.lightningFlashIntensity     = 0.0f;
    args.lightningEnvelope           = 0.0f;
    args.lightningEnvelopePrevious   = 0.0f;
    // Interleave words carry this frame's phase; no bake reads them.
    args.cloudScreenInterleave         = 0u;
    // The last row: the haze's tile light cap and upsample tolerance, the screen clouds' in-cloud
    // history floor. Read only by their own passes and the composites.
    args.apLocalLightTileMaxCount      = 0u;
    args.apUpsampleDepthTolerance      = 0.0f;
    args.cloudTemporalInCloudMinFrames = 0.0f;
    args.cloudReprojectDepthTolerance  = 0.0f;
    args.cloudDomeInterleave           = 0u;
    // Detail LOD applies to the view march only; the bakes pass lod 0 themselves.
    args.cloudDetailLodBias            = 0.0f;
    args.cloudDetailLodEnable          = 0u;
    // The night sky's per-frame inputs: no bake reads them (the celestial frame is re-injected,
    // quantized, by the sky-view key when the starlight is baked).
    args.skyPixelAngle               = 0.0f;
    args.starScintillation           = 0.0f;
    // The debug view words sit outside the aerial perspective block; two move with the pre-exposure.
    args.apDebugNitsPerUnit          = 0.0f;
    args.apDebugView                 = 0u;
    args.apDebugRadianceScale        = 0.0f;
    // The haze v3 block: only the aerial perspective, haze and composite passes read it, and they run
    // every frame. The rolling fog's wind offset moves every frame, so keyed here it re-baked the sky
    // LUTs, and reset the cloud interleave, on every frame.
    std::memset(&args.apHazeMode, 0,
                offsetof(AtmosphereArgs, hazeNearFadeKm) + sizeof(args.hazeNearFadeKm) - offsetof(AtmosphereArgs, apHazeMode));
    // The haze's switches outside that block, read by the same passes only.
    args.hazeRollNoise                 = 0.0f;
    args.hazeFogLightTable             = 0.0f;
    args.hazeFarSunHalfRays            = 0u;
    args.hazeRollThinFogSkip           = 0u;
    args.hazeSunLobe                   = 0u;
  }

  float quantizeDirComponent(float v, float stepRad) {
    return std::floor(v / stepRad + 0.5f) * stepRad;
  }

  // Quantizes sun/moon directions to skyViewRebakeGranularityDeg so continuous time-of-day motion
  // re-bakes only at granularity steps instead of every frame.
  void normalizeForSkyViewLutKey(AtmosphereArgs& args, const Settings& settings) {
    // Captured before normalizeForSkyLutCache zeroes them.
    const float camAltitudeKm = args.cameraAltitudeKm;
    const vec3 celestial[3] = { args.celestialToLocalX, args.celestialToLocalY, args.celestialToLocalZ };
    const vec3 eclipticPole = args.eclipticPoleLocal;
    normalizeForSkyLutCache(args);

    // Re-inject camera altitude, quantized. The sky-view bake places the eye at
    // planetRadius + cameraAltitudeKm (getEyeRadius, atmosphere_common.slangh), so climbing must
    // re-bake it, but at full precision any vertical motion would re-bake every frame. Quantizing to
    // skyViewAltitudeRebakeGranularityKm gives one re-bake per step of climb.
    const float altStepKm = settings.skyViewAltitudeRebakeGranularityKm;
    args.cameraAltitudeKm = altStepKm > 0.0f
      ? quantizeDirComponent(camAltitudeKm, altStepKm)
      : 0.0f;

    const float granularityDeg = settings.skyViewRebakeGranularityDeg;
    if (granularityDeg > 0.0f) {
      const float stepRad = granularityDeg * kDegreesToRadians;
      args.sunDirection.x = quantizeDirComponent(args.sunDirection.x, stepRad);
      args.sunDirection.y = quantizeDirComponent(args.sunDirection.y, stepRad);
      args.sunDirection.z = quantizeDirComponent(args.sunDirection.z, stepRad);
      for (uint32_t i = 0; i < MAX_MOONS; ++i) {
        args.moons[i].direction.x = quantizeDirComponent(args.moons[i].direction.x, stepRad);
        args.moons[i].direction.y = quantizeDirComponent(args.moons[i].direction.y, stepRad);
        args.moons[i].direction.z = quantizeDirComponent(args.moons[i].direction.z, stepRad);
      }
    }
    // The zodiacal light (nightSkyFlags bit 3) turns with the ecliptic, the baked starlight (bits 0
    // and 1) with the whole celestial frame; both key in the same angular steps as the sun.
    if ((args.nightSkyFlags & 8u) != 0u) {
      const float stepRad = std::max(granularityDeg, 0.01f) * kDegreesToRadians;
      args.eclipticPoleLocal = vec3(quantizeDirComponent(eclipticPole.x, stepRad),
                                    quantizeDirComponent(eclipticPole.y, stepRad),
                                    quantizeDirComponent(eclipticPole.z, stepRad));
    }
    if ((args.nightSkyFlags & 3u) == 3u) {
      const float stepRad = std::max(granularityDeg, 0.01f) * kDegreesToRadians;
      vec3* axes[3] = { &args.celestialToLocalX, &args.celestialToLocalY, &args.celestialToLocalZ };
      for (int k = 0; k < 3; ++k) {
        *axes[k] = vec3(quantizeDirComponent(celestial[k].x, stepRad), quantizeDirComponent(celestial[k].y, stepRad),
                        quantizeDirComponent(celestial[k].z, stepRad));
      }
    }
    // The sky bake reads a moon's direction, light and mask bit only; the light drifts with the
    // phase every frame, so it keys in ~2% steps.
    for (uint32_t i = 0; i < MAX_MOONS; ++i) {
      MoonParams& m = args.moons[i];
      const auto q = [](float v) { return v > 0.0f ? std::exp2(std::round(std::log2(v) * 32.0f) / 32.0f) : 0.0f; };
      m.illuminance = vec3(q(m.illuminance.x), q(m.illuminance.y), q(m.illuminance.z));
      m.northPole = vec3(0.0f, 0.0f, 0.0f);
      m.phaseAngle = 0.0f;
      m.albedoTint = vec3(0.0f, 0.0f, 0.0f);
      m.earthshine = 0.0f;
      m.angularRadius = 0.0f;
      m.primeMeridian = vec3(0.0f, 0.0f, 0.0f);
      m.sunlightDirection = vec3(0.0f, 0.0f, 0.0f);
      m.textureLayer = 0.0f;
      m.discGain = 0.0f;
    }
  }

  // Re-injects wind scroll + camera position (km-quantized) back into the sky-view key
  // so continuous motion re-bakes once per step, not every frame.
  void normalizeForVoxelGridKey(AtmosphereArgs& args, const Settings& settings) {
    const vec2 windKm = args.cloudWindOffset;
    const vec3 camKm  = args.cameraWorldPosYUpKm;
    const vec2  evoKm  = vec2(args.cloudEvolutionOffsetX, args.cloudEvolutionOffsetY);
    normalizeForSkyViewLutKey(args, settings);

    // Weather coverage drifts every frame. Bound cache-key error to half a 1/1024 step
    // instead of treating sub-per-mille density changes as a full-grid invalidation.
    args.cloudCoverageMean = quantizeDirComponent(args.cloudCoverageMean, 1.0f / 1024.0f);

    const float stepKm = std::max(settings.cloudVoxelGridRebakeGranularityKm, 1e-5f);
    args.cloudWindOffset.x     = quantizeDirComponent(windKm.x, stepKm);
    args.cloudWindOffset.y     = quantizeDirComponent(windKm.y, stepKm);
    // Horizontal: snap to a whole voxel with exactly the expression cloudVoxelGridOriginKm() uses
    // on the GPU (atmosphere_common.slangh): floor(), not round(), and the same step. It cannot
    // reuse stepKm: that defaults to 0.1 km while a voxel is cloudNoiseTileKm/256 (~47 m at 12 km),
    // and keying on the coarser step would let the GPU origin move to a new voxel without changing
    // the key, so the grid would be sampled at an origin the bake never produced. Keying on the
    // snapped origin changes the key exactly when the origin moves.
    //
    // kCloudVoxelGridResolutionXZ must match Renderer::Impl::kCloudVoxelGridX (private, hence the
    // local copy) and the shader-side constant of the same name.
    constexpr float kCloudVoxelGridResolutionXZ = 256.0f;
    const float voxelSizeXZ =
      std::max(settings.cloudNoiseTileKm / kCloudVoxelGridResolutionXZ, 1e-6f);
    args.cameraWorldPosYUpKm.x = std::floor(camKm.x / voxelSizeXZ) * voxelSizeXZ;
    args.cameraWorldPosYUpKm.z = std::floor(camKm.z / voxelSizeXZ) * voxelSizeXZ;
    // Vertical stays on the coarse granularity: the grid origin has no y term (the box's
    // vertical span is the slab, addressed by altitude), so .y only needs to re-key the
    // spherical vertical mapping as the eye climbs.
    args.cameraWorldPosYUpKm.y = quantizeDirComponent(camKm.y, stepKm);
    // A layer 2 that follows the camera climbs with it: same granularity.
    if (settings.cloudLayer2FollowCamera) {
      args.cloudLayer2Altitude = quantizeDirComponent(args.cloudLayer2Altitude, stepKm);
    }

    // The cloud animation is part of this key. The base normalizer zeroes the evolution offset
    // because the sky LUTs do not read it, but moving clouds must invalidate interleaved cloud work.
    // It is quantized on the same km step as wind and camera, so staleness stays bounded by one step.
    args.cloudEvolutionOffsetX = quantizeDirComponent(evoKm.x, stepKm);
    args.cloudEvolutionOffsetY = quantizeDirComponent(evoKm.y, stepKm);

  }

  // Interleave option value to period in frames.
  uint32_t cloudInterleavePeriod(int mode) {
    return mode <= 0 ? 1u : (mode == 1 ? 2u : 4u);
  }

  // Packs a period and this frame's phase the way the cloud shaders unpack it: bits 0-7 period,
  // bits 8-15 phase.
  uint32_t packCloudInterleave(uint32_t period, uint32_t frameIdx) {
    return (period & 0xFFu) | ((frameIdx % std::max(period, 1u)) << 8u);
  }

  // The cloud screen pass's and the dome bake's clear-sky test (cloud_render / cloud_secondary_lut main), on the
  // same args: true when the shader writes only its "no cloud" constants. Non-finite inputs never count as clear,
  // so the CPU and the GPU cannot disagree on a NaN.
  bool cloudArgsClearSky(const AtmosphereArgs& args) {
    if (!std::isfinite(args.cloudEnabled) || !std::isfinite(args.cloudCoverageMean)
        || !std::isfinite(args.cloudLayer2CoverageMean)) {
      return false;
    }
    float effectiveCoverageMean = args.cloudCoverageMean;
    if (args.cloudLayer2Enable != 0u) {
      effectiveCoverageMean = std::max(effectiveCoverageMean, args.cloudLayer2CoverageMean);
    }
    return args.cloudEnabled < 0.5f || effectiveCoverageMean < 0.01f || args.cloudViewSamples == 0u;
  }

  // cirrusEvaluate's own early-out (lib/cloud_cirrus.slangh): no cirrus, so the dome's clear texels are constant.
  bool cloudArgsNoCirrus(const AtmosphereArgs& args) {
    return args.cloudCirrusEnable == 0u || args.cloudCirrusCoverageMean <= 0.0f || args.cloudCirrusOpticalDepth <= 0.0f;
  }

  // altocumulusActive (lib/cloud_altocumulus.slangh), likewise.
  bool cloudArgsNoAltocumulus(const AtmosphereArgs& args) {
    return args.cloudAltocumulusEnable == 0u || args.cloudAltocumulusCoverageMean <= 0.0f || args.cloudAltocumulusOpticalDepth <= 0.0f;
  }

  // The sky LUT bakes read the clouds only through the analytical multiscattering fit's ground
  // term (getTransmittanceToSun -> evalCloudGroundShadow), which the physical-LUT blend at
  // multiScatterPhysicalStrength >= 1 (the default) multiplies by zero. In that case the cloud
  // fields a weather transition moves every frame must not key the T + MS + sky-view cascade.
  void zeroCloudFieldsForSkyKeys(AtmosphereArgs& args, float multiScatterPhysicalStrength) {
    if (multiScatterPhysicalStrength < 1.0f) {
      return;
    }
    args.cloudEnabled = 0.0f;
    args.cloudCoverageMean = 0.0f;
    args.cloudCoverageSpread = 0.0f;
    args.cloudCoverageNoiseScale = 0.0f;
    args.cloudTypeMean = 0.0f;
    args.cloudTypeSpread = 0.0f;
    args.cloudTypeNoiseScale = 0.0f;
    args.cloudDensity = 0.0f;
    args.cloudAltitude = 0.0f;
    args.cloudThickness = 0.0f;
    args.cloudShadowStrength = 0.0f;
    args.nvdfNominalCoverage = 0.0f;
  }

  // Air and aerosol densities drift every frame of a weather transition; key them in ~1% steps
  // (2^(1/64)) so the T + MS + sky-view cascade re-bakes per step, not per frame. Between re-bakes
  // the LUTs lag the live medium by under 1%.
  void quantizeMediumForSkyKeys(AtmosphereArgs& args) {
    const auto q = [](float v) { return v > 0.0f ? std::exp2(std::round(std::log2(v) * 64.0f) / 64.0f) : 0.0f; };
    const auto q3 = [&](vec3 v) { return vec3(q(v.x), q(v.y), q(v.z)); };
    args.rayleighScattering = q3(args.rayleighScattering);
    args.mieScattering = q3(args.mieScattering);
    args.mieAbsorption = q3(args.mieAbsorption);
  }

  // The transmittance and multiscattering bakes are functions of the air, the planet and the tables'
  // sizes alone, so their key holds just what they read (transmittance_lut.comp, multiscattering_lut.comp
  // and what those call in atmosphere_common.slangh; both pin the camera's altitude to 0). A list of
  // what to leave out would miss each new setting: the rain's cloud fields baked both tables on every
  // frame of a weather blend. A field that one of the bakes starts to read must be added here.
  void normalizeForTransmittanceMsKey(AtmosphereArgs& args) {
    AtmosphereArgs key = {};
    key.planetRadius = args.planetRadius;
    key.atmosphereThickness = args.atmosphereThickness;
    key.atmosphereRadius = args.atmosphereRadius;
    key.rayleighScattering = args.rayleighScattering;
    key.rayleighScaleHeight = args.rayleighScaleHeight;
    key.mieScattering = args.mieScattering;
    key.mieAbsorption = args.mieAbsorption;
    key.mieScaleHeight = args.mieScaleHeight;
    key.ozoneAbsorption = args.ozoneAbsorption;
    key.ozoneLayerAltitude = args.ozoneLayerAltitude;
    key.ozoneLayerWidth = args.ozoneLayerWidth;
    key.groundAlbedo = args.groundAlbedo;
    key.transmittanceLutWidth = args.transmittanceLutWidth;
    key.transmittanceLutHeight = args.transmittanceLutHeight;
    key.multiscatteringLutSize = args.multiscatteringLutSize;
    args = key;
  }

  // Whether the air of two transmittance + multiscattering keys differs by more than a drift: a part of
  // the medium by more than 9% (1/8 octave), or anything else at all. A blend between two weathers
  // drifts; a cut to another place or a changed setting does not.
  bool skyMediumJumped(const AtmosphereArgs& now, const AtmosphereArgs& baked) {
    const auto apart = [](float a, float b) {
      if (a == b) {
        return false;
      }
      return a <= 0.0f || b <= 0.0f || std::fabs(std::log2(a / b)) > 0.125f;
    };
    const auto apart3 = [&](const vec3& a, const vec3& b) {
      return apart(a.x, b.x) || apart(a.y, b.y) || apart(a.z, b.z);
    };
    if (apart3(now.rayleighScattering, baked.rayleighScattering) || apart3(now.mieScattering, baked.mieScattering)
        || apart3(now.mieAbsorption, baked.mieAbsorption) || apart3(now.ozoneAbsorption, baked.ozoneAbsorption)
        || apart(now.groundAlbedo, baked.groundAlbedo)) {
      return true;
    }
    AtmosphereArgs rest = now;
    rest.rayleighScattering = baked.rayleighScattering;
    rest.mieScattering = baked.mieScattering;
    rest.mieAbsorption = baked.mieAbsorption;
    rest.ozoneAbsorption = baked.ozoneAbsorption;
    rest.groundAlbedo = baked.groundAlbedo;
    return std::memcmp(&rest, &baked, sizeof(AtmosphereArgs)) != 0;
  }

  // NUMOS's illuminance unit in lux (FrameOutputs::luxPerUnit): sunIlluminance x sunIntensity is the
  // real sun's 1.27e5 lux, the calibration lightningIntensityKm2 and the night sky use.
  float luxPerUnit(const Settings& settings) {
    constexpr float kSunLux = 1.27e5f;
    const Vector3 sun = settings.sunIlluminance * settings.sunIntensity;
    const float sunLuminance = 0.2126f * sun.x + 0.7152f * sun.y + 0.0722f * sun.z;
    return sunLuminance > 0.0f ? kSunLux / sunLuminance : 1.0f;
  }

  // The sun that lights the night sky (the moons, stars, Milky Way, airglow and zodiacal light): the
  // default sunIlluminance x sunIntensity, the real sun at the calibration above. The night keeps its
  // light whatever the sun's settings.
  Vector3 referenceSunIlluminance() {
    static const Settings defaults {};
    return defaults.sunIlluminance * defaults.sunIntensity;
  }
} // anonymous namespace

void Renderer::Impl::advanceTimeCycle(float dt) {
  // Re-seed whenever the authored option moves, so scrubbing the slider (or loading a config) sets
  // the clock rather than the clock immediately overwriting the edit. The sentinel initial value
  // guarantees a seed on the first frame.
  const float authored = m_settings.timeOfDayHours;
  if (authored != m_lastAuthoredTimeOfDayHours) {
    m_timeOfDayHours = authored;
    m_lastAuthoredTimeOfDayHours = authored;
  }

  if (!m_settings.timeCycleEnable) {
    // Frozen: the authored value is the time of day, so the option doubles as a manual control.
    m_timeOfDayHours = authored;
    return;
  }

  const float dayLengthSeconds = std::max(m_settings.dayLengthMinutes, 0.01f) * 60.0f;
  m_timeOfDayHours += (std::max(dt, 0.0f) / dayLengthSeconds) * 24.0f;

  // Wrap into [0, 24). fmod alone can return a negative for a negative input, hence the double fold.
  m_timeOfDayHours = std::fmod(std::fmod(m_timeOfDayHours, 24.0f) + 24.0f, 24.0f);
}

void Renderer::Impl::computeTimeCycleSunAngles(float timeOfDayHours, float& outElevationDeg, float& outAzimuthDeg) const {
  // Standard solar position model. Declination from the day of year (Cooper's approximation), then
  // elevation and azimuth from the hour angle and observer latitude.
  const float latitudeRad = m_settings.latitudeDegrees * kDegreesToRadians;
  const float declinationRad = 23.44f * kDegreesToRadians
    * std::sin(2.0f * kPi * (284.0f + float(m_settings.dayOfYear)) / 365.0f);

  // Hour angle: 0 at solar noon, 15 degrees per hour, negative before noon.
  const float hourAngleRad = (timeOfDayHours - 12.0f) * 15.0f * kDegreesToRadians;

  const float sinLat = std::sin(latitudeRad);
  const float cosLat = std::cos(latitudeRad);
  const float sinDec = std::sin(declinationRad);
  const float cosDec = std::cos(declinationRad);

  const float sinElevation = std::min(std::max(
    sinLat * sinDec + cosLat * cosDec * std::cos(hourAngleRad), -1.0f), 1.0f);
  const float elevationRad = std::asin(sinElevation);

  // Azimuth measured from north, increasing clockwise (east = 90). The denominator collapses at the
  // poles and at the exact zenith, where azimuth is undefined and any value renders identically.
  const float cosElevation = std::cos(elevationRad);
  const float denom = cosElevation * cosLat;
  float azimuthRad;
  if (std::abs(denom) < 1e-6f) {
    azimuthRad = 0.0f;
  } else {
    const float cosAzimuth = std::min(std::max((sinDec - sinElevation * sinLat) / denom, -1.0f), 1.0f);
    azimuthRad = std::acos(cosAzimuth);
    // acos only resolves [0, 180]; afternoon (positive hour angle) is the western mirror.
    if (hourAngleRad > 0.0f) {
      azimuthRad = 2.0f * kPi - azimuthRad;
    }
  }

  outElevationDeg = elevationRad / kDegreesToRadians;
  outAzimuthDeg = azimuthRad / kDegreesToRadians + m_settings.northOffsetDegrees;
}

void Renderer::Impl::resolveSunAngles(float& outElevationDeg, float& outAzimuthDeg) const {
  outElevationDeg = m_settings.sunElevation;
  outAzimuthDeg   = m_settings.sunRotation;
  if (m_settings.timeCycleEnable) {
    computeTimeCycleSunAngles(m_timeOfDayHours, outElevationDeg, outAzimuthDeg);
  }
}

namespace {
  // Zenith sky luminance relative to daylight's, for sun elevation h (deg): a fit to measured
  // twilight curves (about 2e-3 at -6, 4e-6 at -12, 1e-8 at -18). Only steers the pre-exposure.
  float relativeSkyLuminance(float elevationDeg) {
    return elevationDeg >= 0.0f ? 1.0f : std::pow(10.0f, 0.45f * std::max(elevationDeg, -30.0f));
  }
}

// The reference sun's luminance over this sun's: what turns a night light's fraction of the reference sun
// (m_moons[i].illuminance, the night glow) into a fraction of this sun, whose daylight the sky levels are
// relative to. 1 with the default sun.
float Renderer::Impl::nightSunRatio() const {
  const Vector3 ref = referenceSunIlluminance();
  const Vector3 sun = m_settings.sunIlluminance * m_settings.sunIntensity;
  const float refLuminance = 0.2126f * ref.x + 0.7152f * ref.y + 0.0722f * ref.z;
  const float sunLuminance = 0.2126f * sun.x + 0.7152f * sun.y + 0.0722f * sun.z;
  if (sunLuminance == refLuminance) {
    return 1.0f;
  }
  return sunLuminance > 0.0f ? std::min(refLuminance / sunLuminance, 1e30f) : 1e30f;
}

// The night sky's geometry for this frame (celestial.h): the frame the stars turn with and every
// moon's direction, phase and light. The frame puts the sun's catalogue position for the configured
// date exactly on the sun as drawn (time cycle or placed by hand), so the stars always agree with the
// sun on screen (celestial::alignedFrame).
void Renderer::Impl::updateCelestial() {
  float sunElevationDeg, sunAzimuthDeg;
  resolveSunAngles(sunElevationDeg, sunAzimuthDeg);
  const float se = sunElevationDeg * kDegreesToRadians, sa = sunAzimuthDeg * kDegreesToRadians;
  const Vector3 sunDir(std::cos(se) * std::sin(sa), std::sin(se), std::cos(se) * std::cos(sa));
  const float latitude = m_settings.latitudeDegrees * kDegreesToRadians;
  const float northOffset = m_settings.northOffsetDegrees * kDegreesToRadians;

  const double days = celestial::daysSinceJ2000(m_settings.calendarYear, m_settings.dayOfYear, m_timeOfDayHours);
  double sunLongitude, obliquity;
  celestial::sunEcliptic(days, sunLongitude, obliquity);
  const Vector3 sunEq = celestial::eclipticToEquatorial(sunLongitude, 0.0, obliquity);
  m_celestialFrame = celestial::alignedFrame(sunEq, sunDir, celestial::celestialPoleLocal(latitude, northOffset));
  m_eclipticPoleLocal = m_celestialFrame.toLocal(
    Vector3(0.0f, -float(std::sin(obliquity)), float(std::cos(obliquity))));

  // A moon's light from its direction and the sun's. The phase angle (sun-moon-observer) is pi minus
  // the elongation, to the 0.15 deg the moon's finite distance shifts it. `sunlight` is the direction
  // of the sun as the moon sees it: the true sun's, or one a game moon's phase setting places (then
  // there is no real sun-earth-moon alignment, so no eclipse).
  const Vector3 lunar = celestial::lunarColour();
  auto light = [&](uint32_t slot, const Vector3& dir, const Vector3& geocentricDir, float distance,
                   float drawnDiameterDeg, const Vector3& tint, const Vector3& pole, const Vector3& primeMeridian,
                   int32_t textureLayer, const Vector3& sunlight, bool canEclipse) {
    MoonParams& m = m_moons[slot];
    const float phaseAngle = kPi - std::acos(std::min(std::max(dot(sunlight, dir), -1.0f), 1.0f));
    const float geocentricPhase = kPi - std::acos(std::min(std::max(dot(sunlight, geocentricDir), -1.0f), 1.0f));
    const float phaseLaw = celestial::moonIlluminanceFraction(phaseAngle);
    const float sunVisible = canEclipse ? celestial::sunVisibleFromMoon(geocentricPhase, distance) : 1.0f;
    const float fraction = phaseLaw * sunVisible;
    m.direction = dir;
    m.angularRadius = 0.5f * std::max(drawnDiameterDeg, 0.01f) * kDegreesToRadians;
    m.illuminance = Vector3(lunar.x * tint.x, lunar.y * tint.y, lunar.z * tint.z) * fraction;
    m.enabled = 1.0f;
    m.northPole = pole;
    m.phaseAngle = phaseAngle;
    m.albedoTint = tint;
    m.earthshine = fraction > 0.0f ? celestial::earthshineFraction(phaseAngle, distance) / fraction : 0.0f;
    m.primeMeridian = primeMeridian;
    m.textureLayer = textureLayer >= 0 && nightSkyMoonReady() ? float(textureLayer) : -1.0f;
    m.sunlightDirection = sunlight;
    // The sunlight the Earth hides in an eclipse; getAtmosphereArgs adds back what its air refracts in.
    m_moonUmbra[slot] = Vector3(lunar.x * tint.x, lunar.y * tint.y, lunar.z * tint.z) * (phaseLaw * (1.0f - sunVisible));
  };

  memset(m_moons, 0, sizeof(m_moons));
  for (Vector3& u : m_moonUmbra) {
    u = Vector3(0.0f, 0.0f, 0.0f);
  }
  uint32_t count = 0;
  if (m_settings.realMoonEnabled) {
    double lon, lat, distance;
    celestial::moonEcliptic(days, lon, lat, distance);
    const Vector3 geocentric = m_celestialFrame.toLocal(celestial::eclipticToEquatorial(lon, lat, obliquity));
    // Topocentric: the observer stands one Earth radius above the centre, along the local up.
    const Vector3 topocentric = normalize(geocentric * float(distance) - Vector3(0.0f, 1.0f, 0.0f));
    Vector3 pole, primeMeridian;
    celestial::moonAxes(days, obliquity, pole, primeMeridian);
    light(count++, topocentric, geocentric, float(distance), m_settings.realMoonAngularDiameter,
          Vector3(1.0f, 1.0f, 1.0f), m_celestialFrame.toLocal(pole), m_celestialFrame.toLocal(primeMeridian),
          m_nightSky.moonLayers[0], sunDir, true);
  }
  // Local east (azimuth northOffset + 90): a game moon's set phase lights its western limb while
  // waxing (the sun lies west of it) and its eastern one while waning, as the Moon's do.
  const Vector3 east(std::cos(northOffset), 0.0f, -std::sin(northOffset));
  for (uint32_t i = 0; i < kMaxMoons && count < MAX_MOONS; ++i) {
    const MoonSettings& ms = m_settings.moons[i];
    if (!ms.enabled) {
      continue;
    }
    const float e = ms.elevation * kDegreesToRadians, a = ms.rotation * kDegreesToRadians;
    const Vector3 dir(std::cos(e) * std::sin(a), std::sin(e), std::cos(e) * std::cos(a));
    // A game moon shows the centre of its map (longitude and latitude 0) to the observer, its north
    // toward the ecliptic pole's side of the sky.
    const Vector3 primeMeridian = dir * -1.0f;
    Vector3 pole = m_eclipticPoleLocal - dir * dot(m_eclipticPoleLocal, dir);
    if (dot(pole, pole) < 1e-8f) {
      pole = Vector3(0.0f, 1.0f, 0.0f) - dir * dir.y;
    }
    pole = dot(pole, pole) > 1e-8f ? normalize(pole) : Vector3(0.0f, 0.0f, 1.0f);
    // Its phase setting (0 new, 0.5 full) places the sun it sees at elongation 2 pi x phase from it,
    // to the west of it while waxing; negative = the true sun.
    Vector3 sunlight = sunDir;
    bool canEclipse = true;
    if (ms.phase >= 0.0f) {
      const float p = ms.phase - std::floor(ms.phase);
      const float elongation = 2.0f * kPi * std::min(p, 1.0f - p);
      const Vector3 side = p < 0.5f ? east * -1.0f : east;
      Vector3 t = side - dir * dot(side, dir);
      if (dot(t, t) < 1e-6f) {
        t = Vector3(0.0f, 1.0f, 0.0f) - dir * dir.y;
      }
      t = dot(t, t) > 1e-8f ? normalize(t) : Vector3(0.0f, 1.0f, 0.0f);
      sunlight = normalize(dir * std::cos(elongation) + t * std::sin(elongation));
      canEclipse = false;
    }
    light(count++, dir, dir, float(celestial::kMeanMoonDistanceEarthRadii), ms.angularDiameter, ms.color,
          pole, primeMeridian, m_nightSky.moonLayers[1 + i], sunlight, canEclipse);
  }

  // Moons whose light the sky bake integrates: those not lost under the sun's sky. Daylight is ~1e6
  // brighter than the full moon's sky, below fp16's resolution of it, so it stays bit-identical.
  m_moonSkyLightMask = 0u;
  const float nightRatio = nightSunRatio();
  for (uint32_t i = 0; i < count; ++i) {
    const Vector3& f = m_moons[i].illuminance;
    if ((0.2126f * f.x + 0.7152f * f.y + 0.0722f * f.z) * nightRatio > 1e-4f * relativeSkyLuminance(sunElevationDeg)) {
      m_moonSkyLightMask |= 1u << i;
    }
  }

  // The clouds' key light (getCloudArgs): the sun while it can still reach a visible cloud, then the
  // brightest moon that lights the sky. A cloud top at height h, seen out to its own horizon distance
  // sqrt(2 R h), is sunlit until the sun sinks 2 sqrt(2 h / R) below the observer's horizon (~4 deg
  // for a 3.8 km top). Past that the planet shadows every visible cloud, so switching to the moon
  // loses nothing. The only light left out is the moon's during the sun's last minutes, well under
  // 1% of the twilight sky on the clouds.
  {
    const float topKm = std::max(m_settings.cloudBaseHeightMeters * 0.001f + m_settings.cloudDepthMeters * 0.001f, 0.01f);
    const float reachDeg = 2.0f * std::sqrt(2.0f * topKm / std::max(m_settings.planetRadius, 1.0f)) / kDegreesToRadians;
    m_cloudKeyLight = 0u;
    if (sunElevationDeg < -reachDeg) {
      float best = 0.0f;
      for (uint32_t i = 0; i < count; ++i) {
        const MoonParams& m = m_moons[i];
        const float elevationDeg = std::asin(std::min(std::max(m.direction.y, -1.0f), 1.0f)) / kDegreesToRadians;
        const float lum = 0.2126f * m.illuminance.x + 0.7152f * m.illuminance.y + 0.0722f * m.illuminance.z;
        if (((m_moonSkyLightMask >> i) & 1u) != 0u && elevationDeg > -reachDeg && lum > best) {
          best = lum;
          m_cloudKeyLight = i + 1u;
        }
      }
    }
  }
}

// The args the cloud passes (march, dome LUT, shadow maps) and the aerial perspective see: the key
// light (updateCelestial) in the sun's slot, so they light with the moon exactly as with the sun:
// phase octaves, shadow map, planet shadow, transmittance. Everything else (the sky, the ground, the
// host) reads getAtmosphereArgs() with the real sun.
// The host's game fog (FrameInputs::hostFogVisibilityWorldUnits) laid over the fog in `args`: the denser of the
// two at the fog's base (Koschmieder, sigma = ln(50) / V), and a tint that follows the host's colour, fully
// once its fog is the denser, in proportion to its density below that. A black host colour leaves the tint.
void Renderer::Impl::applyHostFog(AtmosphereArgs& args) const {
  const float visibilityKm = m_inputs.hostFogVisibilityWorldUnits / hazeWorldUnitsPerKm();
  if (!(visibilityKm > 0.0f) || !std::isfinite(visibilityKm)) {
    return;
  }
  const float host = 3.912f / visibilityKm;
  const float own = args.fogExtinctionPerKm;
  const float share = host >= own ? 1.0f : host / own;
  args.fogExtinctionPerKm = std::max(own, host);
  const Vector3 c = m_inputs.hostFogColor;
  const float peak = std::max(std::max(c.x, c.y), c.z);
  if (peak > 1e-4f && std::isfinite(peak)) {
    const auto tint = [&](float own, float host) {
      return std::min(std::max(own + (std::min(std::max(host / peak, 0.0f), 1.0f) - own) * share, 0.0f), 1.0f);
    };
    args.fogTintR = tint(args.fogTintR, c.x);
    args.fogTintG = tint(args.fogTintG, c.y);
    args.fogTintB = tint(args.fogTintB, c.z);
  }
}

AtmosphereArgs Renderer::Impl::getCloudArgs() const {
  AtmosphereArgs args = getAtmosphereArgs();
  if (m_cloudKeyLight != 0u) {
    const MoonParams& m = args.moons[m_cloudKeyLight - 1u];
    args.sunDirection = m.direction;
    args.sunIlluminance = m.illuminance;
    args.sunAngularRadius = 0.2605f * kDegreesToRadians;
  }
  return args;
}

namespace {
  // A night sky asset's header: a 4-character magic, a version, then format-specific words.
  bool nightSkyHeader(const void* data, size_t size, const char* magic, uint32_t words, uint32_t* out) {
    if (data == nullptr || size < 8 + 4 * words || std::memcmp(data, magic, 4) != 0) {
      return false;
    }
    uint32_t version = 0;
    std::memcpy(&version, static_cast<const uint8_t*>(data) + 4, 4);
    std::memcpy(out, static_cast<const uint8_t*>(data) + 8, 4 * words);
    return version == 1u;
  }
  std::vector<uint8_t> bytesOf(const void* data, size_t offset, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data) + offset;
    return std::vector<uint8_t>(p, p + size);
  }
}

namespace {
  struct MoonMap { uint32_t width, height; const uint8_t* texels; bool ownColor; };

  // Must match kMoonAlbedoRange in atmosphere_sky.slangh and tools/build_nightsky_assets.py.
  constexpr float kMoonAlbedoRange = 3.5f;

  // The moon atlas: every map resampled (bilinear) to one power-of-two 2:1 band, the first map's
  // size or below, stacked top to bottom. Each band's colour is scaled so its near side (longitude
  // -90..90, weighted as a full disk shows it) averages 1 / kMoonAlbedoRange: the moon's measured
  // brightness and colour stay in its light, and a map, the real one or a game's, only says where
  // its surface is brighter or darker. A map with ownColor is scaled by its luminance instead, so its
  // disc keeps the map's average color. The alpha (height) is kept. Mips are box-filtered within each
  // band so no band bleeds into the next.
  void buildMoonAtlas(Renderer::Impl::NightSkyData& d, const MoonMap* maps, size_t count) {
    uint32_t bandHeight = 1;
    while (bandHeight * 4 <= maps[0].width) bandHeight *= 2;
    const uint32_t width = bandHeight * 2;
    std::vector<float> level(size_t(width) * bandHeight * count * 4);
    for (size_t l = 0; l < count; ++l) {
      const MoonMap& m = maps[l];
      float* band = &level[l * width * bandHeight * 4];
      auto texel = [&](int x, int y, int c) {
        x = ((x % int(m.width)) + int(m.width)) % int(m.width);
        y = std::min(std::max(y, 0), int(m.height) - 1);
        return float(m.texels[(size_t(y) * m.width + x) * 4 + c]) * (1.0f / 255.0f);
      };
      double sum[3] = {}, weightSum = 0.0;
      for (uint32_t y = 0; y < bandHeight; ++y) {
        const float sy = (float(y) + 0.5f) * float(m.height) / float(bandHeight) - 0.5f;
        const int y0 = int(std::floor(sy));
        const float fy = sy - float(y0);
        const double lat = (0.5 - (y + 0.5) / bandHeight) * kPi;
        for (uint32_t x = 0; x < width; ++x) {
          const float sx = (float(x) + 0.5f) * float(m.width) / float(width) - 0.5f;
          const int x0 = int(std::floor(sx));
          const float fx = sx - float(x0);
          float* out = &band[(size_t(y) * width + x) * 4];
          for (int c = 0; c < 4; ++c) {
            out[c] = (texel(x0, y0, c) * (1.0f - fx) + texel(x0 + 1, y0, c) * fx) * (1.0f - fy)
                   + (texel(x0, y0 + 1, c) * (1.0f - fx) + texel(x0 + 1, y0 + 1, c) * fx) * fy;
          }
          const double lon = ((x + 0.5) / width - 0.5) * 2.0 * kPi;
          if (std::abs(lon) < 0.5 * kPi) {
            const double weight = std::cos(lat) * std::cos(lat) * std::cos(lon);
            for (int c = 0; c < 3; ++c) sum[c] += out[c] * weight;
            weightSum += weight;
          }
        }
      }
      if (m.ownColor) {
        sum[0] = sum[1] = sum[2] = 0.2126 * sum[0] + 0.7152 * sum[1] + 0.0722 * sum[2];
      }
      for (int c = 0; c < 3; ++c) {
        const float scale = sum[c] > 0.0 ? float(weightSum / (sum[c] * kMoonAlbedoRange)) : 0.0f;
        for (size_t t = 0; t < size_t(width) * bandHeight; ++t) band[t * 4 + c] *= scale;
      }
    }

    d.moonWidth = width;
    d.moonHeight = bandHeight * uint32_t(count);
    d.moonMips.clear();
    uint32_t w = width, h = bandHeight * uint32_t(count);
    for (;;) {
      std::vector<uint8_t> bytes(level.size());
      for (size_t i = 0; i < level.size(); ++i) {
        bytes[i] = uint8_t(std::min(std::max(level[i], 0.0f), 1.0f) * 255.0f + 0.5f);
      }
      d.moonMips.push_back(std::move(bytes));
      if (h / uint32_t(count) <= 1u) break;
      const uint32_t nw = w / 2, nh = h / 2;  // band heights halve exactly (powers of two)
      std::vector<float> next(size_t(nw) * nh * 4);
      for (uint32_t y = 0; y < nh; ++y)
        for (uint32_t x = 0; x < nw; ++x)
          for (int c = 0; c < 4; ++c) {
            const float* r0 = &level[(size_t(2 * y) * w + 2 * x) * 4 + c];
            const float* r1 = r0 + size_t(w) * 4;
            next[(size_t(y) * nw + x) * 4 + c] = 0.25f * (r0[0] + r0[4] + r1[0] + r1[4]);
          }
      level.swap(next);
      w = nw;
      h = nh;
    }
  }
}

bool Renderer::Impl::setNightSkyAssets(const NightSkyAssets& assets) {
  NightSkyData d;
  bool ok = true;
  uint32_t w[3] = {};
  if (assets.stars != nullptr) {
    // starCount, cellsPerFace, recordCount; then the cell offsets and the 32-byte records.
    if (nightSkyHeader(assets.stars, assets.starsSize, "NSTR", 3, w) && w[1] > 0) {
      const size_t cells = (6u * size_t(w[1]) * w[1] + 1u) * 4u;
      const size_t records = size_t(w[2]) * 32u;
      if (assets.starsSize >= 20 + cells + records) {
        d.cellsPerFace = w[1];
        d.starCells = bytesOf(assets.stars, 20, cells);
        d.starRecords = bytesOf(assets.stars, 20 + cells, records);
      } else ok = false;
    } else ok = false;
  }
  if (assets.milkyWay != nullptr) {
    if (nightSkyHeader(assets.milkyWay, assets.milkyWaySize, "NMWY", 2, w)
        && assets.milkyWaySize >= 16 + size_t(w[0]) * w[1] * 4u) {
      d.milkyWayWidth = w[0];
      d.milkyWayHeight = w[1];
      d.milkyWay = bytesOf(assets.milkyWay, 16, size_t(w[0]) * w[1] * 4u);
    } else ok = false;
  }
  if (assets.starlightLow != nullptr) {
    if (nightSkyHeader(assets.starlightLow, assets.starlightLowSize, "NSLO", 2, w)
        && assets.starlightLowSize >= 16 + size_t(w[0]) * w[1] * 8u) {
      d.lowWidth = w[0];
      d.lowHeight = w[1];
      d.starlightLow = bytesOf(assets.starlightLow, 16, size_t(w[0]) * w[1] * 8u);
    } else ok = false;
  }
  // The moon maps: the Moon's, then any game moon's own, each a band of one atlas.
  {
    using Map = MoonMap;
    auto parse = [&](const void* data, size_t size, Map& map) {
      uint32_t h[2] = {};
      if (data == nullptr) return false;
      if (nightSkyHeader(data, size, "NMON", 2, h) && h[0] >= 2 && h[1] >= 1 && size >= 16 + size_t(h[0]) * h[1] * 4u) {
        map = { h[0], h[1], static_cast<const uint8_t*>(data) + 16, false };
        return true;
      }
      ok = false;
      return false;
    };
    std::vector<Map> maps;
    Map map {};
    if (parse(assets.moon, assets.moonSize, map)) {
      maps.push_back(map);
      d.moonLayers[0] = 0;
    }
    for (uint32_t i = 0; i < kMaxMoons; ++i) {
      d.moonLayers[1 + i] = d.moonLayers[0];
      if (parse(assets.gameMoons[i], assets.gameMoonSizes[i], map)) {
        d.moonLayers[1 + i] = int32_t(maps.size());
        map.ownColor = assets.gameMoonOwnColor[i];
        maps.push_back(map);
      }
    }
    if (!maps.empty()) {
      buildMoonAtlas(d, maps.data(), maps.size());
    }
  }
  if (!ok) {
    logWarn("[NUMOS] setNightSkyAssets: some night sky data did not parse (wrong file or version); "
            "regenerate with tools/build_nightsky_assets.py");
  }
  d.generation = m_nightSky.generation + 1;
  m_nightSky = std::move(d);
  return ok;
}

// Streams the night sky data to the GPU, at most a few MB per frame so a host's per-frame staging
// stays small: buffers in chunks, then the two textures (one per frame).
void Renderer::Impl::uploadNightSky(PassRecorder& rec) {
  NightSkyData& d = m_nightSky;
  if (d.generation == 0 || d.uploadedGeneration == d.generation) {
    return;
  }
  IGpu& gpu = rec.gpu();
  if (d.uploadingGeneration != d.generation) {
    d.uploadingGeneration = d.generation;
    d.cursor = 0;
    auto buffer = [&](Buffer& slot, const char* name, size_t size) {
      if (size > 0) replaceBuffer(rec, slot, createBuffer(rec, name, BufferUsage::Structured, size));
    };
    buffer(m_nightSkyStarCells, "NUMOS Night Sky Star Cells", d.starCells.size());
    buffer(m_nightSkyStarRecords, "NUMOS Night Sky Stars", d.starRecords.size());
    buffer(m_nightSkyMilkyWay, "NUMOS Night Sky Milky Way", d.milkyWay.size());
    if (!d.starlightLow.empty()) {
      replaceTexture(rec, m_nightSkyStarlightLow, createTexture(rec, "NUMOS Night Sky Starlight", TextureType::Tex2D,
                                                                Format::RGBA16Float, d.lowWidth, d.lowHeight, 1, 1));
    }
    if (!d.moonMips.empty()) {
      replaceTexture(rec, m_nightSkyMoon, createTexture(rec, "NUMOS Night Sky Moon", TextureType::Tex2D,
                                                        Format::RGBA8Unorm, d.moonWidth, d.moonHeight, 1,
                                                        uint32_t(d.moonMips.size())));
    }
  }

  // One running cursor over [cells | records | milky way | low texture | moon mips].
  constexpr size_t kBudget = size_t(5) << 19;  // 2.5 MB per frame
  constexpr size_t kChunk = size_t(1) << 20;
  size_t budget = kBudget;
  struct Piece { const std::vector<uint8_t>* bytes; Buffer* buffer; Texture* texture; uint32_t mip; };
  std::vector<Piece> pieces = {
    { &d.starCells, &m_nightSkyStarCells, nullptr, 0 }, { &d.starRecords, &m_nightSkyStarRecords, nullptr, 0 },
    { &d.milkyWay, &m_nightSkyMilkyWay, nullptr, 0 }, { &d.starlightLow, nullptr, &m_nightSkyStarlightLow, 0 } };
  for (uint32_t mip = 0; mip < uint32_t(d.moonMips.size()); ++mip) {
    pieces.push_back({ &d.moonMips[mip], nullptr, &m_nightSkyMoon, mip });
  }
  size_t base = 0;
  for (const Piece& p : pieces) {
    const size_t size = p.bytes->size();
    while (d.cursor < base + size && budget > 0) {
      const size_t at = d.cursor - base;
      if (p.texture != nullptr) {
        if (budget < size && budget != kBudget) {
          return;  // a texture goes up whole: wait for a fresh frame's budget
        }
        gpu.uploadTexture(p.texture->handle, p.mip, p.bytes->data(), size);
        d.cursor = base + size;
        budget = budget > size ? budget - size : 0;
      } else {
        const size_t n = std::min({ kChunk, budget, size - at });
        gpu.updateBuffer(p.buffer->handle, at, n, p.bytes->data() + at);
        d.cursor += n;
        budget -= n;
      }
    }
    base += size;
    if (d.cursor < base) {
      return;
    }
  }
  d.uploadedGeneration = d.generation;
}

// Pre-exposure for the frame (rtx.atmosphere.radianceAutoScale). The night sky is ~1e-8 of the day
// sky, below the smallest fp16 value, so every 16-bit target NUMOS writes (sky-view LUT, cloud RT,
// dome LUT) would flush it. All light sources are multiplied by R = 2^n chosen so the brightest sky
// lands near daylight levels; outputs are physical x R. n = 0 whenever the sun is up, so daylight is
// unchanged, and R moves in whole powers of two so nothing rounds. Brightening steps down at once
// (overflow), darkening steps up a level late (no flicker on a boundary).
namespace {
  // The lightning glow at the strike's core per unit of flash intensity (evalLightningFlash: N / c^2,
  // the shader's kFlashEnergyNorm / kFlashCoreSoftKm2), per km^2: its brightest radiance.
  constexpr float kLightningCoreGlowPerKm2 = 0.2276f / 0.25f;
}

void Renderer::Impl::updateRadianceScale() {
  m_prevRadianceScale = m_radianceScale;
  int32_t target = 0;
  {
    float sunElevationDeg, sunAzimuthDeg;
    resolveSunAngles(sunElevationDeg, sunAzimuthDeg);

    // The natural night sky (airglow, zodiacal light, starlight) relative to the reference sun's
    // daylight, and the starlight's share of it: ~80 of the ~390 S10 the sky above averages
    // (getAtmosphereArgs). The night sky and the moons are lit by the reference sun; nightRatio puts
    // them relative to this sun's daylight.
    const float twilight = relativeSkyLuminance(sunElevationDeg);
    const float nightRatio = nightSunRatio();
    const float nightSkyRelative = 6e-8f * nightRatio;
    constexpr float kStarlightShare = 0.2f;
    float moon = 0.0f;
    for (uint32_t i = 0; i < MAX_MOONS; ++i) {
      const MoonParams& m = m_moons[i];
      if (m.enabled < 0.5f) {
        continue;
      }
      const float fraction = 0.2126f * m.illuminance.x + 0.7152f * m.illuminance.y + 0.0722f * m.illuminance.z;
      moon += fraction * nightRatio
            * relativeSkyLuminance(std::asin(std::min(std::max(m.direction.y, -1.0f), 1.0f)) / kDegreesToRadians);
    }
    const float night = nightSkyRelative + moon;
    // Night gain (night_gain.h): the natural night light x the night gains, faded in through twilight.
    // Everything keyed to the sky's level below (this pre-exposure, where a lightning flash ends) sees the
    // gained sky: the stars and the moonlight with their own gains, but not the moon discs, which light
    // nothing.
    m_nightGains = nightGainsInForce(twilight, night, m_settings.nightGainStops, m_settings.starGainStops,
                                     m_settings.moonlightGainStops, m_settings.moonDiscGainStops);
    const bool oneGain = m_nightGains.stars == m_nightGains.night && m_nightGains.moonlight == m_nightGains.night;
    const float gainedNight = oneGain ? night * m_nightGains.night
      : nightSkyRelative * ((1.0f - kStarlightShare) * m_nightGains.night + kStarlightShare * m_nightGains.stars)
        + moon * m_nightGains.moonlight;
    float relative = twilight + gainedNight;
    m_skyRelativeLuminance = relative;  // also where a lightning flash ends (advanceLightning)
    if (!m_settings.radianceAutoScale) {
      relative = 1.0f;
    }
    // A lightning flash outshines a night sky ~1e8 times, and at the night's scale its glow would
    // overflow the 16-bit targets. While a flash lasts the scale keeps its peak (the glow at the
    // strike's core at full envelope) at or below kFlashPreExposed, so it steps down once at the
    // strike and back up once after, not with every flicker.
    if (m_settings.radianceAutoScale && m_settings.lightningEnable && m_lightningEnvelope > 0.0f) {
      constexpr float kFlashPreExposed = 256.0f;    // 1/256 of fp16's range: room for the scene light
      relative += lightningIntensityKm2() * kLightningCoreGlowPerKm2 / kFlashPreExposed;
    }
    target = std::min(std::max(int32_t(std::floor(std::log2(1.0f / relative))), 0), 40);
  }
  if (target < m_radianceScaleLog2 || target >= m_radianceScaleLog2 + 2) {
    m_radianceScaleLog2 = target < m_radianceScaleLog2 ? target : target - 1;
  }
  m_radianceScale = std::ldexp(1.0f, m_radianceScaleLog2);
}

// Game units per real metre: what the game's unit actually measures, with no artistic scaling.
// Inherited from the host (Remix: 100 * rtx.sceneScale) when unset. Deprecated-option migrations
// live in numos::migrateDeprecated (src/settings.cpp).
float Renderer::Impl::resolveUnitsPerMeter() const {
  const float configured = m_settings.unitsPerMeter;
  if (configured > 0.0f) {
    return configured;
  }
  // Host fallback (Remix: 100 * rtx.sceneScale), floored like 100 * max(sceneScale, 1e-5).
  return std::max(m_inputs.hostUnitsPerMeter, 100.0f * 1e-5f);
}

// Game units per NUMOS kilometre: the one conversion between the host's world and NUMOS's
// (docs/DESIGN.md "Units and scale"). It is the measurement times the one artistic choice,
// rtx.atmosphere.worldScale. Inside NUMOS everything (planet, atmosphere, clouds, wind, haze, fog,
// lightning, LUTs, march steps, shadow maps) runs at full scale in its own kilometres; every position
// and length that crosses to or from the game converts with this figure (args.worldUnitsPerKm in
// the shaders, through numosWorldToKm and friends), and nothing else converts. A scaled NUMOS is
// therefore the full-scale one shrunk.
float Renderer::Impl::worldUnitsPerKm() const {
  const float scale = std::min(std::max(m_settings.worldScale, 0.001f), 1000.0f);
  return std::max(1000.0f * resolveUnitsPerMeter() * scale, 1e-3f);
}

// Game units per haze kilometre: the aerial perspective's conversion, the measurement times
// rtx.atmosphere.hazeWorldScale. The haze, the height fog, the froxel grid and local-light glow
// convert with it (args.apWorldUnitsPerKm, numosWorldToAirKm in the shaders), so terrain is hazed
// for its own distance while World Scale sizes the clouds and the sky.
float Renderer::Impl::hazeWorldUnitsPerKm() const {
  const float scale = std::min(std::max(m_settings.hazeWorldScale, 0.001f), 1000.0f);
  return std::max(1000.0f * resolveUnitsPerMeter() * scale, 1e-3f);
}

namespace {
  Vector3 fhGrazingTransmittance(const AtmosphereArgs& a, float tangentHeightKm);

  // worldToAtmosphereYUp of atmosphere_common.slangh in double precision, for the rolling fog's positions.
  void hazeRollAxes(const Vector3& v, bool isZUp, bool flipUpAxis, double out[3]) {
    out[0] = v.x;
    out[1] = isZUp ? v.z : v.y;
    out[2] = isZUp ? v.y : v.z;
    if (flipUpAxis) {
      out[1] = -out[1];
    }
  }
}

AtmosphereArgs Renderer::Impl::getAtmosphereArgs() const {
  AtmosphereArgs args = {};

  // The time cycle, when enabled, owns the sun direction, including over API pushes to sunElevation
  // and sunRotation: a game with its own cycle would not enable it.
  float sunElevationDeg, sunAzimuthDeg;
  resolveSunAngles(sunElevationDeg, sunAzimuthDeg);

  float azimuthRad   = sunAzimuthDeg   * kDegreesToRadians;
  float elevationRad = sunElevationDeg * kDegreesToRadians;
  args.sunDirection.x = std::cos(elevationRad) * std::sin(azimuthRad);
  args.sunDirection.y = std::sin(elevationRad);
  args.sunDirection.z = std::cos(elevationRad) * std::cos(azimuthRad);

  args.planetRadius = m_settings.planetRadius;
  args.atmosphereThickness = m_settings.atmosphereThickness;
  args.sunIlluminance = m_settings.sunIlluminance * m_settings.sunIntensity;

  // Scattering coefficients: base spectrum x tint x density.
  float airDensity = m_settings.airDensity;
  args.rayleighScattering = m_settings.rayleighScattering * m_settings.airTint * airDensity;

  float aerosolDensity = m_settings.aerosolDensity;
  args.mieScattering = m_settings.mieScattering * m_settings.aerosolTint * aerosolDensity;

  // Aerosols both scatter and absorb, so Mie extinction needs the absorption term too, with the
  // same density multiplier as the scattering.
  args.mieAbsorption = m_settings.mieAbsorption * m_settings.aerosolTint * aerosolDensity;

  args.mieAnisotropy = m_settings.mieAnisotropy;

  // sunSize is the disk's diameter in degrees.
  float sunSizeRad = m_settings.sunSize * kDegreesToRadians;
  args.sunAngularRadius = sunSizeRad * 0.5f;

  float ozoneDensity = m_settings.ozoneDensity;
  args.ozoneAbsorption = m_settings.ozoneAbsorption * ozoneDensity;

  args.ozoneLayerAltitude = m_settings.ozoneLayerAltitude;
  args.ozoneLayerWidth = m_settings.ozoneLayerWidth;

  // Multiscattering blend: 0 = artistic (analytical inline), 1 = physical (LUT hemisphere).
  args.multiScatterPhysicalStrength = m_settings.multiScatterPhysicalStrength;


  // Diffuse-indirect sky radiance multiplier. evalSkyRadiance applies it after the LUT sample, so
  // no bake reads it and normalizeForSkyLutCache keeps it out of the cache key.
  args.skyIndirectRadianceScale = std::max(m_settings.skyIndirectRadianceScale, 0.0f);

  args.transmittanceLutWidth = kTransmittanceLutWidth;
  args.transmittanceLutHeight = kTransmittanceLutHeight;
  args.multiscatteringLutSize = kMultiscatteringLutSize;
  args.skyViewLutWidth = kSkyViewLutWidth;
  args.skyViewLutHeight = kSkyViewLutHeight;

  args.atmosphereRadius = args.planetRadius + args.atmosphereThickness;
  args.rayleighScaleHeight = kRayleighScaleHeight;
  args.mieScaleHeight = kMieScaleHeight;

  // ----- Night sky (lib/night_sky.slangh) -----
  // Bit 3: the sky is dark enough for starlight to register (the sun's sky under ~3% of daylight,
  // sun below ~-3.4 deg); before that even Sirius is far below the sky's display precision.
  args.nightSkyFlags = (nightSkyStarsReady() ? 1u : 0u) | (m_settings.nightSkyStars ? 2u : 0u)
                     | (nightSkyMoonReady() ? 4u : 0u)
                     | (relativeSkyLuminance(sunElevationDeg) < 0.03f ? 8u : 0u);
  args.starCellsPerFace = m_nightSky.cellsPerFace;
  args.milkyWayWidth = m_nightSky.milkyWayWidth;
  args.milkyWayHeight = m_nightSky.milkyWayHeight;
  args.starScintillation = std::max(m_settings.starScintillation, 0.0f);
  // The natural glow of the night sky, in S10 (one 10th-magnitude star per square degree) of
  // V-band light: 1 S10 = 10^(-0.4 (10 + 26.74)) / (pi/180)^2 = 6.61e-12 of the sun's illuminance
  // per steradian. Typical dark-site values at solar-cycle mean (Leinert et al. 1998): airglow is
  // 130 S10 at the zenith (~22.2 V mag/arcsec^2) from a layer ~85-100 km up, coloured as the CIE
  // colour of its spectrum (557.7 nm OI, Na D, 630/636 nm OI, OH lines and the pseudo-continuum;
  // Broadfoot & Kendall 1968) in linear sRGB at unit luminance. Zodiacal light comes from the
  // Leinert table (zodiacal_light_table.slangh), solar coloured. The air below sees the sky above
  // averaged over the hemisphere: van Rhijn-weighted airglow (1.258 x zenith for a 92 km layer),
  // ~150 S10 of zodiacal light and ~80 S10 of starlight. With the stars and extinction that gives
  // ~21.9 V mag/arcsec^2 at the zenith. starInScatter is the starlight's part of the in-scatter, which
  // takes the star gain below.
  // All of it is a fraction of the reference sun (nightSkyIlluminance), so the sun's settings leave it alone.
  vec3 starInScatter(0.0f, 0.0f, 0.0f);
  {
    const Vector3 ref = referenceSunIlluminance();
    args.nightSkyIlluminance = vec3(ref.x, ref.y, ref.z);
  }
  if ((args.nightSkyFlags & 8u) != 0u) {
    constexpr float kS10 = 6.61e-12f;
    constexpr float kAirglowZenithS10 = 130.0f;
    const vec3 kAirglowColour(1.277f, 0.972f, 0.463f);
    const float sunLuminance = 0.2126f * args.nightSkyIlluminance.x + 0.7152f * args.nightSkyIlluminance.y
                             + 0.0722f * args.nightSkyIlluminance.z;
    args.airglowAltitudeKm = 92.0f;
    args.airglowThicknessKm = 12.0f;
    const vec3 airglowZenith = kAirglowColour * (sunLuminance * kAirglowZenithS10 * kS10);
    args.airglowEmission = airglowZenith * (1.0f / args.airglowThicknessKm);
    args.zodiacalLightScale = kS10;
    const float aboveS10 = 0.5f * (150.0f + ((args.nightSkyFlags & 3u) == 3u ? 80.0f : 0.0f));
    args.nightGlowInScatter = airglowZenith * 1.258f + args.nightSkyIlluminance * (aboveS10 * kS10);
    if ((args.nightSkyFlags & 3u) == 3u) {
      starInScatter = args.nightSkyIlluminance * (0.5f * 80.0f * kS10);
    }
  }
  {
    // A pixel's angular size at the screen centre: 2 tan(fovY / 2) / height.
    const float tanHalfFovY = std::abs(m_inputs.projectionToView[5]);
    args.skyPixelAngle = m_inputs.renderHeight > 0u && tanHalfFovY > 0.0f
                       ? 2.0f * tanHalfFovY / float(m_inputs.renderHeight) : 1e-3f;
  }

  // Animation clock for the stars' scintillation: the frames' own time (FrameInputs::deltaSeconds),
  // so it pauses with the host and repeats run to run. Wrapped to keep float precision; the jump
  // once every ~68 minutes is one frame of different twinkle.
  args.timeSeconds = float(std::fmod(m_animationSeconds, 4096.0));
  // Sample cap for the adaptive view march.
  args.cloudViewSamplesMax         = static_cast<float>(m_settings.cloudViewSamplesMax);

  // ----- Night sky geometry (updateCelestial) -----
  args.celestialToLocalX = m_celestialFrame.x;
  args.celestialToLocalY = m_celestialFrame.y;
  args.celestialToLocalZ = m_celestialFrame.z;
  args.eclipticPoleLocal = m_eclipticPoleLocal;
  // In the Earth's shadow a moon still gets the sunlight the Earth's air refracts into it: the red
  // of a total eclipse. The rays that reach the umbra graze the limb ~12 km up (lower ones meet
  // clouds and ground) and cross the air twice; the ring of air they pass through, spread over the
  // umbra, gives ~5e-5 of the sunlight before extinction, which puts a typical total eclipse at
  // ~1.5e-5 of the full moon (magnitude ~ -0.5) and copper red (Danjon L ~ 2). With the atmosphere
  // as configured, so a dustier sky darkens it the way volcanic years do.
  Vector3 umbralTransmittance(0.0f, 0.0f, 0.0f);
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    if (m_moonUmbra[i].x + m_moonUmbra[i].y + m_moonUmbra[i].z > 0.0f) {
      umbralTransmittance = fhGrazingTransmittance(args, 12.0f) * 5e-5f;
      break;
    }
  }
  // The moons are lit by the reference sun (referenceSunIlluminance), like the rest of the night sky.
  const Vector3 moonSun = referenceSunIlluminance();
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    args.moons[i] = m_moons[i];
    // A fraction of the reference sun's illuminance until here.
    const Vector3 fraction = m_moons[i].illuminance + m_moonUmbra[i] * umbralTransmittance;
    args.moons[i].illuminance = vec3(fraction.x * moonSun.x, fraction.y * moonSun.y, fraction.z * moonSun.z);
  }
  args.moonSkyLightMask = m_moonSkyLightMask;
  args.cloudKeyLight = m_cloudKeyLight;
  // Debug gate read in atmosphere_sky.slangh: bit 1 replaces sky-miss shading with a flat sky.
  args.debugSkyBisectFlags             = (m_settings.debugEnableSkyMissShading ? 0u : 2u);
  // Hex de-tiling of the cloud noise.
  args.cloudHexTilingEnable            = m_settings.cloudHexTilingEnable ? 1.0f : 0.0f;

  {
    args.cloudColor = m_settings.cloudColor;
    args.cloudDensity = m_settings.cloudDensity;
    args.cloudAltitude = m_settings.cloudBaseHeightMeters * 0.001f;
    args.cloudEnabled = m_settings.cloudEnabled ? 1.0f : 0.0f;

    // Wind advection and field evolution are integrated once per frame by advanceCloudMotion()
    // (offset += velocity * dt). Integrating, rather than speed * time, keeps the accumulated field
    // in place when the weather changes the wind speed or direction.
    args.cloudWindOffset.x     = m_cloudAdvectOffset.x;
    args.cloudWindOffset.y     = m_cloudAdvectOffset.y;
    args.cloudWindStepXKm      = m_cloudAdvectStep.x;
    args.cloudWindStepZKm      = m_cloudAdvectStep.y;
    args.cloudEvolutionOffsetX = m_cloudEvolutionOffset.x;
    args.cloudEvolutionOffsetY = m_cloudEvolutionOffset.y;

    args.cloudShadowStrength = m_settings.cloudShadowStrength;

    // Lightning flash state. The scheduler (advanceLightning, once per frame) owns the envelope and
    // the strike position. lightningFlashIntensity is the flash's luminous intensity this frame
    // (lightningIntensityKm2 x envelope; x radianceScale below), the one source the cloud glow, the
    // haze and the scene light all derive from; the colour carries only the hue.
    args.lightningStrikePosKm    = m_lightningStrikePosKm;
    args.lightningEnvelope       = m_lightningEnvelope;
    args.lightningEnvelopePrevious = m_lightningEnvelopePrevious;
    args.lightningFlashIntensity = m_lightningEnvelope * lightningIntensityKm2();
    args.lightningColor          = lightningHue();
  }

  {
    args.cloudThickness = m_settings.cloudDepthMeters * 0.001f;
    args.cloudLayer2TypeSpread = m_settings.cloudLayer2TypeSpread;
    args.cloudViewSamples = m_settings.cloudViewSamples;
    args.cloudTypeMean = m_settings.cloudTypeMean;
    args.cloudTypeSpread = m_settings.cloudTypeSpread;
    args.cloudTypeNoiseScale = m_settings.cloudTypeNoiseScale;
    args.cloudCoverageMean = m_settings.cloudCoverageMean;
    args.cloudCoverageSpread = m_settings.cloudCoverageSpread;
    args.cloudCoverageNoiseScale = m_settings.cloudCoverageNoiseScale;
    // Nominal coverage the NVDF body SDF bakes at. Option 0 tracks the live weather coverage; the
    // published SDF stays in use while an amortized bake catches up. A nonzero option pins it.
    args.nvdfNominalCoverage = m_nvdfNominalCoverageValid
        ? m_nvdfPublishedNominalCoverage
        : computeCloudNvdfNominalCoverage(m_settings, args.cloudCoverageMean);
    // Nubis3 density model and SDF stepping.
    args.nvdfProfileDepthKm    = std::max(m_settings.nvdfProfileDepthKm, 0.05f);
    args.nvdfCoverageOffsetKm  = std::max(m_settings.nvdfCoverageOffsetKm, 0.0f);
    args.nubis3ErosionStrength = std::max(m_settings.nubis3ErosionStrength, 0.0f);
    args.nvdfStepScale           = std::min(std::max(m_settings.nvdfStepScale, 0.0f), 0.95f);
    // Disk aureoles (docs/night-sky.md, "Disk aureole"): the share of a droplet's extinction in its
    // diffraction peak, 1 - wD of the Jendersie & d'Eon 2023 fit (the reference path tracer's phase),
    // and the droplet diameter that sets the peak's width.
    {
      const float d = std::min(std::max(m_settings.cloudDropletDiameter, 5.0f), 50.0f);
      const float wD = std::exp(-0.599085f / (d - 0.641583f) - 0.665888f);
      args.cloudForwardPeakWeight = m_settings.cloudDiskAureole ? std::min(std::max(1.0f - wD, 0.0f), 0.95f) : 0.0f;
      args.cloudDropletDiameterUm = d;
    }
    // View march and secondary cloud LUT only; the voxel grids keep their full-path bake.
    args.nubis3JitterAnimateKm    = std::max(m_settings.nubis3JitterAnimateKm, 0.0f);
    // Floor of the sqrt-adaptive march step. It affects the view march and the secondary cloud LUT,
    // so it stays in the LUT cache keys like nvdfStepScale and cloudViewStepKm.
    args.nubis3AdaptiveStepKm    = std::min(std::max(m_settings.nubis3AdaptiveStepKm, 0.0f), 0.2f);
    args.cloudMultiScatterOctaves = m_settings.cloudMultiScatterOctaves;
    args.cloudLayer2NoiseSeed = m_settings.cloudLayer2NoiseSeed;
    args.cloudNoiseTileKm = m_settings.cloudNoiseTileKm;
    // Cloud occlusion share of the volumetric sky ambient (sampleSkyAmbientForVolume).
    args.cloudSkyAmbientCloudOcclusionStrength = m_settings.cloudSkyAmbientCloudOcclusionStrength;
    // Cloud cluster footprint for the placement map bake.
    args.cloudCellSizeKm = m_settings.cloudCellSizeKm;
  }

  // Nubis Cubed lighting (Schneider 2023), read by evalNubisCubedSampleCore.
  {
    args.cloudPhaseG1         = m_settings.cloudPhaseG1;
    args.cloudRenderFrameIdx  = m_cloudRenderFrameIdx;

    // Step target of the adaptive view march.
    args.cloudViewStepKm               = m_settings.cloudViewStepKm;
  }

  args.cloudColumnTopVariation = m_settings.cloudColumnTopVariation;
  args.cloudBodyBillowStrength = std::max(m_settings.cloudBodyBillowStrength, 0.0f);
  args.cloudBodyBillowSizeKm = std::max(m_settings.cloudBodyBillowSizeKm, 0.05f);
  args.cloudBodyBillowGain = std::min(std::max(m_settings.cloudBodyBillowGain, 0.0f), 1.0f);
  args.cloudCurlStrengthKm = std::max(m_settings.cloudCurlStrengthKm, 0.0f);
  args.cloudDiffuseSunStrength = std::min(std::max(m_settings.cloudDiffuseSunStrength, 0.0f), 1.0f);
  args.cloudSunOctaveA = std::min(std::max(m_settings.cloudSunOctaveA, 0.0f), 1.0f);
  args.cloudSunOctaveB = std::min(std::max(m_settings.cloudSunOctaveB, 0.0f), 1.0f);
  args.cloudSunOctaveC = std::min(std::max(m_settings.cloudSunOctaveC, 0.0f), 1.0f);
  args.cloudSunOctaveCount = std::min(std::max(m_settings.cloudSunOctaveCount, 1u), 8u);
  args.groundAlbedo = std::min(std::max(m_settings.groundAlbedo, 0.0f), 1.0f);
  args.fogNearFadeKm = std::max(m_settings.fogNearFadeMeters, 0.0f) * 0.001f;
  args.cloudColumnTopShape = m_settings.cloudColumnTopShape;
  args.cloudColumnBaseVariation = m_settings.cloudColumnBaseVariation;

  // Gates the primary-ray branch in evalSkyRadiance that composites the prerendered cloud RT; when
  // off, primary sky misses are cloudless.
  {
    // Also 0 while clouds are off. The screen pass would only write "no cloud" (zero radiance, full
    // transmittance, no entry depth), an exact identity for the composite, so the composite skips
    // the read and dispatchCloudScreenPass skips the pass.
    args.cloudRenderRTEnable = m_cloudCompositeActive ? 1u : 0u;
    // Secondary rays read the cloud LUT.
    args.cloudSecondaryLutEnable = m_settings.cloudSecondaryLutEnable ? 1u : 0u;
    // Screen pass flags: bit 17 temporal history valid, bit 18 quarter march or sparser, bit 19 its
    // cells are 4x4 (sixteenth), bit 21 the quarter march runs in separate passes, bit 22 the
    // empty-pixel skip, bit 23 the split quarter march keeps to the one-pass tiles (schedule 2),
    // bit 24 the march's early exit, bit 25 the lighting LOD by distance (both also read by the
    // reflection dome bake), bit 26 the smoothed lag-cap gradient, bit 27 the stable in-cloud
    // reprojection depth, bit 28 the soft history reset after a weather jump, bit 29 the cross-tile
    // gather of short-history pixels in the exact split quarter march. The half march sets bits 18 and 21
    // (a cell schedule in separate passes); its passes know their 2x1 cells from their variant. Bits 30 and 31 belong
    // to the tiles without cloud (prepareCloudScreenTiles).
    args.cloudScreenInterleave = (m_cloudTemporalHistoryValid ? (1u << 17u) : 0u)
      | (cloudQuarterMarchActive() || cloudHalfMarchActive() ? (1u << 18u) : 0u)
      | (cloudSixteenthMarchActive() ? (1u << 19u) : 0u)
      | (cloudQuarterSplitActive() || cloudHalfMarchActive() ? (1u << 21u) : 0u)
      | (cloudQuarterSplitValidation() ? (1u << 23u) : 0u)
      | (m_settings.cloudEmptyPixelSkip ? (1u << 22u) : 0u)
      | (m_settings.cloudMarchEarlyExit ? (1u << 24u) : 0u)
      | (m_settings.cloudLightingLodByDistance ? (1u << 25u) : 0u)
      | (m_settings.cloudTemporalSmoothLagGradient ? (1u << 26u) : 0u)
      | (m_settings.cloudTemporalStableDepth ? (1u << 27u) : 0u)
      | (m_cloudWeatherJumpFrames > 0u ? (1u << 28u) : 0u)
      | (m_settings.cloudCrossTileFillShortHistory ? (1u << 29u) : 0u);
    args.cloudTemporalInCloudMinFrames = float(std::clamp(m_settings.cloudTemporalInCloudMinFrames, 0, 64));
    args.cloudTemporalHistoryWeight = std::min(std::max(m_settings.cloudTemporalHistoryWeight, 0.0f), 0.98f);
    args.cloudTemporalStillSamples = float(std::clamp(m_settings.cloudTemporalStillSamples, 1, 1024));
    args.cloudReprojectDepthTolerance = std::max(m_settings.cloudHistoryDepthTolerance, 0.0f);
    // Lighting-bake interleave periods and phases.
    args.cloudDomeInterleave    = packCloudInterleave(m_cloudDomePeriodThisFrame, m_cloudRenderFrameIdx);
    args.cloudDomeInterleave   |= m_cloudDomeResetThisFrame ? (1u << 16u) : 0u;
    // Mode 1 is accepted but behaves like mode 0 (native resolution).
    args.cloudDetailLodBias   = m_settings.cloudDetailLodBias;
    args.cloudDetailLodEnable = m_settings.cloudDetailLodMode >= 2 ? 1u : 0u;

  }

  // The host boundary (docs/DESIGN.md "Units and scale"). worldUnitsPerKm (unitsPerMeter x
  // worldScale) converts clouds, sky and lightning through numosWorldToKm and friends;
  // apWorldUnitsPerKm (unitsPerMeter x hazeWorldScale) converts the haze, fog and local-light glow
  // through numosWorldToAirKm. cameraWorldPosYUpKm is the camera in the cloud frame
  // (cloudFrameCameraKm()): its height above the ground datum less the cloud field's vertical
  // offset. cameraAltitudeKm is the same height without that offset, since the sky, haze and fog
  // stand on the ground datum. Both are NUMOS kilometres.
  {
    args.cloudVoxelShadowsEnable  = m_settings.cloudVoxelShadowsEnable ? 1u : 0u;
    args.worldUnitsPerKm = worldUnitsPerKm();
    args.cloudColumnFeather = m_settings.cloudColumnFeather;
    args.cameraWorldPosYUpKm = cloudFrameCameraKm();
    args.cameraAltitudeKm = m_cameraWorldPosYUpKm.y - m_groundLevelYUpKm;
    args.apWorldUnitsPerKm = hazeWorldUnitsPerKm();
    args.apCameraAltitudeKm = args.cameraAltitudeKm * (args.worldUnitsPerKm / args.apWorldUnitsPerKm);
  }

  // Aerial perspective (docs/aerial-perspective-v2.md). Camera matrices are bound separately.
  {
    args.aerialPerspectiveMieAnisotropyMax =
      std::min(std::max(m_settings.aerialPerspectiveMieAnisotropyMax, -1.0f), 1.0f);
    args.isZUp = m_inputs.zUp ? 1u : 0u;
    args.flipUpAxis = m_settings.flipUpAxis ? 1u : 0u;
    args.cameraPosition = m_apCameraPosition;
    args.apFrameIndex = m_inputs.frameIndex;

    const ApGrid grid = apGrid();
    const bool active = m_settings.aerialPerspective && !m_inputs.hostSkyOverride;
    args.apFroxelSizeX = active ? grid.x : 0u;
    args.apFroxelSizeY = active ? grid.y : 0u;
    args.apFroxelSlices = active ? grid.z : 0u;
    args.apFroxelRange = grid.range;
    args.apFroxelLinearDepth = grid.linearDepth;
    args.apFroxelLogScale = grid.logScale;
    // Host input (Remix: froxelMaxDistanceMeters in world units while its volumetrics are on).
    args.apStartDistance = std::max(m_inputs.volumetricsHandoffWorldUnits, 0.0f);

    args.apFarSizeX = active ? kApFarSizeX : 0u;
    args.apFarSizeY = active ? kApFarSizeY : 0u;
    args.apFarSlices = active ? kApFarSlices : 0u;
    args.apFarLinearDepthKm = kApFarLinearDepthKm;
    args.apFarLogScale = std::log(1.0f + kApFarRangeKm / kApFarLinearDepthKm);

    // A missing TLAS demotes the lighting pass to its untraced variant; these flags then do nothing.
    args.apSceneShadow = m_settings.aerialPerspectiveSceneShadow ? 1u : 0u;
    args.apLocalLightShadows = m_settings.aerialPerspectiveLocalLightShadows ? 1u : 0u;
    args.apHistoryWeightMin = 1.0f / float(std::clamp(m_settings.aerialPerspectiveHistoryFrames, 1, 255));
    args.apSkyHistoryWeightMin = 1.0f / float(std::clamp(m_settings.aerialPerspectiveSkyHistoryFrames, 1, 255));
    args.apSkyFilterRadius = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveSkyFilterRadius, 0, 2));
    args.apHistoryReset = 0u;  // set per dispatch by dispatchAerialPerspective
    args.apDebugView = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveDebugView, 0, 11));

    // Height fog. Koschmieder: contrast falls to 2% at the visibility distance, sigma = ln(50) / V.
    args.fogExtinctionPerKm = m_settings.fogVisibilityMeters > 0.0f
      ? 3.912f / (m_settings.fogVisibilityMeters * 0.001f) : 0.0f;
    args.fogScaleHeightKm = std::max(m_settings.fogHeightFalloffMeters, 1.0f) * 0.001f;
    args.fogBaseAltitudeKm = m_settings.fogBaseHeightMeters * 0.001f;
    args.fogAlbedo = std::min(std::max(m_settings.fogAlbedo, 0.0f), 1.0f);
    args.fogAnisotropy = std::min(std::max(m_settings.fogAnisotropy, -0.95f), 0.95f);
    args.fogTintR = std::min(std::max(m_settings.fogTint.x, 0.0f), 1.0f);
    args.fogTintG = std::min(std::max(m_settings.fogTint.y, 0.0f), 1.0f);
    args.fogTintB = std::min(std::max(m_settings.fogTint.z, 0.0f), 1.0f);
    // The host's game fog (FrameInputs::hostFogVisibilityWorldUnits, v3 only): the fog is at least as dense at
    // its base, and its tint follows the denser of the two (applyHostFog). An interior's fog takes it below.
    const bool hazeV3Fog = active && m_settings.hazeMode != 0;
    if (hazeV3Fog) {
      applyHostFog(args);
    }
    args.apFarCarryVisibility = m_settings.aerialPerspectiveFarCarryVisibility && m_settings.aerialPerspectiveSceneShadow ? 1u : 0u;

    // Fog multiple scattering (docs/aerial-perspective-v2.md, 4.1). Deep in a fog layer of albedo w, light
    // scattered any number of times leaves like the diffuse reflectance of a semi-infinite isotropic medium,
    // R = (1 - s) / (1 + s) with s = sqrt(1 - w). The single scattering of the isotropic part gives w / (4 pi)
    // per unit of light, so the higher orders add g = 4 R / w - 1 times it. A thin layer keeps only the share
    // 1 - exp(-tau) of its scattered light inside, tau being the layer's vertical optical depth.
    const float fogTint[3] = { args.fogTintR, args.fogTintG, args.fogTintB };
    float fogMs[3] = { 0.0f, 0.0f, 0.0f };
    if (m_settings.fogMultipleScattering && args.fogExtinctionPerKm > 0.0f) {
      const float layer = 1.0f - std::exp(-args.fogExtinctionPerKm * args.fogScaleHeightKm);
      for (int c = 0; c < 3; ++c) {
        const float w = std::min(args.fogAlbedo * fogTint[c], 0.999f);
        if (w > 1e-4f) {
          const float s = std::sqrt(1.0f - w);
          const float reflectance = (1.0f - s) / (1.0f + s);
          fogMs[c] = std::max(4.0f * reflectance / w - 1.0f, 0.0f) * layer;
        }
      }
    }
    args.fogMultiScatterR = fogMs[0];
    args.fogMultiScatterG = fogMs[1];
    args.fogMultiScatterB = fogMs[2];

    // Local lights. The count is the single gate on the whole path; buildAerialPerspectiveLights
    // owns it and runs before every consumer of these args.
    const bool localLightsActive = active && m_settings.aerialPerspectiveLocalLights && m_apLightCount > 0u;
    args.apLocalLightCount = localLightsActive ? m_apLightCount : 0u;
    args.apLocalLightTilesX = (grid.x + AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE - 1u) / AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE;
    args.apLocalLightTilesY = (grid.y + AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE - 1u) / AERIAL_PERSPECTIVE_LIGHT_TILE_SIZE;
    args.apLocalLightIntensity = std::max(m_settings.aerialPerspectiveLocalLightIntensity, 0.0f);
    args.apLocalLightTileMaxCount = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveLocalLightTileMaxCount, 1,
      static_cast<int>(AERIAL_PERSPECTIVE_MAX_LIGHTS_PER_TILE)));
    args.apUpsampleDepthTolerance = std::clamp(m_settings.aerialPerspectiveUpsampleDepthTolerance, 0.0f, 1.0f);
    args.apHostLightInjection = active && m_inputs.hostLocalLightInjection ? 1u : 0u;

    // Haze v3 (lib/haze_v3.slangh). One phase function near and far, so the far LUT's Mie lobe is not
    // clamped either. Until the measured ground is repaired, the fog stands on the ground under the
    // player's feet: the camera's height less the eye height.
    args.apHazeMode = active ? static_cast<uint32_t>(std::clamp(m_settings.hazeMode, 0, 2)) : 0u;
    args.hazeTestMedium = static_cast<uint32_t>(std::clamp(m_settings.hazeTestMedium, 0, 3));
    args.hazeTestEmissionPerKm = std::max(m_settings.hazeTestEmission, 0.0f);
    args.hazeRefFrame = 0u;  // set per dispatch by dispatchHazeV3
    args.hazeRefShadows = m_settings.hazeReferenceShadows ? 1u : 0u;
    args.hazeRefMaxBounces = static_cast<uint32_t>(std::clamp(m_settings.hazeReferenceMaxBounces, 1, 64));
    args.hazeRefSteps = static_cast<uint32_t>(std::clamp(m_settings.hazeReferenceSteps, 4, 256));
    // Reference Lights grades v3 against the reference one light at a time, so it acts in Reference mode only.
    args.hazeRefLights = args.apHazeMode == 2u ? static_cast<uint32_t>(std::clamp(m_settings.hazeReferenceLights, 0, 2)) : 0u;
    // Local lights (lib/haze_v3_lights.slangh). The legacy lighting pass keeps 16 lights per cluster.
    const bool hazeV3 = args.apHazeMode != 0u;
    args.apLightClusterCap = hazeV3 ? AERIAL_PERSPECTIVE_MAX_LIGHTS_PER_CLUSTER : 16u;
    args.hazeGlowTileCap = hazeV3 ? static_cast<uint32_t>(std::clamp(m_settings.hazeGlowTileMaxCount, 0, 64)) : 0u;
    args.hazeLightTaps = m_settings.qualityLevel <= 0 ? 3u : 2u;
    // The window is at least as wide on screen as at the default froxel size. In froxel widths alone it shrank
    // with smaller froxels, and the hand-over to the froxels showed as a ring close around the lamp.
    constexpr float kGlowWindowReferencePixels = 8.0f;
    const float froxelPixels = static_cast<float>(apGrid().sizePixels);
    args.hazeGlowWindowFroxels = std::clamp(m_settings.hazeGlowWindowFroxels, 1.5f, 8.0f)
                               * std::max(kGlowWindowReferencePixels / froxelPixels, 1.0f);
    {
      // A froxel column spans 2 / (P00 x columns) of forward distance per unit forward distance.
      const float p00 = std::abs(m_inputs.camera.viewToProjection.m[0].x);
      args.hazeFroxelWidthPerDistance = p00 > 1e-6f ? 2.0f / (p00 * float(std::max(grid.x, 1u))) : 0.01f;
    }
    const bool shapingAtlas = m_inputs.lightShapingAtlas != 0 && m_inputs.lightShapingLayers != 0u;
    args.hazeGoboCount = shapingAtlas ? m_inputs.lightShapingLayers : 0u;
    args.hazeGoboAtlasSize = shapingAtlas ? std::max(m_inputs.lightShapingSize, 1u) : 1u;

    // Fog content. The fog's scattering orders for the sun and lamps.
    args.hazeFogOctaves = static_cast<uint32_t>(std::clamp(m_settings.hazeFogOctaves, 1, 4));
    args.hazeOctaveScatter = std::clamp(m_settings.hazeFogOctaveScatter, 0.0f, 1.0f);
    args.hazeOctaveExtinction = std::clamp(m_settings.hazeFogOctaveExtinction, 0.0f, 1.0f);
    args.hazeOctaveAnisotropy = std::clamp(m_settings.hazeFogOctaveAnisotropy, 0.0f, 1.0f);
    args.hazeFogDiffusion = std::clamp(m_settings.hazeFogDiffusion, 0.0f, 4.0f);
    // Haze Near Clear Zone, inside the froxel range: the far field past it is the unfaded medium.
    args.hazeNearFadeKm = args.apHazeMode != 0u
      ? std::min(std::clamp(m_settings.hazeNearFadeMeters, 0.0f, 1000.0f) * 0.001f,
                 args.apFroxelRange / std::max(args.apWorldUnitsPerKm, 1e-6f)) : 0.0f;
    // Droplet phase: the HG + Draine fit of Jendersie and d'Eon (2023) for droplet diameters of 5-50 um.
    args.hazeDropletWeight = -1.0f;
    args.hazeDropletGHg = 0.0f;
    args.hazeDropletGDraine = 0.0f;
    args.hazeDropletAlpha = 0.0f;
    if (m_settings.fogDropletSizeMicrons > 0.0f) {
      const float d = std::clamp(m_settings.fogDropletSizeMicrons, 5.0f, 50.0f);
      args.hazeDropletGHg = std::exp(-0.0990567f / (d - 1.67154f));
      args.hazeDropletGDraine = std::exp(-2.20679f / (d + 3.91029f) - 0.428934f);
      args.hazeDropletAlpha = std::exp(3.62489f - 8.29288f / (d + 5.52825f));
      args.hazeDropletWeight = std::exp(-0.599085f / (d - 0.641583f) - 0.665888f);
    }
    // Interior cells (FrameInputs::interior) pick the medium: no atmosphere and none of the exterior's height
    // fog (the host may hold its last exterior weather indoors). The interior's own fog (Interior Fog
    // Visibility, at least the host's game fog) is even through the room, and its ambient light (Interior Fog
    // Light, 0 by default) stands in for the light bounced around it, in the fog's colour. The sun and the sky
    // stay: they come in through windows, and the scene's visibility of them (Scene Shadows, sun and sky
    // visibility per froxel) keeps them where they come in. hazeSealed takes them out only where the host
    // reports the interior sealed (FrameInputs::sealed) or nothing can measure that visibility this frame (no
    // TLAS, or Scene Shadows off): then the old behaviour, no sun or sky in the haze at all.
    args.hazeInterior = 0u;
    args.hazeSealed = 0u;
    args.hazeAmbientR = args.hazeAmbientG = args.hazeAmbientB = 0.0f;
    if (args.apHazeMode != 0u && m_inputs.interior) {
      args.hazeInterior = 1u;
      args.hazeSealed = m_inputs.sealed || m_inputs.opaqueTlas == 0 || !m_settings.aerialPerspectiveSceneShadow ? 1u : 0u;
      args.fogExtinctionPerKm = m_settings.hazeInteriorFogVisibilityMeters > 0.0f
        ? 3.912f / (m_settings.hazeInteriorFogVisibilityMeters * 0.001f) : 0.0f;
      args.fogTintR = std::min(std::max(m_settings.fogTint.x, 0.0f), 1.0f);
      args.fogTintG = std::min(std::max(m_settings.fogTint.y, 0.0f), 1.0f);
      args.fogTintB = std::min(std::max(m_settings.fogTint.z, 0.0f), 1.0f);
      applyHostFog(args);
      args.fogScaleHeightKm = 1.0e4f;
      args.fogBaseAltitudeKm = 0.0f;
      const float ambient = std::clamp(m_settings.hazeInteriorAmbient, 0.0f, 1.0f) * 0.01f * m_radianceScale;
      args.hazeAmbientR = ambient * args.fogTintR;
      args.hazeAmbientG = ambient * args.fogTintG;
      args.hazeAmbientB = ambient * args.fogTintB;
    }
    // Rolling fog: the wind's displacement (advanceHazeRolling) and a fade over the last fifth of the range.
    args.hazeRollTurbulence = std::clamp(m_settings.hazeRollTurbulence, 0.0f, 1.0f);
    args.hazeRollPatchiness = std::clamp(m_settings.hazeRollPatchiness, 0.0f, 1.0f);
    args.hazeRollWispGaps = std::clamp(m_settings.hazeRollWispGaps, 0.0f, 1.0f);
    args.hazeRollThinFogSkip = m_settings.hazeRollSkipThinFog ? 1u : 0u;
    // The sun's phase per pixel: only for a host that reads the near field through the helpers.
    args.hazeSunLobe = hazeV3 && m_settings.hazeSunPhasePerPixel && m_inputs.hostReadsSunLobe ? 1u : 0u;
    args.hazeRollFeatureKm = hazeRollFeatureKm();
    args.hazeRollFadeStart = 0.8f * args.apFroxelRange;
    // In bank cells, wrapped to the noise's period: small enough for a float after any time (haze_roll.h).
    args.hazeRollOffsetX = static_cast<float>(m_hazeRollOffsetCells[0]);
    args.hazeRollOffsetY = static_cast<float>(m_hazeRollOffsetCells[1]);
    args.hazeRollOffsetZ = static_cast<float>(m_hazeRollOffsetCells[2]);
    {
      double origin[3] = { 0.0, 0.0, 0.0 };
      if (m_inputs.hasWorldOrigin) {
        hazeRollAxes(m_inputs.worldOrigin, args.isZUp != 0u, args.flipUpAxis != 0u, origin);
      }
      const double kmPerUnit = 1.0 / std::max(double(args.apWorldUnitsPerKm), 1e-6);
      float* const cells[3] = { &args.hazeRollOriginX, &args.hazeRollOriginY, &args.hazeRollOriginZ };
      for (int axis = 0; axis < 3; ++axis) {
        *cells[axis] = static_cast<float>(hazeRollWrapFeatures(
          hazeRollOriginCells(origin[axis] * kmPerUnit, args.hazeRollFeatureKm) + m_hazeRollHoldFeatures[axis]));
      }
    }
    if (args.hazeInterior != 0u) {
      args.hazeRollTurbulence = args.hazeRollPatchiness = 0.0f;
    }
    args.hazeVolumeCount = args.apHazeMode != 0u ? m_hazeVolumeCount : 0u;
    args.hazeNearJitter = std::clamp(m_settings.hazeNearJitter, 0.0f, 0.5f);
    args.hazeFarSunHalfRays = m_settings.hazeFarSunHalfRays ? 1u : 0u;
    args.hazeSkipHidden = 0u;  // set per dispatch by dispatchHazeV3
    // Fog light table: its layer count this frame, 0 without one (hazeFogLightTableLayers).
    args.hazeFogLightTable = float(hazeFogLightTableLayers(args));
    if (args.apHazeMode != 0u) {
      args.aerialPerspectiveMieAnisotropyMax = 1.0f;
      // The height fog stands on the ground level. On the camera's own height less Haze Eye Height instead
      // on request (Haze Ground From Camera), and while Ground Level: Auto has nothing to go by at all (no
      // TLAS, no ground points, no configured level): altitude 0 is then a guess at best, and a fog whose
      // base is far from the player is either gone or everywhere. Before the first measurement it stands
      // where the rest of the sky does, on the configured level or the stand-in (updateGroundLevel), so it
      // does not jump when the measurement comes.
      if (m_settings.hazeGroundFromCamera
          || (m_settings.groundLevelAuto && !m_groundLevelMeasured && !m_groundStandInValid
              && m_settings.groundLevelWorldUnits == 0.0f)) {
        args.apCameraAltitudeKm = std::max(m_settings.hazeEyeHeightWorldUnits, 0.0f) / std::max(args.apWorldUnitsPerKm, 1e-6f);
      }
    }
  }

  // Cloud layer 2: a stratiform layer marched and lit like layer 1. Off by
  // default. Following the camera, its base is the camera's cloud-frame height plus the offset, and
  // the step it took since last frame goes to the temporal filter (0 across a camera cut).
  {
    const bool follow = m_settings.cloudLayer2FollowCamera;
    args.cloudLayer2Enable        = m_settings.cloudLayer2Enable ? 1u : 0u;
    args.cloudLayer2Altitude      = follow
      ? args.cameraWorldPosYUpKm.y + m_settings.cloudLayer2CameraOffsetMeters * 0.001f
      : m_settings.cloudLayer2BaseHeightMeters * 0.001f;
    args.cloudLayer2Thickness     = std::max(m_settings.cloudLayer2DepthMeters, 1.0f) * 0.001f;
    args.cloudLayer2TypeMean      = m_settings.cloudLayer2TypeMean;
    args.cloudLayer2CoverageMean  = m_settings.cloudLayer2CoverageMean;
    args.cloudLayer2DensityScale  = std::max(m_settings.cloudLayer2DensityScale, 0.0f);
    args.cloudLayer2FollowStepKm  = follow && !m_cloudAnchorCutThisFrame && !m_inputs.cameraCut
      ? m_cloudAnchor.deltaKm.y : 0.0f;
    args.cloudLayer2Albedo        = Vector3(std::min(std::max(m_settings.cloudLayer2Albedo.x, 0.0f), 1.0f),
                                            std::min(std::max(m_settings.cloudLayer2Albedo.y, 0.0f), 1.0f),
                                            std::min(std::max(m_settings.cloudLayer2Albedo.z, 0.0f), 1.0f));
    // The patch-field map (updateCloudLayer2Map), readable only while it holds this layer's seed.
    const CloudLayer2MapState& map = m_cloudLayer2MapState;
    const bool mapLive = map.valid && args.cloudLayer2Enable != 0u && map.seed == args.cloudLayer2NoiseSeed
                      && m_cloudLayer2Map.isValid();
    args.cloudLayer2MapCenterX    = mapLive ? map.centerX : 0.0f;
    args.cloudLayer2MapCenterZ    = mapLive ? map.centerZ : 0.0f;
    args.cloudLayer2MapValid      = mapLive ? 1.0f : 0.0f;
  }

  {
    const float streakAngle = m_settings.cloudCirrusStreakDirection * kDegreesToRadians;
    args.cloudCirrusEnable       = m_settings.cloudCirrusEnable && m_settings.cloudEnabled ? 1u : 0u;
    args.cloudCirrusAltitude     = std::max(m_settings.cloudCirrusBaseHeightMeters, 0.0f) * 0.001f;
    args.cloudCirrusCoverageMean = m_settings.cloudCirrusCoverageMean;
    args.cloudCirrusOpticalDepth = std::max(m_settings.cloudCirrusOpticalDepth, 0.0f);
    args.cloudCirrusWindOffsetX  = m_cloudAdvectOffset.x * m_settings.cloudCirrusWindScale;
    args.cloudCirrusWindOffsetZ  = m_cloudAdvectOffset.y * m_settings.cloudCirrusWindScale;
    args.cloudCirrusStreakCos    = std::cos(streakAngle);
    args.cloudCirrusStreakSin    = std::sin(streakAngle);
    args.cloudCirrusNoiseSeed    = m_settings.cloudCirrusNoiseSeed;
    args.cloudCirrusSunMeanDepth = m_cloudCirrusShadow.meanDepth;
    args.cloudCirrusShadowLive   = m_cloudCirrusShadow.live ? 1u : 0u;
    args.cloudCirrusShadowHalfKm = kCloudCirrusShadowHalfKm;
    args.cloudCirrusShadowDirX   = m_cloudSheetShadowDir.x;
    args.cloudCirrusShadowDirY   = m_cloudSheetShadowDir.y;
    args.cloudCirrusShadowDirZ   = m_cloudSheetShadowDir.z;
    args.cloudCirrusShadowCenterX = m_cloudCirrusShadow.centerX;
    args.cloudCirrusShadowCenterZ = m_cloudCirrusShadow.centerZ;
    args.cloudCirrusHaloStrength = std::max(m_settings.cloudCirrusHaloStrength, 0.0f);
  }

  {
    const float rippleAngle = m_settings.cloudAltocumulusRippleDirection * kDegreesToRadians;
    args.cloudAltocumulusEnable        = m_settings.cloudAltocumulusEnable && m_settings.cloudEnabled ? 1u : 0u;
    args.cloudAltocumulusAltitude      = std::max(m_settings.cloudAltocumulusBaseHeightMeters, 0.0f) * 0.001f;
    args.cloudAltocumulusCoverageMean  = m_settings.cloudAltocumulusCoverageMean;
    args.cloudAltocumulusOpticalDepth  = std::max(m_settings.cloudAltocumulusOpticalDepth, 0.0f);
    args.cloudAltocumulusWindOffsetX   = m_cloudAdvectOffset.x * m_settings.cloudAltocumulusWindScale;
    args.cloudAltocumulusWindOffsetZ   = m_cloudAdvectOffset.y * m_settings.cloudAltocumulusWindScale;
    args.cloudAltocumulusRippleCos     = std::cos(rippleAngle);
    args.cloudAltocumulusRippleSin     = -std::sin(rippleAngle);
    args.cloudAltocumulusCellSizeKm    = std::max(m_settings.cloudAltocumulusCellSizeMeters, 20.0f) * 0.001f;
    args.cloudAltocumulusRippleAmount  = std::clamp(m_settings.cloudAltocumulusRippleAmount, 0.0f, 1.0f);
    args.cloudAltocumulusNoiseSeed     = m_settings.cloudAltocumulusNoiseSeed;
    args.cloudAltocumulusSunMeanDepth  = m_cloudAltocumulusShadow.meanDepth;
    args.cloudAltocumulusShadowLive    = m_cloudAltocumulusShadow.live ? 1u : 0u;
    args.cloudAltocumulusShadowHalfKm  = kCloudAltocumulusShadowHalfKm;
    args.cloudAltocumulusShadowCenterX = m_cloudAltocumulusShadow.centerX;
    args.cloudAltocumulusShadowCenterZ = m_cloudAltocumulusShadow.centerZ;
  }

  args.cloudLightingLodThreshold = m_settings.cloudLightingLodThreshold;
  args.cloudMissLinearViewZ = m_missLinearViewZ;
  {
    // Wind direction as a unit vector, for the detail drift and base shear.
    const float windDirDeg = m_settings.cloudWindDirection;
    const float windRad = windDirDeg * kDegreesToRadians;
    args.cloudWindDirUnitX = std::cos(windRad);
    args.cloudWindDirUnitZ = std::sin(windRad);
  }
  {
    const CloudShadowMapState& sm = m_cloudShadow;
    bool live = m_settings.cloudShadowMapEnable && m_cloudShadowMap.isValid() && m_cloudHorizonMap.isValid()
             && m_cloudVerticalOd.isValid() && sm.keyValid;
    uint32_t slots = 0u;
    for (uint32_t m = 0; m < 2; ++m) {
      float dx[4], dy[4], dz[4], cu[4], hu[4], cv[4], hv[4];
      for (uint32_t k = 0; k < kCloudShadowMapCascades; ++k) {
        const CloudShadowCascade& cc = sm.cascade[m][k];
        live = live && cc.valid;
        dx[k] = cc.dir.x; dy[k] = cc.dir.y; dz[k] = cc.dir.z;
        cu[k] = cc.centerU; hu[k] = cc.halfU; cv[k] = cc.centerV; hv[k] = cc.halfV;
        slots |= (cc.slot & 7u) << (16u * m + 4u * k);
      }
      args.cloudShadowDirX[m] = vec4(vec2(dx[0], dx[1]), dx[2], dx[3]);
      args.cloudShadowDirY[m] = vec4(vec2(dy[0], dy[1]), dy[2], dy[3]);
      args.cloudShadowDirZ[m] = vec4(vec2(dz[0], dz[1]), dz[2], dz[3]);
      args.cloudShadowCenterU[m] = vec4(vec2(cu[0], cu[1]), cu[2], cu[3]);
      args.cloudShadowHalfU[m] = vec4(vec2(hu[0], hu[1]), hu[2], hu[3]);
      args.cloudShadowCenterV[m] = vec4(vec2(cv[0], cv[1]), cv[2], cv[3]);
      args.cloudShadowHalfV[m] = vec4(vec2(hv[0], hv[1]), hv[2], hv[3]);
    }
    args.cloudShadowSlots = slots;
    args.cloudShadowLive = live ? 1u : 0u;
    args.cloudShadowBakeTarget = 0u;
    args.cloudShadowBakeRow0 = 0u;
  }
  // Pre-exposure (updateRadianceScale): every light source carries R, so everything lit by them is
  // physical x R. A multiply by 1 in daylight, which is exact.
  args.radianceScaleHistoryRatio = m_radianceScale / m_prevRadianceScale;
  // The night gains (night_gain.h) scale the natural night light. Night Gain scales airglow and
  // zodiacal light (a fraction of the sun's illuminance, which keeps its own level). Star Gain adds to
  // it for the star field (nightSkyGain) and the starlight in the in-scatter, Moonlight Gain for the
  // moons (their light, discs and the sky they light), and Moon Disc Gain for the discs alone
  // (MoonParams::discGain).
  const NightGains& gains = m_nightGains;
  args.nightSkyGain = gains.stars;
  args.zodiacalLightScale *= gains.night;
  args.airglowEmission = args.airglowEmission * gains.night;
  args.nightGlowInScatter = gains.stars == gains.night ? args.nightGlowInScatter * gains.night
    : (args.nightGlowInScatter - starInScatter) * gains.night + starInScatter * gains.stars;
  args.sunIlluminance = args.sunIlluminance * m_radianceScale;
  args.nightSkyIlluminance = args.nightSkyIlluminance * m_radianceScale;
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    args.moons[i].illuminance = args.moons[i].illuminance * (m_radianceScale * gains.moonlight);
    args.moons[i].discGain = gains.moonDisc;
  }
  args.lightningFlashIntensity *= m_radianceScale;
  args.apLocalLightIntensity *= m_radianceScale;  // the local-light gain; host injection is the host's own units
  args.airglowEmission = args.airglowEmission * m_radianceScale;
  args.nightGlowInScatter = args.nightGlowInScatter * m_radianceScale;
  args.apDebugRadianceScale = m_radianceScale;
  args.apDebugNitsPerUnit = luxPerUnit(m_settings) / m_radianceScale;

  return args;
}

bool Renderer::Impl::needsLutRecompute() const {
  if (!m_initialized || m_lutsNeedRecompute) {
    return true;
  }

  // normalizeForSkyLutCache zeroes the per-frame animated fields no sky LUT reads, so the memcmp
  // only fires when a real sky parameter changed.
  AtmosphereArgs currentArgs = getAtmosphereArgs();
  normalizeForSkyLutCache(currentArgs);
  return !sameAtmosphereKey(currentArgs, m_cachedArgs);
}

bool Renderer::Impl::needsCloudPlacementRebake() const {
  // The only inputs cloud_placement_map_baker.comp.slang reads: the cluster footprint and the map's
  // tile period (the cells-per-tile rounding depends on both).
  return m_cachedPlacementCellSizeKm != m_settings.cloudCellSizeKm
      || m_cachedPlacementTileKm     != m_settings.cloudNoiseTileKm;
}

void Renderer::Impl::cacheCloudPlacementBakeInputs() {
  m_cachedPlacementCellSizeKm = m_settings.cloudCellSizeKm;
  m_cachedPlacementTileKm     = m_settings.cloudNoiseTileKm;
}

Texture Renderer::Impl::createTexture(PassRecorder& rec, const char* name, TextureType type, Format format,
                                      uint32_t width, uint32_t height, uint32_t depth, uint32_t mipLevels) {
  // New textures are cleared to zero: some consumers rely on that first-frame content (for example
  // the aerial perspective visibility).
  TextureDesc desc;
  desc.type = type;
  desc.format = format;
  desc.width = width;
  desc.height = height;
  desc.depth = depth;
  desc.mipLevels = mipLevels;
  desc.debugName = name;
  Texture t;
  t.desc = desc;
  t.handle = rec.gpu().createTexture(desc);
  m_ownedResources.push_back(t.handle);
  const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
  rec.gpu().clearTexture(t.handle, zero);
  return t;
}

void Renderer::Impl::replaceTexture(PassRecorder& rec, Texture& slot, Texture created) {
  if (slot.isValid()) {
    rec.gpu().destroy(slot.handle);
    m_ownedResources.erase(std::remove(m_ownedResources.begin(), m_ownedResources.end(), slot.handle),
                           m_ownedResources.end());
  }
  slot = created;
}

Buffer Renderer::Impl::createBuffer(PassRecorder& rec, const char* name, BufferUsage usage, size_t size) {
  Buffer b;
  b.desc.usage = usage;
  b.desc.size = size;
  b.desc.debugName = name;
  b.handle = rec.gpu().createBuffer(b.desc);
  m_ownedResources.push_back(b.handle);
  return b;
}

void Renderer::Impl::replaceBuffer(PassRecorder& rec, Buffer& slot, Buffer created) {
  if (slot.isValid()) {
    rec.gpu().destroy(slot.handle);
    m_ownedResources.erase(std::remove(m_ownedResources.begin(), m_ownedResources.end(), slot.handle),
                           m_ownedResources.end());
  }
  slot = created;
}

GpuHandle Renderer::Impl::sampler(IGpu& gpu, Filter filter, Filter mipFilter, AddressMode address, float maxLod) {
  // Samplers are cached by description.
  uint32_t lodBits;
  std::memcpy(&lodBits, &maxLod, sizeof(lodBits));
  const uint64_t key = uint64_t(filter) | (uint64_t(mipFilter) << 8) | (uint64_t(address) << 16) | (uint64_t(lodBits) << 32);
  for (const auto& entry : m_samplers) {
    if (entry.first == key) {
      return entry.second;
    }
  }
  SamplerDesc desc;
  desc.filter = filter;
  desc.mipFilter = mipFilter;
  desc.addressU = desc.addressV = desc.addressW = address;
  desc.maxLod = maxLod;
  const GpuHandle handle = gpu.createSampler(desc);
  m_ownedResources.push_back(handle);
  m_samplers.emplace_back(key, handle);
  return handle;
}

void Renderer::Impl::createLutResources(PassRecorder& rec) {
  // Blue noise, used when the host supplies none.
  if (!m_blueNoise.isValid()) {
    m_blueNoise = createTexture(rec, "NUMOS Blue Noise", TextureType::Tex2DArray, Format::R8Unorm, 128, 128, 64, 1);
    rec.gpu().uploadTexture(m_blueNoise.handle, 0, &blueNoise_128x128x64[0][0], sizeof(blueNoise_128x128x64));
  }

  // Resource recreation invalidates the published front-field metadata.
  m_cloudNvdfSdfFront = 0u;
  m_nvdfNominalCoverageValid = false;

  replaceTexture(rec, m_transmittanceLut, createTexture(rec, "Atmosphere Transmittance LUT", TextureType::Tex2D,
    Format::RGBA16Float, kTransmittanceLutWidth, kTransmittanceLutHeight, 1, 1));
  replaceTexture(rec, m_multiscatteringLut, createTexture(rec, "Atmosphere Multiscattering LUT", TextureType::Tex2D,
    Format::RGBA16Float, kMultiscatteringLutSize, 2 * kMultiscatteringLutSize, 1, 1));  // + twilight half
  replaceTexture(rec, m_skyViewLut, createTexture(rec, "Atmosphere Sky View LUT", TextureType::Tex2D,
    Format::RGBA16Float, kSkyViewLutWidth, kSkyViewLutHeight, 1, 1));

  // The aerial perspective's volumes follow the render resolution; ensureAerialPerspectiveResources
  // creates them on demand.

  // Cloud-occluded sky-ambient LUT, baked every frame from the camera position for the volumetric
  // pass's sky-ambient hemisphere integration. rgb = premultiplied cloud radiance, a = cloud
  // transmittance (cloud_sky_transmittance_lut.comp.slang).
  replaceTexture(rec, m_cloudSkyTransmittanceLut, createTexture(rec, "Atmosphere Cloud Sky Transmittance LUT",
    TextureType::Tex2D, Format::RGBA16Float, kCloudSkyTransmittanceLutWidth, kCloudSkyTransmittanceLutHeight, 1, 1));

  // Cloud shadow maps (lib/cloud_shadow_map.slangh): per slot, 256^2 rays x 32 depths of cumulative
  // optical depth (sun map: body, soft body; horizon map: body); one slot per cascade plus a spare,
  // and a last layer for the cloud sheets' shadows.
  replaceTexture(rec, m_cloudShadowMap, createTexture(rec, "Atmosphere Cloud Shadow Map", TextureType::Tex3D,
    Format::RG16Float, kCloudShadowMapSize, kCloudShadowMapSize, kCloudShadowMapLayers, 1));
  replaceTexture(rec, m_cloudVerticalOd, createTexture(rec, "Atmosphere Cloud Vertical Optical Depth", TextureType::Tex3D,
    Format::RGBA16Float, kCloudNvdfSizeXZ, kCloudNvdfSizeY, kCloudNvdfSizeXZ, 1));
  replaceTexture(rec, m_cloudHorizonMap, createTexture(rec, "Atmosphere Cloud Horizon Map", TextureType::Tex3D,
    Format::R16Float, kCloudShadowMapSize, kCloudShadowMapSize, kCloudShadowMapLayers, 1));
  // Beer form of the sun map (front / back depth, body and soft totals per sun ray), one layer per slot.
  replaceTexture(rec, m_cloudBeerMap, createTexture(rec, "Atmosphere Cloud Beer Map", TextureType::Tex3D,
    Format::RGBA16Float, kCloudShadowMapSize, kCloudShadowMapSize, kCloudShadowMapSlots, 1));
  m_cloudShadow = CloudShadowMapState {};  // also re-runs the vertical optical depth
  // Layer 2 patch-field map (cloud_layer2_map.comp): two cascades, one per depth slice; ~8 MB.
  replaceTexture(rec, m_cloudLayer2Map, createTexture(rec, "Atmosphere Cloud Layer 2 Map", TextureType::Tex3D,
    Format::RG16Float, kCloudLayer2MapSize, kCloudLayer2MapSize, 2, 1));
  m_cloudLayer2MapState = CloudLayer2MapState {};
  // Cirrus map (cloud_cirrus_map.comp): baked the first time the layer is on; ~6 MB.
  replaceTexture(rec, m_cloudCirrusMap, createTexture(rec, "Atmosphere Cloud Cirrus Map", TextureType::Tex2D,
    Format::RG16Float, kCloudCirrusMapSize, kCloudCirrusMapSize, 1, kCloudCirrusMapMipLevels));
  m_cloudCirrusMapBaked = false;

  // Cloud NVDF SDF bake chain, 256x64x256 with texture y vertical (cloud_nvdf.h). Occupancy and the
  // JFA ping-pong are bake scratch; the two R16F SDF volumes are the published front/back pair.
  // initialize() runs the full bake before any consumer can sample, so no consumer may run ahead of
  // the init bake.
  replaceTexture(rec, m_cloudNvdfOccupancy, createTexture(rec, "Atmosphere Cloud NVDF Occupancy", TextureType::Tex3D,
    Format::R8Unorm, kCloudNvdfSizeXZ, kCloudNvdfSizeY, kCloudNvdfSizeXZ, 1));
  for (uint32_t i = 0; i < 2; ++i) {
    replaceTexture(rec, m_cloudNvdfJfa[i], createTexture(rec,
      i == 0 ? "Atmosphere Cloud NVDF JFA Seeds 0" : "Atmosphere Cloud NVDF JFA Seeds 1", TextureType::Tex3D,
      Format::R32Uint, kCloudNvdfSizeXZ, kCloudNvdfSizeY, kCloudNvdfSizeXZ, 1));
    replaceTexture(rec, m_cloudNvdfSdf[i], createTexture(rec,
      i == 0 ? "Atmosphere Cloud NVDF SDF 0" : "Atmosphere Cloud NVDF SDF 1", TextureType::Tex3D,
      Format::R16Float, kCloudNvdfSizeXZ, kCloudNvdfSizeY, kCloudNvdfSizeXZ, 1));
  }

  // 128^3 RGBA8 cumulus turbulence volume (~8 MB) with a mip chain for the detail LOD. Baked once
  // at init by dispatchCloudDetailNoiseBake.
  replaceTexture(rec, m_cloudCumulusNoise3D, createTexture(rec, "Atmosphere Cloud Cumulus Noise 3D", TextureType::Tex3D,
    Format::RGBA8Unorm, kCloudDetailNoise3DSize, kCloudDetailNoise3DSize, kCloudDetailNoise3DSize,
    kCloudDetailNoise3DMipLevels));

  // Secondary-ray cloud LUT (256x256 RGBA16F), written every frame by dispatchCloudSecondaryLut and
  // read by evalSkyRadiance's non-primary branch.
  replaceTexture(rec, m_cloudSecondaryLut, createTexture(rec, "Atmosphere Cloud Secondary LUT", TextureType::Tex2D,
    Format::RGBA16Float, kCloudSecondaryLutWidth, kCloudSecondaryLutHeight, 1, 1));
  // New LUTs hold nothing the clear-sky skips may rely on.
  m_cloudDomeClearRows = 0u;
  m_cloudDomeClearFinal = false;
  m_cloudSkyTFromClearDome = false;

  // Cloud placement map (512x512 RGBA8): R = cluster field, G = top-height jitter, B = base lift,
  // tiled at cloudNoiseTileKm. Baked at init and again when cloudCellSizeKm or cloudNoiseTileKm
  // change.
  replaceTexture(rec, m_cloudPlacementMap, createTexture(rec, "Atmosphere Cloud Placement Map", TextureType::Tex2D,
    Format::RGBA8Unorm, kCloudPlacementMapSize, kCloudPlacementMapSize, 1, 1));
}

void Renderer::Impl::computeLuts(PassRecorder& rec) {
  if (!m_initialized) {
    return;
  }


  // Re-bake the cloud placement map when its inputs change (cloudCellSizeKm / cloudNoiseTileKm).
  // Only the NVDF occupancy bake reads it, and the NVDF key holds the same two inputs, so the
  // state machine below starts a re-bake this frame; the barrier orders the write before that read.
  if (needsCloudPlacementRebake()) {
    dispatchCloudPlacementMapBake(rec);
    cacheCloudPlacementBakeInputs();
    rec.barrier();
  }

  // Amortized NVDF SDF re-bake. A changed bake input (column shape, cell or tile size, quantized
  // thickness, nominal coverage) starts it; it then runs kCloudNvdfJumpPassesPerFrame JFA passes per
  // frame into the back SDF and swaps on completion. Consumers keep reading the last complete bake,
  // so a weather re-bake never shows a half-baked field or spikes a frame.
  stepCloudNvdfBake(rec);

  // The sky LUTs re-bake only when their inputs change. With the split keys each bake compares a key
  // normalized down to the fields it reads: per-frame inputs (wind, camera, the stars' scintillation
  // clock) re-bake nothing, and sun or moon motion re-bakes only the sky-view LUT, not the heavy
  // transmittance + multiscatter pair. The transmittance/MS key is a sub-key of the sky-view key
  // and the sky-view bake reads both LUTs, so tmsDirty implies skyViewDirty.
  //
  // debugDispatchSkyLuts off freezes the whole cascade so its per-frame cost can be measured; the
  // sky then stops tracking the sun.
  if (!m_settings.debugDispatchSkyLuts) {
    // Frozen: skip all three bakes and leave the caches alone so the next enabled frame
    // re-evaluates the gates.
  } else if (m_settings.skyLutCacheKeySplitEnable) {
    AtmosphereArgs currentArgs = getAtmosphereArgs();
    AtmosphereArgs tmsKey = currentArgs;
    normalizeForTransmittanceMsKey(tmsKey);
    quantizeMediumForSkyKeys(tmsKey);
    AtmosphereArgs skyViewKey = currentArgs;
    normalizeForSkyViewLutKey(skyViewKey, m_settings);
    zeroCloudFieldsForSkyKeys(skyViewKey, currentArgs.multiScatterPhysicalStrength);
    quantizeMediumForSkyKeys(skyViewKey);

    const bool tmsDirty = m_lutsNeedRecompute
        || !sameAtmosphereKey(tmsKey, m_cachedTransmittanceMsKey);
    bool skyViewDirty = tmsDirty
        || !sameAtmosphereKey(skyViewKey, m_cachedSkyViewKey);

    if (tmsDirty) {
      dispatchTransmittanceLut(rec);
      rec.barrier();

      m_cachedTransmittanceMsKey = tmsKey;
    }

    // The multiscattering table is by far the dearest of the three. While the air only drifts, as it
    // does on every frame of a blend between two weathers, it is baked a few rows per frame and trails
    // the air by at most two rounds of kMultiscatteringBakeFrames; a jump bakes it whole, at once.
    MultiscatteringBake& ms = m_multiscatteringBake;
    constexpr uint32_t kRows = 2u * kMultiscatteringLutSize;
    constexpr uint32_t kRowsPerFrame = kRows / kMultiscatteringBakeFrames;
    static_assert(kRowsPerFrame % 8u == 0u, "the bake runs in whole 8x8 groups");
    if (tmsDirty && (m_lutsNeedRecompute || skyMediumJumped(tmsKey, ms.doneKey))) {
      dispatchMultiscatteringLut(rec, currentArgs, 0u, kRows);
      rec.barrier();
      ms.doneKey = tmsKey;
      ms.behind = ms.jobActive = false;
    } else {
      ms.behind = ms.behind || tmsDirty;
      if (!ms.jobActive && ms.behind) {
        ms.jobActive = true;
        ms.behind = false;
        ms.jobRow = 0u;
        ms.jobKey = tmsKey;
        ms.jobArgs = currentArgs;
      }
      if (ms.jobActive) {
        dispatchMultiscatteringLut(rec, ms.jobArgs, ms.jobRow, kRowsPerFrame);
        rec.barrier();
        ms.jobRow += kRowsPerFrame;
        if (ms.jobRow >= kRows) {
          ms.doneKey = ms.jobKey;
          ms.jobActive = false;
        }
        skyViewDirty = true;  // it reads the table
      }
    }

    if (m_settings.cloudProfilingLog && (tmsDirty || skyViewDirty)) {
      logInfo(format("[Sky LUT] re-bake: ", tmsDirty ? "transmittance+multiscattering+sky-view" : "sky-view"));
    }
    if (skyViewDirty) {
      dispatchSkyViewLut(rec);
      rec.barrier();

      m_cachedSkyViewKey = skyViewKey;
      // Keep the single-key cache current so turning the split off does not force a re-bake.
      m_cachedArgs = currentArgs;
      normalizeForSkyLutCache(m_cachedArgs);
      m_lutsNeedRecompute = false;
    }
  } else if (needsLutRecompute()) {
    dispatchTransmittanceLut(rec);
    rec.barrier();
    AtmosphereArgs currentArgs = getAtmosphereArgs();
    dispatchMultiscatteringLut(rec, currentArgs, 0u, 2u * kMultiscatteringLutSize);
    rec.barrier();
    dispatchSkyViewLut(rec);
    rec.barrier();

    // The split keys are refreshed too, so turning the split on does not force a re-bake.
    m_cachedArgs = currentArgs;
    normalizeForSkyLutCache(m_cachedArgs);
    m_cachedSkyViewKey = currentArgs;
    normalizeForSkyViewLutKey(m_cachedSkyViewKey, m_settings);
    zeroCloudFieldsForSkyKeys(m_cachedSkyViewKey, currentArgs.multiScatterPhysicalStrength);
    quantizeMediumForSkyKeys(m_cachedSkyViewKey);
    m_cachedTransmittanceMsKey = currentArgs;
    normalizeForTransmittanceMsKey(m_cachedTransmittanceMsKey);
    quantizeMediumForSkyKeys(m_cachedTransmittanceMsKey);
    m_multiscatteringBake.doneKey = m_cachedTransmittanceMsKey;
    m_multiscatteringBake.behind = m_multiscatteringBake.jobActive = false;
    m_lutsNeedRecompute = false;
  }



  // Nothing reads the cloud bakes while clouds are off: the view march and the terrain cloud
  // shadow both early-out on cloudEnabled.
  const bool cloudsEnabled = m_settings.cloudEnabled;

  // The voxel key is compared every frame: it tells the interleaved updates below whether the
  // previous frame's work still describes this frame's inputs.
  bool voxelKeyChanged = false;
  {
    AtmosphereArgs voxelKey = getAtmosphereArgs();
    normalizeForVoxelGridKey(voxelKey, m_settings);
    voxelKeyChanged = !sameAtmosphereKey(voxelKey, m_cachedVoxelGridKey);
    if (voxelKeyChanged) {
      m_cachedVoxelGridKey = voxelKey;
    }
  }

  if (!cloudsEnabled) {
    // Force a fresh bake on the frame clouds come back, rather than trusting a key that went stale
    // while they were off.
    memset(&m_cachedVoxelGridKey, 0, sizeof(m_cachedVoxelGridKey));
  }

  updateBakeDrift();
  resolveCloudInterleave(voxelKeyChanged);

  // The cloud screen march runs later, in dispatchPostDepth, because it needs the host's depth.
  // Everything it reads (shadow maps, layer 2 map, secondary LUT) is baked here first.
  if (cloudsEnabled && m_settings.cloudShadowMapEnable) {
    updateCloudShadowMap(rec);
  }
  if (cloudsEnabled && m_settings.cloudLayer2Enable) {
    updateCloudLayer2Map(rec);
  }
  if (cloudsEnabled && m_settings.cloudCirrusEnable) {
    updateCloudCirrusMap(rec);
  }
  if (cloudsEnabled && m_settings.cloudAltocumulusEnable) {
    updateCloudAltocumulusMap(rec);
  }
  updateCloudSheetShadows(rec);

  // Aerial perspective. Camera-fitted, so it runs every frame; after the cloud shadow map because
  // its cloud-shadow hook (apCloudSunTransmittance) reads it. The composite skips it under a host
  // sky override.
  if (m_settings.aerialPerspective && !m_inputs.hostSkyOverride) {
    rec.barrier();
    dispatchAerialPerspective(rec);
  } else {
    m_apHistoryValid = false;
    m_apNearPending = false;
  }

  m_cloudDomeSkippedThisFrame = false;
  if (m_settings.cloudSecondaryLutEnable && m_cloudSecondaryLut.isValid()) {
    rec.barrier();
    dispatchCloudSecondaryLut(rec);
    m_cloudDomeHistoryValid = true;
  } else {
    m_cloudDomeHistoryValid = false;
    // Not written now, but the clear-sky skip's row record restarts when it comes back.
    m_cloudDomeClearRows = 0u;
    m_cloudDomeClearFinal = false;
  }

  // Cloud sky-light LUT: a coarse, solid-angle-weighted reduction of the dome LUT above, so it runs
  // after the dome bake. With the dome LUT off it writes "no cloud" (nothing
  // marched to reduce), so it needs no barrier-ordered input in that case.
  if (m_settings.debugDispatchCloudSkyTransmittance) {
    rec.barrier();
    dispatchCloudSkyTransmittanceLut(rec);
  }

  // Haze v3 fog light table: reads the sky-view and cloud sky-light LUTs above; the lit medium (dispatchPostDepth) and
  // the host's composite and secondary rays read it.
  dispatchHazeFogLightTable(rec);

  // Haze v3 sky fog LUT: reads the far field, the cloud shadow map and the sky LUTs above; the host's composite reads it.
  dispatchHazeSkyFogLut(rec);

  // All LUTs are written before the host's ray tracing reads them.
  rec.barrier();
}

// Compares this frame's args with the last frame's for the bakes that take turns: how far the sun, the moons, the air
// and the weather moved, and whether anything else the bakes read changed. "Anything else" is judged by the voxel key,
// which leaves out what moves every frame and takes the wind and the camera in steps.
void Renderer::Impl::updateBakeDrift() {
  const AtmosphereArgs args = getAtmosphereArgs();
  if (m_bakeLastArgsValid) {
    m_bakeDriftSteps = bakeDriftSteps(m_bakeLastArgs, args);
    AtmosphereArgs held = args;
    holdBakeDrift(m_bakeLastArgs, held);
    AtmosphereArgs last = m_bakeLastArgs;
    normalizeForVoxelGridKey(held, m_settings);
    normalizeForVoxelGridKey(last, m_settings);
    m_bakeSettingsChanged = !sameAtmosphereKey(held, last);
    // The far LUT sees the clouds through their shadow map only, which follows the wind and the camera every frame.
    for (AtmosphereArgs* key : { &held, &last }) {
      key->cloudWindOffset = vec2(0.0f, 0.0f);
      key->cloudEvolutionOffsetX = key->cloudEvolutionOffsetY = 0.0f;
      key->cameraWorldPosYUpKm = vec3(0.0f, 0.0f, 0.0f);
    }
    m_farLutSettingsChanged = !sameAtmosphereKey(held, last);
  } else {
    m_bakeDriftSteps = 0.0f;
    m_bakeSettingsChanged = true;
    m_farLutSettingsChanged = true;
  }
  m_bakeLastArgs = args;
  m_bakeLastArgsValid = true;
}

void Renderer::Impl::resolveCloudInterleave(bool cloudInputsChanged) {
  // isCameraCut never fires on an engine that keeps translation out of the view matrix (see the
  // anchor block in updateFrame), which is why the anchor-delta cut is tested alongside it.
  const bool cameraJumped = m_cloudAnchorCutThisFrame || m_inputs.cameraCut;

  // The dome is marched from the exact camera position, so a jump moves every texel at once.
  m_cloudDomeResetThisFrame = cameraJumped || !m_cloudDomeHistoryValid;
  const uint32_t domePeriod = cloudInterleavePeriod(m_settings.cloudSecondaryLutInterleaveMode);
  if (m_settings.cloudSecondaryLutDriftInterleave) {
    // Each update moves a texel a quarter of the way (kCloudDomeBlend), so it trails its inputs by four updates. Two
    // steps of lag, 2 % of a weather's change or 0.2 degrees of sun, do not show in a reflection.
    constexpr float kDomeBlendUpdates = 4.0f;
    constexpr float kDomeLagSteps = 2.0f;
    constexpr uint32_t kDomeSettleFrames = 8u;
    const BakeTurn turn = bakeTurn(m_bakeDriftSteps, m_bakeSettingsChanged, kDomeBlendUpdates * float(domePeriod),
                                   kDomeLagSteps);
    m_cloudDomeResetThisFrame = m_cloudDomeResetThisFrame || turn == BakeTurn::Fresh;
    cloudInputsChanged = turn != BakeTurn::Part || m_cloudDomeSettleFrames > 0u;
    m_cloudDomeSettleFrames = m_cloudDomeResetThisFrame ? kDomeSettleFrames
                            : m_cloudDomeSettleFrames > 0u ? m_cloudDomeSettleFrames - 1u : 0u;
  }
  m_cloudDomePeriodThisFrame = (cloudInputsChanged || cameraJumped || !m_cloudDomeHistoryValid) ? 1u : domePeriod;
  // The temporal filter's history only has to describe the same view: its neighbourhood clamp
  // absorbs a lighting re-bake, and a lightning flash rescales it (cloudTemporalHistory), so only a
  // cut drops it.
  if (cameraJumped) {
    m_cloudTemporalHistoryValid = false;
  }

  if (m_settings.cloudProfilingLog) {
    ++m_cloudBakeWindowFrames;
    m_cloudBakeInputChanges += cloudInputsChanged ? 1u : 0u;
    m_cloudDomeFullFrames += m_cloudDomePeriodThisFrame == 1u ? 1u : 0u;
    if (m_cloudBakeWindowFrames >= 120u) {
      logInfo(format("[Cloud profile] stage=BakeInterleave requestedDomePeriod=",
        cloudInterleavePeriod(m_settings.cloudSecondaryLutInterleaveMode),
        " resolvedDomePeriod=", m_cloudDomePeriodThisFrame, " domeFullFrames=", m_cloudDomeFullFrames,
        " inputChanges=", m_cloudBakeInputChanges, " windowFrames=", m_cloudBakeWindowFrames,
        " coverageKey=", m_cachedVoxelGridKey.cloudCoverageMean));
      m_cloudBakeWindowFrames = 0u;
      m_cloudBakeInputChanges = 0u;
      m_cloudDomeFullFrames = 0u;
    }
  } else {
    m_cloudBakeWindowFrames = 0u;
    m_cloudBakeInputChanges = 0u;
    m_cloudDomeFullFrames = 0u;
  }
}

void Renderer::Impl::dispatchTransmittanceLut(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Transmittance LUT");

  AtmosphereArgs args = getAtmosphereArgs();

  rec.bindConstants(TRANSMITTANCE_LUT_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(TRANSMITTANCE_LUT_OUTPUT, m_transmittanceLut);


  rec.setPass(PassId::transmittance_lut);

  // 16x16 thread groups.
  uint32_t groupsX = (kTransmittanceLutWidth + 15) / 16;
  uint32_t groupsY = (kTransmittanceLutHeight + 15) / 16;
  rec.dispatch(groupsX, groupsY, 1);
}

void Renderer::Impl::dispatchMultiscatteringLut(PassRecorder& rec, AtmosphereArgs args, uint32_t row0,
                                                uint32_t rows) {
  GpuZone zone(rec.gpu(), "Atmosphere Multiscattering LUT");

  args.cloudShadowBakeRow0 = row0;
  rec.bindConstants(MULTISCATTERING_LUT_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(MULTISCATTERING_LUT_TRANSMITTANCE_INPUT, m_transmittanceLut);

  const GpuHandle linearSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f);
  rec.bindSampler(MULTISCATTERING_LUT_SAMPLER, linearSampler);
  rec.bindTexture(MULTISCATTERING_LUT_OUTPUT, m_multiscatteringLut);


  rec.setPass(PassId::multiscattering_lut);
  
  // 8x8 thread groups; the two halves are stacked, 2 x kMultiscatteringLutSize rows.
  uint32_t groupsX = (kMultiscatteringLutSize + 7) / 8;
  uint32_t groupsY = (rows + 7) / 8;
  rec.dispatch(groupsX, groupsY, 1);
}

void Renderer::Impl::dispatchSkyViewLut(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Sky View LUT");

  AtmosphereArgs args = getAtmosphereArgs();
  
  rec.bindConstants(SKY_VIEW_LUT_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(SKY_VIEW_LUT_TRANSMITTANCE_INPUT, m_transmittanceLut);
  rec.bindTexture(SKY_VIEW_LUT_MULTISCATTERING_INPUT, m_multiscatteringLut);
  rec.bindTexture(SKY_VIEW_LUT_STARLIGHT_LOW, m_nightSkyStarlightLow);

  const GpuHandle linearSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f);
  rec.bindSampler(SKY_VIEW_LUT_SAMPLER, linearSampler);
  rec.bindTexture(SKY_VIEW_LUT_OUTPUT, m_skyViewLut);


  rec.setPass(PassId::sky_view_lut);

  // 16x16 thread groups.
  uint32_t groupsX = (kSkyViewLutWidth + 15) / 16;
  uint32_t groupsY = (kSkyViewLutHeight + 15) / 16;
  rec.dispatch(groupsX, groupsY, 1);
}

void Renderer::Impl::setAerialPerspectiveCamera() {
  m_apCameraPosition = m_inputs.cameraPosition;
  m_apCameraForward = normalize(m_inputs.cameraForward);

  // Match the shader's inverse projection, including signed axes and off-center frusta.
  const float* projectionToView = m_inputs.projectionToView;
  const float* viewToWorld = m_inputs.viewToWorld;
  const Vector2 corners[] = {
    Vector2(-1.0f, -1.0f), Vector2(1.0f, -1.0f), Vector2(1.0f, 1.0f), Vector2(-1.0f, 1.0f)
  };
  Vector3 rays[4];
  for (uint32_t i = 0; i < 4; ++i) {
    const Vector4 view = mulColumnMajor(projectionToView, Vector4(corners[i].x, corners[i].y, 1.0f, 1.0f));
    rays[i] = normalize(mulColumnMajor(viewToWorld, Vector4(view.x, view.y, view.z, 0.0f)).xyz());
  }
  const Vector3 centerRay = rays[0] + rays[1] + rays[2] + rays[3];
  for (uint32_t i = 0; i < 4; ++i) {
    const Vector3 normal = cross(rays[i], rays[(i + 1) % 4]);
    const float normalLength = length(normal);
    m_apFrustumPlanes[i] = normalLength > 1e-6f ? normal / normalLength : Vector3(0.0f);
    if (dot(m_apFrustumPlanes[i], centerRay) < 0.0f) {
      m_apFrustumPlanes[i] = -m_apFrustumPlanes[i];
    }
  }
}

namespace {
  // The lightning flash's emitter as a sphere light (the scene light and the haze glow).
  constexpr float kLightningRadiusKm = 0.15f;

  // Reduce one scene light to the sphere the froxel grid integrates it as, or report that it has no
  // business being there. `equivalentRadius` is matched on area, not extent: a volume point has no
  // normal, so all that survives of an emitter's shape is the solid angle it subtends, and
  // sqrt(area / pi) is the sphere radius that reproduces it in the far field.
  bool describeAerialPerspectiveLight(
    const LocalLight& light, Vector3& position, Vector3& radiance, float& equivalentRadius,
    const LocalLight*& shaping) {
    shaping = nullptr;
    position = light.position;
    radiance = light.radiance;

    switch (light.type) {
    case LocalLight::Type::Sphere:
      equivalentRadius = light.radius;
      shaping = &light;
      return true;
    case LocalLight::Type::Rect: {
      const Vector2 dimensions = light.dimensions;
      equivalentRadius = std::sqrt(std::max(dimensions.x * dimensions.y, 0.0f) / kPi);
      shaping = &light;
      return true;
    }
    case LocalLight::Type::Disk: {
      const Vector2 halfDimensions = light.dimensions;
      // Area of the ellipse is pi * a * b, so the area-matched sphere radius is just sqrt(a * b).
      equivalentRadius = std::sqrt(std::max(halfDimensions.x * halfDimensions.y, 0.0f));
      shaping = &light;
      return true;
    }
    case LocalLight::Type::Cylinder:
      // Lateral area 2 * pi * r * h, so the area-matched radius is sqrt(2 * r * h). Unshaped.
      equivalentRadius = std::sqrt(std::max(2.0f * light.radius * light.axisLength, 0.0f));
      return true;
    }
    // Distant lights reach the air through the atmospheric term; hosts must not pass them.
    return false;
  }
}

Renderer::Impl::ApGrid Renderer::Impl::apGrid() const {
  // The render resolution, not the output: the grid is a property of the shading it hazes.
  uint32_t width = m_inputs.renderWidth;
  uint32_t height = m_inputs.renderHeight;
  if (width == 0u || height == 0u) {
    width = m_inputs.camera.resolution.x;
    height = m_inputs.camera.resolution.y;
  }
  uint32_t size = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveFroxelSizePixels, 2, 64));
  // A column cap keeps the froxels square: past it they grow on screen in both directions, so the grid keeps its
  // angular cell size at any render resolution instead of growing with it.
  const uint32_t maxColumns = static_cast<uint32_t>(std::max(m_settings.aerialPerspectiveFroxelMaxColumns, 0));
  if (maxColumns > 0u && (width + size - 1u) / size > maxColumns) {
    size = (width + maxColumns - 1u) / maxColumns;
  }
  ApGrid grid;
  grid.sizePixels = size;
  grid.x = std::max((width + size - 1u) / size, 1u);
  grid.y = std::max((height + size - 1u) / size, 1u);
  grid.z = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveFroxelDepthSlices, 16, 256));
  // A NUMOS length (metres) into the host's units, where the grid lives.
  grid.range = std::max(m_settings.aerialPerspectiveFroxelRangeMeters, 1.0f) * 0.001f * hazeWorldUnitsPerKm();
  // The slices are linear up to about d0 and logarithmic past it: depth(w) = d0 (e^(w ln(1 + range / d0)) - 1).
  if (m_settings.aerialPerspectiveFroxelLinearDepthMeters > 0.0f) {
    const float d0 = m_settings.aerialPerspectiveFroxelLinearDepthMeters * 0.001f * hazeWorldUnitsPerKm();
    grid.linearDepth = std::clamp(d0, grid.range * 1e-5f, grid.range * 0.5f);
    grid.logScale = std::log(1.0f + grid.range / grid.linearDepth);
  } else {
    grid.linearDepth = grid.range / kApFroxelLinearDepthFraction;
    grid.logScale = std::log(1.0f + kApFroxelLinearDepthFraction);
  }
  return grid;
}

// Gather the frame's positional lights into the compact form the froxel grid samples. On the CPU
// so the ranking and the frustum reject happen before anything is uploaded, and the cull pass
// iterates only the lights that can matter.
void Renderer::Impl::buildAerialPerspectiveLights(PassRecorder& rec) {
  m_apLightCount = 0u;
  m_apLightStats = ApLightStats {};
  m_apLightStats.host = m_inputs.localLights != nullptr ? m_inputs.localLightCount : 0u;

  const int maxLightCount = m_settings.aerialPerspectiveLocalLightMaxCount;
  const uint32_t hostLightCount = m_inputs.localLights != nullptr ? m_inputs.localLightCount : 0u;
  // The lightning flash lights the haze as well as the clouds and the scene.
  const bool flash = m_settings.lightningEnable && m_lightningEnvelope > 0.0f && lightningIntensityKm2() > 0.0f;
  if (!m_settings.aerialPerspectiveLocalLights || maxLightCount <= 0 || (hostLightCount == 0u && !flash)) {
    return;
  }

  const float cutoff = std::max(m_settings.aerialPerspectiveLocalLightCutoff, 1e-6f);
  // Nothing past the froxel range receives local light, so no light needs to reach further.
  const float maxInfluence = std::max(apGrid().range, 1.0f);

  struct RankedLight {
    AerialPerspectiveLight light;
    float score;
  };

  std::vector<RankedLight> ranked;
  ranked.reserve(std::min<size_t>(hostLightCount + 1u, static_cast<size_t>(maxLightCount) * 2u));

  for (uint32_t lightIndex = 0; lightIndex < hostLightCount; ++lightIndex) {
    const LocalLight* sceneLight = &m_inputs.localLights[lightIndex];

    Vector3 position;
    Vector3 radiance;
    float equivalentRadius = 0.0f;
    const LocalLight* shaping = nullptr;
    if (!describeAerialPerspectiveLight(*sceneLight, position, radiance, equivalentRadius, shaping)) {
      continue;
    }

    const float peakRadiance = std::max(std::max(radiance.x, radiance.y), radiance.z);
    if (!(peakRadiance > 0.0f) || !(equivalentRadius > 0.0f)) {
      ++m_apLightStats.dark;
      continue;
    }

    // Distance at which this light's incident radiance falls to the cutoff (pi r^2 / d^2 far field):
    // a torch is culled after a few metres while a floodlight survives to a hundred.
    const float influenceRadius = std::min(
      equivalentRadius * std::sqrt(kPi * peakRadiance / cutoff), maxInfluence);

    // Reject anything whose influence sphere cannot touch the grid: planes rather than a bounding
    // sphere, because the frustum is long and narrow and a sphere around it would reject nothing.
    const Vector3 relative = position - m_apCameraPosition;
    const float forward = dot(relative, m_apCameraForward);
    m_apLightStats.reachMin = std::min(m_apLightStats.reachMin, influenceRadius);
    m_apLightStats.reachMax = std::max(m_apLightStats.reachMax, influenceRadius);
    if (forward + influenceRadius < 0.0f || forward - influenceRadius > maxInfluence) {
      ++m_apLightStats.outOfView;
      continue;
    }
    bool outsideFrustum = false;
    for (const Vector3& plane : m_apFrustumPlanes) {
      outsideFrustum |= dot(relative, plane) < -influenceRadius;
    }
    if (outsideFrustum) {
      ++m_apLightStats.outOfView;
      continue;
    }

    AerialPerspectiveLight entry = {};
    entry.position = { position.x, position.y, position.z };
    entry.influenceRadius = influenceRadius;
    entry.falloffWindow = m_settings.aerialPerspectiveLocalLightWindow ? 1.0f : 0.0f;
    entry.radiance = { radiance.x, radiance.y, radiance.z };
    entry.equivalentRadius = equivalentRadius;
    if (shaping != nullptr && shaping->shaped) {
      const Vector3 axis = shaping->shapingDirection;
      entry.coneAxis = { axis.x, axis.y, axis.z };
      entry.cosConeAngle = shaping->cosConeAngle;
      entry.coneSoftness = shaping->coneSoftness;
      entry.focusExponent = shaping->focusExponent;
      const bool hasLayer = shaping->shapingLayer >= 0 && m_inputs.lightShapingAtlas != 0
        && static_cast<uint32_t>(shaping->shapingLayer) < m_inputs.lightShapingLayers;
      entry.shapingLayer = hasLayer ? static_cast<float>(shaping->shapingLayer) : -1.0f;
      const Vector3 tangent = shaping->shapingTangent;
      entry.shapingTangent = { tangent.x, tangent.y, tangent.z };
    } else {
      // A zero axis is the shader's unshaped marker; see aerialPerspectiveLightShaping.
      entry.coneAxis = { 0.0f, 0.0f, 0.0f };
      entry.shapingLayer = -1.0f;
    }

    // Rank by the radiance the light delivers at the nearest point of its reach to the camera, a
    // stand-in for how much of the screen it can affect. A light around the camera scores its peak.
    const float distanceToCamera = length(relative);
    const float clearance = std::max(distanceToCamera - influenceRadius, 0.0f);
    const float score = peakRadiance * equivalentRadius * equivalentRadius
      / std::max(clearance * clearance, equivalentRadius * equivalentRadius);
    ranked.push_back({ entry, score });
  }

  // The flash: the same sphere as the scene light (syncDistantLights), physical like the host lights
  // here (apLocalLightIntensity carries the pre-exposure). It reaches the whole grid wherever it
  // strikes and is never culled while it lasts, so its glow fades with the flash rather than
  // stopping at a cutoff, and it outranks every host light.
  if (flash) {
    const Vector3 position = lightningRenderPosition();
    const Vector3 radiance = lightningHue()
      * (m_lightningEnvelope * lightningIntensityKm2() / (kPi * kLightningRadiusKm * kLightningRadiusKm));
    AerialPerspectiveLight entry = {};
    entry.position = { position.x, position.y, position.z };
    entry.influenceRadius = length(position - m_apCameraPosition) + maxInfluence;
    entry.falloffWindow = 0.0f;
    entry.radiance = { radiance.x, radiance.y, radiance.z };
    entry.equivalentRadius = kLightningRadiusKm * worldUnitsPerKm();
    entry.coneAxis = { 0.0f, 0.0f, 0.0f };
    entry.shapingLayer = -1.0f;
    ranked.push_back({ entry, std::numeric_limits<float>::max() });
  }

  if (ranked.empty()) {
    return;
  }

  // Partial sort: the cull pass relies only on the kept prefix being ordered, so an overflowing
  // cluster drops its dimmest lights.
  const size_t keep = std::min(ranked.size(), static_cast<size_t>(maxLightCount));
  std::partial_sort(ranked.begin(), ranked.begin() + keep, ranked.end(),
    [](const RankedLight& a, const RankedLight& b) { return a.score > b.score; });

  std::vector<AerialPerspectiveLight> packed;
  packed.reserve(keep);
  for (size_t i = 0; i < keep; ++i) {
    packed.push_back(ranked[i].light);
  }

  // Grow-only: a buffer reallocated on every shrink would orphan one a command list still uses.
  if (!m_apLightBuffer.isValid() || m_apLightCapacity < keep) {
    const uint32_t capacity = std::max(static_cast<uint32_t>(keep), 64u);
    replaceBuffer(rec, m_apLightBuffer, createBuffer(rec, "Atmosphere AP Lights",
      BufferUsage::Structured, sizeof(AerialPerspectiveLight) * capacity));
    m_apLightCapacity = capacity;
  }
  rec.gpu().updateBuffer(m_apLightBuffer.handle, 0, sizeof(AerialPerspectiveLight) * keep, packed.data());
  m_apLightCount = static_cast<uint32_t>(keep);
}

// The rolling fog's feature size in haze km: the user's, or sized from the fog so a bank (8x and 4x the
// feature) spans two thirds and one third of the visibility, and no more than the same share of the froxel range.
float Renderer::Impl::hazeRollFeatureKm() const {
  if (m_settings.hazeRollFeatureMeters > 0.0f) {
    return std::max(m_settings.hazeRollFeatureMeters, 1.0f) * 0.001f;
  }
  const float rangeKm = std::max(m_settings.aerialPerspectiveFroxelRangeMeters, 1.0f) * 0.001f;
  const float visibilityKm = m_settings.fogVisibilityMeters > 0.0f ? m_settings.fogVisibilityMeters * 0.001f : rangeKm;
  return std::clamp(visibilityKm / 12.0f, 0.002f, std::max(rangeKm / 12.0f, 0.002f));
}

// The rolling fog's wind: its displacement integrates here, in double precision, once per frame, in bank
// cells of the frame's feature size and wrapped to the noise's period (haze_roll.h).
void Renderer::Impl::advanceHazeRolling(float dt) {
  if (!(dt > 0.0f) || dt > 1.0f) {
    return;
  }
  const float degrees = m_settings.hazeRollFollowCloudWind ? m_settings.cloudWindDirection : m_settings.hazeRollWindDirection;
  hazeRollAdvance(m_hazeRollOffsetCells, std::max(m_settings.hazeRollWindSpeed, 0.0f), degrees * kDegreesToRadians,
                  double(hazeRollFeatureKm()) * 1000.0, dt);
}

// The automatic feature size follows the fog's visibility, so every weather change resizes the pattern. It grows and
// shrinks around the camera (hazeRollHold).
void Renderer::Impl::holdHazeRolling() {
  const double featureUnits = double(hazeRollFeatureKm()) * std::max(double(hazeWorldUnitsPerKm()), 1e-6);
  double camera[3];
  hazeRollAxes(m_inputs.cameraPosition, m_inputs.zUp, m_settings.flipUpAxis, camera);
  if (m_inputs.hasWorldOrigin) {
    double origin[3];
    hazeRollAxes(m_inputs.worldOrigin, m_inputs.zUp, m_settings.flipUpAxis, origin);
    for (int axis = 0; axis < 3; ++axis) {
      camera[axis] += origin[axis];
    }
  }
  hazeRollHold(m_hazeRollHoldFeatures, camera, m_hazeRollFeatureUnits, featureUnits);
  m_hazeRollFeatureUnits = featureUnits;
}

// Local fog volumes for the v3 haze: the host's (FrameInputs::fogVolumes) and the test volume, the
// HAZE_MAX_VOLUMES nearest in view, in the host's order (src/haze_volumes.h). After setAerialPerspectiveCamera.
void Renderer::Impl::buildHazeVolumes(PassRecorder& rec) {
  m_hazeVolumeCount = 0u;
  std::vector<FogVolume> all;
  if (m_inputs.fogVolumes != nullptr) {
    all.assign(m_inputs.fogVolumes, m_inputs.fogVolumes + m_inputs.fogVolumeCount);
  }
  // The test volume sits where the camera was, plus the offset, when it was turned on or moved.
  if (m_settings.hazeTestVolume != 0) {
    const Vector3 offset = m_settings.hazeTestVolumeOffset;
    if (!m_hazeTestVolumePlaced || std::memcmp(&offset, &m_hazeTestVolumeOffsetPlaced, sizeof(offset)) != 0) {
      m_hazeTestVolumeCenter = m_inputs.cameraPosition + offset;
      m_hazeTestVolumeOffsetPlaced = offset;
      m_hazeTestVolumePlaced = true;
    }
    FogVolume v;
    v.center = m_hazeTestVolumeCenter;
    const Vector3 size = m_settings.hazeTestVolumeSize;
    v.halfAxisX = Vector3(std::max(size.x, 1.0f), 0.0f, 0.0f);
    v.halfAxisY = Vector3(0.0f, std::max(size.y, 1.0f), 0.0f);
    v.halfAxisZ = Vector3(0.0f, 0.0f, std::max(size.z, 1.0f));
    v.shape = m_settings.hazeTestVolume == 2 ? FogVolume::Box : FogVolume::Ellipsoid;
    v.blend = static_cast<uint32_t>(std::clamp(m_settings.hazeTestVolumeBlend, 0, 2));
    v.softness = std::clamp(m_settings.hazeTestVolumeSoftness, 0.0f, 1.0f);
    v.visibilityMeters = std::max(m_settings.hazeTestVolumeVisibilityMeters, 0.1f);
    v.albedo = Vector3(m_settings.fogAlbedo * m_settings.fogTint.x, m_settings.fogAlbedo * m_settings.fogTint.y,
                       m_settings.fogAlbedo * m_settings.fogTint.z);
    v.anisotropy = m_settings.fogAnisotropy;
    all.push_back(v);
  } else {
    m_hazeTestVolumePlaced = false;
  }
  // Created before the first fill (the v3 passes declare it whether or not any volume exists).
  if (!m_hazeVolumeBuffer.isValid()) {
    replaceBuffer(rec, m_hazeVolumeBuffer, createBuffer(rec, "Haze v3 Fog Volumes",
      BufferUsage::Constant, sizeof(HazeFogVolumeList)));
  }
  m_hazeVolumeSelection = HazeVolumeSelection {};
  m_hazeVolumeSelection.offered = static_cast<uint32_t>(all.size());
  if (all.empty() || m_settings.hazeMode == 0) {
    return;
  }
  HazeVolumeView view;
  view.position = m_apCameraPosition;
  view.forward = m_apCameraForward;
  std::copy(std::begin(m_apFrustumPlanes), std::end(m_apFrustumPlanes), std::begin(view.planes));
  view.range = std::max(apGrid().range, 1.0f);
  std::vector<HazeFogVolume> packed;
  m_hazeVolumeSelection = selectHazeVolumes(all.data(), all.size(), view, packed);
  if (!packed.empty()) {
    // A partial write (the buffer has a tail pad), so a host may update it in place.
    rec.gpu().updateBuffer(m_hazeVolumeBuffer.handle, 0, sizeof(HazeFogVolume) * packed.size(), packed.data());
  }
  m_hazeVolumeCount = static_cast<uint32_t>(packed.size());
}

bool Renderer::Impl::apPackedVisibility(const AtmosphereArgs& args) {
  // kApDebugViewSurfaceClamp (9) and kApDebugViewSurfaceGuard (10) in lib/aerial_perspective.slangh.
  return args.apHazeMode != 0u && args.apDebugView != 9u && args.apDebugView != 10u;
}

// legacyVolumes: the lighting pass writes the lighting pair (legacy, and v3 under debug views 9 and 10), and legacy's
// integration and host light injection may run. Otherwise those four volumes are released (apPackedVisibility).
void Renderer::Impl::ensureAerialPerspectiveResources(PassRecorder& rec, const ApGrid& grid, bool legacyVolumes) {
  if (!m_apFarScatter.isValid()) {
    replaceTexture(rec, m_apFarScatter, createTexture(rec, "Atmosphere AP Far Scatter", TextureType::Tex3D,
      Format::RGBA16Float, kApFarSizeX, kApFarSizeY, kApFarSlices, 1));
    replaceTexture(rec, m_apFarTransmittance, createTexture(rec, "Atmosphere AP Far Transmittance", TextureType::Tex3D,
      Format::RGBA16Float, kApFarSizeX, kApFarSizeY, kApFarSlices, 1));
    m_apFarValid = false;
  }
  if (!m_apFarUsage.isValid()) {
    replaceBuffer(rec, m_apFarUsage, createBuffer(rec, "Atmosphere AP Far Usage", BufferUsage::Structured, 32u));
    for (Buffer& readback : m_apFarUsageReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Atmosphere AP Far Usage Readback", BufferUsage::Readback, 16u));
    }
  }

  if (!m_apVolumeStandIn.isValid()) {
    replaceTexture(rec, m_apVolumeStandIn, createTexture(rec, "Atmosphere AP Volume Stand-in", TextureType::Tex3D,
      Format::RGBA16Float, 1, 1, 1, 1));
    replaceTexture(rec, m_apLightingOutputStandIn, createTexture(rec, "Atmosphere AP Lighting Output Stand-in",
      TextureType::Tex3D, Format::RGBA16Float, 1, 1, 1, 1));
  }

  auto sized = [&](const Texture& t) {
    return t.isValid() && t.desc.width == grid.x && t.desc.height == grid.y && t.desc.depth == grid.z;
  };
  if (!sized(m_apFroxelAux[0])) {
    // Any resize invalidates the history; the old images stay alive while a command list uses them. The legacy
    // volumes go too and come back below at the new size if they are wanted.
    for (uint32_t i = 0; i < 2; ++i) {
      // RGBA16F, not RGBA8: an 8-bit visibility blended toward 0 never got there (4.2, "Formats").
      replaceTexture(rec, m_apFroxelAux[i], createTexture(rec,
        i == 0 ? "Atmosphere AP Froxel Aux 0" : "Atmosphere AP Froxel Aux 1", TextureType::Tex3D,
        Format::RGBA16Float, grid.x, grid.y, grid.z, 1));
    }
    replaceTexture(rec, m_apNearScatter, Texture {});
    for (Texture& t : m_apFroxelLighting) {
      replaceTexture(rec, t, Texture {});
    }
    replaceTexture(rec, m_apLightInjection, Texture {});
    resizeShared(rec, grid);
    m_apHistoryValid = false;
  }
  if (!legacyVolumes) {
    if (m_apNearScatter.isValid()) {
      // Haze v3 left debug views 9 and 10, or legacy: the history key's change resets the history.
      replaceTexture(rec, m_apNearScatter, Texture {});
      for (Texture& t : m_apFroxelLighting) {
        replaceTexture(rec, t, Texture {});
      }
      replaceTexture(rec, m_apLightInjection, Texture {});
    }
    return;
  }
  if (m_apNearScatter.isValid()) {
    return;
  }
  replaceTexture(rec, m_apNearScatter, createTexture(rec, "Atmosphere AP Near Scatter", TextureType::Tex3D,
    Format::RGBA16Float, grid.x, grid.y, grid.z, 1));
  for (uint32_t i = 0; i < 2; ++i) {
    replaceTexture(rec, m_apFroxelLighting[i], createTexture(rec,
      i == 0 ? "Atmosphere AP Froxel Lighting 0" : "Atmosphere AP Froxel Lighting 1", TextureType::Tex3D,
      Format::RGBA16Float, grid.x, grid.y, grid.z, 1));
  }
  replaceTexture(rec, m_apLightInjection, createTexture(rec, "Atmosphere AP Light Injection", TextureType::Tex3D,
    Format::RGBA16Float, grid.x, grid.y, grid.z, 1));
  const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
  rec.gpu().clearTexture(m_apLightInjection.handle, zero);
  m_apHistoryValid = false;
}

// The per-column volumes of the grid (tile depth pair, hidden depth), on a resize.
void Renderer::Impl::resizeShared(PassRecorder& rec, const ApGrid& grid) {
  // RG32F (the deepest and the nearest surface of each column's tile): kApNoSurface (1e30) does not fit a half.
  for (uint32_t i = 0; i < 2; ++i) {
    replaceTexture(rec, m_apTileDepth[i], createTexture(rec,
      i == 0 ? "Atmosphere AP Tile Depth 0" : "Atmosphere AP Tile Depth 1", TextureType::Tex2D,
      Format::RG32Float, grid.x, grid.y, 1, 1));
  }
  replaceTexture(rec, m_apHiddenDepth, createTexture(rec, "Atmosphere AP Hidden Depth", TextureType::Tex2D,
    Format::R32Float, grid.x, grid.y, 1, 1));
  {
    // Read by the lighting pass with skipping off too; 0 hides nothing (no froxel's near face is past it
    // and the skip test is off).
    const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    rec.gpu().clearTexture(m_apHiddenDepth.handle, zero);
  }
}

// One [Haze] line with the v3 haze's medium and its local lights: when the haze mode, the interior state, the
// sealed state, the world or whether any light reaches the haze changes, and every 600 frames indoors. It says
// why an interior's haze is dark: no fog (sigma 0), or no light (no host lights, all dark, or every light's
// reach, the distance at which its glow falls to Local Light Cutoff, outside the view).
void Renderer::Impl::logHazeState(const AtmosphereArgs& args) {
  if (args.apHazeMode == 0u) {
    m_hazeLogKey = ~0ull;
    return;
  }
  const uint64_t key = uint64_t(args.apHazeMode) | (uint64_t(args.hazeInterior) << 4) | (uint64_t(args.hazeSealed) << 5)
                     | (uint64_t(m_apLightCount != 0u) << 6) | (uint64_t(m_inputs.opaqueTlas != 0) << 7)
                     | (uint64_t(m_inputs.hostFogVisibilityWorldUnits > 0.0f) << 8);
  const bool periodic = args.hazeInterior != 0u && m_inputs.frameIndex - m_hazeLogFrame >= 600u;
  if (key == m_hazeLogKey && !m_inputs.worldChanged && !periodic) {
    return;
  }
  m_hazeLogKey = key;
  m_hazeLogFrame = m_inputs.frameIndex;
  const ApLightStats& l = m_apLightStats;
  logInfo(format("[Haze] mode=", args.apHazeMode, " interior=", args.hazeInterior, " sealed=", args.hazeSealed,
                 " tlas=", m_inputs.opaqueTlas != 0 ? 1 : 0, " sceneShadow=", args.apSceneShadow,
                 " fog: sigma=", args.fogExtinctionPerKm, "/km H=", args.fogScaleHeightKm, "km hostFog=",
                 1000.0f * m_inputs.hostFogVisibilityWorldUnits / hazeWorldUnitsPerKm(), "m interiorFog=", m_settings.hazeInteriorFogVisibilityMeters,
                 "m ambient=", m_settings.hazeInteriorAmbient,
                 " lights: host=", l.host, " used=", m_apLightCount, " dark=", l.dark, " outOfView=", l.outOfView,
                 " reach=", l.reachMax > 0.0f ? l.reachMin : 0.0f, "-", l.reachMax, " cutoff=",
                 m_settings.aerialPerspectiveLocalLightCutoff, " enabled=", m_settings.aerialPerspectiveLocalLights ? 1 : 0,
                 " max=", m_settings.aerialPerspectiveLocalLightMaxCount, " radianceScale=", m_radianceScale));
}

// Far LUT and light cull (docs/aerial-perspective-v2.md). The froxel lighting and integration need
// this frame's linear view Z, so they wait for dispatchPostDepth (dispatchAerialPerspectiveNear).
void Renderer::Impl::dispatchAerialPerspective(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Aerial Perspective");

  const ApGrid grid = apGrid();

  // The gather sets the light count the args publish; everything below reads it. The cloud args
  // put the key light (the sun, or the moon at night) in the sun slot.
  buildAerialPerspectiveLights(rec);
  buildHazeVolumes(rec);
  AtmosphereArgs args = getCloudArgs();
  logHazeState(args);
  const bool packed = apPackedVisibility(args);
  ensureAerialPerspectiveResources(rec, grid, !packed);

  // History is only meaningful for the same grid over consecutive frames.
  const ApHistoryKey key { grid.x, grid.y, grid.z, args.apFroxelRange, args.apWorldUnitsPerKm, args.apSceneShadow,
                          args.apHazeMode != 0u ? 1u : 0u,
                          args.apHazeMode != 0u && args.hazeSealed == 0u && m_inputs.opaqueTlas != 0 ? 1u : 0u,
                          packed ? 1u : 0u };
  const bool historyUsable = m_apHistoryValid && !m_inputs.cameraCut
    && m_apLastFrame + 1u == m_inputs.frameIndex && std::memcmp(&key, &m_apHistoryKey, sizeof(key)) == 0;
  args.apHistoryReset = historyUsable ? 0u : 1u;
  m_apHistoryKey = key;

  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);

  // ---- far field ----
  // Takes in the far-field counts of earlier frames that have come back. The last frame's count is
  // copied out and the counter cleared here rather than after the integration, so the transfers land
  // among this frame's bakes instead of between the screen passes. Without a free readback slot, that
  // count is dropped.
  for (uint32_t i = 0; i < kApFarUsageSlots; ++i) {
    uint32_t usage[4];
    if (m_apFarUsagePending[i] && rec.gpu().readBuffer(m_apFarUsageReadback[i].handle, usage, sizeof(usage))) {
      m_apFarUsagePending[i] = false;
      m_apFarIdleFrames = usage[0] == 0u ? std::min(m_apFarIdleFrames + 1u, kApFarIdleFrames) : 0u;
      if (m_settings.cloudProfilingLog && m_inputs.frameIndex % 120u == 0u) {
        logInfo(format("[AP far] columns=", usage[0], " idleFrames=", m_apFarIdleFrames));
      }
    }
  }
  if (m_apFarUsageCounted) {
    m_apFarUsageCounted = false;
    for (uint32_t i = 0; i < kApFarUsageSlots; ++i) {
      if (!m_apFarUsagePending[i]) {
        rec.gpu().copyBuffer(m_apFarUsageReadback[i].handle, 0, m_apFarUsage.handle, 0, 16u);
        m_apFarUsagePending[i] = true;
        break;
      }
    }
  }
  {
    // A partial write (the buffer has a tail pad), so a host may update it in place.
    const uint32_t zero[4] = { 0u, 0u, 0u, 0u };
    rec.gpu().updateBuffer(m_apFarUsage.handle, 0, sizeof(zero), zero);
  }
  // A far field nothing has read for a while is refreshed every kApFarIdlePeriod frames, so the
  // view that next needs it starts from one at most that old and is current again once the count
  // comes back.
  // The v3 haze reads no far field in an interior (hazeInterior), so with hazeSkipEmptyInterior it is idle there from
  // the first frame on.
  const bool farUnread = m_settings.hazeSkipEmptyInterior && args.apHazeMode != 0u && args.hazeInterior != 0u
    && args.apDebugView == 0u;
  const bool farIdle = m_apFarValid && !m_inputs.cameraCut && (m_apFarIdleFrames >= kApFarIdleFrames || farUnread);
  if (!farIdle || m_inputs.frameIndex - m_apFarUpdateFrame >= kApFarIdlePeriod) {
    GpuZone inner(rec.gpu(), "Atmosphere AP Far LUT");
    // aerialPerspectiveFarLutInterval above 1 (off at 1): one row of directions in `interval` is rebuilt per frame,
    // in turn; the LUT is world-aligned around the camera, so a turn changes nothing in it and the rest keeps last
    // frames' rows. The whole LUT is rebuilt while it holds nothing usable: first, after a cut, a history reset, a
    // frame gap or an idle refresh. It is also rebuilt whole while its inputs move by more than a visible step within
    // one round of turns (bake_turns.h; for the camera's height the step the sky is recalculated at), so a sudden
    // change of sun or weather arrives everywhere at once.
    const uint32_t farInterval = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveFarLutInterval, 1, 4));
    const bool farMoved = bakeTurn(m_bakeDriftSteps, m_farLutSettingsChanged, float(farInterval), 1.0f) != BakeTurn::Part
      || m_cloudAnchorCutThisFrame || m_inputs.worldChanged
      || !(std::fabs(args.apCameraAltitudeKm - m_apFarAltitudeKm) * float(farInterval) <= 0.05f);
    const bool farWhole = farInterval == 1u || !m_apFarValid || m_inputs.cameraCut || args.apHistoryReset != 0u
      || farIdle || farMoved || m_apFarUpdateFrame + 1u != m_inputs.frameIndex;
    m_apFarAltitudeKm = args.apCameraAltitudeKm;
    m_apFarUpdateFrame = m_inputs.frameIndex;
    m_apFarValid = true;
    rec.bindConstants(AP_FAR_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindTexture(AP_FAR_TRANSMITTANCE_INPUT, m_transmittanceLut);
    rec.bindTexture(AP_FAR_MULTISCATTERING_INPUT, m_multiscatteringLut);
    rec.bindSampler(AP_FAR_LUT_SAMPLER, lutSampler);
    rec.bindTexture(AP_FAR_CLOUD_SHADOW_MAP, m_cloudShadowMap);
    rec.bindSampler(AP_FAR_CLOUD_SAMPLER, cloudSampler);
    rec.bindTexture(AP_FAR_SCATTER_OUTPUT, m_apFarScatter);
    rec.bindTexture(AP_FAR_TRANSMITTANCE_OUTPUT, m_apFarTransmittance);
    if (farWhole) {
      m_apFarIntervalPhase = 0u;
      rec.setPass(PassId::aerial_perspective_far);
      rec.dispatch(kApFarSizeX, kApFarSizeY, 1u);  // one group per direction (parallel slice scan)
    } else {
      m_apFarIntervalPhase = (m_apFarIntervalPhase + 1u) % farInterval;
      // ApFarIntervalParams (aerial_perspective_far.comp.slang).
      const uint32_t params[4] = { farInterval, m_apFarIntervalPhase, 0u, 0u };
      rec.bindConstants(AP_FAR_INTERVAL_PARAMS, params, sizeof(params));
      rec.setPass(PassId::aerial_perspective_far_interval);
      rec.dispatch(kApFarSizeX, (kApFarSizeY - m_apFarIntervalPhase + farInterval - 1u) / farInterval, 1u);
    }
  }

  // ---- light cull: every cluster's count is written whenever there are lights ----
  const uint32_t tilesX = args.apLocalLightTilesX;
  const uint32_t tilesY = args.apLocalLightTilesY;
  // Per-slice clusters, then one longer per-tile list over the whole range (the composite's).
  const uint32_t requiredUints = tilesX * tilesY
    * (grid.z * AERIAL_PERSPECTIVE_LIGHT_CLUSTER_STRIDE + AERIAL_PERSPECTIVE_LIGHT_TILE_STRIDE);
  if (!m_apLightClusterBuffer.isValid() || m_apLightClusterCapacity < requiredUints) {
    replaceBuffer(rec, m_apLightClusterBuffer, createBuffer(rec, "Atmosphere AP Light Clusters",
      BufferUsage::Structured, sizeof(uint32_t) * requiredUints));
    m_apLightClusterCapacity = requiredUints;
  }
  if (!m_apLightBuffer.isValid()) {
    // The lighting pass declares the buffer whether or not any light survived.
    replaceBuffer(rec, m_apLightBuffer, createBuffer(rec, "Atmosphere AP Lights",
      BufferUsage::Structured, sizeof(AerialPerspectiveLight) * 64u));
    m_apLightCapacity = 64u;
  }
  if (args.apLocalLightCount != 0u) {
    GpuZone inner(rec.gpu(), "Atmosphere AP Light Cull");
    rec.bindConstants(AP_CULL_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_CULL_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindBuffer(AP_CULL_LIGHTS, m_apLightBuffer);
    rec.bindBuffer(AP_CULL_CLUSTERS, m_apLightClusterBuffer);
    rec.setPass(PassId::aerial_perspective_light_cull);
    rec.dispatch((tilesX + 3u) / 4u, (tilesY + 3u) / 4u, (grid.z + 1u + 3u) / 4u);
    rec.barrier();
  }

  m_apNearArgs = args;
  m_apNearGrid = grid;
  m_apNearFrame = m_inputs.frameIndex;
  m_apNearPending = true;
}

// Froxel lighting and integration, in dispatchPostDepth: every froxel sample stays in front of the
// visible surface in `linearViewZ` (docs/aerial-perspective-v2.md 4.2.2). Without depth (0) they run
// as before, unclamped.
void Renderer::Impl::dispatchAerialPerspectiveNear(PassRecorder& rec, GpuHandle linearViewZ, float missLinearViewZ) {
  m_hazeFarSunValid = false;
  m_hazeLocalShadowValid = false;
  m_hazeSkyShadowValid = false;
  m_hazeSkyUpsample = false;
  m_hazeSkyFilteredValid = false;
  if (!m_apNearPending) {
    return;
  }
  m_apNearPending = false;
  GpuZone zone(rec.gpu(), "Atmosphere Aerial Perspective Near");
  // Haze v3 with Scene Shadows runs the tile depth and the froxel lighting pass below for the sun's
  // visibility (sunOnly: the sun ray every frame) and the sky's (skyWithSun: the sky ray on the froxel's sky
  // turns, every other frame), then the edge-aware filter of the sky visibility, then its own passes. With
  // Local Light Shadows and local lights in
  // view, the same pass also traces one shadow ray per froxel toward a light of its cluster, as legacy
  // does; v3 takes only the resulting visibility (aux B), never the pass's own local in-scatter, and
  // lights the haze with its own closed-form light segments (dispatchHazeV3). The host's light injection
  // stays legacy's.
  const bool hazeV3 = m_apNearArgs.apHazeMode != 0u;
  const bool hazeV3SunShadow = hazeV3 && m_apNearArgs.apSceneShadow != 0u && m_inputs.opaqueTlas != 0;
  // The sky's visibility comes with the sun's, except where the host reports the space sealed: there the
  // haze takes no sky light at all (AtmosphereArgs::hazeSealed), and nothing reads it.
  const bool hazeV3SkyShadow = hazeV3SunShadow && m_apNearArgs.hazeSealed == 0u;
  const bool hazeV3LocalShadow = hazeV3 && m_apNearArgs.apLocalLightShadows != 0u
    && m_apNearArgs.apLocalLightCount != 0u && m_inputs.opaqueTlas != 0;
  AtmosphereArgs nearArgs = m_apNearArgs;
  // Sky visibility on its own cell grid (off by default): the lighting pass leaves aux R alone and the
  // froxel filter fills it from the cells. Switching between the two resets the froxel history, whose R is stale
  // under the cells.
  ApGrid skyCells {};
  const bool skyOnCells = hazeV3SkyShadow && hazeSkyGrid(m_apNearGrid, skyCells);
  if (skyOnCells != m_hazeSkyCellsLast) {
    nearArgs.apHistoryReset = 1u;
  }
  m_hazeSkyCellsLast = skyOnCells;
  if (!skyOnCells && m_hazeSkyVis[0].isValid()) {
    for (uint32_t i = 0; i < 2; ++i) {
      replaceTexture(rec, m_hazeSkyVis[i], Texture {});
      replaceTexture(rec, m_hazeSkyTileDepth[i], Texture {});
    }
    m_hazeSkyHistoryValid = false;
  }
  if (!(skyOnCells && m_settings.hazeSkyVisibilityCellFilter) && m_hazeSkyFiltered.isValid()) {
    replaceTexture(rec, m_hazeSkyFiltered, Texture {});
  }
  if (hazeV3) {
    if (!hazeV3LocalShadow) {
      nearArgs.apLocalLightCount = 0u;
      nearArgs.apLocalLightShadows = 0u;
    }
    nearArgs.apHostLightInjection = 0u;
  }
  const AtmosphereArgs& args = nearArgs;
  const ApGrid grid = m_apNearGrid;
  const bool packed = apPackedVisibility(args);
  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);

  // The passes declare the depth whether or not the host has one.
  if (linearViewZ == 0 && !m_apNoDepth.isValid()) {
    replaceTexture(rec, m_apNoDepth, createTexture(rec, "Atmosphere AP No Depth", TextureType::Tex2D,
      Format::R32Float, 1, 1, 1, 1));
    const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    rec.gpu().clearTexture(m_apNoDepth.handle, zero);
  }
  const GpuHandle depth = linearViewZ != 0 ? linearViewZ : m_apNoDepth.handle;
  // ApSurfaceArgs (lib/aerial_perspective.slangh).
  const float surfaceArgs[4] = { linearViewZ != 0 ? 1.0f : 0.0f, missLinearViewZ, 0.0f, 0.0f };

  // Covers the cull pass's clusters and the host's linear view Z write.
  rec.barrier();

  // The host's linear view Z is at the render resolution. Without it the 1x1 stand-in is read.
  const uint32_t hazeWidth = linearViewZ != 0 ? std::max(m_inputs.renderWidth, 1u) : 1u;
  const uint32_t hazeHeight = linearViewZ != 0 ? std::max(m_inputs.renderHeight, 1u) : 1u;
  if (!hazeV3 && m_hazeRollNoise.isValid()) {
    releaseHazeRollNoise(rec);
  }
  // hazeLitMediumInterval's pair outside v3 (dispatchHazeV3 releases it when the option turns off).
  if (!hazeV3 && (m_hazeLitPrevious.isValid() || m_hazeLitFlags[0].isValid())) {
    replaceTexture(rec, m_hazeLitPrevious, Texture {});
    for (uint32_t i = 0; i < 2; ++i) {
      replaceTexture(rec, m_hazeLitFlags[i], Texture {});
    }
    m_hazeLitIntervalValid = false;
    m_hazeLitLastReuse = false;
  }
  const bool sunMapWanted = hazeSunMapWanted(args, m_apNearGrid, hazeV3SunShadow);
  if (!sunMapWanted && (m_hazeSunMap[0].isValid() || m_hazeSunMapStats.isValid())) {
    releaseHazeSunMap(rec);
  }
  // hazeSkipEmptyInterior: an interior without fog has nothing to light. The integrated volume holds empty air once one
  // such frame has written it (dispatchHazeV3), and stays as it is. Only the sky's visibility still has a reader, the
  // host's particles, so the passes that measure it keep running.
  const bool emptyAir = hazeInteriorEmpty(m_apNearArgs);
  if (hazeV3 && ((!hazeV3SunShadow && !hazeV3LocalShadow) || (emptyAir && !hazeV3SkyShadow))) {
    m_apLightingStale = true;
    dispatchHazeV3(rec, depth, hazeWidth, hazeHeight, surfaceArgs, false, false, false);
    return;
  }
  // With the sky on its own cells the lighting pass measures the sun and the lamps only, for the fog alone.
  const bool skipLighting = emptyAir && skyOnCells;

  // ---- sun shadow map (hazeSunShadowMap, off by default): one phase of the map being built ----
  // The tile depth below is independent of it; the barrier after the tile depth covers both for the lighting pass.
  const bool sunMapRead = sunMapWanted && !skipLighting && dispatchHazeSunMap(rec, args, m_apNearGrid);

  // ---- tile depth: the deepest surface of every column's screen tile ----
  // Paired with the lighting history: the spare one keeps the previous frame's.
  const uint32_t current = m_apHistoryIndex ^ 1u;
  {
    GpuZone inner(rec.gpu(), "Atmosphere AP Tile Depth");
    rec.bindConstants(AP_TILE_DEPTH_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_TILE_DEPTH_SURFACE_ARGS, surfaceArgs, sizeof(surfaceArgs));
    rec.bindTexture(AP_TILE_DEPTH_LINEAR_VIEW_Z, depth);
    rec.bindTexture(AP_TILE_DEPTH_OUTPUT, m_apTileDepth[current]);
    rec.setPass(PassId::aerial_perspective_tile_depth);
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, 1u);
  }
  rec.barrier();

  // ---- hidden depth: the tile depth's maximum over the columns a froxel's readers reach ----
  // The composite's bilinear aux taps reach one column, the local-light filter (when it runs) its
  // radius more.
  // The filter's sky radius applies under v3 only: legacy filters its sky visibility in its integration.
  const uint32_t localFilterRadius = static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveLocalLightFilterRadius, 0, 2));
  const bool localFilter = localFilterRadius > 0u && args.apLocalLightCount != 0u && args.apLocalLightShadows != 0u
    && m_inputs.opaqueTlas != 0;
  const uint32_t skyFilterRadius = hazeV3SkyShadow && !skyOnCells
    ? static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveSkyFilterRadius, 0, 2)) : 0u;
  // The sun visibility's filter (v3 with Scene Shadows only). Not under debug views 9 and 10, which put the surface
  // clamp's share in aux A.
  const bool clampView = args.apDebugView == 9u || args.apDebugView == 10u;  // kApDebugViewSurfaceClamp, kApDebugViewSurfaceGuard
  const uint32_t sunFilterRadius = hazeV3SunShadow && !clampView
    ? static_cast<uint32_t>(std::clamp(m_settings.aerialPerspectiveSunFilterRadius, 0, 2)) : 0u;
  const uint32_t filterReach = std::max(std::max(localFilter ? localFilterRadius : 0u, skyFilterRadius), sunFilterRadius);
  if (m_settings.aerialPerspectiveSkipHiddenFroxels && !skipLighting) {
    GpuZone inner(rec.gpu(), "Atmosphere AP Hidden Depth");
    const float dilateArgs[4] = { surfaceArgs[0], surfaceArgs[1], float(1u + filterReach), 0.0f };
    rec.bindConstants(AP_TILE_DEPTH_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_TILE_DEPTH_SURFACE_ARGS, dilateArgs, sizeof(dilateArgs));
    rec.bindTexture(AP_TILE_DEPTH_INPUT, m_apTileDepth[current]);
    rec.bindTexture(AP_TILE_DEPTH_OUTPUT, m_apHiddenDepth);
    rec.setPass(PassId::aerial_perspective_tile_depth_dilate);
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, 1u);
    rec.barrier();
  }

  // ---- froxel lighting: previous history -> current ----
  if (!skipLighting) {
    GpuZone inner(rec.gpu(), "Atmosphere AP Froxel Lighting");
    const bool traced = m_inputs.opaqueTlas != 0
      && (args.apSceneShadow != 0u || (args.apLocalLightShadows != 0u && args.apLocalLightCount != 0u));
    AtmosphereArgs lightingAtmosphere = args;
    if (m_apLightingStale) {
      lightingAtmosphere.apHistoryReset = 1u;
    }
    rec.bindConstants(AP_LIGHTING_ATMOSPHERE_ARGS, &lightingAtmosphere, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_LIGHTING_CAMERA, &m_inputs.camera, sizeof(Camera));
    if (traced) {
      rec.bindAccelerationStructure(AP_LIGHTING_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
    }
    rec.bindBuffer(AP_LIGHTING_LIGHTS, m_apLightBuffer);
    rec.bindBuffer(AP_LIGHTING_CLUSTERS, m_apLightClusterBuffer);
    // The packed layout (v3) reads and writes no lighting volume; the stand-ins fill its bindings.
    rec.bindTexture(AP_LIGHTING_HISTORY, packed ? m_apVolumeStandIn : m_apFroxelLighting[m_apHistoryIndex]);
    rec.bindTexture(AP_LIGHTING_HISTORY_AUX, m_apFroxelAux[m_apHistoryIndex]);
    rec.bindSampler(AP_LIGHTING_SAMPLER, lutSampler);
    rec.bindTexture(AP_LIGHTING_OUTPUT, packed ? m_apLightingOutputStandIn : m_apFroxelLighting[current]);
    rec.bindTexture(AP_LIGHTING_OUTPUT_AUX, m_apFroxelAux[current]);
    rec.bindTexture(AP_LIGHTING_INJECTION, packed ? m_apVolumeStandIn : m_apLightInjection);
    rec.bindTexture(AP_LIGHTING_LINEAR_VIEW_Z, depth);
    rec.bindConstants(AP_LIGHTING_SURFACE_ARGS, surfaceArgs, sizeof(surfaceArgs));
    rec.bindTexture(AP_LIGHTING_TILE_DEPTH, m_apTileDepth[current]);
    rec.bindTexture(AP_LIGHTING_HISTORY_TILE_DEPTH, m_apTileDepth[m_apHistoryIndex]);
    rec.bindTexture(AP_LIGHTING_HIDDEN_DEPTH, m_apHiddenDepth);
    // ApLightingArgs (aerial_perspective_froxel_lighting.comp.slang).
    struct {
      uint32_t skyEveryFrameWithoutSun, penumbraEveryFrame;
      float disagreementWeight, edgeMargin;
      float revealAge;
      uint32_t revealUncovered, holdMovedSamples, skipHidden;
      uint32_t hashedTurnPhase, sunOnly, skyWithSun, localVisibilityOnly;
      uint32_t packedVisibility, pad13, pad14, pad15;
    } lightingArgs {};
    lightingArgs.skyEveryFrameWithoutSun = m_settings.aerialPerspectiveSkyEveryFrameWithoutSun ? 1u : 0u;
    lightingArgs.penumbraEveryFrame = m_settings.aerialPerspectivePenumbraEveryFrame ? 1u : 0u;
    lightingArgs.disagreementWeight = std::clamp(m_settings.aerialPerspectiveDisagreementWeight, 0.0f, 1.0f);
    lightingArgs.edgeMargin = std::clamp(m_settings.aerialPerspectiveEdgeHistoryMargin, 0.0f, 0.5f);
    lightingArgs.revealAge = float(std::clamp(m_settings.aerialPerspectiveRevealHistoryFrames, 0, 255));
    lightingArgs.revealUncovered = m_settings.aerialPerspectiveFastReveal ? 1u : 0u;
    lightingArgs.holdMovedSamples = m_settings.aerialPerspectiveSilhouetteFix ? 1u : 0u;
    lightingArgs.skipHidden = m_settings.aerialPerspectiveSkipHiddenFroxels ? 1u : 0u;
    lightingArgs.hashedTurnPhase = m_settings.aerialPerspectiveHashedTurnPhase ? 1u : 0u;
    // v3 takes the sun every frame, and the sky on its turns when traced. With hazeSunRaysEveryFrame off and the sky
    // traced, sun and sky alternate as in legacy (penumbra froxels still every frame).
    // With the sky on its cells the lighting pass traces no sky: the sun every frame, aux R kept as it was.
    lightingArgs.sunOnly = hazeV3 && !(hazeV3SkyShadow && !skyOnCells && !m_settings.hazeSunRaysEveryFrame) ? 1u : 0u;
    lightingArgs.skyWithSun = hazeV3SkyShadow && !skyOnCells ? 1u : 0u;
    // v3 lights its froxels in the lit medium: of the local lights it reads only their visibility (aux B).
    lightingArgs.localVisibilityOnly = hazeV3 ? 1u : 0u;
    // The sun's history in aux A and no lighting volume (apPackedVisibility).
    lightingArgs.packedVisibility = packed ? 1u : 0u;
    rec.bindConstants(AP_LIGHTING_PARAMS, &lightingArgs, sizeof(lightingArgs));
    if (traced && sunMapRead) {
      // The sun's visibility from the front sun shadow map where it covers the sample (the ray elsewhere).
      rec.bindTexture(AP_LIGHTING_SUN_MAP, m_hazeSunMap[m_hazeSunMapFront]);
      rec.bindConstants(AP_LIGHTING_SUN_MAP_ARGS, &m_hazeSunMapArgs[m_hazeSunMapFront], sizeof(HazeSunMapArgs));
      rec.bindBuffer(AP_LIGHTING_SUN_MAP_STATS, m_hazeSunMapStats);
      rec.setPass(PassId::aerial_perspective_froxel_lighting_traced_sunmap);
    } else {
      rec.setPass(traced ? PassId::aerial_perspective_froxel_lighting_traced : PassId::aerial_perspective_froxel_lighting);
    }
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, grid.z);
  }
  rec.barrier();

  m_apLightingStale = skipLighting;

  if (hazeV3) {
    // The lit medium reads this frame's sun visibility (lighting A), sky visibility (aux R) and local-light
    // visibility (aux B); the legacy integration does not run. The filter runs over the sky visibility (when
    // traced) and the local-light visibility (with local shadows), edge-aware, into the spare aux volume, and
    // the lit medium, the composite's per-pixel glow and its reflected segments read that filtered copy, so
    // the froxels and the glow they hand over to agree.
    m_apAuxOutputIndex = current;
    const uint32_t localRadius = hazeV3LocalShadow && localFilter && !skipLighting ? localFilterRadius : 0u;
    const uint32_t sunRadius = skipLighting ? 0u : sunFilterRadius;
    m_hazeSunFiltered = false;
    if (skyOnCells) {
      dispatchHazeSkyVisibility(rec, args, skyCells, depth, surfaceArgs);
    }
    const float pinholes = hazeV3SkyShadow ? std::clamp(m_settings.hazeSkyVisibilityPinholes, 0.0f, 0.5f) : 0.0f;
    if (localRadius > 0u || skyFilterRadius > 0u || sunRadius > 0u || m_hazeSkyUpsample || pinholes > 0.0f) {
      dispatchApFroxelFilter(rec, args, grid, current, localRadius, skyFilterRadius, sunRadius, pinholes);
      rec.barrier();
      m_hazeSunFiltered = sunRadius > 0u;
    }
    m_apHistoryIndex = current;
    m_apHistoryValid = true;
    m_apLastFrame = m_apNearFrame;
    m_hazeLocalShadowValid = hazeV3LocalShadow && !skipLighting;
    m_hazeSkyShadowValid = hazeV3SkyShadow;
    dispatchHazeV3(rec, depth, hazeWidth, hazeHeight, surfaceArgs, hazeV3SunShadow && !skipLighting,
                   hazeV3LocalShadow && !skipLighting, hazeV3SkyShadow);
    // The far sun shadow is the far fog's and the far air's, which an interior does not have.
    if (hazeV3SunShadow && !(m_settings.hazeSkipEmptyInterior && args.hazeInterior != 0u)) {
      dispatchHazeFarSun(rec, depth, surfaceArgs);
    }
    return;
  }

  // ---- local-light visibility filter: current aux -> the spare one ----
  // The spare volume held the history this frame's lighting pass has just read, so it is free until
  // the next lighting pass writes it. The outputs name the filtered copy; the next frame's history
  // stays the unfiltered current volume.
  m_apAuxOutputIndex = current;
  if (localFilter) {
    dispatchApFroxelFilter(rec, args, grid, current, localFilterRadius, 0u);
  }

  // ---- froxel integration ----
  // The integration also counts the columns whose pixels take the far field. The next beginFrame
  // copies the count out and clears the counter (dispatchAerialPerspective).
  {
    GpuZone inner(rec.gpu(), "Atmosphere AP Froxel Integration");
    rec.bindConstants(AP_INTEGRATE_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_INTEGRATE_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindTexture(AP_INTEGRATE_TRANSMITTANCE_INPUT, m_transmittanceLut);
    rec.bindTexture(AP_INTEGRATE_MULTISCATTERING_INPUT, m_multiscatteringLut);
    rec.bindSampler(AP_INTEGRATE_LUT_SAMPLER, lutSampler);
    rec.bindTexture(AP_INTEGRATE_LIGHTING, m_apFroxelLighting[current]);
    rec.bindTexture(AP_INTEGRATE_LIGHTING_AUX, m_apFroxelAux[current]);
    rec.bindTexture(AP_INTEGRATE_CLOUD_SHADOW_MAP, m_cloudShadowMap);
    rec.bindSampler(AP_INTEGRATE_CLOUD_SAMPLER, cloudSampler);
    rec.bindTexture(AP_INTEGRATE_OUTPUT, m_apNearScatter);
    rec.bindTexture(AP_INTEGRATE_TILE_DEPTH, m_apTileDepth[current]);
    rec.bindBuffer(AP_INTEGRATE_FAR_USAGE, m_apFarUsage);
    rec.setPass(PassId::aerial_perspective_froxel_integrate);
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, 1u);
  }
  m_apFarUsageCounted = true;

  m_apHistoryIndex = current;
  m_apHistoryValid = true;
  m_apLastFrame = m_apNearFrame;
}

// The froxel visibility filter (aerial_perspective_froxel_filter): this frame's aux volume (m_apFroxelAux at
// `current`) into the spare one with B over localRadius and R over skyRadius froxels, edge-aware against this
// frame's tile depth. The outputs then name the filtered copy; the next frame's history stays the unfiltered
// current volume.
void Renderer::Impl::dispatchApFroxelFilter(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid,
                                            uint32_t current, uint32_t localRadius, uint32_t skyRadius,
                                            uint32_t sunRadius, float pinholes) {
  GpuZone inner(rec.gpu(), "Atmosphere AP Froxel Filter");
  // ApFilterArgs (aerial_perspective_froxel_filter.comp.slang).
  uint32_t filterArgs[8] = { localRadius, grid.x, grid.y, grid.z, skyRadius,
                             m_settings.aerialPerspectiveEdgeAwareFilter ? 1u : 0u, sunRadius, 0u };
  std::memcpy(&filterArgs[7], &pinholes, sizeof(pinholes));
  rec.bindConstants(AP_FILTER_ARGS, filterArgs, sizeof(filterArgs));
  rec.bindConstants(AP_FILTER_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(AP_FILTER_INPUT, m_apFroxelAux[current]);
  rec.bindTexture(AP_FILTER_OUTPUT, m_apFroxelAux[current ^ 1u]);
  rec.bindTexture(AP_FILTER_TILE_DEPTH, m_apTileDepth[current]);
  if (m_hazeSkyUpsample) {
    // Haze v3 with its sky on the cell grid (dispatchHazeSkyVisibility ran this frame): R from the cells.
    rec.bindTexture(AP_FILTER_SKY_VISIBILITY, m_hazeSkyFilteredValid ? m_hazeSkyFiltered : m_hazeSkyVis[m_hazeSkyIndex]);
    rec.bindTexture(AP_FILTER_SKY_TILE_DEPTH, m_hazeSkyTileDepth[m_hazeSkyIndex]);
    rec.setPass(PassId::aerial_perspective_froxel_filter_sky_upsample);
  } else {
    rec.setPass(PassId::aerial_perspective_froxel_filter);
  }
  rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, grid.z);
  m_apAuxOutputIndex = current ^ 1u;
}

void Renderer::Impl::ensureHazeV3Resources(PassRecorder& rec, const ApGrid& grid, uint32_t width, uint32_t height,
                                           bool reference, bool sunLobe) {
  const float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
  const Texture& lit = m_hazeLitMedium;
  // With the sun's lobes (args.hazeSunLobe) both volumes hold them in a second half: twice the slices.
  const uint32_t depth = sunLobe ? 2u * grid.z : grid.z;
  if (!(lit.isValid() && lit.desc.width == grid.x && lit.desc.height == grid.y && lit.desc.depth == depth)) {
    replaceTexture(rec, m_hazeLitMedium, createTexture(rec, "Haze v3 Lit Medium", TextureType::Tex3D,
      Format::RGBA16Float, grid.x, grid.y, depth, 1));
    replaceTexture(rec, m_hazeIntegrated, createTexture(rec, "Haze v3 Integrated", TextureType::Tex3D,
      Format::RGBA16Float, grid.x, grid.y, depth, 1));
    m_hazeIntegratedEmpty = false;
    // No other haze v3 volume: the sun-shadow, remainder-share and air-light volumes of the first prototype were
    // allocated and cleared here but no pass read them (about 37 MB at 1080p, 8 px, 96 slices), and are gone.
    if (!m_hazeShapingWhite.isValid()) {
      replaceTexture(rec, m_hazeShapingWhite, createTexture(rec, "Haze v3 Shaping Stand-in", TextureType::Tex2DArray,
        Format::RGBA16Float, 1, 1, 1, 1));
      rec.gpu().clearTexture(m_hazeShapingWhite.handle, one);
    }
  }
  if (!reference) {
    return;
  }
  const Texture& acc = m_hazeRefAccumulation;
  if (!(acc.isValid() && acc.desc.width == width && acc.desc.height == height)) {
    replaceTexture(rec, m_hazeRefAccumulation, createTexture(rec, "Haze v3 Reference Accumulation", TextureType::Tex2D,
      Format::RGBA32Float, width, height, 1, 1));
    m_hazeRefFrames = 0u;
  }
  if (!m_hazeRefProbes.isValid()) {
    const size_t bytes = sizeof(float) * HAZE_REF_PROBES_X * HAZE_REF_PROBES_Y * HAZE_REF_PROBE_FLOATS;
    replaceBuffer(rec, m_hazeRefProbes, createBuffer(rec, "Haze v3 Reference Probes", BufferUsage::Structured, bytes));
    for (Buffer& readback : m_hazeRefProbeReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Haze v3 Reference Probe Readback", BufferUsage::Readback, bytes));
    }
  }
}

// Haze v3 with Scene Shadows and a TLAS: the sun's visibility of the air past the froxel range, per froxel
// column (haze_v3_far_sun, lib/haze_v3.slangh). The composite scales the far fog's and the far air's sun light
// by it (hazeFarSunVisibility), so a low sun behind a ridge beyond the range no longer lights the air in front
// of the ridge's shaded face.
void Renderer::Impl::dispatchHazeFarSun(PassRecorder& rec, GpuHandle depth, const float surfaceArgs[4]) {
  const ApGrid grid = m_apNearGrid;
  const Texture& t = m_hazeFarSun;
  bool created = false;
  if (!(t.isValid() && t.desc.width == grid.x && t.desc.height == grid.y)) {
    replaceTexture(rec, m_hazeFarSun, createTexture(rec, "Haze v3 Far Sun", TextureType::Tex3D,
      Format::RGBA16Float, grid.x, grid.y, HAZE_FAR_SUN_SAMPLES + 1u, 1));
    created = true;
  }
  // hazeFarSunInterval above 1: one phase of an interval x interval column pattern traces per frame, the rest keep
  // last frame's values (haze_v3_far_sun_interval). Every column traces when the volume holds nothing usable.
  const uint32_t interval = static_cast<uint32_t>(std::clamp(m_settings.hazeFarSunInterval, 1, 4));
  const bool traceAll = created || m_apNearArgs.apHistoryReset != 0u || m_hazeFarSunLastFrame + 1u != m_apNearFrame;
  m_hazeFarSunLastFrame = m_apNearFrame;
  GpuZone inner(rec.gpu(), "Haze v3 Far Sun");
  rec.bindConstants(HAZE_FAR_SUN_ATMOSPHERE_ARGS, &m_apNearArgs, sizeof(AtmosphereArgs));
  rec.bindConstants(HAZE_FAR_SUN_CAMERA, &m_inputs.camera, sizeof(Camera));
  rec.bindTexture(HAZE_FAR_SUN_LINEAR_VIEW_Z, depth);
  rec.bindConstants(HAZE_FAR_SUN_SURFACE_ARGS, surfaceArgs, sizeof(float) * 4u);
  rec.bindAccelerationStructure(HAZE_FAR_SUN_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
  rec.bindTexture(HAZE_FAR_SUN_OUTPUT, m_hazeFarSun);
  if (interval > 1u) {
    // HazeFarSunParams (haze_v3_far_sun.comp.slang).
    const uint32_t params[4] = { interval, m_apNearFrame % (interval * interval), traceAll ? 1u : 0u, 0u };
    rec.bindConstants(HAZE_FAR_SUN_PARAMS, params, sizeof(params));
    rec.setPass(PassId::haze_v3_far_sun_interval);
  } else {
    rec.setPass(PassId::haze_v3_far_sun);
  }
  rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, 1u);
  rec.barrier();
  m_hazeFarSunValid = true;
}

// The per-block fog volume mask (haze_v3_volume_mask): for every block of the lit pass, which volumes may touch
// it, at most HAZE_VOLUME_BLOCK_CAP. Runs only while a volume is in view; the lit pass reads no mask otherwise.
// The pass counts the blocks where the cap left a volume out; the count comes back a few frames late
// (FrameOutputs::fogVolumeBlocksOverCap).
void Renderer::Impl::dispatchHazeVolumeMask(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid) {
  const uint32_t blocks = args.apLocalLightTilesX * args.apLocalLightTilesY * grid.z;
  if (!m_hazeVolumeMask.isValid() || m_hazeVolumeMaskCapacity < blocks) {
    // The lit pass declares it whether or not a volume is in view.
    replaceBuffer(rec, m_hazeVolumeMask, createBuffer(rec, "Haze v3 Volume Mask",
      BufferUsage::Structured, sizeof(uint32_t) * 2u * std::max(blocks, 1u)));
    m_hazeVolumeMaskCapacity = blocks;
  }
  if (!m_hazeVolumeMaskStats.isValid()) {
    replaceBuffer(rec, m_hazeVolumeMaskStats, createBuffer(rec, "Haze v3 Volume Mask Stats",
      BufferUsage::Structured, sizeof(uint32_t) * HAZE_VOLUME_MASK_STATS_COUNT));
    for (Buffer& readback : m_hazeVolumeMaskStatsReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Haze v3 Volume Mask Stats Readback",
        BufferUsage::Readback, sizeof(uint32_t) * HAZE_VOLUME_MASK_STATS_COUNT));
    }
  }
  for (uint32_t i = 0; i < kHazeVolumeMaskStatSlots; ++i) {
    uint32_t counts[HAZE_VOLUME_MASK_STATS_COUNT];
    if (m_hazeVolumeMaskStatsPending[i] && rec.gpu().readBuffer(m_hazeVolumeMaskStatsReadback[i].handle, counts, sizeof(counts))) {
      m_hazeVolumeMaskStatsPending[i] = false;
      m_hazeVolumeBlocksOverCap = counts[HAZE_VOLUME_MASK_STATS_BLOCKS_OVER_CAP];
    }
  }
  if (args.hazeVolumeCount == 0u) {
    m_hazeVolumeBlocksOverCap = 0u;
    return;
  }
  GpuZone inner(rec.gpu(), "Haze v3 Volume Mask");
  // A partial write (the buffer has a tail pad), so a host may update it in place.
  const uint32_t zero[HAZE_VOLUME_MASK_STATS_COUNT] = {};
  rec.gpu().updateBuffer(m_hazeVolumeMaskStats.handle, 0, sizeof(zero), zero);
  rec.bindConstants(HAZE_MASK_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindConstants(HAZE_MASK_CAMERA, &m_inputs.camera, sizeof(Camera));
  rec.bindBuffer(HAZE_MASK_VOLUMES, m_hazeVolumeBuffer);
  rec.bindBuffer(HAZE_MASK_OUTPUT, m_hazeVolumeMask);
  rec.bindBuffer(HAZE_MASK_STATS, m_hazeVolumeMaskStats);
  rec.setPass(PassId::haze_v3_volume_mask);
  rec.dispatch((args.apLocalLightTilesX + 3u) / 4u, (args.apLocalLightTilesY + 3u) / 4u, (grid.z + 3u) / 4u);
  rec.barrier();
  // Without a free readback slot this frame's count is dropped.
  for (uint32_t i = 0; i < kHazeVolumeMaskStatSlots; ++i) {
    if (!m_hazeVolumeMaskStatsPending[i]) {
      rec.gpu().copyBuffer(m_hazeVolumeMaskStatsReadback[i].handle, 0, m_hazeVolumeMaskStats.handle, 0,
                           sizeof(uint32_t) * HAZE_VOLUME_MASK_STATS_COUNT);
      m_hazeVolumeMaskStatsPending[i] = true;
      break;
    }
  }
}

// Haze v3 sky visibility on its own cell grid: cells max(froxel size, hazeSkyVisibilityCellPixels) pixels
// wide over the render resolution, min(froxel slices, hazeSkyVisibilitySlices) slices (at least 16) over the same
// slice distribution. False (today's sky on the froxel grid) while both options are 0.
bool Renderer::Impl::hazeSkyGrid(const ApGrid& grid, ApGrid& cells) const {
  const int cellOption = m_settings.hazeSkyVisibilityCellPixels;
  const int sliceOption = m_settings.hazeSkyVisibilitySlices;
  if (cellOption <= 0 && sliceOption <= 0) {
    return false;
  }
  uint32_t width = m_inputs.renderWidth;
  uint32_t height = m_inputs.renderHeight;
  if (width == 0u || height == 0u) {
    width = m_inputs.camera.resolution.x;
    height = m_inputs.camera.resolution.y;
  }
  const int froxelSize = std::clamp(m_settings.aerialPerspectiveFroxelSizePixels, 2, 64);
  const uint32_t size = static_cast<uint32_t>(std::clamp(std::max(froxelSize, cellOption), 2, 64));
  cells = grid;
  cells.x = std::min(std::max((width + size - 1u) / size, 1u), grid.x);
  cells.y = std::min(std::max((height + size - 1u) / size, 1u), grid.y);
  cells.z = sliceOption > 0 ? std::clamp(static_cast<uint32_t>(sliceOption), std::min(16u, grid.z), grid.z) : grid.z;
  return true;
}

// The sky part of the froxel lighting pass on the cell grid: the tile depth over the cells' screen tiles, then
// haze_v3_sky_visibility with its own history pair. The pass reads AtmosphereArgs with the cell grid in place of
// the froxel grid, so every froxel helper works on cells. The froxel filter then upsamples it into aux R.
void Renderer::Impl::dispatchHazeSkyVisibility(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& cells,
                                               GpuHandle depth, const float surfaceArgs[4]) {
  bool reset = !m_hazeSkyHistoryValid || m_hazeSkyLastFrame + 1u != m_apNearFrame || args.apHistoryReset != 0u;
  const Texture& t = m_hazeSkyVis[0];
  if (!(t.isValid() && t.desc.width == cells.x && t.desc.height == cells.y && t.desc.depth == cells.z)) {
    for (uint32_t i = 0; i < 2; ++i) {
      replaceTexture(rec, m_hazeSkyVis[i], createTexture(rec, i == 0 ? "Haze v3 Sky Visibility 0" : "Haze v3 Sky Visibility 1",
        TextureType::Tex3D, Format::RG16Float, cells.x, cells.y, cells.z, 1));
      // RG32F: kApNoSurface (1e30) does not fit a half.
      replaceTexture(rec, m_hazeSkyTileDepth[i], createTexture(rec,
        i == 0 ? "Haze v3 Sky Tile Depth 0" : "Haze v3 Sky Tile Depth 1", TextureType::Tex2D, Format::RG32Float,
        cells.x, cells.y, 1, 1));
    }
    reset = true;
  }
  AtmosphereArgs cellArgs = args;
  cellArgs.apFroxelSizeX = cells.x;
  cellArgs.apFroxelSizeY = cells.y;
  cellArgs.apFroxelSlices = cells.z;
  cellArgs.apHistoryReset = reset ? 1u : 0u;
  const uint32_t current = m_hazeSkyIndex ^ 1u;
  GpuZone zone(rec.gpu(), "Haze v3 Sky Visibility");
  {
    rec.bindConstants(AP_TILE_DEPTH_ATMOSPHERE_ARGS, &cellArgs, sizeof(AtmosphereArgs));
    rec.bindConstants(AP_TILE_DEPTH_SURFACE_ARGS, surfaceArgs, sizeof(float) * 4u);
    rec.bindTexture(AP_TILE_DEPTH_LINEAR_VIEW_Z, depth);
    rec.bindTexture(AP_TILE_DEPTH_OUTPUT, m_hazeSkyTileDepth[current]);
    rec.setPass(PassId::aerial_perspective_tile_depth);
    rec.dispatch((cells.x + 7u) / 8u, (cells.y + 7u) / 8u, 1u);
  }
  rec.barrier();
  // HazeSkyVisibilityParams (haze_v3_sky_visibility.comp.slang).
  struct {
    uint32_t penumbraEveryFrame;
    float disagreementWeight, edgeMargin, revealAge;
    uint32_t revealUncovered, holdMovedSamples, skipHidden, hashedTurnPhase;
  } params {};
  params.penumbraEveryFrame = m_settings.aerialPerspectivePenumbraEveryFrame ? 1u : 0u;
  params.disagreementWeight = std::clamp(m_settings.aerialPerspectiveDisagreementWeight, 0.0f, 1.0f);
  params.edgeMargin = std::clamp(m_settings.aerialPerspectiveEdgeHistoryMargin, 0.0f, 0.5f);
  params.revealAge = float(std::clamp(m_settings.aerialPerspectiveRevealHistoryFrames, 0, 255));
  params.revealUncovered = m_settings.aerialPerspectiveFastReveal ? 1u : 0u;
  params.holdMovedSamples = m_settings.aerialPerspectiveSilhouetteFix ? 1u : 0u;
  params.skipHidden = m_settings.aerialPerspectiveSkipHiddenFroxels ? 1u : 0u;
  params.hashedTurnPhase = m_settings.aerialPerspectiveHashedTurnPhase ? 1u : 0u;
  rec.bindConstants(HAZE_SKY_VIS_ATMOSPHERE_ARGS, &cellArgs, sizeof(AtmosphereArgs));
  rec.bindConstants(HAZE_SKY_VIS_CAMERA, &m_inputs.camera, sizeof(Camera));
  rec.bindAccelerationStructure(HAZE_SKY_VIS_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
  rec.bindTexture(HAZE_SKY_VIS_HISTORY, m_hazeSkyVis[m_hazeSkyIndex]);
  rec.bindSampler(HAZE_SKY_VIS_SAMPLER, sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge));
  rec.bindTexture(HAZE_SKY_VIS_OUTPUT, m_hazeSkyVis[current]);
  rec.bindTexture(HAZE_SKY_VIS_LINEAR_VIEW_Z, depth);
  rec.bindConstants(HAZE_SKY_VIS_SURFACE_ARGS, surfaceArgs, sizeof(float) * 4u);
  rec.bindTexture(HAZE_SKY_VIS_TILE_DEPTH, m_hazeSkyTileDepth[current]);
  rec.bindTexture(HAZE_SKY_VIS_HISTORY_TILE_DEPTH, m_hazeSkyTileDepth[m_hazeSkyIndex]);
  rec.bindConstants(HAZE_SKY_VIS_PARAMS, &params, sizeof(params));
  rec.setPass(PassId::haze_v3_sky_visibility);
  rec.dispatch((cells.x + 7u) / 8u, (cells.y + 7u) / 8u, cells.z);
  rec.barrier();
  m_hazeSkyIndex = current;
  m_hazeSkyHistoryValid = true;
  m_hazeSkyLastFrame = m_apNearFrame;
  m_hazeSkyUpsample = true;
  if (m_settings.hazeSkyVisibilityCellFilter) {
    dispatchHazeSkyCellFilter(rec, cellArgs, cells);
  }
}

// hazeSkyVisibilityCellFilter: an edge-aware 3x3 tent over this frame's cells (haze_v3_sky_cell_filter) into
// m_hazeSkyFiltered, which the upsample then reads. The cells themselves stay unfiltered as the next frame's history.
void Renderer::Impl::dispatchHazeSkyCellFilter(PassRecorder& rec, const AtmosphereArgs& cellArgs, const ApGrid& cells) {
  const Texture& t = m_hazeSkyFiltered;
  if (!(t.isValid() && t.desc.width == cells.x && t.desc.height == cells.y && t.desc.depth == cells.z)) {
    replaceTexture(rec, m_hazeSkyFiltered, createTexture(rec, "Haze v3 Sky Visibility Filtered", TextureType::Tex3D,
      Format::RG16Float, cells.x, cells.y, cells.z, 1));
  }
  GpuZone zone(rec.gpu(), "Haze v3 Sky Cell Filter");
  // HazeSkyCellFilterParams (haze_v3_sky_cell_filter.comp.slang).
  const uint32_t params[4] = { cells.x, cells.y, cells.z, m_settings.aerialPerspectiveEdgeAwareFilter ? 1u : 0u };
  rec.bindConstants(HAZE_SKY_FILTER_ATMOSPHERE_ARGS, &cellArgs, sizeof(AtmosphereArgs));
  rec.bindTexture(HAZE_SKY_FILTER_INPUT, m_hazeSkyVis[m_hazeSkyIndex]);
  rec.bindTexture(HAZE_SKY_FILTER_TILE_DEPTH, m_hazeSkyTileDepth[m_hazeSkyIndex]);
  rec.bindTexture(HAZE_SKY_FILTER_OUTPUT, m_hazeSkyFiltered);
  rec.bindConstants(HAZE_SKY_FILTER_PARAMS, params, sizeof(params));
  rec.setPass(PassId::haze_v3_sky_cell_filter);
  rec.dispatch((cells.x + 7u) / 8u, (cells.y + 7u) / 8u, cells.z);
  rec.barrier();
  m_hazeSkyFilteredValid = true;
}

// Haze v3 sun shadow map (rtx.atmosphere.hazeSunShadowMap; lib/haze_v3_sun_map.h). Mode 1 always, 2 for
// grids of kHazeSunMapAutoFroxels or more, 3 (compare) always; only with Scene Shadows and a TLAS.
namespace {
  constexpr uint64_t kHazeSunMapAutoFroxels = 2000000u;
  constexpr uint32_t kHazeSunMapCascades = 4u;
  // Cascade half-widths as shares of the froxels' farthest distance (outermost: plus the camera's travel).
  constexpr float kHazeSunMapRadius[kHazeSunMapCascades] = { 1.0f / 64.0f, 1.0f / 16.0f, 1.0f / 4.0f, 1.05f };
  // The front map stops being read once the sun has moved this far from the direction it was traced for, and a
  // build in progress restarts.
  constexpr float kHazeSunMapMaxSunDegrees = 0.25f;
  constexpr uint32_t kHazeSunMapStatsLogFrames = 60u;
  vec3 toShaderVec3(const Vector3& v) { return vec3(v.x, v.y, v.z); }
  Vector3 fromShaderVec3(const vec3& v) { return Vector3(v.x, v.y, v.z); }
}

bool Renderer::Impl::hazeSunMapWanted(const AtmosphereArgs& args, const ApGrid& grid, bool sunShadow) const {
  const int mode = m_settings.hazeSunShadowMap;
  if (mode <= 0 || !sunShadow || m_inputs.opaqueTlas == 0 || args.apHazeMode == 0u) {
    return false;
  }
  if (mode == 2) {
    return uint64_t(grid.x) * grid.y * grid.z >= kHazeSunMapAutoFroxels;
  }
  return true;
}

void Renderer::Impl::releaseHazeSunMap(PassRecorder& rec) {
  for (uint32_t i = 0; i < 2; ++i) {
    replaceTexture(rec, m_hazeSunMap[i], Texture {});
  }
  replaceBuffer(rec, m_hazeSunMapStats, Buffer {});
  for (uint32_t i = 0; i < 3; ++i) {
    replaceBuffer(rec, m_hazeSunMapStatsReadback[i], Buffer {});
    m_hazeSunMapStatsPending[i] = false;
  }
  m_hazeSunMapFrontValid = false;
  m_hazeSunMapPhase = 0u;
  m_hazeSunMapStatsSumFrames = 0u;
  std::fill(std::begin(m_hazeSunMapStatsSum), std::end(m_hazeSunMapStatsSum), uint64_t(0));
}

// Compare mode: takes in the counters of earlier frames that came back, logs their sum every
// kHazeSunMapStatsLogFrames frames, then copies last frame's counters out and clears them for this frame.
void Renderer::Impl::readHazeSunMapStats(PassRecorder& rec) {
  for (uint32_t i = 0; i < 3; ++i) {
    uint32_t counts[HAZE_SUN_MAP_STATS_COUNT];
    if (m_hazeSunMapStatsPending[i] && rec.gpu().readBuffer(m_hazeSunMapStatsReadback[i].handle, counts, sizeof(counts))) {
      m_hazeSunMapStatsPending[i] = false;
      for (uint32_t k = 0; k < HAZE_SUN_MAP_STATS_COUNT; ++k) {
        m_hazeSunMapStatsSum[k] += counts[k];
      }
      ++m_hazeSunMapStatsSumFrames;
    }
  }
  if (m_hazeSunMapStatsSumFrames >= kHazeSunMapStatsLogFrames) {
    const uint64_t* s = m_hazeSunMapStatsSum;
    const double covered = double(std::max<uint64_t>(s[0], 1u));
    const double samples = double(std::max<uint64_t>(s[6], 1u));
    logInfo(format("[Haze sun map] compare frames=", m_hazeSunMapStatsSumFrames, " samples=", s[6],
                   " covered=", 100.0 * double(s[0]) / samples, "% rays=", s[1],
                   " disagree=", 100.0 * double(s[2]) / covered, "% leak=", 100.0 * double(s[3]) / covered,
                   "% dark=", 100.0 * double(s[4]) / covered, "% leakAllLit=", 100.0 * double(s[7]) / covered,
                   "% darkAllShadowed=", 100.0 * double(s[8]) / covered, "% meanAbs=", double(s[5]) / 256.0 / covered,
                   " builds=", m_hazeSunMapBuilds));
    m_hazeSunMapStatsSumFrames = 0u;
    std::fill(std::begin(m_hazeSunMapStatsSum), std::end(m_hazeSunMapStatsSum), uint64_t(0));
  }
  if (m_settings.hazeSunShadowMap == 3) {
    for (uint32_t i = 0; i < 3; ++i) {
      if (!m_hazeSunMapStatsPending[i]) {
        rec.gpu().copyBuffer(m_hazeSunMapStatsReadback[i].handle, 0, m_hazeSunMapStats.handle, 0,
                             sizeof(uint32_t) * HAZE_SUN_MAP_STATS_COUNT);
        m_hazeSunMapStatsPending[i] = true;
        break;
      }
    }
  }
  const uint32_t zero[HAZE_SUN_MAP_STATS_COUNT] = {};
  rec.gpu().updateBuffer(m_hazeSunMapStats.handle, 0, sizeof(zero), zero);
}

// The map pass: one interleave phase of the map being built (the back map) per frame, from the split ray pair of
// haze_v3_sun_map. A build freezes the sun direction, the plane's axes and the cascade centres (camera-centred,
// ahead by the camera's travel, snapped to whole texels so the texels stay on world lines while the sun is still)
// and takes hazeSunShadowMapFrames frames; then it becomes the front map the lighting pass reads, and the next
// build starts. No map is read until one is complete, after a camera cut, a history reset or a frame gap, or once
// the sun moved kHazeSunMapMaxSunDegrees from the front map's: the froxels trace their rays meanwhile.
bool Renderer::Impl::dispatchHazeSunMap(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid) {
  const int resolutionOption = m_settings.hazeSunShadowMapResolution;
  const uint32_t n = resolutionOption >= 1536 ? 2048u : resolutionOption >= 768 ? 1024u : 512u;
  const int framesOption = std::clamp(m_settings.hazeSunShadowMapFrames, 1, 16);
  const uint32_t frames = framesOption >= 16 ? 16u : framesOption >= 8 ? 8u : framesOption >= 4 ? 4u
                        : framesOption >= 2 ? 2u : 1u;
  // Interleave: frames = gx x gy.
  const uint32_t gx = frames >= 4u ? 4u : frames;
  const uint32_t gy = frames / gx;
  bool restart = false;
  const Texture& t = m_hazeSunMap[0];
  if (!(t.isValid() && t.desc.width == n)) {
    for (uint32_t i = 0; i < 2; ++i) {
      replaceTexture(rec, m_hazeSunMap[i], createTexture(rec, i == 0 ? "Haze v3 Sun Map 0" : "Haze v3 Sun Map 1",
        TextureType::Tex2DArray, Format::R32Float, n, n, kHazeSunMapCascades, 1));
    }
    m_hazeSunMapFrontValid = false;
    restart = true;
  }
  if (!m_hazeSunMapStats.isValid()) {
    const size_t bytes = sizeof(uint32_t) * HAZE_SUN_MAP_STATS_COUNT;
    replaceBuffer(rec, m_hazeSunMapStats, createBuffer(rec, "Haze v3 Sun Map Stats", BufferUsage::Structured, bytes));
    for (Buffer& readback : m_hazeSunMapStatsReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Haze v3 Sun Map Stats Readback", BufferUsage::Readback, bytes));
    }
  }
  readHazeSunMapStats(rec);

  const bool zUp = args.isZUp != 0u;
  const bool flip = args.flipUpAxis != 0u;
  const Vector3 sunYUp = normalize(Vector3(args.sunDirection.x, args.sunDirection.y, args.sunDirection.z));
  const Vector3 cam = m_apCameraPosition;
  // The positions kept from earlier frames follow a move of the host's world origin.
  const Vector3 origin = m_inputs.hasWorldOrigin ? m_inputs.worldOrigin : Vector3(0.0f, 0.0f, 0.0f);
  const Vector3 originShift = m_hazeSunMapOrigin - origin;
  m_hazeSunMapOrigin = origin;
  m_hazeSunMapLastCamera = m_hazeSunMapLastCamera + originShift;
  for (HazeSunMapArgs& map : m_hazeSunMapArgs) {
    map.anchor = toShaderVec3(fromShaderVec3(map.anchor) + originShift);
  }
  const bool gap = m_inputs.cameraCut || m_hazeSunMapLastFrame + 1u != m_apNearFrame || args.apHistoryReset != 0u;
  const Vector3 velocity = gap ? Vector3(0.0f, 0.0f, 0.0f) : cam - m_hazeSunMapLastCamera;
  m_hazeSunMapLastCamera = cam;
  m_hazeSunMapLastFrame = m_apNearFrame;
  // The lighting pass's own test: a sun below it traces nothing and is unshadowed.
  if (!(sunYUp.y > -0.1f)) {
    m_hazeSunMapFrontValid = false;
    m_hazeSunMapPhase = 0u;
    return false;
  }
  if (gap) {
    m_hazeSunMapFrontValid = false;
    restart = true;
  }
  Vector3 sun = flip ? Vector3(sunYUp.x, -sunYUp.y, sunYUp.z) : sunYUp;
  sun = zUp ? Vector3(sun.x, sun.z, sun.y) : sun;
  const float cosLimit = std::cos(kHazeSunMapMaxSunDegrees * 3.14159265f / 180.0f);
  const uint32_t back = m_hazeSunMapFront ^ 1u;
  const HazeSunMapArgs& front = m_hazeSunMapArgs[m_hazeSunMapFront];
  if (m_hazeSunMapFrontValid && dot(sun, fromShaderVec3(front.sunDirection)) < cosLimit) {
    m_hazeSunMapFrontValid = false;
  }
  if (m_hazeSunMapPhase != 0u
      && (m_hazeSunMapFrames != frames || dot(sun, fromShaderVec3(m_hazeSunMapArgs[back].sunDirection)) < cosLimit)) {
    restart = true;
  }
  if (restart) {
    m_hazeSunMapPhase = 0u;
  }

  HazeSunMapArgs& b = m_hazeSunMapArgs[back];
  if (m_hazeSunMapPhase == 0u) {
    // The froxels' farthest distance: the range is a forward distance, and the frustum's corners reach further.
    float corner = 1.0f;
    const Vector2 corners[] = {
      Vector2(-1.0f, -1.0f), Vector2(1.0f, -1.0f), Vector2(1.0f, 1.0f), Vector2(-1.0f, 1.0f)
    };
    for (const Vector2& c : corners) {
      const Vector4 view = mulColumnMajor(m_inputs.projectionToView, Vector4(c.x, c.y, 1.0f, 1.0f));
      const Vector3 v(view.x, view.y, view.z);
      if (std::fabs(v.z) > 1e-6f) {
        corner = std::max(corner, length(v) / std::fabs(v.z));
      }
    }
    corner = std::min(corner, 4.0f);
    const float reach = grid.range * corner;
    // Where the camera can get to before this map is replaced (built over `frames`, then read for as many).
    const float travel = length(velocity) * float(2u * frames);
    const Vector3 target = cam + velocity * (1.5f * float(frames));
    const Vector3 axis = zUp ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
    const Vector3 reference = std::fabs(dot(axis, sun)) > 0.99f ? Vector3(1.0f, 0.0f, 0.0f) : axis;
    const Vector3 u = normalize(cross(reference, sun));
    const Vector3 v = cross(sun, u);
    b = HazeSunMapArgs {};
    b.sunDirection = toShaderVec3(sun);
    b.planeOffset = 1.05f * reach + travel;
    b.basisU = toShaderVec3(u);
    b.depthRange = 2.2f * reach + 2.0f * travel;
    b.basisV = toShaderVec3(v);
    b.resolution = float(n);
    b.anchor = toShaderVec3(cam);
    b.cascadeCount = float(kHazeSunMapCascades);
    // Along the plane's axes from the world's zero point, so that the texel lines stay when the origin moves.
    const auto along = [&origin](const Vector3& position, const Vector3& direction) {
      return (double(position.x) + origin.x) * direction.x + (double(position.y) + origin.y) * direction.y
           + (double(position.z) + origin.z) * direction.z;
    };
    const double anchorU = along(cam, u);
    const double anchorV = along(cam, v);
    const double targetU = along(target, u);
    const double targetV = along(target, v);
    for (uint32_t c = 0; c < kHazeSunMapCascades; ++c) {
      const double radius = double(kHazeSunMapRadius[c]) * reach + (c + 1u == kHazeSunMapCascades ? travel : 0.0f);
      const double texel = 2.0 * radius / double(n);
      const double cu = std::round(targetU / texel) * texel;
      const double cv = std::round(targetV / texel) * texel;
      b.cascade[c] = vec4(float(cu - anchorU), float(cv - anchorV), float(texel), float(1.0 / texel));
    }
    m_hazeSunMapFrames = frames;
  }
  const uint32_t phase = m_hazeSunMapPhase;
  b.build = uvec4 { phase % gx, phase / gx, gx, gy };
  b.flags = uvec4 { 0u, 0u, 0u, 0u };
  {
    GpuZone zone(rec.gpu(), "Haze v3 Sun Map");
    rec.bindConstants(HAZE_SUN_MAP_ARGS, &b, sizeof(HazeSunMapArgs));
    rec.bindAccelerationStructure(HAZE_SUN_MAP_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
    rec.bindTexture(HAZE_SUN_MAP_OUTPUT, m_hazeSunMap[back]);
    rec.setPass(PassId::haze_v3_sun_map);
    rec.dispatch((n / gx + 7u) / 8u, (n / gy + 7u) / 8u, kHazeSunMapCascades);
  }
  if (++m_hazeSunMapPhase >= frames) {
    m_hazeSunMapPhase = 0u;
    m_hazeSunMapFront = back;
    m_hazeSunMapFrontValid = true;
    ++m_hazeSunMapBuilds;
  }
  HazeSunMapArgs& f = m_hazeSunMapArgs[m_hazeSunMapFront];
  const int mode = m_settings.hazeSunShadowMap;
  f.flags = uvec4 { m_hazeSunMapFrontValid ? 1u : 0u, mode == 3 ? 3u : 1u,
                    uint32_t(std::clamp(m_settings.hazeSunShadowMapSamples, 1, 4)), mode == 3 ? 1u : 0u };
  f.limits = vec4(std::max(m_settings.hazeSunShadowMapRayMeters, 0.0f) * 0.001f * hazeWorldUnitsPerKm(), 0.0f, 0.0f, 0.0f);
  return m_hazeSunMapFrontValid;
}

// Haze v3 fog light table (rtx.atmosphere.hazeFogLightTable; lib/haze_v3_fog_light_table.h). One layer while the
// rolling fog's banks leave the fog columns alone (patchiness 0), HAZE_FLT_LAYERS_ROLLING otherwise. None for a test
// medium (its closed forms take no table), for a fog base more than 10 scale heights above the ground level (the
// table's column assumes the fog column above the ground level falls with height), or without the aerial
// perspective (a host sky override).
uint32_t Renderer::Impl::hazeFogLightTableLayers(const AtmosphereArgs& args) const {
  if (!m_settings.hazeFogLightTable || args.apHazeMode == 0u || args.hazeTestMedium != 0u || !m_settings.aerialPerspective
      || m_inputs.hostSkyOverride) {
    return 0u;
  }
  if (args.fogExtinctionPerKm > 0.0f && args.fogBaseAltitudeKm > 10.0f * args.fogScaleHeightKm) {
    return 0u;
  }
  return args.hazeRollPatchiness > 0.0f && args.hazeRollFeatureKm > 0.0f ? HAZE_FLT_LAYERS_ROLLING : 1u;
}

// Haze v3 rolling fog noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3_roll_noise.h): created and baked
// once when the setting turns on, released when it turns off (or the haze leaves v3). The bake reads nothing, so the
// volume never changes while it lives; the wind only moves the lookup. True when the lit medium reads it this frame.
bool Renderer::Impl::ensureHazeRollNoise(PassRecorder& rec, bool wanted) {
  if (!wanted) {
    if (m_hazeRollNoise.isValid()) {
      releaseHazeRollNoise(rec);
    }
    return false;
  }
  if (!m_hazeRollNoise.isValid()) {
    replaceTexture(rec, m_hazeRollNoise, createTexture(rec, "Haze v3 Rolling Fog Noise", TextureType::Tex3D,
      Format::R8Unorm, HAZE_ROLL_NOISE_SIZE, HAZE_ROLL_NOISE_SIZE, HAZE_ROLL_NOISE_SIZE, 1));
    rec.barrier();
    {
      GpuZone zone(rec.gpu(), "Haze v3 Rolling Fog Noise Bake");
      rec.bindTexture(HAZE_ROLL_NOISE_BAKE_OUTPUT, m_hazeRollNoise);
      rec.setPass(PassId::haze_v3_roll_noise_bake);
      const uint32_t groups = (HAZE_ROLL_NOISE_SIZE + 7u) / 8u;
      rec.dispatch(groups, groups, groups);
    }
    ++m_hazeRollNoiseBakes;
    rec.barrier();
  }
  m_hazeRollNoiseFrame = m_inputs.frameIndex;
  m_hazeRollNoiseUsed = true;
  return true;
}

void Renderer::Impl::releaseHazeRollNoise(PassRecorder& rec) {
  replaceTexture(rec, m_hazeRollNoise, Texture {});
  m_hazeRollNoiseUsed = false;
}

void Renderer::Impl::releaseHazeFogLightTable(PassRecorder& rec) {
  replaceTexture(rec, m_hazeFogLightTable, Texture {});
  replaceBuffer(rec, m_hazeFltCheckStats, Buffer {});
  for (uint32_t i = 0; i < 3; ++i) {
    replaceBuffer(rec, m_hazeFltCheckReadback[i], Buffer {});
    m_hazeFltCheckPending[i] = false;
  }
}

// The table pass, at the end of computeLuts: after the sky-view LUT and the cloud sky-light LUT it reads, before the lit
// medium (dispatchPostDepth) and the host's composite and secondary rays. Takes this frame's aerial perspective args
// (m_apNearArgs: the key light in the sun's slot, as the lit medium has them).
void Renderer::Impl::dispatchHazeFogLightTable(PassRecorder& rec) {
  m_hazeFogLightTableValid = false;
  const AtmosphereArgs& args = m_apNearArgs;
  const uint32_t layers = uint32_t(args.hazeFogLightTable);
  if (layers == 0u || m_apNearFrame != m_inputs.frameIndex || !m_skyViewLut.isValid()
      || !m_cloudSkyTransmittanceLut.isValid()) {
    if (m_hazeFogLightTable.isValid() || m_hazeFltCheckStats.isValid()) {
      releaseHazeFogLightTable(rec);
    }
    return;
  }
  const uint32_t height = 1u + HAZE_FLT_ROWS * layers;
  if (!(m_hazeFogLightTable.isValid() && m_hazeFogLightTable.desc.height == height)) {
    replaceTexture(rec, m_hazeFogLightTable, createTexture(rec, "Haze v3 Fog Light Table", TextureType::Tex2D,
      Format::RGBA32Float, HAZE_FLT_WIDTH, height, 1, 1));
  }
  rec.barrier();
  {
    GpuZone zone(rec.gpu(), "Haze v3 Fog Light Table");
    const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
    rec.bindConstants(HAZE_FLT_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindTexture(HAZE_FLT_SKY_VIEW_INPUT, m_skyViewLut);
    rec.bindTexture(HAZE_FLT_CLOUD_SKY_INPUT, m_cloudSkyTransmittanceLut);
    rec.bindSampler(HAZE_FLT_LUT_SAMPLER, lutSampler);
    rec.bindTexture(HAZE_FLT_OUTPUT, m_hazeFogLightTable);
    rec.setPass(PassId::haze_v3_fog_light_table);
    rec.dispatch((HAZE_FLT_WIDTH + 63u) / 64u, layers, 1u);
  }
  m_hazeFogLightTableValid = true;
  ++m_hazeFogLightTableDispatches;
  if (m_settings.hazeFogLightTableCheck) {
    rec.barrier();
    dispatchHazeFogLightTableCheck(rec, args);
  }
}

// The check (hazeFogLightTableCheck, a test): the table's readers against the full model at a fixed set of points around
// the camera. Takes in the counters of earlier frames that came back and logs the last, then copies last frame's
// counters out, clears them and runs this frame's check.
void Renderer::Impl::dispatchHazeFogLightTableCheck(PassRecorder& rec, const AtmosphereArgs& args) {
  const size_t bytes = sizeof(uint32_t) * HAZE_FLT_CHECK_COUNT;
  if (!m_hazeFltCheckStats.isValid()) {
    replaceBuffer(rec, m_hazeFltCheckStats, createBuffer(rec, "Haze v3 Fog Light Table Check", BufferUsage::Structured, bytes));
    for (Buffer& readback : m_hazeFltCheckReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Haze v3 Fog Light Table Check Readback", BufferUsage::Readback, bytes));
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    uint32_t counts[HAZE_FLT_CHECK_COUNT];
    if (m_hazeFltCheckPending[i] && rec.gpu().readBuffer(m_hazeFltCheckReadback[i].handle, counts, sizeof(counts))) {
      m_hazeFltCheckPending[i] = false;
      std::memcpy(m_hazeFltCheckLast, counts, sizeof(counts));
      ++m_hazeFltCheckResults;
      static const char* const kNames[HAZE_FLT_CHECK_CATEGORIES] = { "source", "fogSource", "farFog", "segment", "groundLevel" };
      std::string line = format("[Haze fog light table] check layers=", uint32_t(args.hazeFogLightTable));
      for (uint32_t c = 0; c < HAZE_FLT_CHECK_CATEGORIES; ++c) {
        const uint32_t* s = counts + c * HAZE_FLT_CHECK_STRIDE;
        float maxRel = 0.0f;
        float maxAbs = 0.0f;
        float maxValue = 0.0f;
        std::memcpy(&maxRel, &s[1], 4);
        std::memcpy(&maxAbs, &s[6], 4);
        std::memcpy(&maxValue, &s[7], 4);
        line += format(" ", kNames[c], ": n=", s[0], " maxRel=", 100.0 * double(maxRel), "% over0.1%=", s[2],
                       " over0.25%=", s[3], " over0.5%=", s[4], " over1%=", s[5], " maxAbs/maxValue=",
                       100.0 * double(maxAbs) / std::max(double(maxValue), 1e-30), "%");
      }
      logInfo(line);
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    if (!m_hazeFltCheckPending[i]) {
      rec.gpu().copyBuffer(m_hazeFltCheckReadback[i].handle, 0, m_hazeFltCheckStats.handle, 0, bytes);
      m_hazeFltCheckPending[i] = true;
      break;
    }
  }
  const uint32_t zero[HAZE_FLT_CHECK_COUNT] = {};
  rec.gpu().updateBuffer(m_hazeFltCheckStats.handle, 0, bytes, zero);
  rec.barrier();
  GpuZone zone(rec.gpu(), "Haze v3 Fog Light Table Check");
  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);
  rec.bindConstants(HAZE_FLT_CHECK_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(HAZE_FLT_CHECK_TABLE, m_hazeFogLightTable);
  rec.bindTexture(HAZE_FLT_CHECK_TRANSMITTANCE, m_transmittanceLut);
  rec.bindTexture(HAZE_FLT_CHECK_SKY_VIEW, m_skyViewLut);
  rec.bindTexture(HAZE_FLT_CHECK_CLOUD_SKY, m_cloudSkyTransmittanceLut);
  rec.bindSampler(HAZE_FLT_CHECK_LUT_SAMPLER, lutSampler);
  rec.bindTexture(HAZE_FLT_CHECK_CLOUD_SHADOW_MAP, m_cloudShadowMap);
  rec.bindSampler(HAZE_FLT_CHECK_CLOUD_SAMPLER, cloudSampler);
  rec.bindTexture(HAZE_FLT_CHECK_FAR_SCATTER, m_apFarScatter);
  rec.bindTexture(HAZE_FLT_CHECK_FAR_TRANSMITTANCE, m_apFarTransmittance);
  rec.bindBuffer(HAZE_FLT_CHECK_STATS, m_hazeFltCheckStats);
  rec.setPass(PassId::haze_v3_fog_light_table_check);
  rec.dispatch(64u / 8u, 32u / 8u, 16u);
}

// Haze v3 sky fog LUT (rtx.atmosphere.hazeSkyFogLut; lib/haze_v3_sky_fog_lut.h). Built under v3 haze with the aerial
// perspective's far field, outside an interior (whose air ends with the froxel range) and a test medium, and only where
// the fog's sun light has one phase (lib/haze_v3_sky_fog_split.slangh): Fog Diffusion on, or a single scattering order.
bool Renderer::Impl::hazeSkyFogLutWanted(const AtmosphereArgs& args) const {
  if (!m_settings.hazeSkyFogLut || args.apHazeMode == 0u || args.hazeTestMedium != 0u || args.hazeInterior != 0u
      || !m_settings.aerialPerspective || m_inputs.hostSkyOverride) {
    return false;
  }
  return args.hazeFogOctaves <= 1u || args.hazeFogDiffusion > 0.0f || !(args.fogExtinctionPerKm > 0.0f);
}

void Renderer::Impl::releaseHazeSkyFogLut(PassRecorder& rec) {
  replaceTexture(rec, m_hazeSkyFogLut, Texture {});
  replaceBuffer(rec, m_hazeSkyFogCheckStats, Buffer {});
  for (uint32_t i = 0; i < 3; ++i) {
    replaceBuffer(rec, m_hazeSkyFogCheckReadback[i], Buffer {});
    m_hazeSkyFogCheckPending[i] = false;
  }
}

// The LUT pass, at the end of computeLuts: after the far field (dispatchAerialPerspective), the cloud shadow map and the
// sky LUTs it reads, before the host's composite. Takes the args the frame publishes (getAtmosphereArgs; publishOutputs
// publishes the LUT only while they still match) and this frame's camera.
void Renderer::Impl::dispatchHazeSkyFogLut(PassRecorder& rec) {
  m_hazeSkyFogLutValid = false;
  const AtmosphereArgs args = getAtmosphereArgs();
  if (!hazeSkyFogLutWanted(args) || !m_apFarValid || !m_apFarScatter.isValid() || !m_skyViewLut.isValid()
      || !m_cloudSkyTransmittanceLut.isValid() || !m_transmittanceLut.isValid()) {
    if (m_hazeSkyFogLut.isValid() || m_hazeSkyFogCheckStats.isValid()) {
      releaseHazeSkyFogLut(rec);
    }
    return;
  }
  // hazeSkyFogLutSize elevations (made even: half above the horizon, half below), half as many azimuths.
  const uint32_t elevations = uint32_t(std::clamp(m_settings.hazeSkyFogLutSize, HAZE_SKY_FOG_LUT_SIZE_MIN,
                                                  HAZE_SKY_FOG_LUT_SIZE_MAX)) & ~1u;
  const uint32_t width = elevations / 2u + 2u;
  const uint32_t height = HAZE_SKY_FOG_LUT_BLOCKS * elevations;
  if (!(m_hazeSkyFogLut.isValid() && m_hazeSkyFogLut.desc.width == width && m_hazeSkyFogLut.desc.height == height)) {
    replaceTexture(rec, m_hazeSkyFogLut, createTexture(rec, "Haze v3 Sky Fog LUT", TextureType::Tex2D,
      Format::RGBA32Float, width, height, 1, 1));
  }
  rec.barrier();
  {
    GpuZone zone(rec.gpu(), "Haze v3 Sky Fog LUT");
    const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
    const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);
    rec.bindConstants(HAZE_SKY_FOG_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(HAZE_SKY_FOG_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindTexture(HAZE_SKY_FOG_TRANSMITTANCE, m_transmittanceLut);
    rec.bindTexture(HAZE_SKY_FOG_SKY_VIEW, m_skyViewLut);
    rec.bindTexture(HAZE_SKY_FOG_CLOUD_SKY, m_cloudSkyTransmittanceLut);
    rec.bindSampler(HAZE_SKY_FOG_LUT_SAMPLER, lutSampler);
    rec.bindTexture(HAZE_SKY_FOG_CLOUD_SHADOW_MAP, m_cloudShadowMap);
    rec.bindSampler(HAZE_SKY_FOG_CLOUD_SAMPLER, cloudSampler);
    rec.bindTexture(HAZE_SKY_FOG_FAR_SCATTER, m_apFarScatter);
    rec.bindTexture(HAZE_SKY_FOG_FAR_TRANSMITTANCE, m_apFarTransmittance);
    rec.bindTexture(HAZE_SKY_FOG_OUTPUT, m_hazeSkyFogLut);
    rec.setPass(PassId::haze_v3_sky_fog_lut);
    rec.dispatch((width + 7u) / 8u, (elevations + 7u) / 8u, 1u);
  }
  m_hazeSkyFogLutValid = true;
  m_hazeSkyFogLutArgs = args;
  ++m_hazeSkyFogLutDispatches;
  if (m_settings.hazeSkyFogLutCheck) {
    rec.barrier();
    dispatchHazeSkyFogCheck(rec, args);
  }
}

// The check (hazeSkyFogLutCheck, a test; runs after the LUT, so only where the LUT is built): the LUT and the cloud fog
// shortcut against the full far fog over
// this frame's screen. Takes in the counters of earlier frames that came back and logs the last, then copies last frame's
// counters out, clears them and runs this frame's check.
void Renderer::Impl::dispatchHazeSkyFogCheck(PassRecorder& rec, const AtmosphereArgs& args) {
  if (!m_apFarScatter.isValid() || !m_skyViewLut.isValid() || !m_cloudSkyTransmittanceLut.isValid()) {
    return;
  }
  const size_t bytes = sizeof(uint32_t) * HAZE_SKY_FOG_CHECK_COUNT;
  if (!m_hazeSkyFogCheckStats.isValid()) {
    replaceBuffer(rec, m_hazeSkyFogCheckStats, createBuffer(rec, "Haze v3 Sky Fog Check", BufferUsage::Structured, bytes));
    for (Buffer& readback : m_hazeSkyFogCheckReadback) {
      replaceBuffer(rec, readback, createBuffer(rec, "Haze v3 Sky Fog Check Readback", BufferUsage::Readback, bytes));
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    std::vector<uint32_t> counts(HAZE_SKY_FOG_CHECK_COUNT);
    if (m_hazeSkyFogCheckPending[i] && rec.gpu().readBuffer(m_hazeSkyFogCheckReadback[i].handle, counts.data(), bytes)) {
      m_hazeSkyFogCheckPending[i] = false;
      ++m_hazeSkyFogCheckResults;
      static const char* const kNames[HAZE_SKY_FOG_CHECK_CATEGORIES] = { "lut", "lutPixel", "shortcut", "shortcutPixel",
                                                                                 "shortcutT", "shortcutLutPixel" };
      std::string line = format("[Haze sky fog] check lut=", m_hazeSkyFogLut.desc.width - 2u);
      for (uint32_t c = 0; c < HAZE_SKY_FOG_CHECK_CATEGORIES; ++c) {
        const uint32_t* s = counts.data() + c * HAZE_SKY_FOG_CHECK_STRIDE;
        float maxRel = 0.0f;
        float maxAbs = 0.0f;
        float maxValue = 0.0f;
        std::memcpy(&maxRel, &s[1], 4);
        std::memcpy(&maxAbs, &s[6], 4);
        std::memcpy(&maxValue, &s[7], 4);
        // The screen cell with the largest error (x, y of HAZE_SKY_FOG_CHECK_CELLS_X x _Y, y down).
        uint32_t worst = 0u;
        for (uint32_t k = 1; k < HAZE_SKY_FOG_CHECK_CELLS_X * HAZE_SKY_FOG_CHECK_CELLS_Y; ++k) {
          worst = s[HAZE_SKY_FOG_CHECK_HEADER + k] > s[HAZE_SKY_FOG_CHECK_HEADER + worst] ? k : worst;
        }
        line += format(" ", kNames[c], ": n=", s[0], " maxRel=", 100.0 * double(maxRel), "% over0.1%=", s[2],
                       " over0.25%=", s[3], " over0.5%=", s[4], " over1%=", s[5], " maxAbs/maxValue=",
                       100.0 * double(maxAbs) / std::max(double(maxValue), 1e-30), "% cell=",
                       worst % HAZE_SKY_FOG_CHECK_CELLS_X, ",", worst / HAZE_SKY_FOG_CHECK_CELLS_X);
      }
      logInfo(line);
    }
  }
  for (uint32_t i = 0; i < 3; ++i) {
    if (!m_hazeSkyFogCheckPending[i]) {
      rec.gpu().copyBuffer(m_hazeSkyFogCheckReadback[i].handle, 0, m_hazeSkyFogCheckStats.handle, 0, bytes);
      m_hazeSkyFogCheckPending[i] = true;
      break;
    }
  }
  const std::vector<uint32_t> zero(HAZE_SKY_FOG_CHECK_COUNT, 0u);
  rec.gpu().updateBuffer(m_hazeSkyFogCheckStats.handle, 0, bytes, zero.data());
  rec.barrier();
  GpuZone zone(rec.gpu(), "Haze v3 Sky Fog Check");
  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);
  rec.bindConstants(HAZE_SKY_FOG_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
  rec.bindConstants(HAZE_SKY_FOG_CAMERA, &m_inputs.camera, sizeof(Camera));
  rec.bindTexture(HAZE_SKY_FOG_TRANSMITTANCE, m_transmittanceLut);
  rec.bindTexture(HAZE_SKY_FOG_SKY_VIEW, m_skyViewLut);
  rec.bindTexture(HAZE_SKY_FOG_CLOUD_SKY, m_cloudSkyTransmittanceLut);
  rec.bindSampler(HAZE_SKY_FOG_LUT_SAMPLER, lutSampler);
  rec.bindTexture(HAZE_SKY_FOG_CLOUD_SHADOW_MAP, m_cloudShadowMap);
  rec.bindSampler(HAZE_SKY_FOG_CLOUD_SAMPLER, cloudSampler);
  rec.bindTexture(HAZE_SKY_FOG_FAR_SCATTER, m_apFarScatter);
  rec.bindTexture(HAZE_SKY_FOG_FAR_TRANSMITTANCE, m_apFarTransmittance);
  rec.bindTexture(HAZE_SKY_FOG_CHECK_LUT, m_hazeSkyFogLut);
  rec.bindBuffer(HAZE_SKY_FOG_CHECK_STATS, m_hazeSkyFogCheckStats);
  rec.setPass(PassId::haze_v3_sky_fog_check);
  rec.dispatch((HAZE_SKY_FOG_CHECK_SAMPLES_X + 7u) / 8u, (HAZE_SKY_FOG_CHECK_SAMPLES_Y + 7u) / 8u, 1u);
}

// hazeSkipEmptyInterior: an interior's medium that holds nothing, no fog of its own or from the host and no fog volume.
// Never in reference mode, a test medium or a debug view, which show the haze's own values.
bool Renderer::Impl::hazeInteriorEmpty(const AtmosphereArgs& args) const {
  return m_settings.hazeSkipEmptyInterior && args.apHazeMode == 1u && args.hazeInterior != 0u
    && !(args.fogExtinctionPerKm > 0.0f) && args.hazeVolumeCount == 0u && args.hazeTestMedium == 0u
    && args.apDebugView == 0u;
}

// Haze v3: lit medium and integration every frame, and in reference mode the reference march. Runs
// in dispatchPostDepth, as the sampling rule and the reference read this frame's linear view Z.
// sunShadow: the froxel lighting pass traced the sun's visibility this frame (m_apFroxelLighting at
// m_apHistoryIndex, A), and the lit medium takes it. Otherwise the lit medium's apSceneShadow is 0 and the
// sun is unshadowed by the scene.
// localShadow: the same pass traced the local lights' visibility this frame (m_apFroxelAux at
// m_apAuxOutputIndex, B, filtered when the filter ran), and the lit medium takes it. Otherwise the lit
// medium's apLocalLightShadows is 0 and the local lights are unshadowed by the scene.
// skyShadow: the same pass traced the sky's visibility this frame (the same volume, R), and the lit medium
// takes it (hazeSkyShadow). Otherwise the sky light is unshadowed by the scene.
void Renderer::Impl::dispatchHazeV3(PassRecorder& rec, GpuHandle depth, uint32_t width, uint32_t height,
                                    const float surfaceArgs[4], bool sunShadow, bool localShadow, bool skyShadow) {
  AtmosphereArgs args = m_apNearArgs;
  const ApGrid grid = m_apNearGrid;
  const bool reference = args.apHazeMode == 2u;
  // The lit medium skips the froxels past the hidden depth, which dispatchPostDepth wrote this frame when the
  // setting is on, and the integration carries the last visible slice past them. A frame that traces neither the
  // sun's nor the local lights' visibility returns before the hidden depth pass, so its hidden depth is stale
  // (or 0 from creation, which would skip every slice but the first): no skip then.
  args.hazeSkipHidden = m_settings.aerialPerspectiveSkipHiddenFroxels && (sunShadow || localShadow) ? 1u : 0u;
  ensureHazeV3Resources(rec, grid, width, height, reference, args.hazeSunLobe != 0u);
  // Empty air lights nothing and the integration writes every froxel, so one such frame leaves a volume that later ones
  // can keep.
  const bool emptyAir = hazeInteriorEmpty(args);
  if (emptyAir && m_hazeIntegratedEmpty) {
    return;
  }
  m_hazeIntegratedEmpty = emptyAir;
  // The rolling fog's noise volume (hazeRollNoiseTexture), read by the lit medium's _roll variants. Not in reference
  // mode: the reference march keeps the hashed noise, and the two must draw the same wisps to be compared.
  const bool rollNoise = ensureHazeRollNoise(rec, m_settings.hazeRollNoiseTexture && !reference);
  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge);
  const GpuHandle shapingSampler = sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::ClampToEdge, SamplerDesc::kLodClampNone);
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);

  dispatchHazeVolumeMask(rec, args, grid);

  // hazeLitMediumInterval 2 (off at 1; not in reference mode): every other slice, alternating per frame, may take last
  // frame's lit medium (the _interval variants). The lit medium volume is a pair: this frame writes one and reads last
  // frame's from the other, with each froxel's flags (the visibilities it was lit with, and whether it was lit at its
  // slice's centre). Every froxel is lit on the first frame, after a gap, a history reset or a cut, and on a frame whose
  // sun light jumped (a slider, a time skip) or that has or follows a lightning flash.
  const bool litInterval = !reference && std::clamp(m_settings.hazeLitMediumInterval, 1, 2) == 2;
  // HazeLitIntervalParams (haze_v3_lit_medium.comp.slang).
  struct { uint32_t reuse, phase, prevStride, prevOffset; float tolerance, pad0, pad1, pad2; } litParams {};
  if (litInterval) {
    const TextureDesc d = m_hazeLitMedium.desc;
    bool created = false;
    if (!(m_hazeLitPrevious.isValid() && m_hazeLitPrevious.desc.width == d.width && m_hazeLitPrevious.desc.height == d.height
          && m_hazeLitPrevious.desc.depth == d.depth)) {
      replaceTexture(rec, m_hazeLitPrevious, createTexture(rec, "Haze v3 Lit Medium Previous", TextureType::Tex3D,
        Format::RGBA16Float, d.width, d.height, d.depth, 1));
      for (uint32_t i = 0; i < 2; ++i) {
        replaceTexture(rec, m_hazeLitFlags[i], createTexture(rec, "Haze v3 Lit Medium Flags", TextureType::Tex3D,
          Format::RGBA8Unorm, grid.x, grid.y, grid.z, 1));
      }
      created = true;
    }
    // Last frame's output is this frame's previous.
    std::swap(m_hazeLitMedium, m_hazeLitPrevious);
    m_hazeLitFlagsIndex ^= 1u;
    const float sun = (args.sunIlluminance.x + args.sunIlluminance.y + args.sunIlluminance.z) * (1.0f / 3.0f);
    const float flash = args.lightningFlashIntensity;
    const bool sunSteady = std::fabs(sun - m_hazeLitLastSun) <= 0.01f * std::max(sun, m_hazeLitLastSun);
    // The fog stands on the ground level: a step in the camera's height above it (Ground Level: Auto's first
    // measurement, a new measured level, Haze Ground From Camera) moves the whole medium, which the reprojection
    // does not follow. More than 0.5 m in a frame (30 m/s) lights every froxel.
    const bool groundSteady = std::fabs(args.apCameraAltitudeKm - m_hazeLitLastAltitudeKm) <= 0.0005f;
    const bool usable = !created && m_hazeLitIntervalValid && m_hazeLitLastFrame + 1u == m_apNearFrame
      && args.apHistoryReset == 0u && !m_inputs.cameraCut && sunSteady && groundSteady && !(flash > 0.0f) && !(m_hazeLitLastFlash > 0.0f);
    litParams.reuse = usable ? 1u : 0u;
    litParams.phase = m_apNearFrame & 1u;
    // Last frame lit the slices s with ((s + its phase) & 1) == 0 itself, or all of them.
    litParams.prevStride = m_hazeLitLastReuse ? 2u : 1u;
    litParams.prevOffset = m_hazeLitLastReuse ? m_hazeLitLastPhase : 0u;
    litParams.tolerance = 1.0f / 64.0f;
    m_hazeLitIntervalValid = true;
    m_hazeLitLastReuse = usable;
    m_hazeLitLastPhase = litParams.phase;
    m_hazeLitLastFrame = m_apNearFrame;
    m_hazeLitLastSun = sun;
    m_hazeLitLastFlash = flash;
    m_hazeLitLastAltitudeKm = args.apCameraAltitudeKm;
    m_hazeLitReuseFrames += usable ? 1u : 0u;
  } else if (m_hazeLitPrevious.isValid() || m_hazeLitFlags[0].isValid()) {
    replaceTexture(rec, m_hazeLitPrevious, Texture {});
    for (uint32_t i = 0; i < 2; ++i) {
      replaceTexture(rec, m_hazeLitFlags[i], Texture {});
    }
    m_hazeLitIntervalValid = false;
    m_hazeLitLastReuse = false;
  }

  {
    GpuZone inner(rec.gpu(), "Haze v3 Lit Medium");
    AtmosphereArgs litArgs = args;
    litArgs.apSceneShadow = sunShadow ? 1u : 0u;
    litArgs.apLocalLightShadows = localShadow ? 1u : 0u;
    litArgs.hazeSkyShadow = skyShadow ? 1u : 0u;
    litArgs.hazeFogLightTable = m_hazeFogLightTableValid ? litArgs.hazeFogLightTable : 0.0f;
    rec.bindConstants(HAZE_LIT_ATMOSPHERE_ARGS, &litArgs, sizeof(AtmosphereArgs));
    rec.bindConstants(HAZE_LIT_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindTexture(HAZE_LIT_LINEAR_VIEW_Z, depth);
    rec.bindConstants(HAZE_LIT_SURFACE_ARGS, surfaceArgs, sizeof(float) * 4u);
    rec.bindTexture(HAZE_LIT_TRANSMITTANCE_INPUT, m_transmittanceLut);
    rec.bindTexture(HAZE_LIT_MULTISCATTERING_INPUT, m_multiscatteringLut);
    rec.bindTexture(HAZE_LIT_SKY_VIEW_INPUT, m_skyViewLut);
    rec.bindTexture(HAZE_LIT_CLOUD_SKY_INPUT, m_cloudSkyTransmittanceLut);
    rec.bindSampler(HAZE_LIT_LUT_SAMPLER, lutSampler);
    rec.bindTexture(HAZE_LIT_CLOUD_SHADOW_MAP, m_cloudShadowMap);
    rec.bindSampler(HAZE_LIT_CLOUD_SAMPLER, cloudSampler);
    rec.bindTexture(HAZE_LIT_OUTPUT, m_hazeLitMedium);
    rec.bindBuffer(HAZE_LIT_LIGHTS, m_apLightBuffer);
    rec.bindBuffer(HAZE_LIT_LIGHT_CLUSTERS, m_apLightClusterBuffer);
    rec.bindTexture(HAZE_LIT_SHAPING_ATLAS, hazeShapingAtlas());
    rec.bindSampler(HAZE_LIT_SHAPING_SAMPLER, shapingSampler);
    rec.bindBuffer(HAZE_LIT_VOLUMES, m_hazeVolumeBuffer);
    rec.bindBuffer(HAZE_LIT_VOLUME_MASK, m_hazeVolumeMask);
    // A: this frame's sun visibility, filtered or as traced. Aux A holds the same value as the lighting volume's
    // A (the lighting pass writes both from one float), and the packed layout has only aux.
    rec.bindTexture(HAZE_LIT_SUN_VISIBILITY, m_hazeSunFiltered ? m_apFroxelAux[m_apAuxOutputIndex]
      : apPackedVisibility(args) ? m_apFroxelAux[m_apHistoryIndex] : m_apFroxelLighting[m_apHistoryIndex]);
    rec.bindTexture(HAZE_LIT_LOCAL_VISIBILITY, m_apFroxelAux[m_apAuxOutputIndex]);
    rec.bindTexture(HAZE_LIT_HIDDEN_DEPTH, m_apHiddenDepth);
    // The fog light table where this frame wrote one, read by the _table variant; the plain variant has no table code
    // and compiles exactly as before the table.
    if (m_hazeFogLightTableValid) {
      rec.bindTexture(HAZE_LIT_FOG_LIGHT_TABLE, m_hazeFogLightTable);
    }
    // The rolling fog's noise volume, read by the _roll variants instead of the hashed noise; the others have no
    // volume code and compile exactly as before it.
    if (rollNoise) {
      rec.bindTexture(HAZE_LIT_ROLL_NOISE, m_hazeRollNoise);
      rec.bindSampler(HAZE_LIT_ROLL_NOISE_SAMPLER, cloudSampler);
    }
    if (litInterval) {
      rec.bindConstants(HAZE_LIT_INTERVAL_PARAMS, &litParams, sizeof(litParams));
      rec.bindTexture(HAZE_LIT_PREVIOUS, m_hazeLitPrevious);
      rec.bindTexture(HAZE_LIT_PREVIOUS_FLAGS, m_hazeLitFlags[m_hazeLitFlagsIndex ^ 1u]);
      rec.bindSampler(HAZE_LIT_PREVIOUS_SAMPLER, lutSampler);
      rec.bindTexture(HAZE_LIT_FLAGS_OUTPUT, m_hazeLitFlags[m_hazeLitFlagsIndex]);
      rec.setPass(m_hazeFogLightTableValid
        ? (rollNoise ? PassId::haze_v3_lit_medium_table_roll_interval : PassId::haze_v3_lit_medium_table_interval)
        : (rollNoise ? PassId::haze_v3_lit_medium_roll_interval : PassId::haze_v3_lit_medium_interval));
    } else {
      rec.setPass(m_hazeFogLightTableValid ? (rollNoise ? PassId::haze_v3_lit_medium_table_roll : PassId::haze_v3_lit_medium_table)
                                           : (rollNoise ? PassId::haze_v3_lit_medium_roll : PassId::haze_v3_lit_medium));
    }
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, grid.z);
  }
  rec.barrier();
  {
    GpuZone inner(rec.gpu(), "Haze v3 Integrate");
    rec.bindConstants(HAZE_INTEGRATE_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(HAZE_INTEGRATE_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindTexture(HAZE_INTEGRATE_LIT_MEDIUM, m_hazeLitMedium);
    rec.bindTexture(HAZE_INTEGRATE_OUTPUT, m_hazeIntegrated);
    rec.bindTexture(HAZE_INTEGRATE_HIDDEN_DEPTH, m_apHiddenDepth);
    rec.setPass(PassId::haze_v3_integrate);
    rec.dispatch((grid.x + 7u) / 8u, (grid.y + 7u) / 8u, 1u);
  }
  rec.barrier();
  if (!reference) {
    return;
  }

  // The accumulation restarts whenever anything it depends on changes: the camera, the light, the
  // medium and the reference's own settings.
  // Compared as bits: a float comparison would take -0 for 0 and never match a NaN.
  std::vector<uint32_t> key;
  auto push = [&](const void* data, size_t bytes) {
    const size_t at = key.size();
    key.resize(at + bytes / sizeof(uint32_t));
    std::memcpy(key.data() + at, data, bytes);
  };
  push(&m_inputs.camera.viewToProjection, sizeof(m_inputs.camera.viewToProjection));
  push(&args.sunDirection, sizeof(args.sunDirection));
  push(&args.sunIlluminance, sizeof(args.sunIlluminance));
  push(&args.apCameraAltitudeKm, sizeof(float));
  push(&args.fogExtinctionPerKm, sizeof(float) * 6u);  // the height fog's six fields
  push(&args.apHazeMode, sizeof(uint32_t) * 3u);       // mode, test medium, test emission
  push(&args.hazeRefShadows, sizeof(uint32_t) * 3u);   // shadows, bounces, steps
  push(&args.fogAnisotropy, sizeof(float));
  push(&args.hazeRefLights, sizeof(uint32_t));
  // The fog content from the droplet phase to the rolling fog's fade, and the volume count. Not the scattering
  // orders: the reference computes every order itself, so they can be fitted against one accumulation.
  // The rolling fog's wind offset moves every frame, so it restarts the accumulation only while rolling fog is on.
  push(&args.hazeDropletWeight, sizeof(uint32_t) * 12u);
  if (args.hazeRollTurbulence > 0.0f || args.hazeRollPatchiness > 0.0f) {
    push(&args.hazeRollOffsetX, sizeof(float) * 3u);
  }
  push(&args.hazeVolumeCount, sizeof(uint32_t));
  const float dims[2] = { float(width), float(height) };
  push(dims, sizeof(dims));
  // The camera is compared with a tolerance: a game's free camera standing still still moves its view matrix in
  // the last bits every frame. 1e-4 is about 0.006 degrees on the axes, and the position may move half a world unit.
  const float* view = reinterpret_cast<const float*>(&m_inputs.camera.viewToWorld);
  bool cameraMoved = false;
  for (int i = 0; i < 16; ++i) {
    const bool translation = (i % 4 == 3) || i >= 12;
    cameraMoved = cameraMoved || !(std::abs(view[i] - m_hazeRefView[i]) <= (translation ? 0.5f : 1e-4f));
  }
  if (cameraMoved || key != m_hazeRefKey || m_inputs.cameraCut) {
    std::memcpy(m_hazeRefView, view, sizeof(m_hazeRefView));
    if (m_inputs.cameraCut) {
      ++m_hazeRefCutRestarts;
    } else if (cameraMoved) {
      ++m_hazeRefKeyRestarts;
      m_hazeRefKeyWord = ~0u;
    } else if (key.size() == m_hazeRefKey.size()) {
      ++m_hazeRefKeyRestarts;
      m_hazeRefKeyWord = uint32_t(std::mismatch(key.begin(), key.end(), m_hazeRefKey.begin()).first - key.begin());
    }
    m_hazeRefKey = key;
    m_hazeRefFrames = 0u;
  }
  args.hazeRefFrame = m_hazeRefFrames;
  m_hazeRefFrames = std::min(m_hazeRefFrames + 1u, 1u << 20);

  readHazeReferenceProbes(rec);
  {
    GpuZone inner(rec.gpu(), "Haze v3 Reference");
    const bool traced = m_inputs.opaqueTlas != 0;
    rec.bindConstants(HAZE_REF_ATMOSPHERE_ARGS, &args, sizeof(AtmosphereArgs));
    rec.bindConstants(HAZE_REF_CAMERA, &m_inputs.camera, sizeof(Camera));
    rec.bindTexture(HAZE_REF_LINEAR_VIEW_Z, depth);
    rec.bindConstants(HAZE_REF_SURFACE_ARGS, surfaceArgs, sizeof(float) * 4u);
    rec.bindTexture(HAZE_REF_TRANSMITTANCE_INPUT, m_transmittanceLut);
    rec.bindTexture(HAZE_REF_MULTISCATTERING_INPUT, m_multiscatteringLut);
    rec.bindTexture(HAZE_REF_SKY_VIEW_INPUT, m_skyViewLut);
    rec.bindTexture(HAZE_REF_CLOUD_SKY_INPUT, m_cloudSkyTransmittanceLut);
    rec.bindSampler(HAZE_REF_LUT_SAMPLER, lutSampler);
    rec.bindTexture(HAZE_REF_CLOUD_SHADOW_MAP, m_cloudShadowMap);
    rec.bindSampler(HAZE_REF_CLOUD_SAMPLER, cloudSampler);
    rec.bindTexture(HAZE_REF_INTEGRATED, m_hazeIntegrated);
    rec.bindTexture(HAZE_REF_ACCUMULATION, m_hazeRefAccumulation);
    rec.bindBuffer(HAZE_REF_PROBES, m_hazeRefProbes);
    rec.bindBuffer(HAZE_REF_LIGHTS, m_apLightBuffer);
    rec.bindTexture(HAZE_REF_SHAPING_ATLAS, hazeShapingAtlas());
    rec.bindSampler(HAZE_REF_SHAPING_SAMPLER, shapingSampler);
    rec.bindBuffer(HAZE_REF_VOLUMES, m_hazeVolumeBuffer);
    if (traced) {
      rec.bindAccelerationStructure(HAZE_REF_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
    }
    rec.setPass(traced ? PassId::haze_v3_reference_traced : PassId::haze_v3_reference);
    rec.dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
  }
  rec.barrier();
  for (uint32_t i = 0; i < kHazeRefProbeSlots; ++i) {
    if (!m_hazeRefProbePending[i]) {
      rec.gpu().copyBuffer(m_hazeRefProbeReadback[i].handle, 0, m_hazeRefProbes.handle, 0,
                           sizeof(float) * HAZE_REF_PROBES_X * HAZE_REF_PROBES_Y * HAZE_REF_PROBE_FLOATS);
      m_hazeRefProbePending[i] = true;
      break;
    }
  }
}

// Logs the reference against v3 and the closed form over the probe grid ([HazeRef] lines), every 60 frames
// or every second, whichever comes first. Luminance errors are summed over the probes, so dark probes weigh little.
// The line ends with the settings v3 is graded at and the fog's layer, which no restart counter shows.
void Renderer::Impl::readHazeReferenceProbes(PassRecorder& rec) {
  constexpr size_t kCount = size_t(HAZE_REF_PROBES_X) * HAZE_REF_PROBES_Y;
  std::vector<float> probes(kCount * HAZE_REF_PROBE_FLOATS);
  bool fresh = false;
  for (uint32_t i = 0; i < kHazeRefProbeSlots; ++i) {
    if (m_hazeRefProbePending[i] && rec.gpu().readBuffer(m_hazeRefProbeReadback[i].handle, probes.data(),
                                                         probes.size() * sizeof(float))) {
      m_hazeRefProbePending[i] = false;
      fresh = true;
    }
  }
  const auto now = std::chrono::steady_clock::now();
  if (!fresh || (m_inputs.frameIndex - m_hazeRefLogFrame < 60u && now - m_hazeRefLogTime < std::chrono::seconds(1))) {
    return;
  }
  m_hazeRefLogFrame = m_inputs.frameIndex;
  m_hazeRefLogTime = now;
  const AtmosphereArgs args = getAtmosphereArgs();
  auto lum = [](const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
  double ref[2] = {}, v3[2] = {}, diff[2] = {}, closed = 0.0, closedDiff = 0.0, worst = 0.0;
  uint32_t n[2] = {}, nonFinite = 0u, frames = 0u;
  for (size_t p = 0; p < kCount; ++p) {
    const float* e = &probes[p * HAZE_REF_PROBE_FLOATS];
    frames = std::max(frames, uint32_t(e[9]));
    if (e[10] != 0.0f) {
      ++nonFinite;
      continue;
    }
    const int sky = e[11] != 0.0f ? 1 : 0;
    const double r = lum(e);
    const double v = lum(e + 3);
    ref[sky] += r;
    v3[sky] += v;
    diff[sky] += std::abs(v - r);
    ++n[sky];
    closed += lum(e + 6);
    closedDiff += std::abs(r - lum(e + 6));
    if (r > 1e-6) {
      worst = std::max(worst, std::abs(v - r) / r);
    }
  }
  auto pct = [](double a, double b) { return b > 0.0 ? 100.0 * a / b : 0.0; };
  const float* c = &probes[(kCount / 2 + HAZE_REF_PROBES_X / 2) * HAZE_REF_PROBE_FLOATS];
  logInfo(format("[HazeRef] frames=", frames, " surface: n=", n[0], " ref=", float(n[0] ? ref[0] / n[0] : 0.0),
                 " v3=", float(n[0] ? v3[0] / n[0] : 0.0), " err=", float(pct(diff[0], ref[0])),
                 "% sky: n=", n[1], " ref=", float(n[1] ? ref[1] / n[1] : 0.0), " v3=", float(n[1] ? v3[1] / n[1] : 0.0),
                 " err=", float(pct(diff[1], ref[1])), "% worstProbe=", float(100.0 * worst),
                 "% closedErr=", float(pct(closedDiff, closed)), "% closed=", float(closed / double(kCount)),
                 " nonFinite=", nonFinite, " centre ref=(", c[0], ",", c[1], ",", c[2], ") v3=(", c[3], ",", c[4], ",",
                 c[5], ") closed=(", c[6], ",", c[7], ",", c[8], ") orders=", m_settings.hazeFogOctaves, " a=",
                 m_settings.hazeFogOctaveScatter, " b=", m_settings.hazeFogOctaveExtinction, " c=",
                 m_settings.hazeFogOctaveAnisotropy, " restarts: cut=", m_hazeRefCutRestarts, " key=",
                 m_hazeRefKeyRestarts, " word=", m_hazeRefKeyWord, " diffusion=", args.hazeFogDiffusion, " bounces=",
                 args.hazeRefMaxBounces, " lights=", args.hazeRefLights, " fog: sigma=", args.fogExtinctionPerKm,
                 "/km H=", args.fogScaleHeightKm, "km base=", args.fogBaseAltitudeKm, "km albedo=", args.fogAlbedo,
                 " g=", args.fogAnisotropy, " droplet=", args.hazeDropletWeight, " camAlt=", args.apCameraAltitudeKm,
                 "km sunY=", args.sunDirection.y));
  m_hazeRefCutRestarts = 0u;
  m_hazeRefKeyRestarts = 0u;
}

void Renderer::Impl::dispatchCloudSkyTransmittanceLut(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Sky Transmittance LUT");

  AtmosphereArgs args = getAtmosphereArgs();

  // Clear-sky skip: its output is a function of the dome LUT's mip 0 and args.cloudSecondaryLutEnable alone. The
  // dome bake skipped this frame (cloudSecondaryLutEnable on, mip 0 unchanged since it became the final clear dome)
  // and this LUT was last built from that dome: it already holds what it would write.
  if (m_cloudDomeSkippedThisFrame && m_cloudSkyTFromClearDome && args.cloudSecondaryLutEnable != 0u) {
    return;
  }
  m_cloudSkyTFromClearDome = args.cloudSecondaryLutEnable != 0u && m_cloudDomeClearFinal
                          && m_settings.cloudSecondaryLutEnable && m_cloudSecondaryLut.isValid();

  // Slot 0 args, 1 the RGBA16F output, 2-3 the dome LUT it reduces (mip 0) and a linear/clamp
  // sampler (sampleCloudDomeLut wraps azimuth itself).
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudSkyTransmittanceLut);
  rec.bindTexture(2, m_cloudSecondaryLut);
  rec.bindSampler(3, sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f));

  rec.setPass(PassId::cloud_sky_transmittance_lut);

  // The shader declares [numthreads(8, 8, 1)].
  uint32_t groupsX = (kCloudSkyTransmittanceLutWidth + 7) / 8;
  uint32_t groupsY = (kCloudSkyTransmittanceLutHeight + 7) / 8;
  rec.dispatch(groupsX, groupsY, 1);

  // The lower half: each upper row's mean around the azimuth, for the haze's sky light (one group, a
  // thread per cell; cloud_sky_ring_lut.comp.slang).
  rec.barrier();
  rec.bindTexture(0, m_cloudSkyTransmittanceLut);
  rec.setPass(PassId::cloud_sky_ring_lut);
  rec.dispatch(1, 1, 1);
}

// Cloud shadow maps (lib/cloud_shadow_map.slangh, cloud_shadow_map.comp.slang): the sun map and the
// horizon map, four cascades each. Both live in the cloud frame, where the body field does not move,
// so wind costs nothing. A cascade is re-baked when the sun (for the horizon map, its azimuth) has
// turned past the cascade's limit (cloudShadowTurnLimit), the camera has drifted a quarter of its
// window, or the cloud field or the cloud layer's height changed. The cascade that is due the longest
// goes first, one at a time, cloudShadowMapBakeRowsPerFrame rows per frame, into its map's spare slot,
// which it takes over when done. Lookups read the old slot meanwhile.
Renderer::Impl::CloudShadowCascade Renderer::Impl::cloudShadowCascadeFor(uint32_t map, uint32_t k,
                                                                         const AtmosphereArgs& current) const {
  Vector3 sun { current.sunDirection.x, current.sunDirection.y, current.sunDirection.z };
  const float sunLength = std::sqrt(sun.x * sun.x + sun.y * sun.y + sun.z * sun.z);
  sun = sunLength > 0.0f ? Vector3 { sun.x / sunLength, sun.y / sunLength, sun.z / sunLength }
                         : Vector3 { 0.0f, 1.0f, 0.0f };
  // Plane basis, as cloudShadowBasis: S along the map, U horizontal, V = U x S.
  const float horizontal = std::sqrt(sun.x * sun.x + sun.z * sun.z);
  const float ax = horizontal > 1e-4f ? sun.x / horizontal : 1.0f;
  const float az = horizontal > 1e-4f ? sun.z / horizontal : 0.0f;
  // The horizon map runs along the horizontal toward the sun's azimuth: elevation 0.
  const float sinE = map == 0u ? sun.y : 0.0f;
  const float cosE = map == 0u ? horizontal : 1.0f;

  CloudShadowCascade cc;
  cc.dir = map == 0u ? sun : Vector3 { ax, 0.0f, az };
  cc.bakeCameraCloudXZ = Vector2 { current.cameraWorldPosYUpKm.x - current.cloudWindOffset.x,
                                   current.cameraWorldPosYUpKm.z - current.cloudWindOffset.y };
  // Camera on the plane: u = c . U with U = (-az, 0, ax); along = c . A.
  const float camAlong = cc.bakeCameraCloudXZ.x * ax + cc.bakeCameraCloudXZ.y * az;
  const float camU = -cc.bakeCameraCloudXZ.x * az + cc.bakeCameraCloudXZ.y * ax;
  // The slab around the camera: the planet centre sits below the camera, the ground at y = 0.
  const float baseY = current.cloudAltitude;
  const float topY = current.cloudAltitude + current.cloudThickness;
  static constexpr float kCascadeScale[4] = { 1.0f, 3.3f, 11.0f, 40.0f };
  const float radiusKm = std::max(m_settings.cloudShadowMapWindowKm, 0.1f) * kCascadeScale[k];
  // Slab points within radiusKm of the camera: y in [base - curvature drop, top], position along
  // the azimuth in camAlong +- radius; v = y cosE - along sinE.
  const float dropKm = radiusKm * radiusKm / (2.0f * current.planetRadius);
  // While the layer itself moves (a blend between two weathers), the window leaves it room to.
  const float marginKm = m_cloudShadow.slabKmPerFrame > kCloudShadowSlabStillKm ? kCloudShadowSlabMarginKm : 0.0f;
  const float vMin = (baseY - marginKm - dropKm) * cosE - (camAlong + radiusKm) * sinE;
  const float vMax = (topY + marginKm) * cosE - (camAlong - radiusKm) * sinE;
  cc.halfU = radiusKm * (1.0f + 2.0f / float(kCloudShadowMapSize));
  cc.halfV = 0.5f * (vMax - vMin) * 1.05f + 2.0f * radiusKm / float(kCloudShadowMapSize);
  // Centres snapped to the cascade's texels, so re-bakes resample the same rays.
  const float texelU = 2.0f * cc.halfU / float(kCloudShadowMapSize);
  const float texelV = 2.0f * cc.halfV / float(kCloudShadowMapSize);
  cc.centerU = std::round(camU / texelU) * texelU;
  cc.centerV = std::round(0.5f * (vMin + vMax) / texelV) * texelV;
  cc.slabBaseKm = baseY;
  cc.slabTopKm = topY;
  // What the window has to spare beyond the layer, less the half texel the centre was snapped by.
  const float spareV = cc.halfV - 0.5f * (vMax - vMin) - 0.5f * texelV;
  cc.slabReachKm = std::min(marginKm + std::max(spareV, 0.0f) / std::max(cosE, 1e-3f), kCloudShadowSlabReachKm);
  cc.valid = true;
  cc.stale = false;
  return cc;
}

void Renderer::Impl::dispatchCloudShadowMapRows(PassRecorder& rec, uint32_t map, uint32_t k,
                                                const CloudShadowCascade& params, uint32_t slot,
                                                uint32_t row0, uint32_t rows) {
  AtmosphereArgs args = getCloudArgs();
  const auto setLane = [k](vec4& v, float value) { (&v.x)[k] = value; };
  setLane(args.cloudShadowDirX[map], params.dir.x);
  setLane(args.cloudShadowDirY[map], params.dir.y);
  setLane(args.cloudShadowDirZ[map], params.dir.z);
  setLane(args.cloudShadowCenterU[map], params.centerU);
  setLane(args.cloudShadowHalfU[map], params.halfU);
  setLane(args.cloudShadowCenterV[map], params.centerV);
  setLane(args.cloudShadowHalfV[map], params.halfV);
  args.cloudShadowBakeTarget = map | (k << 4u) | (slot << 8u);
  args.cloudShadowBakeRow0 = row0;
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudShadowMap);
  rec.bindSampler(2, sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f));
  rec.bindTexture(3, m_cloudNvdfSdf[m_cloudNvdfSdfFront]);
  rec.bindTexture(4, m_cloudHorizonMap);
  rec.bindTexture(5, m_cloudBeerMap);
  rec.setPass(PassId::cloud_shadow_map);
  rec.dispatch((kCloudShadowMapSize + 7u) / 8u, (rows + 7u) / 8u, 1u);
}

// Layer 2 patch-field map (cloud_layer2_map.comp, lib/cloud_nubis3_common.slangh kCloudLayer2Map*).
// The fields hold still in the cloud frame, so the map is baked only when the camera has drifted
// kCloudLayer2MapRecentreKm from its centre over the clouds (camera travel plus wind) or the layer's
// seed changed. The centre snaps to the coarse texel, a multiple of the fine one, so both grids keep
// their texel positions and a re-centre bakes the same values where the old map and the new overlap.
void Renderer::Impl::updateCloudLayer2Map(PassRecorder& rec) {
  if (!m_cloudLayer2Map.isValid()) {
    return;
  }
  AtmosphereArgs args = getCloudArgs();
  CloudLayer2MapState& map = m_cloudLayer2MapState;
  const float camX = args.cameraWorldPosYUpKm.x - args.cloudWindOffset.x;
  const float camZ = args.cameraWorldPosYUpKm.z - args.cloudWindOffset.y;
  const float driftKm = std::sqrt((camX - map.centerX) * (camX - map.centerX) + (camZ - map.centerZ) * (camZ - map.centerZ));
  if (map.valid && map.seed == args.cloudLayer2NoiseSeed && driftKm <= kCloudLayer2MapRecentreKm) {
    return;
  }
  map.centerX = std::round(camX / kCloudLayer2MapCoarseTexelKm) * kCloudLayer2MapCoarseTexelKm;
  map.centerZ = std::round(camZ / kCloudLayer2MapCoarseTexelKm) * kCloudLayer2MapCoarseTexelKm;
  map.seed = args.cloudLayer2NoiseSeed;
  map.valid = true;
  args.cloudLayer2MapCenterX = map.centerX;
  args.cloudLayer2MapCenterZ = map.centerZ;

  GpuZone zone(rec.gpu(), "Atmosphere Cloud Layer 2 Map Bake");
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::Repeat, SamplerDesc::kLodClampNone);
  rec.barrier();
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, cloudDensityNoise3D());
  rec.bindSampler(2, cloudSampler);
  rec.bindTexture(3, m_cloudLayer2Map);
  rec.setPass(PassId::cloud_layer2_map);
  rec.dispatch((kCloudLayer2MapSize + 7u) / 8u, (kCloudLayer2MapSize + 7u) / 8u, 2u);
}

// Cirrus map (cloud_cirrus_map.comp, lib/cloud_cirrus.slangh). The pattern depends on the seed alone:
// coverage, height and wind are applied where it is read.
void Renderer::Impl::updateCloudCirrusMap(PassRecorder& rec) {
  if (!m_cloudCirrusMap.isValid()
      || (m_cloudCirrusMapBaked && m_cloudCirrusMapSeed == m_settings.cloudCirrusNoiseSeed)) {
    return;
  }
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Cirrus Map Bake");
  const AtmosphereArgs args = getAtmosphereArgs();
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudCirrusMap, 0);
  rec.setPass(PassId::cloud_cirrus_map);
  // Shader declares [numthreads(8, 8, 1)].
  rec.dispatch((kCloudCirrusMapSize + 7u) / 8u, (kCloudCirrusMapSize + 7u) / 8u, 1u);

  bakeCloudSheetMips(rec, m_cloudCirrusMap, PassId::cloud_cirrus_map_mip);
  m_cloudCirrusMapBaked = true;
  m_cloudCirrusMapSeed = m_settings.cloudCirrusNoiseSeed;
}

// Altocumulus map (cloud_altocumulus_map.comp, lib/cloud_altocumulus.slangh), likewise; ~6 MB, made on first use.
void Renderer::Impl::updateCloudAltocumulusMap(PassRecorder& rec) {
  if (m_cloudAltocumulusMapBaked && m_cloudAltocumulusMapSeed == m_settings.cloudAltocumulusNoiseSeed) {
    return;
  }
  if (!m_cloudAltocumulusMap.isValid()) {
    replaceTexture(rec, m_cloudAltocumulusMap, createTexture(rec, "Atmosphere Cloud Altocumulus Map", TextureType::Tex2D,
      Format::RGBA8Unorm, kCloudAltocumulusMapSize, kCloudAltocumulusMapSize, 1, kCloudAltocumulusMapMipLevels));
  }
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Altocumulus Map Bake");
  const AtmosphereArgs args = getAtmosphereArgs();
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudAltocumulusMap, 0);
  rec.setPass(PassId::cloud_altocumulus_map);
  // Shader declares [numthreads(8, 8, 1)].
  rec.dispatch((kCloudAltocumulusMapSize + 7u) / 8u, (kCloudAltocumulusMapSize + 7u) / 8u, 1u);
  bakeCloudSheetMips(rec, m_cloudAltocumulusMap, PassId::cloud_altocumulus_map_mip);
  m_cloudAltocumulusMapBaked = true;
  m_cloudAltocumulusMapSeed = m_settings.cloudAltocumulusNoiseSeed;
}

// A linear tap at each destination texel's centre is the 2x2 box over the source level, and repeat
// addressing wraps the tiling map's edges into it.
void Renderer::Impl::bakeCloudSheetMips(PassRecorder& rec, const Texture& map, PassId pass) {
  const GpuHandle boxSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);
  rec.setPass(pass);
  for (uint32_t level = 1; level < map.desc.mipLevels; ++level) {
    rec.barrier();
    rec.bindTexture(0, map, level - 1);
    rec.bindSampler(1, boxSampler);
    rec.bindTexture(2, map, level);
    const uint32_t size = std::max(map.desc.width >> level, 1u);
    rec.dispatch((size + 7u) / 8u, (size + 7u) / 8u, 1u);
  }
  rec.barrier();
}

// The sun beam through the cloud sheets (cloud_cirrus_shadow.comp, cloudSheetShadowMapSunOpticalDepth): each
// sheet's mean, and with cloud shadows on, this frame's shadows in the cloud shadow map's last layer.
void Renderer::Impl::updateCloudSheetShadows(PassRecorder& rec) {
  m_cloudCirrusShadow = CloudSheetShadow {};
  m_cloudAltocumulusShadow = CloudSheetShadow {};
  m_cloudSheetShadowDir = Vector3(0.0f, 0.0f, 0.0f);
  const AtmosphereArgs key = getCloudArgs();
  const float length = std::sqrt(key.sunDirection.x * key.sunDirection.x + key.sunDirection.y * key.sunDirection.y
                                 + key.sunDirection.z * key.sunDirection.z);
  const float dirY = key.sunDirection.y / std::max(length, 1e-6f);
  const bool cirrus = !cloudArgsNoCirrus(key) && m_cloudCirrusMapBaked;
  const bool altocumulus = !cloudArgsNoAltocumulus(key) && m_cloudAltocumulusMapBaked;
  if (dirY <= 0.0f || (!cirrus && !altocumulus)) {
    return;
  }
  if (cirrus) {
    // Mean of the sheet's column over its map, against coverage (cirrusColumnShare). Measured from the
    // bake: filaments fill about 10.7% of an open sheet, within 5% across seeds.
    const float open = std::clamp((key.cloudCirrusCoverageMean - 0.2f) / 0.65f, 0.0f, 1.0f);
    const float meanColumn = 0.107f * open * open * (3.0f - 2.0f * open);
    // kCirrusBeamDepthScale in lib/cloud_cirrus.slangh and kCloudSheetMinSlantCos in lib/cloud_sheet.slangh.
    const float kCirrusBeamDepthScale = 1.0f - 0.75f * 0.75f;
    m_cloudCirrusShadow.meanDepth = kCirrusBeamDepthScale * key.cloudCirrusOpticalDepth * meanColumn / std::max(dirY, 0.05f);
  }
  if (altocumulus) {
    // Likewise (altocumulusColumnShare), within 8% across seeds and 10% across ripple amounts.
    const float open = std::clamp((key.cloudAltocumulusCoverageMean - 0.15f) / 0.85f, 0.0f, 1.0f);
    const float meanColumn = 0.25f * open * open * (3.0f - 2.0f * open);
    // kAltocumulusBeamDepthScale and kAltocumulusMinSlantCos in lib/cloud_altocumulus.slangh.
    const float kAltocumulusBeamDepthScale = 1.0f - 0.85f * 0.85f;
    m_cloudAltocumulusShadow.meanDepth = kAltocumulusBeamDepthScale * key.cloudAltocumulusOpticalDepth * meanColumn / std::max(dirY, 0.3f);
  }
  if (!m_settings.cloudVoxelShadowsEnable) {
    return;
  }
  m_cloudSheetShadowDir = Vector3(key.sunDirection.x / length, dirY, key.sunDirection.z / length);
  // A window centres where the camera's sun ray meets the sheet, or the ground's from above it.
  const auto place = [&](CloudSheetShadow& shadow, float altitude, float halfKm, float windX, float windZ) {
    const float radius = key.planetRadius + altitude;
    const float rho = std::min(key.planetRadius + key.cameraWorldPosYUpKm.y, radius - 0.1f);
    const float along = rho * dirY;
    const float toSheet = -along + std::sqrt(along * along + (radius - rho) * (radius + rho));
    // Whole texels of the drifting sheet, so the shadow holds still on it as the camera moves.
    const float texelKm = 2.0f * halfKm / float(kCloudShadowMapSize);
    const auto onSheet = [&](float camera, float dir, float wind) {
      return wind + std::round((camera + dir * toSheet - wind) / texelKm) * texelKm;
    };
    shadow.centerX = onSheet(key.cameraWorldPosYUpKm.x, m_cloudSheetShadowDir.x, windX);
    shadow.centerZ = onSheet(key.cameraWorldPosYUpKm.z, m_cloudSheetShadowDir.z, windZ);
    shadow.live = true;
  };
  if (cirrus) {
    place(m_cloudCirrusShadow, key.cloudCirrusAltitude, kCloudCirrusShadowHalfKm, key.cloudCirrusWindOffsetX, key.cloudCirrusWindOffsetZ);
  }
  if (altocumulus) {
    place(m_cloudAltocumulusShadow, key.cloudAltocumulusAltitude, kCloudAltocumulusShadowHalfKm,
          key.cloudAltocumulusWindOffsetX, key.cloudAltocumulusWindOffsetZ);
  }

  GpuZone zone(rec.gpu(), "Atmosphere Cloud Sheet Shadows");
  const AtmosphereArgs args = getCloudArgs();
  rec.barrier();
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudShadowMap);
  rec.bindSampler(2, sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::Repeat, SamplerDesc::kLodClampNone));
  rec.bindTexture(3, m_cloudCirrusMap);
  rec.bindTexture(4, cloudAltocumulusMapOrStandIn());
  rec.setPass(PassId::cloud_cirrus_shadow);
  rec.dispatch((kCloudShadowMapSize + 7u) / 8u, (kCloudShadowMapSize + 7u) / 8u, 1u);
  rec.barrier();
}

void Renderer::Impl::updateCloudShadowMap(PassRecorder& rec) {
  if (!m_cloudShadowMap.isValid() || !m_cloudHorizonMap.isValid() || !m_cloudVerticalOd.isValid()) {
    return;
  }
  const AtmosphereArgs current = getCloudArgs();
  CloudShadowMapState& sm = m_cloudShadow;
  const float windowKm = std::max(m_settings.cloudShadowMapWindowKm, 0.1f);

  // The cloud layer's move since the last frame: up at once, so that a sudden start does not leave a level
  // behind, and down smoothly. A jump is no move, every level is baked for it below.
  const float slabBaseKm = current.cloudAltitude;
  const float slabTopKm = current.cloudAltitude + current.cloudThickness;
  const float slabMoveKm = !sm.slabKnown ? 0.0f
    : std::max(std::fabs(slabBaseKm - sm.lastSlabBaseKm), std::fabs(slabTopKm - sm.lastSlabTopKm));
  const float slabDriftKm = slabMoveKm > kCloudShadowSlabReachKm ? 0.0f : slabMoveKm;
  sm.slabKmPerFrame = std::max(slabDriftKm, sm.slabKmPerFrame + (slabDriftKm - sm.slabKmPerFrame) * 0.1f);
  sm.lastSlabBaseKm = slabBaseKm;
  sm.lastSlabTopKm = slabTopKm;
  sm.slabKnown = true;

  // The cloud field: any change makes every cascade stale (re-baked in turn, not at once). Weather
  // drifts coverage every frame; a 1/512 step bounds the error without re-baking per frame.
  const float key[13] = {
    current.planetRadius, current.cloudAltitude, current.cloudThickness,
    std::round(current.cloudCoverageMean * 512.0f) / 512.0f,
    current.nvdfNominalCoverage, current.nvdfCoverageOffsetKm, current.nvdfProfileDepthKm,
    current.cloudNoiseTileKm, current.cloudHexTilingEnable, windowKm, float(m_cloudNvdfPublishCount),
    1.0f /* unused */, float(current.cloudKeyLight) };
  if (!sm.keyValid || memcmp(key, sm.key, sizeof(key)) != 0) {
    // A different window size changes every window, and a new key light (sun -> moon at dusk) every
    // direction: re-bake at once, not in turn. The cloud layer's height is judged per cascade below.
    const bool geometryChanged = !sm.keyValid || key[0] != sm.key[0] || key[9] != sm.key[9]
                              || key[12] != sm.key[12];
    for (uint32_t m = 0; m < 2; ++m) {
      for (uint32_t k = 0; k < kCloudShadowMapCascades; ++k) {
        CloudShadowCascade& cc = sm.cascade[m][k];
        cc.stale = true;
        if (geometryChanged) {
          cc.valid = false;
          cc.slot = k;
        }
      }
      if (geometryChanged) {
        sm.spare[m] = kCloudShadowMapCascades;
      }
    }
    if (geometryChanged) {
      sm.jobActive = false;
    }
    memcpy(sm.key, key, sizeof(key));
    sm.keyValid = true;

    // The vertical optical depth reads only the field and the slab: re-run it whole, now (cheap).
    GpuZone verticalZone(rec.gpu(), "Atmosphere Cloud Vertical Optical Depth");
    const AtmosphereArgs args = getAtmosphereArgs();
    rec.barrier();
    rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
    rec.bindTexture(1, m_cloudNvdfSdf[m_cloudNvdfSdfFront]);
    rec.bindTexture(2, m_cloudVerticalOd);
    rec.setPass(PassId::cloud_vertical_od);
    rec.dispatch((kCloudNvdfSizeXZ + 7u) / 8u, (kCloudNvdfSizeXZ + 7u) / 8u, 1u);
  }

  GpuZone zone(rec.gpu(), "Atmosphere Cloud Shadow Map Bake");

  // A cascade with nothing baked yet, or whose window the cloud layer has left, is baked whole, this
  // frame, in its own slot. A layer that only drifts gets there in turn, before that.
  const auto holdsLayer = [&](const CloudShadowCascade& cc) {
    return std::max(std::fabs(slabBaseKm - cc.slabBaseKm), std::fabs(slabTopKm - cc.slabTopKm)) <= cc.slabReachKm;
  };
  if (sm.jobActive && !holdsLayer(sm.jobParams)) {
    sm.jobActive = false;
  }
  bool barrierDone = false;
  for (uint32_t m = 0; m < 2; ++m) {
    for (uint32_t k = 0; k < kCloudShadowMapCascades; ++k) {
      CloudShadowCascade& cc = sm.cascade[m][k];
      if (cc.valid && holdsLayer(cc)) {
        continue;
      }
      if (sm.jobActive && sm.jobMap == m && sm.jobCascade == k) {
        sm.jobActive = false;  // baked whole now
      }
      const CloudShadowCascade params = cloudShadowCascadeFor(m, k, current);
      if (!barrierDone) {
        rec.barrier();
        barrierDone = true;
      }
      const uint32_t slot = cc.slot;
      dispatchCloudShadowMapRows(rec, m, k, params, slot, 0u, kCloudShadowMapSize);
      cc = params;
      cc.slot = slot;
      cc.bake = sm.bakes++;
    }
  }

  // Start the next re-bake: the cascade that is due the longest.
  if (!sm.jobActive) {
    constexpr uint32_t kCascades = 2u * kCloudShadowMapCascades;
    const CloudShadowCascade now[2] = { cloudShadowCascadeFor(0u, 0u, current), cloudShadowCascadeFor(1u, 0u, current) };
    CloudShadowLevelAge ages[kCascades];
    for (uint32_t i = 0; i < kCascades; ++i) {
      const uint32_t m = i / kCloudShadowMapCascades;
      const CloudShadowCascade& cc = sm.cascade[m][i % kCloudShadowMapCascades];
      // The chord between the two directions, since the cosine of a small angle has too few digits.
      const Vector3 turn { now[m].dir.x - cc.dir.x, now[m].dir.y - cc.dir.y, now[m].dir.z - cc.dir.z };
      const float chord = std::sqrt(turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
      const float driftX = now[0].bakeCameraCloudXZ.x - cc.bakeCameraCloudXZ.x;
      const float driftZ = now[0].bakeCameraCloudXZ.y - cc.bakeCameraCloudXZ.y;
      ages[i].turnDegrees = 2.0f * std::asin(std::min(0.5f * chord, 1.0f)) / kDegreesToRadians;
      ages[i].driftShare = std::sqrt(driftX * driftX + driftZ * driftZ) / (0.25f * cc.halfU);
      ages[i].halfWidthKm = cc.halfU;
      ages[i].stale = cc.stale;
      ages[i].bakesSince = sm.bakes - cc.bake;
    }
    const int next = nextCloudShadowLevel(ages, int(kCascades), now[0].halfU, m_settings.cloudShadowMapRebakeDegrees,
                                          m_settings.cloudShadowMapMaxLagDegrees);
    if (next >= 0) {
      sm.jobActive = true;
      sm.jobMap = uint32_t(next) / kCloudShadowMapCascades;
      sm.jobCascade = uint32_t(next) % kCloudShadowMapCascades;
      sm.jobRow = 0u;
      sm.jobParams = cloudShadowCascadeFor(sm.jobMap, sm.jobCascade, current);
    }
  }

  // With a fast-moving sun, bake enough rows per frame that the cascades of both maps (re-baked in
  // turn; the horizon map turns with the sun's azimuth) stay within cloudShadowMapMaxLagDegrees.
  // Measured with the viewer's --sun-speed, a fixed 32 rows let a 1 deg/s sunset light the deck for
  // a sun about a degree higher than it was.
  {
    const Vector3 sunNow = cloudShadowCascadeFor(0u, 0u, current).dir;
    const Vector3 prev = sm.lastSunDir;
    const float cosTurn = std::clamp(sunNow.x * prev.x + sunNow.y * prev.y + sunNow.z * prev.z, -1.0f, 1.0f);
    const float turnDeg = (prev.x == 0.0f && prev.y == 0.0f && prev.z == 0.0f)
                        ? 0.0f : std::acos(cosTurn) / kDegreesToRadians;
    sm.sunDegreesPerFrame += (std::min(turnDeg, 5.0f) - sm.sunDegreesPerFrame) * 0.1f;
    sm.lastSunDir = sunNow;
  }
  if (sm.jobActive) {
    // The same for a cloud layer on the move, which must not leave a window before its turn comes.
    constexpr int kRoundRows = int(kCloudShadowMapSize * kCloudShadowMapCascades * 2u);
    int rowsSetting = cloudShadowRowsForLag(m_settings.cloudShadowMapBakeRowsPerFrame, int(kCloudShadowMapSize),
                                            kRoundRows, sm.sunDegreesPerFrame, m_settings.cloudShadowMapMaxLagDegrees);
    if (sm.slabKmPerFrame > kCloudShadowSlabStillKm) {
      rowsSetting = cloudShadowRowsForLag(rowsSetting, int(kCloudShadowMapSize), kRoundRows, sm.slabKmPerFrame,
                                          kCloudShadowSlabLagKm);
    }
    const uint32_t rowsPerFrame = uint32_t(std::clamp(rowsSetting, 8, int(kCloudShadowMapSize)));
    const uint32_t rows = std::min(rowsPerFrame, kCloudShadowMapSize - sm.jobRow);
    if (!barrierDone) {
      rec.barrier();
    }
    dispatchCloudShadowMapRows(rec, sm.jobMap, sm.jobCascade, sm.jobParams, sm.spare[sm.jobMap], sm.jobRow, rows);
    sm.jobRow += rows;
    if (sm.jobRow >= kCloudShadowMapSize) {
      CloudShadowCascade& cc = sm.cascade[sm.jobMap][sm.jobCascade];
      const uint32_t oldSlot = cc.slot;
      cc = sm.jobParams;
      cc.slot = sm.spare[sm.jobMap];
      cc.bake = sm.bakes++;
      sm.spare[sm.jobMap] = oldSlot;
      sm.jobActive = false;
    }
  }
}

namespace {
  // [numthreads(8, 4, 8)] -> (32, 16, 32) groups for the 256x64x256 NVDF domain.
  constexpr uint32_t kNvdfGroupsX = (CLOUD_NVDF_SIZE_XZ + 7u) / 8u;
  constexpr uint32_t kNvdfGroupsY = (CLOUD_NVDF_SIZE_Y + 3u) / 4u;
  constexpr uint32_t kNvdfGroupsZ = (CLOUD_NVDF_SIZE_XZ + 7u) / 8u;

}

void Renderer::Impl::dispatchCloudDetailNoiseBake(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Detail Noise Bake");

  // The cumulus turbulence volume (billows, wisps, curl): a fixed pattern, so the bake reads no
  // constants. Mip 0 only: a storage descriptor takes a single-level view.
  rec.bindTexture(1, m_cloudCumulusNoise3D, 0);
  rec.setPass(PassId::cloud_cumulus_noise_baker);
  // Shader declares [numthreads(8, 8, 8)].
  const uint32_t groups = (kCloudDetailNoise3DSize + 7u) / 8u;
  rec.dispatch(groups, groups, groups);

  dispatchCloudDetailNoiseMips(rec, m_cloudCumulusNoise3D);
}

// The volume the density function reads (the cumulus turbulence volume).
const Texture& Renderer::Impl::cloudDensityNoise3D() const {
  return m_cloudCumulusNoise3D;
}

void Renderer::Impl::dispatchCloudDetailNoiseMips(PassRecorder& rec, const Texture& volume) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Detail Noise Mips");

  // A linear tap at each destination texel's centre is the 2x2x2 box over the source level, and
  // repeat addressing wraps the periodic volume's edges into it.
  const GpuHandle boxSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);

  rec.setPass(PassId::cloud_detail_noise_mip);
  for (uint32_t level = 1; level < kCloudDetailNoise3DMipLevels; ++level) {
    rec.barrier();
    rec.bindTexture(0, volume, level - 1);
    rec.bindSampler(1, boxSampler);
    rec.bindTexture(2, volume, level);
    // Shader declares [numthreads(4, 4, 4)].
    const uint32_t dim = std::max(kCloudDetailNoise3DSize >> level, 1u);
    const uint32_t groups = (dim + 3u) / 4u;
    rec.dispatch(groups, groups, groups);
  }
}

void Renderer::Impl::dispatchCloudNvdfOccupancy(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud NVDF Occupancy");

  const AtmosphereArgs& args = m_nvdfPendingArgs;

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudNvdfOccupancy);
  rec.bindTexture(2, m_cloudPlacementMap);

  // The placement map tiles at cloudNoiseTileKm and the NVDF's horizontal domain is one tile, so
  // repeat addressing keeps the voxel-centre taps continuous across the wrap seam.
  const GpuHandle placementSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::Repeat, 0.0f);
  rec.bindSampler(3, placementSampler);


  rec.setPass(PassId::cloud_nvdf_occupancy);
  rec.dispatch(kNvdfGroupsX, kNvdfGroupsY, kNvdfGroupsZ);
}

void Renderer::Impl::dispatchCloudNvdfJfaPass(PassRecorder& rec, uint32_t mode,
                                             uint32_t jumpSizeVoxels,
                                             uint32_t srcIdx, uint32_t dstIdx) {
  GpuZone zone(rec.gpu(), mode == 0u ? "Atmosphere Cloud NVDF JFA Seed" : "Atmosphere Cloud NVDF JFA Jump");

  const AtmosphereArgs& args = m_nvdfPendingArgs;

    CloudNvdfJfaArgs pushArgs = {};
  pushArgs.mode           = mode;
  pushArgs.jumpSizeVoxels = jumpSizeVoxels;
  rec.pushConstants(&pushArgs, sizeof(pushArgs));

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudNvdfOccupancy);
  rec.bindTexture(2, m_cloudNvdfJfa[srcIdx]);
  rec.bindTexture(3, m_cloudNvdfJfa[dstIdx]);


  rec.setPass(PassId::cloud_nvdf_jfa);
  rec.dispatch(kNvdfGroupsX, kNvdfGroupsY, kNvdfGroupsZ);
}

void Renderer::Impl::dispatchCloudNvdfResolve(PassRecorder& rec, uint32_t seedsIdx) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud NVDF Resolve");

  const AtmosphereArgs& args = m_nvdfPendingArgs;

  const uint32_t backIdx = 1u - m_cloudNvdfSdfFront;

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudNvdfOccupancy);
  rec.bindTexture(2, m_cloudNvdfJfa[seedsIdx]);
  rec.bindTexture(3, m_cloudNvdfSdf[backIdx]);


  rec.setPass(PassId::cloud_nvdf_resolve);
  rec.dispatch(kNvdfGroupsX, kNvdfGroupsY, kNvdfGroupsZ);
}

void Renderer::Impl::runCloudNvdfBakeFull(PassRecorder& rec) {
  // Orders the placement map bake from initialize() before the occupancy pass reads it.
  rec.barrier();

  const AtmosphereArgs currentArgs = getAtmosphereArgs();
  m_nvdfPendingArgs = currentArgs;
  m_nvdfPendingArgs.nvdfNominalCoverage = computeCloudNvdfNominalCoverage(m_settings, currentArgs.cloudCoverageMean);
  m_nvdfPendingArgs.cloudTypeMean = cloudNvdfDeckType(m_nvdfPendingArgs.nvdfNominalCoverage, currentArgs.cloudTypeMean);
  m_nvdfPendingArgs.cloudBodyBillowSizeKm = cloudNvdfBillowSizeKm(currentArgs.cloudBodyBillowSizeKm);
  m_nvdfPendingArgs.cloudBodyBillowGain = cloudNvdfBillowGain(currentArgs.cloudBodyBillowGain);
  dispatchCloudNvdfOccupancy(rec);
  rec.barrier();

  // Seed init writes ping-pong buffer 0; jump pass i reads (i % 2) and writes ((i + 1) % 2), so
  // the final seeds land in (passCount % 2).
  dispatchCloudNvdfJfaPass(rec, 0u, 0u, 1u, 0u);
  rec.barrier();
  for (uint32_t i = 0; i < kCloudNvdfJumpPassCount; ++i) {
    dispatchCloudNvdfJfaPass(rec, 1u, kCloudNvdfJumpSchedule[i], i % 2u, (i + 1u) % 2u);
    rec.barrier();
  }

  dispatchCloudNvdfResolve(rec, kCloudNvdfJumpPassCount % 2u);
  rec.barrier();
  m_cloudNvdfSdfFront = 1u - m_cloudNvdfSdfFront;
  m_nvdfPublishedNominalCoverage = m_nvdfPendingArgs.nvdfNominalCoverage;
  m_nvdfNominalCoverageValid = true;
  memset(&m_cachedVoxelGridKey, 0, sizeof(m_cachedVoxelGridKey));
  ++m_cloudNvdfPublishCount;

  // Any interrupted amortized re-bake is superseded by this full chain.
  m_nvdfBakeActive = false;
  m_nvdfJumpIdx    = 0;
}

void Renderer::Impl::stepCloudNvdfBake(PassRecorder& rec) {
  if (!m_nvdfBakeActive) {
    if (!needsCloudNvdfRebake()) {
      return;
    }
    // Start a re-bake: occupancy and seed init this frame, jump passes over the following frames.
    // The key is taken at the start, so an input that changes mid-bake starts a follow-up bake
    // once this one completes.
    const AtmosphereArgs currentArgs = getAtmosphereArgs();
    m_nvdfPendingArgs = currentArgs;
    m_nvdfPendingArgs.nvdfNominalCoverage = computeCloudNvdfNominalCoverage(m_settings, currentArgs.cloudCoverageMean);
    m_nvdfPendingArgs.cloudTypeMean = cloudNvdfDeckType(m_nvdfPendingArgs.nvdfNominalCoverage, currentArgs.cloudTypeMean);
    m_nvdfPendingArgs.cloudBodyBillowSizeKm = cloudNvdfBillowSizeKm(currentArgs.cloudBodyBillowSizeKm);
    m_nvdfPendingArgs.cloudBodyBillowGain = cloudNvdfBillowGain(currentArgs.cloudBodyBillowGain);
    cacheCloudNvdfBakeInputs();
    if (m_settings.cloudProfilingLog) {
      logInfo(format("[Cloud NVDF] re-bake started: nominal coverage ", m_nvdfPendingArgs.nvdfNominalCoverage,
                     " (live ", currentArgs.cloudCoverageMean, ")"));
    }
    dispatchCloudNvdfOccupancy(rec);
    rec.barrier();
    dispatchCloudNvdfJfaPass(rec, 0u, 0u, 1u, 0u);
    rec.barrier();
    m_nvdfBakeActive = true;
    m_nvdfJumpIdx    = 0;
    return;
  }

  // Advance the jump chain a bounded number of passes per frame.
  for (uint32_t n = 0; n < kCloudNvdfJumpPassesPerFrame && m_nvdfJumpIdx < kCloudNvdfJumpPassCount; ++n) {
    dispatchCloudNvdfJfaPass(rec, 1u, kCloudNvdfJumpSchedule[m_nvdfJumpIdx],
                             m_nvdfJumpIdx % 2u, (m_nvdfJumpIdx + 1u) % 2u);
    rec.barrier();
    ++m_nvdfJumpIdx;
  }

  if (m_nvdfJumpIdx >= kCloudNvdfJumpPassCount) {
    dispatchCloudNvdfResolve(rec, kCloudNvdfJumpPassCount % 2u);
    rec.barrier();
    m_cloudNvdfSdfFront = 1u - m_cloudNvdfSdfFront;
    m_nvdfPublishedNominalCoverage = m_nvdfPendingArgs.nvdfNominalCoverage;
    m_nvdfNominalCoverageValid = true;
    memset(&m_cachedVoxelGridKey, 0, sizeof(m_cachedVoxelGridKey));
    ++m_cloudNvdfPublishCount;
    m_nvdfBakeActive = false;
    m_nvdfJumpIdx    = 0;
  }
}

// Whether the body's bake coverage is too far from the live one. The live level-set offset,
// (coverage - nominal) x nvdfCoverageOffsetKm, grows and shrinks the bodies smoothly, so while the
// coverage is moving (a weather change) the body re-bakes only once the gap passes
// kNvdfCoverageBand. Once the coverage has held still for kNvdfCoverageSettleFrames a last bake
// lands on the exact value, so a settled sky matches a fresh start. Re-baking on every small step
// would queue back-to-back bakes through a transition and swap bodies in visible jumps.
bool Renderer::Impl::nvdfCoverageStale(float gap) const {
  constexpr float kNvdfCoverageBand = 0.05f;
  constexpr uint32_t kNvdfCoverageSettleFrames = 60;
  return gap > kNvdfCoverageBand || (gap > 1e-4f && m_coverageSteadyFrames >= kNvdfCoverageSettleFrames);
}

bool Renderer::Impl::needsCloudNvdfRebake() const {
  AtmosphereArgs args = getAtmosphereArgs();
  const float desiredNominalCoverage = computeCloudNvdfNominalCoverage(m_settings, args.cloudCoverageMean);
  const float thicknessQ = std::round(args.cloudThickness / 0.25f) * 0.25f;
  return m_cachedNvdfKey.cellSizeKm      != m_settings.cloudCellSizeKm
      || m_cachedNvdfKey.tileKm          != m_settings.cloudNoiseTileKm
      || m_cachedNvdfKey.columnFeather   != m_settings.cloudColumnFeather
      || m_cachedNvdfKey.columnTopShape  != m_settings.cloudColumnTopShape
      || m_cachedNvdfKey.columnTopVar    != m_settings.cloudColumnTopVariation
      || m_cachedNvdfKey.columnBaseVar   != m_settings.cloudColumnBaseVariation
      || nvdfCoverageStale(std::abs(m_cachedNvdfKey.nominalCoverage - desiredNominalCoverage))
      || m_cachedNvdfKey.thicknessQ      != thicknessQ
      || m_cachedNvdfKey.billowStrength  != args.cloudBodyBillowStrength
      || m_cachedNvdfKey.billowSizeKm    != cloudNvdfBillowSizeKm(args.cloudBodyBillowSizeKm)
      || m_cachedNvdfKey.billowGain      != cloudNvdfBillowGain(args.cloudBodyBillowGain)
      || m_cachedNvdfKey.deckType        != cloudNvdfDeckType(desiredNominalCoverage, args.cloudTypeMean);
}

void Renderer::Impl::cacheCloudNvdfBakeInputs() {
  const AtmosphereArgs& args = m_nvdfPendingArgs;
  m_cachedNvdfKey.cellSizeKm      = args.cloudCellSizeKm;
  m_cachedNvdfKey.tileKm          = args.cloudNoiseTileKm;
  m_cachedNvdfKey.columnFeather   = args.cloudColumnFeather;
  m_cachedNvdfKey.columnTopShape  = args.cloudColumnTopShape;
  m_cachedNvdfKey.columnTopVar    = args.cloudColumnTopVariation;
  m_cachedNvdfKey.columnBaseVar   = args.cloudColumnBaseVariation;
  m_cachedNvdfKey.nominalCoverage = args.nvdfNominalCoverage;
  m_cachedNvdfKey.thicknessQ      = std::round(args.cloudThickness / 0.25f) * 0.25f;
  m_cachedNvdfKey.billowStrength  = args.cloudBodyBillowStrength;
  m_cachedNvdfKey.billowSizeKm    = args.cloudBodyBillowSizeKm;
  m_cachedNvdfKey.billowGain      = args.cloudBodyBillowGain;
  m_cachedNvdfKey.deckType        = args.cloudTypeMean;  // pending args hold cloudNvdfDeckType's value
}

void Renderer::Impl::ensureCloudRenderRT(PassRecorder& rec, uint32_t width, uint32_t height) {
  // Zero extents can occur in early frames before the host has settled its size; allocate later.
  if (width == 0u || height == 0u) {
    return;
  }

  const bool extentsMatch = (m_cloudRenderExtentWidth == width) && (m_cloudRenderExtentHeight == height);
  if (extentsMatch && m_cloudRenderRT.isValid() && m_cloudDepthRT.isValid()
      && m_cloudRenderPrevious.isValid() && m_cloudDepthPrevious.isValid() && m_cloudDenoisedRT.isValid()
      && m_cloudFreshColor.isValid() && m_cloudStateRT.isValid() && m_cloudStatePrevious.isValid()
      && m_cloudFallbackTiles.isValid()) {
    return;
  }

  // Color (premultiplied cloud radiance + transmittance) and depth companion (32-bit float: the
  // march reaches 50+ km at the horizon), each with a history copy for reprojection. Zero clear =
  // "no cloud, full transmittance"; depth is overwritten every texel every frame.
  replaceTexture(rec, m_cloudRenderRT, createTexture(rec, "Atmosphere Cloud Render RT", TextureType::Tex2D,
    Format::RGBA16Float, width, height, 1, 1));
  replaceTexture(rec, m_cloudDepthRT, createTexture(rec, "Atmosphere Cloud Depth RT", TextureType::Tex2D,
    Format::RGBA32Float, width, height, 1, 1));
  replaceTexture(rec, m_cloudRenderPrevious, createTexture(rec, "Atmosphere Cloud Render Previous", TextureType::Tex2D,
    Format::RGBA16Float, width, height, 1, 1));
  replaceTexture(rec, m_cloudDepthPrevious, createTexture(rec, "Atmosphere Cloud Depth Previous", TextureType::Tex2D,
    Format::RGBA32Float, width, height, 1, 1));
  replaceTexture(rec, m_cloudDenoisedRT, createTexture(rec, "Atmosphere Cloud Render Denoised", TextureType::Tex2D,
    Format::RGBA16Float, width, height, 1, 1));
  // The temporal filter's per-pixel state (docs/cloud-temporal-filter.md): history length in samples,
  // and the short "fast" history of luminance and transmittance its change detection compares with.
  replaceTexture(rec, m_cloudStateRT, createTexture(rec, "Atmosphere Cloud Temporal State", TextureType::Tex2D,
    Format::RGBA16Float, width, height, 1, 1));
  replaceTexture(rec, m_cloudStatePrevious, createTexture(rec, "Atmosphere Cloud Temporal State Previous",
    TextureType::Tex2D, Format::RGBA16Float, width, height, 1, 1));
  // The rebuild pass's per-tile flag for the fallback pass: a tile of 16x16 pixels has a pixel to march.
  replaceTexture(rec, m_cloudFallbackTiles, createTexture(rec, "Atmosphere Cloud Fallback Tiles", TextureType::Tex2D,
    Format::R32Uint, (width + 15u) / 16u, (height + 15u) / 16u, 1, 1));
  replaceTexture(rec, m_cloudScreenTiles, Texture {});  // prepareCloudScreenTiles makes it while it is in use

  m_cloudTemporalHistoryValid = false;
  m_cloudClearFrames = 0u;  // new targets hold no clear constants yet
  m_cloudDenoisedClear = false;
  m_cloudRenderExtentWidth = width;
  m_cloudRenderExtentHeight = height;
  ensureCloudFreshTextures(rec, m_cloudFreshLayout);
  logInfo(format("[Cloud render] extent=", width, "x", height, " (internal resolution)"));
}

void Renderer::Impl::ensureCloudFreshTextures(PassRecorder& rec, CloudFreshLayout layout) {
  const bool fullPrecision = layout == CloudFreshLayout::QuarterFull || layout == CloudFreshLayout::Half;
  const uint32_t cell = layout == CloudFreshLayout::Sixteenth ? 4u : 2u;
  const uint32_t cellH = layout == CloudFreshLayout::Half ? 1u : cell;  // the half march's cells are 2x1
  const uint32_t cellsW = (m_cloudRenderExtentWidth + cell - 1u) / cell;
  const uint32_t cellsH = (m_cloudRenderExtentHeight + cellH - 1u) / cellH;
  if (m_cloudFreshColor.isValid() && m_cloudFreshLayout == layout
      && m_cloudFreshColor.desc.width == cellsW && m_cloudFreshColor.desc.height == cellsH) {
    return;
  }
  // The cell march's fresh samples (march pass -> rebuild pass), one texel per cell. They live for one
  // frame, so a new layout keeps the temporal history. The formats match the pass variants'
  // declarations: half precision for cloud_render_march and cloud_render_rebuild, full precision for
  // cloud_render_march_full and cloud_render_rebuild_full (quarter schedules 2 and 3).
  replaceTexture(rec, m_cloudFreshColor, createTexture(rec, "Atmosphere Cloud Fresh Color", TextureType::Tex2D,
    fullPrecision ? Format::RGBA32Float : Format::RGBA16Float, cellsW, cellsH, 1, 1));
  replaceTexture(rec, m_cloudFreshDepth, createTexture(rec, "Atmosphere Cloud Fresh Depth", TextureType::Tex2D,
    Format::RGBA32Float, cellsW, cellsH, 1, 1));
  replaceTexture(rec, m_cloudFreshAux, createTexture(rec, "Atmosphere Cloud Fresh Aux", TextureType::Tex2D,
    fullPrecision ? Format::RG32Float : Format::RG16Float, cellsW, cellsH, 1, 1));
  m_cloudFreshLayout = layout;
}

void Renderer::Impl::setCloudShadowCameraPosition(const Vector3& cameraWorldPosYUpKm) {
  m_cameraWorldPosYUpKm = cameraWorldPosYUpKm;
}

// The camera in the cloud frame (args.cameraWorldPosYUpKm): the resolved anchor, with its height
// measured from the ground datum and the cloud field's vertical offset taken out. Everything placed
// in the cloud frame (the lightning strike, numosWorldToCloudKm in the shaders) is relative to this.
// Whether the camera is inside a cloud layer's slab and moving, held for kCloudInsideMovingHoldFrames
// after it last was, so the march rate does not flip at every pause or slab edge.
void Renderer::Impl::updateCloudInsideMoving() {
  const float y = cloudFrameCameraKm().y;
  bool inside = false;
  if (m_settings.cloudEnabled && m_settings.cloudCoverageMean > 0.01f) {
    const float base = m_settings.cloudBaseHeightMeters * 0.001f;
    inside = inside || (y >= base && y <= base + std::max(m_settings.cloudDepthMeters, 0.0f) * 0.001f);
  }
  if (m_settings.cloudEnabled && m_settings.cloudLayer2Enable && m_settings.cloudLayer2CoverageMean > 0.01f) {
    const float base = m_settings.cloudLayer2FollowCamera ? y + m_settings.cloudLayer2CameraOffsetMeters * 0.001f
                                                          : m_settings.cloudLayer2BaseHeightMeters * 0.001f;
    inside = inside || (y >= base && y <= base + std::max(m_settings.cloudLayer2DepthMeters, 1.0f) * 0.001f);
  }
  // A centimeter a frame (about 0.6 m/s at 60 fps) counts as moving.
  constexpr float kMovingKmPerFrame = 1e-5f;
  if (inside && m_cloudAnchorSpeedEmaKm > kMovingKmPerFrame) {
    m_cloudInsideMovingFrames = kCloudInsideMovingHoldFrames;
  } else if (m_cloudInsideMovingFrames > 0u) {
    --m_cloudInsideMovingFrames;
  }
}

// A weather switch with no or a very short ease changes the cloud field in a frame or two. The screen
// filter's change test then shortens the history pixel by pixel, which leaves patches of stale cloud
// and blocks of fresh fill for a while. A jump in any of the inputs that shape the cloud field
// (beyond what an ease of about half a second moves in one frame) sets a soft reset for
// cloudWeatherJumpResetFrames frames: the screen pass caps every history at a couple of samples and
// sets no empty-pixel flags (screen pass bit 28).
void Renderer::Impl::updateCloudWeatherJump() {
  const Settings& s = m_settings;
  // Unit-free per-frame changes: coverage and type in their 0-1 range, densities and sizes relative.
  auto relative = [](float a, float b, float floor) { return std::abs(a - b) / std::max(std::max(std::abs(a), std::abs(b)), floor); };
  const float key[kCloudWeatherKeySize] = {
    s.cloudEnabled ? 1.0f : 0.0f, s.cloudLayer2Enable ? 1.0f : 0.0f,
    s.cloudCoverageMean, s.cloudCoverageSpread, s.cloudTypeMean, s.cloudTypeSpread,
    s.cloudLayer2CoverageMean, s.cloudLayer2TypeMean, s.nubis3ErosionStrength,
    s.cloudDensity, s.cloudLayer2DensityScale, s.cloudBaseHeightMeters, s.cloudDepthMeters,
    s.cloudLayer2BaseHeightMeters, s.cloudLayer2DepthMeters, s.cloudBodyBillowSizeKm };
  bool jump = false;
  if (m_cloudWeatherKeyValid) {
    const float* p = m_cloudWeatherKey;
    constexpr float kAbsoluteJump = 0.03f;  // a 0-1 field: an ease of 0.5 s at 60 fps moves 1 / 30
    constexpr float kRelativeJump = 0.05f;
    jump = key[0] != p[0] || key[1] != p[1];
    for (int i = 2; i <= 8; ++i) {
      jump = jump || std::abs(key[i] - p[i]) > kAbsoluteJump;
    }
    jump = jump || relative(key[9], p[9], 0.01f) > kRelativeJump || relative(key[10], p[10], 0.01f) > kRelativeJump
      || std::abs(key[11] - p[11]) > kRelativeJump * std::max(key[12], 100.0f)
      || relative(key[12], p[12], 100.0f) > kRelativeJump
      || std::abs(key[13] - p[13]) > kRelativeJump * std::max(key[14], 50.0f)
      || relative(key[14], p[14], 50.0f) > kRelativeJump
      || relative(key[15], p[15], 0.05f) > kRelativeJump;
  }
  std::copy(key, key + kCloudWeatherKeySize, m_cloudWeatherKey);
  m_cloudWeatherKeyValid = true;
  if (jump) {
    m_cloudWeatherJumpFrames = static_cast<uint32_t>(std::clamp(s.cloudWeatherJumpResetFrames, 0, 30));
  } else if (m_cloudWeatherJumpFrames > 0u) {
    --m_cloudWeatherJumpFrames;
  }
}

Vector3 Renderer::Impl::cloudFrameCameraKm() const {
  Vector3 camera = m_cameraWorldPosYUpKm;
  camera.y -= m_groundLevelYUpKm + m_settings.cloudVerticalOffsetWorldUnits / worldUnitsPerKm();
  return camera;
}

// Integrates the cloud motion once per frame (from updateFrame) as offset += velocity * dt into
// members that getAtmosphereArgs() reads. Integrating, rather than speed * time, means a changing
// wind eases the field instead of rescaling or rotating the whole accumulated offset. The
// accumulators grow with session time; the shaders' frac() wraps them.
void Renderer::Impl::advanceCloudMotion(float dt) {
  m_cloudAdvectStep = { 0.0f, 0.0f };
  // A paused, first or invalid frame (dt <= 0) leaves the field where it is.
  if (!(dt > 0.0f)) {
    return;
  }

  const float windDirection = m_settings.cloudWindDirection;
  const float windAngle = windDirection * kDegreesToRadians;
  const float windSpeed = m_settings.cloudWindSpeed;  // km/s
  m_cloudAdvectStep = { std::cos(windAngle) * windSpeed * dt, std::sin(windAngle) * windSpeed * dt };
  m_cloudAdvectOffset.x += m_cloudAdvectStep.x;
  m_cloudAdvectOffset.y += m_cloudAdvectStep.y;

  // Detail-field drift: .y is the convective rise (straight up at every height), .x the downwind
  // shear, which the shader scales by height fraction so tops stream downwind while bases stay put.
  // The shader takes the direction from cloudWindDirUnitX/Z; only the magnitudes integrate here.
  const float evoSpeed = m_settings.cloudEvolutionSpeed;   // km/s, convective rise
  const float shearSpeed = m_settings.cloudBoilSpeed;      // km/s, downwind top shear
  m_cloudEvolutionOffset.y += evoSpeed * dt;
  m_cloudEvolutionOffset.x += shearSpeed * dt;
  m_cloudEvolutionOffset.z = 0.0f;  // unused

  m_cloudBoilPhase = 0.0f;  // unused
}

// Lightning strike scheduler (advanceLightning), run once per frame from updateFrame before the
// pre-exposure, which follows the flash. placeLightning positions a new strike later in the frame,
// once the camera anchor is known. It owns the flicker envelope and strike position that
// getAtmosphereArgs publishes.
//
// Strikes arrive with exponential inter-arrival times at the lightningStrikesPerMinute mean rate
// (a Poisson process: irregular gaps, the occasional quick double). Each strike sets the envelope to
// a random peak and schedules 0-2 restrike pulses 40-150 ms apart; between pulses the envelope
// decays with a ~70 ms time constant. Real flashes flicker for 100-300 ms, and single-frame pops
// smear badly under the host's temporal accumulation.
std::atomic<bool> Renderer::Impl::s_lightningStrikeRequested { false };

// The flash's peak luminous intensity (rtx.atmosphere.lightningLuminousIntensity, candela) in NUMOS
// units: the sun's illuminance units (sunIlluminance x sunIntensity is the real sun's 1.27e5 lux,
// the calibration the night sky is built on) times km^2, so intensity / d_km^2 is the illuminance at
// d km. Physical, not pre-exposed.
float Renderer::Impl::lightningIntensityKm2() const {
  constexpr float kSunLux = 1.27e5f;
  const Vector3 sun = m_settings.sunIlluminance * m_settings.sunIntensity;
  const float sunLuminance = 0.2126f * sun.x + 0.7152f * sun.y + 0.0722f * sun.z;
  return std::max(m_settings.lightningLuminousIntensity, 0.0f) * (sunLuminance / kSunLux) * 1e-6f;
}

// lightningColor at unit luminance: the hue only, so the intensity stays the one setting.
Vector3 Renderer::Impl::lightningHue() const {
  const Vector3 c = m_settings.lightningColor;
  const float lum = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
  return lum > 1e-6f ? c * (1.0f / lum) : Vector3(1.0f, 1.0f, 1.0f);
}

// The CPU twins of numosWorldToCloudKm (lib/atmosphere_common.slangh): a render-space position into
// the cloud frame and back, measured from the rendered camera, whose cloud-frame position is
// cloudFrameCameraKm(). The host renders around its own camera position; NUMOS stores what it places
// world-anchored, in the frame the cloud march samples.
Vector3 Renderer::Impl::worldToCloudKm(const Vector3& renderPosition) const {
  const Vector3 rel = renderPosition - m_inputs.cameraPosition;
  Vector3 relYUp = m_inputs.zUp ? Vector3(rel.x, rel.z, rel.y) : rel;
  if (m_settings.flipUpAxis) {
    relYUp.y = -relYUp.y;
  }
  return cloudFrameCameraKm() + relYUp * (1.0f / worldUnitsPerKm());
}

Vector3 Renderer::Impl::cloudKmToWorld(const Vector3& cloudKm) const {
  Vector3 rel = cloudKm - cloudFrameCameraKm();
  if (m_settings.flipUpAxis) {
    rel.y = -rel.y;
  }
  const Vector3 relWorld = m_inputs.zUp ? Vector3(rel.x, rel.z, rel.y) : rel;
  return m_inputs.cameraPosition + relWorld * worldUnitsPerKm();
}

// The strike in render space.
Vector3 Renderer::Impl::lightningRenderPosition() const {
  return cloudKmToWorld(m_lightningStrikePosKm);
}

// ---- Ground level (docs/DESIGN.md "Ground level") ----
// Altitude zero for the sky, the height fog and the cloud field. Manual: groundLevelWorldUnits.
// Auto: the measured, world-anchored ground field (GroundField) evaluated under the resolved anchor:
// the level of the low ground of the region (groundSmoothingMeters, NUMOS metres), so the fog and the
// deck keep their heights above the land wherever the player goes, while a jump, a roof or a hill the
// player climbs does not move it (the field is a function of horizontal position, and a hill is above
// the region's low ground).
namespace {
  constexpr float  kGroundProbeAboveKm = 4.0f;     // probe rays start this far above the camera (NUMOS km)
  constexpr float  kGroundProbeBelowKm = 4.0f;     // ... and reach this far below it
  constexpr float  kGroundBinsPerSigma = 16.0f;    // the field's bins are this fraction of the smoothing
  constexpr double kGroundCutWindowSeconds = 2.0;  // after a camera cut the level is the field's, unfiltered
  constexpr double kGroundSettleSeconds = 10.0;    // ... and until then it may still move at the settle rate
  constexpr float  kGroundSettleMetersPerSecond = 4.0f;  // (true metres)
  // Afterwards the level in force moves with the distance travelled and barely with time: this much per
  // true metre the camera moves over the ground, plus a slow creep that lets a measurement still filling
  // in arrive while the camera stands.
  constexpr float  kGroundMetersPerMeterTravelled = 0.1f;
  constexpr float  kGroundCreepMetersPerSecond = 0.25f;
  // Further than this from the measured ground, the level in force is wrong by itself: with the fog's base far above
  // the land, all of it lies in fog that nothing shows through (it doubles every 60 m down with a falloff of 90 m).
  // That happens after a load on a mountain top, whose first two seconds saw only the summit, and at the edge
  // of a high plain. Then the level closes the rest of the gap by this share a second, a lifting mist.
  constexpr float  kGroundFarMeters = 40.0f;       // (true metres)
  constexpr float  kGroundFarPerSecond = 0.2f;
  constexpr float  kGroundEyeHeightMeters = 1.7f;  // the camera's feet (and an interior's floor) are this far below it
  constexpr float  kGroundEaseSeconds = 2.0f;      // the first measurement after a stand-in level fades in over this
  constexpr float  kGroundEaseMaxStepSeconds = 0.1f;  // ... and a hitch counts as this much of it at most
  constexpr float  kGroundEaseAfterSeconds = 0.5f;  // a configured level gives way at once to a measurement sooner than this
  constexpr float  kGroundStandInStepMeters = 25.0f;  // a camera step above this (true metres) re-seats the stand-in
  constexpr float  kGroundVisibilitySlack = 0.02f; // a probe hit is hidden if a blocker lies in front of its last 2 %
  constexpr float  kGroundFrustumMargin = 0.9f;    // a probe hit counts inside this fraction of the frustum's extent
  constexpr uint32_t kGroundEvaluateEvery = 4u;    // frames between evaluations of the field under the camera
  constexpr uint32_t kGroundOpaqueMask = 0x08u;    // the instance mask of NUMOS's rays against opaqueTlas (OBJECT_MASK_OPAQUE)

  // An engine-space vector into the atmosphere's Y-up frame (unscaled), as getAtmosphereArgs does.
  Vector3 engineToYUp(const Vector3& v, bool zUp, bool flip) {
    Vector3 yUp = zUp ? Vector3(v.x, v.z, v.y) : v;
    if (flip) {
      yUp.y = -yUp.y;
    }
    return yUp;
  }
}

namespace {
  // The frustum's half-extents as tangents (horizontal, vertical): the smallest |x / z| and |y / z| of
  // the four NDC corners through projectionToView (column-major), so an off-centre projection gives the
  // symmetric frustum inside it. False if the matrix gives nothing usable.
  bool groundProbeFrustumTangents(const float m[16], float& tanX, float& tanY) {
    tanX = tanY = 1e30f;
    for (int corner = 0; corner < 4; ++corner) {
      const float nx = (corner & 1) ? 1.0f : -1.0f, ny = (corner & 2) ? 1.0f : -1.0f;
      float v[4];
      for (int r = 0; r < 4; ++r) {
        v[r] = m[0 * 4 + r] * nx + m[1 * 4 + r] * ny + m[2 * 4 + r] * 0.5f + m[3 * 4 + r] * 1.0f;
      }
      if (!(std::fabs(v[3]) > 1e-12f)) {
        return false;
      }
      const float x = std::fabs(v[0] / v[3]), y = std::fabs(v[1] / v[3]), z = std::fabs(v[2] / v[3]);
      if (!(z > 1e-12f) || !std::isfinite(x) || !std::isfinite(y)) {
        return false;
      }
      tanX = std::min(tanX, x / z);
      tanY = std::min(tanY, y / z);
    }
    return tanX > 1e-6f && tanY > 1e-6f;
  }
}

void Renderer::Impl::updateGroundLevel(PassRecorder& rec, const Vector3& renderToWorld) {
  const bool zUp = m_inputs.zUp;
  const bool flip = m_settings.flipUpAxis;
  const float unitsPerKm = worldUnitsPerKm();
  const float dt = std::max(m_inputs.deltaSeconds, 0.0f);
  m_groundClockSeconds += dt;
  const double now = m_groundClockSeconds;
  // Possibly a different world: the host says so, or the anchor jumped (a teleport, a load, entering
  // an interior or another worldspace). Places at the same coordinates can then be unrelated, so the
  // field (cells and session mean) is discarded and measured afresh, and probes still in flight from
  // the old world are dropped when they return. A camera cut alone (a view change: another camera, a
  // scope, a menu over the same world) keeps the field: the world under it is the same one, and a
  // reset would trade a good measurement for the configured level until fresh probes return.
  const bool worldChanged = m_inputs.worldChanged || m_cloudAnchorCutThisFrame;
  const float unitsPerMeter = resolveUnitsPerMeter();
  const Vector3 anchorYUp = engineToYUp(m_cloudAnchor.resolvedRawWorldUnits, zUp, flip);
  // Interiors (FrameInputs::interior): nothing is measured (the room is not the ground, and an interior
  // lives at coordinates unrelated to the land outside); the field is discarded on leaving. The level is the floor
  // the camera came in at, lowered as the camera goes down (a cellar), so it is never above the camera.
  if (m_inputs.interior && m_settings.groundLevelAuto) {
    const float floorYUp = anchorYUp.y - kGroundEyeHeightMeters * unitsPerMeter;
    if (!m_groundInterior || worldChanged) {
      m_groundInteriorYUp = floorYUp;
      for (GroundProbeSlot& slot : m_groundProbeSlots) {
        slot.stale = slot.pending;
      }
    }
    m_groundInterior = true;
    m_groundStandInValid = false;
    m_groundWaitedSeconds = 0.0f;
    m_groundEaseSeconds = -1.0f;
    m_groundInteriorYUp = std::min(m_groundInteriorYUp, floorYUp);
    m_groundOutputYUp = m_groundInteriorYUp;
    m_groundOutputValid = false;  // leaving re-measures from scratch
    m_groundLevelYUpKm = m_groundInteriorYUp / unitsPerKm;
    m_groundLevelMeasured = true;
    m_groundLevelWorldUnits = flip ? -m_groundInteriorYUp : m_groundInteriorYUp;
    return;
  }
  const bool leftInterior = m_groundInterior;
  m_groundInterior = false;
  if (worldChanged || leftInterior) {
    m_groundField.reset();
    m_groundFieldValid = false;
    m_groundOutputValid = false;
    m_groundStandInValid = false;
    m_groundWaitedSeconds = 0.0f;
    m_groundEaseSeconds = -1.0f;
    for (GroundProbeSlot& slot : m_groundProbeSlots) {
      slot.stale = slot.pending;
    }
  }
  if (m_inputs.cameraCut || worldChanged || leftInterior) {
    m_groundFastUntil = now + kGroundCutWindowSeconds;
    m_groundSettleUntil = now + kGroundSettleSeconds;
  }
  const bool fast = now <= m_groundFastUntil;

  // The configured level, as a Y-up height in world units.
  const float configured = m_settings.groundLevelWorldUnits;
  float groundYUp = engineToYUp(zUp ? Vector3(0.0f, 0.0f, configured) : Vector3(0.0f, configured, 0.0f), zUp, flip).y;
  bool measured = false;

  if (m_settings.groundLevelAuto) {
    const float sigmaWorld = std::max(m_settings.groundSmoothingMeters, 100.0f) * 0.001f * unitsPerKm;
    if (m_groundField.sigma() != sigmaWorld && m_groundField.binCount() > 0u) {
      // configure() discards the field; the level in force glides to the new one (settle window).
      m_groundSettleUntil = now + kGroundSettleSeconds;
    }
    if (m_groundField.sigma() != sigmaWorld) {
      m_groundFieldValid = false;
    }
    m_groundField.configure(sigmaWorld / kGroundBinsPerSigma, sigmaWorld);
    auto addWorldPoint = [&](const Vector3& world) {
      const Vector3 p = engineToYUp(world, zUp, flip);
      m_groundField.addSample(p.x, p.z, p.y);
    };
    // Probe hits that have come back, in the world frame of the frame that cast them.
    for (GroundProbeSlot& slot : m_groundProbeSlots) {
      if (!slot.pending) {
        continue;
      }
      float hits[GROUND_PROBE_COUNT * 4];
      if (!rec.gpu().readBuffer(slot.readback.handle, hits, sizeof(hits))) {
        continue;  // still in flight
      }
      slot.pending = false;
      if (slot.stale) {
        slot.stale = false;
        continue;  // the old world's
      }
      m_groundField.beginBatch();
      for (uint32_t i = 0; i < GROUND_PROBE_COUNT; ++i) {
        if (hits[i * 4 + 3] > 0.5f) {
          addWorldPoint(Vector3(hits[i * 4 + 0], hits[i * 4 + 1], hits[i * 4 + 2]) + slot.renderToWorld);
        }
      }
    }
    // Host ground points, this frame's.
    m_groundField.beginBatch();
    for (uint32_t i = 0; m_inputs.groundPoints != nullptr && i < m_inputs.groundPointCount; ++i) {
      addWorldPoint(m_inputs.groundPoints[i] + renderToWorld);
    }
    // The field under the camera, every frame within a cut's window and every fourth otherwise: it moves
    // far slower than that, and the evaluation is the dearest part of the frame's work here.
    if (fast || !m_groundFieldValid || m_inputs.frameIndex % kGroundEvaluateEvery == 0u) {
      m_groundFieldValid = m_groundField.evaluate(anchorYUp.x, anchorYUp.z, m_groundFieldYUp);
    }
    if (m_groundFieldValid) {
      float height = m_groundFieldYUp;
      // Never above the camera's feet: whatever the camera stands on is at or above the ground, and what
      // the camera has seen so far can be the high ground alone (a slope it faces, the roofs around it).
      height = std::min(height, anchorYUp.y - kGroundEyeHeightMeters * unitsPerMeter);
      // The level in force follows that at a bounded rate (none within a cut's window): with the
      // distance travelled, so a walk takes the level along as the land changes, and barely with time,
      // so neither a measurement still filling in nor a jump pumps the fog while the camera stands.
      const float dx = anchorYUp.x - m_groundHoldAnchorYUp.x;
      const float dz = anchorYUp.z - m_groundHoldAnchorYUp.z;
      if (!m_groundOutputValid || fast) {
        m_groundOutputYUp = height;
      } else {
        const float gapMeters = std::fabs(height - m_groundOutputYUp) / std::max(unitsPerMeter, 1e-6f);
        const float perSecond = std::max(now <= m_groundSettleUntil ? kGroundSettleMetersPerSecond : kGroundCreepMetersPerSecond,
                                         (gapMeters - kGroundFarMeters) * kGroundFarPerSecond);
        const float step = perSecond * unitsPerMeter * dt + kGroundMetersPerMeterTravelled * std::sqrt(dx * dx + dz * dz);
        m_groundOutputYUp += std::min(std::max(height - m_groundOutputYUp, -step), step);
      }
      m_groundHoldAnchorYUp = anchorYUp;
      m_groundOutputValid = true;
      groundYUp = m_groundOutputYUp;
      measured = true;
    } else if (m_groundOutputValid) {
      groundYUp = m_groundOutputYUp;  // re-measuring after a reset: hold, do not fall back to the configured level
      measured = true;
    }
    // Nothing measured yet and no level configured (0, the default): 0 is the host's origin, which can be
    // hundreds of metres from the land, and a measurement can take seconds to come (a level still loading,
    // a view of the sky). The camera's feet stand in: held where they first were, lowered with the camera
    // (as in an interior), and re-seated by a cut or a step no walk makes (a camera placed after the load).
    // A configured level is the user's word and is used as it is until then; so is 0 with a host that never gives
    // anything to measure, where a stand-in would never be replaced.
    const float feetYUp = anchorYUp.y - kGroundEyeHeightMeters * unitsPerMeter;
    m_groundProbesSeen = m_groundProbesSeen || m_inputs.opaqueTlas != 0
                       || (m_inputs.groundPoints != nullptr && m_inputs.groundPointCount > 0u);
    if (!measured) {
      if (configured == 0.0f && m_groundProbesSeen) {
        const Vector3 step(anchorYUp.x - m_groundStandInAnchorYUp.x, anchorYUp.y - m_groundStandInAnchorYUp.y,
                           anchorYUp.z - m_groundStandInAnchorYUp.z);
        const float stepMax = kGroundStandInStepMeters * unitsPerMeter;
        const bool seat = !m_groundStandInValid || m_inputs.cameraCut
                       || step.x * step.x + step.y * step.y + step.z * step.z > stepMax * stepMax;
        m_groundStandInYUp = seat ? feetYUp : std::min(m_groundStandInYUp, feetYUp);
        m_groundStandInAnchorYUp = anchorYUp;
        m_groundStandInValid = true;
        groundYUp = m_groundStandInYUp;
      } else {
        m_groundStandInValid = false;
      }
      m_groundWaitedYUp = groundYUp;
      m_groundWaitedSeconds += std::min(dt, kGroundEaseMaxStepSeconds);
    } else {
      // The first measurement: the fog and the clouds go from the level used until now, the stand-in or the
      // configured one, to it smoothly, not in one frame. One that comes within a few frames of a load sets a
      // configured level right at once: nothing has been seen with it yet.
      if (m_groundStandInValid || m_groundWaitedSeconds > kGroundEaseAfterSeconds) {
        m_groundEaseOffsetYUp = m_groundWaitedYUp - groundYUp;
        m_groundEaseSeconds = 0.0f;
        m_groundStandInValid = false;
      } else if (m_groundEaseSeconds >= 0.0f) {
        m_groundEaseSeconds += std::min(dt, kGroundEaseMaxStepSeconds);
      }
      m_groundWaitedSeconds = 0.0f;
      if (m_groundEaseSeconds >= kGroundEaseSeconds) {
        m_groundEaseSeconds = -1.0f;
      }
      if (m_groundEaseSeconds >= 0.0f) {
        const float t = m_groundEaseSeconds / kGroundEaseSeconds;
        const float left = 1.0f - t * t * (3.0f - 2.0f * t);
        groundYUp = std::min(groundYUp + m_groundEaseOffsetYUp * left, std::max(groundYUp, feetYUp));
      }
    }
    if (m_inputs.opaqueTlas != 0) {
      dispatchGroundProbes(rec, renderToWorld, sigmaWorld);
    }
  }

  m_groundLevelYUpKm = groundYUp / unitsPerKm;
  m_groundLevelMeasured = measured;
  m_groundLevelWorldUnits = flip ? -groundYUp : groundYUp;
}

// One batch of probes (lib/ground_probe.h) into a free readback slot; nothing when all are in flight.
void Renderer::Impl::dispatchGroundProbes(PassRecorder& rec, const Vector3& renderToWorld, float sigmaWorld) {
  GroundProbeSlot* slot = nullptr;
  for (GroundProbeSlot& s : m_groundProbeSlots) {
    if (!s.pending) {
      slot = &s;
      break;
    }
  }
  if (slot == nullptr) {
    return;
  }
  const size_t size = size_t(GROUND_PROBE_COUNT) * 4u * sizeof(float);
  if (!m_groundProbeHits.isValid()) {
    replaceBuffer(rec, m_groundProbeHits, createBuffer(rec, "Ground Probe Hits", BufferUsage::Structured, size));
  }
  if (!slot->readback.isValid()) {
    replaceBuffer(rec, slot->readback, createBuffer(rec, "Ground Probe Readback", BufferUsage::Readback, size));
  }
  const float unitsPerKm = worldUnitsPerKm();
  GroundProbeArgs a {};
  a.originWorld = m_inputs.cameraPosition;
  a.probeCount = GROUND_PROBE_COUNT;
  // As far as the field's kernel reaches around the camera.
  a.radiusWorld = GroundField::kKernelSigmas * sigmaWorld;
  a.startAboveWorld = kGroundProbeAboveKm * unitsPerKm;
  a.lengthWorld = (kGroundProbeAboveKm + kGroundProbeBelowKm) * unitsPerKm;
  a.sequenceBase = m_groundProbeSequence;
  a.isZUp = m_inputs.zUp ? 1u : 0u;
  a.flipUpAxis = m_settings.flipUpAxis ? 1u : 0u;
  // Only hits the camera sees (ground_probe.comp.slang): inside the frustum, less a margin for what the
  // host culled a frame ago or against a jittered projection.
  a.validate = 1u;
  a.visibilitySlack = kGroundVisibilitySlack;
  // What a probe may land on: the opaque instances, and what the host adds as ground (its water).
  a.groundMask = kGroundOpaqueMask | (m_inputs.groundSurfaceMask & 0xFFu);
  const float* v = m_inputs.viewToWorld;
  const Vector3 forward = m_inputs.cameraForward;
  Vector3 right(v[0], v[1], v[2]), up(v[4], v[5], v[6]);
  const float rightLength = length(right), upLength = length(up);
  float tanX = 0.0f, tanY = 0.0f;
  const bool frustum = groundProbeFrustumTangents(m_inputs.projectionToView, tanX, tanY)
                    && rightLength > 1e-6f && upLength > 1e-6f;
  a.forwardWorld = forward;
  if (frustum) {
    right = right * (1.0f / rightLength);
    up = up * (1.0f / upLength);
    a.rightWorld = right;
    a.upWorld = up;
    a.tanHalfX = kGroundFrustumMargin * tanX;
    a.tanHalfY = kGroundFrustumMargin * tanY;
  } else {
    // Nothing usable: everything ahead of the camera counts.
    a.rightWorld = a.upWorld = Vector3(0.0f, 0.0f, 0.0f);
    a.tanHalfX = a.tanHalfY = 1.0f;
  }
  // Probes go where the view can see them: the sector of the disc between the frustum's corners, or the
  // whole disc when a corner looks steeply up or down (its footprint then wraps around the camera).
  a.azimuthCentre = 0.0f;
  a.azimuthHalfSpan = 3.14159265f;
  const Vector3 forwardYUp = engineToYUp(forward, m_inputs.zUp, m_settings.flipUpAxis);
  if (frustum && forwardYUp.x * forwardYUp.x + forwardYUp.z * forwardYUp.z > 0.25f * 0.25f) {
    const float centre = std::atan2(forwardYUp.z, forwardYUp.x);
    float halfSpan = 0.0f;
    bool sector = true;
    for (int corner = 0; corner < 4 && sector; ++corner) {
      const Vector3 d = engineToYUp(forward + right * ((corner & 1) ? tanX : -tanX) + up * ((corner & 2) ? tanY : -tanY),
                                    m_inputs.zUp, m_settings.flipUpAxis);
      const float horizontal = std::sqrt(d.x * d.x + d.z * d.z);
      sector = horizontal > 0.25f * length(d);
      float delta = std::atan2(d.z, d.x) - centre;
      delta -= 6.2831853f * std::floor(delta / 6.2831853f + 0.5f);
      halfSpan = std::max(halfSpan, std::fabs(delta));
    }
    if (sector && halfSpan < 2.5f) {
      a.azimuthCentre = centre;
      a.azimuthHalfSpan = std::min(1.1f * halfSpan + 0.02f, 3.14159265f);
    }
  }
  m_groundProbeSequence += GROUND_PROBE_COUNT;

  // The previous batch's copy out of the hits buffer comes first (hosts that only honour barrier()).
  rec.barrier();
  rec.bindAccelerationStructure(GROUND_PROBE_BINDING_ACCELERATION_STRUCTURE, m_inputs.opaqueTlas);
  rec.bindBuffer(GROUND_PROBE_BINDING_HITS, m_groundProbeHits.handle, 0, size);
  rec.pushConstants(&a, sizeof(a));
  rec.setPass(PassId::ground_probe);
  rec.dispatch((GROUND_PROBE_COUNT + GROUND_PROBE_GROUP_SIZE - 1) / GROUND_PROBE_GROUP_SIZE, 1u, 1u);
  rec.barrier();
  rec.gpu().copyBuffer(slot->readback.handle, 0, m_groundProbeHits.handle, 0, size);
  slot->renderToWorld = renderToWorld;
  slot->pending = true;
}


void Renderer::Impl::advanceLightning(float dt) {
  m_lightningEnvelopePrevious = m_lightningEnvelope;  // what last frame rendered
  if (!m_settings.lightningEnable) {
    m_lightningEnvelope = 0.0f;
    m_lightningPulsesLeft = 0;
    s_lightningStrikeRequested.store(false);  // don't bank a Test Strike while disabled
    return;
  }
  if (!(dt > 0.0f)) {
    return;  // pause / first frame: hold the envelope, no decay jump on resume
  }

  // xorshift32: cheap and deterministic per session; no distribution quality is needed.
  auto rand01 = [this]() -> float {
    uint32_t x = m_lightningRngState;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    m_lightningRngState = x;
    return static_cast<float>(x >> 8) * (1.0f / 16777216.0f);
  };

  // Envelope decay (~70 ms time constant), cut to 0 (the glow, haze and scene light go inert) once
  // the flash's brightest glow, at the strike's core, is down to 1e-4 of the scene's own light: a
  // white cloud under the sky updateRadianceScale tracks (last frame's), sunLuminance x relative /
  // pi. That is invisible at any time of day. A fixed fraction of the peak would end a night flash
  // while it is still far brighter than everything else, a visible pop. A night flash fades for
  // ~1.4 s, a day one for ~0.3 s.
  constexpr float kDecayTau = 0.07f;
  constexpr float kSunLux = 1.27e5f;  // as lightningIntensityKm2: the sun's luminance cancels
  m_lightningEnvelope *= std::exp(-dt / kDecayTau);
  const float intensity = std::max(m_settings.lightningLuminousIntensity, 0.0f);
  const float endEnvelope = intensity > 0.0f
    ? 1e-4f * m_skyRelativeLuminance * (kSunLux * 1e6f / kPi) / (intensity * kLightningCoreGlowPerKm2)
    : 1.0f;
  if (m_lightningEnvelope < std::max(endEnvelope, 1e-12f)) {
    m_lightningEnvelope = 0.0f;
  }

  // Restrike pulses re-peak the envelope 0-2 times at random 40-150 ms gaps (multi-stroke flicker).
  if (m_lightningPulsesLeft > 0) {
    m_lightningTimeToPulse -= dt;
    if (m_lightningTimeToPulse <= 0.0f) {
      --m_lightningPulsesLeft;
      m_lightningEnvelope = std::max(m_lightningEnvelope, 0.45f + 0.55f * rand01());
      m_lightningTimeToPulse = 0.04f + 0.11f * rand01();
    }
  }

  // A per-frame Bernoulli draw at probability (rate / 60) * dt is a memoryless (Poisson) process:
  // exponential gaps with no countdown state. That matters because weather ramps the rate
  // continuously (clear 0, thunderstorm 12/min), and a countdown drawn at a low mid-blend rate
  // would sit on a minutes-long gap after the storm arrived. Rate 0 means manual strikes only.
  const float rate = std::max(m_settings.lightningStrikesPerMinute, 0.0f);
  bool fire = s_lightningStrikeRequested.exchange(false) || m_inputs.lightningStrike;
  if (rate > 0.0f && rand01() < (rate / 60.0f) * dt) {
    fire = true;
  }

  if (fire) {
    m_lightningEnvelope = 0.7f + 0.3f * rand01();
    m_lightningPulsesLeft = static_cast<int>(rand01() * 3.0f);  // 0-2 restrikes
    m_lightningTimeToPulse = 0.04f + 0.11f * rand01();
    m_lightningPlacePending = true;
    m_lightningPlaceAtInput = m_inputs.lightningStrike && m_inputs.lightningStrikeAtPosition;
  }
}

// Places a strike advanceLightning fired this frame. Separate because advanceLightning runs before
// the pre-exposure (which must see the flash) and the placement needs this frame's camera anchor.
void Renderer::Impl::placeLightning() {
  if (!m_lightningPlacePending) {
    return;
  }
  m_lightningPlacePending = false;
  if (m_lightningPlaceAtInput) {
    // A host-placed strike: render space into the cloud frame (the inverse of lightningRenderPosition).
    m_lightningStrikePosKm = worldToCloudKm(m_inputs.lightningStrikePosition);
    return;
  }
  // Uniform in area over an annulus around the camera in the cloud frame, low in the slab: bolts
  // glow brightest near the base, and a base-height flash lights the underside of the deck. A strike
  // where there is no cloud lights nothing, since the march term scales by local density, so no CPU
  // cloud query is needed.
  auto rand01 = [this]() -> float {
    uint32_t x = m_lightningRngState;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    m_lightningRngState = x;
    return static_cast<float>(x >> 8) * (1.0f / 16777216.0f);
  };
  constexpr float kMinStrikeKm = 1.0f;
  const float maxR = std::max(m_settings.lightningRangeKm, kMinStrikeKm + 0.1f);
  const float r = std::sqrt(kMinStrikeKm * kMinStrikeKm
                            + (maxR * maxR - kMinStrikeKm * kMinStrikeKm) * rand01());
  const float ang = rand01() * 2.0f * 3.14159265358979323846f;
  const float cloudThicknessKm = m_settings.cloudDepthMeters * 0.001f;
  const float strikeY = m_settings.cloudBaseHeightMeters * 0.001f + 0.15f * cloudThicknessKm;
  m_lightningStrikePosKm = Vector3(m_cameraWorldPosYUpKm.x + std::cos(ang) * r,
                                   strikeY,
                                   m_cameraWorldPosYUpKm.z + std::sin(ang) * r);
}

// Cloud screen pass entry point. The host calls it after its primary rays have written the linear
// view depth the march clamps against. Every bake the march reads (placement map, NVDF chain, shadow
// maps, dome LUT) ran earlier in the frame from computeLuts.
void Renderer::Impl::dispatchPostDepth(IGpu& gpu, GpuHandle linearViewZ, float missLinearViewZ) {
  PassRecorder recorder(gpu);
  PassRecorder& rec = recorder;
  m_missLinearViewZ = missLinearViewZ;
  // The aerial perspective's froxel lighting and integration keep their samples in front of this
  // frame's visible surfaces, so they run here, whatever the cloud pass does below.
  dispatchAerialPerspectiveNear(rec, linearViewZ, missLinearViewZ);
  // debugDispatchCloudRender skips the pass for an A/B frame-time read. The pass is also skipped
  // when nothing reads it: the composite ignores the RT unless m_cloudCompositeActive (with clouds
  // off the pass would only write "no cloud", an exact identity). The debug views read the RT
  // directly, so an active debug view keeps the pass running.
  const bool debugViewActive = m_inputs.debugViewActive;
  if (!m_initialized || !m_settings.debugDispatchCloudRender || !m_cloudRenderRT.isValid()
      || (!m_cloudCompositeActive && !debugViewActive)) {
      m_cloudTemporalHistoryValid = false;
    m_cloudClearFrames = 0u;
    m_cloudClearSkipThisFrame = false;
    m_cloudDenoisedThisFrame = false;
    m_cloudCirrusThisFrame = false;
    if (m_initialized) {
      dispatchCloudSampleStatistics(rec);
    }
    publishOutputs();
    return;
  }

  // Orders the LUT, SDF and shadow map writes from computeLuts, and the host's linearViewZ write,
  // before this pass reads them.
  rec.barrier();

  dispatchCloudRender(rec, linearViewZ);
  dispatchCloudDenoise(rec);
  dispatchCloudCirrusComposite(rec, linearViewZ);
  dispatchCloudSampleStatistics(rec);
  publishOutputs();
}

// Edge-aware spatial filter after the temporal one (cloud_denoise.comp.slang), into its own texture:
// the host composites that, while m_cloudRenderRT stays next frame's unfiltered history.
void Renderer::Impl::dispatchCloudDenoise(PassRecorder& rec) {
  // A tile without cloud keeps the denoised output of the last frame, so there has to be one.
  const bool tiles = m_cloudScreenTilesThisFrame && m_cloudDenoisedThisFrame;
  m_cloudDenoisedThisFrame = false;
  if (m_settings.cloudSpatialDenoise <= 0.0f || !m_cloudDenoisedRT.isValid() || m_settings.cloudProfilingMode != 0) {
    return;
  }
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Denoise");
  // Clear-sky skip: the screen pass dispatched nothing and its targets hold the clear constants; a denoise of
  // those last wrote this output (a pure function of the two inputs), so it already holds what it would write.
  if (m_cloudClearSkipThisFrame && m_cloudDenoisedClear) {
    m_cloudDenoisedThisFrame = true;
    return;
  }
  // Written from clear inputs: this frame's screen pass took the clear path (dispatched or skipped).
  m_cloudDenoisedClear = m_cloudClearFrames > 0u;
  struct CloudDenoiseArgs {
    float params[4];
  };
  const CloudDenoiseArgs denoiseArgs { { std::min(m_settings.cloudSpatialDenoise, 1.0f), 0.05f,
    std::max(m_settings.cloudHistoryDepthTolerance, 0.01f), tiles ? 1.0f : 0.0f } };
  rec.barrier();
  rec.setPass(PassId::cloud_denoise);
  rec.bindConstants(0, &denoiseArgs, sizeof(denoiseArgs));
  rec.bindTexture(1, m_cloudRenderRT);
  rec.bindTexture(2, m_cloudDepthRT);
  rec.bindTexture(3, m_cloudDenoisedRT);
  rec.bindTexture(4, m_cloudScreenTiles.isValid() ? m_cloudScreenTiles : m_cloudFallbackTiles);
  rec.dispatch((m_cloudRenderExtentWidth + 7u) / 8u, (m_cloudRenderExtentHeight + 7u) / 8u, 1u);
  m_cloudDenoisedThisFrame = true;
}

bool Renderer::Impl::getCloudOffsetAtPlayer(float& offsetWorldUnits) const {
  const AtmosphereArgs args = getAtmosphereArgs();
  // Callers read the last cloud snapshot; the live camera may already belong to another frame.
  if (!m_cloudAnchorHasFirstSample || args.cloudAltitude < 0.0f || args.cloudThickness <= 0.0f) {
    return false;
  }

  const Vector3 freecamOffset = m_cloudAnchor.rawWorldUnitsFreecam - m_cloudAnchor.rawWorldUnits;
  const Vector3 player = m_cloudAnchor.source == CloudAnchor::Source::CameraWorldOverride
    ? m_cloudAnchor.resolvedRawWorldUnits - freecamOffset
    : m_cloudAnchor.rawWorldUnits + m_cloudHostWorldOrigin;  // world position (host world origin)
  const float playerHeight = m_inputs.zUp ? player.z : player.y;
  const float upSign = m_settings.flipUpAxis ? -1.0f : 1.0f;
  const float layerMidpointKm = args.cloudAltitude + 0.5f * args.cloudThickness;
  // Move the datum instead of pushing the cloud shell below the planet surface.
  offsetWorldUnits = upSign * (playerHeight - m_groundLevelWorldUnits)
    - layerMidpointKm * args.worldUnitsPerKm;
  return std::isfinite(offsetWorldUnits);
}

void Renderer::Impl::traceCloudPlacement(const AtmosphereArgs& args) {
  if (!m_traceCloudPlacement) {
    m_cloudPlacementTraceFrame = 0;
    return;
  }
  if (m_cloudPlacementTraceFrame++ % 120 != 0) {
    return;
  }

  const Vector3 activePosition = m_inputs.cameraPosition;
  const auto& anchor = m_cloudAnchor;
  logInfo(format(
    "[Numos placement] frame=", m_cloudRenderFrameIdx,
    " freecam=", (m_inputs.cameraPosition != m_inputs.cameraPositionGame),
    " source=", static_cast<uint32_t>(anchor.source),
    " raw=(", anchor.rawWorldUnits.x, ",", anchor.rawWorldUnits.y, ",", anchor.rawWorldUnits.z, ")",
    " active=(", activePosition.x, ",", activePosition.y, ",", activePosition.z, ")",
    " resolved=(", anchor.resolvedRawWorldUnits.x, ",", anchor.resolvedRawWorldUnits.y, ",", anchor.resolvedRawWorldUnits.z, ")",
    " shaderKm=(", args.cameraWorldPosYUpKm.x, ",", args.cameraWorldPosYUpKm.y, ",", args.cameraWorldPosYUpKm.z, ")",
    " groundUnits=", m_groundLevelWorldUnits, (m_groundLevelMeasured ? " (measured)" : " (configured)"),
    " groundKm=", m_groundLevelYUpKm,
    " cameraAltitudeM=", args.cameraAltitudeKm * 1000.0f,
    " cloudCameraAltitudeM=", args.cameraWorldPosYUpKm.y * 1000.0f,
    " cloudOffsetUnits=", m_settings.cloudVerticalOffsetWorldUnits,
    " cloudBaseM=", args.cloudAltitude * 1000.0f,
    " cloudDepthM=", args.cloudThickness * 1000.0f,
    " baseFromCameraM=", (args.cloudAltitude - args.cameraWorldPosYUpKm.y) * 1000.0f,
    " topFromCameraM=", (args.cloudAltitude + args.cloudThickness - args.cameraWorldPosYUpKm.y) * 1000.0f,
    " unitsPerKm=", args.worldUnitsPerKm,
    " planetRadiusKm=", args.planetRadius,
    " zUp=", args.isZUp, " flipUp=", args.flipUpAxis,
    " cloudEnabled=", args.cloudEnabled, " coverage=", args.cloudCoverageMean));
}

// The quality level scales the settings the host chose rather than replacing them, so a game's own
// froxel size or sample cap keeps its relative weight at every level. The quarter march of Medium and
// Low is resolved in cloudMarchStride.
void Renderer::Impl::applyQualityLevel() {
  const int32_t level = std::clamp(m_settings.qualityLevel, 0, 2);
  if (level == 0) {
    return;
  }
  Settings& s = m_settings;
  const float froxelSizeScale = level == 1 ? 1.5f : 2.0f;
  const float froxelSliceScale = level == 1 ? 2.0f / 3.0f : 0.5f;
  s.aerialPerspectiveFroxelSizePixels = std::clamp(
    static_cast<int32_t>(std::lround(float(s.aerialPerspectiveFroxelSizePixels) * froxelSizeScale)), 2, 64);
  s.aerialPerspectiveFroxelDepthSlices = std::clamp(
    static_cast<int32_t>(std::lround(float(s.aerialPerspectiveFroxelDepthSlices) * froxelSliceScale)), 16, 256);
  if (level >= 2) {
    s.cloudPerformancePreset = 1;
    s.cloudViewSamplesMax = std::max(s.cloudViewSamplesMax / 2u, 2u);
  }
}

// The screen march rate (docs/cloud-temporal-filter.md, "Choosing the march rate"). The sparse rates run in
// the screen pass's temporal-filter path: the filter on, the normal profiling mode.
//
// Auto takes the sparsest stride k (1, 2, 4) that passes both tests:
//  * Motion: while the history is resampled it keeps about F = 1 / (1 - cloudTemporalHistoryWeight) frames,
//    and a pixel gets its own march once every k^2 frames. The change test compares the history with a fast
//    history of kFastSamples (4) samples, so the window must hold at least that many of the pixel's own
//    marches: F / k^2 >= 4. At the default 0.95 (F = 20): k <= 2. The sixteenth march (16 > 5) never
//    qualifies; it stays a manual choice.
//  * Magnification: the layer reaches the screen at the upscaler's ratio s = output / render (per axis), and
//    the upscaler is told to trust it as is, so its noise and its reconstruction show at s output pixels per
//    render pixel. A stride-k march costs what a full-rate march at 1/k of the resolution costs, and in motion
//    it is about as noisy (k^2 fewer own samples at the same pixel area, against k^2 larger pixels with the
//    full count); in a still view it converges to the full resolution. So it is acceptable where that
//    equal-cost full-rate march would be: no coarser than the coarsest upscale the full-rate layer holds up
//    at, the host upscaler's own limit kMaxUpscale = 3 (DLSS Ultra Performance; in game the full-rate layer
//    scaled cleanly there): k * s <= 3; and no fewer lines than that ratio leaves at the lowest output the
//    renderer targets, 1080 / 3 = 360: renderHeight / k >= 360.
//  At the defaults: native and DLSS Quality (s 1.5) with a render height of at least 720 take the quarter
//  march; Balanced (1.72), Performance (2) and Ultra Performance (3) march at full rate.
uint32_t Renderer::Impl::cloudMarchStride() const {
  if (m_settings.cloudTemporalHistoryWeight <= 0.0f || m_settings.cloudProfilingMode != 0) {
    return 1u;
  }
  switch (m_settings.cloudMarchRate) {
  case 1: return 1u;
  case 2: return 2u;
  case 3: return 4u;
  case 4: return 1u;  // the half march (cloudHalfMarchActive)
  default: break;
  }
  // Inside a cloud layer and moving, every pixel's cloud is volumetric and the history is short
  // (the motion-ambiguity cap), so a quarter march leaves about one own sample per pixel: Auto
  // marches at full rate there (updateCloudInsideMoving).
  if (m_settings.cloudFullRateInsideCloud && m_cloudInsideMovingFrames > 0u) {
    return 1u;
  }
  constexpr float kFastSamples = 4.0f;          // the change test's fast history (cloud_render.comp.slang)
  constexpr float kMaxUpscale = 3.0f;           // the coarsest host upscale the full-rate layer holds up at
  constexpr float kMinEquivalentLines = 360.0f; // that upscale at the lowest targeted output (1080 / 3)
  const float renderHeight = float(m_inputs.renderHeight);
  if (!(renderHeight > 0.0f)) {
    return 1u;
  }
  const float outputHeight = m_inputs.outputHeight > 0u ? float(m_inputs.outputHeight) : renderHeight;
  const float upscale = std::max(outputHeight / renderHeight, 1.0f);
  const float movingFrames = 1.0f / std::max(1.0f - std::min(m_settings.cloudTemporalHistoryWeight, 0.98f), 1e-3f);
  uint32_t stride = 1u;
  for (uint32_t k : { 2u, 4u }) {
    const float kf = float(k);
    if (movingFrames / (kf * kf) >= kFastSamples && kf * upscale <= kMaxUpscale
        && renderHeight / kf >= kMinEquivalentLines) {
      stride = k;
    }
  }
  // Medium and Low drop the magnification tests: the quarter march then runs at any resolution, as
  // long as the history holds enough of a pixel's own marches.
  if (m_settings.qualityLevel >= 1 && movingFrames / 4.0f >= kFastSamples) {
    stride = std::max(stride, 2u);
  }
  // The ray budget (cloudMarchRayBudgetMillions): past it Auto takes the next sparser march whatever
  // the motion and magnification tests say, so the march's cost stops growing with the render
  // resolution.
  const float budget = m_settings.cloudMarchRayBudgetMillions * 1.0e6f;
  if (budget > 0.0f) {
    const float pixels = float(m_inputs.renderWidth) * renderHeight;
    while (stride < 4u && pixels / float(stride * stride) > budget) {
      stride *= 2u;
    }
  }
  return stride;
}

// The half march (cloudMarchRate 4): every pixel's own march every 2nd frame, the frame's samples a
// checkerboard. Auto takes it only with cloudMarchHalfAuto, where it would march at full rate because the
// quarter march fails the magnification tests (or the motion test at a short history weight), and the
// half march passes the same tests with k^2 = 2 (k = sqrt 2 per axis):
//  * motion: F / 2 >= 4 (F = 1 / (1 - cloudTemporalHistoryWeight); 10 at the default 0.95);
//  * magnification: sqrt 2 * s <= 3 (s <= 2.12: Balanced 1.72 and Performance 2 pass, Ultra Performance 3
//    does not) and renderHeight / sqrt 2 >= 360 (at least 510 render lines).
// Inside a cloud layer while moving Auto keeps the full rate (cloudFullRateInsideCloud), and the ray budget
// has already made its choice (a stride still 1 after it means the full-rate rays fit the budget).
bool Renderer::Impl::cloudHalfMarchActive() const {
  if (m_settings.cloudTemporalHistoryWeight <= 0.0f || m_settings.cloudProfilingMode != 0) {
    return false;
  }
  if (m_settings.cloudMarchRate == 4) {
    return true;
  }
  if (m_settings.cloudMarchRate != 0 || !m_settings.cloudMarchHalfAuto || cloudMarchStride() != 1u) {
    return false;
  }
  if (m_settings.cloudFullRateInsideCloud && m_cloudInsideMovingFrames > 0u) {
    return false;
  }
  constexpr float kFastSamples = 4.0f;          // as in cloudMarchStride
  constexpr float kMaxUpscale = 3.0f;
  constexpr float kMinEquivalentLines = 360.0f;
  constexpr float kHalfStride = 1.41421356f;    // k for a march of every 2nd pixel (k^2 = 2)
  const float renderHeight = float(m_inputs.renderHeight);
  if (!(renderHeight > 0.0f)) {
    return false;
  }
  const float outputHeight = m_inputs.outputHeight > 0u ? float(m_inputs.outputHeight) : renderHeight;
  const float upscale = std::max(outputHeight / renderHeight, 1.0f);
  const float movingFrames = 1.0f / std::max(1.0f - std::min(m_settings.cloudTemporalHistoryWeight, 0.98f), 1e-3f);
  return movingFrames / (kHalfStride * kHalfStride) >= kFastSamples && kHalfStride * upscale <= kMaxUpscale
      && renderHeight / kHalfStride >= kMinEquivalentLines;
}

namespace {

CloudLens toCloudLens(const LensGeometry& g) {
  CloudLens lens {};
  lens.eyepieceCenter = vec3(g.eyepieceCenter.x, g.eyepieceCenter.y, g.eyepieceCenter.z);
  lens.eyepieceRadius = g.eyepieceRadius;
  lens.axis = vec3(g.axis.x, g.axis.y, g.axis.z);
  lens.magnification = std::max(g.magnification, 1e-3f);
  lens.right = vec3(g.right.x, g.right.y, g.right.z);
  lens.apertureAspect = std::max(g.apertureAspect, 0.0f);
  lens.up = vec3(g.up.x, g.up.y, g.up.z);
  lens.objectiveCenter = vec3(g.objectiveCenter.x, g.objectiveCenter.y, g.objectiveCenter.z);
  return lens;
}

// The cloud screen pass's lens table (cloud_lens.h) from FrameInputs::lenses.
CloudLensArgs makeCloudLensArgs(const FrameInputs& inputs) {
  CloudLensArgs args {};
  for (uint32_t slot = 0; slot < kMaxLenses; ++slot) {
    const Lens& lens = inputs.lenses[slot];
    if (lens.active) {
      args.lensMask |= 1u << slot;
      args.lenses[slot] = toCloudLens(lens.current);
    }
    if (lens.previousActive) {
      args.previousLensMask |= 1u << slot;
      args.lenses[kMaxLenses + slot] = toCloudLens(lens.previous);
    }
    if (lens.active && lens.previousActive && lens.historyValid && !inputs.cameraCut) {
      args.historyMask |= 1u << slot;
    }
  }
  return args;
}

// AtmosphereArgs::cloudScreenInterleave flags of the screen passes, as in cloud_screen_tiles.slangh.
constexpr uint32_t kCloudScreenTilesBit = 1u << 30u;
constexpr uint32_t kCloudScreenTilesRestartBit = 1u << 31u;

} // namespace

// Whether this frame's screen passes leave out the tiles without cloud (cloudSkipUnseenTiles), and the flags for them.
// Call it before the history is marked valid. The counts of the frames before start over when they describe other
// targets, another schedule or dropped history, or when the tile pass did not run last frame.
void Renderer::Impl::prepareCloudScreenTiles(PassRecorder& rec, bool cellSchedule, AtmosphereArgs& args) {
  m_cloudScreenTilesThisFrame = m_settings.cloudSkipUnseenTiles && cellSchedule;
  if (!m_cloudScreenTilesThisFrame) {
    return;
  }
  bool restart = !m_cloudTemporalHistoryValid || m_cloudScreenTilesFrame + 1u != m_cloudRenderFrameIdx
              || m_cloudScreenTilesLayout != m_cloudFreshLayout;
  if (!m_cloudScreenTiles.isValid()) {
    replaceTexture(rec, m_cloudScreenTiles, createTexture(rec, "Atmosphere Cloud Screen Tiles", TextureType::Tex2D,
      Format::R32Uint, (m_cloudRenderExtentWidth + 15u) / 16u, (m_cloudRenderExtentHeight + 15u) / 16u, 1, 1));
    restart = true;
  }
  m_cloudScreenTilesFrame = m_cloudRenderFrameIdx;
  m_cloudScreenTilesLayout = m_cloudFreshLayout;
  args.cloudScreenInterleave |= kCloudScreenTilesBit | (restart ? kCloudScreenTilesRestartBit : 0u);
}

void Renderer::Impl::dispatchCloudRender(PassRecorder& rec, GpuHandle linearViewZ) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Render (Nubis Cubed)");
  m_cloudClearSkipThisFrame = false;
  m_cloudScreenTilesThisFrame = false;

  if (!m_cloudRenderRT.isValid()) {
    return;  // ensureCloudRenderRT hasn't allocated yet (first frame with zero extent)
  }

  if (m_cloudLastRenderFrame + 1u != m_cloudRenderFrameIdx) {
    m_cloudTemporalHistoryValid = false;
  }
  std::swap(m_cloudRenderRT, m_cloudRenderPrevious);
  std::swap(m_cloudDepthRT, m_cloudDepthPrevious);
  std::swap(m_cloudStateRT, m_cloudStatePrevious);
  const bool splitQuarter = cloudQuarterSplitActive();
  const bool fullPrecision = cloudQuarterSplitFullPrecision();
  const bool half = cloudHalfMarchActive();
  // The full-rate pass only declares the fresh textures, so it keeps whatever layout they have.
  if (half) {
    ensureCloudFreshTextures(rec, CloudFreshLayout::Half);
  } else if (cloudSixteenthMarchActive() || splitQuarter || !m_cloudFreshColor.isValid()) {
    ensureCloudFreshTextures(rec, !splitQuarter ? CloudFreshLayout::Sixteenth
                                : (fullPrecision ? CloudFreshLayout::QuarterFull : CloudFreshLayout::Quarter));
  }
  AtmosphereArgs args = getCloudArgs();
  traceCloudPlacement(args);
  m_cloudProfileState.samples = args.cloudViewSamples;
  m_cloudProfileState.maxSamples = static_cast<uint32_t>(args.cloudViewSamplesMax);
  m_cloudProfileState.sampleSpacingKm = args.cloudViewStepKm;
  m_cloudProfileState.domePeriod    = m_cloudDomePeriodThisFrame;
  m_cloudProfileState.renderWidth   = m_cloudRenderExtentWidth;
  m_cloudProfileState.renderHeight  = m_cloudRenderExtentHeight;
  m_cloudProfileState.detailLod     = args.cloudDetailLodEnable;
  m_cloudProfileState.detailLodBias = args.cloudDetailLodBias;

  // Clear-sky skip. With no cloud to draw every schedule's passes write the same constants to every texel of the
  // colour, depth and state targets (the shader's clear path), so once both ping-pong copies hold them (two clear
  // frames in a row on the same targets) another clear frame would rewrite identical texels: nothing is dispatched.
  // The history bookkeeping below runs as if it had been, so the first cloudy frame is the same either way. The
  // reference path tracer (profiling mode 9) always runs.
  const bool clearPath = m_settings.cloudProfilingMode != 9 && cloudArgsClearSky(args);
  m_cloudClearSkipThisFrame = clearPath && m_cloudClearFrames >= 2u;
  m_cloudClearFrames = clearPath ? std::min(m_cloudClearFrames + 1u, 2u) : 0u;
  if (m_cloudClearSkipThisFrame) {
    m_cloudTemporalHistoryValid = true;
    m_cloudLastRenderFrame = m_cloudRenderFrameIdx;
    return;
  }

  const bool reference = m_settings.cloudProfilingMode == 9;
  const bool cellSchedule = cloudSixteenthMarchActive() || splitQuarter || half;
  prepareCloudScreenTiles(rec, cellSchedule && !reference && !clearPath, args);

  // Linear/repeat for the cloud volumes, matching the frac() tile wrap of the cloud math. It is
  // mip-capable so the detail-LOD taps can ask for explicit levels of the detail volume.
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::Repeat, SamplerDesc::kLodClampNone);

  // Linear/clamp for the sky LUTs: the sky-view LUT is keyed by (azimuth, elevation), and repeat
  // would alias the bottom row onto the top.
  const GpuHandle skyViewSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f);

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudScreenTiles.isValid() ? m_cloudScreenTiles : m_cloudFallbackTiles);
  rec.bindSampler(2, cloudSampler);
  rec.bindTexture(5, blueNoise());
  rec.bindTexture(6, m_cloudRenderRT);
  rec.bindTexture(7, m_skyViewLut);
  rec.bindSampler(9, skyViewSampler);
  rec.bindTexture(10, m_transmittanceLut);
  // Nubis3 model inputs: front SDF and detail volume.
  rec.bindTexture(13, m_cloudNvdfSdf[m_cloudNvdfSdfFront]);
  rec.bindTexture(14, cloudDensityNoise3D());
  rec.bindTexture(20, m_cloudShadowMap);
  rec.bindTexture(21, m_cloudHorizonMap);
  rec.bindTexture(22, m_cloudVerticalOd);
  rec.bindTexture(23, m_cloudLayer2Map);
  rec.bindTexture(24, m_cloudBeerMap);

  // Depth-aware march: slot 15 is this frame's primary-ray linear view depth from the host, slot 16
  // the depth companion RT this pass writes (format in ensureCloudRenderRT). These slots are local
  // to cloud_render.comp.slang, not the shared binding indices.
  rec.bindTexture(15, linearViewZ);
  rec.bindTexture(16, m_cloudDepthRT);
  rec.bindConstants(17, &m_inputs.camera, sizeof(Camera));
  rec.bindTexture(18, m_cloudRenderPrevious);
  rec.bindTexture(19, m_cloudDepthPrevious);
  rec.bindTexture(25, m_cloudFreshColor);
  rec.bindTexture(26, m_cloudFreshDepth);
  rec.bindTexture(27, m_cloudFreshAux);
  rec.bindTexture(28, m_cloudStateRT);
  rec.bindTexture(29, m_cloudStatePrevious);
  rec.bindTexture(31, m_cloudFallbackTiles);
  const CloudLensArgs lensArgs = makeCloudLensArgs(m_inputs);
  rec.bindConstants(30, &lensArgs, sizeof(lensArgs));

  if (m_cloudScreenTilesThisFrame) {
    GpuZone tilesZone(rec.gpu(), "Cloud Screen Tiles");
    rec.setPass(PassId::cloud_render_tiles);
    rec.dispatch((m_cloudRenderExtentWidth + 15u) / 16u, (m_cloudRenderExtentHeight + 15u) / 16u, 1);
    rec.barrier();
  }

  const bool fast = m_settings.cloudPerformancePreset == 1;
  if (reference) {
    // Reference path tracer (cloud_reference.slangh): ground truth for tuning the march.
    rec.setPass(PassId::cloud_render_reference);
  } else if (half) {
    rec.setPass(fast ? PassId::cloud_render_march_half_fast : PassId::cloud_render_march_half);
  } else if (fullPrecision) {
    rec.setPass(fast ? PassId::cloud_render_march_full_fast : PassId::cloud_render_march_full);
  } else if (cloudSixteenthMarchActive() || splitQuarter) {
    rec.setPass(fast ? PassId::cloud_render_march_fast : PassId::cloud_render_march);
  } else {
    rec.setPass(fast ? PassId::cloud_render_fast : PassId::cloud_render);
  }

  const uint32_t groupWidth = 8u;
  const uint32_t groupHeight = 8u;
  const uint32_t width = m_cloudRenderExtentWidth;
  const uint32_t height = m_cloudRenderExtentHeight;
  if (cellSchedule) {
    // Cell march in three dispatches: the march pass (one lane per cell) into the fresh buffers, the
    // rebuild pass (one lane per pixel, no march) from them, and the fallback pass (one lane per
    // pixel), which marches the pixels the rebuild marked. The sixteenth march always runs this way:
    // at 4x4 a group's own cells are too few for the one-pass schedule (its tiles show as 32 px
    // blocks). The quarter march runs this way with cloudQuarterMarchSchedule 1 to 3.
    // The half march's cells are 2x1 pixels, marched in a checkerboard.
    const uint32_t cell = splitQuarter || half ? 2u : 4u;
    const uint32_t cellH = half ? 1u : cell;
    const uint32_t cellsW = (width + cell - 1u) / cell;
    const uint32_t cellsH = (height + cellH - 1u) / cellH;
    // Each pass has its own GPU zone, so the timings show the rebuild apart from the marches.
    {
      GpuZone marchZone(rec.gpu(), "Cloud Cell March");
      rec.dispatch((cellsW + groupWidth - 1u) / groupWidth, (cellsH + groupHeight - 1u) / groupHeight, 1);
    }
    rec.barrier();
    if (!reference) {
      rec.setPass(half ? PassId::cloud_render_rebuild_half
                  : (fullPrecision ? PassId::cloud_render_rebuild_full : PassId::cloud_render_rebuild));
    }
    {
      // A rebuild lane resolves 2x2 pixels; the reference pass keeps one lane per pixel.
      GpuZone rebuildZone(rec.gpu(), "Cloud Rebuild");
      const uint32_t block = reference ? 1u : 2u;
      rec.dispatch((width + block * groupWidth - 1u) / (block * groupWidth),
                   (height + block * groupHeight - 1u) / (block * groupHeight), 1);
    }
    if (!reference) {
      rec.barrier();
      rec.setPass(half ? (fast ? PassId::cloud_render_fallback_half_fast : PassId::cloud_render_fallback_half)
                       : (fast ? PassId::cloud_render_fallback_fast : PassId::cloud_render_fallback));
      GpuZone fallbackZone(rec.gpu(), "Cloud Fallback");
      rec.dispatch((width + groupWidth - 1u) / groupWidth, (height + groupHeight - 1u) / groupHeight, 1);
    }
  } else {
    // The quarter march has one lane per 2x2 cell. The pass shifts its group grid each frame for
    // the temporal filter (cloud_render's tileShift), so it needs one more group per axis to keep
    // covering the edge pixels.
    const uint32_t cell = cloudQuarterMarchActive() ? 2u : 1u;
    const uint32_t shiftPad = 1u;
    rec.dispatch((width + cell * groupWidth - 1u) / (cell * groupWidth) + shiftPad,
                 (height + cell * groupHeight - 1u) / (cell * groupHeight) + shiftPad, 1);
  }
  m_cloudTemporalHistoryValid = true;
  m_cloudLastRenderFrame = m_cloudRenderFrameIdx;
}

void Renderer::Impl::dispatchCloudSampleStatistics(PassRecorder& rec) {
  if (m_cloudStatisticsPending) {
    std::vector<uint32_t> rows(size_t(m_cloudStatisticsGroups) * 4u);
    if (!rec.gpu().readBuffer(m_cloudStatisticsReadback.handle, rows.data(), rows.size() * sizeof(uint32_t))) {
      return;  // still in flight
    }
    const uint32_t* pRows = rows.data();
    uint64_t sum = 0u, active = 0u, pixels = 0u;
    m_cloudSamplesMaximum = 0u;
    for (uint32_t i = 0u; i < m_cloudStatisticsGroups; ++i) {
      sum += pRows[i * 4u];
      m_cloudSamplesMaximum = std::max(m_cloudSamplesMaximum, pRows[i * 4u + 1u]);
      active += pRows[i * 4u + 2u];
      pixels += pRows[i * 4u + 3u];
    }
    m_cloudSamplesMean = pixels ? double(sum) / double(pixels) : 0.0;
    m_cloudSamplesActiveMean = active ? double(sum) / double(active) : 0.0;
    m_cloudSamplesActivePercent = pixels ? 100.0 * double(active) / double(pixels) : 0.0;
    logInfo(format("[Cloud samples GPU] frame=", m_cloudStatisticsFrame,
      " base=", m_cloudStatisticsConfig.samples, " cap=", m_cloudStatisticsConfig.maxSamples,
      " spacingKm=", m_cloudStatisticsConfig.sampleSpacingKm,
      " meanAll=", m_cloudSamplesMean, " meanEvaluated=", m_cloudSamplesActiveMean,
      " max=", m_cloudSamplesMaximum, " evaluatedPercent=", m_cloudSamplesActivePercent));
    m_cloudStatisticsPending = false;
  }
  if (!m_settings.cloudProfilingLog || !m_settings.debugDispatchCloudRender
      || !m_cloudDepthRT.isValid() || m_cloudLastRenderFrame != m_cloudRenderFrameIdx) {
    return;
  }
  if (m_cloudStatisticsCounter++ % 120u != 0u) {
    return;
  }
  const uint32_t groupsX = (m_cloudRenderExtentWidth + 7u) / 8u;
  const uint32_t groupsY = (m_cloudRenderExtentHeight + 7u) / 8u;
  const uint32_t groups = groupsX * groupsY;
  const size_t size = size_t(groups) * 4u * sizeof(uint32_t);
  if (!m_cloudStatisticsGpu.isValid() || m_cloudStatisticsGpu.desc.size != size) {
    replaceBuffer(rec, m_cloudStatisticsGpu, createBuffer(rec, "Cloud Sample Statistics GPU", BufferUsage::Structured, size));
    replaceBuffer(rec, m_cloudStatisticsReadback, createBuffer(rec, "Cloud Sample Statistics Readback", BufferUsage::Readback, size));
  }
  // The screen pass wrote the depth RT just before this, and the copy reads what this dispatch
  // writes: hosts that only honour barrier() (gpu.h) need both.
  rec.barrier();
  rec.bindTexture(0, m_cloudDepthRT);
  rec.bindBuffer(1, m_cloudStatisticsGpu.handle, 0, size);
  rec.setPass(PassId::cloud_sample_statistics);
  rec.dispatch(groupsX, groupsY, 1u);
  rec.barrier();
  rec.gpu().copyBuffer(m_cloudStatisticsReadback.handle, 0, m_cloudStatisticsGpu.handle, 0, size);
  m_cloudStatisticsGroups = groups;
  m_cloudStatisticsFrame = m_cloudRenderFrameIdx;
  m_cloudStatisticsConfig = m_cloudProfileState;
  m_cloudStatisticsPending = true;
}

void Renderer::Impl::dispatchCloudSecondaryLut(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Secondary LUT");

  if (!m_cloudSecondaryLut.isValid()) {
    return;
  }

  AtmosphereArgs args = getCloudArgs();

  // Clear-sky skip. With no cloud and no cloud sheet the bake writes the same constant to every texel of the rows it
  // covers (its clear path, no blend). Once every row phase (mod 4: the periods 1, 2 and 4 divide it) has been
  // written that way since the last other write, the whole LUT holds what another clear frame would write:
  // nothing is dispatched.
  const bool domeClear = cloudArgsClearSky(args) && cloudArgsNoCirrus(args) && cloudArgsNoAltocumulus(args);
  if (domeClear && m_cloudDomeClearFinal) {
    m_cloudDomeSkippedThisFrame = true;
    return;
  }

  // Samplers as in dispatchCloudRender.
  const GpuHandle cloudSampler = sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::Repeat, SamplerDesc::kLodClampNone);

  const GpuHandle skyViewSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f);

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindSampler(2, cloudSampler);
  rec.bindTexture(5, blueNoise());
  rec.bindTexture(6, m_cloudSecondaryLut);
  rec.bindTexture(7, m_skyViewLut);
  rec.bindSampler(9, skyViewSampler);
  rec.bindTexture(10, m_transmittanceLut);
  // Nubis3 model inputs: front SDF and detail volume.
  rec.bindTexture(13, m_cloudNvdfSdf[m_cloudNvdfSdfFront]);
  rec.bindTexture(14, cloudDensityNoise3D());
  rec.bindTexture(20, m_cloudShadowMap);
  rec.bindTexture(21, m_cloudHorizonMap);
  rec.bindTexture(22, m_cloudVerticalOd);
  rec.bindTexture(23, m_cloudLayer2Map);
  rec.bindTexture(24, m_cloudBeerMap);
  rec.bindTexture(30, m_cloudCirrusMap);
  rec.bindTexture(31, cloudAltocumulusMapOrStandIn());

  rec.setPass(PassId::cloud_secondary_lut);

  // The shader declares [numthreads(4, 4, 1)]: the march is latency-bound (its time follows the
  // longest rays), and small groups schedule those best (8x8 measured 0.29 ms, 4x4 0.25 ms).
  // With an interleave period P the dispatch covers 1/P of the rows and the shader maps each
  // thread onto row P * y + phase.
  const uint32_t period = std::max(args.cloudDomeInterleave & 0xFFu, 1u);
  const uint32_t groupsX = (kCloudSecondaryLutWidth  + 3u) / 4u;
  const uint32_t groupsY = (kCloudSecondaryLutHeight / period + 3u) / 4u;
  rec.dispatch(groupsX, groupsY, 1);

  // The rows this dispatch wrote, as phases mod 4 (row = period * y + phase).
  const uint32_t phase = (args.cloudDomeInterleave >> 8u) & 0xFFu;
  uint32_t rows = 0u;
  for (uint32_t r = 0u; r < 4u; ++r) {
    rows |= (r % period == phase) ? (1u << r) : 0u;
  }
  m_cloudDomeClearRows = domeClear ? (m_cloudDomeClearRows | rows) : 0u;
  m_cloudDomeClearFinal = m_cloudDomeClearRows == 0xFu;
}

// The cloud sheets layered with the filtered cloud render, into their own texture: m_cloudRenderRT is next frame's
// history and may be what the host would composite, so it is never written. Off, none of this runs
// and the host composites the cloud render itself.
void Renderer::Impl::dispatchCloudCirrusComposite(PassRecorder& rec, GpuHandle linearViewZ) {
  // As in dispatchCloudDenoise: a tile without cloud keeps last frame's output.
  bool tiles = m_cloudScreenTilesThisFrame && m_cloudCirrusThisFrame;
  m_cloudCirrusThisFrame = false;
  if (!(m_settings.cloudCirrusEnable && m_cloudCirrusMapBaked)
      && !(m_settings.cloudAltocumulusEnable && m_cloudAltocumulusMapBaked)) {
    return;
  }
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Sheet Composite");
  const uint32_t width = m_cloudRenderExtentWidth;
  const uint32_t height = m_cloudRenderExtentHeight;
  if (!m_cloudCirrusRT.isValid() || m_cloudCirrusRT.desc.width != width || m_cloudCirrusRT.desc.height != height) {
    replaceTexture(rec, m_cloudCirrusRT, createTexture(rec, "Atmosphere Cloud Render Cirrus", TextureType::Tex2D,
      Format::RGBA16Float, width, height, 1, 1));
    tiles = false;
  }
  AtmosphereArgs args = getCloudArgs();
  args.cloudScreenInterleave |= tiles ? kCloudScreenTilesBit : 0u;
  const GpuHandle mapSampler = sampler(rec.gpu(), Filter::Linear, Filter::Linear, AddressMode::Repeat, SamplerDesc::kLodClampNone);
  const GpuHandle lutSampler = sampler(rec.gpu(), Filter::Linear, Filter::Nearest, AddressMode::ClampToEdge, 0.0f);
  rec.barrier();
  rec.setPass(PassId::cloud_cirrus_composite);
  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindConstants(1, &m_inputs.camera, sizeof(Camera));
  rec.bindSampler(2, mapSampler);
  rec.bindSampler(3, lutSampler);
  rec.bindTexture(4, m_cloudCirrusMap);
  rec.bindTexture(5, m_transmittanceLut);
  rec.bindTexture(6, m_skyViewLut);
  rec.bindTexture(7, m_multiscatteringLut);
  rec.bindTexture(8, m_cloudDenoisedThisFrame ? m_cloudDenoisedRT : m_cloudRenderRT);
  rec.bindTexture(9, m_cloudDepthRT);
  rec.bindTexture(10, m_cloudCirrusRT);
  rec.bindTexture(11, linearViewZ);
  rec.bindTexture(12, m_cloudScreenTiles.isValid() ? m_cloudScreenTiles : m_cloudFallbackTiles);
  rec.bindTexture(13, cloudAltocumulusMapOrStandIn());
  const float missLinearViewZ = m_missLinearViewZ;
  rec.pushConstants(&missLinearViewZ, sizeof(missLinearViewZ));
  rec.dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
  m_cloudCirrusThisFrame = true;
}

void Renderer::Impl::dispatchCloudPlacementMapBake(PassRecorder& rec) {
  GpuZone zone(rec.gpu(), "Atmosphere Cloud Placement Map Bake");

  // Baked at init and when needsCloudPlacementRebake() says an input changed. Fills the 512x512
  // RGBA8 map with the cluster, top-jitter and base-lift fields of
  // cloud_placement_map_baker.comp.slang.
  AtmosphereArgs args = getAtmosphereArgs();

  rec.bindConstants(0, &args, sizeof(AtmosphereArgs));
  rec.bindTexture(1, m_cloudPlacementMap);

  rec.setPass(PassId::cloud_placement_map_baker);

  // Shader declares [numthreads(8, 8, 1)].
  const uint32_t groupCount = (kCloudPlacementMapSize + 7u) / 8u;
  rec.dispatch(groupCount, groupCount, 1);
}

void Renderer::Impl::updateFrame(PassRecorder& rec, float deltaTimeSeconds) {
  m_animationSeconds += std::max(double(deltaTimeSeconds), 0.0);
  // How long the cloud coverage has held still (nvdfCoverageStale).
  m_coverageSteadyFrames = m_settings.cloudCoverageMean == m_lastCoverageMean ? m_coverageSteadyFrames + 1u : 0u;
  m_lastCoverageMean = m_settings.cloudCoverageMean;
  initialize(rec);
  uploadNightSky(rec);

  // Latched before any getAtmosphereArgs read this frame, so the composite's flag and the screen
  // pass skip cannot disagree if a setting flips mid-frame.
  m_cloudCompositeActive = m_settings.cloudRenderRTEnable && m_settings.cloudEnabled;

  // The integrators advance exactly once per frame, before any LUT bake or AtmosphereArgs read.
  advanceCloudMotion(deltaTimeSeconds);
  advanceTimeCycle(deltaTimeSeconds);
  updateCelestial();
  // Before the pre-exposure, which follows the flash; placeLightning below positions a new strike.
  advanceLightning(deltaTimeSeconds);
  updateRadianceScale();

  const Vector3 forward = m_inputs.cameraForward;

  // Positions and shader ray directions must use the same world-to-atmosphere conversion.
  const bool isZUp = m_inputs.zUp;
  const bool flipUpAxisForYUp = m_settings.flipUpAxis;
  auto toYUp = [isZUp, flipUpAxisForYUp](const Vector3& v) -> Vector3 {
    const Vector3 yUp = isZUp ? Vector3(v.x, v.z, v.y) : v;
    return flipUpAxisForYUp ? Vector3(yUp.x, -yUp.y, yUp.z) : yUp;
  };

  // ---- Cloud anchor ----
  // Resolve where the clouds are anchored this frame before anything downstream runs. Some engines
  // keep the camera translation out of the view matrix (the camera position then reads (0,0,0)), so
  // the anchor can also come from an explicit world position the host pushes.
  {
    const Vector3 rawWorldUnits        = m_inputs.cameraPositionGame;
    const Vector3 rawWorldUnitsFreecam = m_inputs.cameraPosition;
    // Both readings are kept for the debug view. They differ only while a free camera is flying,
    // and the anchor follows the free camera so clouds are positioned and oriented consistently.

    // useCameraWorldOverride + cameraWorldOverride let the game integration push the real camera
    // world position, in the same raw game units the camera position would have, converted with the
    // same toYUp and worldUnitsPerKm() as the view-matrix path, so the two are interchangeable.
    const bool useOverride = m_settings.useCameraWorldOverride;
    // Free-camera displacement in raw game units, zero unless a free camera is active. The host
    // builds the free camera's transform itself, so this is a real position change even on an
    // engine whose own camera translation never reaches the view matrix.
    const Vector3 freecamOffsetWorldUnits = rawWorldUnitsFreecam - rawWorldUnits;
    // Adding it to the override lets the free camera fly into the deck: the override says where the
    // player is, the offset where the viewer has flown relative to them. It is zero when the free
    // camera is off, so a per-frame override is unaffected.
    // A host that submits the scene around a moving render origin publishes that origin (the idea
    // comes from BetaRT, sambow23/dxvk-remix-gmod), and the camera's world position is render
    // position + origin. Without it the anchor would jump with each origin move and the clouds would
    // snap. The override is already a world position, so it takes no origin.
    m_cloudHostWorldOrigin = m_inputs.hasWorldOrigin ? m_inputs.worldOrigin : Vector3(0.0f);
    const Vector3 resolvedRawWorldUnits = useOverride
      ? m_settings.cameraWorldOverride + freecamOffsetWorldUnits
      : rawWorldUnitsFreecam + m_cloudHostWorldOrigin;
    const CloudAnchor::Source resolvedSource = useOverride
      ? CloudAnchor::Source::CameraWorldOverride
      : CloudAnchor::Source::CameraViewMatrix;

    const Vector3 posYUpKm = toYUp(resolvedRawWorldUnits) * (1.0f / worldUnitsPerKm());

    const Vector3 prevPosYUpKm = m_cloudAnchor.posYUpKm;
    const Vector3 deltaKm = posYUpKm - prevPosYUpKm;
    const Vector3 forwardYUpForAnchor = toYUp(forward);

    // Per-frame streak for the debug readout only, not the warning gate below. deltaKm == 0 while the
    // view rotates is also what a healthy engine reports while the player stands still looking
    // around; everMoved and cumulativeRotationRadians are what tell the two apart.
    const bool isStaticThisFrame = (deltaKm == Vector3(0.0f, 0.0f, 0.0f));
    const bool isRotatingThisFrame = (forwardYUpForAnchor != m_cloudAnchorPrevDirectionYUp);
    m_cloudAnchor.staticFrameCount =
      (isStaticThisFrame && isRotatingThisFrame) ? (m_cloudAnchor.staticFrameCount + 1u) : 0u;

    // A session-long "has it ever moved" latch plus the accumulated view rotation, which together
    // gate the warning below. They measure the raw view-matrix position, not the resolved anchor,
    // because the question is whether the view matrix itself ever moves on this engine. everMoved
    // compares against the session's first sample, so a move and return is still caught, and the
    // first frame is skipped so the default start state never counts as movement or rotation.
    if (!m_cloudAnchorHasFirstSample) {
      m_cloudAnchorFirstRawWorldUnits = rawWorldUnits;
      m_cloudAnchorHasFirstSample = true;
    } else {
      if (rawWorldUnits != m_cloudAnchorFirstRawWorldUnits) {
        m_cloudAnchor.everMoved = true;
      }
      const float cosAngle = std::min(std::max(
        dot(forwardYUpForAnchor, m_cloudAnchorPrevDirectionYUp), -1.0f), 1.0f);
      m_cloudAnchor.cumulativeRotationRadians += std::acos(cosAngle);
    }

    // A host cut flag cannot catch a teleport on an engine with rotation-only view matrices, so a
    // jump far above the recent speed counts as a cut. Testing against the speed average keeps
    // sustained fast flight from forcing a full dome bake every frame.
    const float deltaLenKm = length(deltaKm);
    m_cloudAnchorSpeedEmaKm = m_cloudAnchorSpeedEmaKm <= 0.0f
      ? deltaLenKm
      : (0.9f * m_cloudAnchorSpeedEmaKm + 0.1f * deltaLenKm);
    constexpr float kAnchorCutOutlierFactor = 8.0f;
    m_cloudAnchorCutThisFrame =
      deltaLenKm > std::max(m_settings.cloudAnchorCutKm, 0.0f)
      && deltaLenKm > kAnchorCutOutlierFactor * m_cloudAnchorSpeedEmaKm;

    m_cloudAnchor.rawWorldUnits         = rawWorldUnits;
    m_cloudAnchor.rawWorldUnitsFreecam  = rawWorldUnitsFreecam;
    m_cloudAnchor.resolvedRawWorldUnits = resolvedRawWorldUnits;
    m_cloudAnchor.posYUpKm              = posYUpKm;
    m_cloudAnchor.prevPosYUpKm          = prevPosYUpKm;
    m_cloudAnchor.deltaKm               = deltaKm;
    m_cloudAnchor.source                = resolvedSource;
    m_cloudAnchorPrevDirectionYUp       = forwardYUpForAnchor;

    const float resolvedScale = worldUnitsPerKm();
    NUMOS_ONCE(logInfo(format(
      "[RTX Atmosphere] Cloud anchor calibration (one-shot): source=",
      (useOverride ? "CameraWorldOverride" : "CameraViewMatrix"),
      " rawWorldUnits=(", rawWorldUnits.x, ", ", rawWorldUnits.y, ", ", rawWorldUnits.z,
      ") rawWorldUnitsFreecam=(", rawWorldUnitsFreecam.x, ", ", rawWorldUnitsFreecam.y, ", ", rawWorldUnitsFreecam.z,
      ") resolvedRawWorldUnits=(", resolvedRawWorldUnits.x, ", ", resolvedRawWorldUnits.y, ", ", resolvedRawWorldUnits.z,
      ") posYUpKm=(", posYUpKm.x, ", ", posYUpKm.y, ", ", posYUpKm.z, ") worldUnitsPerKm=", resolvedScale,
      " unitsPerMeter=", resolveUnitsPerMeter(), " worldScale=", m_settings.worldScale,
      " zUp=", (isZUp ? "true" : "false"), " flipUpAxis=", (flipUpAxisForYUp ? "true" : "false"))));

    // Gamebryo-family engines (Fallout: New Vegas) put the camera translation in the world matrices
    // and hand D3D a rotation-only view matrix, so the camera position never moves. The signal is
    // not "static right now" (a player standing still gives that too) but "never moved" across four
    // full turns of view rotation, by which point a real session would almost certainly have moved.
    // Raise kWarnRotationRadians if this fires on an engine that is fine. With the override on the
    // problem already has its fix, so the warning is skipped.
    constexpr float kWarnRotationRadians = 4.0f * 2.0f * kPi;
    if (!useOverride && !m_cloudAnchor.everMoved && m_cloudAnchor.cumulativeRotationRadians > kWarnRotationRadians) {
      NUMOS_ONCE(logWarn(format(
        "[RTX Atmosphere] Cloud anchor position has not changed even once across ",
        m_cloudAnchor.cumulativeRotationRadians, " radians (~",
        m_cloudAnchor.cumulativeRotationRadians / (2.0f * kPi), " full turns) of accumulated "
        "view rotation this session. A real play session ordinarily moves the tracked position at "
        "least once well before that much looking-around accumulates; never seeing that suggests "
        "this engine keeps camera translation out of the D3D view matrix (RtCamera::getPosition() "
        "may be reading a rotation-only matrix — see rtx_camera.cpp:57-59). If so, enable "
        "rtx.atmosphere.useCameraWorldOverride and push the game's real camera position through "
        "rtx.atmosphere.cameraWorldOverride instead of relying on this path.")));
    }
  }

  // The ground level under the resolved anchor (manual, or measured: updateGroundLevel). After the
  // anchor, which it is evaluated at; before anything reads the cloud frame.
  updateGroundLevel(rec, m_cloudAnchor.resolvedRawWorldUnits - m_inputs.cameraPosition);

  m_cloudRenderFrameIdx = m_inputs.frameIndex;

  // The density frame uses the resolved anchor, so the override reaches the shaders
  // (args.cameraWorldPosYUpKm) the same way it reaches everything else.
  setCloudShadowCameraPosition(m_cloudAnchor.posYUpKm);

  // Aerial perspective is fitted to this frame's frustum; set it before any getAtmosphereArgs read.
  // The Camera constants are m_inputs.camera, bound per dispatch.
  setAerialPerspectiveCamera();

  // Placement uses this frame's camera position.
  placeLightning();

  // Before anything reads the march rate (cloudMarchStride).
  updateCloudInsideMoving();
  // Before getCloudArgs sets the screen pass's soft-reset bit.
  updateCloudWeatherJump();

  ensureCloudRenderRT(rec, m_inputs.renderWidth, m_inputs.renderHeight);

  computeLuts(rec);
  syncDistantLights(getAtmosphereArgs());
}

// Publishes everything the host binds for its own shaders.
void Renderer::Impl::publishOutputs() {
  FrameOutputs& o = m_outputs;
  o.args = getAtmosphereArgs();
  o.transmittanceLut = m_transmittanceLut.handle;
  o.multiscatteringLut = m_multiscatteringLut.handle;
  o.skyViewLut = m_skyViewLut.handle;
  o.cloudSkyTransmittanceLut = m_cloudSkyTransmittanceLut.handle;
  o.cloudShadowMap = m_cloudShadowMap.handle;
  o.cloudSecondaryLut = m_cloudSecondaryLut.handle;
  o.cloudRender = m_cloudCirrusThisFrame ? m_cloudCirrusRT.handle
                : m_cloudDenoisedThisFrame ? m_cloudDenoisedRT.handle : m_cloudRenderRT.handle;
  o.cloudDepth = m_cloudDepthRT.handle;
  const bool hazeV3 = o.args.apHazeMode != 0u && m_hazeIntegrated.isValid();
  o.apNearScatter = hazeV3 ? m_hazeIntegrated.handle : m_apNearScatter.handle;
  o.hazeReference = o.args.apHazeMode == 2u && m_hazeRefAccumulation.isValid() ? m_hazeRefAccumulation.handle : 0;
  const bool farSun = hazeV3 && m_hazeFarSunValid && m_hazeFarSun.isValid();
  o.hazeFarSun = farSun ? m_hazeFarSun.handle : 0;
  o.args.hazeFarSunShadow = farSun ? 1u : 0u;
  o.args.hazeLocalShadow = hazeV3 && m_hazeLocalShadowValid ? 1u : 0u;
  o.args.hazeSkyShadow = hazeV3 && m_hazeSkyShadowValid ? 1u : 0u;
  o.hazeShapingAtlas = hazeShapingAtlas();
  o.hazeVolumes = hazeV3 && m_hazeVolumeBuffer.isValid() ? m_hazeVolumeBuffer.handle : 0;
  o.hazeVolumeMask = hazeV3 && m_hazeVolumeMask.isValid() ? m_hazeVolumeMask.handle : 0;
  // The fog light table where this frame wrote one; the args say so (hazeFogLightTable is its layer count, 0 without).
  const bool fogLightTable = hazeV3 && m_hazeFogLightTableValid && m_hazeFogLightTable.isValid();
  o.hazeFogLightTable = fogLightTable ? m_hazeFogLightTable.handle : 0;
  o.args.hazeFogLightTable = fogLightTable ? m_apNearArgs.hazeFogLightTable : 0.0f;
  // The rolling fog's noise volume where this frame's lit medium read it; the args say so (hazeRollNoise 1, 0 without).
  const bool rollNoise = hazeV3 && m_hazeRollNoiseUsed && m_hazeRollNoiseFrame == m_inputs.frameIndex
                         && m_hazeRollNoise.isValid();
  o.hazeRollNoise = rollNoise ? m_hazeRollNoise.handle : 0;
  o.args.hazeRollNoise = rollNoise ? 1.0f : 0.0f;
  // The cloud fog shortcut: the host runs its cloud composite in the version that takes the sky's fog over high clouds.
  o.hazeCloudFogShortcut = hazeV3 && m_settings.hazeCloudFogShortcut && o.args.hazeTestMedium == 0u;
  // The sky fog LUT where this frame wrote one, with the args the host reads it with (a frame whose args changed after
  // the LUT pass falls back to the full far fog).
  bool skyFogLut = hazeV3 && m_hazeSkyFogLutValid && m_hazeSkyFogLut.isValid();
  if (skyFogLut) {
    // cloudScreenInterleave settles after the first frame's cloud history and never feeds the far fog, so it is left
    // out of the comparison (it would drop the LUT on every first frame otherwise).
    AtmosphereArgs now = getAtmosphereArgs();
    now.cloudScreenInterleave = m_hazeSkyFogLutArgs.cloudScreenInterleave;
    if (!sameAtmosphereKey(now, m_hazeSkyFogLutArgs)) {
      skyFogLut = false;
      if (!m_hazeSkyFogLutMismatchLogged) {
        m_hazeSkyFogLutMismatchLogged = true;
        logWarn("[Haze sky fog] the frame's args changed after the LUT pass; not published this frame");
      }
    }
  }
  o.hazeSkyFogLut = skyFogLut ? m_hazeSkyFogLut.handle : 0;
  o.apFarScatter = m_apFarScatter.handle;
  o.apFarTransmittance = m_apFarTransmittance.handle;
  // 0 under haze v3's packed layout, which has no lighting volume and takes no host injection (the sun's
  // visibility is aux A, as it always was).
  o.apFroxelLighting = m_apFroxelLighting[m_apHistoryIndex].handle;
  o.apFroxelAux = m_apFroxelAux[m_apAuxOutputIndex].handle;
  o.apLightInjection = m_apLightInjection.handle;
  o.apTileDepth = m_apTileDepth[m_apHistoryIndex].handle;
  o.groundLevelWorldUnits = m_groundLevelWorldUnits;
  o.luxPerUnit = luxPerUnit(m_settings);
  o.nightGain = m_nightGains.night;
  o.starGain = m_nightGains.stars;
  o.moonlightGain = m_nightGains.moonlight;
  o.moonDiscGain = m_nightGains.moonDisc;
  o.groundLevelMeasured = m_groundLevelMeasured;
  o.cloudMarchStride = cloudMarchStride();
  o.fogVolumesOffered = m_hazeVolumeSelection.offered;
  o.fogVolumesInView = m_hazeVolumeSelection.inView;
  o.fogVolumesUsed = m_hazeVolumeCount;
  o.fogVolumeBlocksOverCap = m_hazeVolumeBlocksOverCap;
  o.cloudMarchHalf = cloudHalfMarchActive();
  o.apLights = m_apLightBuffer.handle;
  o.apLightClusters = m_apLightClusterBuffer.handle;
  o.cloudNvdfSdf = m_cloudNvdfSdf[m_cloudNvdfSdfFront].handle;
  o.cloudDetailNoise3D = cloudDensityNoise3D().handle;
  o.cloudCompositeActive = m_cloudCompositeActive;
  o.radianceScale = m_radianceScale;
  const bool nightSky = m_nightSky.uploadedGeneration != 0;
  o.nightSkyStarCells = nightSky ? m_nightSkyStarCells.handle : 0;
  o.nightSkyStars = nightSky ? m_nightSkyStarRecords.handle : 0;
  o.nightSkyMilkyWay = nightSky ? m_nightSkyMilkyWay.handle : 0;
  o.nightSkyStarlightLow = nightSky ? m_nightSkyStarlightLow.handle : 0;
  o.nightSkyMoon = nightSky ? m_nightSkyMoon.handle : 0;
}

namespace {
  constexpr float kFhPi = 3.14159265358979323846f;

  inline float fhSmoothstep(float e0, float e1, float x) {
    const float denom = e1 - e0;
    float t = (denom != 0.0f) ? (x - e0) / denom : 0.0f;
    t = std::min(std::max(t, 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
  }

  inline Vector3 fhMul(const Vector3& a, const Vector3& b) {
    return Vector3(a.x * b.x, a.y * b.y, a.z * b.z);
  }

  inline float fhOzoneDensity(const AtmosphereArgs& a, float altitudeKm) {
    const float halfWidth = std::max(a.ozoneLayerWidth, 1e-3f);
    return std::max(0.0f, 1.0f - std::abs(altitudeKm - a.ozoneLayerAltitude) / halfWidth);
  }

  // Ray-sphere roots for a unit-length direction, sorted. Returns false when the ray misses.
  bool fhIntersectSphere(const Vector3& origin, const Vector3& direction, const Vector3& center,
                         float radius, float& outNear, float& outFar) {
    const Vector3 oc = origin - center;
    const float b = 2.0f * dot(oc, direction);
    const float c = dot(oc, oc) - radius * radius;
    const float discriminant = b * b - 4.0f * c;

    if (discriminant < 0.0f) {
      return false;
    }

    const float sqrtDiscriminant = std::sqrt(discriminant);
    outNear = (-b - sqrtDiscriminant) * 0.5f;
    outFar = (-b + sqrtDiscriminant) * 0.5f;

    return true;
  }

  // CPU counterpart of the GPU transmittance bake. It marches the optical depth from ground level
  // toward dirYUp through the spherical atmosphere: the same integral transmittance_lut.comp.slang
  // bakes, with the same tent ozone profile and Mie scattering + absorption extinction, so the
  // distant sun and moon lights agree with the LUT-lit sky.
  //
  // A plane-parallel Kasten-Young air mass would be cheaper but drops nearly all the ozone (its
  // usual `airMass * 0.15` term gives ~7.5e-4 optical depth at zenith against a physical ~0.028)
  // and needs an ad-hoc twilight fade. The spherical march returns zero once the planet occludes
  // the body.
  //
  // dirYUp must be normalized and in Y-up space. Cost is 40 steps once per body per frame.
  Vector3 fhAtmTransmittanceYUp(const AtmosphereArgs& a, const Vector3& dirYUp) {
    const Vector3 planetCenter(0.0f, -a.planetRadius, 0.0f);
    const Vector3 origin(0.0f, 0.0f, 0.0f);

    float tNear = 0.0f;
    float tFar = 0.0f;

    // Any intersection ahead of the origin means the body is below the local horizon. The radius is
    // nudged inward so a sample sitting exactly on the ground is not self shadowed.
    if (fhIntersectSphere(origin, dirYUp, planetCenter, a.planetRadius * (1.0f - 1e-5f), tNear, tFar)
        && tFar >= 0.0f) {
      return Vector3(0.0f, 0.0f, 0.0f);
    }

    // March to the top of the atmosphere.
    if (!fhIntersectSphere(origin, dirYUp, planetCenter, a.atmosphereRadius, tNear, tFar) || tFar <= 0.0f) {
      return Vector3(1.0f, 1.0f, 1.0f);
    }

    const float tEnd = tFar;

    // Matches the shader's power-distributed steps: short near the origin where the air is densest.
    constexpr int kSteps = 40;
    constexpr float kStepExponent = 2.0f;
    Vector3 opticalDepth(0.0f, 0.0f, 0.0f);
    float segmentStart = 0.0f;

    for (int i = 0; i < kSteps; ++i) {
      const float segmentEnd = std::pow(float(i + 1) / float(kSteps), kStepExponent);
      const float dt = (segmentEnd - segmentStart) * tEnd;
      const float t = (segmentStart + (segmentEnd - segmentStart) * 0.5f) * tEnd;
      segmentStart = segmentEnd;

      if (dt <= 0.0f) {
        continue;
      }

      const Vector3 samplePos = origin + dirYUp * t;
      const float h = std::min(
        std::max(length(samplePos - planetCenter) - a.planetRadius, 0.0f), a.atmosphereThickness);

      const float densityR = std::exp(-h / std::max(a.rayleighScaleHeight, 1e-3f));
      const float densityM = std::exp(-h / std::max(a.mieScaleHeight, 1e-3f));
      const float densityO3 = fhOzoneDensity(a, h);

      opticalDepth.x += (a.rayleighScattering.x * densityR
                       + (a.mieScattering.x + a.mieAbsorption.x) * densityM
                       + a.ozoneAbsorption.x * densityO3) * dt;
      opticalDepth.y += (a.rayleighScattering.y * densityR
                       + (a.mieScattering.y + a.mieAbsorption.y) * densityM
                       + a.ozoneAbsorption.y * densityO3) * dt;
      opticalDepth.z += (a.rayleighScattering.z * densityR
                       + (a.mieScattering.z + a.mieAbsorption.z) * densityM
                       + a.ozoneAbsorption.z * densityO3) * dt;
    }

    return Vector3(
      std::exp(-std::min(opticalDepth.x, 1e3f)),
      std::exp(-std::min(opticalDepth.y, 1e3f)),
      std::exp(-std::min(opticalDepth.z, 1e3f)));
  }

  // Transmittance of a ray grazing the planet at tangentHeightKm, through the whole atmosphere and out
  // the other side: twice the optical depth from the tangent point outward.
  Vector3 fhGrazingTransmittance(const AtmosphereArgs& a, float tangentHeightKm) {
    const float r0 = a.planetRadius + tangentHeightKm;
    const float tEnd = std::sqrt(std::max(a.atmosphereRadius * a.atmosphereRadius - r0 * r0, 0.0f));
    constexpr int kSteps = 64;
    Vector3 opticalDepth(0.0f, 0.0f, 0.0f);
    float segmentStart = 0.0f;
    for (int i = 0; i < kSteps; ++i) {
      const float segmentEnd = std::pow(float(i + 1) / float(kSteps), 2.0f);
      const float dt = (segmentEnd - segmentStart) * tEnd;
      const float t = (segmentStart + (segmentEnd - segmentStart) * 0.5f) * tEnd;
      segmentStart = segmentEnd;
      const float h = std::min(std::sqrt(r0 * r0 + t * t) - a.planetRadius, a.atmosphereThickness);
      const float densityR = std::exp(-h / std::max(a.rayleighScaleHeight, 1e-3f));
      const float densityM = std::exp(-h / std::max(a.mieScaleHeight, 1e-3f));
      const float densityO3 = fhOzoneDensity(a, h);
      opticalDepth += (a.rayleighScattering * densityR + (a.mieScattering + a.mieAbsorption) * densityM
                       + a.ozoneAbsorption * densityO3) * (2.0f * dt);
    }
    return Vector3(std::exp(-std::min(opticalDepth.x, 80.0f)), std::exp(-std::min(opticalDepth.y, 80.0f)),
                   std::exp(-std::min(opticalDepth.z, 80.0f)));
  }
}  // anonymous namespace

void Renderer::Impl::syncDistantLights(const AtmosphereArgs& args) {
  const bool isZUp = m_inputs.zUp;
  const float radScale = m_settings.directionalLightRadianceScale;
  constexpr float kMinHalfAngle = 0.0005f;

  // Inverse of worldToAtmosphereYUp(). Both the axis swap and the up flip are their own inverses,
  // so the same operations in the opposite order take a Y-up direction back to world space.
  const bool flipUpAxis = m_settings.flipUpAxis;
  auto toWorld = [isZUp, flipUpAxis](const Vector3& yup) -> Vector3 {
    const Vector3 flipped = flipUpAxis ? Vector3(yup.x, -yup.y, yup.z) : yup;
    return isZUp ? Vector3(flipped.x, flipped.z, flipped.y) : flipped;
  };

  // Fills a distant light slot; the host turns each slot into its own light.
  auto ensureLight = [&](EmittedLight& slot, const Vector3& propDir, float halfAngle, const Vector3& radiance, bool cloudShadowed) {
    const Vector3 clamped(std::max(radiance.x, 0.0f), std::max(radiance.y, 0.0f), std::max(radiance.z, 0.0f));
    slot.type = EmittedLight::Type::Distant;
    slot.active = true;
    slot.direction = propDir;
    slot.halfAngle = std::max(halfAngle, kMinHalfAngle);
    slot.radiance = clamped;
    slot.cloudShadowed = cloudShadowed;
  };
  EmittedLight* lights = m_outputs.lights;

  // ---- Sun (always present in Numos; radiance 0 below horizon) ----
  {
    const Vector3 sunDirYUp(args.sunDirection.x, args.sunDirection.y, args.sunDirection.z);
    Vector3 radiance(0.0f, 0.0f, 0.0f);
    if (sunDirYUp.y > 0.0f) {
      // Direct beam: the illuminance at the top of the atmosphere times the air's transmittance. With
      // sunGroundColor set, the game's own ground sunlight relative to a clear sun 60 degrees up replaces
      // the transmittance at the sun's elevation (the sky keeps the physical one).
      const Vector3 groundColor = m_settings.sunGroundColor;
      const bool gameSunlight = groundColor.x > 0.0f || groundColor.y > 0.0f || groundColor.z > 0.0f;
      const Vector3 T = gameSunlight
        ? fhMul(fhAtmTransmittanceYUp(args, Vector3(0.0f, 0.8660254f, 0.5f)), groundColor)
        : fhAtmTransmittanceYUp(args, sunDirYUp);
      const Vector3 sunIll(args.sunIlluminance.x, args.sunIlluminance.y, args.sunIlluminance.z);
      const Vector3 sample = fhMul(sunIll, T);
      radiance = sample * (radScale / kFhPi);
    }
    const float softnessDeg = m_settings.sunShadowSoftnessDeg;
    const float sunHalfAngle = (softnessDeg > 0.0f) ? (softnessDeg * (kFhPi / 180.0f))
                                                     : args.sunAngularRadius;
    const Vector3 toSun = toWorld(sunDirYUp);
    const Vector3 propDir = (sunDirYUp.y > 0.0f) ? Vector3(-toSun.x, -toSun.y, -toSun.z)
                                                  : Vector3(0.0f, -1.0f, 0.0f);
    // The cloud shadow map is baked along the clouds' key light (cloudKeyLight), so it shades the
    // sun only while the sun is that light.
    ensureLight(lights[FrameOutputs::kSunLight], propDir, sunHalfAngle, radiance,
                /*cloudShadowed=*/args.cloudKeyLight == 0u);
  }

  // ---- Moons: the same distant light as the sun, carrying each moon's physical illuminance (its
  // phase law and colour; see updateCelestial), so the moon/sun ratio on surfaces is the real one.
  // Emitted while the moon lights the sky (moonSkyLightMask), that is, not lost under the sun. ----
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    const MoonParams& m = args.moons[i];
    const Vector3 dirRaw(m.direction.x, m.direction.y, m.direction.z);
    const float len = std::sqrt(dirRaw.x * dirRaw.x + dirRaw.y * dirRaw.y + dirRaw.z * dirRaw.z);
    const bool lit = (m.enabled >= 0.5f) && ((args.moonSkyLightMask >> i) & 1u) != 0u && (len > 1e-4f)
                  && dirRaw.y > 0.0f;

    if (!lit && !lights[FrameOutputs::kFirstMoonLight + i].active) {
      continue;
    }

    const Vector3 dirN = (len > 1e-4f) ? Vector3(dirRaw.x / len, dirRaw.y / len, dirRaw.z / len)
                                       : Vector3(0.0f, 1.0f, 0.0f);
    Vector3 radiance(0.0f, 0.0f, 0.0f);
    if (lit) {
      const Vector3 T = fhAtmTransmittanceYUp(args, dirN);
      const Vector3 moonIll(m.illuminance.x, m.illuminance.y, m.illuminance.z);
      const Vector3 sample = fhMul(moonIll, T);
      radiance = sample * (radScale / kFhPi);
    }
    const Vector3 toMoon = toWorld(dirN);
    const Vector3 propDir = lit ? Vector3(-toMoon.x, -toMoon.y, -toMoon.z) : Vector3(0.0f, -1.0f, 0.0f);
    // The real moon's half-angle (0.26 deg) whatever its drawn size: that is what softens its shadows.
    ensureLight(lights[FrameOutputs::kFirstMoonLight + i], propDir, 0.2605f * (kFhPi / 180.0f), radiance,
                /*cloudShadowed=*/args.cloudKeyLight == i + 1u);
  }

  // ---- Lightning: the flash as a scene light, a sphere at the strike ----
  // The same source as the cloud glow: args.lightningFlashIntensity is the flash's luminous intensity
  // (illuminance x km^2, pre-exposed once in getAtmosphereArgs), so a sphere of radius r carries
  // radiance I / (pi r^2). Not cloudShadowed: the host's cloud shadow is the key light's directional
  // map and says nothing about a source inside the deck, and the cloud below the strike diffuses the
  // flash rather than absorbing it, so about the half an isotropic source sends downward still leaves
  // through the base.
  {
    constexpr float kRadiusKm = kLightningRadiusKm;
    const bool lit = m_settings.lightningEnable && m_settings.lightningSceneLight
                  && args.lightningFlashIntensity > 0.0f;
    if (lit || lights[FrameOutputs::kLightningLight].active) {
      Vector3 radiance(0.0f, 0.0f, 0.0f);
      Vector3 posWorld(0.0f, 0.0f, 0.0f);
      if (lit) {
        const Vector3 c(args.lightningColor.x, args.lightningColor.y, args.lightningColor.z);
        radiance = c * (args.lightningFlashIntensity / (kFhPi * kRadiusKm * kRadiusKm));
        posWorld = lightningRenderPosition();
      }
      const float radiusWorld = kRadiusKm * args.worldUnitsPerKm;
      // An unshaped sphere light, inactive between flashes.
      EmittedLight& slot = lights[FrameOutputs::kLightningLight];
      slot.type = EmittedLight::Type::Sphere;
      slot.active = lit;
      slot.position = posWorld;
      slot.radius = radiusWorld;
      slot.radiance = radiance;
      slot.cloudShadowed = false;
    }
  }
}

} // namespace numos
