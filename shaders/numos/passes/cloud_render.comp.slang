// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

//!variant cloud_render.comp
//!variant cloud_render_fast.comp
//!> CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_reference.comp
//!> CLOUD_REFERENCE_PATH_TRACE=1
//!variant cloud_render_march.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1
//!variant cloud_render_march_fast.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1 CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_march_full.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1 CLOUD_FRESH_FULL_PRECISION=1
//!variant cloud_render_march_full_fast.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1 CLOUD_FRESH_FULL_PRECISION=1 CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_rebuild.comp
//!> CLOUD_SCREEN_REBUILD=1
//!variant cloud_render_rebuild_full.comp
//!> CLOUD_SCREEN_REBUILD=1 CLOUD_FRESH_FULL_PRECISION=1
//!variant cloud_render_fallback.comp
//!> CLOUD_SCREEN_FALLBACK=1
//!variant cloud_render_fallback_fast.comp
//!> CLOUD_SCREEN_FALLBACK=1 CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_march_half.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1 CLOUD_FRESH_FULL_PRECISION=1 CLOUD_SCREEN_HALF=1
//!variant cloud_render_march_half_fast.comp
//!> CLOUD_SCREEN_MARCH_ONLY=1 CLOUD_FRESH_FULL_PRECISION=1 CLOUD_SCREEN_HALF=1 CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_rebuild_half.comp
//!> CLOUD_SCREEN_REBUILD=1 CLOUD_FRESH_FULL_PRECISION=1 CLOUD_SCREEN_HALF=1
//!variant cloud_render_fallback_half.comp
//!> CLOUD_SCREEN_FALLBACK=1 CLOUD_SCREEN_HALF=1
//!variant cloud_render_fallback_half_fast.comp
//!> CLOUD_SCREEN_FALLBACK=1 CLOUD_SCREEN_HALF=1 CLOUD_SUN_BEER_MAP=1
//!variant cloud_render_tiles.comp
//!> CLOUD_SCREEN_TILES=1
//!end-variants

// Pass roles of the cell schedules (see main): the tile pass, the march pass, the rebuild pass, the fallback pass,
// and the full-precision fresh samples of the split quarter march.
#ifndef CLOUD_SCREEN_TILES
#define CLOUD_SCREEN_TILES 0
#endif
#ifndef CLOUD_SCREEN_MARCH_ONLY
#define CLOUD_SCREEN_MARCH_ONLY 0
#endif
#ifndef CLOUD_SCREEN_REBUILD
#define CLOUD_SCREEN_REBUILD 0
#endif
#ifndef CLOUD_SCREEN_FALLBACK
#define CLOUD_SCREEN_FALLBACK 0
#endif
#ifndef CLOUD_FRESH_FULL_PRECISION
#define CLOUD_FRESH_FULL_PRECISION 0
#endif
// The half march (cloudMarchRate 4): the cell schedule's three passes with 2x1 cells whose marched pixel
// alternates every frame, so the frame's samples form a checkerboard (cloudHalfFreshPixel).
#ifndef CLOUD_SCREEN_HALF
#define CLOUD_SCREEN_HALF 0
#endif

// Cloud render pass (Nubis Cubed, Schneider 2023).
//
// Per-pixel view raymarch through the cloud layers with the Nubis Cubed lighting (pp. 137, 142):
// the two-lobe HG direct term with the multiple-scattering remap, and the ambient term
// pow(1 - dim_profile, 0.5) * exp(-D_ambient). Writes premultiplied rgb and view-ray transmittance
// to cloudRenderOutput at the cloud render resolution. The host composites it over sky-miss pixels
// when cloudRenderRTEnable is set.
//
// The pass runs after the primary rays, so PrimaryLinearViewZ holds this frame's primary depth. The
// march clamps at that surface (marchCloudLayers' tMaxClamp), so cloud never marches past geometry;
// a sky pixel has no clamp. cloudDepthOutput holds the entry distance, the transmittance-weighted
// mean cloud depth and the surface distance, all in km.
//
// Coordinate frame: ray-slab intersection runs in camera-at-origin Y-up space, so the per-step t is
// measured from the camera. The positions passed to the density and lighting helpers are
// world-anchored (args.cameraWorldPosYUpKm + viewDirYUp * t), so the cloud fields stay fixed to the
// world and show parallax as the camera moves instead of moving rigidly with it.
//
// Rays use the host camera's projection (camera.slangh). The sun direction comes from
// args.sunDirection, already Y-up.

// ATMOSPHERE_AVAILABLE makes the helpers in atmosphere_common.slangh read the textures declared
// below instead of the binding-free fallbacks the LUT bakers use. The globals they expect are
// declared at this pass's slots before the include.
#define ATMOSPHERE_AVAILABLE

// AtmosphereArgs must be defined before the slot 0 constant buffer.
#include "numos/util/shader_types.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/util/camera.slangh"

layout(binding = 0)
ConstantBuffer<AtmosphereArgs> atmosphereArgs;

layout(binding = 17)
ConstantBuffer<Camera> cloudCamera;

// The magnifier lenses in front of the camera (cloud_lens.h). The lens tests are skipped while
// lensMask and previousLensMask are 0.
#include "numos/lib/cloud_lens.h"
layout(binding = 30)
ConstantBuffer<CloudLensArgs> cloudLens;
#include "numos/lib/cloud_lens.slangh"

// The tiles without cloud, written by the tile pass and read by the march and rebuild passes.
#include "numos/lib/cloud_screen_tiles.slangh"
#if CLOUD_SCREEN_TILES || CLOUD_SCREEN_MARCH_ONLY || CLOUD_SCREEN_REBUILD
layout(binding = 1, r32ui)
RWTexture2D<uint> cloudScreenTiles;
#endif

// Linear repeat sampler for the volume taps, matching the frac() tile wrap.
layout(binding = 2)
SamplerState AtmosphereCloudNoise3DSampler;

// Cloud shadow maps (lib/cloud_shadow_map.slangh): the sun map, the horizon map and the vertical
// optical depth, read through the slot-2 sampler.
layout(binding = 20)
Texture3D<float2> AtmosphereCloudShadowMap;
layout(binding = 21)
Texture3D<float> AtmosphereCloudHorizonMap;
layout(binding = 22)
Texture3D<float4> AtmosphereCloudVerticalOd;
// Beer form of the sun map, for the performance variant (CLOUD_SUN_BEER_MAP).
layout(binding = 24)
Texture3D<float4> AtmosphereCloudBeerMap;
#define CLOUD_SHADOW_MAP_AVAILABLE
// Layer 2 patch-field map (cloud_layer2_map.comp), for layer 2's light paths.
layout(binding = 23)
Texture3D<float2> AtmosphereCloudLayer2Map;
#define CLOUD_LAYER2_MAP_AVAILABLE

layout(binding = 5)
Texture2DArray<float> BlueNoise;

layout(binding = 6, rgba16f)
RWTexture2D<float4> cloudRenderOutput;

// Sky-view LUT for the page-142 ambient term. sampleSkyAmbientForVolume takes it as an explicit
// parameter so the helper compiles in any pass. The sampler clamps in elevation; repeat would wrap
// the nadir onto the zenith.
layout(binding = 7)
Texture2D<float4> AtmosphereSkyViewLut;

layout(binding = 9)
SamplerState AtmosphereSkyViewSampler;

// The cloud body SDF (front buffer; km, negative inside, texture y vertical, see cloud_nvdf.h) and
// the 128^3 RGBA8 detail volume, read by sampleCloudDensityNubis3 through the slot 2 repeat sampler.
// The samplers clamp the SDF's vertical coordinate half a texel inside, so repeat never wraps the
// slab bottom onto the top.
layout(binding = 13)
Texture3D<float> AtmosphereCloudNvdfSdf;

layout(binding = 14)
Texture3D<float4> AtmosphereCloudDetailNoise3D;

// Slots 15 and 16 are in this pass's own descriptor set, unrelated to the common binding numbers in
// common_binding_indices.h. PrimaryLinearViewZ is the host's primary-ray linear view depth for this
// frame (Renderer::Impl::dispatchCloudRender). cloudDepthOutput is written for every pixel, like
// cloudRenderOutput.
layout(binding = 15)
Texture2D<float> PrimaryLinearViewZ;

// Entry, mean and surface distance (km), plus the density evaluation count for debug views.
layout(binding = 16, rgba32f)
RWTexture2D<float4> cloudDepthOutput;

// Last frame's output: read by the screen interleave and by the temporal filter.
layout(binding = 18)
Texture2D<float4> PrevCloudRender;
layout(binding = 19)
Texture2D<float4> PrevCloudDepth;

// Cell march fresh samples, one texel per cell: written by the march pass, read by the rebuild pass.
// The sixteenth march and the split quarter march store color and aux at half precision. The split
// quarter march's schedules 2 and 3 (CLOUD_FRESH_FULL_PRECISION) store them at full precision, as the
// one-pass quarter march holds them in groupshared memory.
#if CLOUD_FRESH_FULL_PRECISION
layout(binding = 25, rgba32f)
RWTexture2D<float4> cloudFreshColor;
#else
layout(binding = 25, rgba16f)
RWTexture2D<float4> cloudFreshColor;
#endif
layout(binding = 26, rgba32f)
RWTexture2D<float4> cloudFreshDepth;
#if CLOUD_FRESH_FULL_PRECISION
layout(binding = 27, rg32f)
RWTexture2D<float2> cloudFreshAux;  // x: the flash's share (g_cloudFlashAccum), y: layer 2's share
#else
layout(binding = 27, rg16f)
RWTexture2D<float2> cloudFreshAux;  // x: the flash's share (g_cloudFlashAccum), y: layer 2's share
#endif
// The temporal filter's per-pixel state (docs/cloud-temporal-filter.md): .x history length in
// samples, .y / .z the fast history's luminance and transmittance. .w is 1 on a pixel left empty
// with no cloud in its fresh neighbourhood while the empty-pixel skip is on, else 0; between the
// rebuild and the fallback pass it is 2 on the pixels the fallback pass marches.
layout(binding = 28, rgba16f)
RWTexture2D<float4> cloudStateOutput;
layout(binding = 29)
Texture2D<float4> PrevCloudState;
// Whether a 16x16-pixel tile has a pixel for the fallback pass (state .w = 2): written by the rebuild
// pass, one texel per rebuild group, read by the fallback pass.
static const int kCloudFallbackTilePixels = 16;
layout(binding = 31, r32ui)
RWTexture2D<uint> cloudFallbackTiles;

// Last frame's radiance in this frame's pre-exposure (args.radianceScaleHistoryRatio is exactly 1
// except on the frame the scale steps); the transmittance is unitless.
vec4 loadPrevCloudRender(int2 texel) {
  const vec4 value = PrevCloudRender.Load(int3(texel, 0));
  return vec4(value.rgb * atmosphereArgs.radianceScaleHistoryRatio, value.a);
}

// Included after the texture globals so the ATMOSPHERE_AVAILABLE helpers bind to them.
#include "numos/lib/atmosphere_common.slangh"

// cloud_march_common.slangh holds the march and shade context this pass shares with the
// secondary-ray cloud LUT bake (cloud_secondary_lut.comp.slang); it must follow
// atmosphere_common.slangh.
//
// Only the screen pass evaluates the in-cloud lightning flash. The LUT bake persists across frames
// and stays flash-free (see the gate comment in cloud_march_common.slangh).
#define CLOUD_MARCH_LIGHTNING 1
// Per-sample sun transmittance at the cloud's own altitude.
layout(binding = 10)
Texture2D<float4> AtmosphereTransmittanceLut;
#define ATMOSPHERE_TRANSMITTANCE_LUT_AVAILABLE


#include "numos/lib/cloud_march_common.slangh"
#ifdef CLOUD_REFERENCE_PATH_TRACE
#include "numos/lib/cloud_reference.slangh"
#endif

#ifndef CLOUD_GROUP_X
#define CLOUD_GROUP_X 8
#define CLOUD_GROUP_Y 8
#endif

struct CloudPixelResult {
  vec4 color;  // premultiplied cloud rgb, view-ray transmittance
  vec4 depth;  // entry km, transmittance-weighted mean km, surface km, density evaluations
};

