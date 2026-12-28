// Copyright 2026 Kim2091 (Sparkles)
// Portions Copyright (c) 2025 CattaRappa (sambow23)
// SPDX-License-Identifier: Apache-2.0 AND MIT
// The portions are under the MIT licence (licenses/LICENSE-MIT-contributors.txt);
// see THIRD_PARTY_NOTICES.md.

#pragma once

// Internal state of numos::Renderer (src/renderer.cpp).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <cstdint>
#include <sstream>
#include <vector>

#include "numos/log.h"
#include "numos/renderer.h"
#include "numos/weather.h"
#include "numos/lib/aerial_perspective_light.h"
#include "numos/lib/haze_v3_volume.h"
#include "numos/lib/haze_v3_sun_map.h"
#include "numos/lib/haze_v3_fog_light_table.h"
#include "numos/lib/haze_v3_sky_fog_lut.h"
#include "numos/lib/haze_v3_roll_noise.h"
#include "numos/lib/cloud_nvdf.h"
#include "numos/lib/aerial_perspective_binding_indices.h"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/lib/multiscattering_lut_binding_indices.h"
#include "numos/lib/sky_view_lut_binding_indices.h"
#include "numos/lib/transmittance_lut_binding_indices.h"
#include "numos/lib/ground_probe.h"
#include "celestial.h"
#include "ground_field.h"
#include "haze_roll.h"
#include "haze_volumes.h"
#include "night_gain.h"
#include "pass_recorder.h"

namespace numos {

// ---- formatting and logging helpers ----

namespace detail {
inline void formatInto(std::ostringstream&) {}
template<typename T, typename... Rest>
void formatInto(std::ostringstream& s, const T& v, const Rest&... rest) {
  s << v;
  formatInto(s, rest...);
}
} // namespace detail

template<typename... Args>
std::string format(const Args&... args) {
  std::ostringstream s;
  detail::formatInto(s, args...);
  return s.str();
}

inline void logInfo(const std::string& m) { log(LogLevel::Info, m.c_str()); }
inline void logWarn(const std::string& m) { log(LogLevel::Warn, m.c_str()); }
inline void logErr(const std::string& m) { log(LogLevel::Error, m.c_str()); }

// Once per process (shared by every Renderer); atomic, so Renderers on different threads do not race.
#define NUMOS_ONCE(x)                                     \
  do {                                                    \
    static std::atomic<bool> numosOnceFlag { false };     \
    if (!numosOnceFlag.exchange(true)) {                  \
      x;                                                  \
    }                                                     \
  } while (0)

// Column-major 4x4 multiply helpers for the aerial-perspective frustum fit.
inline Vector4 mulColumnMajor(const float m[16], const Vector4& v) {
  return Vector4(m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12] * v.w,
                 m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13] * v.w,
                 m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14] * v.w,
                 m[3] * v.x + m[7] * v.y + m[11] * v.z + m[15] * v.w);
}

struct Renderer::Impl {
  Impl();

  // ---- frame entry points (Renderer forwards here) ----
  void beginFrame(IGpu& gpu, const FrameInputs& inputs);
  void dispatchPostDepth(IGpu& gpu, GpuHandle linearViewZ, float missLinearViewZ);
  void releaseGpuResources(IGpu& gpu);

  // ---- per-frame work ----
  void initialize(PassRecorder& rec);
  void computeLuts(PassRecorder& rec);
  void updateFrame(PassRecorder& rec, float deltaTimeSeconds);
  void publishOutputs();

  bool needsLutRecompute() const;
  void setAerialPerspectiveCamera();

  struct CloudProfileState {
    uint32_t samples = 0u;
    uint32_t maxSamples = 0u;
    float sampleSpacingKm = 0.0f;
    uint32_t domePeriod    = 1u;
    uint32_t renderWidth   = 0u;
    uint32_t renderHeight  = 0u;
    uint32_t detailLod     = 0u;
    float    detailLodBias = 0.0f;
  };

  void ensureCloudRenderRT(PassRecorder& rec, uint32_t width, uint32_t height);
  void setCloudShadowCameraPosition(const Vector3& cameraWorldPosYUpKm);

  struct CloudAnchor {
    enum class Source : uint32_t {
      CameraViewMatrix = 0,
      CameraWorldOverride = 1,
    };
    Vector3 rawWorldUnits        { 0.0f, 0.0f, 0.0f };
    Vector3 rawWorldUnitsFreecam { 0.0f, 0.0f, 0.0f };
    Vector3 resolvedRawWorldUnits { 0.0f, 0.0f, 0.0f };
    Vector3 posYUpKm     { 0.0f, 0.0f, 0.0f };
    Vector3 prevPosYUpKm { 0.0f, 0.0f, 0.0f };
    Vector3 deltaKm      { 0.0f, 0.0f, 0.0f };
    Source source { Source::CameraViewMatrix };
    uint32_t staticFrameCount { 0u };
    bool everMoved { false };
    float cumulativeRotationRadians { 0.0f };
  };

  float worldUnitsPerKm() const;
  float hazeWorldUnitsPerKm() const;
  float resolveUnitsPerMeter() const;
  Vector3 cloudFrameCameraKm() const;
  void updateCloudInsideMoving();
  void updateCloudWeatherJump();
  // The cloud-shaping weather inputs of the last frame, and the frames left of the soft history reset
  // a jump in them set (updateCloudWeatherJump).
  static constexpr int kCloudWeatherKeySize = 16;
  float    m_cloudWeatherKey[kCloudWeatherKeySize] = {};
  bool     m_cloudWeatherKeyValid = false;
  uint32_t m_cloudWeatherJumpFrames = 0u;
  // Frames left in which the camera counts as inside a cloud layer and moving (cloudMarchStride).
  uint32_t m_cloudInsideMovingFrames = 0u;
  static constexpr uint32_t kCloudInsideMovingHoldFrames = 60u;
  Vector3 worldToCloudKm(const Vector3& renderPosition) const;
  Vector3 cloudKmToWorld(const Vector3& cloudKm) const;
  // Ground level (docs/DESIGN.md "Ground level"): manual, or measured into m_groundField.
  void updateGroundLevel(PassRecorder& rec, const Vector3& renderToWorld);
  void dispatchGroundProbes(PassRecorder& rec, const Vector3& renderToWorld, float sigmaWorld);

  AtmosphereArgs getAtmosphereArgs() const;
  void advanceCloudMotion(float dt);
  void settleCloudStart();
  void advanceTimeCycle(float dt);
  void computeTimeCycleSunAngles(float timeOfDayHours, float& outElevationDeg, float& outAzimuthDeg) const;
  void resolveSunAngles(float& outElevationDeg, float& outAzimuthDeg) const;
  void updateRadianceScale();
  void updateCelestial();
  float nightSunRatio() const;
  AtmosphereArgs getCloudArgs() const;
  bool setNightSkyAssets(const NightSkyAssets& assets);
  void uploadNightSky(PassRecorder& rec);
  void advanceLightning(float dt);
  void placeLightning();
  float lightningIntensityKm2() const;
  Vector3 lightningHue() const;
  Vector3 lightningRenderPosition() const;
  void syncDistantLights(const AtmosphereArgs& args);

  // ---- passes and bakes ----
  bool getCloudOffsetAtPlayer(float& offsetWorldUnits) const;
  void traceCloudPlacement(const AtmosphereArgs& args);
  bool m_traceCloudPlacement = false;
  uint32_t m_cloudPlacementTraceFrame = 0;

