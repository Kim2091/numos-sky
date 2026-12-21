// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Binding slots of the aerial perspective passes (docs/aerial-perspective-v2.md).

// aerial_perspective_far: the camera-centred far-field LUT.
#define AP_FAR_ATMOSPHERE_ARGS           0
#define AP_FAR_TRANSMITTANCE_INPUT       1
#define AP_FAR_MULTISCATTERING_INPUT     2
#define AP_FAR_LUT_SAMPLER               3
#define AP_FAR_CLOUD_SHADOW_MAP          4
#define AP_FAR_CLOUD_SAMPLER             5
#define AP_FAR_SCATTER_OUTPUT            6
#define AP_FAR_TRANSMITTANCE_OUTPUT      7
// aerial_perspective_far_interval only (rtx.atmosphere.aerialPerspectiveFarLutInterval): this frame's rows.
#define AP_FAR_INTERVAL_PARAMS           8

// aerial_perspective_light_cull: local lights binned into froxel clusters.
#define AP_CULL_ATMOSPHERE_ARGS          0
#define AP_CULL_CAMERA                   1
#define AP_CULL_LIGHTS                   2
#define AP_CULL_CLUSTERS                 3

// aerial_perspective_froxel_lighting(_traced): per-froxel visibility and local lights, temporal.
#define AP_LIGHTING_ATMOSPHERE_ARGS      0
#define AP_LIGHTING_CAMERA               1
#define AP_LIGHTING_ACCELERATION_STRUCTURE 2
#define AP_LIGHTING_LIGHTS               3
#define AP_LIGHTING_CLUSTERS             4
#define AP_LIGHTING_HISTORY              5
#define AP_LIGHTING_HISTORY_AUX          6
#define AP_LIGHTING_SAMPLER              7
#define AP_LIGHTING_OUTPUT               8
#define AP_LIGHTING_OUTPUT_AUX           9
#define AP_LIGHTING_INJECTION            10
#define AP_LIGHTING_LINEAR_VIEW_Z        11
#define AP_LIGHTING_SURFACE_ARGS         12
#define AP_LIGHTING_PARAMS               13
#define AP_LIGHTING_TILE_DEPTH           14
#define AP_LIGHTING_HISTORY_TILE_DEPTH   15
#define AP_LIGHTING_HIDDEN_DEPTH         16
// aerial_perspective_froxel_lighting_traced_sunmap only (rtx.atmosphere.hazeSunShadowMap): the front sun shadow map,
// its HazeSunMapArgs, and the compare mode's counters (HAZE_SUN_MAP_STATS_COUNT uints).
#define AP_LIGHTING_SUN_MAP              17
#define AP_LIGHTING_SUN_MAP_ARGS         18
#define AP_LIGHTING_SUN_MAP_STATS        19

// aerial_perspective_froxel_integrate: front-to-back integration of every froxel column.
#define AP_INTEGRATE_ATMOSPHERE_ARGS     0
#define AP_INTEGRATE_CAMERA              1
#define AP_INTEGRATE_TRANSMITTANCE_INPUT 2
#define AP_INTEGRATE_MULTISCATTERING_INPUT 3
#define AP_INTEGRATE_LUT_SAMPLER         4
#define AP_INTEGRATE_LIGHTING            5
#define AP_INTEGRATE_LIGHTING_AUX        6
#define AP_INTEGRATE_CLOUD_SHADOW_MAP    7
#define AP_INTEGRATE_CLOUD_SAMPLER       8
#define AP_INTEGRATE_OUTPUT              9
#define AP_INTEGRATE_TILE_DEPTH          10
#define AP_INTEGRATE_FAR_USAGE           12

// aerial_perspective_tile_depth(_dilate): the deepest visible surface of every froxel column's screen
// tile, and its maximum over a square of columns.
#define AP_TILE_DEPTH_ATMOSPHERE_ARGS    0
#define AP_TILE_DEPTH_SURFACE_ARGS       1
#define AP_TILE_DEPTH_LINEAR_VIEW_Z      2
#define AP_TILE_DEPTH_OUTPUT             3
#define AP_TILE_DEPTH_INPUT              4

// aerial_perspective_froxel_filter: this frame's aux volume with the sky (R) and local-light (B)
// visibility filtered, edge-aware against the tile depth's nearest surface (G).
#define AP_FILTER_ARGS                   0
#define AP_FILTER_INPUT                  1
#define AP_FILTER_OUTPUT                 2
#define AP_FILTER_ATMOSPHERE_ARGS        3
#define AP_FILTER_TILE_DEPTH             4
// aerial_perspective_froxel_filter_sky_upsample only (haze v3, rtx.atmosphere.hazeSkyVisibilityCellPixels or
// hazeSkyVisibilitySlices): R is the coarse sky visibility (haze_v3_sky_visibility) upsampled, leaving out cell
// columns whose deepest surface lies in front of the froxel.
#define AP_FILTER_SKY_VISIBILITY         5
#define AP_FILTER_SKY_TILE_DEPTH         6
