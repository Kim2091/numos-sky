// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Haze v3 rolling fog noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3.slangh, "Rolling fog and local
// volumes"): the rolling fog's gradient noise (hazeNoise3) baked once into a tileable 3D texture, read with one
// trilinear fetch per octave instead of eight lattice hashes. The wind only moves the lookup, so the bake never
// repeats. Shared with C++.
//
// Layout: R16F, HAZE_ROLL_NOISE_SIZE^3. Texel i holds the noise at lattice point i / HAZE_ROLL_NOISE_TEXELS_PER_CELL
// (hazeNoise3Period with the period HAZE_ROLL_NOISE_PERIOD_CELLS), times HAZE_ROLL_NOISE_GAIN, and the volume
// repeats (the sampler wraps): it is the same noise as the hashed one with a shorter period (HAZE_ROLL_PERIOD_CELLS
// is 256), so the wind's offset, which wraps by a multiple of it (src/haze_roll.h), still never shows.
//
// Why these numbers (deploy notes, haze-rollfog-noise-20261221/offline/pick.out): 8 texels per lattice cell keep
// the noise's error at 1.3 % rms of its range, and the thresholded wisps' borders where the hashed noise has them
// (the same share of gaps, 49.7 %); 4 texels lose a tenth of the noise's spread and blur the borders. The trilinear
// read loses 2.6 % of the spread at 8 texels (it averages between the texels), which the gain gives back, so the
// noise has the hashed one's mean, spread and range. A period of 16 cells repeats every 16 feature sizes (96 m at
// FO4's 6 m), the finer octaves every 8 and 4. 128^3 x 2 bytes = 4 MiB.

#include "numos/util/shader_types.h"

NUMOS_SHARED_BEGIN

#define HAZE_ROLL_NOISE_PERIOD_CELLS     16u
#define HAZE_ROLL_NOISE_TEXELS_PER_CELL  8u
#define HAZE_ROLL_NOISE_SIZE             128u   // HAZE_ROLL_NOISE_PERIOD_CELLS x HAZE_ROLL_NOISE_TEXELS_PER_CELL
#define HAZE_ROLL_NOISE_GAIN             1.0267f

// haze_v3_roll_noise_bake: the volume, once (8x8x8 threads per group).
#define HAZE_ROLL_NOISE_BAKE_OUTPUT      0

NUMOS_SHARED_END