  void createLutResources(PassRecorder& rec);
  void dispatchTransmittanceLut(PassRecorder& rec);
  // `rows` rows of the table from `row0` on, with the air of `args`.
  void dispatchMultiscatteringLut(PassRecorder& rec, AtmosphereArgs args, uint32_t row0, uint32_t rows);
  void dispatchSkyViewLut(PassRecorder& rec);
  // Aerial perspective (docs/aerial-perspective-v2.md).
  struct ApGrid {
    uint32_t x = 0, y = 0, z = 0;
    float range = 0.0f;  // world units, forward distance
    // The froxel's screen size in render pixels: aerialPerspectiveFroxelSizePixels, or larger where
    // aerialPerspectiveFroxelMaxColumns caps the columns.
    uint32_t sizePixels = 0;
    // The slice mapping's linear depth d0 (world units) and ln(1 + range / d0) (AtmosphereArgs::apFroxelLinearDepth,
    // apFroxelLogScale): range / kApFroxelLinearDepthFraction unless aerialPerspectiveFroxelLinearDepthMeters sets d0.
    float linearDepth = 0.0f;
    float logScale = 0.0f;
  };
  // Everything the froxel history depends on besides the camera. The history holds lighting only
  // (visibilities and local light per unit scattering coefficient), so the medium is not part of it.
  struct ApHistoryKey {
    uint32_t x, y, z;
    float range, unitsPerKm;
    // Traced and untraced visibility mean different things; neither may inherit the other's.
    uint32_t sceneShadow;
    // Haze v3 traces the sun alone and leaves the sky visibility and local light stale; legacy may not
    // inherit that history, nor v3 legacy's.
    uint32_t hazeV3;
    // Haze v3 traces the sky too, or leaves it stale (a sealed interior): one may not inherit the other's.
    uint32_t hazeV3Sky;
    // The packed layout (apPackedVisibility) keeps the sun's history in aux A, the other in the lighting volume's A.
    uint32_t packed;
  };
  // Haze v3 outside debug views 9 and 10: the froxel lighting pass keeps every visibility in the aux pair (sun in A)
  // and writes no lighting volume. Nothing reads the lighting volume's RGB under v3 (localVisibilityOnly), and its A
  // was the same value as aux A, so v3 allocates neither the lighting pair nor legacy's near scatter and host light
  // injection (ensureAerialPerspectiveResources). Debug views 9 and 10 put the surface clamp's share in aux A, so they
  // keep the lighting pair for the sun.
  static bool apPackedVisibility(const AtmosphereArgs& args);
  ApGrid apGrid() const;
  void applyHostFog(AtmosphereArgs& args) const;
  // What buildAerialPerspectiveLights did with the host's lights this frame, for the [Haze] log line.
  struct ApLightStats {
    uint32_t host = 0;       // lights the host passed
    uint32_t dark = 0;       // no radiance or no size
    uint32_t outOfView = 0;  // reach (the cutoff's distance) touches no froxel in view
    float reachMin = 1e30f;  // world units, over the lights with radiance
    float reachMax = 0.0f;
  };
  ApLightStats m_apLightStats;
  // The last [Haze] line's state and frame (logHazeState).
  uint64_t m_hazeLogKey = ~0ull;
  uint32_t m_hazeLogFrame = 0u;
  void logHazeState(const AtmosphereArgs& args);
  void dispatchApFroxelFilter(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid, uint32_t current,
                              uint32_t localRadius, uint32_t skyRadius, uint32_t sunRadius = 0u, float pinholes = 0.0f);
  void ensureAerialPerspectiveResources(PassRecorder& rec, const ApGrid& grid, bool legacyVolumes);
  void resizeShared(PassRecorder& rec, const ApGrid& grid);
  void buildAerialPerspectiveLights(PassRecorder& rec);
  void buildHazeVolumes(PassRecorder& rec);
  void dispatchHazeVolumeMask(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid);
  void advanceHazeRolling(float dt);
  void holdHazeRolling();
  float hazeRollFeatureKm() const;
  void dispatchAerialPerspective(PassRecorder& rec);
  void dispatchAerialPerspectiveNear(PassRecorder& rec, GpuHandle linearViewZ, float missLinearViewZ);
  // Haze v3 (rtx.atmosphere.hazeMode, lib/haze_v3.slangh).
  void ensureHazeV3Resources(PassRecorder& rec, const ApGrid& grid, uint32_t width, uint32_t height, bool reference,
                             bool sunLobe);
  bool hazeInteriorEmpty(const AtmosphereArgs& args) const;
  void dispatchHazeV3(PassRecorder& rec, GpuHandle depth, uint32_t width, uint32_t height, const float surfaceArgs[4],
                      bool sunShadow, bool localShadow, bool skyShadow);
  void dispatchHazeFarSun(PassRecorder& rec, GpuHandle depth, const float surfaceArgs[4]);
  // Haze v3 sky visibility on its own cell grid: the grid (false when hazeSkyVisibilityCellPixels and
  // hazeSkyVisibilitySlices are both 0), and its tile depth + sky pass.
  bool hazeSkyGrid(const ApGrid& grid, ApGrid& cells) const;
  void dispatchHazeSkyCellFilter(PassRecorder& rec, const AtmosphereArgs& cellArgs, const ApGrid& cells);
  void dispatchHazeSkyVisibility(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& cells, GpuHandle depth,
                                 const float surfaceArgs[4]);
  // Haze v3 sun shadow map (hazeSunShadowMap): whether this frame uses it (mode, grid size, sun above the
  // horizon), and the map pass (one interleave phase of the map being built; swaps it in when complete). Returns
  // true when the front map is valid for this frame's lighting pass (m_hazeSunMapArgs[m_hazeSunMapFront]).
  bool hazeSunMapWanted(const AtmosphereArgs& args, const ApGrid& grid, bool sunShadow) const;
  bool dispatchHazeSunMap(PassRecorder& rec, const AtmosphereArgs& args, const ApGrid& grid);
  void releaseHazeSunMap(PassRecorder& rec);
  void readHazeSunMapStats(PassRecorder& rec);
  // Haze v3 fog light table (hazeFogLightTable): its layer count for these args (0: none), the table pass (after
  // the sky-view and cloud sky-light LUTs) and the check pass with its counters (hazeFogLightTableCheck).
  uint32_t hazeFogLightTableLayers(const AtmosphereArgs& args) const;
  void dispatchHazeFogLightTable(PassRecorder& rec);
  void releaseHazeFogLightTable(PassRecorder& rec);
  void dispatchHazeFogLightTableCheck(PassRecorder& rec, const AtmosphereArgs& args);
  bool hazeSkyFogLutWanted(const AtmosphereArgs& args) const;
  void dispatchHazeSkyFogLut(PassRecorder& rec);
  void releaseHazeSkyFogLut(PassRecorder& rec);
  void dispatchHazeSkyFogCheck(PassRecorder& rec, const AtmosphereArgs& args);
  // Haze v3 rolling fog noise volume (hazeRollNoiseTexture): created and baked once while wanted, released otherwise;
  // true when the lit medium reads it this frame.
  bool ensureHazeRollNoise(PassRecorder& rec, bool wanted);
  void releaseHazeRollNoise(PassRecorder& rec);
  void readHazeReferenceProbes(PassRecorder& rec);
  void dispatchCloudPlacementMapBake(PassRecorder& rec);
  bool needsCloudPlacementRebake() const;
  void cacheCloudPlacementBakeInputs();
  void dispatchCloudSkyTransmittanceLut(PassRecorder& rec);
  void dispatchCloudNvdfOccupancy(PassRecorder& rec);
  void dispatchCloudNvdfJfaPass(PassRecorder& rec, uint32_t mode, uint32_t jumpSizeVoxels,
                                uint32_t srcIdx, uint32_t dstIdx);
  void dispatchCloudNvdfResolve(PassRecorder& rec, uint32_t seedsIdx);
  void runCloudNvdfBakeFull(PassRecorder& rec);
  void stepCloudNvdfBake(PassRecorder& rec);
  bool needsCloudNvdfRebake() const;
  bool nvdfCoverageStale(float gap) const;
  void cacheCloudNvdfBakeInputs();
  void dispatchCloudDetailNoiseBake(PassRecorder& rec);
  void dispatchCloudDetailNoiseMips(PassRecorder& rec, const Texture& volume);
  void updateCloudShadowMap(PassRecorder& rec);
  void updateCloudLayer2Map(PassRecorder& rec);
  void updateCloudCirrusMap(PassRecorder& rec);
  void updateCloudAltocumulusMap(PassRecorder& rec);
  void bakeCloudSheetMips(PassRecorder& rec, const Texture& map, PassId pass);
  void updateCloudSheetShadows(PassRecorder& rec);
  void dispatchCloudCirrusComposite(PassRecorder& rec, GpuHandle linearViewZ);
  // The altocumulus map, or the cirrus map in its binding while the sheet was never on (nothing reads it then).
  const Texture& cloudAltocumulusMapOrStandIn() const {
    return m_cloudAltocumulusMap.isValid() ? m_cloudAltocumulusMap : m_cloudCirrusMap;
  }
  void dispatchCloudRender(PassRecorder& rec, GpuHandle linearViewZ);
  void prepareCloudScreenTiles(PassRecorder& rec, bool cellSchedule, AtmosphereArgs& args);
  void dispatchCloudDenoise(PassRecorder& rec);
  // Scales this frame's effective settings by rtx.atmosphere.qualityLevel. High leaves them unchanged.
  void applyQualityLevel();
  // The screen march stride this frame (1, 2 or 4): cloudMarchRate, Auto resolved from the resolutions
  // and the quality level.
  uint32_t cloudMarchStride() const;
  bool cloudQuarterMarchActive() const { return cloudMarchStride() >= 2u; }
  bool cloudSixteenthMarchActive() const { return cloudMarchStride() >= 4u; }
  // The half march (cloudMarchRate 4, or Auto with cloudMarchHalfAuto): the cell schedule's three passes
  // with 2x1 cells marched in a checkerboard. cloudMarchStride() is 1 while it runs.
  bool cloudHalfMarchActive() const;
  // The quarter march in separate march, rebuild and fallback passes (cloudQuarterMarchSchedule 1 to
  // 3). The reference path tracer keeps the one-pass schedule.
  bool cloudQuarterSplitActive() const {
    return cloudMarchStride() == 2u && m_settings.cloudQuarterMarchSchedule != 0 && m_settings.cloudProfilingMode != 9;
  }
  // Schedule 2: the one-pass schedule's tiles and full-precision fresh samples (its exact image).
  bool cloudQuarterSplitValidation() const {
    return cloudQuarterSplitActive() && m_settings.cloudQuarterMarchSchedule == 2;
  }
  // Schedules 2 and 3 keep the fresh samples at full precision.
  bool cloudQuarterSplitFullPrecision() const {
    return cloudQuarterSplitActive() && m_settings.cloudQuarterMarchSchedule >= 2;
  }
  // The cell march's fresh-sample textures, one texel per cell.
  enum class CloudFreshLayout : uint8_t {
    Sixteenth,          // 4x4 cells, half-precision color and aux
    Quarter,            // 2x2 cells, half precision
    QuarterFull,        // 2x2 cells, full precision (the one-pass quarter march's groupshared values)
    Half,               // 2x1 cells, full precision (the half march)
  };
  void ensureCloudFreshTextures(PassRecorder& rec, CloudFreshLayout layout);
  void dispatchCloudSampleStatistics(PassRecorder& rec);
  void dispatchCloudSecondaryLut(PassRecorder& rec);
  void updateBakeDrift();
  void resolveCloudInterleave(bool cloudInputsChanged);