// jitterIndex: the pixel's own sample count (the frame index at full rate), so a pixel marched every
// 4th or 16th frame still walks the whole blue-noise sequence.
CloudPixelResult marchCloudPixel(uint2 pixelCoord, vec3 viewDirYUp, float tSurfaceKm, uint jitterIndex,
                                 CloudShadeContext ctx, AtmosphereArgs args) {
#ifdef CLOUD_REFERENCE_PATH_TRACE
  {
    CloudPixelResult reference;
    reference.color = refTracePixel(viewDirYUp, tSurfaceKm, pixelCoord,
                                    cloudShadeContextBeginRay(ctx, viewDirYUp, args), args);
    reference.depth = vec4(-1.0f, 0.0f, tSurfaceKm, 0.0f);
    return reference;
  }
#endif
  float jitterStatic = fastJitter(pixelCoord, 0u).x;
  float jitter = fastJitter(pixelCoord, jitterIndex).x;
  // Light-tap seed: the same blue noise read at another offset and time slice, so it is
  // independent of the view jitter but keeps its spatial spectrum.
  g_cloudLightJitterSeed = fastJitter(pixelCoord + uint2(61u, 23u), jitterIndex + 29u).x;

  // ===== View-ray raymarch, both layers (cloud_march_common.slangh) =====
  // marchCloudLayers marches every crossing of layer 1 and the optional layer 2 in the order the
  // ray meets them, front to back.
  vec3 accumColor = vec3(0.0f);
  float viewTransmittance = 1.0f;
  float entryDistanceKm;
  float meanCloudDepthKm;
  // Clamped at the primary surface, so the pass integrates [0, tSurface] and reports exactly the
  // cloud in front of the surface. Scaling a full-ray result afterwards (C_full * alphaFront /
  // alphaFull) does not work: it assumes radiance per unit opacity is constant along the ray, but
  // inside the deck near samples are shadowed interior and far ones lit edges, so the far cloud's
  // colour and pattern would leak onto the surface.
  g_cloudMarchSamples = 0u;
  marchCloudLayers(viewDirYUp, jitter, jitterStatic,
                   /*tMinClamp=*/0.0f,
                   /*tMaxClamp=*/tSurfaceKm,
                   args.cloudViewSamples, ctx, args,
                   accumColor, viewTransmittance,
                   entryDistanceKm, meanCloudDepthKm);

  CloudPixelResult result;
  // Premultiplied: rgb = accumulated cloud radiance, a = view-ray cloud transmittance.
  result.color = vec4(accumColor, viewTransmittance);
  // Entry, mean and surface distance in km; the density evaluation count in .w.
  result.depth = vec4(entryDistanceKm, meanCloudDepthKm, tSurfaceKm, float(g_cloudMarchSamples));
  return result;
}

// ===== Temporal filter and sparse-march reconstruction (docs/cloud-temporal-filter.md) =====
//
// The march is noisy (jittered view steps and light taps), and the host's denoiser and upscaler never
// see this layer (the upscaler is told to trust the current frame on cloud pixels), so the pass
// averages its own noise and, with the quarter or sixteenth march, rebuilds the pixels it did not
// march this frame. The output must be clean on its own. Per pixel the pass keeps:
//   * the history (premultiplied radiance, transmittance): the running mean of the values the pixel was
//     given, a new value weighted c / (N + c);
//   * N, the history's length in samples (state .x). A pixel's own march counts 1; a value interpolated
//     from neighbouring marches counts less (it is a neighbour's sample, not this pixel's). N is capped
//     by how the history was reprojected: texel-exact (a still view, still clouds) up to
//     cloudTemporalStillSamples, so a still image converges to the mean of the pixel's own marches and
//     stops shimmering; resampled (camera or wind moving) to about 1 / (1 - cloudTemporalHistoryWeight)
//     frames, as every bilinear resample blurs it; inside the deck also by the motion ambiguity (lag cap);
//   * a short "fast" history (about 4 samples) of luminance and transmittance (state .yz), fed the same
//     values with the same weights. The long and the fast history average the same input, so they differ
//     only by noise, unless the content changed. Where they differ by more than their noise allows (the
//     spread of the fresh neighbourhood, scaled to the two averages' lengths), N shrinks by the square
//     of the excess and the long history is clipped toward the fresh neighbourhood in proportion
//     (cloudTemporalClip). In an unchanged view the test passes and nothing is clipped, so no
//     per-frame clamp to raw jittered samples re-injects their noise; a filter that clips to the
//     fresh 3x3 box every frame never converges.
// While the history is short (after a reset) the new value is a wide Gaussian of the fresh samples
// (blurred, not sparkling), handing over to the pixel's own march (or the bilinear interpolation of
// the sample lattice) as N reaches kCloudTemporalFillSamples.
//
// Rays: every march of a pixel goes through the pixel at its own sub-pixel offset (an R2 sequence over
// the pixel's own sample count, rotated per pixel by blue noise), along the unjittered camera, and
// the history is reprojected with the unjittered matrices. The host's camera jitter is a Halton
// sequence over its frame index; the cell march visits a pixel every 4th (16th) frame, and base-2
// Halton read at stride 4 (16) stays inside one quarter (sixteenth) of the pixel, a different one
// for each position in the cell. That fixed sub-pixel pattern shows as stairs along edges. The
// pixel's own offsets cover the footprint evenly whatever the host does, so the layer converges to
// each pixel's box-filtered value and carries no per-frame jitter for an upscaler that trusts it.
// The reference path tracer skips the filter; the viewer accumulates it exactly.
#ifndef CLOUD_REFERENCE_PATH_TRACE
#define CLOUD_TEMPORAL_FILTER 1
#endif
static const float kCloudTemporalClipSigma = 1.25f;
static const float kCloudTemporalRadianceClipSigma = 4.0f;  // safety box for lighting changes
static const float kCloudTemporalMinOpacity = 0.02f;
static const float kCloudTemporalStillTexels = 0.05f;      // reprojection offsets below this are "still"
static const float kCloudTemporalFastSamples = 4.0f;       // length of the fast history
static const float kCloudTemporalChangeSigmas = 4.0f;      // a disagreement beyond this many sigmas ...
static const float kCloudTemporalChangeRelative = 0.02f;   // ... and this relative luminance ...
static const float kCloudTemporalChangeOpacity = 0.01f;    // ... and this transmittance is a change
static const float kCloudTemporalFillSamples = 4.0f;       // below this length the wide fill blends in
static const float kCloudTemporalShortSamples = 8.0f;      // the spatial denoise works below this length
static const float kCloudTemporalMaxSamples = 1024.0f;
// The empty-pixel skip takes a sample or a pixel with no cloud entry and at least this
// transmittance as empty.
static const float kCloudEmptyTransmittance = 0.999f;
// An interpolated value's weight (against an own march's 1) while the history is being resampled. In a
// still view it is 0, so each pixel converges to its own marches; a reset history takes it at full
// weight until the pixel has a sample's worth.
static const float kCloudInterpolatedMovingWeight = 0.25f;
// Screen pass bit 28: a weather jump (Renderer::Impl::updateCloudWeatherJump). For a few frames every
// history is capped at kCloudWeatherJumpSamples, every pixel's fresh value counts as a full sample and
// no pixel is flagged empty, so the whole image takes on the new weather together instead of patch by
// patch. The cap is below one sample: at 2, a pixel kept two thirds of the old sky per own march, and
// at the quarter and sixteenth rates a pixel not marched this frame took nothing new at all in a still
// view, so the old clouds (or a transition's passing layer-2 patches) stayed for many frames as flat
// patches dotted with the march lattice: square blocks after an instant preset switch.
static const uint kCloudWeatherJumpBit = 0x10000000u;
static const float kCloudWeatherJumpSamples = 0.5f;
groupshared vec4 gs_cloudFresh[CLOUD_GROUP_Y][CLOUD_GROUP_X];
groupshared vec4 gs_cloudFreshDepth[CLOUD_GROUP_Y][CLOUD_GROUP_X];
groupshared float gs_cloudFreshFlash[CLOUD_GROUP_Y][CLOUD_GROUP_X];  // g_cloudFlashAccum of each march
groupshared float gs_cloudFreshLayer2[CLOUD_GROUP_Y][CLOUD_GROUP_X];  // g_cloudLayer2Share of each march
// Whether any pixel of the group can see cloud (cloudReachable). A group of which none can is written empty,
// before the sky ring, the march, the gather and the resolve.
groupshared uint gs_cloudWithinReach;

// History for the temporal filter, reprojected through the point the cloud actually sits at (the
// fresh transmittance-weighted mean depth), with the camera's translation, not just its rotation:
// rotation-only reprojection is exact for a distant deck but smears everything near the camera,
// worst while flying through cloud. A history texel whose own mean depth disagrees with that
// point's distance from the previous camera saw different cloud and is dropped, but only when the
// disagreement matters: with the camera's move d, a depth error from D1 to D2 shifts the
// reprojection by about d |1/D1 - 1/D2| radians, so a still camera keeps everything (the mean depth
// of a jittered march wobbles) and a moving one drops what would land over a pixel off.
static const float kCloudTemporalParallaxPixels = 1.0f;
static const float kCloudTemporalFarKm = 400.0f;  // stand-in depth for cloudless pixels

// Inside the deck no single reprojection is right. The cloud's texture moves with the
// wind and the camera at its own depth, but in-cloud the image is mostly smooth in-scatter whose
// shape (the moon's or sun's forward glow) is fixed to the view direction, and a pixel's radiance
// comes from every depth from the camera out. Reprojected at the mean depth, that glow drifts with
// the wind a pixel or two a frame, and the opacity clamp cannot stop it: the view ray is opaque
// everywhere in-cloud. So where the cloud fills the ray from close to the camera (entry well short
// of the mean depth), the two hypotheses' disagreement - mean depth with wind vs. direction only -
// caps the history's length so the filter's lag (about that many frames of that motion) stays small.
// What a lag costs is the image's gradient times the lag, so the allowed lag comes from the
// history's own local gradient (over 4 px, so its noise barely counts): about a pixel at a cloud
// edge, many pixels across smooth in-cloud glow, where the extra averaging is what keeps the noise
// down while flying through fog.
//
// The gradient is read from the history, which inside the deck is itself short and noisy, so its
// noise would shorten the history further. With screen pass bit 26 (cloudTemporalSmoothLagGradient)
// each of its four taps averages three texels across the axis it measures, and the allowed lag
// reaches kCloudTemporalMaxLagPixelsSmooth; args.cloudTemporalInCloudMinFrames floors the cap.
static const float kCloudTemporalLagErrorTolerance = 0.02f;  // relative radiance (or opacity) error
static const float kCloudTemporalMinLagPixels = 1.0f;
static const float kCloudTemporalMaxLagPixels = 16.0f;
static const float kCloudTemporalMaxLagPixelsSmooth = 64.0f;
static const float kCloudTemporalAmbiguityFloorPixels = 0.25f;  // below this, no cap

float cloudLuminance(vec3 rgb) {
  return dot(rgb, vec3(0.2126f, 0.7152f, 0.0722f));
}

// The k-th own march of `pixelCoord`: its offset from the pixel centre, in pixels (each component in
// [-0.5, 0.5)). R2 over k, so any run of a pixel's marches covers its footprint evenly; rotated per
// pixel (Cranley-Patterson, blue noise) so neighbours never share an offset.
vec2 cloudSubpixelOffset(uint2 pixelCoord, uint k) {
  // Texel offsets the march's own blue-noise reads (fastJitter) do not use.
  const vec2 rotation = vec2(BlueNoise.Load(int4(int2((pixelCoord + uint2(97u, 13u)) & 127u), 0, 0)),
                             BlueNoise.Load(int4(int2((pixelCoord + uint2(29u, 113u)) & 127u), 1, 0)));
  return frac(vec2(0.7548776662f, 0.5698402910f) * float(k & 4095u) + rotation) - 0.5f;
}

// The unjittered camera ray through `offset` pixels from the centre of `pixelCoord`.
CameraDirections cloudPixelRay(uint2 pixelCoord, uint2 outputDim, vec2 offset) {
  return cameraScreenUVToDirection(cloudCamera, (vec2(pixelCoord) + 0.5f + offset) / vec2(outputDim), false);
}

// A pixel's view ray. Inside a lens it is the magnified ray leaving the objective. The march keeps
// the camera position as its origin: the objective is within the length of the sight of it, which
// the cloud's kilometer scale does not resolve.
struct CloudViewRay {
  vec3  worldDirection;  // the marched direction
  float cosToForward;    // the camera ray's cosine to the camera forward axis
  float eyeDistanceKm;   // inside a lens, the camera ray's distance to the eyepiece plane; else 0
  float magnification;   // 1 outside every lens
  uint  lensSlot;        // kCloudLensNone outside every lens
};

// Returns the slot of the lens the pixel's jittered camera ray passes through, or kCloudLensNone.
// That is the ray the host classified the pixel and its linear view Z with.
uint cloudLensSlotAtPixel(uint2 pixelCoord) {
  if (cloudLens.lensMask == 0u) {
    return kCloudLensNone;
  }
  const vec3 direction = cameraPixelCoordinateToDirection(cloudCamera, ivec2(pixelCoord), true).worldDirection;
  return cloudLensFind(cloudLens.lensMask, 0u, cameraGetWorldPosition(cloudCamera), direction);
}

// The view ray along `cameraRay` through the lens in `lensSlot`, or the camera ray itself for
// kCloudLensNone. The camera ray does not need to pass through the eyepiece, so every sub-pixel ray
// of a rim pixel goes through the pixel's lens.
CloudViewRay cloudViewRayFromCamera(CameraDirections cameraRay, uint lensSlot, AtmosphereArgs args) {
  CloudViewRay ray;
  ray.worldDirection = cameraRay.worldDirection;
  ray.cosToForward = max(abs(cameraRay.viewDirection.z), 1e-3f);
  ray.eyeDistanceKm = 0.0f;
  ray.magnification = 1.0f;
  ray.lensSlot = lensSlot;
  if (lensSlot != kCloudLensNone) {
    const CloudLens lens = cloudLens.lenses[lensSlot];
    const float eyeDistance = cloudLensEyepieceDistance(lens, cameraGetWorldPosition(cloudCamera), cameraRay.worldDirection);
    ray.worldDirection = cloudLensMagnify(lens, cameraRay.worldDirection);
    ray.eyeDistanceKm = numosWorldToKm(max(eyeDistance, 0.0f), args);
    ray.magnification = lens.magnification;
  }
  return ray;
}

