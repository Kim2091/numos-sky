// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Haze v3 sky fog LUT (rtx.atmosphere.hazeSkyFogLut; lib/haze_v3_sky_fog_lut.slangh): the fog past the froxel range
// along every direction from the camera to the end of the fog (numosHazeSkyFog), baked once a frame by
// haze_v3_sky_fog_lut for this frame's camera, and read by the host's composite for sky pixels and the clouds' fog
// instead of the far fog's nodes. Shared with C++.
//
// Layout (RGBA32F, (W + 2) x (4 H); H = rtx.atmosphere.hazeSkyFogLutSize elevations, W = H / 2 azimuths):
//   columns: azimuth atan2(z, x) in the haze's Y-up frame, texel j at (j - 1 + 0.5) / W of the circle; the first and
//            last columns repeat the far end, so a bilinear read never wraps;
//   rows: the upper half from the horizon up to the zenith with HAZE_SKY_FOG_LUT_POWER spacing (dense at the horizon);
//         the lower half, for rays that come down to the ground level within the haze's reach (hazeGroundLevelKm),
//         evenly in the log of the descent's steepness q = -y (so of the distance to the ground level) from the least
//         such q (hazeSkyFogLutLowestDescent: the camera's altitude over kHazeInfiniteKm, at least 1e-5) to the
//         nadir. A read stays inside its half. The fog steps at the horizon and at the least q; the sliver between
//         them (a ray that dives into the fog without reaching the ground level) is not in the LUT, and the composite
//         works its fog out per pixel (hazeSkyFogLutCovers);
//   four blocks of H rows, log2 of (hazeSkyFogLutEncode): the far fog's in-scatter (to the ground level or the end of
//   the fog) divided by its own opacity, then the fog along the ground level's (below the horizon) divided by its own:
//     block 0 rgb: the far fog's part that the fog's phase toward the sun scales (hazeFogPhase(dot(view, sun)));
//     block 1 rgb: the far fog's rest (diffused sun, sky light, ambient);
//     block 2 rgb: the fog along the ground's part that the phase of the level direction scales (hazeGroundLevelFog's
//                  own azimuth before it fades to the mean);
//     block 3 rgb: the fog along the ground's rest.
//   The reader takes both transmittances in closed form and multiplies the phases back in per pixel, so the sun's
//   glow keeps its full sharpness. The two parts are kept apart because where the near field's end cuts through a thin
//   fog layer the far fog's share changes faster across directions than any LUT resolves, while each part's light per
//   unit of its opacity stays smooth. The start of each direction's fog is the composite's: the froxel range over the
//   direction's cosine to the camera's forward axis, or the ground level where it comes first (where the near field
//   reaches the ground level the texel keeps the limit, the far fog over the last 1 % before it).
#define HAZE_SKY_FOG_LUT_BLOCKS 4u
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