  // Resource helpers.
  Texture createTexture(PassRecorder& rec, const char* name, TextureType type, Format format,
                        uint32_t width, uint32_t height, uint32_t depth, uint32_t mipLevels);
  void replaceTexture(PassRecorder& rec, Texture& slot, Texture created);
  Buffer createBuffer(PassRecorder& rec, const char* name, BufferUsage usage, size_t size);
  void replaceBuffer(PassRecorder& rec, Buffer& slot, Buffer created);
  GpuHandle sampler(IGpu& gpu, Filter filter, Filter mipFilter, AddressMode address, float maxLod = 0.0f);

  static constexpr uint32_t kTransmittanceLutWidth = 512;
  static constexpr uint32_t kTransmittanceLutHeight = 128;
  static constexpr uint32_t kMultiscatteringLutSize = 32;
  // Frames one bake of the multiscattering table is spread over while the air only drifts.
  static constexpr uint32_t kMultiscatteringBakeFrames = 8;
  static constexpr uint32_t kSkyViewLutWidth = 512;
  static constexpr uint32_t kSkyViewLutHeight = 256;
  static constexpr uint32_t kCloudSkyTransmittanceLutWidth = 32;
  static constexpr uint32_t kCloudSkyTransmittanceLutHeight = 16;
  static constexpr uint32_t kCloudVoxelGridX = 256;
  static constexpr uint32_t kCloudVoxelGridY = 32;
  static constexpr uint32_t kCloudVoxelGridZ = 256;
  static constexpr uint32_t kCloudNvdfSizeXZ = 256;
  static constexpr uint32_t kCloudNvdfSizeY  = 64;
  static constexpr uint32_t kCloudNvdfJumpSchedule[] = { 128, 64, 32, 16, 8, 4, 2, 1, 1 };
  static constexpr uint32_t kCloudNvdfJumpPassCount =
      sizeof(kCloudNvdfJumpSchedule) / sizeof(kCloudNvdfJumpSchedule[0]);
  static constexpr uint32_t kCloudNvdfJumpPassesPerFrame = 2;
  static constexpr uint32_t kCloudDetailNoise3DSize = 128;
  static constexpr uint32_t kCloudDetailNoise3DMipLevels = 8;
  static constexpr uint32_t kCloudSecondaryLutWidth  = 256;
  static constexpr uint32_t kCloudSecondaryLutHeight = 256;
  static constexpr uint32_t kCloudPlacementMapSize = 512;
  // Must match lib/cloud_shadow_map.slangh.
  static constexpr uint32_t kCloudShadowMapSize = 256;
  static constexpr uint32_t kCloudShadowMapSlices = 32;
  static constexpr uint32_t kCloudShadowMapCascades = 4;
  static constexpr uint32_t kCloudShadowMapSlots = kCloudShadowMapCascades + 1;  // one spare
  // One more layer, for the cloud sheets' shadows.
  static constexpr uint32_t kCloudShadowMapLayers = kCloudShadowMapSlices * kCloudShadowMapSlots + 1;
  // Layer 2 patch-field map; must match kCloudLayer2Map* in lib/cloud_nubis3_common.slangh.
  static constexpr uint32_t kCloudLayer2MapSize = 1024;
  static constexpr float kCloudLayer2MapCoarseTexelKm = 0.2f;
  static constexpr float kCloudLayer2MapRecentreKm = 2.0f;
  // Far-field LUT: sky-view parameterization x distance, out to 400 km (see aerial_perspective_far).
  static constexpr uint32_t kApFarSizeX = 128;
  static constexpr uint32_t kApFarSizeY = 64;
  // aerialPerspectiveFarLutInterval: the row phase the far LUT rebuilt last (0 after a whole rebuild).
  uint32_t m_apFarIntervalPhase = 0u;
  float    m_apFarAltitudeKm = 0.0f;  // the camera's at the last rebuild
  static constexpr uint32_t kApFarSlices = 48;
  static constexpr float kApFarRangeKm = 400.0f;
  static constexpr float kApFarLinearDepthKm = 0.5f;
  // The near field's linear region is its range / this (2 m at the default 1 km).
  static constexpr float kApFroxelLinearDepthFraction = 500.0f;
  static constexpr float kRayleighScaleHeight = 8.0f;
  static constexpr float kMieScaleHeight = 1.2f;