// The unjittered view ray through `offset` pixels from the center of `pixelCoord`.
CloudViewRay cloudViewRay(uint2 pixelCoord, uint2 outputDim, vec2 offset, uint lensSlot, AtmosphereArgs args) {
  return cloudViewRayFromCamera(cloudPixelRay(pixelCoord, outputDim, offset), lensSlot, args);
}

// Slant distance from the march origin to the primary surface this pixel resolved, or kNoSurfaceKm
// on a sky miss.
float cloudSurfaceDistanceKm(uint2 pixelCoord, CloudViewRay ray, AtmosphereArgs args) {
  const float linearViewZ = PrimaryLinearViewZ[pixelCoord];
  // Sky rays carry NRD's miss sentinel. It arrives through the CB rather than as a literal so it
  // cannot drift from the value NRD actually uses (this pass has no binding for NRD's own CB).
  if (linearViewZ >= args.cloudMissLinearViewZ) {
    return kNoSurfaceKm;
  }
  // Linear view Z is measured along the camera forward axis; the march needs slant range. A lens
  // pixel's depth is its virtual distance, the eyepiece distance plus the distance from the
  // objective, so the march ends the eyepiece distance short of it.
  return max(numosWorldToKm(abs(linearViewZ) / ray.cosToForward, args) - ray.eyeDistanceKm, 0.0f);
}

// Whether the ray enters a cloud layer before its surface. The margin covers the march's sub-pixel ray offsets.
bool cloudReachable(CloudViewRay ray, float tSurfaceKm, AtmosphereArgs args) {
  const vec3 direction = worldToAtmosphereYUp(ray.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0);
  const vec3 planetCenterKm = getCloudPlanetCenter(args);
  const uint layers = args.cloudLayer2Enable != 0u ? 2u : 1u;
  for (uint layer = 0u; layer < layers; ++layer) {
    CloudSlab slab = cloudPrimarySlab(args);
    if (layer != 0u) {
      slab = cloudSecondSlab(args);
    }
    float tEntry;
    float tExit;
    // The far crossing always lies behind the near one, so it only counts where there is no near one.
    if ((cloudSlabSpan(direction, planetCenterKm, args.planetRadius, slab.altitudeKm, slab.thicknessKm, 0, tEntry, tExit)
         || cloudSlabSpan(direction, planetCenterKm, args.planetRadius, slab.altitudeKm, slab.thicknessKm, 1, tEntry, tExit))
        && tEntry < tSurfaceKm * 1.01f + 0.01f) {
      return true;
    }
  }
  return false;
}

// Projects `worldPoint` to the previous frame's screen UV, unjittered: the history holds
// pixel-centered values (see the rays above). A lens pixel's point is seen through the previous
// frame's lens in the same slot. Returns false when the projection is invalid, when a lens pixel's
// lens has no history or the previous camera ray misses its eyepiece, and when a pixel outside every
// lens was seen through one of the previous lenses.
bool cloudPreviousScreenUv(CloudViewRay ray, vec3 worldPoint, out vec2 prevUv) {
  prevUv = vec2(-1.0f);
  const vec3 previousCameraPosition = cameraGetPreviousWorldPosition(cloudCamera);
  vec4 prevClip = mul(cloudCamera.prevWorldToProjection, vec4(worldPoint, 1.0f));
  if (ray.lensSlot != kCloudLensNone) {
    if (((cloudLens.historyMask >> ray.lensSlot) & 1u) == 0u) {
      return false;
    }
    const CloudLens previousLens = cloudLens.lenses[CLOUD_MAX_LENSES + ray.lensSlot];
    const vec3 objectiveToPoint = worldPoint - previousLens.objectiveCenter;
    const float objectiveDistance = length(objectiveToPoint);
    vec3 eyeDirection;
    if (!(objectiveDistance > 0.0f)
        || !cloudLensUnmagnify(previousLens, objectiveToPoint / objectiveDistance, eyeDirection)
        || !cloudLensInsideEyepiece(previousLens, previousCameraPosition, eyeDirection,
                                    cloudLensEyepieceDistance(previousLens, previousCameraPosition, eyeDirection))) {
      return false;
    }
    // The previous eye-side direction projects to the pixel the previous camera saw the point at.
    prevClip = mul(cloudCamera.prevWorldToProjection, vec4(eyeDirection, 0.0f));
  } else if (cloudLens.previousLensMask != 0u
             && cloudLensFind(cloudLens.previousLensMask, CLOUD_MAX_LENSES, previousCameraPosition,
                              normalize(worldPoint - previousCameraPosition)) != kCloudLensNone) {
    return false;
  }
  if (!all(isfinite(prevClip)) || prevClip.w <= 1e-6f) {
    return false;
  }
  prevUv = cameraNDCToScreenUV(cloudCamera, prevClip.xy / prevClip.w);
  return true;
}

// One gradient tap of last frame's output at `texel` + `offset`: the texel itself, or with `smooth`
// the mean of it and its two neighbors along `across`.
vec4 cloudHistoryGradientTap(int2 texel, int2 offset, int2 across, bool smooth, int2 maxTexel) {
  const vec4 center = loadPrevCloudRender(clamp(texel + offset, int2(0), maxTexel));
  if (!smooth) {
    return center;
  }
  return (center + loadPrevCloudRender(clamp(texel + offset + across, int2(0), maxTexel))
                 + loadPrevCloudRender(clamp(texel + offset - across, int2(0), maxTexel))) * (1.0f / 3.0f);
}

// Largest local rate of change, per pixel, of last frame's output around `texel`: relative for the
// radiance, absolute for the transmittance.
float cloudHistoryGradient(int2 texel, int2 maxTexel, bool smooth) {
  const vec4 xp = cloudHistoryGradientTap(texel, int2(2, 0), int2(0, 1), smooth, maxTexel);
  const vec4 xm = cloudHistoryGradientTap(texel, int2(-2, 0), int2(0, 1), smooth, maxTexel);
  const vec4 yp = cloudHistoryGradientTap(texel, int2(0, 2), int2(1, 0), smooth, maxTexel);
  const vec4 ym = cloudHistoryGradientTap(texel, int2(0, -2), int2(1, 0), smooth, maxTexel);
  const float lum = 0.25f * (cloudLuminance(xp.rgb) + cloudLuminance(xm.rgb)
                             + cloudLuminance(yp.rgb) + cloudLuminance(ym.rgb));
  const vec2 gLum = vec2(cloudLuminance(xp.rgb) - cloudLuminance(xm.rgb),
                         cloudLuminance(yp.rgb) - cloudLuminance(ym.rgb)) * 0.25f;
  const vec2 gAlpha = vec2(xp.a - xm.a, yp.a - ym.a) * 0.25f;
  return max(length(gLum) / max(lum, 1e-6f), length(gAlpha));
}

struct CloudHistory {
  vec4  color;         // premultiplied radiance, transmittance
  vec4  state;         // .x length in samples, .y fast luminance, .z fast transmittance
  float stillness;     // 1: reprojected texel-exact (nothing moved); 0: resampled
  float lagCapFrames;  // in-cloud motion ambiguity: the longest history, in frames, worth keeping
  float volumetric;    // how much of the ray the cloud fills from near the camera (see below)
  float depthMeanKm;   // the history's mean cloud depth over its cloudy taps, 0 without one
};

// The point a pixel's cloud at `distKm` along `ray` sat at last frame, and its previous screen UV;
// false off the previous screen.
bool cloudHistoryPoint(CloudViewRay ray, float distKm, bool hasCloud, float layer2Share, AtmosphereArgs args,
                       out vec3 worldPoint, out vec2 prevUv) {
  worldPoint = cameraGetWorldPosition(cloudCamera) + ray.worldDirection * numosKmToWorld(distKm, args);
  if (hasCloud) {
    // The wind carried that cloud here; last frame it sat one wind step back.
    worldPoint -= numosKmYUpToWorld(vec3(args.cloudWindStepXKm, 0.0f, args.cloudWindStepZKm), args);
    // A layer 2 following the camera climbed with it: last frame its share sat one step lower.
    if (args.cloudLayer2FollowStepKm != 0.0f) {
      worldPoint -= numosKmYUpToWorld(vec3(0.0f, args.cloudLayer2FollowStepKm * layer2Share, 0.0f), args);
    }
  }
  return cloudPreviousScreenUv(ray, worldPoint, prevUv) && all(prevUv >= vec2(0.0f)) && all(prevUv < vec2(1.0f));
}

// Inside the deck the fresh mean depth is the transmittance-weighted mean of a few jittered marches
// and wobbles by tens of percent from frame to frame, and the reprojection point wobbles with it.
// With screen pass bit 27 (cloudTemporalStableDepth) a volumetric pixel reprojects at the history's
// own mean depth instead (found at the fresh depth's reprojection, blended in log depth by how
// volumetric the ray is), and the resolve writes a temporally filtered mean depth for such pixels,
// so that history depth is itself smooth.
static const uint kCloudStableDepthBit = 0x8000000u;

