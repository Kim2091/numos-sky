// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Binding slots of the haze v3 passes (lib/haze_v3.slangh).

// haze_v3_lit_medium: medium and light per froxel; the sun and the local lights take the scene's visibility
// (HAZE_LIT_SUN_VISIBILITY, HAZE_LIT_LOCAL_VISIBILITY).
#define HAZE_LIT_ATMOSPHERE_ARGS         0
#define HAZE_LIT_CAMERA                  1
#define HAZE_LIT_LINEAR_VIEW_Z           2
#define HAZE_LIT_SURFACE_ARGS            3
#define HAZE_LIT_TRANSMITTANCE_INPUT     4
#define HAZE_LIT_MULTISCATTERING_INPUT   5
#define HAZE_LIT_LUT_SAMPLER             6
#define HAZE_LIT_CLOUD_SHADOW_MAP        7
#define HAZE_LIT_CLOUD_SAMPLER           8
#define HAZE_LIT_OUTPUT                  9
#define HAZE_LIT_LIGHTS                  10
#define HAZE_LIT_LIGHT_CLUSTERS          11
#define HAZE_LIT_SHAPING_ATLAS           12
#define HAZE_LIT_SHAPING_SAMPLER         13
#define HAZE_LIT_VOLUMES                 14
#define HAZE_LIT_SKY_VIEW_INPUT          15
#define HAZE_LIT_CLOUD_SKY_INPUT         16
#define HAZE_LIT_SUN_VISIBILITY          17
#define HAZE_LIT_LOCAL_VISIBILITY        18
// The tile depth's maximum over the columns a froxel's readers reach (aerial_perspective_tile_depth_dilate):
// froxels past it are not lit while AtmosphereArgs::hazeSkipHidden is set.
#define HAZE_LIT_HIDDEN_DEPTH            19
// The fog light table (rtx.atmosphere.hazeFogLightTable; lib/haze_v3_fog_light_table.h), read while
// AtmosphereArgs::hazeFogLightTable is set.
#define HAZE_LIT_FOG_LIGHT_TABLE         20
// The rolling fog's noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3_roll_noise.h) and its linear,
// repeating sampler, _roll variants only.
#define HAZE_LIT_ROLL_NOISE              21
#define HAZE_LIT_ROLL_NOISE_SAMPLER      22
// _interval variants only (rtx.atmosphere.hazeLitMediumInterval): the phase and reuse switches, last frame's lit
// medium and its flags (RGBA8: R the sun visibility and G the sky visibility each froxel was lit with, A 1 where the
// next frame may reuse it), their sampler, and this frame's flags.
#define HAZE_LIT_INTERVAL_PARAMS         23
#define HAZE_LIT_PREVIOUS                24
#define HAZE_LIT_PREVIOUS_FLAGS          25
#define HAZE_LIT_PREVIOUS_SAMPLER        26
#define HAZE_LIT_FLAGS_OUTPUT            27
// Which local fog volumes may touch each block of 8 x 8 froxels by one slice (haze_v3_volume_mask).
#define HAZE_LIT_VOLUME_MASK             28

// haze_v3_volume_mask: which fog volumes may touch each block of the lit pass (lib/haze_v3_volume.h).
#define HAZE_MASK_ATMOSPHERE_ARGS        0
#define HAZE_MASK_CAMERA                 1
#define HAZE_MASK_VOLUMES                2
#define HAZE_MASK_OUTPUT                 3
#define HAZE_MASK_STATS                  4

// haze_v3_far_sun: the sun's visibility of the air past the froxel range, per froxel column.
#define HAZE_FAR_SUN_ATMOSPHERE_ARGS         0
#define HAZE_FAR_SUN_CAMERA                  1
#define HAZE_FAR_SUN_LINEAR_VIEW_Z           2
#define HAZE_FAR_SUN_SURFACE_ARGS            3
#define HAZE_FAR_SUN_ACCELERATION_STRUCTURE  4
#define HAZE_FAR_SUN_OUTPUT                  5
// haze_v3_far_sun_interval only (rtx.atmosphere.hazeFarSunInterval): the phase of this frame's columns.
#define HAZE_FAR_SUN_PARAMS                  6
// Samples per column, at forward distances from the froxel range to HAZE_FAR_SUN_SPAN times it, evenly in
// log distance. The volume holds one more slice: the column's mean past the last boundary.
#define HAZE_FAR_SUN_SAMPLES                 16
#define HAZE_FAR_SUN_SPAN                    32.0f

// haze_v3_sky_visibility: the sky's visibility on its own coarse cell grid (rtx.atmosphere.hazeSkyVisibilityCellPixels,
// hazeSkyVisibilitySlices), upsampled into the froxels' aux R by aerial_perspective_froxel_filter_sky_upsample.
#define HAZE_SKY_VIS_ATMOSPHERE_ARGS         0
#define HAZE_SKY_VIS_CAMERA                  1
#define HAZE_SKY_VIS_ACCELERATION_STRUCTURE  2
#define HAZE_SKY_VIS_HISTORY                 3
#define HAZE_SKY_VIS_SAMPLER                 4
#define HAZE_SKY_VIS_OUTPUT                  5
#define HAZE_SKY_VIS_LINEAR_VIEW_Z           6
#define HAZE_SKY_VIS_SURFACE_ARGS            7
#define HAZE_SKY_VIS_TILE_DEPTH              8
#define HAZE_SKY_VIS_HISTORY_TILE_DEPTH      9
#define HAZE_SKY_VIS_PARAMS                  10