  // ---- inputs and outputs ----
  Settings      m_baseSettings;  // as the host set them (Renderer::setSettings)
  Settings      m_settings;      // this frame's: m_baseSettings with FrameInputs::weather applied
  FrameInputs   m_inputs;
  FrameOutputs  m_outputs;
  std::vector<GpuHandle> m_ownedResources;  // everything created, for releaseGpuResources
  std::vector<std::pair<uint64_t, GpuHandle>> m_samplers;  // desc key -> sampler

  // ---- resources ----
  Texture m_transmittanceLut;
  Texture m_multiscatteringLut;
  Texture m_skyViewLut;
  Texture  m_apFarScatter;
  Texture  m_apFarTransmittance;
  // Legacy's near scatter, the lighting pair and the host light injection exist only while the lighting volume is
  // in use (not apPackedVisibility); the aux pair, tile depth and hidden depth always.
  Texture  m_apNearScatter;
  Texture  m_apFroxelLighting[2];  // history ping-pong: RGB local light, A sun visibility
  Texture  m_apFroxelAux[2];       // R sky visibility, G age, B local-light visibility, A sun visibility
  Texture  m_apLightInjection;     // host-written local light, same grid
  // 1x1x1 stand-ins the lighting pass binds for the lighting history, the host injection (sampled) and the lighting
  // output (storage) under the packed layout, which reads and writes none of them.
  Texture  m_apVolumeStandIn;
  Texture  m_apLightingOutputStandIn;
  Texture  m_apHiddenDepth;         // the tile depth's maximum over the columns a froxel's readers reach
  Texture  m_apTileDepth[2];       // per froxel column: the deepest (R) and nearest (G) surface of its screen tile (paired with the history)
  Texture  m_apNoDepth;            // 1x1 stand-in for linear view Z when the host passes none
  // Haze v3 volumes (the plan's section 2.3). Lit medium and integrated are live. The rest are
  // allocated with their final shapes and hold their "off" values until their phase writes them.
  Texture  m_hazeLitMedium;
  Texture  m_hazeIntegrated;
  // hazeSkipEmptyInterior: whether m_hazeIntegrated holds empty air in every froxel, and whether the froxel lighting
  // pass sat out the last frame, so its history belongs to an older camera.
  bool     m_hazeIntegratedEmpty = false;
  bool     m_apLightingStale = false;
  // The sun's visibility past the froxel range per froxel column (haze_v3_far_sun), and whether this frame's
  // dispatchPostDepth wrote it (FrameOutputs::hazeFarSun, AtmosphereArgs::hazeFarSunShadow).
  Texture  m_hazeFarSun;
  bool     m_hazeFarSunValid = false;
  // Frame index of the last far-sun dispatch: with hazeFarSunInterval above 1 a gap makes every column trace.
  uint32_t m_hazeFarSunLastFrame = UINT32_MAX - 1u;
  // Haze v3 sky visibility on its own cell grid (hazeSkyVisibilityCellPixels / Slices, dispatchHazeSkyVisibility).
  // Allocated only while the option is on.
  Texture  m_hazeSkyVis[2];        // RG16F per cell: R sky visibility, G age / 255 (history ping-pong)
  Texture  m_hazeSkyTileDepth[2];  // RG32F per cell column: deepest and nearest surface (paired with the history)
  uint32_t m_hazeSkyIndex = 0u;    // the pair holding the latest result
  bool     m_hazeSkyHistoryValid = false;
  uint32_t m_hazeSkyLastFrame = UINT32_MAX - 1u;
  // hazeSkyVisibilityCellFilter: this frame's cells after the edge-aware 3x3 tent (haze_v3_sky_cell_filter), read by
  // the upsample in their place. RG16F, the cells' size; allocated only while the option and the cells are on.
  Texture  m_hazeSkyFiltered;
  bool     m_hazeSkyFilteredValid = false;
  // This frame's cells were traced: the froxel filter upsamples them into aux R.
  bool     m_hazeSkyUpsample = false;
  // Last frame's choice of sky grid: switching it resets the froxel history (aux R is stale under the cells).
  bool     m_hazeSkyCellsLast = false;
  // Haze v3 sun shadow map (hazeSunShadowMap, dispatchHazeSunMap). Allocated only while it is used.
  Texture  m_hazeSunMap[2];                  // R32F N x N x cascades: [m_hazeSunMapFront] read, the other built
  HazeSunMapArgs m_hazeSunMapArgs[2] {};     // the geometry each map was (or is being) built with
  uint32_t m_hazeSunMapFront = 0u;
  bool     m_hazeSunMapFrontValid = false;   // the front map is complete and may be read
  uint32_t m_hazeSunMapPhase = 0u;           // the next interleave phase of the map being built; 0 starts one
  uint32_t m_hazeSunMapFrames = 0u;          // frames per build (gx x gy) of the map being built
  uint32_t m_hazeSunMapLastFrame = UINT32_MAX - 1u;
  Vector3  m_hazeSunMapLastCamera {};        // camera position of the last map frame (velocity)
  Vector3  m_hazeSunMapOrigin {};            // the host's world origin the anchors and the last camera are relative to
  uint32_t m_hazeSunMapBuilds = 0u;          // completed builds (tests, logs)
  // Compare mode's counters (HAZE_SUN_MAP_STATS_COUNT uints) and their readback ring.
  Buffer   m_hazeSunMapStats;
  Buffer   m_hazeSunMapStatsReadback[3];
  bool     m_hazeSunMapStatsPending[3] = {};
  uint64_t m_hazeSunMapStatsSum[HAZE_SUN_MAP_STATS_COUNT] = {};  // summed since the last log line
  uint32_t m_hazeSunMapStatsSumFrames = 0u;
  // Haze v3 fog light table (hazeFogLightTable, dispatchHazeFogLightTable). Allocated only while it is used.
  Texture  m_hazeFogLightTable;              // RGBA32F HAZE_FLT_WIDTH x (1 + HAZE_FLT_ROWS x layers)
  bool     m_hazeFogLightTableValid = false; // written this frame (FrameOutputs::hazeFogLightTable)
  uint32_t m_hazeFogLightTableDispatches = 0u;  // tables written (tests)
  // The check pass's counters (HAZE_FLT_CHECK_COUNT uints) and their readback ring; the last result read back.
  Buffer   m_hazeFltCheckStats;
  Buffer   m_hazeFltCheckReadback[3];
  bool     m_hazeFltCheckPending[3] = {};
  uint32_t m_hazeFltCheckLast[HAZE_FLT_CHECK_COUNT] = {};
  uint32_t m_hazeFltCheckResults = 0u;      // check results read back (tests)
  // Haze v3 sky fog LUT (hazeSkyFogLut, dispatchHazeSkyFogLut). Allocated only while it is used.
  Texture  m_hazeSkyFogLut;                 // RGBA32F (H / 2 + 2) x 4 H
  bool     m_hazeSkyFogLutValid = false;    // written this frame (FrameOutputs::hazeSkyFogLut)
  AtmosphereArgs m_hazeSkyFogLutArgs {};    // the args it was written with (published only while o.args match)
  uint32_t m_hazeSkyFogLutDispatches = 0u;  // LUTs written (tests)
  bool     m_hazeSkyFogLutMismatchLogged = false;
  // The check (hazeSkyFogLutCheck): counters, their readbacks, the last result.
  Buffer   m_hazeSkyFogCheckStats;
  Buffer   m_hazeSkyFogCheckReadback[3];
  bool     m_hazeSkyFogCheckPending[3] = {};
  uint32_t m_hazeSkyFogCheckResults = 0u;   // check results read back (tests)
  // Haze v3 rolling fog noise volume (hazeRollNoiseTexture, ensureHazeRollNoise). Allocated only while the setting is on.
  Texture  m_hazeRollNoise;                  // R8 HAZE_ROLL_NOISE_SIZE^3 (lib/haze_v3_roll_noise.h)
  bool     m_hazeRollNoiseUsed = false;      // the lit medium read it on m_hazeRollNoiseFrame (FrameOutputs::hazeRollNoise)
  uint32_t m_hazeRollNoiseFrame = 0u;
  uint32_t m_hazeRollNoiseBakes = 0u;        // volumes baked (tests)
  // hazeLitMediumInterval 2 (dispatchHazeV3): last frame's lit medium (swapped with m_hazeLitMedium every frame) and
  // the flags pair (RGBA8, the froxel grid), allocated only while the option is on.
  Texture  m_hazeLitPrevious;
  Texture  m_hazeLitFlags[2];
  uint32_t m_hazeLitFlagsIndex = 0u;          // the flags this frame writes; the other holds last frame's
  bool     m_hazeLitIntervalValid = false;    // last frame's lit medium and flags hold a whole frame's light
  bool     m_hazeLitLastReuse = false;        // last frame reused its odd slices (only its own slices are fresh)
  uint32_t m_hazeLitLastPhase = 0u;
  uint32_t m_hazeLitLastFrame = UINT32_MAX - 1u;
  float    m_hazeLitLastSun = 0.0f;           // last frame's sun illuminance (grey) and lightning flash
  float    m_hazeLitLastFlash = 0.0f;
  float    m_hazeLitLastAltitudeKm = 0.0f;     // last frame's camera height above the fog's ground (km)
  uint32_t m_hazeLitReuseFrames = 0u;         // frames that reused (tests)
  // Haze v3: this frame's froxel lighting pass traced the local lights' visibility (FrameOutputs::apFroxelAux B,
  // AtmosphereArgs::hazeLocalShadow).
  bool     m_hazeLocalShadowValid = false;
  // dispatchPostDepth traced and filtered the sky's visibility this frame (FrameOutputs::apFroxelAux R,
  // AtmosphereArgs::hazeSkyShadow); A then holds the sun's.
  bool     m_hazeSkyShadowValid = false;
  // This frame's froxel filter averaged the sun visibility (aux A, aerialPerspectiveSunFilterRadius): the lit
  // medium reads the sun's visibility from the filtered aux copy instead of the lighting volume.
  bool     m_hazeSunFiltered = false;
  Texture  m_hazeShapingWhite;     // the shaping atlas without a host one: 1x1x1 array, white
  // Reference mode: accumulation (rgb sum, a frames) at render resolution, and the probe readback.
  Texture  m_hazeRefAccumulation;
  Buffer   m_hazeRefProbes;
  static constexpr uint32_t kHazeRefProbeSlots = 3u;
  Buffer   m_hazeRefProbeReadback[kHazeRefProbeSlots];
  bool     m_hazeRefProbePending[kHazeRefProbeSlots] = {};
  uint32_t m_hazeRefFrames = 0u;
  uint32_t m_hazeRefLogFrame = 0u;
  std::chrono::steady_clock::time_point m_hazeRefLogTime = {};
  // Restarts of the reference since the last [HazeRef] line: by camera cut, and by key change with the
  // first key word that changed.
  uint32_t m_hazeRefCutRestarts = 0u;
  uint32_t m_hazeRefKeyRestarts = 0u;
  uint32_t m_hazeRefKeyWord = 0u;
  float    m_hazeRefView[16] = {};  // the camera the reference accumulates for (viewToWorld)
  // Local fog volumes (buildHazeVolumes) and the rolling fog's wind displacement (bank cells, Y-up, wrapped: haze_roll.h).
  Buffer   m_hazeVolumeBuffer;
  uint32_t m_hazeVolumeCount = 0u;
  HazeVolumeSelection m_hazeVolumeSelection;
  // The per-block volume mask (dispatchHazeVolumeMask), its capacity in blocks, and its counters with their
  // readback ring: the blocks where the cap left a volume out, as last read back.
  static constexpr uint32_t kHazeVolumeMaskStatSlots = 3u;
  Buffer   m_hazeVolumeMask;
  uint32_t m_hazeVolumeMaskCapacity = 0u;
  Buffer   m_hazeVolumeMaskStats;
  Buffer   m_hazeVolumeMaskStatsReadback[kHazeVolumeMaskStatSlots];
  bool     m_hazeVolumeMaskStatsPending[kHazeVolumeMaskStatSlots] = {};
  uint32_t m_hazeVolumeBlocksOverCap = 0u;
  double   m_hazeRollOffsetCells[3] = { 0.0, 0.0, 0.0 };
  // What keeps the rolling fog still at the camera while its feature size changes (feature cells, Y-up, wrapped), and the
  // last frame's feature size in world units, 0 before the first frame.
  double   m_hazeRollHoldFeatures[3] = { 0.0, 0.0, 0.0 };
  double   m_hazeRollFeatureUnits = 0.0;
  bool     m_hazeTestVolumePlaced = false;
  Vector3  m_hazeTestVolumeCenter;
  Vector3  m_hazeTestVolumeOffsetPlaced;
  std::vector<uint32_t> m_hazeRefKey;  // what the accumulation depends on; any change restarts it
  uint32_t m_apHistoryIndex = 0u;  // the pair holding the latest result
  // The aux volume the outputs name: the latest result, or the spare one holding its filtered copy.
  uint32_t m_apAuxOutputIndex = 0u;
  bool     m_apHistoryValid = false;
  uint32_t m_apLastFrame = UINT32_MAX - 1u;  // frame index of the last froxel lighting dispatch
  // Set up by beginFrame, dispatched by dispatchPostDepth once linear view Z exists.
  bool     m_apNearPending = false;
  uint32_t m_apNearFrame = 0u;
  ApGrid   m_apNearGrid {};
  AtmosphereArgs m_apNearArgs {};
  ApHistoryKey m_apHistoryKey {};
  Buffer   m_apLightBuffer;
  Buffer   m_apLightClusterBuffer;
  uint32_t m_apLightCapacity = 0u;
  uint32_t m_apLightCount = 0u;
  uint32_t m_apLightClusterCapacity = 0u;
  // Far-field use (dispatchAerialPerspective): the integration counts the columns whose pixels take
  // the far field, and the count comes back through a readback ring a few frames later. While no
  // pixel has read it for kApFarIdleFrames, the far field updates only every kApFarIdlePeriod frames.
  static constexpr uint32_t kApFarUsageSlots = 3u;
  static constexpr uint32_t kApFarIdleFrames = 30u;
  static constexpr uint32_t kApFarIdlePeriod = 8u;
  Buffer   m_apFarUsage;
  Buffer   m_apFarUsageReadback[kApFarUsageSlots];
  bool     m_apFarUsagePending[kApFarUsageSlots] = {};
  uint32_t m_apFarIdleFrames = 0u;      // consecutive read-back frames without a far-field pixel
  uint32_t m_apFarUpdateFrame = 0u;     // frame index of the last far-field update
  bool     m_apFarValid = false;        // the far field holds a complete update
  bool     m_apFarUsageCounted = false; // the last integration counted into m_apFarUsage