// The reprojected history of `pixelCoord`, whose center ray is `ray`, false when there is none.
// layer2Share: layer 2's share of this pixel's cloud (g_cloudLayer2Share), whose base may follow the
// camera (args.cloudLayer2FollowStepKm): that share moved with the camera, not with the world.
bool cloudTemporalHistory(uint2 pixelCoord, uint2 outputDim, CloudViewRay ray, vec4 freshDepth,
                          float tSurfaceKm, vec4 freshColor, float freshFlash, float layer2Share,
                          AtmosphereArgs args, out CloudHistory h) {
  h.color = vec4(0.0f, 0.0f, 0.0f, 1.0f);
  h.state = vec4(0.0f);
  h.stillness = 0.0f;
  h.lagCapFrames = kCloudTemporalMaxSamples;
  h.depthMeanKm = 0.0f;
  const bool hasCloud = freshDepth.x >= 0.0f;
  // How much of the ray the cloud fills from near the camera: 0 for a cloud seen from outside (entry
  // at its mean depth), 1 from inside the deck.
  const float volumetric = hasCloud
    ? saturate((freshDepth.y - max(freshDepth.x, 0.0f)) / max(freshDepth.y, 1e-3f)) : 0.0f;
  h.volumetric = volumetric;
  float distKm = hasCloud ? max(freshDepth.y, 1e-3f) : min(tSurfaceKm, kCloudTemporalFarKm);
  vec3 worldPoint;
  vec2 prevUv;
  if (!cloudHistoryPoint(ray, distKm, hasCloud, layer2Share, args, worldPoint, prevUv)) {
    return false;
  }
  if ((args.cloudScreenInterleave & kCloudStableDepthBit) != 0u && volumetric > 0.0f) {
    const int2 guess = clamp(int2(prevUv * vec2(outputDim)), int2(0), int2(outputDim) - 1);
    const vec4 guessDepth = PrevCloudDepth.Load(int3(guess, 0));
    if (guessDepth.x >= 0.0f) {
      const float stableKm = exp(lerp(log(distKm), log(max(guessDepth.y, 1e-3f)), volumetric));
      vec3 stablePoint;
      vec2 stableUv;
      if (cloudHistoryPoint(ray, stableKm, hasCloud, layer2Share, args, stablePoint, stableUv)) {
        distKm = stableKm;
        worldPoint = stablePoint;
        prevUv = stableUv;
      }
    }
  }
  float ambiguityPx = 0.0f;
  if (hasCloud) {
    const vec3 farPoint = cameraGetWorldPosition(cloudCamera)
                        + ray.worldDirection * numosKmToWorld(kCloudTemporalFarKm, args);
    vec2 farUv;
    if (cloudPreviousScreenUv(ray, farPoint, farUv)) {
      ambiguityPx = max(length((prevUv - farUv) * vec2(outputDim)) * volumetric
                        - kCloudTemporalAmbiguityFloorPixels, 0.0f);
    }
  }
  const float prevDistKm = numosWorldToKm(length(worldPoint - cameraGetPreviousWorldPosition(cloudCamera)), args);
  const float moveKm = numosWorldToKm(length(cameraGetWorldPosition(cloudCamera)
                                             - cameraGetPreviousWorldPosition(cloudCamera)), args);
  // A lens divides the angle a pixel spans by its magnification.
  const float pixelRad = 2.0f / max(abs(cloudCamera.viewToProjection[1][1]) * float(outputDim.y) * ray.magnification, 1e-6f);
  const bool currentIsSky = tSurfaceKm >= kNoSurfaceKm;

  vec2 texelF = prevUv * vec2(outputDim) - 0.5f;
  const vec2 nearest = round(texelF);
  const vec2 offTexel = abs(texelF - nearest);
  h.stillness = saturate(1.0f - max(offTexel.x, offTexel.y) / kCloudTemporalStillTexels);
  if (all(offTexel < 0.01f)) {
    texelF = nearest;
  }
  const int2 baseTexel = int2(floor(texelF));
  const vec2 f = texelF - vec2(baseTexel);
  const int2 maxTexel = int2(outputDim) - int2(1);
  const float weights[4] = {
    (1.0f - f.x) * (1.0f - f.y), f.x * (1.0f - f.y),
    (1.0f - f.x) * f.y,          f.x * f.y };
  const int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
  vec4 sum = vec4(0.0f);
  vec4 stateSum = vec4(0.0f);
  float weightSum = 0.0f;
  float logDepthSum = 0.0f;
  float depthWeightSum = 0.0f;
  [unroll]
  for (uint i = 0u; i < 4u; ++i) {
    const int2 texel = clamp(baseTexel + offsets[i], int2(0), maxTexel);
    const vec4 depth = PrevCloudDepth.Load(int3(texel, 0));
    // Same occluding surface (or sky) as before.
    if ((depth.z >= kNoSurfaceKm) != currentIsSky
        || (!currentIsSky && abs(depth.z - tSurfaceKm)
                             > args.cloudReprojectDepthTolerance * max(max(depth.z, tSurfaceKm), 1e-3f))) {
      continue;
    }
    // Same cloud, as far as parallax can tell (see above). Inside the deck there is no one depth to
    // test (the jittered mean wobbles by tens of percent), so the test relaxes as the ray turns
    // volumetric and the lag cap above bounds the motion error instead.
    const float tapDistKm = depth.x >= 0.0f ? max(depth.y, 1e-3f) : kCloudTemporalFarKm;
    if (moveKm * abs(1.0f / tapDistKm - 1.0f / max(prevDistKm, 1e-3f))
        > kCloudTemporalParallaxPixels * pixelRad / max(1.0f - volumetric, 1e-3f)) {
      continue;
    }
    sum += loadPrevCloudRender(texel) * weights[i];
    stateSum += PrevCloudState.Load(int3(texel, 0)) * weights[i];
    weightSum += weights[i];
    if (depth.x >= 0.0f) {
      logDepthSum += log(max(depth.y, 1e-3f)) * weights[i];
      depthWeightSum += weights[i];
    }
  }
  if (weightSum < 0.5f) {
    return false;
  }
  h.depthMeanKm = depthWeightSum > 1e-4f ? exp(logDepthSum / depthWeightSum) : 0.0f;
  h.color = sum / weightSum;
  h.state = stateSum / weightSum;
  // Taps were dropped: the history is partly from elsewhere, so it counts for less.
  h.state.x *= saturate(weightSum);
  // Lightning: the history holds last frame's flash, whose light scales with its envelope e, so
  // the history is brought to this frame's level instead of being dropped (raw noise for the whole
  // flash, day or night) or kept as is (a lagging, clamp-mangled flash). The fresh march gives the
  // flash's share here (freshFlash, g_cloudFlashAccum, of freshColor's luminance). A new flash adds
  // it; a changing one scales the history's flash share by r = e / e_prev, so that share's own error
  // scales with it and stays relative through the decay (adding the change instead would pile each
  // frame's fresh noise onto a fading signal). The flash's end (e = 0, cut at 1e-3 of its peak) is
  // left to the change test. The fast history follows by the same luminance change.
  if (args.lightningEnvelope > 0.0f) {
    const float before = cloudLuminance(h.color.rgb);
    if (args.lightningEnvelopePrevious > 0.0f) {
      const float r = args.lightningEnvelope / args.lightningEnvelopePrevious;
      const float flashThen = freshFlash / r;  // the flash's share as the history saw it
      const float restThen = max(cloudLuminance(freshColor.rgb) - freshFlash, 0.0f);
      const float share = flashThen / max(flashThen + restThen, 1e-30f);
      h.color.rgb *= 1.0f + share * (r - 1.0f);
    } else {
      h.color.rgb += args.lightningColor * freshFlash;
    }
    h.state.y = max(h.state.y + cloudLuminance(h.color.rgb) - before, 0.0f);
  }
  if (ambiguityPx > 0.0f) {
    const bool smooth = (args.cloudScreenInterleave & 0x4000000u) != 0u;
    const float lagPx = clamp(kCloudTemporalLagErrorTolerance
                                / max(cloudHistoryGradient(int2(round(texelF)), maxTexel, smooth), 1e-6f),
                              kCloudTemporalMinLagPixels,
                              smooth ? kCloudTemporalMaxLagPixelsSmooth : kCloudTemporalMaxLagPixels);
    // The exponential weight w = lagPx / (lagPx + ambiguityPx) as a length: 1 / (1 - w) frames, at
    // least the in-cloud floor.
    h.lagCapFrames = max(1.0f + lagPx / ambiguityPx, args.cloudTemporalInCloudMinFrames);
  }
  return true;
}

// The range of the fresh neighbourhood's radiance per unit opacity (the cloud's own brightness,
// premultiplied rgb / opacity), over the samples whose opacity is known (above
// kCloudTemporalMinOpacity). Empty (lo > hi) when none is.
struct CloudOpacityRadianceRange {
  vec3 lo;
  vec3 hi;
};

CloudOpacityRadianceRange cloudOpacityRadianceRangeEmpty() {
  CloudOpacityRadianceRange r;
  r.lo = vec3(3.0e38f);
  r.hi = vec3(-3.0e38f);
  return r;
}

void cloudOpacityRadianceRangeAdd(inout CloudOpacityRadianceRange r, vec4 v) {
  const float opacity = 1.0f - v.a;
  if (opacity > kCloudTemporalMinOpacity) {
    const vec3 perOpacity = v.rgb / opacity;
    r.lo = min(r.lo, perOpacity);
    r.hi = max(r.hi, perOpacity);
  }
}

// Split clip of a history value toward the fresh neighbourhood (its mean and standard deviation, and
// the range of its radiance per unit opacity), applied only where the change test found the history
// out of date. Cloud that moved or changed shows in the opacity, so the history's transmittance is
// clipped to the fresh box and its premultiplied radiance follows by the same opacity ratio. That
// rescale keeps the history's radiance per unit opacity, which is only as good as the opacity it was
// divided by: a thin edge texel (opacity a few percent) carries a noisy, often bright one, and scaled
// up to thick cloud's opacity it makes pixels brighter than both the cloud and the sky behind it (a
// speckled light rim around clouds under a low sun). So the rescaled history's radiance per unit
// opacity is kept inside the fresh samples' range: the rescale may thicken or thin the cloud, never
// invent a brightness none of them has. The premultiplied radiance itself only gets a wide box: under
// a grazing sun the light lottery is strongly right-skewed, a few samples mostly miss the bright ones,
// and a tight box would drag the history to the median, below the mean.
vec4 cloudTemporalClip(vec4 history, vec4 mean, vec4 sigma, CloudOpacityRadianceRange range) {
  vec4 clipped = history;
  clipped.a = clamp(history.a, mean.a - kCloudTemporalClipSigma * sigma.a,
                    mean.a + kCloudTemporalClipSigma * sigma.a);
  const float historyOpacity = 1.0f - history.a;
  const bool opacityKnown = historyOpacity > kCloudTemporalMinOpacity;
  if (opacityKnown) {
    clipped.rgb *= (1.0f - clipped.a) / historyOpacity;
  }
  // Without cloud in the history there is no radiance to rescale: clip it like the opacity.
  const float rgbSigmas = opacityKnown ? kCloudTemporalRadianceClipSigma : kCloudTemporalClipSigma;
  clipped.rgb = clamp(clipped.rgb, mean.rgb - rgbSigmas * sigma.rgb, mean.rgb + rgbSigmas * sigma.rgb);
  // Last, so neither the rescale nor the box above can leave it.
  if (opacityKnown && all(range.lo <= range.hi)) {
    const float clippedOpacity = 1.0f - clipped.a;
    clipped.rgb = clamp(clipped.rgb, range.lo * clippedOpacity, range.hi * clippedOpacity);
  }
  return clipped;
}

// Cell march. One pixel of every 2x2 (or 4x4) cell is marched per frame, cycling through the cell,
// so the march costs a quarter (or a sixteenth). The marched samples form a lattice of spacing 2 (4),
// shifted by the frame's phase. Each pixel gathers the samples of the 3x3 cells around its own that
// see its surface (sky, or a surface at about the same distance) into a CloudNeighbourhood: its own
// march when it is the cell's pixel this frame, the bilinear interpolation of the lattice at the
// pixel (the four samples around it, weighted by their actual distance; never the nearest copied),
// a wide Gaussian for a pixel without history, and the moments for the change test. The full-rate
// path is the same with a lattice of spacing 1 and every pixel its own sample.

uint2 cloudQuarterPhase(uint frameIdx) {
  const uint i = frameIdx & 3u;
  return uint2(i == 1u || i == 2u ? 1u : 0u, i == 1u || i == 3u ? 1u : 0u);
}

// The sixteenth march's pixel within its 4x4 cell on frame i: the 4x4 Bayer order, so any run of
// frames is spread over the cell rather than sweeping along it.
uint2 cloudSixteenthPhase(uint frameIdx) {
  static const uint kBayerInverse[16] = { 0u, 10u, 2u, 8u, 5u, 15u, 7u, 13u, 1u, 11u, 3u, 9u, 4u, 14u, 6u, 12u };
  const uint p = kBayerInverse[frameIdx & 15u];
  return uint2(p & 3u, p >> 2u);
}

#if CLOUD_SCREEN_HALF
// The half march's cells are 2x1 pixels. On frame f the cell at (x, y) marches its pixel
// (2x + ((y + f) & 1), y): each frame's samples form a checkerboard, every pixel is marched every 2nd
// frame (its own count is f >> 1), and the lattice is a square one of spacing sqrt 2 turned by 45
// degrees, so a pixel not marched this frame has a marched pixel on each of its four edges.
static const int2 kCloudHalfCell = int2(2, 1);
static const float kCloudHalfSpacing = 1.41421356f;
int2 cloudHalfFreshPixel(int2 cell, uint frameIdx) {
  return int2(cell.x * 2 + int((uint(cell.y) + frameIdx) & 1u), cell.y);
}
#endif

// Whether a neighbour's fresh sample (`freshColor`, `freshDepth`, its surface at freshDepth.z) can
// stand in for a pixel whose surface is `tSurfaceKm`: the same surface (sky, or about the same
// distance), or two surfaces the cloud cannot tell apart - both in front of where the neighbour
// found cloud, or both behind cloud its ray had already made opaque. The last two keep far ground
// near the horizon, whose distance changes fast across pixels, from falling back to raw marches.
bool cloudSameSurface(float tSurfaceKm, vec4 freshColor, vec4 freshDepth, AtmosphereArgs args) {
  const float tFresh = freshDepth.z;
  const bool skyA = tSurfaceKm >= kNoSurfaceKm;
  const bool skyB = tFresh >= kNoSurfaceKm;
  if (skyA == skyB && (skyA || abs(tSurfaceKm - tFresh)
                                 <= args.cloudReprojectDepthTolerance * max(max(tSurfaceKm, tFresh), 1e-3f))) {
    return true;
  }
  const float nearKm = min(tSurfaceKm, tFresh);
  const float farKm = max(tSurfaceKm, tFresh);
  const bool cloudless = freshDepth.x < 0.0f;
  if (!skyA && !skyB && cloudless) {
    return true;  // neither ray met cloud before its surface
  }
  if (!cloudless && farKm < freshDepth.x) {
    return true;  // both surfaces in front of the cloud
  }
  // Both behind cloud the neighbour's ray made (nearly) opaque well before the nearer surface.
  return !cloudless && freshColor.a < 0.02f && nearKm > 2.0f * freshDepth.y;
}

struct CloudNeighbourhood {
  vec4  own;           // this pixel's own march this frame (hasOwn)
  float ownFlash;
  float ownLayer2;
  bool  hasOwn;
  vec4  interp;        // bilinear interpolation of the sample lattice
  vec2  interpDepth;   // cloud entry / mean depth, over its cloudy samples
  float interpWeight;
  float interpCloudy;
  float interpFlash;
  float interpLayer2;
  vec4  wide;          // Gaussian, sigma one lattice spacing: the fill for a short history
  vec2  wideDepth;
  float wideWeight;
  float wideCloudy;
  float wideFlash;
  float wideLayer2;
  vec4  m1;            // moments of the samples (unweighted), for the change test and the clip
  vec4  m2;
  float count;
  CloudOpacityRadianceRange range;
};

CloudNeighbourhood cloudNeighbourhoodEmpty() {
  CloudNeighbourhood nb;
  nb.own = vec4(0.0f, 0.0f, 0.0f, 1.0f);
  nb.ownFlash = 0.0f;
  nb.ownLayer2 = 0.0f;
  nb.hasOwn = false;
  nb.interp = vec4(0.0f);
  nb.interpDepth = vec2(0.0f);
  nb.interpWeight = 0.0f;
  nb.interpCloudy = 0.0f;
  nb.interpFlash = 0.0f;
  nb.interpLayer2 = 0.0f;
  nb.wide = vec4(0.0f);
  nb.wideDepth = vec2(0.0f);
  nb.wideWeight = 0.0f;
  nb.wideCloudy = 0.0f;
  nb.wideFlash = 0.0f;
  nb.wideLayer2 = 0.0f;
  nb.m1 = vec4(0.0f);
  nb.m2 = vec4(0.0f);
  nb.count = 0.0f;
  nb.range = cloudOpacityRadianceRangeEmpty();
  return nb;
}

