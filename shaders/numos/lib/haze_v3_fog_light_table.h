// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Haze v3 fog light table (rtx.atmosphere.hazeFogLightTable; lib/haze_v3.slangh, "Fog light table"): the sky and
// diffusion part of the fog's light, which depends on a point's fog height alone (and on the rolling fog's column
// scale), baked once a frame by haze_v3_fog_light_table and read by the lit medium, the far fog, the fog along the
// ground level and the secondary segments instead of the full model. Shared with C++.
//
// Layout (RGBA32F, HAZE_FLT_WIDTH x (1 + HAZE_FLT_ROWS x layers)):
//   row 0, the header (frame constants):
//     texel 0  rgb: pi x the sky rings for the flux at the fog's top, clear part (times 1 under the clouds' dome
//                   light, the deck's keep without it); a: 1 (the table is valid)
//     texel 1  rgb: the same, the part that scales with the clouds' share of the sky (hazeCloudSkyShare)
//     texel 2  rgb: pi x the rings for the flux off the ground (times the ground's sky keep and the deck's keep)
//     texel 3  the 16-azimuth mean of the fog's phase at the scattering orders' anisotropy scales 1, a, a^2, a^3
//              (hazeGroundLevelFog's mean sun around the horizon)
//   rows 1 + layer x HAZE_FLT_ROWS + r, one column per fog height (HAZE_FLT_ABOVE above the ground level with
//   Chebyshev spacing in the share of the fog column above, then HAZE_FLT_BELOW under it, even in
//   log(1 + optical depth / HAZE_FLT_BELOW_TAU0) below the ground level):
//     r 0  rgb: the sky light from above through the fog, clear part; a: its lobe's mean cosine
//     r 1  rgb: the same, the clouds' share part; a: the lobe's mean cosine from below
//     r 2  rgb: the sky light from below (the ground's sky keep included, the deck's keep not); a: 2 E2(tau down)
//     r 3  the diffused sky's response, from the top (mean, g x first moment) and from the ground (mean, g x first)
//     r 4  the diffused sun (mean, g x first moment), the diffusion gain, the ground bounce of the sun
//     r 5  the ground bounce of the sky, the ground's sky keep, unused, unused
//   One layer while the rolling fog's patchiness is 0 (the column scale is 1 everywhere); HAZE_FLT_LAYERS_ROLLING
//   layers, evenly in log2 of the column scale from HAZE_FLT_SCALE_MIN_LOG2 to HAZE_FLT_SCALE_MAX_LOG2 (an odd count, so
//   a scale of 1 is a layer of its own), otherwise.
//   AtmosphereArgs::hazeFogLightTable holds the layer count as a float (0: no table this frame).
#define HAZE_FLT_ABOVE 128u
#define HAZE_FLT_BELOW 256u
#define HAZE_FLT_WIDTH (HAZE_FLT_ABOVE + HAZE_FLT_BELOW - 1u)
#define HAZE_FLT_ROWS 6u
#define HAZE_FLT_LAYERS_ROLLING 193u
#define HAZE_FLT_SCALE_MIN_LOG2 (-3.0f)
#define HAZE_FLT_SCALE_MAX_LOG2 3.0f
// The fog optical depth under the ground level the last column stands for; deeper points take the full model.
#define HAZE_FLT_BELOW_MAX_TAU 8.0f
// The below-ground columns are even in log(1 + tau / HAZE_FLT_BELOW_TAU0): a constant relative step in the column
// once it is past this, as the diffusion gain's 1 / tau needs where the fog's own column at the ground is thin
// (a 15 m falloff: 0.02). Even steps in tau were 0.063 apart and read the gain up to 15 % off.
#define HAZE_FLT_BELOW_TAU0 0.01f
#define HAZE_FLT_HEADER_TEXELS 4u

// haze_v3_fog_light_table_check (rtx.atmosphere.hazeFogLightTableCheck): counters per category, HAZE_FLT_CHECK_STRIDE
// uints each: samples, max relative error (float bits), samples over 0.1 %, 0.25 %, 0.5 %, 1 %, and the largest
// absolute error and value (float bits, for the error against the category's largest value).
#define HAZE_FLT_CHECK_CATEGORIES 5u
#define HAZE_FLT_CHECK_STRIDE 8u
#define HAZE_FLT_CHECK_COUNT (HAZE_FLT_CHECK_CATEGORIES * HAZE_FLT_CHECK_STRIDE)