  Texture m_cloudSkyTransmittanceLut;
  // Cloud sun-space shadow map and the state it was baked for (updateCloudShadowMap).
  Texture m_cloudShadowMap;
  Texture m_cloudHorizonMap;
  Texture m_cloudBeerMap;  // Beer form of the sun map, one layer per slot (cloudPerformancePreset 1)
  Texture m_cloudVerticalOd;  // cloud_vertical_od.comp: optical depth below, four shrinks, NVDF layout
  // Layer 2 patch-field map (cloud_layer2_map.comp) and what it was baked for (updateCloudLayer2Map).
  Texture m_cloudLayer2Map;
  struct CloudLayer2MapState {
    bool  valid = false;
    float centerX = 0.0f, centerZ = 0.0f;  // cloud frame, km
    float seed = 0.0f;
  } m_cloudLayer2MapState;
  // Cirrus map (cloud_cirrus_map.comp) and the seed it holds; must match kCirrusMapSize in
  // lib/cloud_cirrus.slangh.
  static constexpr uint32_t kCloudCirrusMapSize = 1024;
  static constexpr uint32_t kCloudCirrusMapMipLevels = 11;
  Texture m_cloudCirrusMap;
  bool    m_cloudCirrusMapBaked = false;
  float   m_cloudCirrusMapSeed = 0.0f;
  // Altocumulus map (cloud_altocumulus_map.comp), created the first time the sheet is on, and the seed it
  // holds; must match kAltocumulusMapSize in lib/cloud_altocumulus.slangh.
  static constexpr uint32_t kCloudAltocumulusMapSize = 1024;
  static constexpr uint32_t kCloudAltocumulusMapMipLevels = 11;
  Texture m_cloudAltocumulusMap;
  bool    m_cloudAltocumulusMapBaked = false;
  float   m_cloudAltocumulusMapSeed = 0.0f;
  // The sun beam through each sheet this frame, which getAtmosphereArgs publishes. The cirrus's window spans
  // kCloudShadowMapSize of its map's mip 0 texels (kCirrusTileKm / kCloudCirrusMapSize each); the
  // altocumulus's is smaller, so a cloudlet's shadow takes several texels.
  static constexpr float kCloudCirrusShadowHalfKm = 20.0f;
  static constexpr float kCloudAltocumulusShadowHalfKm = 8.0f;
  struct CloudSheetShadow {
    bool  live = false;
    float meanDepth = 0.0f;
    float centerX = 0.0f, centerZ = 0.0f;
  };
  CloudSheetShadow m_cloudCirrusShadow;
  CloudSheetShadow m_cloudAltocumulusShadow;
  Vector3 m_cloudSheetShadowDir { 0.0f, 0.0f, 0.0f };  // the key light both were baked for
  // One cascade of one map, as baked (or being baked).
  struct CloudShadowCascade {
    bool    valid = false;
    bool    stale = false;  // the cloud field changed since the bake
    Vector3 dir { 0.0f, 1.0f, 0.0f };
    float   centerU = 0.0f, halfU = 1.0f, centerV = 0.0f, halfV = 1.0f;
    Vector2 bakeCameraCloudXZ { 0.0f, 0.0f };
    float   slabBaseKm = 0.0f, slabTopKm = 0.0f;  // the cloud layer it was baked for
    float   slabReachKm = 0.0f;  // how far the layer may move before the window no longer holds it
    uint32_t slot = 0;
    uint32_t bake = 0;  // CloudShadowMapState::bakes when it was baked
  };
  struct CloudShadowMapState {
    CloudShadowCascade cascade[2][kCloudShadowMapCascades];  // [0] sun map, [1] horizon map
    uint32_t spare[2] = { kCloudShadowMapCascades, kCloudShadowMapCascades };
    float    key[13] {};
    bool     keyValid = false;
    // The cascade being re-baked into its map's spare slot, a few rows per frame.
    bool     jobActive = false;
    uint32_t jobMap = 0, jobCascade = 0, jobRow = 0;
    CloudShadowCascade jobParams;
    uint32_t bakes = 0;  // finished so far, all cascades
    // The sun's turn per frame, smoothed, for the re-bake rate (cloudShadowMapMaxLagDegrees).
    Vector3  lastSunDir { 0.0f, 0.0f, 0.0f };
    float    sunDegreesPerFrame = 0.0f;
    // The cloud layer's move per frame, smoothed, for the same.
    bool     slabKnown = false;
    float    lastSlabBaseKm = 0.0f, lastSlabTopKm = 0.0f;
    float    slabKmPerFrame = 0.0f;
  } m_cloudShadow;
  CloudShadowCascade cloudShadowCascadeFor(uint32_t map, uint32_t k, const AtmosphereArgs& current) const;
  void dispatchCloudShadowMapRows(PassRecorder& rec, uint32_t map, uint32_t k, const CloudShadowCascade& params,
                                  uint32_t slot, uint32_t row0, uint32_t rows);
  uint32_t m_cloudNvdfPublishCount = 0;
  Texture m_cloudNvdfOccupancy;
  Texture m_cloudNvdfJfa[2];
  Texture m_cloudNvdfSdf[2];
  uint32_t m_cloudNvdfSdfFront = 0;
  float    m_nvdfPublishedNominalCoverage = 0.25f;
  AtmosphereArgs m_nvdfPendingArgs = {};
  bool     m_nvdfNominalCoverageValid = false;

