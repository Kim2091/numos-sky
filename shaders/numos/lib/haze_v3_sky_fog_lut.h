// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Haze v3 sky fog LUT (rtx.atmosphere.hazeSkyFogLut; lib/haze_v3_sky_fog_lut.slangh): the fog past the froxel range
// along every direction from the camera to the end of the fog (numosHazeSkyFog), baked once a frame by
// haze_v3_sky_fog_lut for this frame's camera, and read by the host's composite for sky pixels and the clouds' fog
// instead of the far fog's nodes. Shared with C++.
//
// Layout (RGBA32F, (W + 2) x (3 H); W = rtx.atmosphere.hazeSkyFogLutSize azimuths, H = W / 2 elevations):
//   columns: azimuth atan2(z, x) in the haze's Y-up frame, texel j at (j - 1 + 0.5) / W of the circle; the first and
//            last columns repeat the far end, so a bilinear read never wraps;
//   rows: the upper half from the horizon (elevation 0) up to the zenith, the lower half from the horizon down to the
//         nadir, each with HAZE_SKY_FOG_LUT_POWER spacing (dense at the horizon); a read stays inside its half;
//   three blocks of H rows, each the fog's in-scatter divided by its opacity (1 - the fog's transmittance):
//     block 0 rgb: the part that the fog's phase toward the sun scales (hazeFogPhase(dot(view, sun)));
//     block 1 rgb: the rest (diffused sun, sky light, ambient);
//     block 2 rgb: below the horizon, the fog along the ground's part that the phase of the level direction scales
//                  (hazeGroundLevelFog's own azimuth before it fades to the mean).
//   The reader takes the fog's transmittance in closed form and multiplies the phases back in per pixel, so the sun's
//   glow keeps its full sharpness. The start of each direction's fog is the composite's: the froxel range over the
//   direction's cosine to the camera's forward axis, or the ground level where it comes first.
#define HAZE_SKY_FOG_LUT_BLOCKS 3u
#define HAZE_SKY_FOG_LUT_POWER 2.0f
#define HAZE_SKY_FOG_LUT_SIZE_MIN 16
#define HAZE_SKY_FOG_LUT_SIZE_MAX 2048

// haze_v3_sky_fog_check (rtx.atmosphere.hazeSkyFogLutCheck): counters per category, HAZE_SKY_FOG_CHECK_STRIDE uints
// each: samples, max relative error (float bits), samples over 0.1 %, 0.25 %, 0.5 %, 1 %, the largest absolute error
// and value (float bits), then the max relative error per screen cell (HAZE_SKY_FOG_CHECK_CELLS_X x _Y, float bits).
// Categories (the error relative to the fog's own in-scatter, or to the pixel: the fog's in-scatter plus its
// transmittance x the clear sky behind it, which stands in for the cloud's colour in 3 and 5):
//   0 the sky fog from the LUT against the full far fog, fog-relative; 1 the same, pixel-relative;
//   2 the cloud fog shortcut's in-scatter against the fog to the cloud, fog-relative; 3 the shortcut's in-scatter and
//   transmittance, pixel-relative; 4 the shortcut's transmittance, absolute; 5 the shortcut with the sky fog from the
//   LUT, pixel-relative.
#define HAZE_SKY_FOG_CHECK_CATEGORIES 6u
#define HAZE_SKY_FOG_CHECK_CELLS_X 16u
#define HAZE_SKY_FOG_CHECK_CELLS_Y 9u
#define HAZE_SKY_FOG_CHECK_HEADER 8u
#define HAZE_SKY_FOG_CHECK_STRIDE (HAZE_SKY_FOG_CHECK_HEADER + HAZE_SKY_FOG_CHECK_CELLS_X * HAZE_SKY_FOG_CHECK_CELLS_Y)
#define HAZE_SKY_FOG_CHECK_COUNT (HAZE_SKY_FOG_CHECK_CATEGORIES * HAZE_SKY_FOG_CHECK_STRIDE)
// Screen samples per axis (the check's dispatch).
#define HAZE_SKY_FOG_CHECK_SAMPLES_X 320u
#define HAZE_SKY_FOG_CHECK_SAMPLES_Y 180u
// Cloud depths per climbing direction: where the ray meets these fractions of the cloud layer's depth (cloud base to
// base + thickness, flat).
#define HAZE_SKY_FOG_CHECK_CLOUD_STEPS 6u