// haze_v3_sky_cell_filter: an edge-aware 3x3 tent over the sky visibility cells, between haze_v3_sky_visibility and
// the upsample (rtx.atmosphere.hazeSkyVisibilityCellFilter).
#define HAZE_SKY_FILTER_ATMOSPHERE_ARGS      0
#define HAZE_SKY_FILTER_INPUT                1
#define HAZE_SKY_FILTER_TILE_DEPTH           2
#define HAZE_SKY_FILTER_OUTPUT               3
#define HAZE_SKY_FILTER_PARAMS               4

// haze_v3_sun_map: the sun shadow map's depths along the sun (rtx.atmosphere.hazeSunShadowMap; lib/haze_v3_sun_map.h),
// one interleave phase of the map being built per frame.
#define HAZE_SUN_MAP_ARGS                    0
#define HAZE_SUN_MAP_ACCELERATION_STRUCTURE  1
#define HAZE_SUN_MAP_OUTPUT                  2

// haze_v3_integrate: cumulative in-scatter and optical-depth residual per column.
#define HAZE_INTEGRATE_ATMOSPHERE_ARGS   0
#define HAZE_INTEGRATE_CAMERA            1
#define HAZE_INTEGRATE_LIT_MEDIUM        2
#define HAZE_INTEGRATE_OUTPUT            3
#define HAZE_INTEGRATE_HIDDEN_DEPTH      4

// haze_v3_reference: the per-pixel reference march.
#define HAZE_REF_ATMOSPHERE_ARGS         0
#define HAZE_REF_CAMERA                  1
#define HAZE_REF_LINEAR_VIEW_Z           2
#define HAZE_REF_SURFACE_ARGS            3
#define HAZE_REF_TRANSMITTANCE_INPUT     4
#define HAZE_REF_MULTISCATTERING_INPUT   5
#define HAZE_REF_SKY_VIEW_INPUT          6
#define HAZE_REF_LUT_SAMPLER             7
#define HAZE_REF_CLOUD_SHADOW_MAP        8
#define HAZE_REF_CLOUD_SAMPLER           9
#define HAZE_REF_INTEGRATED              10
#define HAZE_REF_ACCUMULATION            11
#define HAZE_REF_PROBES                  12
#define HAZE_REF_ACCELERATION_STRUCTURE  13
#define HAZE_REF_LIGHTS                  14
#define HAZE_REF_SHAPING_ATLAS           15
#define HAZE_REF_SHAPING_SAMPLER         16
#define HAZE_REF_VOLUMES                 17
#define HAZE_REF_CLOUD_SKY_INPUT         18

// The reference's probe grid: one probe per cell of this grid over the screen, 12 floats each
// (reference rgb, v3 rgb, closed form rgb, frames, non-finite flag, sky flag).
#define HAZE_REF_PROBES_X                32
#define HAZE_REF_PROBES_Y                18
#define HAZE_REF_PROBE_FLOATS            12

// haze_v3_fog_light_table: the fog's sky and diffusion light per fog height, once a frame (lib/haze_v3_fog_light_table.h).
#define HAZE_FLT_ATMOSPHERE_ARGS         0
#define HAZE_FLT_SKY_VIEW_INPUT          1
#define HAZE_FLT_CLOUD_SKY_INPUT         2
#define HAZE_FLT_LUT_SAMPLER             3
#define HAZE_FLT_OUTPUT                  4

// haze_v3_fog_light_table_check (rtx.atmosphere.hazeFogLightTableCheck): the table's readers against the full model.
#define HAZE_FLT_CHECK_ATMOSPHERE_ARGS   0
#define HAZE_FLT_CHECK_TABLE             1
#define HAZE_FLT_CHECK_TRANSMITTANCE     2
#define HAZE_FLT_CHECK_SKY_VIEW          3
#define HAZE_FLT_CHECK_CLOUD_SKY         4
#define HAZE_FLT_CHECK_LUT_SAMPLER       5
#define HAZE_FLT_CHECK_CLOUD_SHADOW_MAP  6
#define HAZE_FLT_CHECK_CLOUD_SAMPLER     7
#define HAZE_FLT_CHECK_FAR_SCATTER       8
#define HAZE_FLT_CHECK_FAR_TRANSMITTANCE 9
#define HAZE_FLT_CHECK_STATS             10

// haze_v3_sky_fog_lut (rtx.atmosphere.hazeSkyFogLut): the sky's fog past the froxel range per direction, once a frame for
// this frame's camera (lib/haze_v3_sky_fog_lut.h).
#define HAZE_SKY_FOG_ATMOSPHERE_ARGS     0
#define HAZE_SKY_FOG_CAMERA              1
#define HAZE_SKY_FOG_TRANSMITTANCE       2
#define HAZE_SKY_FOG_SKY_VIEW            3
#define HAZE_SKY_FOG_CLOUD_SKY           4
#define HAZE_SKY_FOG_LUT_SAMPLER         5
#define HAZE_SKY_FOG_CLOUD_SHADOW_MAP    6
#define HAZE_SKY_FOG_CLOUD_SAMPLER       7
#define HAZE_SKY_FOG_FAR_SCATTER         8
#define HAZE_SKY_FOG_FAR_TRANSMITTANCE   9
#define HAZE_SKY_FOG_OUTPUT              10

// haze_v3_sky_fog_check (rtx.atmosphere.hazeSkyFogLutCheck): the LUT and the cloud fog shortcut against the full far fog.
// The same bindings as the LUT pass, with the LUT as an input in HAZE_SKY_FOG_OUTPUT's slot, and the counters.
#define HAZE_SKY_FOG_CHECK_LUT           10
#define HAZE_SKY_FOG_CHECK_STATS         11