  float    m_missLinearViewZ { 1e9f };

  Texture m_cloudCumulusNoise3D;  // cumulus turbulence volume (kCloudDetailNoise3DSize, with mips)
  const Texture& cloudDensityNoise3D() const;

  CloudProfileState m_cloudProfileState;
  Buffer   m_cloudStatisticsGpu;
  Buffer   m_cloudStatisticsReadback;
  bool     m_cloudStatisticsPending = false;
  uint32_t m_cloudStatisticsFrame = 0u;
  uint32_t m_cloudStatisticsGroups = 0u;
  uint32_t m_cloudStatisticsCounter = 0u;
  CloudProfileState m_cloudStatisticsConfig;
  double   m_cloudSamplesMean = 0.0;
  double   m_cloudSamplesActiveMean = 0.0;
  double   m_cloudSamplesActivePercent = 0.0;
  uint32_t m_cloudSamplesMaximum = 0u;

  Texture  m_cloudRenderRT;
  Texture  m_cloudDepthRT;
  Texture  m_cloudRenderPrevious;
  Texture  m_cloudDepthPrevious;
  Texture  m_cloudStateRT;        // temporal filter state (cloud_render bindings 28 / 29)
  Texture  m_cloudStatePrevious;
  // Sixteenth march fresh samples, one texel per 4x4 cell: colour, depth, flash / layer-2 share.
  Texture  m_cloudFreshColor;
  Texture  m_cloudFreshDepth;
  Texture  m_cloudFreshAux;
  Texture  m_cloudFallbackTiles;  // R32Uint, one texel per 16x16 pixels (cloud_render binding 31)
  CloudFreshLayout m_cloudFreshLayout = CloudFreshLayout::Sixteenth;  // the layout ensureCloudFreshTextures made
  // The tiles without cloud (cloudSkipUnseenTiles, cloud_screen_tiles.slangh): R32Uint, one texel per 16x16 pixels, the
  // schedule and the frame its counts are of, and whether this frame's screen passes use them.
  Texture  m_cloudScreenTiles;
  CloudFreshLayout m_cloudScreenTilesLayout = CloudFreshLayout::Sixteenth;
  uint32_t m_cloudScreenTilesFrame = 0u;
  bool     m_cloudScreenTilesThisFrame = false;
  Texture  m_cloudDenoisedRT;  // cloudSpatialDenoise output; composited instead of m_cloudRenderRT
  bool     m_cloudDenoisedThisFrame = false;
  Texture  m_cloudCirrusRT;  // the cloud render with the cloud sheets behind it; composited when valid this frame
  bool     m_cloudCirrusThisFrame = false;
  bool     m_cloudTemporalHistoryValid = false;  // survives lighting re-bakes; not camera cuts
  bool     m_cloudCompositeActive = true;
  uint32_t m_cloudLastRenderFrame = 0u;
  bool     m_cloudDomeHistoryValid = false;
  uint32_t m_cloudDomePeriodThisFrame    = 1u;
  // How the inputs of the bakes that take turns moved since the last frame (updateBakeDrift, bake_turns.h).
  AtmosphereArgs m_bakeLastArgs {};
  bool     m_bakeLastArgsValid = false;
  float    m_bakeDriftSteps = 0.0f;
  bool     m_bakeSettingsChanged = true;
  bool     m_farLutSettingsChanged = true;  // the same without the wind's and the camera's steps
  // After the dome started over, the frames for which it is still baked whole, so its noise averages out quickly.
  uint32_t m_cloudDomeSettleFrames = 0u;
  // The dome has no history to blend with this frame (camera cut, or never baked).
  bool     m_cloudDomeResetThisFrame     = true;
  uint32_t m_cloudBakeWindowFrames = 0u;
  uint32_t m_cloudBakeInputChanges = 0u;
  uint32_t m_cloudDomeFullFrames = 0u;
  uint32_t m_cloudRenderExtentWidth = 0u;
  uint32_t m_cloudRenderExtentHeight = 0u;
  // Clear-sky skip (docs/cloud-temporal-filter.md, "Clear sky"): a pass whose shader would only write its clear
  // constants over targets that already hold them is not dispatched. m_cloudClearFrames: consecutive screen-pass
  // frames that took the clear path (both ping-pong targets hold it from 2 on). m_cloudDenoisedClear: the denoise
  // output was last written from a clear input. m_cloudDomeClearRows: dome LUT row phases (mod 4) written clear since
  // the last non-clear write; m_cloudDomeClearFinal: all four were.
  // m_cloudSkyTFromClearDome: the cloud sky-light LUT was last built from that final clear dome.
  uint32_t m_cloudClearFrames = 0u;
  bool     m_cloudClearSkipThisFrame = false;
  bool     m_cloudDenoisedClear = false;
  uint32_t m_cloudDomeClearRows = 0u;
  bool     m_cloudDomeClearFinal = false;
  bool     m_cloudDomeSkippedThisFrame = false;
  bool     m_cloudSkyTFromClearDome = false;