// One fresh sample that sees the pixel's surface, `offset` pixels from the pixel (sample position -
// pixel position), on a lattice of spacing `spacing` (1, 2 or 4).
void cloudNeighbourhoodAdd(inout CloudNeighbourhood nb, vec4 v, vec4 d, float flash, float layer2, vec2 offset,
                           float spacing) {
  if (all(offset == vec2(0.0f))) {
    nb.own = v;
    nb.ownFlash = flash;
    nb.ownLayer2 = layer2;
    nb.hasOwn = true;
  }
#if CLOUD_SCREEN_HALF
  // The checkerboard is a square lattice turned by 45 degrees: the tent runs along its axes (x + y,
  // x - y), on which neighbouring samples lie 2 apart. A pixel not marched this frame takes its four
  // edge neighbours a quarter each (the bilinear interpolation on that lattice); a marched pixel, its
  // own march alone.
  const vec2 tent = max(1.0f - abs(vec2(offset.x + offset.y, offset.x - offset.y)) * 0.5f, vec2(0.0f));
#else
  const vec2 tent = max(1.0f - abs(offset) / spacing, vec2(0.0f));
#endif
  const float wi = tent.x * tent.y;
  const float ww = exp(-dot(offset, offset) * (0.5f / (spacing * spacing)));
  nb.interp += wi * v;
  nb.interpWeight += wi;
  nb.interpFlash += wi * flash;
  nb.interpLayer2 += wi * layer2;
  nb.wide += ww * v;
  nb.wideWeight += ww;
  nb.wideFlash += ww * flash;
  nb.wideLayer2 += ww * layer2;
  if (d.x >= 0.0f) {
    nb.interpDepth += wi * d.xy;
    nb.interpCloudy += wi;
    nb.wideDepth += ww * d.xy;
    nb.wideCloudy += ww;
  }
  nb.m1 += v;
  nb.m2 += v * v;
  nb.count += 1.0f;
  cloudOpacityRadianceRangeAdd(nb.range, v);
}

struct CloudResolved {
  vec4 color;  // -> cloudRenderOutput
  vec4 depth;  // -> cloudDepthOutput
  vec4 state;  // -> cloudStateOutput
};

// A pixel's output from its neighbourhood and its history. `spacing`: the sample lattice's (1 at full
// rate). `marchSamples`: the density evaluation count for depth.w. A pixel no sample sees (a
// silhouette) is marched by the caller and its march added to nb. `centerRay`: the ray through the
// pixel's centre (cloudViewRay with no offset, through the pixel's lens).
CloudResolved cloudResolvePixel(uint2 pixelCoord, uint2 outputDim, float tSurfaceKm, CloudNeighbourhood nb,
                                float spacing, float marchSamples, CloudViewRay centerRay, AtmosphereArgs args) {
  const bool hasInterp = nb.interpWeight > 1e-4f;
  const vec4 wideColor = nb.wideWeight > 1e-4f ? nb.wide / nb.wideWeight : nb.interp / nb.interpWeight;
  const vec4 interpColor = hasInterp ? nb.interp / nb.interpWeight : wideColor;
  const float flash = hasInterp ? nb.interpFlash / nb.interpWeight : nb.wideFlash / nb.wideWeight;
  const float layer2 = hasInterp ? nb.interpLayer2 / nb.interpWeight : nb.wideLayer2 / nb.wideWeight;
  // A pixel's best single value this frame: its own march, else the lattice interpolated at it.
  const vec4 best = nb.hasOwn ? nb.own : interpColor;

  CloudResolved r;
  r.depth = vec4(-1.0f, 0.0f, tSurfaceKm, max(marchSamples, 0.0f));
  if (hasInterp ? nb.interpCloudy > 1e-6f : nb.wideCloudy > 1e-6f) {
    r.depth.xy = hasInterp ? nb.interpDepth / nb.interpCloudy : nb.wideDepth / nb.wideCloudy;
  }

  const bool filterOn = args.cloudTemporalHistoryWeight > 0.0f;
  const bool historyValid = filterOn && (args.cloudScreenInterleave & 0x20000u) != 0u;
  CloudHistory h;
  if (historyValid && cloudTemporalHistory(pixelCoord, outputDim, centerRay,
                                           r.depth, tSurfaceKm, interpColor, flash, layer2, args, h)) {
    // Effective samples a frame while resampling: the pixel's own march once per cell area, the
    // interpolated value on the other frames.
    const float cellArea = spacing * spacing;
    const float samplesPerFrame = (1.0f + (cellArea - 1.0f) * kCloudInterpolatedMovingWeight) / cellArea;
    const float movingCap = max(samplesPerFrame / max(1.0f - args.cloudTemporalHistoryWeight, 1e-3f), 1.0f);
    const float cap = min(lerp(movingCap, max(args.cloudTemporalStillSamples, movingCap), h.stillness),
                          max(h.lagCapFrames * samplesPerFrame, 1.0f));
    float n = min(max(h.state.x, 0.0f), cap);
    if ((args.cloudScreenInterleave & kCloudWeatherJumpBit) != 0u) {
      n = min(n, kCloudWeatherJumpSamples);
    }
    vec4 history = h.color;
    if (!all(isfinite(history)) || !all(isfinite(h.state.yz)) || !isfinite(n)) {
      n = 0.0f;
      history = vec4(0.0f, 0.0f, 0.0f, 1.0f);
      h.state = vec4(0.0f, cloudLuminance(wideColor.rgb), wideColor.a, 0.0f);
    }

    // Change test: the long and the fast history average the same values, so beyond their noise
    // they disagree only where the content changed.
    if (nb.count >= 2.0f && n >= 1.0f) {
      const vec4 mean = nb.m1 / nb.count;
      const vec4 sigma = sqrt(max(nb.m2 / nb.count - mean * mean, vec4(0.0f)));
      const float spread = sqrt(1.0f / min(n, kCloudTemporalFastSamples) + 1.0f / n);
      const float slowLum = cloudLuminance(history.rgb);
      const float tolLum = kCloudTemporalChangeSigmas * cloudLuminance(sigma.rgb) * spread
                         + kCloudTemporalChangeRelative * max(slowLum, h.state.y) + 1e-6f;
      const float tolAlpha = kCloudTemporalChangeSigmas * sigma.a * spread + kCloudTemporalChangeOpacity;
      const float excessLum = abs(slowLum - h.state.y) / tolLum;
      const float excessAlpha = abs(history.a - h.state.z) / tolAlpha;
      // A change of the cloud itself shows in its opacity: shorten the history and clip it toward the
      // fresh neighbourhood (cloudTemporalClip: the opacity, the radiance rescaled with it, kept inside
      // the fresh radiance-per-opacity range).
      if (excessAlpha > 1.0f) {
        n /= excessAlpha * excessAlpha;
        history = lerp(history, cloudTemporalClip(history, mean, sigma, nb.range), saturate(excessAlpha - 1.0f));
      }
      // A disagreement in brightness alone is a lighting change - or, where the light lottery is heavily
      // right-skewed (the forward-scattering lobe around the sun behind a thin sheet), one rare bright
      // sample the few fresh neighbours never saw. Clipping to those neighbours there drags the history to
      // their median, below the mean: a dark disc around the sun. So brightness only shortens the history
      // - at most halving it per frame, which a real lighting change still follows within a few frames -
      // and never clips it: unbiased either way.
      if (excessLum > 1.0f) {
        n = max(n / (excessLum * excessLum), 0.5f * n);
      }
    }

    // This frame's value and its weight. A short history takes the wide fill, handing over to the
    // pixel's own value as it grows; the interpolated value of a pixel not marched this frame counts
    // only while the history is resampled, or while it is shorter than one sample.
    const float fill = saturate(n / kCloudTemporalFillSamples);
    const vec4 fresh = lerp(wideColor, best, fill);
    const bool weatherJump = (args.cloudScreenInterleave & kCloudWeatherJumpBit) != 0u;
    const float c = nb.hasOwn || weatherJump
                  ? 1.0f : max(kCloudInterpolatedMovingWeight * (1.0f - h.stillness), saturate(1.0f - n));
    const float total = n + c;
    r.color = total > 1e-6f ? (history * n + fresh * c) / total : fresh;
    const float fastN = min(n, kCloudTemporalFastSamples);
    const vec2 fastIn = vec2(cloudLuminance(fresh.rgb), fresh.a);
    const vec2 fast = fastN + c > 1e-6f ? (h.state.yz * fastN + fastIn * c) / (fastN + c) : fastIn;
    r.state = vec4(min(total, kCloudTemporalMaxSamples), fast, 0.0f);
    // The volumetric pixel's mean depth, filtered with the history (in log depth), for a steady
    // reprojection next frame (kCloudStableDepthBit).
    if ((args.cloudScreenInterleave & kCloudStableDepthBit) != 0u && r.depth.x >= 0.0f && h.depthMeanKm > 0.0f
        && total > 1e-6f) {
      const float keep = h.volumetric * n / total;
      r.depth.y = max(exp(lerp(log(max(r.depth.y, 1e-3f)), log(h.depthMeanKm), keep)), r.depth.x);
    }
  } else {
    // No history: the filter off gives the raw march; otherwise the wide fill (a blur, not sparkle),
    // which counts as one sample.
    r.color = filterOn ? wideColor : best;
    r.state = vec4(filterOn ? 1.0f : 0.0f, cloudLuminance(r.color.rgb), r.color.a, 0.0f);
  }
  // The spatial denoise (cloud_denoise.comp.slang) works only where the history is short: how short
  // rides in the fraction of depth.w (whose integer part is the density evaluation count), so a
  // still, converged view keeps its detail.
  const float shortHistory = saturate(1.0f - r.state.x / kCloudTemporalShortSamples);
  r.depth.w = floor(r.depth.w) + 0.99f * shortHistory;
  return r;
}

#if CLOUD_SCREEN_REBUILD
// The rebuild pass's lane resolves a 2x2 pixel block, so a group covers 16x16 pixels. Its cells and a
// one-cell apron are loaded once into groupshared memory: up to 10x10 cells of 2x2 pixels, 6x6 of
// 4x4. Every pixel of a cell gathers the same nine cells.
static const int kCloudRebuildBlock = 2;
static const int kCloudRebuildGroupPixels = CLOUD_GROUP_X * kCloudRebuildBlock;  // kCloudFallbackTilePixels
#if CLOUD_SCREEN_HALF
// The half march's 2x1 cells: 10x18 cells with the apron.
static const int kCloudRebuildRegionX = kCloudRebuildGroupPixels / 2 + 2;
static const int kCloudRebuildRegionY = kCloudRebuildGroupPixels + 2;
groupshared vec4 gs_rebuildColor[kCloudRebuildRegionY][kCloudRebuildRegionX];
groupshared vec4 gs_rebuildDepth[kCloudRebuildRegionY][kCloudRebuildRegionX];
groupshared vec2 gs_rebuildAux[kCloudRebuildRegionY][kCloudRebuildRegionX];
#else
static const int kCloudRebuildRegion = kCloudRebuildGroupPixels / 2 + 2;
groupshared vec4 gs_rebuildColor[kCloudRebuildRegion][kCloudRebuildRegion];
groupshared vec4 gs_rebuildDepth[kCloudRebuildRegion][kCloudRebuildRegion];
groupshared vec2 gs_rebuildAux[kCloudRebuildRegion][kCloudRebuildRegion];
#endif
groupshared uint gs_rebuildAnyMark;
#endif

#if CLOUD_SCREEN_MARCH_ONLY
// The march pass of the cell schedules (CLOUD_SCREEN_MARCH_ONLY), one lane per cell: marches the
// cell's pixel for this frame into the fresh-sample textures. It holds none of the rebuild's gather
// and resolve, so nothing of theirs stays live across the march.
void cloudCellMarchPass(uint3 dispatchId, uint2 outputDim, CloudShadeContext ctx, AtmosphereArgs args) {
#if CLOUD_SCREEN_HALF
  // A pixel's own marches are every 2nd frame.
  const uint ownIndex = args.cloudRenderFrameIdx >> 1u;
  const int2 cellsDim = (int2(outputDim) + kCloudHalfCell - 1) / kCloudHalfCell;
  const int2 cell = int2(dispatchId.xy);
  if (any(cell >= cellsDim)) {
    return;
  }
  const int2 freshPixel = cloudHalfFreshPixel(cell, args.cloudRenderFrameIdx);
#else
  const bool sixteenth = (args.cloudScreenInterleave & 0x80000u) != 0u;
  const int cellSize = sixteenth ? 4 : 2;
  const int2 phase = int2(sixteenth ? cloudSixteenthPhase(args.cloudRenderFrameIdx)
                                    : cloudQuarterPhase(args.cloudRenderFrameIdx));
  // A pixel's own marches are its cell's every 4th (16th) frame: this is the pixel's own count.
  const uint ownIndex = args.cloudRenderFrameIdx >> (sixteenth ? 4u : 2u);
  const int2 cellsDim = (int2(outputDim) + int2(cellSize - 1)) / cellSize;
  const int2 cell = int2(dispatchId.xy);
  if (any(cell >= cellsDim)) {
    return;
  }
  const int2 freshPixel = cell * cellSize + phase;
#endif
  CloudPixelResult fresh;
  fresh.color = vec4(0.0f, 0.0f, 0.0f, 1.0f);
  fresh.depth = vec4(-1.0f, 0.0f, kNoSurfaceKm, -1.0f);  // w < 0: no sample
  float freshFlash = 0.0f;
  float freshLayer2 = 0.0f;
  if (all(freshPixel < int2(outputDim))) {
    // The fresh march sees the pixel through its own sub-pixel offset and walks its own sample
    // sequence.
    const uint2 pixelCoord = uint2(freshPixel);
    const uint lensSlot = cloudLensSlotAtPixel(pixelCoord);
    const CloudViewRay cloudRay = cloudViewRay(pixelCoord, outputDim, cloudSubpixelOffset(pixelCoord, ownIndex),
                                               lensSlot, args);
    const float tSurfaceKm = cloudSurfaceDistanceKm(pixelCoord, cloudRay, args);
    const vec3 viewDirYUp = worldToAtmosphereYUp(cloudRay.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0);
    fresh = marchCloudPixel(pixelCoord, viewDirYUp, tSurfaceKm, ownIndex, ctx, args);
    freshFlash = g_cloudFlashAccum;
    freshLayer2 = g_cloudLayer2Share;
  }
  cloudFreshColor[uint2(cell)] = fresh.color;
  cloudFreshDepth[uint2(cell)] = fresh.depth;
  cloudFreshAux[uint2(cell)] = vec2(freshFlash, freshLayer2);
}
#endif

