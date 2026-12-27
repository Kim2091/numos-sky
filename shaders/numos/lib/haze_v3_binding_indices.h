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

// haze_v3_far_sun: the sun's visibility of the air past the froxel range, per froxel column.
#define HAZE_FAR_SUN_ATMOSPHERE_ARGS         0
#define HAZE_FAR_SUN_CAMERA                  1
#define HAZE_FAR_SUN_LINEAR_VIEW_Z           2
#define HAZE_FAR_SUN_SURFACE_ARGS            3
#define HAZE_FAR_SUN_ACCELERATION_STRUCTURE  4
#define HAZE_FAR_SUN_OUTPUT                  5
// Samples per column, at forward distances from the froxel range to HAZE_FAR_SUN_SPAN times it, evenly in
// log distance. The volume holds one more slice: the column's mean past the last boundary.
#define HAZE_FAR_SUN_SAMPLES                 16
#define HAZE_FAR_SUN_SPAN                    32.0f

// haze_v3_integrate: cumulative in-scatter and optical-depth residual per column.
#define HAZE_INTEGRATE_ATMOSPHERE_ARGS   0
#define HAZE_INTEGRATE_CAMERA            1
#define HAZE_INTEGRATE_LIT_MEDIUM        2
#define HAZE_INTEGRATE_OUTPUT            3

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

// haze_v3_sky_screen: the fog's colour past the froxel range for the camera's sky rays, per froxel column.
#define HAZE_SKY_SCREEN_ATMOSPHERE_ARGS        0
#define HAZE_SKY_SCREEN_CAMERA                 1
#define HAZE_SKY_SCREEN_OUTPUT                 2
#define HAZE_SKY_SCREEN_TRANSMITTANCE_INPUT    3
#define HAZE_SKY_SCREEN_SKY_VIEW_INPUT         4
#define HAZE_SKY_SCREEN_CLOUD_SKY_INPUT        5
#define HAZE_SKY_SCREEN_LUT_SAMPLER            6
#define HAZE_SKY_SCREEN_CLOUD_SHADOW_MAP       7
#define HAZE_SKY_SCREEN_CLOUD_SAMPLER          8
#define HAZE_SKY_SCREEN_FAR_SCATTER            9
#define HAZE_SKY_SCREEN_FAR_TRANSMITTANCE      10
#define HAZE_SKY_SCREEN_FAR_SAMPLER            11
#define HAZE_SKY_SCREEN_SLICES                 4