  Texture m_cloudSecondaryLut;
  Texture m_cloudPlacementMap;
  Texture m_blueNoise;  // 128x128x64 R8 fallback when FrameInputs::blueNoise is 0
  GpuHandle blueNoise() const { return m_inputs.blueNoise ? m_inputs.blueNoise : m_blueNoise.handle; }
  GpuHandle hazeShapingAtlas() const {
    return m_inputs.lightShapingAtlas != 0 && m_inputs.lightShapingLayers != 0u ? m_inputs.lightShapingAtlas
                                                                                : m_hazeShapingWhite.handle;
  }

  uint32_t m_cloudRenderFrameIdx   { 0u };
  Vector3  m_cameraWorldPosYUpKm   { 0.0f, 0.0f, 0.0f };
  float    m_groundLevelYUpKm      { 0.0f };
  // Ground level: the field (CPU, world-anchored, survives releaseGpuResources), the probes in
  // flight (a readback ring: each slot remembers the render-to-world offset of its frame), and the
  // level in force (FrameOutputs::groundLevelWorldUnits / groundLevelMeasured).
  struct GroundProbeSlot {
    Buffer  readback;
    Vector3 renderToWorld { 0.0f, 0.0f, 0.0f };
    bool    pending = false;
    bool    stale = false;  // cast before a world change: its hits are dropped when they come back
  };
  static constexpr uint32_t kGroundProbeSlots = 3u;
  GroundField     m_groundField;
  Buffer          m_groundProbeHits;
  GroundProbeSlot m_groundProbeSlots[kGroundProbeSlots];
  uint32_t        m_groundProbeSequence = 0u;
  double          m_groundClockSeconds = 0.0;
  double          m_groundFastUntil = -1.0;
  float           m_groundLevelWorldUnits = 0.0f;  // engine units along its up axis
  bool            m_groundLevelMeasured = false;
  // The level in force (Y-up world units) and how it follows the field (updateGroundLevel): at a bounded
  // rate, with the distance travelled; frozen indoors.
  float           m_groundOutputYUp = 0.0f;
  bool            m_groundOutputValid = false;
  float           m_groundFieldYUp = 0.0f;     // the field under the camera at its last evaluation
  bool            m_groundFieldValid = false;
  Vector3         m_groundHoldAnchorYUp { 0.0f, 0.0f, 0.0f };  // the anchor of the previous frame
  double          m_groundSettleUntil = -1.0;  // after a cut or world change the output may move at the settle rate until then
  // Before the first measurement: the configured level, or with none the camera's feet, stand in, and the
  // first measurement is eased in from there (updateGroundLevel).
  bool            m_groundProbesSeen = false;  // the host has given a TLAS or ground points this session
  bool            m_groundStandInValid = false;
  float           m_groundStandInYUp = 0.0f;
  float           m_groundWaitedSeconds = 0.0f;  // how long nothing was measured, with the level at m_groundWaitedYUp
  float           m_groundWaitedYUp = 0.0f;
  Vector3         m_groundStandInAnchorYUp { 0.0f, 0.0f, 0.0f };  // the anchor of its last frame
  float           m_groundEaseOffsetYUp = 0.0f;   // level used until then less the first measured one, faded out over
  float           m_groundEaseSeconds = -1.0f;    // ... kGroundEaseSeconds; the time since then, < 0 = no ease
  bool            m_groundInterior = false;    // last frame was inside an interior cell
  float           m_groundInteriorYUp = 0.0f;  // the floor the camera entered the interior at

