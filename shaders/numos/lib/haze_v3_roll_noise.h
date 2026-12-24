// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// Haze v3 rolling fog noise volume (rtx.atmosphere.hazeRollNoiseTexture; lib/haze_v3.slangh, "Rolling fog and local
// volumes"): the rolling fog's gradient noise (hazeNoise3) baked once into a tileable 3D texture, read with one
// trilinear fetch per octave instead of eight lattice hashes. The wind only moves the lookup, so the bake never
// repeats. Shared with C++.
//
// Layout: R8 (unorm), HAZE_ROLL_NOISE_SIZE^3. Texel i holds the noise at lattice point i / HAZE_ROLL_NOISE_TEXELS_PER_CELL
// (hazeNoise3Period with the period HAZE_ROLL_NOISE_PERIOD_CELLS) times HAZE_ROLL_NOISE_GAIN, stored as
// n / HAZE_ROLL_NOISE_RANGE + 0.5 and read back as (texel - 0.5) x HAZE_ROLL_NOISE_RANGE. The volume repeats (the
// sampler wraps): it is the same noise as the hashed one with a shorter period (HAZE_ROLL_PERIOD_CELLS is 256), so the
// wind's offset, which wraps by a multiple of it (src/haze_roll.h), still never shows.
//
// Why these numbers (deploy notes, haze-rollfog-noise-20261221: offline/pick.out, offline/r8.out, timing, tiling):
//   * 8 texels per lattice cell keep the noise within 0.008 rms (2 % of its spread) of the exact noise of the same
//     period, and the thresholded wisps' gaps where it has them (the same share, 49.7 %); 4 texels lose a tenth of the
//     noise's spread and blur the borders. The trilinear read loses 2.6 % of the spread at 8 texels (it averages between texels),
//     which the gain gives back, so the noise has the hashed one's mean and spread (0.377).
//   * 8 bits are enough: the step (2.6 / 255) adds nothing measurable to the error of the read; the range +-1.3 holds
//     the gained noise (the hashed noise reaches +-1.26). In the viewer 8 bits were as fast as 16 or faster.
//   * A period of 32 cells repeats every 32 feature sizes (192 m at a 6 m feature size), the finer octaves every 16 and 8. With
//     16 cells (96 m) the repeat showed as a weak peak in the far band's autocorrelation in the town view.
//   * 256^3 x 1 byte = 16 MiB.

#include "numos/util/shader_types.h"

NUMOS_SHARED_BEGIN

#define HAZE_ROLL_NOISE_PERIOD_CELLS     32u
#define HAZE_ROLL_NOISE_TEXELS_PER_CELL  8u
#define HAZE_ROLL_NOISE_SIZE             256u   // HAZE_ROLL_NOISE_PERIOD_CELLS x HAZE_ROLL_NOISE_TEXELS_PER_CELL
#define HAZE_ROLL_NOISE_GAIN             1.0266f
#define HAZE_ROLL_NOISE_RANGE            2.6f    // stored as n / range + 0.5

// haze_v3_roll_noise_bake: the volume, once (8x8x8 threads per group).
#define HAZE_ROLL_NOISE_BAKE_OUTPUT      0

NUMOS_SHARED_END