#if CLOUD_SCREEN_FALLBACK
// The fallback pass of the cell schedules (CLOUD_SCREEN_FALLBACK), one lane per pixel, after the
// rebuild pass. The rebuild pass holds no march: it marks a pixel no fresh sample sees (a silhouette)
// with state .w = 2, and this pass marches and resolves it. Such a pixel's neighborhood is its own
// march alone, so the result is the one a march inside the rebuild would give. A group without a
// marked pixel exits after reading the rebuild's tile flag or the state, so only the few groups
// that march pay for the march's registers.
groupshared uint gs_cloudFallbackAny;

void cloudFallbackPass(uint3 dispatchId, uint3 groupThreadId, uint2 outputDim, AtmosphereArgs args) {
  // A group in a tile the rebuild marked nothing in exits after one read, the same for every lane.
  if (cloudFallbackTiles[(dispatchId.xy - groupThreadId.xy) / uint(kCloudFallbackTilePixels)] == 0u) {
    return;
  }
  const uint lane = groupThreadId.y * CLOUD_GROUP_X + groupThreadId.x;
  const uint2 pixelCoord = dispatchId.xy;
  const bool marked = all(pixelCoord < outputDim) && cloudStateOutput[pixelCoord].w > 1.5f;
  if (lane == 0u) {
    gs_cloudFallbackAny = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (marked) {
    InterlockedOr(gs_cloudFallbackAny, 1u);
  }
  GroupMemoryBarrierWithGroupSync();
  if (gs_cloudFallbackAny == 0u) {
    return;
  }
  // The sky ring is sampled once per group (buildCloudShadeContextGroup); every lane gets here.
  CloudShadeContext ctx = buildCloudShadeContextGroup(args, lane);
  if (!marked) {
    return;
  }
#if CLOUD_SCREEN_HALF
  const float spacing = kCloudHalfSpacing;
#else
  const int cellSize = (args.cloudScreenInterleave & 0x80000u) != 0u ? 4 : 2;
#endif
  const uint lensSlot = cloudLensSlotAtPixel(pixelCoord);
  const CloudViewRay centerRay = cloudViewRay(pixelCoord, outputDim, vec2(0.0f), lensSlot, args);
  const float tSurfaceKm = cloudSurfaceDistanceKm(pixelCoord, centerRay, args);
  // A silhouette march walks the frame's sample sequence.
  const uint marchIndex = args.cloudRenderFrameIdx;
  const CloudViewRay cloudRay = cloudViewRay(pixelCoord, outputDim, cloudSubpixelOffset(pixelCoord, marchIndex),
                                             lensSlot, args);
  const vec3 viewDirYUp = worldToAtmosphereYUp(cloudRay.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0);
  const CloudPixelResult marched = marchCloudPixel(pixelCoord, viewDirYUp, tSurfaceKm, marchIndex, ctx, args);
  CloudNeighbourhood nb = cloudNeighbourhoodEmpty();
#if CLOUD_SCREEN_HALF
  cloudNeighbourhoodAdd(nb, marched.color, marched.depth, g_cloudFlashAccum, g_cloudLayer2Share, vec2(0.0f),
                        spacing);
  const CloudResolved r = cloudResolvePixel(pixelCoord, outputDim, tSurfaceKm, nb, spacing,
                                            marched.depth.w, centerRay, args);
#else
  cloudNeighbourhoodAdd(nb, marched.color, marched.depth, g_cloudFlashAccum, g_cloudLayer2Share, vec2(0.0f),
                        float(cellSize));
  const CloudResolved r = cloudResolvePixel(pixelCoord, outputDim, tSurfaceKm, nb, float(cellSize),
                                            marched.depth.w, centerRay, args);
#endif
  cloudRenderOutput[pixelCoord] = r.color;
  cloudDepthOutput[pixelCoord] = r.depth;
  cloudStateOutput[pixelCoord] = r.state;
}
#endif

#if CLOUD_SCREEN_TILES
// The tile pass (rtx.atmosphere.cloudSkipUnseenTiles), before the cell march: one group per tile of 16x16 pixels, one
// lane per 2x2. It counts the frames in a row in which every pixel of the tile shows a surface in front of the clouds,
// from this frame's depth, so a tile the sky comes back to is marched in that same frame.
groupshared uint gs_tileOpen;       // a pixel shows the sky, or a cloud can lie in front of its surface
groupshared uint gs_tileFarthest;   // the farthest surface along the camera's forward axis (float bits)
groupshared uint gs_tileCosine;     // the smallest cosine of a tile corner's ray to that axis (float bits)

// The distance to the nearest point of a cloud layer: no ray enters a cloud before it.
float cloudClearanceKm(AtmosphereArgs args) {
  const float eyeKm = args.cameraWorldPosYUpKm.y;
  const CloudSlab primary = cloudPrimarySlab(args);
  float clearance = max(primary.altitudeKm - eyeKm, eyeKm - (primary.altitudeKm + primary.thicknessKm));
  if (args.cloudLayer2Enable != 0u) {
    const CloudSlab second = cloudSecondSlab(args);
    clearance = min(clearance, max(second.altitudeKm - eyeKm, eyeKm - (second.altitudeKm + second.thicknessKm)));
  }
  return max(clearance, 0.0f);
}

void cloudTilePass(uint3 dispatchId, uint3 groupThreadId, uint2 outputDim, AtmosphereArgs args) {
  const uint lane = groupThreadId.y * CLOUD_GROUP_X + groupThreadId.x;
  const uint2 tile = (dispatchId.xy - groupThreadId.xy) * 2u / kCloudScreenTilePixels;
  if (lane == 0u) {
    // From above a cloud sheet, the sheet can lie in front of any surface (cloud_cirrus_composite). A tile the image's
    // edge cuts stays open too: which of its cells hold a sample changes with the march's phase.
    const float eyeKm = args.cameraWorldPosYUpKm.y;
    const bool aboveSheet = eyeKm >= args.cloudCirrusAltitude
                         || (args.cloudAltocumulusEnable != 0u && eyeKm >= args.cloudAltocumulusAltitude);
    gs_tileOpen = aboveSheet || any((tile + 1u) * kCloudScreenTilePixels > outputDim) ? 1u : 0u;
    gs_tileFarthest = 0u;
    gs_tileCosine = asuint(1.0f);
  }
  GroupMemoryBarrierWithGroupSync();
  float farthest = 0.0f;
  bool open = false;
  for (uint sub = 0u; sub < 4u; ++sub) {
    const uint2 pixelCoord = dispatchId.xy * 2u + uint2(sub & 1u, sub >> 1u);
    if (all(pixelCoord < outputDim)) {
      const float linearViewZ = PrimaryLinearViewZ[pixelCoord];
      if (linearViewZ < args.cloudMissLinearViewZ) {
        farthest = max(farthest, abs(linearViewZ));
      } else {
        open = true;
      }
    }
  }
  if (open) {
    InterlockedOr(gs_tileOpen, 1u);
  }
  InterlockedMax(gs_tileFarthest, asuint(farthest));
  if (lane < 4u) {
    // A ray's length over its depth is convex across the screen, so over the tile it is largest at a corner.
    const vec2 corner = vec2((tile + uint2(lane & 1u, lane >> 1u)) * kCloudScreenTilePixels);
    const vec3 cornerRay = cameraScreenUVToDirection(cloudCamera, corner / vec2(outputDim), false).viewDirection;
    InterlockedMin(gs_tileCosine, asuint(max(abs(cornerRay.z), 1e-3f)));
  }
  GroupMemoryBarrierWithGroupSync();
  // Most tiles over nearby ground and every tile of a room need no test of their own rays. The margins are wider than
  // cloudReachable's.
  const float farthestKm = numosWorldToKm(asfloat(gs_tileFarthest) / asfloat(gs_tileCosine), args);
  if (gs_tileOpen == 0u && !(farthestKm * 1.02f + 0.02f <= cloudClearanceKm(args))) {
    bool reachable = false;
    for (uint sub = 0u; sub < 4u && !reachable; ++sub) {
      const uint2 pixelCoord = dispatchId.xy * 2u + uint2(sub & 1u, sub >> 1u);
      const CloudViewRay ray = cloudViewRay(pixelCoord, outputDim, vec2(0.0f), cloudLensSlotAtPixel(pixelCoord), args);
      reachable = cloudReachable(ray, cloudSurfaceDistanceKm(pixelCoord, ray, args), args);
    }
    if (reachable) {
      InterlockedOr(gs_tileOpen, 1u);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0u) {
    const uint before = (args.cloudScreenInterleave & kCloudScreenTilesRestartBit) != 0u ? 0u : cloudScreenTiles[tile];
    cloudScreenTiles[tile] = gs_tileOpen == 0u ? min(before + 1u, kCloudScreenTileIdle) : 0u;
  }
}
#endif

#if CLOUD_SCREEN_MARCH_ONLY || CLOUD_SCREEN_REBUILD
// Whether every tile under the group's pixels is idle: its targets already hold what the group would write.
bool cloudGroupIdle(uint2 originPixel, uint2 groupPixels, uint2 outputDim, AtmosphereArgs args) {
  if ((args.cloudScreenInterleave & kCloudScreenTilesBit) == 0u) {
    return false;
  }
  const uint2 tile0 = originPixel / kCloudScreenTilePixels;
  const uint2 tile1 = min(originPixel + groupPixels - 1u, outputDim - 1u) / kCloudScreenTilePixels;
  for (uint y = tile0.y; y <= tile1.y; ++y) {
    for (uint x = tile0.x; x <= tile1.x; ++x) {
      if (cloudScreenTiles[uint2(x, y)] < kCloudScreenTileIdle) {
        return false;
      }
    }
  }
  return true;
}
#endif

#if CLOUD_SCREEN_MARCH_ONLY
// Writes the samples of a group's cells empty and returns true when none of their pixels can see cloud.
bool cloudCellMarchOutOfReach(uint3 dispatchId, uint3 groupThreadId, uint2 outputDim, AtmosphereArgs args) {
  // The same cell and pixel as cloudCellMarchPass.
#if CLOUD_SCREEN_HALF
  const uint2 cellSize = uint2(kCloudHalfCell);
  const uint2 pixelCoord = uint2(cloudHalfFreshPixel(int2(dispatchId.xy), args.cloudRenderFrameIdx));
#else
  const bool sixteenth = (args.cloudScreenInterleave & 0x80000u) != 0u;
  const uint2 cellSize = uint2(sixteenth ? 4u : 2u);
  const uint2 pixelCoord = dispatchId.xy * cellSize + (sixteenth ? cloudSixteenthPhase(args.cloudRenderFrameIdx)
                                                                 : cloudQuarterPhase(args.cloudRenderFrameIdx));
#endif
  if (all(groupThreadId.xy == uint2(0u))) {
    gs_cloudWithinReach = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  const bool inBounds = all(pixelCoord < outputDim);
  float surfaceKm = kNoSurfaceKm;
  if (inBounds) {
    const CloudViewRay ray = cloudViewRay(pixelCoord, outputDim, vec2(0.0f), cloudLensSlotAtPixel(pixelCoord), args);
    surfaceKm = cloudSurfaceDistanceKm(pixelCoord, ray, args);
    if (cloudReachable(ray, surfaceKm, args)) {
      InterlockedOr(gs_cloudWithinReach, 1u);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (gs_cloudWithinReach != 0u) {
    return false;
  }
  if (all(dispatchId.xy < (outputDim + cellSize - 1u) / cellSize)) {
    cloudFreshColor[dispatchId.xy] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
    // w < 0: no sample, for a cell whose pixel lies outside the image.
    cloudFreshDepth[dispatchId.xy] = vec4(-1.0f, 0.0f, surfaceKm, inBounds ? 0.0f : -1.0f);
    cloudFreshAux[dispatchId.xy] = vec2(0.0f);
  }
  return true;
}
#endif

#if CLOUD_SCREEN_REBUILD
// Writes the group's pixels empty and returns true when none of them can see cloud.
// The values are those of the empty-pixel skip: the history length carries over and the pixel is flagged empty.
bool cloudRebuildOutOfReach(uint3 dispatchId, uint3 groupThreadId, uint2 outputDim, AtmosphereArgs args) {
  if (all(groupThreadId.xy == uint2(0u))) {
    gs_cloudWithinReach = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  float surfaceKm[4];
  bool reachable = false;
  for (uint sub = 0u; sub < 4u; ++sub) {
    const uint2 pixelCoord = dispatchId.xy * 2u + uint2(sub & 1u, sub >> 1u);
    surfaceKm[sub] = 0.0f;
    if (all(pixelCoord < outputDim) && !reachable) {
      const CloudViewRay ray = cloudViewRay(pixelCoord, outputDim, vec2(0.0f), cloudLensSlotAtPixel(pixelCoord), args);
      surfaceKm[sub] = cloudSurfaceDistanceKm(pixelCoord, ray, args);
      reachable = cloudReachable(ray, surfaceKm[sub], args);
    }
  }
  if (reachable) {
    InterlockedOr(gs_cloudWithinReach, 1u);
  }
  GroupMemoryBarrierWithGroupSync();
  if (gs_cloudWithinReach != 0u) {
    return false;
  }
  const bool historyValid = (args.cloudScreenInterleave & 0x20000u) != 0u;
  for (uint sub = 0u; sub < 4u; ++sub) {
    const uint2 pixelCoord = dispatchId.xy * 2u + uint2(sub & 1u, sub >> 1u);
    if (all(pixelCoord < outputDim)) {
      const float historyLength = historyValid ? PrevCloudState.Load(int3(pixelCoord, 0)).x : 0.0f;
      cloudRenderOutput[pixelCoord] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
      cloudDepthOutput[pixelCoord] = vec4(-1.0f, 0.0f, surfaceKm[sub], 0.0f);
      cloudStateOutput[pixelCoord] = vec4(historyLength, 0.0f, 1.0f, 1.0f);
    }
  }
  if (all(groupThreadId.xy == uint2(0u))) {
    cloudFallbackTiles[dispatchId.xy * uint(kCloudRebuildBlock) / uint(kCloudFallbackTilePixels)] = 0u;
  }
  return true;
}
#endif

[shader("compute")]
[numthreads(CLOUD_GROUP_X, CLOUD_GROUP_Y, 1)]
void main(uint3 dispatchId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID) {
  uint2 outputDim;
  cloudRenderOutput.GetDimensions(outputDim.x, outputDim.y);

  AtmosphereArgs args = atmosphereArgs;

#if CLOUD_SCREEN_TILES
  cloudTilePass(dispatchId, groupThreadId, outputDim, args);
  return;
#endif

#if CLOUD_SCREEN_FALLBACK
  cloudFallbackPass(dispatchId, groupThreadId, outputDim, args);
  return;
#endif

  const uint period = 1u;
  const uint2 cellDim = uint2(1u, 1u);
  // Each lane owns a whole cell so skipped marches save work across the warp.
  const uint2 cellOrigin = dispatchId.xy * cellDim;
  const bool cellInBounds = all(cellOrigin < outputDim);

  // Clear sky: full transmittance, zero radiance. The effective coverage is the larger of the two
  // layers' means, so a sky with only layer 2 still marches.
  float effectiveCoverageMean = args.cloudCoverageMean;
  if (args.cloudLayer2Enable != 0u) {
    effectiveCoverageMean = max(effectiveCoverageMean, args.cloudLayer2CoverageMean);
  }
  if (args.cloudEnabled < 0.5f || effectiveCoverageMean < 0.01f || args.cloudViewSamples == 0u) {
    // Clear every pixel this lane owns: the cell marches dispatch one lane per cell, so clearing only
    // the cell's first pixel would leave the rest of the image stale.
    const bool quarterCells = period == 1u && (args.cloudScreenInterleave & 0x40000u) != 0u;
    const uint clearSize = (args.cloudScreenInterleave & 0x80000u) != 0u ? 4u : 2u;
#if CLOUD_SCREEN_HALF && CLOUD_SCREEN_MARCH_ONLY
    const uint2 clearCell = uint2(kCloudHalfCell);  // the half march's march pass: one lane per 2x1 cell
#else
    const uint2 clearCell = quarterCells ? uint2(clearSize, clearSize) : cellDim;
#endif
    for (uint sub = 0u; sub < clearCell.x * clearCell.y; ++sub) {
      const uint2 pixelCoord = dispatchId.xy * clearCell + uint2(sub % clearCell.x, sub / clearCell.x);
      if (any(pixelCoord >= outputDim)) {
        continue;
      }
      cloudRenderOutput[pixelCoord] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
      cloudDepthOutput[pixelCoord] = vec4(-1.0f, 0.0f, kNoSurfaceKm, 0.0f);
      cloudStateOutput[pixelCoord] = vec4(0.0f);
    }
#if CLOUD_SCREEN_REBUILD
    // Nothing is marked: the fallback pass's groups exit on the tile flag instead of the state.
    if (all(groupThreadId.xy == uint2(0u))) {
      cloudFallbackTiles[(dispatchId.xy - groupThreadId.xy) * uint(kCloudRebuildBlock) / uint(kCloudFallbackTilePixels)] = 0u;
    }
#endif
    return;
  }

  // There is no below-horizon early-out. The deck's underside fills every direction down to the true
  // horizon, and a cut at y = 0 would draw a hard line along its far edge. cloudSlabSpan
  // (cloud_march_common.slangh) ends these rays on the planet instead, so the deck stops at the
  // horizon on its own.

#if CLOUD_SCREEN_MARCH_ONLY
  {
#if CLOUD_SCREEN_HALF
    const uint2 marchCell = uint2(kCloudHalfCell);
#else
    const uint2 marchCell = uint2((args.cloudScreenInterleave & 0x80000u) != 0u ? 4u : 2u);
#endif
    if (cloudGroupIdle((dispatchId.xy - groupThreadId.xy) * marchCell, uint2(CLOUD_GROUP_X, CLOUD_GROUP_Y) * marchCell,
                       outputDim, args)) {
      return;
    }
  }
  if (cloudCellMarchOutOfReach(dispatchId, groupThreadId, outputDim, args)) {
    return;
  }
#elif CLOUD_SCREEN_REBUILD
  if (cloudGroupIdle((dispatchId.xy - groupThreadId.xy) * uint(kCloudRebuildBlock), uint2(uint(kCloudRebuildGroupPixels)),
                     outputDim, args)) {
    return;
  }
  if (cloudRebuildOutOfReach(dispatchId, groupThreadId, outputDim, args)) {
    return;
  }
#endif

#if !CLOUD_SCREEN_REBUILD
  // The sky ring is sampled once per group (buildCloudShadeContextGroup); every lane gets here.
  CloudShadeContext ctx = buildCloudShadeContextGroup(args, groupThreadId.y * CLOUD_GROUP_X + groupThreadId.x);
#endif

#if CLOUD_SCREEN_MARCH_ONLY
  cloudCellMarchPass(dispatchId, outputDim, ctx, args);
  return;
#endif

#ifdef CLOUD_TEMPORAL_FILTER
  if (period == 1u) {
    // Three schedules share this code:
    //   * Cell march (bit 18 with bit 19 or bit 21): cells of 4x4 pixels (sixteenth march, bit 19) or
    //     2x2 (split quarter march, bit 21), in three passes. The march pass (CLOUD_SCREEN_MARCH_ONLY,
    //     cloudCellMarchPass, one lane per cell) marches one pixel of every cell, cycling through all of
    //     them, into the fresh-sample buffers. The rebuild pass (CLOUD_SCREEN_REBUILD, one lane per 2x2
    //     pixels) rebuilds every pixel from the fresh samples of the cells around it plus the temporal history, and
    //     marks the pixels no fresh sample sees. It holds no march, so the march's registers do not
    //     limit its occupancy. The fallback pass (CLOUD_SCREEN_FALLBACK) marches the marked pixels.
    //     Separate passes let each pixel see cells outside its workgroup; in one pass every group
    //     would rebuild its tile alone and the tiles would show as blocks. The split quarter march
    //     gathers across tiles, except in its exact mode (bit 23), which keeps to its pixel's
    //     tile of the one-pass quarter schedule and gives that schedule's image.
    //   * Quarter march (bit 18 alone): one 2x2 cell per lane, its group grid shifted every frame
    //     like the full-rate path.
    //   * Full rate: one pixel per lane. The 3x3 neighbourhood stops at the group edge, so the group
    //     grid shifts every frame (the host dispatches one extra group per axis) and its seams
    //     average out instead of showing.
    // The quarter and full-rate schedules share fresh samples through groupshared memory, so every
    // lane reaches their barrier, in bounds or not.
    //
    // Step 0 is the lane's fresh march (not in the rebuild pass); steps 1 to subCount resolve the
    // rebuild pass's 2x2 pixels, the quarter cell's four pixels or the full-rate pixel, marching a pixel
    // no fresh sample sees (a silhouette). Every march goes through the one marchCloudPixel call in
    // the loop, so the shader holds a single copy of the march.
    const bool cellSchedule = (args.cloudScreenInterleave & 0x40000u) != 0u
                           && (args.cloudScreenInterleave & 0x280000u) != 0u;
#if CLOUD_SCREEN_REBUILD
    const bool cellRebuild = true;
#else
    const bool cellRebuild = false;
#endif
    const bool quarter = !cellSchedule && (args.cloudScreenInterleave & 0x40000u) != 0u;
    const bool fullRate = !cellSchedule && !quarter;
    const bool sixteenth = cellSchedule && (args.cloudScreenInterleave & 0x80000u) != 0u;
    // Pixels per cell side: the sample lattice's spacing.
    const int cellSize = sixteenth ? 4 : (fullRate ? 1 : 2);
    const int2 phase = fullRate ? int2(0)
                     : int2(sixteenth ? cloudSixteenthPhase(args.cloudRenderFrameIdx)
                                      : cloudQuarterPhase(args.cloudRenderFrameIdx));
    // A pixel's own marches are its cell's every 4th (16th) frame: this is the pixel's own count.
    const uint ownIndex = fullRate ? args.cloudRenderFrameIdx : args.cloudRenderFrameIdx >> (sixteenth ? 4u : 2u);
#if CLOUD_SCREEN_HALF
    const int2 cellsDim = (int2(outputDim) + kCloudHalfCell - 1) / kCloudHalfCell;
#else
    const int2 cellsDim = (int2(outputDim) + int2(cellSize - 1)) / cellSize;
#endif
    const int2 tileShift = int2((args.cloudRenderFrameIdx * 5u) % uint(CLOUD_GROUP_X),
                                (args.cloudRenderFrameIdx * 3u) % uint(CLOUD_GROUP_Y));
    // This lane's cell (its pixel at full rate).
    const int2 cell = cellSchedule ? int2(dispatchId.xy) : int2(dispatchId.xy) - tileShift;
    if (cellSchedule && !cellRebuild && any(cell >= cellsDim)) {
      return;
    }
    const int2 freshPixel = cell * cellSize + phase;
    const bool freshInBounds = !cellRebuild && all(cell >= int2(0)) && all(freshPixel < int2(outputDim));
    float freshSurfaceKm = kNoSurfaceKm;
    CloudPixelResult fresh;
    fresh.color = vec4(0.0f, 0.0f, 0.0f, 1.0f);
    fresh.depth = vec4(-1.0f, 0.0f, kNoSurfaceKm, -1.0f);  // w < 0: no sample
    float freshFlash = 0.0f;
    float freshLayer2 = 0.0f;

#if CLOUD_SCREEN_REBUILD
    // The group's cells and their apron into groupshared memory. A cell outside the image keeps no
    // value: the gather tests the bounds before it reads.
#if CLOUD_SCREEN_HALF
    const int2 regionOrigin = (int2(dispatchId.xy) - int2(groupThreadId.xy)) * kCloudRebuildBlock / kCloudHalfCell - 1;
    if (all(groupThreadId.xy == uint2(0u))) {
      gs_rebuildAnyMark = 0u;
    }
    for (int i = int(groupThreadId.y * CLOUD_GROUP_X + groupThreadId.x); i < kCloudRebuildRegionX * kCloudRebuildRegionY;
         i += CLOUD_GROUP_X * CLOUD_GROUP_Y) {
      const int2 r = int2(i % kCloudRebuildRegionX, i / kCloudRebuildRegionX);
#else
    const int2 regionOrigin = (int2(dispatchId.xy) - int2(groupThreadId.xy)) * kCloudRebuildBlock / cellSize - 1;
    const int regionSize = kCloudRebuildGroupPixels / cellSize + 2;
    if (all(groupThreadId.xy == uint2(0u))) {
      gs_rebuildAnyMark = 0u;
    }
    for (int i = int(groupThreadId.y * CLOUD_GROUP_X + groupThreadId.x); i < regionSize * regionSize;
         i += CLOUD_GROUP_X * CLOUD_GROUP_Y) {
      const int2 r = int2(i % regionSize, i / regionSize);
#endif
      const int2 c = regionOrigin + r;
      if (all(c >= int2(0)) && all(c < cellsDim)) {
        gs_rebuildColor[r.y][r.x] = cloudFreshColor[uint2(c)];
        gs_rebuildDepth[r.y][r.x] = cloudFreshDepth[uint2(c)];
        gs_rebuildAux[r.y][r.x] = cloudFreshAux[uint2(c)];
      }
    }
    GroupMemoryBarrierWithGroupSync();
#endif

    const uint subCount = quarter || cellRebuild ? 4u : 1u;
    for (uint step = cellRebuild ? 1u : 0u; step <= subCount; ++step) {
      if (step == 1u && !cellSchedule) {
        gs_cloudFresh[groupThreadId.y][groupThreadId.x] = fresh.color;
        gs_cloudFreshDepth[groupThreadId.y][groupThreadId.x] = fresh.depth;
        gs_cloudFreshFlash[groupThreadId.y][groupThreadId.x] = freshFlash;
        gs_cloudFreshLayer2[groupThreadId.y][groupThreadId.x] = freshLayer2;
        GroupMemoryBarrierWithGroupSync();
        if (any(cell < int2(0)) || (fullRate && !freshInBounds)) {
          return;
        }
      }
      const uint sub = step - 1u;
      const int2 subOffset = int2(int(sub & 1u), int(sub >> 1u));
      const int2 q = step == 0u ? freshPixel
                   : (cellRebuild ? int2(dispatchId.xy) * 2 + subOffset
                                  : (quarter ? cell * 2 + subOffset : freshPixel));
      if (step != 0u && any(q >= int2(outputDim))) {
        continue;
      }
      const uint2 pixelCoord = uint2(q);
      const uint lensSlot = cloudLensSlotAtPixel(pixelCoord);
      // The march cell this pixel belongs to (a rebuild lane's 2x2 pixels share one).
#if CLOUD_SCREEN_HALF
      const int2 qCell = q / kCloudHalfCell;
#else
      const int2 qCell = cellRebuild ? q / cellSize : cell;
#endif
      // The fresh march, and at full rate the resolve, see the pixel through its jittered ray; the
      // cell schedules resolve every pixel of a cell through its centre.
      float tSurfaceKm = freshSurfaceKm;
      CloudNeighbourhood nb = cloudNeighbourhoodEmpty();
      bool march = freshInBounds;
      // Whether every fresh sample in reach found no cloud (for the empty-pixel skip below).
      bool freshEmpty = true;
      // The ray through the pixel's centre: the cell schedules' surface distance and the resolve's
      // history reprojection.
      CloudViewRay centerRay;
      // The split quarter march's exact mode (bit 23) gathers only from its pixel's tile of the
      // one-pass schedule. A pixel whose history is short takes the wide fill, and from one tile
      // that is one flat blur per tile, which shows as blocks after a reset. With bit 29 such a pixel
      // gathers across tiles like schedule 1: no history, a weather jump (bit 28), or last frame's
      // length at this pixel under kCloudTemporalFillSamples.
      bool exactTiles = (args.cloudScreenInterleave & 0x800000u) != 0u;
      if (exactTiles && step != 0u && (args.cloudScreenInterleave & 0x20000000u) != 0u) {
        exactTiles = (args.cloudScreenInterleave & 0x20000u) != 0u
                  && (args.cloudScreenInterleave & kCloudWeatherJumpBit) == 0u
                  && PrevCloudState.Load(int3(q, 0)).x >= kCloudTemporalFillSamples;
      }
      if (step != 0u) {
        centerRay = cloudViewRay(pixelCoord, outputDim, vec2(0.0f), lensSlot, args);
        if (!fullRate) {
          tSurfaceKm = cloudSurfaceDistanceKm(pixelCoord, centerRay, args);
        }
        [unroll]
        for (int dy = -1; dy <= 1; ++dy) {
          [unroll]
          for (int dx = -1; dx <= 1; ++dx) {
            // The rebuild pass reads the cells from its group's region, the others their group's
            // fresh samples, both in groupshared memory.
            const int2 c = qCell + int2(dx, dy);
            const int2 g = int2(groupThreadId.xy) + int2(dx, dy);
            vec4 d, v;
            vec2 a;
            if (cellRebuild) {
              if (any(c < int2(0)) || any(c >= cellsDim)) {
                continue;
              }
              // The split quarter march's exact mode (bit 23) keeps to the one-pass quarter
              // schedule's shifted group tiles, so it gives that schedule's image.
              if (exactTiles && any((c + tileShift) / int2(CLOUD_GROUP_X, CLOUD_GROUP_Y)
                                    != (qCell + tileShift) / int2(CLOUD_GROUP_X, CLOUD_GROUP_Y))) {
                continue;
              }
#if CLOUD_SCREEN_REBUILD
              const int2 r = c - regionOrigin;
              d = gs_rebuildDepth[r.y][r.x];
              v = gs_rebuildColor[r.y][r.x];
#endif
            } else {
              if (any(g < int2(0)) || g.x >= CLOUD_GROUP_X || g.y >= CLOUD_GROUP_Y) {
                continue;
              }
              d = gs_cloudFreshDepth[g.y][g.x];
              v = gs_cloudFresh[g.y][g.x];
            }
            if (d.w < 0.0f) {
              continue;
            }
            freshEmpty = freshEmpty && d.x < 0.0f && v.a >= kCloudEmptyTransmittance;
            if (!cloudSameSurface(tSurfaceKm, v, d, args)) {
              continue;
            }
            // A sample seen through another lens, or through none, shows another part of the sky.
#if CLOUD_SCREEN_HALF
            const int2 samplePixel = cloudHalfFreshPixel(c, args.cloudRenderFrameIdx);
            if (cloudLens.lensMask != 0u && cloudLensSlotAtPixel(uint2(samplePixel)) != lensSlot) {
              continue;
            }
#else
            if (cloudLens.lensMask != 0u && cloudLensSlotAtPixel(uint2(c * cellSize + phase)) != lensSlot) {
              continue;
            }
#endif
#if CLOUD_SCREEN_REBUILD
            a = gs_rebuildAux[c.y - regionOrigin.y][c.x - regionOrigin.x];
#else
            a = vec2(gs_cloudFreshFlash[g.y][g.x], gs_cloudFreshLayer2[g.y][g.x]);
#endif
#if CLOUD_SCREEN_HALF
            cloudNeighbourhoodAdd(nb, v, d, a.x, a.y, vec2(samplePixel - q), kCloudHalfSpacing);
#else
            cloudNeighbourhoodAdd(nb, v, d, a.x, a.y, vec2(c * cellSize + phase - q), float(cellSize));
#endif
          }
        }
        // A pixel no fresh sample sees (a silhouette) is marched itself.
        march = nb.interpWeight <= 1e-4f && nb.wideWeight <= 1e-4f;
      }

#if CLOUD_SCREEN_REBUILD
      // The rebuild pass holds no march: the fallback pass marches and resolves this pixel.
      if (march) {
        cloudStateOutput[pixelCoord] = vec4(0.0f, 0.0f, 0.0f, 2.0f);
        InterlockedOr(gs_rebuildAnyMark, 1u);
        continue;
      }
      CloudPixelResult marched;
#else
      CloudPixelResult marched;
      if (march) {
        // The fresh march walks the pixel's own sample sequence; a silhouette march, the frame's.
        const uint marchIndex = step == 0u ? ownIndex : args.cloudRenderFrameIdx;
        const CloudViewRay cloudRay = cloudViewRay(pixelCoord, outputDim, cloudSubpixelOffset(pixelCoord, marchIndex),
                                                   lensSlot, args);
        if (step == 0u) {
          tSurfaceKm = cloudSurfaceDistanceKm(pixelCoord, cloudRay, args);
        }
        const vec3 viewDirYUp = worldToAtmosphereYUp(cloudRay.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0);
        marched = marchCloudPixel(pixelCoord, viewDirYUp, tSurfaceKm, marchIndex, ctx, args);
      }
#endif

      if (step == 0u) {
        if (march) {
          freshSurfaceKm = tSurfaceKm;
          fresh = marched;
          freshFlash = g_cloudFlashAccum;
          freshLayer2 = g_cloudLayer2Share;
        }
        if (cellSchedule) {
          cloudFreshColor[uint2(cell)] = fresh.color;
          cloudFreshDepth[uint2(cell)] = fresh.depth;
          cloudFreshAux[uint2(cell)] = vec2(freshFlash, freshLayer2);
          return;
        }
        continue;
      }

      // .w: the density evaluations of this cell's march, or of the silhouette march.
#if CLOUD_SCREEN_REBUILD
      float marchSamples = gs_rebuildDepth[qCell.y - regionOrigin.y][qCell.x - regionOrigin.x].w;
#else
      float marchSamples = gs_cloudFreshDepth[groupThreadId.y][groupThreadId.x].w;
#endif
      // Empty-pixel skip (screen pass bit 22). It is decided from this frame's fresh samples first:
      // where none in reach met cloud, one fetch of the texel's last state tells whether last frame
      // left it empty with an empty fresh neighbourhood too (state .w = 1). Then the pixel is written
      // empty without the history reprojection and the resolve.
      // After a weather jump the skip and its flags pause, so a pixel the new weather fills is resolved.
      const bool emptySkip = (args.cloudScreenInterleave & 0x400000u) != 0u
                          && (args.cloudScreenInterleave & kCloudWeatherJumpBit) == 0u;
      if (emptySkip && !march && freshEmpty && args.cloudTemporalHistoryWeight > 0.0f
          && (args.cloudScreenInterleave & 0x20000u) != 0u) {
        const vec4 prevState = PrevCloudState.Load(int3(q, 0));
        if (prevState.w == 1.0f) {
          // The history length carries over. An empty pixel has nothing to denoise, so depth.w carries
          // no short-history share and the spatial denoise's group early-out holds.
          cloudRenderOutput[pixelCoord] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
          cloudDepthOutput[pixelCoord] = vec4(-1.0f, 0.0f, tSurfaceKm, floor(max(marchSamples, 0.0f)));
          cloudStateOutput[pixelCoord] = vec4(prevState.x, 0.0f, 1.0f, 1.0f);
          continue;
        }
      }
#if CLOUD_SCREEN_HALF
      // The rebuild pass never marches (a marked pixel went to the fallback pass above).
      CloudResolved r = cloudResolvePixel(pixelCoord, outputDim, tSurfaceKm, nb, kCloudHalfSpacing,
                                          marchSamples, centerRay, args);
#else
      if (march) {
        cloudNeighbourhoodAdd(nb, marched.color, marched.depth, g_cloudFlashAccum, g_cloudLayer2Share, vec2(0.0f),
                              float(cellSize));
        marchSamples = marched.depth.w;
      }
      CloudResolved r = cloudResolvePixel(pixelCoord, outputDim, tSurfaceKm, nb, float(cellSize),
                                          marchSamples, centerRay, args);
#endif
      // The empty-pixel skip's flag for the next frame: an empty pixel with an empty fresh
      // neighbourhood.
      if (emptySkip && freshEmpty && r.depth.x < 0.0f && r.color.a >= kCloudEmptyTransmittance
          && r.state.z >= kCloudEmptyTransmittance) {
        r.state.w = 1.0f;
      }
      cloudRenderOutput[pixelCoord] = r.color;
      cloudDepthOutput[pixelCoord] = r.depth;
      cloudStateOutput[pixelCoord] = r.state;
    }
#if CLOUD_SCREEN_REBUILD
    // Every lane of a rebuild group gets here: its pixels either resolve or continue.
    GroupMemoryBarrierWithGroupSync();
    if (all(groupThreadId.xy == uint2(0u))) {
      cloudFallbackTiles[(dispatchId.xy - groupThreadId.xy) * uint(kCloudRebuildBlock) / uint(kCloudFallbackTilePixels)] = gs_rebuildAnyMark;
    }
#endif
    return;
  }
#else
  // Without the temporal filter (the reference path tracer) every pixel is marched on its own.
  if (!cellInBounds) {
    return;
  }
  for (uint sub = 0u; sub < period; ++sub) {
    const uint2 subOffset = uint2(sub & 1u, sub >> 1u);
    const uint2 pixelCoord = cellOrigin + subOffset;
    if (any(pixelCoord >= outputDim)) {
      continue;
    }
    const vec2 uv = (vec2(pixelCoord) + 0.5f) / vec2(outputDim);
    const CloudViewRay cloudRay = cloudViewRayFromCamera(cameraScreenUVToDirection(cloudCamera, uv, true),
                                                         cloudLensSlotAtPixel(pixelCoord), args);
    const float tSurfaceKm = cloudSurfaceDistanceKm(pixelCoord, cloudRay, args);
    CloudPixelResult result;
    const vec3 viewDirYUp = worldToAtmosphereYUp(
      cloudRay.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0);
    result = marchCloudPixel(pixelCoord, viewDirYUp, tSurfaceKm, args.cloudRenderFrameIdx, ctx, args);
    cloudRenderOutput[pixelCoord] = result.color;
    cloudDepthOutput[pixelCoord] = result.depth;
  }
#endif
}