  CloudAnchor m_cloudAnchor;
  Vector3 m_cloudHostWorldOrigin { 0.0f, 0.0f, 0.0f };
  Vector3 m_cloudAnchorPrevDirectionYUp { 0.0f, 0.0f, 1.0f };
  Vector3 m_cloudAnchorFirstRawWorldUnits { 0.0f, 0.0f, 0.0f };
  bool    m_cloudAnchorHasFirstSample     { false };
  bool    m_cloudAnchorCutThisFrame        { false };

  float    m_timeOfDayHours             { 12.0f };
  float    m_lastAuthoredTimeOfDayHours { -1.0f };

  // Pre-exposure (radianceAutoScale): this frame's power-of-two scale and last frame's.
  int32_t  m_radianceScaleLog2          { 0 };
  float    m_radianceScale              { 1.0f };
  float    m_prevRadianceScale          { 1.0f };
  double   m_animationSeconds = 0.0;  // sum of FrameInputs::deltaSeconds (star scintillation)
  float    m_lastCoverageMean = -1.0f;
  uint32_t m_coverageSteadyFrames = 0u;  // frames the cloud coverage has held still

  // Night sky geometry (updateCelestial). m_moons[i].illuminance is a fraction of the sun's
  // illuminance here; getAtmosphereArgs multiplies the reference sun's in (referenceSunIlluminance).
  celestial::LocalFrame m_celestialFrame {};
  Vector3  m_eclipticPoleLocal          { 0.0f, 1.0f, 0.0f };
  MoonParams m_moons[MAX_MOONS] {};
  Vector3 m_moonUmbra[MAX_MOONS] {};  // per moon: the light the Earth's shadow takes (updateCelestial)
  uint32_t m_moonSkyLightMask           { 0u };
  uint32_t m_cloudKeyLight              { 0u };  // 0 = sun, i + 1 = moons[i]

  // Night sky data (setNightSkyAssets): the payloads after their headers, streamed to the GPU by
  // uploadNightSky a chunk at a time.
  struct NightSkyData {
    std::vector<uint8_t> starCells, starRecords, milkyWay, starlightLow;
    // The moon surface atlas: one 2:1 band per distinct map, each mip filtered within its band.
    std::vector<std::vector<uint8_t>> moonMips;
    int32_t moonLayers[1 + kMaxMoons];  // atlas band per moon (real moon, then game moons), -1 = none
    NightSkyData() { std::fill(std::begin(moonLayers), std::end(moonLayers), -1); }
    uint32_t cellsPerFace = 0, milkyWayWidth = 0, milkyWayHeight = 0;
    uint32_t lowWidth = 0, lowHeight = 0, moonWidth = 0, moonHeight = 0;
    uint64_t generation = 0;          // bumped by every setNightSkyAssets
    uint64_t uploadedGeneration = 0;  // the generation fully on the GPU
    uint64_t uploadingGeneration = 0;
    size_t   cursor = 0;              // bytes streamed of the current generation
  } m_nightSky;
  Buffer  m_nightSkyStarCells, m_nightSkyStarRecords, m_nightSkyMilkyWay;
  Texture m_nightSkyStarlightLow, m_nightSkyMoon;
  bool nightSkyStarsReady() const {
    return m_nightSky.uploadedGeneration != 0 && !m_nightSky.starRecords.empty() && !m_nightSky.milkyWay.empty()
        && !m_nightSky.starlightLow.empty();
  }
  bool nightSkyMoonReady() const { return m_nightSky.uploadedGeneration != 0 && !m_nightSky.moonMips.empty(); }

  Vector3 m_apCameraPosition { 0.0f, 0.0f, 0.0f };
  Vector3 m_apCameraForward { 0.0f, 0.0f, 1.0f };
  Vector3 m_apFrustumPlanes[4] {};

  Vector2  m_cloudAdvectOffset     { 0.0f, 0.0f };
  Vector2  m_cloudAdvectStep       { 0.0f, 0.0f };  // this frame's advection, for reprojection
  Vector3  m_cloudEvolutionOffset  { 0.0f, 0.0f, 0.0f };
  // Whether the clouds' starting place is settled: by Settings::cloudRandomStart on the first frame, or by a seed.
  // The option is applied again whenever it changes from the value seen then.
  bool     m_cloudStartSettled     { false };
  bool     m_cloudRandomStartSeen  { false };
  float    m_cloudBoilPhase        { 0.0f };

  Vector3  m_lightningStrikePosKm       { 0.0f, 0.0f, 0.0f };
  float    m_lightningEnvelope          { 0.0f };
  float    m_lightningEnvelopePrevious  { 0.0f };
  float    m_skyRelativeLuminance       { 1.0f };  // updateRadianceScale: the sky relative to daylight's
  NightGains m_nightGains {};  // updateRadianceScale: the night gains faded through twilight (night_gain.h)
  int      m_lightningPulsesLeft        { 0 };
  float    m_lightningTimeToPulse       { 0.0f };
  uint32_t m_lightningRngState          { 0x9E3779B9u };
  bool     m_lightningPlacePending      { false };
  bool     m_lightningPlaceAtInput      { false };
  static std::atomic<bool> s_lightningStrikeRequested;

  AtmosphereArgs m_cachedArgs {};
  AtmosphereArgs m_cachedSkyViewKey = {};
  AtmosphereArgs m_cachedTransmittanceMsKey = {};
  // The multiscattering table while the air drifts: baked a few rows per frame, over the old table.
  struct MultiscatteringBake {
    AtmosphereArgs doneKey = {};  // the last table finished
    AtmosphereArgs jobKey = {};   // the one being baked, and its args
    AtmosphereArgs jobArgs = {};
    bool     behind = false;      // the air has moved on since the last bake began
    bool     jobActive = false;
    uint32_t jobRow = 0;
  } m_multiscatteringBake;
  AtmosphereArgs m_cachedVoxelGridKey = {};

  float    m_cloudAnchorSpeedEmaKm    = 0.0f;
  float    m_cachedPlacementCellSizeKm = 0.0f;
  float    m_cachedPlacementTileKm     = 0.0f;

  struct CloudNvdfBakeKey {
    float cellSizeKm       = 0.0f;
    float tileKm           = 0.0f;
    float columnFeather    = 0.0f;
    float columnTopShape   = 0.0f;
    float columnTopVar     = 0.0f;
    float columnBaseVar    = 0.0f;
    float nominalCoverage  = 0.0f;
    float thicknessQ       = 0.0f;
    uint32_t bodyModel     = 0;
    float billowStrength   = 0.0f;
    float billowSizeKm     = 0.0f;
    float billowGain       = 0.0f;
    float deckType         = 0.0f;
  };
  CloudNvdfBakeKey m_cachedNvdfKey = {};
  bool     m_nvdfBakeActive = false;
  uint32_t m_nvdfJumpIdx    = 0;

  bool m_initialized = false;
  bool m_lutsNeedRecompute = true;

};

} // namespace numos
